"""Export static-recompilation ground truth from kuna plus the PE itself.

kuna supplies function starts and names (`kuna functions BIN --json`). It folds
functions that are only reached through a vtable or callback into the previous
one, so its boundaries are used as seeds only. The set is closed with:
  * every base-relocated dword that points into an executable section,
  * every direct call target, export and the entry point,
  * jump tables, read from the relocated dwords the indexed jmp addresses.
Output has the schema recomp/recompile.py, gen_entrypoints.py, gen_dispatch.py
and gen_imports.py read.

Usage: python -I tools/kuna_export.py BIN kuna.functions.json OUT.json
"""
import bisect
import json
import re
import struct
import sys
from collections import Counter

import pefile
from capstone import CS_ARCH_X86, CS_MODE_32, Cs
from capstone.x86 import X86_OP_IMM, X86_OP_MEM

# Imports by ordinal, named as the runtime's import table names them.
ORDINALS = {("dsound", 1): "DirectSoundCreate", ("dsound", 2): "DirectSoundEnumerateA"}
STOP = {"ret", "retf", "iretd", "int3", "ud2", "hlt", "jmp"}


class Image:
    def __init__(self, path):
        pe = self.pe = pefile.PE(path)
        self.base = pe.OPTIONAL_HEADER.ImageBase
        self.mem = bytes(pe.get_memory_mapped_image())
        self.exec = [(self.base + s.VirtualAddress, self.base + s.VirtualAddress + s.Misc_VirtualSize)
                     for s in pe.sections if s.Characteristics & 0x20000000]
        self.reloc = {}   # va of the relocated dword -> value
        for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
            for e in block.entries:
                if e.type == 3:
                    self.reloc[self.base + e.rva] = struct.unpack_from("<I", self.mem, e.rva)[0]
        # A relocated dword is an operand or data, so no instruction starts in one.
        # This stops flow after a noreturn call from decoding a jump table.
        self.not_start = {a + i for a in self.reloc for i in range(4)}
        self.md = Cs(CS_ARCH_X86, CS_MODE_32)
        self.md.detail = True
        self.insns = {}

    def in_code(self, ea):
        return any(a <= ea < b for a, b in self.exec)

    def end_of(self, ea):
        return next(b for a, b in self.exec if a <= ea < b)

    def decode(self, ea):
        """(size, mnemonic, kind, target, table) or None."""
        if ea in self.insns:
            return self.insns[ea]
        if ea in self.not_start:
            self.insns[ea] = None
            return None
        off = ea - self.base
        insn = next(self.md.disasm(self.mem[off:off + 16], ea, 1), None)
        out = None
        if insn is not None:
            kind = target = table = None
            m = insn.mnemonic
            if m == "call" or m.startswith(("j", "loop")):
                kind = "call" if m == "call" else ("jmp" if m == "jmp" else "jcc")
                op = insn.operands[0]
                if op.type == X86_OP_IMM:
                    target = op.imm & 0xFFFFFFFF
                elif op.type == X86_OP_MEM and op.mem.index and op.mem.scale == 4 and kind == "jmp":
                    table = op.mem.disp & 0xFFFFFFFF
                elif op.type != X86_OP_MEM or op.mem.base or op.mem.index:
                    target = -1          # computed
            out = (insn.size, m, kind, target, table)
        self.insns[ea] = out
        return out


