# YedaCalibrator

A small desktop app that drives a calibration over the logger's USB port, or over
its WiFi hotspot, and keeps the record on the PC.

- On connecting, it **compares the logger's clock with this PC's**. If they
  differ by more than 2 s, or the logger has no valid time, it shows both times
  and asks whether to set the logger's time now. **Set logger time** does the
  same at any moment, and checks that it took (within ±2 s). Calibration is
  blocked while the clock is off, so no record carries a wrong time; backup,
  restore and export still work.
- A **live figure** follows every sensor of the selected quantity, raw and
  calibrated. Every quantity is recorded from the moment of connecting, so
  switching quantity shows its whole history at once (*Clear* forgets only the
  shown one). This needs firmware with `calstat/all`; older firmware records
  only the quantity on screen. Raw is the wide pale line, calibrated the dashed line on top: where
  a sensor is uncalibrated the dashes run along the middle of the pale band.
  When a step is sent, it marks the moment, shades the ten-reading
  measurement and writes the result next to it, so you can see the step take
  effect. A rejected step also pops up with the reason, since it changes nothing.
- It keeps two CSV files in a folder you choose (default
  `Documents\datalogger-calibration`):
  - `calibrations.csv`: one row per quantity and sensor, written whenever a
    session is saved, or when you press *Export snapshot*.
  - `steps.csv`: one row per calibration step, accepted or rejected, with the
    reason.

## Run it

