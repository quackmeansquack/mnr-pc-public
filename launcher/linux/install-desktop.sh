#!/bin/sh
# Adds the launcher to your applications menu (no root needed): writes ~/.local/share/applications/mnr-launcher.desktop
# and ~/.local/share/icons/mnr-launcher.png, pointing at this folder. Run it again if you move the folder.
# To remove the entry: rm ~/.local/share/applications/mnr-launcher.desktop ~/.local/share/icons/mnr-launcher.png
set -e
dir=$(cd "$(dirname "$0")" && pwd)
data=${XDG_DATA_HOME:-$HOME/.local/share}
mkdir -p "$data/applications" "$data/icons"
cp "$dir/mnr-launcher.png" "$data/icons/mnr-launcher.png"
# Exec: a quoted argument (" ` $ \ escaped, % doubled), then the .desktop string escape (\ doubled); both values are
# then escaped for sed's replacement (\ & and the | delimiter).
exe=$(printf '%s' "$dir/MNRLauncher" | sed -e 's/[\\"`$]/\\&/g' -e 's/%/%%/g' -e 's/\\/\\\\/g')
icon="$data/icons/mnr-launcher.png"
sedq() { printf '%s' "$1" | sed -e 's/[\\&|]/\\&/g'; }
sed -e "s|^Exec=.*|Exec=\"$(sedq "$exe")\"|" -e "s|^Icon=.*|Icon=$(sedq "$icon")|" \
    "$dir/MNRLauncher.desktop" > "$data/applications/mnr-launcher.desktop"
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$data/applications" >/dev/null 2>&1 || true
echo "Added \"ModNation Racers PC\" to your applications menu."
