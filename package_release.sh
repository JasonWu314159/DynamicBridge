#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

EXE="build/DynamicHelperRemote.exe"
if [ ! -f "$EXE" ]; then
  echo "[ERROR] $EXE not found. Run ./build_mingw.sh first."
  exit 1
fi

DIST_ROOT="dist"
rm -rf "$DIST_ROOT/DynamicHelperRemote" \
       "$DIST_ROOT/DynamicHelperRemote-Windows.zip" \
       "$DIST_ROOT/DynamicHelperRemote.exe" \
       "$DIST_ROOT/DynamicBridgeSetup.exe"
mkdir -p "$DIST_ROOT"

# Single self-installing Windows executable:
# Double-clicking installs to %ProgramFiles%\DynamicHelperRemote, starts the Windows Service,
# creates the Desktop shortcut, registers Windows Apps & Features Uninstall, and launches the UI.
cp "$EXE" "$DIST_ROOT/DynamicBridgeSetup.exe"

echo "Packaged single-file Windows installer: $(pwd)/$DIST_ROOT/DynamicBridgeSetup.exe"
