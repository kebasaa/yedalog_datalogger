#!/usr/bin/env bash
# Build YedaCalibrator on macOS or Linux (build.ps1 does Windows).
#
#   tools/calibrator/build.sh [--python PY] [--version V] [--label L] [--skip-tests]
#
# Creates (or reuses) a virtual environment in .venv-<os>, installs the app's
# requirements plus PyInstaller, pytest and Pillow, runs the tests, freezes the
# app with YedaCalibrator.spec and packs it:
#
#   macOS: dist/YedaCalibrator.app and dist/YedaCalibrator-<V>-macos-arm64.zip
#   Linux: dist/YedaCalibrator/ and dist/YedaCalibrator-<V>-<L>-<arch>.tar.gz,
#          holding YedaCalibrator/YedaCalibrator plus a .desktop file and icon
#
# --python      Python to build the venv with. Default: uv with its own Python
#               3.11 when uv is installed, else python3.
# --version     Goes into the archive's name. Default: git describe.
# --label       Linux only: names the distribution in the archive, such as
#               ubuntu24.04 or fedora. Default: linux.
# --skip-tests  Build even if the tests fail or cannot run.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
name="YedaCalibrator"
python=""
version=""
label="linux"
skip_tests=0

while [ $# -gt 0 ]; do
  case "$1" in
    --python) python="$2"; shift 2 ;;
    --version) version="$2"; shift 2 ;;
    --label) label="$2"; shift 2 ;;
    --skip-tests) skip_tests=1; shift ;;
    -h|--help) sed -n '2,19p' "$0"; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

case "$(uname -s)" in
  Darwin) os=darwin ;;
  Linux) os=linux ;;
  *) echo "build.sh is for macOS and Linux; on Windows use build.ps1" >&2; exit 2 ;;
esac

# Per OS, so it never clashes with the Windows .venv in a shared checkout
venv="$here/.venv-$os"
vpy="$venv/bin/python"
packages=(-r "$here/requirements.txt" pyinstaller pytest pillow)

if [ -z "$python" ] && command -v uv >/dev/null 2>&1; then
  if [ ! -x "$vpy" ]; then
    echo "Creating virtual environment with uv (Python 3.11)"
    uv venv --quiet --python 3.11 "$venv"
  fi
  echo "Installing requirements"
  uv pip install --quiet --python "$vpy" "${packages[@]}"
else
  if [ ! -x "$vpy" ]; then
    py="${python:-python3}"
    echo "Creating virtual environment with $py"
    "$py" -m venv "$venv"
  fi
  "$vpy" -m pip install --quiet --upgrade pip
  echo "Installing requirements"
  "$vpy" -m pip install --quiet "${packages[@]}"
fi

if [ "$skip_tests" -eq 0 ]; then
  echo "Running tests"
  QT_QPA_PLATFORM=offscreen "$vpy" -m pytest -q "$here/tests"
fi

if [ -z "$version" ]; then
  version="$(git -C "$here" describe --tags --always 2>/dev/null || true)"
fi
version="${version:-local}"

cd "$here"
# PyInstaller replaces dist/YedaCalibrator/ whole, which would throw away the
# settings of the copy run from there (Linux; on macOS they live in the user's
# Library). Keep them, but out of the archive.
ini="$here/dist/$name/$name.ini"
kept=""
if [ -f "$ini" ]; then
  kept="$(mktemp)"
  cp "$ini" "$kept"
fi
restore_ini() {
  if [ -n "$kept" ] && [ -d "$(dirname "$ini")" ]; then cp "$kept" "$ini"; fi
  if [ -n "$kept" ]; then rm -f "$kept"; fi
}
trap restore_ini EXIT

echo "Freezing the app"
YEDACAL_VERSION="$version" "$vpy" -m PyInstaller --noconfirm --clean "$here/$name.spec"

echo ""
if [ "$os" = darwin ]; then
  archive="$here/dist/$name-$version-macos-arm64.zip"
  rm -f "$archive"
  # ditto keeps the bundle's symlinks and extended attributes, which zip does not
  ditto -c -k --sequesterRsrc --keepParent "$here/dist/$name.app" "$archive"
  echo "Start it:  open \"$here/dist/$name.app\""
  echo "Portable:  $archive"
else
  # A menu entry for anyone who wants one: see README.md for installing it
  cp "$here/assets/icon.png" "$here/dist/$name/yedacalibrator.png"
  cat > "$here/dist/$name/yedacalibrator.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=YedaCalibrator
Comment=Calibrate a Yeda datalogger over USB or WiFi
Exec=/opt/YedaCalibrator/YedaCalibrator
Icon=/opt/YedaCalibrator/yedacalibrator.png
Terminal=false
Categories=Science;Utility;
StartupWMClass=YedaCalibrator
EOF
  archive="$here/dist/$name-$version-$label-$(uname -m).tar.gz"
  rm -f "$archive"
  tar czf "$archive" -C "$here/dist" --exclude="$name/$name.ini" "$name"
  echo "Start it:  $here/dist/$name/$name"
  echo "Portable:  $archive"
  echo "           (unpack anywhere, then run $name/$name from there)"
fi
