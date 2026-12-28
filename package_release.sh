#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

EXE="build/DynamicHelperRemote.exe"
if [ ! -f "$EXE" ]; then
  echo "[ERROR] $EXE not found. Run ./build_mingw.sh first."
  exit 1
fi

DIST_ROOT="dist"
PKG_DIR="$DIST_ROOT/DynamicHelperRemote"
BIN_DIR="$PKG_DIR/bin"

rm -rf "$PKG_DIR" "$DIST_ROOT/DynamicHelperRemote-Windows.zip"
mkdir -p "$BIN_DIR"

cp "$EXE" "$BIN_DIR/DynamicHelperRemote.exe"
cp "$EXE" "$DIST_ROOT/DynamicHelperRemote.exe"
if [ -f "config.json" ]; then
  cp "config.json" "$BIN_DIR/config.json"
elif [ -f "config.example.json" ]; then
  cp "config.example.json" "$BIN_DIR/config.json"
fi

# 1. 安裝並啟動.bat (Double-click auto-elevates via UAC, hides bin\, installs service + desktop shortcut, launches UI)
cat <<'EOF' > "$PKG_DIR/安裝並啟動.bat"
@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

attrib +h "%~dp0bin" >nul 2>&1

set "SRC_EXE=%~dp0bin\DynamicHelperRemote.exe"
if not exist "%SRC_EXE%" (
    echo [ERROR] Missing bin\DynamicHelperRemote.exe
    pause
    exit /b 1
)

set "BASE_PF=%ProgramW6432%"
if "%BASE_PF%"=="" set "BASE_PF=%ProgramFiles%"
set "INSTALL_DIR=%BASE_PF%\DynamicHelperRemote"
if not exist "%INSTALL_DIR%" mkdir "%INSTALL_DIR%"

echo [1/4] Stopping existing DynamicHelper Remote...
sc stop DynamicHelperRemoteService >nul 2>&1
timeout /t 2 /nobreak >nul
taskkill /F /IM DynamicHelperRemote.exe >nul 2>&1
timeout /t 1 /nobreak >nul

echo [2/4] Copying files to "%INSTALL_DIR%"...
copy /Y "%SRC_EXE%" "%INSTALL_DIR%\DynamicHelperRemote.exe" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy DynamicHelperRemote.exe! Check antivirus or file lock.
    pause
    exit /b 1
)

if exist "%~dp0bin\config.json" (
    if not exist "%INSTALL_DIR%\config.json" (
        copy /Y "%~dp0bin\config.json" "%INSTALL_DIR%\config.json" >nul
    )
)

echo [3/4] Installing Windows Service, firewall rules, and Desktop shortcut...
"%INSTALL_DIR%\DynamicHelperRemote.exe" --install
if errorlevel 1 (
    echo [ERROR] Installation failed.
    pause
    exit /b 1
)

echo [4/4] Launching DynamicHelper Remote UI...
start "" "%INSTALL_DIR%\DynamicHelperRemote.exe" --tray
echo.
echo Done! A Desktop shortcut "DynamicHelper Remote" has been created.
timeout /t 3 /nobreak >nul
EOF

# 2. 解除安裝.bat (Double-click auto-elevates via UAC, cleanly removes service, shortcut, firewall, and files)
cat <<'EOF' > "$PKG_DIR/解除安裝.bat"
@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

set "BASE_PF=%ProgramW6432%"
if "%BASE_PF%"=="" set "BASE_PF=%ProgramFiles%"
set "INSTALL_DIR=%BASE_PF%\DynamicHelperRemote"

echo [1/3] Stopping DynamicHelper Remote...
taskkill /F /IM DynamicHelperRemote.exe >nul 2>&1
timeout /t 1 /nobreak >nul

echo [2/3] Removing Windows Service, Desktop shortcut, and firewall rules...
if exist "%INSTALL_DIR%\DynamicHelperRemote.exe" (
    "%INSTALL_DIR%\DynamicHelperRemote.exe" --uninstall
) else if exist "%~dp0bin\DynamicHelperRemote.exe" (
    "%~dp0bin\DynamicHelperRemote.exe" --uninstall
) else (
    sc stop DynamicHelperRemoteService >nul 2>&1
    sc delete DynamicHelperRemoteService >nul 2>&1
)

echo [3/3] Cleaning up Program Files...
timeout /t 1 /nobreak >nul
if exist "%INSTALL_DIR%" rmdir /S /Q "%INSTALL_DIR%" >nul 2>&1

echo.
echo DynamicHelper Remote has been completely uninstalled.
pause
EOF

# Convert both .bat files to Windows CRLF
python3 -c '
import glob
for path in glob.glob("dist/DynamicHelperRemote/*.bat"):
    data = open(path, "rb").read().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
    open(path, "wb").write(data)
'

(cd "$DIST_ROOT" && zip -qr "DynamicHelperRemote-Windows.zip" "DynamicHelperRemote")

echo "Packaged: $(pwd)/$PKG_DIR"
echo "Release ZIP: $(pwd)/$DIST_ROOT/DynamicHelperRemote-Windows.zip"
echo "Release EXE (for GitHub auto-update): $(pwd)/$DIST_ROOT/DynamicHelperRemote.exe"