No installation and no Python are needed. Each
[GitHub release](https://github.com/kebasaa/yedalog_datalogger/releases) has one
download per system:

| System | File |
|---|---|
| Windows 10 and 11 (64-bit) | `YedaCalibrator-<version>-win64.zip` |
| macOS on Apple silicon (M1 and later) | `YedaCalibrator-<version>-macos-arm64.zip` |
| Ubuntu 24.04 or later (x86-64) | `YedaCalibrator-<version>-ubuntu24.04-x86_64.tar.gz` |
| Fedora (x86-64) | `YedaCalibrator-<version>-fedora-x86_64.tar.gz` |

**Windows:** unpack the zip wherever you like (a USB stick works) and
double-click `YedaCalibrator\YedaCalibrator.exe`. The app runs from that folder
and never unpacks anything itself.

**macOS:** unpack the zip and move `YedaCalibrator.app` to Applications (or
anywhere). The app is not signed by Apple, so the first start is refused with
*cannot be opened because Apple cannot check it*. Either right-click the app,
choose **Open** and confirm (on macOS 15 and later: try once, then
*System Settings → Privacy & Security → Open Anyway*), or clear the download
mark in Terminal:

```sh
xattr -dr com.apple.quarantine /Applications/YedaCalibrator.app
```

The logger's port is listed as `/dev/cu.usbmodem…`.

**Linux (Ubuntu, Fedora):** unpack and start it:

```sh
tar xzf YedaCalibrator-<version>-ubuntu24.04-x86_64.tar.gz
YedaCalibrator/YedaCalibrator
```

Serial ports (`/dev/ttyACM0` for the logger) belong to the group `dialout`. If
the app says *Cannot open /dev/ttyACM0 … Permission denied*, add yourself to it
once, then log out and in again:

```sh
sudo usermod -aG dialout $USER
```

For a menu entry, the folder holds `yedacalibrator.desktop` and its icon. The
file expects the app in `/opt/YedaCalibrator`; for another place, rewrite the
path while installing it, from the folder you unpacked in:

```sh
sed "s|/opt/YedaCalibrator|$PWD/YedaCalibrator|" YedaCalibrator/yedacalibrator.desktop \
  > ~/.local/share/applications/yedacalibrator.desktop
```

**In this repository:** after building it once (below), the app is at
`tools\calibrator\dist\YedaCalibrator\YedaCalibrator.exe` (Windows),
`tools/calibrator/dist/YedaCalibrator.app` (macOS) or
`tools/calibrator/dist/YedaCalibrator/YedaCalibrator` (Linux).

Settings (folder, port) are kept in `YedaCalibrator.ini` next to the program
when that folder is writable, otherwise in the user's profile. On macOS they
always go to the user's profile (`~/.config/ETH/YedaCalibrator.ini`),
never into the app.

Without a logger the window opens with everything greyed out and says *No
logger found*. Plug the logger in and its port appears and is selected by itself
within a few seconds.

**The logger needs firmware `6350be8` or later**, which added the commands the
app talks to (`calinfo`, `caljson`, `calstat`). With older firmware the app
connects but reports *No answer from a logger* after a few seconds. Flash it with
`pio run -e esp32s3-devkitc -t upload`. That keeps the stored calibration; only
`-t uploadfs` erases it from the logger (see
[Back up and restore](#back-up-and-restore)).

### Over WiFi

A logger with an ESP32-S3 (COSIME) can also be calibrated without a cable:

1. Press the logger's WiFi button to start its hotspot.
2. Join this PC to the hotspot in the system's WiFi settings. This disconnects the PC from its usual
   WiFi while it is on the hotspot.
3. Choose **WiFi - the logger's hotspot (192.168.4.1)**, always the last entry
   in the port list, and press **Connect**.

Everything works as over USB: the live figure, steps, the clock, backup and
restore. It is a little slower, since the app asks the logger for news about
once a second. The logger keeps its hotspot on while the PC is connected. It
needs firmware from December 2026 or later (with `GET /api/at`, see the
[main README](../../README.md#the--lines-over-wifi)); older firmware connects
but never answers. ESP8266 loggers work over USB only.

New firmware can go over the same hotspot:
`pio run -e esp32s3-devkitc-wifi -t upload`
(see [Firmware updates over WiFi](../../README.md#firmware-updates-over-wifi)).

## Build it

Each system builds its own version; there is no cross-building. On Windows:

```powershell
powershell -ExecutionPolicy Bypass -File tools\calibrator\build.ps1
```

The script:
1. Creates `.venv` and installs the requirements, PyInstaller and pytest.
2. Runs the tests.
3. Freezes the app with `YedaCalibrator.spec` into
   `tools\calibrator\dist\YedaCalibrator\` and zips that folder to
   `dist\YedaCalibrator-<version>-win64.zip` (`<version>` from `git describe`,
   or `-Version`).

It uses [uv](https://docs.astral.sh/uv/) with its own Python 3.11 when uv is
installed. Otherwise it looks for the `py` launcher, `python` on PATH, then the
Python PlatformIO installs for itself. You can also pass `-Python <path>`.

On macOS and Linux:

```sh
bash tools/calibrator/build.sh            # options: --python, --version, --label, --skip-tests
```

It does the same with a venv in `.venv-darwin` or `.venv-linux` (uv with Python
3.11 if installed, else `python3`; it also installs Pillow, which turns the icon
into the macOS `.icns`), runs the tests without a window
(`QT_QPA_PLATFORM=offscreen`), and packs `dist/YedaCalibrator-<version>-macos-arm64.zip`
or `dist/YedaCalibrator-<version>-<label>-x86_64.tar.gz`. Linux needs the Qt
runtime libraries, which a desktop install has; the release workflow lists the
packages for a bare system.

The icon is `assets/icon.png` and `assets/icon.ico`, cut from
`img/datalogger_logo.png` by `assets/make_icon.py` (needs Pillow). Run that
script again only when the logo changes.

To run from source while working on the app:
`tools\calibrator\.venv\Scripts\python tools\calibrator\calibrator.py`.

**Releases:** publishing a GitHub release runs
`.github/workflows/calibrator-release.yml`. It builds and tests the app on
Windows, macOS (Apple silicon), Ubuntu 24.04 and Fedora, and attaches the four
files to the release once all four have succeeded. Running that workflow by hand
(Actions tab, *Calibrator release*, *Run workflow*) builds the same files as
downloadable workflow artifacts, named after the commit.

## A calibration, step by step

1. Plug the logger in, choose its port (it is listed first) and press
   **Connect**. The app reads the logger's identity and checks its clock; if
   it is off, answer **Yes** to set it from this PC. The port is opened without
   toggling DTR/RTS, so the logger is **not** reset.
2. **Start session.** Nothing is written to the logger's flash until *Save &
   close*, and *Discard* throws everything away.
3. Pick the **quantity** and the **sensor**. Sensor numbers are 0-based, as in
   the console commands. Watch the live figure; the σ10s readout (standard
   deviation over the last 10 s) shows when the reference has settled.
4. Do the steps. Each one measures for the time in **Each step averages**
   (one reading a second, 10 s unless changed, 5–300 s). That setting is stored
   on the logger, so it also applies to steps started from its web page or
   console, and the app shows what the logger has when it connects. A longer
   period smooths out noise, but the reference gas must stay stable throughout;
   `steps.csv` records how many readings each result averages.
   - **Zero:** enter the reference in the unit shown, then *Calibrate zero*.
   - **Span:** at least 10 s after the zero of the same sensor. An older zero
     works too, also from before a power cut; if it is over 2 h old, or has
     no date, the app asks first, because the sensor may have
     drifted since. For h2o the span reference is the **dew point** of the
     generator in °C.
   - **Differential:** *low point* then *high point*, at least 10 s apart, with
     both sensors seeing the same air. The low point may be an older, stored one,
     with the same question as for the span. A new low point clears the high point
     that belonged to the previous one, so redo that too.
     After a diff, both sensors read the same: the less calibrated one follows
     the other through the diff points. A sensor with its own zero **and** span
     keeps them, unless the diff is newer: the logger stores the date of every
     point, and the newest calibration wins. One with only a zero or only a span
     always defers to the diff. With
     no own points on either, sensor 0 is the one followed and stays raw. With a
     single gas, the low point alone is enough (an offset); the high point adds
     the slope. The full rule, with a table of cases, is in the main README
     under [How the stored points become a calibration](../../README.md#how-the-stored-points-become-a-calibration).
     Points entered by hand count too: clear wrong ones (see
     [Clearing stored points](#clearing-stored-points)).
   - **Pressure is offset-only:** enter a reference barometer reading in Pa and
     press *Set offset*.
   - **Enter values by hand…** stores certificate values (a reference and what
     the sensor read) without measuring.
5. **Save & close, before you unplug the logger.** The coefficients are written
   to the logger's permanent memory, and a snapshot goes to `calibrations.csv` on
   this PC. The Session box then says *Saved on the logger at …*; only that
   confirms the save. If the logger does not confirm it, the app warns and the
   session stays open.

Until then the steps are only in the logger's working memory, and a power cut
loses them. Closing the window or disconnecting with unsaved values therefore
asks whether to save first. A session left open saves itself after 30 minutes
without a step, if the logger keeps its power.

If a CSV file cannot be written, usually because it is open in Excel, the app
says so. The logger's own copy is not affected.

## Clearing stored points

If calibrating one sensor also changes the other, there are differential points
stored: a sensor without its own zero **and** span, or with older ones, follows
the other sensor through them. The app says so below the steps. To separate the two, clear the
differential:

1. **Start session** and pick the quantity.
2. **Clear stored points…** lists the zero and span of each sensor and the
   differential, with their values and dates. Tick what should go, then **Clear**. The
   differential is one measurement of both sensors, so it is cleared for both.
3. **Save & close**. Until then *Discard* brings the points back.

A sensor with no points left shows its raw value. *Back up coefficients* first if
you may want the old points again. The Coefficients tab shows what is stored.

## Back up and restore

Flashing the logger's filesystem (`pio run -t uploadfs`, needed after changing
the web page) **erases the calibration stored inside it**. Current firmware keeps
a copy on the SD card and restores it at the next start. With older firmware, or
no SD card in the logger, back up first. A backup is also how you move a
calibration to another logger:

1. **Back up coefficients** saves every stored calibration point to
   `calbackup_<device>_<MAC>_<time>.json` in the chosen folder, and adds a
   `backup` snapshot to `calibrations.csv`.
2. Flash the filesystem, reconnect, then **Restore from backup…** and pick the
   file.

The restore writes each stored point exactly as backed up, including the
differential points that *Enter values by hand* cannot reach. Points that were
empty in the backup are cleared. Values are sent one at a time, each
acknowledged by the logger, inside a session of its own:
- if any value is refused, the session is discarded and nothing changes;
- otherwise everything is saved in one write, read back and compared with the
  backup.

The restore warns before writing values to a different logger than the one
they came from (by MAC address), because calibration belongs to the individual
sensors. Quantities or sensors the logger does not have are skipped and listed.

What is backed up is the stored points (references and sensor readings) and their
dates, not gain and offset. A backup from before the logger stored dates restores
the points without one, so they count as old. The logger derives those from the points, so restoring the
points restores the coefficients exactly.

The **Console** tab shows everything the logger prints, and you can type any
command there (for example `show_cal`). Only one program can hold the serial
port, so close PlatformIO's monitor first. Over WiFi the Console shows the `@`
lines and messages only, not the rest of what the logger prints to USB.

## CSV columns

`calibrations.csv`:

| Column | Meaning |
|---|---|
| `pc_utc`, `logger_utc` | When it was written, by the PC and by the logger (ISO 8601, UTC) |
| `event` | `save` (session saved), `export` (snapshot button), `backup` or `restore` |
| `logger_mac`, `device`, `firmware` | Which logger |
| `session_id` | PC time the session was started |
| `quantity`, `unit`, `sensor` | What the row is about |
| `gain`, `offset` | The correction applied: calibrated = gain × raw + offset |
| `flag`, `flag_text` | How it is calibrated: 0 raw, 1 own zero or span (offset), 2 own zero and span (line), 5 follows the other sensor through one diff point, 6 through the low and high diff points. Rows from loggers with older firmware use the older flags (-1 raw, 0 two-point, 1-3 differential, 4 single-point offset); `flag_text` is always right for the row. See [Calibration flags](../../README.md#calibration-flags) |
| `ref_zero`, `sen_zero`, `ref_span`, `sen_span` | Reference value and the sensor's reading at it, for zero and span |
| `ref_diff`, `sen_diff` | The sensor's reading at the differential low and high point |
| `zero_utc`, `span_utc`, `diff_low_utc`, `diff_high_utc` | When each point was measured or entered, to the minute (empty: no date) |

`steps.csv` has one row per step:
- `kind`: zero, span or diff
- `point`: low or high, for diff
- `reference` and `measured`: in the quantity's unit. An h2o span reference has
  already been converted from the dew point.
- `accepted`, `code` and `reason`
- `manual`: 1 for values entered by hand

## Protocol

The app uses the firmware's machine-readable commands. Each one answers with a
single line `@<type> {json}`:

| Command | Reply |
|---|---|
| `calinfo` | `@info`: device, firmware, board, MAC, the logger's UTC epoch, clock source, how long a step averages, and which flags it uses (`"flags":2`; absent on older firmware) |
| `calavg/<seconds>` | Sets how long each step averages (5–300 s); the app then asks `calinfo` again to confirm |
| `caljson` | `@cal`: every quantity with its units, allowed steps, sensor count, and per sensor the coefficients and stored points |
| `calstat/all` | `@live`: session state and a fresh raw/calibrated reading of every sensor of every quantity, each naming its quantity. Polled every 2 s: each poll keeps the logger busy for about 0.3 s. Firmware from before it answers like plain `calstat`: the selected quantity only |
| `calput/<name>/<value or nan>` | `@put {"name","ok"}`: writes one stored point (for restore; needs a session) |
| *(during a step)* | `@sample` for each reading (`i` of `n`), then `@step` with the result |

The rest is the logger's normal command set (`cal_start`, `cal/zero/...`,
`settime/...`), described in the main README.

Over WiFi the app sends each command as `GET /rest/<command>` and fetches the
same lines from `GET /api/at/<n>`, the logger's numbered log of them (`link.py`).

## Tests

```powershell
tools\calibrator\.venv\Scripts\python -m pytest tools\calibrator\tests
```
