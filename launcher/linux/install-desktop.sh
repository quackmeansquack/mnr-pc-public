#!/bin/sh
# Adds the launcher to your applications menu (no root needed): writes ~/.local/share/applications/mnr-launcher.desktop
# and ~/.local/share/icons/mnr-launcher.png, pointing at this folder. Run it again if you move the folder.
# To remove the entry: rm ~/.local/share/applications/mnr-launcher.desktop ~/.local/share/icons/mnr-launcher.png
set -e
dir=$(cd "$(dirname "$0")" && pwd)
data=${XDG_DATA_HOME:-$HOME/.local/share}
mkdir -p "$data/applications" "$data/icons"
cp "$dir/mnr-launcher.png" "$data/icons/mnr-launcher.png"
sed -e "s|^Exec=.*|Exec=\"$dir/MNRLauncher\"|" -e "s|^Icon=.*|Icon=$data/icons/mnr-launcher.png|" \
    "$dir/MNRLauncher.desktop" > "$data/applications/mnr-launcher.desktop"
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$data/applications" >/dev/null 2>&1 || true
echo "Added \"ModNation Racers PC\" to your applications menu."
