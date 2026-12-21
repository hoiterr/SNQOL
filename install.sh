#!/usr/bin/env bash
# Install SNQOL into SnowRunner's Sources\Bin.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
GAME="${1:-$HOME/.steam/steam/steamapps/common/SnowRunner/Sources/Bin}"

if [[ ! -d "$GAME" ]]; then
    echo "SnowRunner Sources/Bin not found: $GAME" >&2
    echo "Usage: $0 [/path/to/SnowRunner/Sources/Bin]" >&2
    exit 1
fi
if [[ ! -f "$ROOT/dist/dinput8.dll" || ! -f "$ROOT/dist/SNQOL.asi" ]]; then
    echo "dist/ is missing; run ./build.sh first" >&2
    exit 1
fi
install_file() {
    local src="$1" dst="$2" tmp="${2}.new"
    cp -f "$src" "$tmp"
    mv -f "$tmp" "$dst"
}

if [[ -f "$GAME/dinput8.dll" && ! -f "$GAME/dinput8.dll.snqol-backup" ]]; then
    cp "$GAME/dinput8.dll" "$GAME/dinput8.dll.snqol-backup"
    echo "Backed up existing dinput8.dll -> dinput8.dll.snqol-backup"
fi

install_file "$ROOT/dist/dinput8.dll" "$GAME/dinput8.dll"
install_file "$ROOT/dist/SNQOL.asi" "$GAME/SNQOL.asi"
mkdir -p "$GAME/data"
cp -rf "$ROOT/data/." "$GAME/data/"
if [[ ! -f "$GAME/SNQOL.ini" ]]; then
    install_file "$ROOT/SNQOL.ini.example" "$GAME/SNQOL.ini"
    echo "Wrote default SNQOL.ini"
else
    # Migrate the legacy default Alt+M (VK 77) to the corrected Alt+K (VK 75). Only touches
    # the exact old default value; any custom binding is preserved. Backup kept beside the INI.
    if grep -qE '^[[:space:]]*HotkeyCycleRouteMode=77[[:space:]]*$' "$GAME/SNQOL.ini"; then
        cp -p "$GAME/SNQOL.ini" "$GAME/SNQOL.ini.pre-migration.bak"
        sed -i -E 's/^([[:space:]]*HotkeyCycleRouteMode=)77([[:space:]]*)$/\175\2/' \
            "$GAME/SNQOL.ini"
        echo "Migrated HotkeyCycleRouteMode 77 -> 75 (Alt+M -> Alt+K); backup saved"
    fi
fi

echo "Installed into: $GAME"
echo "Restart SnowRunner. Logs: SNQOL.log, SNQOL-proxy.log"
echo "Uninstall: remove dinput8.dll, SNQOL.asi, data/, SNQOL.ini;"
echo "           restore dinput8.dll.snqol-backup if it exists."
