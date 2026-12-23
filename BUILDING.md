# Building by hand

The launcher's Setup page does all of this for players. These are the same steps by hand, for working on the code.

## What you need

| | Windows | Linux | macOS (experimental) |
|---|---|---|---|
| C compiler | llvm-mingw **20261006, ucrt, x86_64** ([release](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261006), `llvm-mingw-20261006-ucrt-x86_64.zip`) | clang and lld | Apple's Command Line Tools (`xcode-select --install`) |
| Libraries | none | SDL3, shaderc and the Vulkan headers and loader (development packages) | SDL3, shaderc and MoltenVK |
| Python | 3.10 or newer, standard library only | the same | the same |
| .NET SDK | 10 (only for the launcher) | the same | the same |

On Linux and macOS the launcher's Setup downloads a kit with the compiler (Linux) and libraries; for your own
compiler, set `$CC`. `launcher/linux/build_kit.sh` builds the Linux kit.

Plus your own copy of the game: a disc and that disc's 1.11 update package.

| Disc | Update package | SHA-256 of its EBOOT.elf (step 1) |
|---|---|---|
| US, BCUS98167 | `UP9000-BCUS98167_00-MODNATIONKART002-A0111-V0200-PE.pkg` | `1da79f0955289357ec36a5684085009b549f1da8bb390e304d27dd7796d4c3b2` |
| European, BCES00764 | `EP9000-BCES00764_00-MODNATIONKART002-A0111-V0200-PE.pkg` | `7f8465fa887bb131a6ab6833bfbe75bd51c9f7bfc133e4bb4456bab9996d9831` |
| European, BCES00701 | `EP9000-BCES00701_00-MODNATIONKART002-A0111-V0200-PE.pkg` | `73e06d48b260a12b8c308d11a9d8450ee419cb91c3c625d7a86c205adf729c04` |

## Folder layout

`build.py` finds everything relative to the repository folder (called `MNR` below):

```
MNR/
  tools/llvm-mingw-20261006-ucrt-x86_64/bin/clang.exe    <- Windows: unzip llvm-mingw here (the exact folder name matters)
  re/bin_v111/EBOOT.elf                                  <- the decrypted 1.11 executable (step 1)
  re/functions_v111.tsv, re/mnr_race.profdata            (in the repository)
  re/recomp/                                             (in the repository: runtime + recompiler)
  extracted/PS3_GAME/, hdd0/game/<title id>/             <- game data, only needed to run the game
```

`tools/`, `re/bin_v111/`, `extracted/`, `hdd0/`, `firmware/` and the build output must never be committed.

## 1. The game's executable (EBOOT.elf)

The command-line setup copies the disc to `extracted/`, installs the update to `hdd0/` and writes
`re/bin_v111/EBOOT.elf`, on any system. From the repository folder:

```
dotnet run --project launcher/MNRSetupCli -- --root . --disc "ModNation Racers.iso" --update "<1.11 update>.pkg"
```

The launcher's Setup page does the same (start it with `MNR_ROOT` set to this folder).

## 2. The game

From `re/recomp` (on Linux and macOS, `python3`):

```
python -I build.py --game v111 --regen --lto --pgo-use ../mnr_race.profdata
```

The result is `out_v111/mnr.exe` on Windows and `out_v111_linux/mnr` on Linux; the other targets' folders end in
`_linux_arm64`, `_macos_arm64` and `_macos_x64`. The first build takes about 10 to 30 minutes on a desktop PC:

1. `ppu2c.py` translates EBOOT.elf to C (`recomp_*.c` in the output folder, about 150 MB);
2. `spu2c.py` translates the SPU programs (first build only, or with `--spu`);
3. clang compiles everything, then links with ThinLTO (with less than 4 GB of memory free it leaves ThinLTO out).

Later builds only recompile what changed. `--regen` rewrites only the generated files whose contents changed, so it is
cheap to always pass.

| Option | What it does |
|---|---|
| `--target T` | `windows`, `linux`, `linux-arm64`, `macos-arm64` or `macos-x64` (default: this system; the last three are experimental) |
| `--lto` | cross-file optimisation (ThinLTO): faster races; release builds use it |
| `--pgo-use FILE` | profile-guided optimisation, with the shipped play profile `../mnr_race.profdata` |
| `--march M` | `auto` (default: x86-64-v3 when this PC has AVX2 and FMA, else x86-64-v2), `x86-64-v2` or `x86-64-v3`. A build for other PCs must be `x86-64-v2` |
| `--host-only` | compile only the runtime's own C files, as a quick check: no game files needed, no link. `--errors N` limits the lines per file |
| `--jobs N` | compile with N threads (default: all) |
| `--opt O1` | another optimisation level (default O2) |
| `--exe NAME` | a different output name (to build while the game is running) |
| `--spu` | translate the SPU programs again |
| `--trace` | keep a per-thread call history for crash dumps (slower) |
| `--pgo-gen` | an instrumented build for making a new profile (below) |

Without `--lto` and `--pgo-use` you get a plain build: quicker to link, slower game, fine while debugging. Switching
between the kinds rebuilds every object once.

How the runtime is put together (platform layer, renderers): [re/recomp/PORTING.md](re/recomp/PORTING.md).

### A new play profile (optional)

On Windows, from `re\recomp`:

```bat
python -I build.py --game v111 --pgo-gen --exe mnr_pgogen.exe
rem play (or run a test) with MNR_PGO_EXIT_AFTER=<seconds>: it writes re\mnr.profraw and exits
..\..\tools\llvm-mingw-20261006-ucrt-x86_64\bin\llvm-profdata.exe merge -o ..\mnr_race.profdata ..\mnr.profraw
python -I build.py --game v111 --lto --pgo-use ..\mnr_race.profdata
```

## 3. The launcher

```
dotnet build launcher/MNRLauncher.Avalonia -c Release -p:Edition=Public
```

The result is in `launcher/MNRLauncher.Avalonia/bin/Public/Release`. As released, a single self-contained file:

```
dotnet publish launcher/MNRLauncher.Avalonia -c Release -p:Edition=Public -r win-x64 -o out
```

(`linux-x64` and `linux-arm64` too.) The macOS apps have to be made on a Mac:
`.github/workflows/mac-launcher.yml` does it. `python launcher/mac_pack.py <version> <folder>` makes the same
app on any system, signature included.

Without `-p:Edition=Public` you get the private edition, which downloads a prebuilt game from a private repository. The
two keep separate `obj`/`bin` folders and settings.

Tests (they need no game files): `dotnet run --project launcher/MNRLauncher.Core.Tests -c Release`.

## 4. Running

Through the launcher, which sets the environment and starts the game. By hand, on Windows:

```bat
set MNR_ROOT=C:\path\to\MNR
MNR\re\recomp\out_v111\mnr.exe MNR\re\bin_v111\EBOOT.elf --boot
```

Logs go to `MNR/logs`. All environment variables: [ENV_FLAGS.md](ENV_FLAGS.md).

## 5. Checks on GitHub

`.github/workflows/ci.yml` compiles the runtime with `--host-only` for the Linux and macOS targets, runs the launcher's
tests and builds the launcher.
