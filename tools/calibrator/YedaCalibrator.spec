# PyInstaller spec for YedaCalibrator, shared by build.ps1 (Windows) and
# build.sh (macOS, Linux):
#
#     python -m PyInstaller --noconfirm --clean YedaCalibrator.spec
#
# One folder (onedir), no console window. On Windows it gives
# dist/YedaCalibrator/YedaCalibrator.exe, on Linux dist/YedaCalibrator/YedaCalibrator,
# on macOS also dist/YedaCalibrator.app (Apple silicon, unsigned).
# YEDACAL_VERSION (set by the build scripts) goes into the macOS Info.plist.
import os
import re
import sys

from PyInstaller.utils.hooks import collect_submodules

NAME = "YedaCalibrator"
HERE = SPECPATH  # noqa: F821 - set by PyInstaller
ASSETS = os.path.join(HERE, "assets")

# The excludes keep other Qt bindings and unused heavy parts out of the bundle.
# Pillow is in the build venv only to make the macOS .icns; the app never uses it.
EXCLUDES = ["PyQt5", "PyQt6", "tkinter", "pyqtgraph.opengl", "PIL"]

if sys.platform == "win32":
    ICON = os.path.join(ASSETS, "icon.ico")
elif sys.platform == "darwin":
    ICON = os.path.join(ASSETS, "icon.png")   # PyInstaller makes the .icns, with Pillow
else:
    ICON = None                                # Linux: no exe icon; the window sets its own

# pyqtgraph imports parts of itself by name at run time
hidden = collect_submodules("pyqtgraph", filter=lambda n: not n.startswith("pyqtgraph.opengl"))

a = Analysis(  # noqa: F821
    [os.path.join(HERE, "calibrator.py")],
    pathex=[HERE],
    datas=[(os.path.join(ASSETS, "icon.png"), "assets")],
    hiddenimports=hidden,
    excludes=EXCLUDES,
)
pyz = PYZ(a.pure)  # noqa: F821

exe = EXE(  # noqa: F821
    pyz,
    a.scripts,
    [],
    exclude_binaries=True,
    name=NAME,
    console=False,
    icon=ICON,
    upx=False,
    target_arch="arm64" if sys.platform == "darwin" else None,
)
coll = COLLECT(  # noqa: F821
    exe,
    a.binaries,
    a.datas,
    upx=False,
    name=NAME,
)

if sys.platform == "darwin":
    # Info.plist wants a plain dotted version: v0.5 -> 0.5, a commit hash -> 0.0.0
    found = re.match(r"v?(\d+(?:\.\d+){0,2})(?![\w])", os.environ.get("YEDACAL_VERSION", ""))
    version = found.group(1) if found else "0.0.0"
    app = BUNDLE(  # noqa: F821
        coll,
        name=f"{NAME}.app",
        icon=ICON,
        bundle_identifier="ch.ethz.yedacalibrator",
        version=version,
        info_plist={
            "CFBundleName": NAME,
            "CFBundleDisplayName": NAME,
            "CFBundleVersion": version,
            "NSHighResolutionCapable": True,
        },
    )
