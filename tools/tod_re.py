"""Query helper over the kuna export: re.py str REGEX | fn ADDR... | xref ADDR | dis ADDR [n]"""
import json, re, struct, sys, bisect
import pefile
from capstone import CS_ARCH_X86, CS_MODE_32, Cs
import os, pathlib
P = pathlib.Path(__file__).resolve().parents[1].as_posix() + "/"
# Folder with TOD.exe; by default the PC install next to this project.
GAME = os.environ.get("TOD_GAME", P + "../Program Files/Eidos/Total Overdose")
pe = pefile.PE(GAME + "/TOD.exe", fast_load=True)
B = 0x400000; mem = bytes(pe.get_memory_mapped_image())
im = json.load(open(P + "build/recomp/game.json"))
ch = sorted((c["start"], c["end"], f["ea"]) for f in im["functions"] for c in f["chunks"]); st = [c[0] for c in ch]
def owner(a):
    i = bisect.bisect_right(st, a) - 1
    return ch[i][2] if i >= 0 and a < ch[i][1] else None
pe.parse_data_directories([5])
rel = [(B + e.rva, struct.unpack_from("<I", mem, e.rva)[0]) for b in pe.DIRECTORY_ENTRY_BASERELOC for e in b.entries if e.type == 3]
def refs(v, span=1): return [(hex(a), hex(owner(a) or 0)) for a, t in rel if v <= t < v + span]
def calls(v):
    out = []
    for m in re.finditer(rb"[\xe8\xe9]", mem[0x1000:0x5b3000]):
        a = 0x1000 + m.start()
        if (struct.unpack_from("<i", mem, a + 1)[0] + a + 5) & 0xffffffff == v - B and owner(a + B): out.append((hex(a + B), hex(owner(a + B))))
    return out
cmd, *a = sys.argv[1:]
if cmd == "str":
    for m in re.finditer(rb"[\x20-\x7e\t\n]{3,}", mem):
        s = m.group().decode()
        if re.search(a[0], s): 
            r = refs(B + m.start(), len(s)); print(hex(B + m.start()), repr(s[:110]), r[:8])
elif cmd == "xref":
    for x in a: print(x, "data", refs(int(x, 16))[:40], "calls", calls(int(x, 16))[:40])
elif cmd == "dis":
    md = Cs(CS_ARCH_X86, CS_MODE_32); x = int(a[0], 16); n = int(a[1]) if len(a) > 1 else 60
    for i in md.disasm(mem[x - B:x - B + n * 8], x, n): print(hex(i.address), i.mnemonic, i.op_str)
elif cmd == "fn":
    ix = {}
    for l in open(P + "build/kuna/tod_project/index.jsonl", encoding="utf-8"):
        try: r = json.loads(l); ix[r["addr"] if isinstance(r["addr"], int) else int(str(r["addr"]), 16)] = r
        except Exception: pass
    import glob
    f = open(glob.glob(P + "build/kuna/tod_project/*.c")[0], "rb")
    for x in a:
        r = ix.get(owner(int(x, 16)) or int(x, 16))
        if not r: print(x, "not exported yet"); continue
        f.seek(r["c_offset"]); print(f.read(r["c_len"]).decode("utf-8", "replace"))
