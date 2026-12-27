# Ninecraft

**English** | [简体中文](README.zh-CN.md)

A re-implementation of the Minecraft Pocket Edition launcher that runs the real
`libminecraftpe.so` of a Pocket Edition build on a desktop OS. This fork goes one
step further: **one single `ninecraft.exe` runs every build from 0.1 to 0.16.2**.
The engine is never recompiled — the exe maps the build you point it at, resolves
its symbols and patches the parts that assume a phone, at run time.

Main menu of a 0.15.10 install. The version string in the bottom-right corner is
read from the build itself, not from a compiled-in constant — the same exe shows
`v0.16.2`, `v0.13.2` or anything else you point it at:

![0.15.10 main menu](screenshots/0.15.10-menu.png)

Ingame on the same build:

| | |
|---|---|
| ![creative](screenshots/0.15.10-creative.png)<br>*0.15.10, fresh world in creative mode* | ![survival](screenshots/0.15.10-survival.png)<br>*0.15.10, survival — HUD, hotbar, health bar* |
| ![terrain](screenshots/0.15.10-terrain.png)<br>*0.15.10, generated terrain, river and cliffs* | ![options](screenshots/0.13.2-options.png)<br>*0.13.2, graphics options page* |

## What this fork adds

- One executable for all versions, selected at start-up by the build's own
  version string. No per-version binaries.
- Symbol-level compatibility layer for 0.12 – 0.16 (Android x86 builds that keep
  their exports) instead of raw offsets only.
- Desktop input on a touch-only engine: mouse look, hotbar wheel, WASD/space/
  shift, chat with a real text box and IME, menu scrolling with the wheel.
- `options.txt` read/write for every version, including the control-scheme flag
  (`ctrl_usetouchscreen`), so touch UI and keyboard/mouse UI can be switched.
- Localization driven by the APK's own `.lang` tables, plus a fallback layer for
  builds whose resource pack ships no language files.
- Audio path for the FSB5 banks these builds use, replacing the missing FMOD
  runtime.

## Requirements

You need the **decrypted/plain files of a Pocket Edition APK** (the same versions
the original Ninecraft supports). For every version keep a directory containing:

```
<version>/
  lib/x86/libminecraftpe.so      # the engine, 32-bit x86
  assets/                        # from the APK
  res/                           # from the APK
```

`tools/extract.sh <file.apk>` unpacks `assets/`, `res/` and `lib/` into the
current directory, which is exactly that layout.

## Running

```
ninecraft.exe --game <version dir> --home <save dir>
```

| Argument | Meaning |
|---|---|
| `--game <dir>` | directory holding `lib/x86/libminecraftpe.so`, `assets/`, `res/` |
| `--home <dir>` | where `options.txt` and the `games/` worlds live (defaults to the game dir) |

Without arguments the exe looks in its own directory. The first start creates
`options.txt`; the control scheme, GUI scale, language and render distance are
all stored there, so a version keeps the settings you gave it.

## Version support

| Builds | State |
|---|---|
| 0.1 – 0.11.1 | Playable. Input, UI and audio follow the original desktop-era behaviour (this is the reference the newer builds are matched against). |
| 0.12.1 – 0.13.2 | Playable. Language screen, world creation, touch/desktop switch and scrolling are handled by the symbol layer. |
| 0.14.x | Playable; 0.14.3 is the verified baseline (desktop UI, server join, options round-trip). |
| 0.15.x, 0.16.x | Runs and renders worlds. Remaining work is UI polish on these two families (a few screens, scroll behaviour, audio edge cases). |

Anything older than 0.1 or a build whose `libminecraftpe.so` was stripped of its
exports is out of scope — the patching layer needs symbols to hold on to.

## Building

### Windows — MinGW32 (what the shipped binary uses)

Requires MinGW32 (or LLVM-MinGW), CMake, Python and Git; after installing Python
run `pip install jinja2`.

```
.\compile.bat
```

Result: `build-win32\ninecraft\ninecraft.exe`.

### Windows — Visual Studio 2022 Build Tools

```
.\compile-msvc.bat
```

Result: `build-win32\ninecraft\Debug\ninecraft.exe`.

### Linux

```
make build-i686     # x86_64 host, 32-bit target
make build-arm      # armhf target
```

Result: `build-i686/ninecraft/ninecraft` or `build-arm/ninecraft/ninecraft`.
Dependencies for Debian/Ubuntu, Arch, Alpine and Fedora are the usual 32-bit
X11/OpenAL/GL development packages plus `python3-jinja2`.

### Nix

```
nix --extra-experimental-features "nix-command flakes" shell --impure
```

## Repository layout

```
CMakeLists.txt          top-level build: glad, zlib, ancmp, SDL2, ninecraft
compile.bat             MinGW32 build script
compile-msvc.bat        Visual Studio 2022 build script
Makefile                Linux i686 / arm cross builds
cmake/                  cross toolchain files
ninecraft/
  include/              public headers (adapter, version ids, gfx, audio, input)
  src/
    main.c              entry point, argument handling, frame loop, host input
    compat_extra.c      per-version compatibility layer (input, UI, i18n, options)
    probe_patch.c       symbol probing and code patching of the loaded engine
    adapter.c           version table: offsets and capabilities per build
    platform_modern.c   AppPlatform for the newer builds
    gfx/                EGL/GLES bridge onto desktop GL
    audio/              FSB5 decoding and the FMOD shim
    input/              keyboard, mouse, multitouch
    android/            the bionic pieces the engine expects (strings, vectors)
    patch/              detour helpers
    mods/               optional in-process mods
  tests/                adapter self-test
tools/                  apk extraction, LAA flagging
stb/ zlib/ glad/ ancmp/ SDL/    vendored third-party sources
```

## Debug switches

The build carries optional diagnostics, all off by default; they are only useful
when tracing a version-specific problem. A few of them:

| Variable | Effect |
|---|---|
| `NINE_FPS` | print a frame counter |
| `NINE_PROF` | per-frame timing breakdown (update / render / tail) |
| `NINE_NOI18N` | keep the engine's own translation path |
| `NINE_LOCDBG` | trace localization lookups |
| `NINE_WHEELDBG` | trace wheel-to-scroll translation in menus |
| `NINE_UI_SCALE` | force a GUI scale |
| `NINE_NOHOOKS` | skip all detours (useful to bisect a crash) |

## Third-party code

SDL2 (zlib licence), zlib, stb, glad and ancmp are vendored in this tree, so a
plain clone builds without submodules. The engine binaries themselves are **not**
included: bring your own APK files.

## License and credits

MIT, see [LICENSE](LICENSE). Original Ninecraft by MFDGaming and the
MCPI-Revival contributors; the multi-version patching layer, desktop input and
audio shim in this fork are additional work on top of it. Minecraft is a
trademark of Mojang; no game assets are distributed here.
