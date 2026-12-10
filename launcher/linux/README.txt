ModNation Racers PC launcher for Linux (public edition)
=======================================================

This archive holds the launcher only. It contains no game files: the launcher builds the PC version on your PC
from your own copy of ModNation Racers (see the project page).

Install (no root needed)
  1. Extract this archive anywhere you can write to, for example your home folder:
         tar -xzf MNRLauncher-linux-x64.tar.gz -C ~
     This creates the folder ~/MNRLauncher.
  2. Run  ~/MNRLauncher/MNRLauncher
  3. Optional: ~/MNRLauncher/install-desktop.sh adds it to your applications menu.

The launcher updates itself: it replaces the MNRLauncher file in this folder (so keep the folder somewhere you own;
do not put it in /usr/bin or /opt). You can delete MNRLauncher.old if one is left behind.

Requirements
  The launcher itself needs a 64-bit Linux (glibc) with a desktop. To build and play the game it also needs
  clang (with lld), python3, and the SDL3, shaderc and Vulkan development packages, plus a Vulkan driver for your
  graphics card. Setup in the launcher checks all of this and shows the install command for your distribution.
  For example:
      Fedora:         sudo dnf install clang lld python3 SDL3-devel libshaderc-devel vulkan-loader-devel vulkan-headers mesa-vulkan-drivers
      Debian/Ubuntu:  sudo apt install clang lld python3 libsdl3-dev libshaderc-dev libvulkan-dev mesa-vulkan-drivers
      Arch:           sudo pacman -S --needed clang lld python sdl3 shaderc vulkan-icd-loader vulkan-headers vulkan-radeon
      openSUSE:       sudo zypper install clang lld python3 SDL3-devel shaderc-devel vulkan-devel libvulkan_radeon
  (NVIDIA and Intel: use your distribution's NVIDIA driver / vulkan-intel instead of the AMD driver package.
  Ubuntu 24.04 has no SDL3 package: use a newer release or build SDL3 yourself.)
  Steam Deck (SteamOS): nothing to install. Set up downloads the compiler and the libraries' headers for your
  SteamOS version (about 200 MB, from SteamOS's own package server) into the install folder; no sudo needed.
