"""Print IDA pseudocode from build/ida: idaq.py fn ADDR... | grep REGEX [max]"""
import bisect, re, sys
D = str(__import__("pathlib").Path(__file__).resolve().parents[1] / "build/ida") + "/"
d = open(D + "tod.c", "rb").read()
fn = [(m.start(), int(m.group(1), 16)) for m in re.finditer(rb"(?m)^//@([0-9a-f]+)\r?$", d)]
at = [p for p, _ in fn]; by = sorted((ea, i) for i, (_, ea) in enumerate(fn))
def text(i): return d[at[i]:at[i + 1] if i + 1 < len(at) else len(d)].decode("utf-8", "replace").replace("\r", "")
if sys.argv[1] == "fn":
    for a in sys.argv[2:]:
        i = by[bisect.bisect_right(by, (int(a, 16), 1 << 40)) - 1][1]
        t = text(i); print(re.sub(r"(?m)^  [^=;(]*; // .*\n", "", t))
else:
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 60
    for m in re.finditer(rb"(?m)^.*(?:" + sys.argv[2].encode() + rb").*$", d):
        if not n: break
        n -= 1; print("%x: %s" % (fn[max(0, bisect.bisect_right(at, m.start()) - 1)][1], m.group().decode("utf-8", "replace").strip()[:200]))
