"""Convert /tmp/*.ppm harness shots to one contact sheet: shots.py OUT.png A.ppm B.ppm ..."""
import sys, zlib, struct
def ppm(p):
    d = open(p, "rb").read(); f = d.split(b"\n", 3); w, h = map(int, f[1].split()); return w, h, f[3]
scale = 3; tiles = []
for p in sys.argv[2:]:
    w, h, d = ppm(p); W, H = w // scale, h // scale
    tiles.append((W, H, [b"".join(d[3 * ((y * scale) * w + x * scale):][:3] for x in range(W)) for y in range(H)]))
cols = min(2, len(tiles)); W, H = tiles[0][0], tiles[0][1]; rows = []
for r in range(0, len(tiles), cols):
    group = tiles[r:r + cols]
    for y in range(H): rows.append(b"\0" + b"".join(t[2][y] for t in group) + b"\0" * (3 * W * (cols - len(group))))
c = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + c(b"IHDR", struct.pack(">IIBBBBB", W * cols, len(rows), 8, 2, 0, 0, 0)) + c(b"IDAT", zlib.compress(b"".join(rows))) + c(b"IEND", b""))
