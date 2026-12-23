"""Build the Linux x86-64 harness (run inside WSL/Linux): python3 harness/build_host.py [--asan]

Generated code and runtime are the same sources the Android build uses.
Objects live outside the project so the slow Windows mount is only read.
"""
import argparse, pathlib, subprocess, sys
ROOT = pathlib.Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser(); ap.add_argument("--out", default=str(pathlib.Path.home() / ".cache/tod-harness"))
ap.add_argument("--opt", default="-O1"); ap.add_argument("-k", action="store_true", help="keep going")
a = ap.parse_args()
out = pathlib.Path(a.out); out.mkdir(parents=True, exist_ok=True)
rec, run = ROOT / "build/recomp", ROOT / "recomp/runtime"
gen = sorted((rec / "src").glob("*.c")) + sorted((rec / "modules").glob("*/src/*.c"))
runtime = [p for p in sorted(run.glob("*.c")) if p.name != "recomp_main.c"]
host = [ROOT / "harness/null_audio.c", ROOT / "harness/tod_host.c"]
esc = lambda p: str(p).replace("$", "$$").replace(" ", "$ ").replace(":", "$:")
inc = " ".join(f'"-I{d}"' for d in (ROOT / "harness/shim", rec / "src", run))
flags = f"--target=x86_64-linux-gnu -D_GNU_SOURCE -DRECOMP_HOST -DPTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP={{{{{{0,0,0,0,1}}}}}} -Wno-int-conversion -g1 -ffp-contract=off -fno-strict-aliasing -fwrapv -w {inc}"
lines = [f"flags = {flags}", "rule cc", "  command = clang-18 $opt $flags -MMD -MF $out.d -c \"$src\" -o $out",
         "  depfile = $out.d", "  deps = gcc", "  description = CC $out",
         "rule link", "  command = clang-18 -fuse-ld=lld-18 -rdynamic @$out.rsp -o $out -lEGL -lGLESv2 -lm -ldl -lpthread",
         "  rspfile = $out.rsp", "  rspfile_content = $in"]
objs = []
# Strong runtime definitions come before the generated weak import stubs.
for src, opt in [(p, "-O1 -Werror=implicit-function-declaration") for p in runtime + host] + [(p, a.opt) for p in gen]:
    o = f"{src.stem}.o"; objs.append(o)
    lines += [f"build {o}: cc {esc(src)}", f"  src = {src}", f"  opt = {opt}"]
diff = ROOT / "harness/difftest.c"
lines += [f"build difftest.o: cc {esc(diff)}", f"  src = {diff}", "  opt = -O1"]
lines += [f"build tod_host: link {' '.join(objs)}",
          f"build tod_diff: link {' '.join(o for o in objs if o != 'tod_host.o')} difftest.o",
          "default tod_host tod_diff", ""]
text = "\n".join(lines); nin = out / "build.ninja"
if not nin.exists() or nin.read_text() != text: nin.write_text(text)
sys.exit(subprocess.call(["ninja", "-C", str(out)] + (["-k", "0"] if a.k else [])))
