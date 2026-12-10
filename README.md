# ModNation Racers PC

A native PC version of ModNation Racers (PS3, version 1.11) for **Windows and Linux**, made from your own copy of
the game.

This repository holds no game files and no game code. The launcher builds the PC version on your PC, once, from
the copy you own: it translates the game's own executable to C and compiles it. That takes about 10 to 30
minutes and about 20 GB of free space.

## What you need

1. Your **ModNation Racers disc** (US, BCUS98167): a decrypted disc image (.iso) or the game folder from your own
   dump.
2. Your **1.11 update** package (UP9000-BCUS98167_00-MODNATIONKART002-A0111-V0200-PE.pkg).
3. Optionally a **PS3 system update file** (PS3UPDAT.PUP) for voice chat, if your disc copy doesn't carry one.

## Windows

Download `MNRLauncher.exe` from the [latest release](../../releases/latest) and run it. Its Setup page asks for the
files above, downloads the free llvm-mingw C compiler (about 200 MB, once) and builds the game.

## Linux (64-bit)

Download `MNRLauncher-linux-x64.tar.gz` from the [latest release](../../releases/latest), extract it somewhere you
own (no root needed) and run the launcher in it:

    tar -xzf MNRLauncher-linux-x64.tar.gz -C ~
    ~/MNRLauncher/MNRLauncher

`~/MNRLauncher/install-desktop.sh` adds it to your applications menu. The launcher updates itself in place, so
don't put the folder in /usr/bin or /opt.

To build and play the game you need clang (with lld), python3, the SDL3, shaderc and Vulkan development packages,
and a Vulkan driver for your graphics card. The launcher's Setup page checks them and shows the install command
for your distribution, for example:

- Fedora: `sudo dnf install clang lld python3 SDL3-devel libshaderc-devel vulkan-loader-devel vulkan-headers mesa-vulkan-drivers`
- Debian/Ubuntu: `sudo apt install clang lld python3 libsdl3-dev libshaderc-dev libvulkan-dev mesa-vulkan-drivers`
- Arch: `sudo pacman -S --needed clang lld python sdl3 shaderc vulkan-icd-loader vulkan-headers vulkan-radeon`
- openSUSE: `sudo zypper install clang lld python3 SDL3-devel shaderc-devel vulkan-devel libvulkan_radeon`

NVIDIA and Intel graphics: use the NVIDIA driver or `vulkan-intel` instead of the AMD driver package. Ubuntu 24.04
has no SDL3 package; use a newer release or build SDL3 yourself.

**Steam Deck (SteamOS)**: nothing to install. SteamOS has no compiler or header files and its system is read-only, so
Set up downloads the compiler and the libraries' headers for your SteamOS version (about 200 MB, from SteamOS's own
package server) into the launcher's install folder. No developer mode or sudo password is needed. Run the launcher
in Desktop Mode for setup.

## Playing

- **Online:** the launcher signs in with an RPCN account and plays on the MNR PC server (mnr.quackcraft.net) by
  default; another server can be entered under Settings > Online.
- **Creations:** browse the characters, karts and tracks shared on [MNR Revival](https://mnrrevival.derole.net)
  from the launcher's Creations page and download them into the game.
- **Controls:** Xbox controllers work without setup. Keys, wheels, pedals and other controllers can be bound under
  Settings > Controls.
- **Slow PC?** Add `MNR_LOW_DETAIL=1` under Settings > Advanced > Extra environment switches: single player then
  uses the game's own two-player split-screen detail (no shadows, grass or motion blur, shorter draw distances).
  `MNR_LOW_DETAIL=2` uses its three-player detail, lower still. The game needs a reasonably fast processor either
  way: the work of the PS3's own processors is now done by yours.

## Source

- `launcher/MNRLauncher.Avalonia`: the launcher (C#, Avalonia), the same on Windows and Linux.
  `launcher/MNRLauncher.Core`: its shared code (platform layer, setup, updater). `launcher/MNRLauncher.Core.Tests`:
  tests (`dotnet run --project launcher/MNRLauncher.Core.Tests`). `launcher/MNRSetupCli`: command-line setup.
  `launcher/linux`: the Linux package's files. Public edition:
  `dotnet publish -c Release -r win-x64|linux-x64 -p:Edition=Public` (needs the .NET 10 SDK).
  `launcher/MNRLauncher`: the previous launcher (WPF, Windows only).
- `re/recomp`: the PC runtime (C) and the recompiler (`ppu2c.py`, `spu2c.py`, `build.py --target windows|linux`).
  Direct3D 11 on Windows, Vulkan and SDL3 on Linux; how the port is put together is in
  [re/recomp/PORTING.md](re/recomp/PORTING.md) and [launcher/PORTING_LAUNCHER.md](launcher/PORTING_LAUNCHER.md).
- `re/functions_v111.tsv`: the game executable's function list. `re/mnr_race.profdata`: the build's play profile.
- `patches/patches_v111.txt`: data patches.
- `server/`: for people who host an online server: the PLGarage patch and how to set the server up
  ([server/README.md](server/README.md)). The launcher never downloads or changes these files.

## Credits

The Linux port (platform layer, Vulkan renderer, SDL3 front end and the Avalonia launcher) is by
[PlayingKarrde](https://github.com/PlayingKarrde). The creations you browse and download in the launcher come from
[MNR Revival](https://mnrrevival.derole.net), who run the community's creation archive and let this launcher use
it. The launcher's icons are Microsoft's Fluent System Icons (MIT
licence, see `launcher/MNRLauncher.Avalonia/THIRD_PARTY_NOTICES.txt`).

ModNation is a trademark of Sony Computer Entertainment America LLC. This project is not affiliated with or
endorsed by Sony.
