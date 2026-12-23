"""Make the launcher icon from the user's own TOD.exe: python -I tools/extract_icon.py TOD.exe RES_DIR
Writes drawable-xxxhdpi/tod_launcher_art.png. The output is generated, never shipped in the source tree."""
import io, pathlib, struct, sys
import pefile
from PIL import Image
pe = pefile.PE(sys.argv[1]); icons = {}; group = None
for kind in pe.DIRECTORY_ENTRY_RESOURCE.entries:
    for item in kind.directory.entries if kind.id in (3, 14) else ():
        d = item.directory.entries[0].data.struct; data = pe.get_data(d.OffsetToData, d.Size)
        if kind.id == 3: icons[item.id] = data
        elif group is None: group = data
size, number = max((struct.unpack_from("<I", group, 6 + 14 * i + 8)[0], struct.unpack_from("<H", group, 6 + 14 * i + 12)[0])
                   for i in range(struct.unpack_from("<H", group, 4)[0]))
w, h, bpp = (struct.unpack_from("<I", icons[number], 4)[0], struct.unpack_from("<I", icons[number], 8)[0] // 2,
             struct.unpack_from("<H", icons[number], 14)[0])
ico = struct.pack("<HHHBBBBHHII", 0, 1, 1, w, h, 0, 0, 1, bpp, len(icons[number]), 22) + icons[number]
art = Image.open(io.BytesIO(ico)).convert("RGBA")
# Whole-pixel upscale keeps the 32-pixel artwork crisp; adaptive icons show the middle 72 of 108.
canvas = Image.new("RGBA", (432, 432), (0, 0, 0, 0)); scale = 256 // max(art.size)
art = art.resize((art.width * scale, art.height * scale), Image.NEAREST)
canvas.paste(art, ((432 - art.width) // 2, (432 - art.height) // 2), art)
out = pathlib.Path(sys.argv[2]) / "drawable-xxxhdpi"; out.mkdir(parents=True, exist_ok=True)
canvas.save(out / "tod_launcher_art.png")
