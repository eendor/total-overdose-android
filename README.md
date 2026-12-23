# Total Overdose for Android

An unofficial ARM64 Android port of the PC game *Total Overdose* (2005), made by static recompilation: the
x86 code of `TOD.exe` is translated to C ahead of time and compiled for ARM64. A runtime written for this
project provides the parts of Windows the game uses: Win32, Direct3D 9 on OpenGL ES 3, DirectSound on
OpenSL ES, and DirectInput fed by touch controls.

**Private repository.** The source here contains no game data, but the APK in Releases has the full game
inside. It is for the owner's own use: do not make this repository public or pass the APK on.

## Play

Needs a 64-bit ARM phone with Android 7.0 or later and OpenGL ES 3, and about 2 GB of free space.

Install the APK from [Releases](../../releases) and start it. The game files are inside; nothing else to copy.
Installing needs about 4 GB free for a moment, because the phone keeps the download and the installed copy.

An APK you build yourself has no game files. Open it, tap **Choose game folder** and pick your PC folder with
`TOD.exe`, or make a package as below.

Only one version of the game works, because the translated code must match it. SHA-256 of `TOD.exe`:

    84c2d453acd1c0a0c70e30401e7ddf5add02e39b3b1455ef2456338bdfc6ec30

Uninstalling the app also deletes the saves, unless you choose to keep its data.

### Make a package

`tools/make_package.py` packs your own copy into an OBB that the app reads directly, plus a single XAPK:

    python -I tools/make_package.py --game "<folder with TOD.exe>" --apk <apk> --out dist

It reads the version from the `output-metadata.json` Gradle writes next to the APK. Put the OBB in
`Android/obb/org.totaloverdose.recomp/` on the phone.
Add `--bundle <SDK build-tools folder>` to get one ordinary APK with your game files inside instead.
Do not share any of these files: they contain the game.

## Controls

| | |
|---|---|
| Move | fixed stick, lower left |
| Look | drag anywhere else |
| Fire | **FIRE**; on foot the view turns to the nearest visible enemy while it is held |
| Doors, pick-ups, ladders, getting into cars | **USE/ENTER** |
| Drive | arrows to steer, **GAS**, **REVERSE**, **BRAKE**, **DRIFT** |
| Leave a car | **GET OUT**, or **LEAP OUT** for the stunt jump |
| Skip a video, cutscene or message | tap anywhere |
| Look speed | tap **LOOK SPEED** at the top right of any menu |

## Status

Played on one phone (Mali-G76, Android 16): menus, videos, on-foot and driving sections work, mostly at
60 FPS. The whole game has not been played through.

- The sequence after dying takes about 18 seconds and cannot be skipped.
- Loading a new area can cause short hitches.
- Aim assist does not work while driving.
- The XAPK has not been tried with an installer app.

Logs are in `Android/data/org.totaloverdose.recomp/files/logs/`. Attach them when you report a problem.

## Build

The translated game code is not in this repository; you generate it from your own `TOD.exe`,
`DieselPowerImplementation.dll` and `binkw32.dll`. Needs Python 3 with `capstone`, `pefile` and `Pillow`,
PowerShell 7, JDK 17 and the Android SDK with NDK 28.2.13676358 (`ANDROID_HOME` set). There is no
one-step script yet. In order:

1. Export each program's functions to JSON (`tools/kuna_export.py`), and find its entry points
   (`recomp/gen_entrypoints.py`).
2. Translate each to C with `recomp/recompile.py`, then write the tables with `recomp/gen_tables.py`.
3. `pwsh recomp/build_recomp.ps1` compiles that C to `build/recomp/librecomp.a`.
4. `cd app && ./gradlew assembleRelease` builds the app. It is signed with your local debug key.

| | |
|---|---|
| `recomp/*.py` | x86 to C translator |
| `recomp/runtime/` | Windows, Direct3D, sound and input runtime |
| `app/` | Android app and touch controls |
| `harness/` | desktop build and instruction tests against real x86 execution |

## Legal

Not affiliated with or endorsed by the game's developers, publishers or rights holders. *Total Overdose*
and its assets belong to their owners.
