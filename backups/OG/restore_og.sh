#!/usr/bin/env bash
set -euo pipefail
OG_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$OG_DIR/../.." && pwd)"
echo "Restoring OG snapshot into $ROOT ..."
rm -rf "$ROOT/src" "$ROOT/dist" "$ROOT/docs"
cp -a "$OG_DIR/src" "$ROOT/src"
cp -a "$OG_DIR/dist" "$ROOT/dist"
cp -a "$OG_DIR/docs" "$ROOT/docs"
cp -a "$OG_DIR/README.md" "$OG_DIR/build.sh" "$OG_DIR/install.sh" "$OG_DIR/VXNQRQoL.ini.example" "$ROOT/"
"$ROOT/install.sh"
echo "OG version restored and installed!"
