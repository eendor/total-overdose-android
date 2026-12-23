"""Generate the merged dispatch, import, module and NLS tables for all images.

  python -I recomp/gen_tables.py --game-dir "<game folder>"
"""
import argparse, pathlib, subprocess, sys
HERE = pathlib.Path(__file__).resolve().parent
REC = HERE.parent / "build" / "recomp"
MODULES = ["DieselPowerImplementation.dll", "binkw32.dll"]
ap = argparse.ArgumentParser(); ap.add_argument("--game-dir", type=pathlib.Path, required=True)
game = ap.parse_args().game_dir
src, image = REC / "src", REC / "game.json"
def run(script, *args):
    subprocess.run([sys.executable, "-I", str(HERE / script), *map(str, args)], check=True)
dispatch, imports, modules = [], ["--guest-module", "TOD", "--guest-module", "TOD.exe"], []
for name in MODULES:
    d = REC / "modules" / pathlib.Path(name).stem
    dispatch += ["--module", d / "image.json", d / "src/emitted_entries.json"]
    imports += ["--module", d / "image.json", "--guest-module", name]
    modules += ["--module", name, d / "image.json", game / name]
nls = src / "recomp_nls_data.c"
if not nls.exists(): run("gen_nls.py", nls)
run("gen_dispatch.py", image, src, "--entries", src / "emitted_entries.json", *dispatch)
run("gen_imports.py", image, src, *imports)
run("gen_modules.py", src, "--exe", image, "--exe-file", game / "TOD.exe", *modules)
