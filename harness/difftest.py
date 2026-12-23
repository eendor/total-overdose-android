"""Differential test of the lifter: original x86 in Unicorn vs recompiled C.

  ~/.cache/tod-venv/bin/python -I harness/difftest.py [--count N] [--seed S] [--jobs J] [--only 0xEA]

Each case enters one function of TOD.exe with random registers over memory
full of random numbers and valid pointers, runs it in both, and compares every
register, the x87 stack and all touched memory. Cases the original itself
cannot finish (bad pointer, import, instruction limit) are skipped.
"""
import argparse, collections, json, math, mmap, multiprocessing as mp, os, pathlib, random, struct, subprocess, sys, tempfile
import pefile, unicorn
from unicorn.x86_const import *

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRATCH, SCRATCH_SIZE = 0x20000000, 0x100000
STACK, STACK_SIZE = 0x60000000, 0x40000
RETURN = 0x0FFFF000
REQ = struct.Struct("<II8I128s8dII")
REGS = [UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX, UC_X86_REG_ESP, UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_EDI]
NAMES = "eax ecx edx ebx esp ebp esi edi".split()
XMM = [UC_X86_REG_XMM0 + i for i in range(8)]
PAGE = 4096

def load(path):
    pe = pefile.PE(path, fast_load=True)
    pe.parse_data_directories([1])   # imports
    base = pe.OPTIONAL_HEADER.ImageBase
    image = bytearray(pe.get_memory_mapped_image())
    image += bytes(((pe.OPTIONAL_HEADER.SizeOfImage + PAGE - 1) & ~(PAGE - 1)) - len(image))
    # Unbound IAT slots hold name RVAs that fall inside the image. Point them at
    # unmapped memory so a call through one ends the reference run (skipped).
    for d in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
        for i in d.imports:
            struct.pack_into("<I", image, i.address - pe.OPTIONAL_HEADER.ImageBase, 0xF0000000 + (i.address & 0xFFFF))
    return base, bytes(image)

def close(a, b):
    """Equal, or the same float up to x87 double-rounding noise."""
    for fmt, eps in (("<f", 2e-6), ("<d", 1e-12)):
        n = struct.calcsize(fmt)
        if len(a) % n: continue
        ok = True
        for (x,), (y,) in zip(struct.iter_unpack(fmt, a), struct.iter_unpack(fmt, b)):
            if struct.pack(fmt, x) == struct.pack(fmt, y) or (x != x and y != y): continue
            if not (math.isfinite(x) and math.isfinite(y) and abs(x - y) <= eps * max(abs(x), abs(y), 1e-30)): ok = False; break
        if ok: return True
    return False

