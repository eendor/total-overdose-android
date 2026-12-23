"""Check an export: is any address outside the lifted code still referenced?
Usage: python -I tools/audit_export.py BIN image.json"""
import bisect, json, struct, sys
import pefile
from capstone import CS_ARCH_X86, CS_MODE_32, Cs
pe = pefile.PE(sys.argv[1], fast_load=True); pe.parse_data_directories([5])
im = json.load(open(sys.argv[2])); base = im["image_base"]; mem = bytes(pe.get_memory_mapped_image())
ch = sorted((c["start"], c["end"]) for f in im["functions"] for c in f["chunks"]); st = [c[0] for c in ch]
def cov(a):
    i = bisect.bisect_right(st, a) - 1
    return i >= 0 and a < ch[i][1]
ex = [(s["start"], s["end"]) for s in im["segments"] if s["is_code"]]
code = lambda v: any(a <= v < b for a, b in ex)
md = Cs(CS_ARCH_X86, CS_MODE_32)
fromdata, fromcode, fromgap = [], [], 0
for b in pe.DIRECTORY_ENTRY_BASERELOC:
    for e in b.entries:
        if e.type != 3: continue
        a = base + e.rva; v = struct.unpack_from("<I", mem, e.rva)[0]
        if not code(v) or cov(v): continue
        if not code(a): fromdata.append((a, v))
        elif cov(a):
            i = bisect.bisect_right(st, a) - 1
            for x in md.disasm(mem[ch[i][0]-base:ch[i][1]-base], ch[i][0]):
                if x.address <= a < x.address + x.size:
                    fromcode.append((x.address, x.mnemonic, x.op_str, v)); break
        else: fromgap += 1
odd = [r for r in fromcode if "[" not in r[2]]
print(sys.argv[1].split("/")[-1], "uncovered refs: from data", len(fromdata), "from lifted code", len(fromcode), "of which not memory reads", len(odd), "from uncovered", fromgap)
print("  data:", [(hex(a), hex(v)) for a, v in fromdata[:12]]); print("  odd:", [(hex(r[0]), r[1], r[2]) for r in odd[:12]])
for ea in im["function_closure"]["computed_jumps"]:
    x = next(md.disasm(mem[ea-base:ea-base+16], ea, 1)); 
    if "[" not in x.op_str: print("  computed", hex(ea), x.mnemonic, x.op_str)
