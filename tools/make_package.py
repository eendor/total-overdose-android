"""Build the installable package from your own copy of the game.

    python -I tools/make_package.py --game "<folder with TOD.exe>" --apk <apk> --out dist

Writes to --out:
  TotalOverdose-<version>.apk
  main.<versionCode>.org.totaloverdose.recomp.obb   the game's data, stored uncompressed
  TotalOverdose-<version>.xapk                      both in one file, for an XAPK installer

With --bundle <build-tools folder> it writes only TotalOverdose-<version>-with-game.apk: one
ordinary APK with the data inside, signed with the local debug key.

The OBB, XAPK and bundled APK contain the game itself: they are for your own devices only.
"""
import argparse, hashlib, json, os, pathlib, shutil, subprocess, sys, zipfile

PACKAGE = "org.totaloverdose.recomp"
EXE_SHA256 = "84c2d453acd1c0a0c70e30401e7ddf5add02e39b3b1455ef2456338bdfc6ec30"
# TotalOverdose.exe is the PC launcher and is not used.
FILES = ["TOD.exe", "DieselPowerImplementation.dll", "binkw32.dll", "dpconfig.dpc", "blocks.naz",
         "sounds.naz", "uk_sounds.naz", "de_sounds.naz", "es_sounds.naz", "fr_sounds.naz",
         "it_sounds.naz", "videos00.naz", "videos01.naz"]


def store(archive, source, name):
    info = zipfile.ZipInfo(name, (2005, 8, 22, 0, 0, 0))
    info.external_attr = 0o644 << 16
    info.file_size = source.stat().st_size
    with open(source, "rb") as src, archive.open(info, "w") as dst:
        shutil.copyfileobj(src, dst, 1 << 22)


def bundle(a, version):
    out = a.out / f"TotalOverdose-{version}-with-game.apk"
    plain, aligned = out.with_suffix(".tmp1"), out.with_suffix(".tmp2")
    shutil.copyfile(a.apk, plain)
    with zipfile.ZipFile(plain, "a", zipfile.ZIP_STORED) as z:
        for name in FILES:
            store(z, a.game / name, "assets/game/" + name)
    ext, bat = (".exe", ".bat") if os.name == "nt" else ("", "")
    subprocess.run([a.bundle / f"zipalign{ext}", "-f", "-P", "16", "4", plain, aligned], check=True)
    plain.unlink()
    subprocess.run([a.bundle / f"apksigner{bat}", "sign", "--min-sdk-version", "24", "--v1-signing-enabled", "false",
                    "--v4-signing-enabled", "false", "--ks", pathlib.Path.home() / ".android/debug.keystore",
                    "--ks-pass", "pass:android", aligned], check=True)
    aligned.replace(out)
    print(f"{out.stat().st_size:>12}  {out}")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--game", type=pathlib.Path, required=True)
    p.add_argument("--apk", type=pathlib.Path, required=True)
    p.add_argument("--out", type=pathlib.Path, required=True)
    p.add_argument("--bundle", type=pathlib.Path, help="Android SDK build-tools folder")
    a = p.parse_args()
    meta = json.loads((a.apk.parent / "output-metadata.json").read_text())["elements"][0]
    code, version = meta["versionCode"], meta["versionName"]
    if hashlib.sha256((a.game / "TOD.exe").read_bytes()).hexdigest() != EXE_SHA256:
        sys.exit("TOD.exe is a different version from the one this port was made from")
    missing = [f for f in FILES if not (a.game / f).is_file()]
    if missing:
        sys.exit("missing: " + ", ".join(missing))
    a.out.mkdir(parents=True, exist_ok=True)
    if a.bundle:
        return bundle(a, version)
    apk = a.out / f"TotalOverdose-{version}.apk"
    obb = a.out / f"main.{code}.{PACKAGE}.obb"
    xapk = a.out / f"TotalOverdose-{version}.xapk"
    shutil.copyfile(a.apk, apk)

    part = obb.with_suffix(".part")
    with zipfile.ZipFile(part, "w", zipfile.ZIP_STORED) as z:
        for name in FILES:
            store(z, a.game / name, name)
    # Compare every byte with the original before it replaces anything.
    with zipfile.ZipFile(part) as z:
        for name in FILES:
            with z.open(name) as packed, open(a.game / name, "rb") as original:
                while True:
                    left, right = packed.read(1 << 22), original.read(1 << 22)
                    if left != right:
                        sys.exit(f"{name} differs in the package")
                    if not left:
                        break
    part.replace(obb)

    where = f"Android/obb/{PACKAGE}/{obb.name}"
    manifest = {"xapk_version": 2, "package_name": PACKAGE, "name": "Total Overdose",
                "version_code": str(code), "version_name": version, "min_sdk_version": "24",
                "target_sdk_version": "35", "total_size": apk.stat().st_size + obb.stat().st_size,
                "split_apks": [{"file": f"{PACKAGE}.apk", "id": "base"}],
                "expansions": [{"file": where, "install_location": "EXTERNAL_STORAGE", "install_path": where}]}
    part = xapk.with_suffix(".part")
    with zipfile.ZipFile(part, "w", zipfile.ZIP_STORED) as z:
        z.writestr("manifest.json", json.dumps(manifest))
        store(z, apk, f"{PACKAGE}.apk")
        store(z, obb, where)
    part.replace(xapk)
    for f in (apk, obb, xapk):
        print(f"{f.stat().st_size:>12}  {f}")


main()