def worker(args):
    exe, pe_path, eas, seed, limit = args
    rng = random.Random(seed)
    base, image = load(pe_path)
    shm = tempfile.NamedTemporaryFile(dir="/dev/shm", prefix="tod-diff-")
    os.ftruncate(shm.fileno(), 1 << 32)
    native = mmap.mmap(shm.fileno(), 1 << 32)
    native[base:base + len(image)] = image
    child = subprocess.Popen([exe, shm.name], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_32)
    uc.mem_map(base, len(image)); uc.mem_write(base, image)
    uc.mem_map(SCRATCH, SCRATCH_SIZE); uc.mem_map(STACK, STACK_SIZE); uc.mem_map(RETURN, PAGE)
    # Random operands: small integers, floats, and pointers into the scratch.
    def word():
        k = rng.random()
        if k < .5: return SCRATCH + rng.randrange(0x1000, SCRATCH_SIZE - 0x2000) & ~15
        if k < .75: return struct.unpack("<I", struct.pack("<f", rng.uniform(-100, 100)))[0]
        if k < .95: return rng.randrange(0, 64)
        return rng.getrandbits(32)
    fill = b"".join(struct.pack("<I", word()) for _ in range(SCRATCH_SIZE // 4))
    stack = b"".join(struct.pack("<I", word()) for _ in range(STACK_SIZE // 4))
    dirty = set()
    def on_write(u, access, address, size, value, data):
        for page in {address // PAGE, (address + size - 1) // PAGE}:
            if original(page) is not None: dirty.add(page)
    uc.hook_add(unicorn.UC_HOOK_MEM_WRITE, on_write)
    special = []
    def on_special(u, data): special.append(1); u.emu_stop(); return 1
    uc.hook_add(unicorn.UC_HOOK_INSN, on_special, None, 1, 0, UC_X86_INS_CPUID)
    initial = {}
    def original(page):
        a = page * PAGE
        if base <= a < base + len(image): return image[a - base:a - base + PAGE]
        if SCRATCH <= a < SCRATCH + SCRATCH_SIZE: return fill[a - SCRATCH:a - SCRATCH + PAGE]
        if STACK <= a < STACK + STACK_SIZE: return stack[a - STACK:a - STACK + PAGE]
        return None
    for block, where in ((fill, SCRATCH), (stack, STACK)):
        uc.mem_write(where, block); native[where:where + len(block)] = block
    esp0 = STACK + STACK_SIZE - 0x4000
    results = collections.Counter(); failures = []
    for ea in eas:
        for page in dirty:
            data = original(page); uc.mem_write(page * PAGE, data); native[page * PAGE:page * PAGE + PAGE] = data
        dirty.clear(); special.clear()
        gpr = [word() for _ in range(8)]; gpr[4] = esp0
        xmm = b"".join(struct.pack("<f", rng.uniform(-50, 50)) for _ in range(32))
        ret = struct.pack("<I", RETURN)
        uc.mem_write(esp0, ret); native[esp0:esp0 + 4] = ret; dirty.add(esp0 // PAGE)
        for r, v in zip(REGS, gpr): uc.reg_write(r, v)
        for i, r in enumerate(XMM): uc.reg_write(r, int.from_bytes(xmm[16 * i:16 * i + 16], "little"))
        uc.reg_write(UC_X86_REG_EFLAGS, 0x202); uc.reg_write(UC_X86_REG_FPCW, 0x27F); uc.reg_write(UC_X86_REG_MXCSR, 0x1F80)
        uc.reg_write(UC_X86_REG_FPSW, 0); uc.reg_write(UC_X86_REG_FPTAG, 0xFFFF)
        for i in range(8): uc.reg_write(UC_X86_REG_FP0 + i, (0, 0))
        try: uc.emu_start(ea, RETURN, 0, limit)
        except unicorn.UcError: results["skipped"] += 1; continue
        if special or uc.reg_read(UC_X86_REG_EIP) != RETURN: results["skipped"] += 1; continue
        child.stdin.write(REQ.pack(ea, 0, *gpr, xmm, *[0.0] * 8, 0, 0)); child.stdin.flush()
        raw = child.stdout.read(REQ.size)
        if len(raw) != REQ.size:
            failures.append((ea, "native side died")); break
        r = REQ.unpack(raw); why = []
        if r[1]: why.append(f"signal {r[1]} at {r[-1]:#x}")
        else:
            for i, reg in enumerate(REGS):
                want = uc.reg_read(reg)
                if want != r[2 + i] and not close(struct.pack("<I", want), struct.pack("<I", r[2 + i])): why.append(f"{NAMES[i]} {r[2+i]:#x} want {want:#x}")
            for i, reg in enumerate(XMM):
                want = uc.reg_read(reg).to_bytes(16, "little"); got = r[10][16 * i:16 * i + 16]
                if want != got and not close(want, got): why.append(f"xmm{i} {got.hex()} want {want.hex()}")
            top = uc.reg_read(UC_X86_REG_FPSW) >> 11 & 7
            if top != (r[19] & 7): why.append(f"x87 top {r[19]} want {top}")
            for i in range((8 - top) & 7):   # live stack slots; ST(0) is the float return value
                mant, exp = uc.reg_read(UC_X86_REG_FP0 + ((top + i) & 7))
                sign, exp = -1.0 if exp & 0x8000 else 1.0, exp & 0x7FFF
                want = math.nan if exp == 0x7FFF and mant << 1 & (1 << 64) - 1 else sign * math.inf if exp == 0x7FFF else sign * math.ldexp(mant, exp - 16383 - 63) if exp < 17406 else sign * math.inf
                if not close(struct.pack("<d", want), struct.pack("<d", r[11 + i])): why.append(f"st{i} {r[11 + i]!r} want {want!r}")
            for page in sorted(dirty):
                want = bytes(uc.mem_read(page * PAGE, PAGE)); got = native[page * PAGE:page * PAGE + PAGE]
                if want == got: continue
                bad = [o for o in range(0, PAGE, 4) if want[o:o + 4] != got[o:o + 4]]
                bad = [o for o in bad if not close(want[o:o + 4], got[o:o + 4]) and not close(want[o & ~7:(o & ~7) + 8], got[o & ~7:(o & ~7) + 8])]
                if bad:
                    o = bad[0]; why.append(f"[{page * PAGE + o:#x}] {got[o:o+4].hex()} want {want[o:o+4].hex()} ({len(bad)} dwords)"); break
        if why: failures.append((ea, "; ".join(why[:4])))
        else: results["passed"] += 1
    child.stdin.close(); child.wait()
    return results, failures

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(pathlib.Path.home() / ".cache/tod-harness/tod_diff"))
    ap.add_argument("--pe", default=str(ROOT.parent / "Program Files/Eidos/Total Overdose/TOD.exe"))
    ap.add_argument("--count", type=int, default=0, help="functions to sample (0: all)")
    ap.add_argument("--seed", type=int, default=1); ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--limit", type=int, default=20000); ap.add_argument("--only")
    a = ap.parse_args()
    eas = [f["ea"] for f in json.loads((ROOT / "build/recomp/game.json").read_text())["functions"] if f["size"]]
    if a.only: eas = [int(x, 16) for x in a.only.split(",")]
    rng = random.Random(a.seed); rng.shuffle(eas)
    if a.count: eas = eas[:a.count]
    n = max(1, min(a.jobs, len(eas)))
    total = collections.Counter(); failures = []
    with mp.Pool(n) as pool:
        for r, f in pool.imap_unordered(worker, [(a.exe, a.pe, eas[i::n], a.seed * 1000 + i, a.limit) for i in range(n)]):
            total += r; failures += f
    for ea, why in sorted(failures): print(f"FAIL {ea:#x}: {why}")
    print(f"functions {len(eas)}  passed {total['passed']}  failed {len(failures)}  skipped {total['skipped']}")
    return 1 if failures else 0

if __name__ == "__main__": sys.exit(main())
