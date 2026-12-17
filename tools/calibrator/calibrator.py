"""YedaCalibrator - drive a datalogger calibration over USB and keep the record on the PC.

    python calibrator.py      (or YedaCalibrator.exe, built by build.ps1)

On connecting it checks the logger's clock against this PC's and offers to set
it when it is off (also the "Set logger time" button), then follows the selected
quantity live. Coefficient snapshots and every calibration step are appended to
CSV files in a folder of your choice. See README.md.
"""
from __future__ import annotations

import os
import sys
from pathlib import Path

from PySide6.QtCore import QSettings
from PySide6.QtWidgets import QApplication

# Imported by plain module name (protocol, store, ...), both when run from this
# folder and when frozen by PyInstaller.
sys.path.insert(0, str(Path(__file__).resolve().parent))

from ui import MainWindow  # noqa: E402

APP_NAME = "YedaCalibrator"


def app_dir() -> Path:
    if getattr(sys, "frozen", False):
        return Path(sys.executable).resolve().parent
    return Path(__file__).resolve().parent


def make_settings() -> QSettings:
    """Portable when possible: an INI next to the program, so the unzipped
    folder (or a USB stick) carries its own settings. Falls back to the user's
    profile when that folder is not writable."""
    ini = app_dir() / f"{APP_NAME}.ini"
    try:
        with open(ini, "a", encoding="utf-8"):
            pass
        return QSettings(str(ini), QSettings.IniFormat)
    except OSError:
        return QSettings(QSettings.IniFormat, QSettings.UserScope, "ETH", APP_NAME)


def main() -> int:
    # Crisp text on high-DPI laptop screens
    os.environ.setdefault("QT_ENABLE_HIGHDPI_SCALING", "1")
    app = QApplication(sys.argv)
    app.setApplicationName(APP_NAME)
    win = MainWindow(make_settings())
    win.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
