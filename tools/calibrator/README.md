# YedaCalibrator

A small desktop app that drives a calibration over the logger's USB port and keeps
the record on the PC.

- On connecting, it **compares the logger's clock with this PC's**. If they
  differ by more than 2 s, or the logger has no valid time, it shows both times
  and asks whether to set the logger's time now. **Set logger time** does the
  same at any moment, and checks that it took (within ±2 s). Calibration is
  blocked while the clock is off, so no record carries a wrong time; backup,
  restore and export still work.
- A **live figure** follows every sensor of the selected quantity, raw and
  calibrated. When a step is sent, it marks the moment, shades the ten-reading
  measurement and writes the result next to it, so you can see the step take
  effect.
- It keeps two CSV files in a folder you choose (default
  `Documents\datalogger-calibration`):
  - `calibrations.csv`: one row per quantity and sensor, written whenever a
    session is saved, or when you press *Export snapshot*.
  - `steps.csv`: one row per calibration step, accepted or rejected, with the
    reason.

## Run it

Double-click **`YedaCalibrator.exe`**. No installation and no Python are needed.

- **On any PC:** download `YedaCalibrator-<version>-win64.zip` from the
  repository's [GitHub releases](https://github.com/kebasaa/yedalog_datalogger/releases),
  unpack it wherever you like (a USB stick works) and start
  `YedaCalibrator\YedaCalibrator.exe` from there. The app runs from that folder
  and never unpacks anything itself.
- **In this repository:** after building it once (below), the app is at
  `tools\calibrator\dist\YedaCalibrator\YedaCalibrator.exe`.

Settings (folder, port) are kept in `YedaCalibrator.ini` next to the exe when
that folder is writable, otherwise in the user's profile.

Without a logger the window opens with everything greyed out and says *No
logger found*. Plug the logger in and its port appears and is selected by itself
within a few seconds.

**The logger needs firmware `6350be8` or later**, which added the commands the
app talks to (`calinfo`, `caljson`, `calstat`). With older firmware the app
connects but reports *No answer from a logger* after a few seconds. Flash it with
`pio run -e esp32s3-devkitc -t upload`. That keeps the stored calibration; only
`-t uploadfs` erases it from the logger (see
[Back up and restore](#back-up-and-restore)).

## Build it

```powershell
powershell -ExecutionPolicy Bypass -File tools\calibrator\build.ps1
```

The script:
1. Creates `.venv` and installs the requirements, PyInstaller and pytest.
2. Runs the tests.
3. Freezes the app into `tools\calibrator\dist\YedaCalibrator\` and zips that
   folder to `dist\YedaCalibrator-<version>-win64.zip` (`<version>` from
   `git describe`, or `-Version`).

It uses [uv](https://docs.astral.sh/uv/) with its own Python 3.11 when uv is
installed. Otherwise it looks for the `py` launcher, `python` on PATH, then the
Python PlatformIO installs for itself. You can also pass `-Python <path>`.

To run from source while working on the app:
`tools\calibrator\.venv\Scripts\python tools\calibrator\calibrator.py`.

**Releases:** publishing a GitHub release runs
`.github/workflows/calibrator-release.yml`, which builds the zip on Windows and
attaches it to the release. Running that workflow by hand (Actions tab) builds
the same zip as a downloadable workflow artifact.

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
4. Do the steps. Each one measures for about 10 s.
   - **Zero:** enter the reference in the unit shown, then *Calibrate zero*.
   - **Span:** at least 10 s and at most 2 h after the zero of the same sensor
     (no upper limit for temperature). For h2o the span reference is the **dew
     point** of the generator in °C.
   - **Differential:** *low point* then *high point*, 10 s to 10 min apart,
     with both sensors seeing the same air. Later than 10 min, only an offset is
     applied.
   - **Pressure is offset-only:** enter a reference barometer reading in Pa and
     press *Set offset*.
   - **Enter values by hand…** stores certificate values (a reference and what
     the sensor read) without measuring.
5. **Save & close.** The coefficients are written on the logger, and a snapshot
   goes to `calibrations.csv`.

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

What is backed up is the stored points (references and sensor readings), not
gain and offset. The logger derives those from the points, so restoring the
points restores the coefficients exactly. When saving, the logger also fills in
points it can derive from others; the read-back lists any such additions.

The **Console** tab shows everything the logger prints, and you can type any
command there (for example `show_cal`). Only one program can hold the serial
port, so close PlatformIO's monitor first.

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
| `flag`, `flag_text` | Which calibration produced it: -1 raw, 0 two-point, 1-3 differential, 4 single-point offset |
| `ref_zero`, `sen_zero`, `ref_span`, `sen_span` | Reference value and the sensor's reading at it, for zero and span |
| `ref_diff`, `sen_diff` | The sensor's reading at the differential low and high point |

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
| `calinfo` | `@info`: device, firmware, board, MAC, the logger's UTC epoch, clock source |
| `caljson` | `@cal`: every quantity with its units, allowed steps, sensor count, and per sensor the coefficients and stored points |
| `calstat` | `@live`: session state and a fresh raw/calibrated reading of every sensor of the selected quantity |
| `calput/<name>/<value or nan>` | `@put {"name","ok"}`: writes one stored point (for restore; needs a session) |
| *(during a step)* | `@sample` for each of the ten readings, then `@step` with the result |

The rest is the logger's normal command set (`cal_start`, `cal/zero/...`,
`settime/...`), described in the main README.

## Tests

```powershell
tools\calibrator\.venv\Scripts\python -m pytest tools\calibrator\tests
```