def main(path, kuna_json, output):
    im = Image(path)
    kuna = json.load(open(kuna_json, encoding="utf-8"))["functions"]
    names = {f["address"]: f["name"] for f in kuna}
    entry = im.base + im.pe.OPTIONAL_HEADER.AddressOfEntryPoint

    exports = []
    for s in getattr(getattr(im.pe, "DIRECTORY_ENTRY_EXPORT", None), "symbols", []):
        ea = im.base + s.address if s.address else 0
        fwd = s.forwarder.decode() if s.forwarder else None
        exports.append({"name": s.name.decode() if s.name else None, "ordinal": s.ordinal, "ea": ea,
                        "forwarder": fwd, "code": bool(ea) and not fwd and im.in_code(ea)})

    # Dwords read as an indexed jump's table, found as the jumps are decoded.
    bases = set()
    switches = {}
    data = set()       # bytes known to be tables inside code
    calls = set()
    refs = {}          # jump site -> [targets]
    computed = {}

    def table_targets(site, table, back):
        def run(ea, step):
            got = []
            while ea in im.reloc and im.in_code(im.reloc[ea]):
                if got and ea in bases and step > 0:
                    break
                got.append((ea, im.reloc[ea]))
                ea += step
                if len(got) > 4096:
                    break
            return got
        cells = run(table, 4)
        if not cells:                       # lowest case is not zero
            for skip in range(1, 65):
                if table + 4 * skip in im.reloc:
                    cells = run(table + 4 * skip, 4)
                    break
        if back:
            cells += run(table - 4, -4)
        return cells

    def explore(roots):
        stack = list(roots)
        while stack:
            ea = stack.pop()
            while im.in_code(ea) and ea not in seen:
                d = im.decode(ea)
                if d is None:
                    bad.add(ea)
                    break
                seen.add(ea)
                size, m, kind, target, table = d
                if kind == "call":
                    if target not in (None, -1) and im.in_code(target):
                        calls.add(target)
                        stack.append(target)
                elif kind:
                    if table is not None:
                        bases.add(table)
                        pending_tables.append((ea, table))
                    elif target == -1:
                        computed[ea] = m
                    elif target is not None and im.in_code(target):
                        refs[ea] = [target]
                        stack.append(target)
                if m in STOP:
                    break
                ea += size

    seen, bad, pending_tables = set(), set(), []
    strong = {entry} | {e["ea"] for e in exports if e["code"]}
    explore(strong)

    def flush():
        while pending_tables:
            batch = pending_tables[:]
            pending_tables.clear()
            for site, table in batch:
                # `neg reg` just before: a CRT copy tail indexing backwards.
                back = False
                off = site - im.base
                for insn in im.md.disasm(im.mem[off - 2:off], site - 2):
                    back = insn.mnemonic == "neg"
                cells = table_targets(site, table, back)
                for ea, _ in cells:
                    data.update(range(ea, ea + 4))
                switches[site] = {"cells": cells, "table": table}
                explore([v for _, v in cells])

    flush()
    # Stored pointers. Those outside code come first: vtables and callbacks are
    # reliable, and exploring them reveals the tables that lie in code.
    # Bytes already claimed as a jump table are never code.
    outer = [v for a, v in sorted(im.reloc.items()) if not im.in_code(a) and im.in_code(v)]
    for v in outer:
        if v not in seen and v not in data:
            explore([v])
            flush()
    # Pointers held in instructions. Only operands of explored instructions
    # count, until that adds nothing more.
    used = set()
    for _ in range(50):
        operands = set()
        for ea in list(seen):
            size = im.decode(ea)[0]
            for a in range(ea + 1, ea + size - 3):
                if a in im.reloc and im.in_code(im.reloc[a]):
                    operands.add((ea, im.reloc[a]))
        new = operands - used
        used |= operands
        n = len(seen)
        for ea, v in sorted(new):
            if v in seen or v in data:
                continue
            d = next(im.md.disasm(im.mem[ea - im.base:ea - im.base + 16], ea, 1))
            # Taken as an address (push/mov imm), not read through.
            if any(o.type == X86_OP_IMM and o.imm & 0xFFFFFFFF == v for o in d.operands):
                explore([v])
                flush()
        if len(seen) == n:
            break
    taken = {v for ea, v in used}

    # kuna starts nothing else reached: code kept only if it decodes cleanly.
    late = 0
    for f in sorted(kuna, key=lambda f: f["address"]):
        a = f["address"]
        if not im.in_code(a) or a in seen or a in data or f["size"] == 0:
            continue
        if im.mem[a - im.base] in (0xCC, 0x90, 0x00):
            continue
        explore([a])
        flush()
        late += 1

    # Partition. Strong roots own what they reach; a stored pointer that lands
    # in a strong root's flow is a mid-function entry (EH continuation, scope
    # handler, case label), otherwise it is a function.
    strong |= calls
    strong &= seen
    stored = {v for v in im.reloc.values() if v in seen}
    owner = {}

    def successors(ea):
        size, m, kind, target, table = im.decode(ea)
        out = []
        if ea in switches:
            out += [v for _, v in switches[ea]["cells"]]
        if ea in refs:
            out += refs[ea]
        if m not in STOP:
            out.append(ea + size)
        return out

    def claim(root):
        stack = [root]
        owned = []
        while stack:
            ea = stack.pop()
            if ea in owner or ea not in seen or (ea in roots and ea != root):
                continue
            owner[ea] = root
            owned.append(ea)
            stack.extend(successors(ea))
        return owned

    roots = set(strong)
    bodies = {r: claim(r) for r in sorted(strong)}
    for group in (sorted(set(outer) & seen), sorted(taken & seen), sorted(seen)):
        for r in group:
            if r not in owner:
                roots.add(r)
                bodies[r] = claim(r)

    functions = []
    overlap = 0
    for r, owned in sorted(bodies.items()):
        owned.sort()
        chunks = []
        for ea in owned:
            size = im.decode(ea)[0]
            if chunks and chunks[-1]["end"] == ea:
                chunks[-1]["end"] = ea + size
            elif chunks and ea < chunks[-1]["end"]:
                overlap += 1             # jump into an instruction (lock prefix)
                chunks.append({"start": ea, "end": ea + size})
            else:
                chunks.append({"start": ea, "end": ea + size})
        name = names.get(r) or f"sub_{r:x}"
        size = sum(c["end"] - c["start"] for c in chunks)
        functions.append({"ea": r, "end": max(c["end"] for c in chunks), "name": name,
                          "demangled": None, "chunks": chunks, "size": size, "noreturn": False,
                          "thunk": False, "library": False, "frame_size": 0, "purged": 0})

    # Give the exception runtime the names eh_frames.py looks for.
    by_ea = {f["ea"]: f for f in functions}
    notes = name_eh_runtime(im, by_ea)

    imports = []
    for d in getattr(im.pe, "DIRECTORY_ENTRY_IMPORT", []):
        module = d.dll.decode().rsplit(".", 1)[0]
        for i in d.imports:
            imports.append({"module": module, "name": i.name.decode() if i.name else
                            ORDINALS.get((module.lower(), i.ordinal), f"ordinal_{i.ordinal}"),
                            "ordinal": i.ordinal or 0, "slot": i.address})

    inline = sorted({v for v in im.reloc.values() if im.in_code(v) and v not in seen})
    image = {
        "image_base": im.base, "pe_image_base": im.base, "exports": exports,
        "min_ea": im.base, "max_ea": im.base + im.pe.OPTIONAL_HEADER.SizeOfImage, "entry": entry,
        "segments": [{"name": s.Name.rstrip(b"\0").decode(), "start": im.base + s.VirtualAddress,
                      "end": im.base + s.VirtualAddress + s.Misc_VirtualSize,
                      "perm": (s.Characteristics >> 29) & 7,
                      "is_code": bool(s.Characteristics & 0x20000000)} for s in im.pe.sections],
        "imports": imports, "functions": functions,
        "switches": [{"ea": s, "function": owner.get(s, 0),
                      "targets": sorted({v for _, v in i["cells"]}), "jump_table": i["table"],
                      "elements": len(i["cells"]), "lowcase": 0}
                     for s, i in sorted(switches.items()) if i["cells"]],
        "code_pointers": [{"target": v, "from": a} for a, v in sorted(im.reloc.items()) if v in by_ea],
        "indirect_calls": [],
        "function_closure": {"inline_data": inline, "refused": sorted(bad),
                             "computed_jumps": sorted(computed),
                             "empty_tables": sorted(s for s, i in switches.items() if not i["cells"])},
    }
    json.dump(image, open(output, "w", encoding="utf-8"))

    total = sum(b - a for a, b in im.exec)
    covered = sum(f["size"] for f in functions)
    gaps = Counter()
    mark = bytearray(total and max(b for _, b in im.exec) - im.base)
    for f in functions:
        for c in f["chunks"]:
            mark[c["start"] - im.base:c["end"] - im.base] = b"\1" * (c["end"] - c["start"])
    for a in data:
        if a - im.base < len(mark):
            mark[a - im.base] = 1
    big = []
    for a, b in im.exec:
        for m in re.finditer(rb"\0+", bytes(mark[a - im.base:b - im.base])):
            s, e = a + m.start(), a + m.end()
            raw = im.mem[s - im.base:e - im.base]
            if raw.strip(b"\xcc\x90\x00"):
                gaps["bytes"] += e - s
                gaps["runs"] += 1
                big.append((e - s, hex(s), raw[:12].hex()))
    print(f"{path.replace(chr(92), '/').split('/')[-1]}: kuna seeds {len(kuna)}, functions {len(functions)}, "
          f"instructions {len(seen)}, late kuna-only {late}")
    print(f"  code bytes {covered:,} of {total:,}; unexplained non-padding {gaps['bytes']:,} in {gaps['runs']} runs")
    print("  largest gaps", sorted(big, reverse=True)[:12])
    print(f"  switches {len(switches)}, empty {len(image['function_closure']['empty_tables'])} "
          f"{[hex(x) for x in image['function_closure']['empty_tables'][:10]]}")
    print(f"  computed jumps {len(computed)} {[hex(x) for x in sorted(computed)[:30]]}")
    print(f"  undecodable {[hex(x) for x in sorted(bad)[:20]]}, overlapping instructions {overlap}")
    print(f"  stored pointers {len(set(im.reloc.values()) & seen)}, not code {len(inline)}")
    print("  EH runtime:", notes)


def name_eh_runtime(im, functions):
    """Identify MSVC 7.1 exception helpers by their fixed code bytes."""
    patterns = {
        "_except_handler3": rb"\x55\x8b\xec\x83\xec\x08\x53\x56\x57\x55\xfc\x8b\x5d\x0c\x8b\x45\x08\xf7\x40\x04\x06\x00\x00\x00",
        "_EH_prolog": rb"\x6a\xff\x50\x64\xa1\x00\x00\x00\x00\x50\x8b\x44\x24\x0c\x64\x89\x25",
        "?_JumpToContinuation@@": rb"\x55\x8b\xec(?:\x51|\x83\xec.)?.{0,40}?\x8b\x6d.\xff\xe0",
        "_SEH_prolog": rb"\x68....\x64\xa1\x00\x00\x00\x00\x50\x8b\x44\x24\x10\x89\x6c\x24\x10",
    }
    found = {}
    for ea, f in functions.items():
        raw = im.mem[ea - im.base:ea - im.base + min(f["size"], 160)]
        for name, pat in patterns.items():
            if re.match(pat, raw, re.S):
                f["name"] = name
                found.setdefault(name, []).append(hex(ea))
    return found


if __name__ == "__main__":
    main(*sys.argv[1:4])
