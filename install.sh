#!/usr/bin/env bash
# Day of Defeat Classic Ultimate - installer (Linux)
# Copies the mod payload into your existing Day of Defeat (Steam) install.
# Your original dod/liblist.gam is backed up to liblist.gam.orig.bak,
# and an existing ranks.dat (your saved levels) is never overwritten.
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PAYLOAD="$SRC_DIR/dod"

find_dod_dir() {
    if [[ -n "${DOD_DIR:-}" && -d "$DOD_DIR" ]]; then
        echo "$DOD_DIR"
        return
    fi
    local cand
    # Common Steam locations (libraryfolders.vdf paths, incl. external drives)
    while IFS= read -r cand; do
        if [[ -f "$cand/liblist.gam" ]]; then
            echo "$cand"
            return
        fi
    done < <(find "$HOME/.local/share/Steam" /run/media/"$USER" -maxdepth 7 -type d -path "*steamapps/common/Half-Life/dod" 2>/dev/null | sort -u)
    return 1
}

DOD_DIR="$(find_dod_dir || true)"
if [[ -z "${DOD_DIR:-}" || ! -f "$DOD_DIR/liblist.gam" ]]; then
    echo "error: Day of Defeat directory not found." >&2
    echo "Install Day of Defeat (Steam app 30) first, or run:" >&2
    echo "  DOD_DIR=/path/to/Half-Life/dod $0" >&2
    exit 1
fi

echo "Installing Day of Defeat Classic Ultimate into: $DOD_DIR"

# 1) Backup the original liblist.gam exactly once.
if [[ ! -f "$DOD_DIR/liblist.gam.orig.bak" ]]; then
    cp "$DOD_DIR/liblist.gam" "$DOD_DIR/liblist.gam.orig.bak"
    echo "backed up liblist.gam -> liblist.gam.orig.bak"
fi

# 2) Copy the payload (addons, bots, user binds, patched liblist.gam).
cp -r "$PAYLOAD/addons" "$DOD_DIR/"
cp -r "$PAYLOAD/new_bot" "$DOD_DIR/"
cp "$PAYLOAD/userconfig.cfg" "$DOD_DIR/userconfig.cfg"
cp "$PAYLOAD/liblist.gam" "$DOD_DIR/liblist.gam"
chmod +x "$DOD_DIR"/addons/metamod/dlls/*.so "$DOD_DIR"/new_bot/*.so 2>/dev/null || true

echo
echo "Done. Restart Steam/the game, create a server and play:"
echo "  Numpad 1 = bots menu | 2/3 = rank/top | 6 = mode score"
echo "  Numpad 7 = Team Deathmatch | 8 = Free For All | 9 = Normal"
echo "See dod/addons/metamod/LEIA-ME_mods.txt for full instructions."
