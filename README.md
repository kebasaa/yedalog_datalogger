![C++](https://img.shields.io/badge/c++-%2300599C.svg?style=for-the-badge&logo=c%2B%2B&logoColor=white)

[![DOI](https://zenodo.org/badge/983695186.svg)](https://doi.org/10.5281/zenodo.20527520)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)

# Yedalog: Asynchronous datalogger

Yedalog is an asynchronous datalogger using ESP8266 or ESP32 for logging
scientific sensors to MicroSD

## Offline dashboard

The firmware starts a protected setup access point when it has no saved Wi-Fi
credentials and, after a 30-second station outage, exposes the dashboard again
through that access point. Change `HOTSPOT_PASSWORD`, `DASHBOARD_USER` and
`DASHBOARD_PASSWORD` in `src/main.cpp` before deployment.

Open `http://192.168.4.1/` on the access point, or the logger's address on your
network. The dashboard has four tabs:

- **Status** — whether the logger is actually recording, GPS fix and time
  quality, battery, free heap, MicroSD space and write errors, per-bus I2C
  health and the supervisor counters. Updates every 10 seconds.
- **Calibration** — sessions, live raw versus calibrated readings, zero/span
  and differential calibration, and the stored coefficients.
- **WiFi** — scan for networks and join one.
- **Console** — runs the same commands as the serial port, for when something
  needs poking at and no cable is to hand.

It is a small single-page app served from the logger's own flash: no internet
connection is needed and nothing is loaded from a CDN. It scales from a phone
in the field to a desktop browser, and follows your system's light or dark
theme.

For a full calibration with a live plot and a record kept on the PC, use
**YedaCalibrator**, over USB or, on an ESP32-S3 logger, over its WiFi hotspot:
download `YedaCalibrator-<version>-win64.zip` from
the [releases](https://github.com/kebasaa/yedalog_datalogger/releases), unpack it
anywhere and double-click `YedaCalibrator.exe`. See
[`tools/calibrator/`](tools/calibrator/README.md).

> The web interface lives in `web/src/`. A pre-build script minifies and gzips
> it into `data/h4/`, so after changing it you must upload the filesystem as
> well as the firmware:
>
> ```bash
> pio run -e d1_mini_pro -t upload -t uploadfs
> ```

### Firmware updates over WiFi

An ESP32-S3 logger (COSIME) can take new firmware over WiFi as well as over USB.
The first firmware with this has to go on over USB once. Then:

1. Press the logger's WiFi button to start its hotspot.
2. Join the PC to the hotspot. Its password is the protection: anyone on the
   hotspot can update the firmware.
3. Run:

   ```bash
   pio run -e esp32s3-devkitc-wifi -t upload
   ```

This builds the same firmware as `esp32s3-devkitc` and hands it to
`scripts/wifi_upload.py`, which sends it to the logger on TCP port 3233. The
logger checks it against its MD5 before switching to it, restarts, and then
needs its clock set again, as after a USB upload; its radio starts off. It stops
logging while it receives (about 30 s). A failed or interrupted update changes
nothing: the old firmware keeps running.

The PC connects to the logger and nothing connects back, so no firewall rule is
needed. PlatformIO's usual WiFi upload (espota) works the other way round, and
Windows Firewall blocks it on the hotspot, which Windows treats as a public
network.

On a network the logger has joined, add `--upload-port <its address>`. There,
anyone on the same network can update it. The filesystem (`uploadfs`) goes over
USB only. The ESP8266 boards update over USB only: they have too little memory
to spare.

GPS is connected directly to the I2C bus. Its reader is deliberately separate
from the TCA9548A channels; do not pass the multiplexer to the GPS constructor
unless the hardware wiring changes.

Sensor & logger testing in the field

<p align="center">
  <img src="img/sensor_prototype.jpeg" alt="Prototype testing" width="400"/>
</p>


## Serial commands

The web interface has no private channel to the firmware: every button on it
runs one of the commands below, over `GET /rest/<command>/<parameters>`. So
anything the dashboard can do can also be done from the serial port or with
`curl`, which is what you want when no Wi-Fi is available, when calibrating
from a script, or when a logger needs rescuing.

### Connecting

Connect at **115200 baud** (`monitor_speed` in `platformio.ini`; the firmware
takes the same value through `PROJ_BAUD_RATE`):

```bash
pio device monitor -e d1_mini_pro
```

On the COSIME board, a USB cable plugged in while a sleeping logger is awake for
a sample may get no serial port: the port does not survive the processor's light
sleep. Unplug it and plug it in again. When a computer is already connected, the
logger does not use light sleep.

Type a command and press Enter. Parameters are separated by a forward slash,
with no spaces:

```
command/parameter/parameter/...
```

Commands are case-sensitive. `help` lists every command the firmware knows,
including the built-in H4 ones described at the end of this section.

### Overview

| Command | Parameters | Needs a session | What it does |
| --- | --- | --- | --- |
| `cal_start` | none | – | Starts a calibration session |
| `cal_stop` | none | yes | Saves everything measured in the session |
| `cal_discard` | none | yes | Throws the session away without saving |
| `cal` | 3–4 | yes | Measures the sensor and calibrates from the reading |
| `set` | 5 | yes | Stores a reference and a measured value entered by hand |
| `show_cal` | none | no | Prints all stored calibration values |
| `cal_reset` | none | no | Clears every stored coefficient (opens and closes its own session) |
| `cal_select` | 2–3 | no | Chooses which quantity and sensor the dashboard's live reading follows |
| `calinfo`, `caljson`, `calstat` | none | no | Machine-readable replies for programs (see [below](#machine-readable-replies)) |
| `calput` | 2 | yes | Writes one stored calibration point by name, for restoring a backup |
| `power` | none | no | Shows whether the WiFi radio is off, awake or sleeping, the CPU clock, and how much of the last 10 s the CPU was idle |
| `warmup` | 0–1 | no | Shows or sets how long after power-on a sleeping logger waits before it measures, so the CO₂ sensors can settle: 3–300 s, 60 s by default |
| `calavg` | 0–1 | no | Shows or sets how long each `cal` step measures and averages, one reading a second: 5–300 s, 10 s by default. Kept across restarts |

### Calibration sessions

Calibration values live in flash memory, which wears out if written to too
often. Rather than saving on every calibration, the firmware collects them in a
session and writes them once:

1. `cal_start` — begins recording. Values change in memory only.
2. Any number of `cal` and `set` commands.
3. `cal_stop` — writes everything to flash in a single operation and appends one
   row to `calibration_<date>.csv` on the SD card, stamped from the logger's
   clock (GPS, DS3231 or `settime`). With no clock set at all the values are
   still saved to flash, but the log line is skipped and the logger says so.
   If the write to flash fails, the logger answers `Calibration NOT saved`, and
   the session stays open with all its values, so `cal_stop` can be repeated.

`cal_discard` ends the session and throws the collected values away, leaving
what was previously stored untouched. `cal` and `set` refuse to run outside a
session and answer `Can't do now`, so it is always clear when values reach
flash.

A session that is left open and untouched saves itself after the number of
minutes set by `CALIBRATION_TIMEOUT_MINUTES` in `src/main.cpp` (30 by default,
0 to disable), so a forgotten calibration is not lost. Values collected in an
open session are used immediately for the logged data and are visible to
`show_cal`, but a power cut or restart before `cal_stop` loses them: **save before
unplugging the logger**. Saved values survive a power cut; they are read back at
every start. A logger set to sleep between samples stays awake while a session is
open.

The stored calibration is also copied to the SD card, as `cal_backup_<ID>.dat`
(`<ID>` is the end of the logger's MAC address). If the internal copy is missing
or damaged at start-up, for example after `uploadfs`, the logger restores it from
the card. Each logger only reads its own file. When you change cards, the new one
gets a copy at the next start; copying the file over by hand, under the same name
and not in a folder, works too.

The session is shared with the dashboard, because they are the same thing: the
Calibration tab's buttons issue `cal_start`/`cal_stop`/`cal_discard`, so a
session begun over serial is visible in the browser and vice versa.

### Quantity names and units

The quantity is one of the names below. Which ones exist depends on the sensors
enabled in `src/main.cpp`:

| Name | Enabled by | Sensor measures | Reference for `cal/zero` | Reference for `cal/span` | Reference for `set` |
| --- | --- | --- | --- | --- | --- |
| `temperature` | `BME280_BUSES` | °C | °C | °C | °C |
| `pressure` | `BME280_BUSES` | Pa | Pa (barometer) | — | Pa |
| `h2o` | `BME280_BUSES` | mmol/mol | mmol/mol | **dew point in °C** | mmol/mol |
| `co2` | `SCD30_BUSES` | ppm | ppm | ppm | ppm |
| `o2` | `SEN0465_BUSES` | mmol/mol (% vol × 10) | mmol/mol | mmol/mol | mmol/mol |

**Pressure is offset-only.** The air pressure cannot be stepped to a second known
value, so there is no span or differential calibration for it:
`cal/zero/pressure/<sensor>/<reference barometer reading in Pa>` sets an offset
(flag 1). `cal/span/pressure` and `cal/diff/pressure` are refused, and
`cal/diff/all` leaves pressure out.

Water vapour is the one quantity whose reference is not always in the unit the
sensor reports, because the two calibration points are produced differently. A
span calibration uses a dew-point generator, so `cal/span/h2o/...` takes a **dew
point in °C** and converts it to a mole fraction using the measured air pressure.
A zero calibration uses dry gas, so `cal/zero/h2o/...` takes a mole fraction in
mmol/mol — `cal/zero/h2o/0` with no reference therefore calibrates against dry
air (0 mmol/mol), which is what flushing the sensor with a desiccant or zero air
gives you. `set` never converts anything, so it always expects mmol/mol.

The same split applies to the dashboard, which shows each reference's unit next
to its box: for water vapour the "Zero reference" is in mmol/mol and the "Span
reference" is a dew point in °C.

Sensor numbers are **0-based**: with `BME280_BUSES 0, 1` the two sensors are
`0` and `1`. Each quantity has as many sensors as its own type (one SCD30 next to
two BME280s is one co2 sensor); a sensor number past the end is refused with the
valid range.

### `cal` — measure and calibrate

Takes a reading from the sensor itself and stores it against a known reference.
It averages one reading a second for 10 s, or for as long as `calavg/<seconds>`
sets (5–300 s, kept across restarts); the command returns immediately and the
result appears afterwards. At least half of the readings must be numbers, or the
step is rejected. A longer period smooths out sensor noise, but the reference
gas has to stay stable for all of it.

```
cal/zero/<quantity>/<sensor>
cal/zero/<quantity>/<sensor>/<reference>
cal/span/<quantity>/<sensor>/<reference>
cal/diff/<quantity>/low
cal/diff/<quantity>/high
```

`zero` without a reference uses 0.0. `span` always needs one.

```
cal/zero/co2/1              zero-calibrate CO2 sensor 1 against 0 ppm
cal/zero/co2/1/0.54         zero-calibrate CO2 sensor 1 against 0.54 ppm
cal/span/co2/1/409.87       span-calibrate CO2 sensor 1 against 409.87 ppm
cal/zero/h2o/0              zero-calibrate H2O sensor 0 against dry air (0 mmol/mol)
cal/zero/h2o/0/0.05         zero-calibrate H2O sensor 0 against 0.05 mmol/mol
cal/span/h2o/0/1.31         span-calibrate H2O sensor 0 against a 1.31 °C dew point
cal/span/temperature/0/20.5 span-calibrate temperature sensor 0 against 20.5 °C
cal/diff/co2/low            measure both CO2 sensors at the low concentration
cal/diff/co2/high           measure both CO2 sensors at the high concentration
```

Timing rules the firmware enforces:

- A `span` calibration needs a stored `zero` **of the same sensor**, and
  `cal/diff/<quantity>/high` needs a stored `low`; otherwise it is rejected and
  the reason is printed. There is **no upper time limit**: a zero or low point from
  days ago, or from before a power cut, still counts. If the sensor has drifted
  since then, the result will be off, so redo the old point when in doubt.
- Right after a `zero` or a `low`, the matching `span` or `high` has to wait at
  least 10 seconds, so that the gas can be changed.
- The differential high point must also differ from the low point by a minimum
  amount, or it is rejected as too close: 100 ppm for co2, 10 mmol/mol for o2,
  2 mmol/mol for h2o, 5 °C for temperature. A rejected high point stores
  nothing, so the low point still counts. An accepted low point clears the
  previous high point, which belonged to another low point.
- Each step ends with one summary line, for example
  `co2 s1 zero: ACCEPTED meas 401.2 ref 400` or
  `co2 s1 span: REJECTED (under 10 s since the zero - is the span gas stable?)`.
- `cal/diff` measures sensors 0 and 1 together and so needs two sensors of that
  type. It takes no sensor number.
- Only one calibration runs at a time; a second one while the first is still
  measuring is ignored.

### How the stored points become a calibration

The logger stores only the points that were measured or entered: per sensor a
zero and a span (reference and reading), and per quantity the two sensors'
readings at the differential low and high points, each with the date it was
measured or entered. Gain and offset are worked out from them on every reading,
per quantity and sensor:

1. **A sensor with its own zero and span** uses them: a line through both. They
   give way only to a **newer** differential (see
   [The newest calibration wins](#the-newest-calibration-wins)).
2. **Otherwise, if there are differential points**, the sensor follows the other
   sensor through them. The diff maps one sensor's reading onto the other's, so
   both read the same wherever the diff points were taken. The other sensor, the
   *anchor*, keeps its own calibration: its zero and span, else its one point as
   an offset, else raw. The anchor is the sensor with more own points (zero and
   span, then one point, then none); on a tie, the one calibrated last, and
   without dates sensor 0. A low point alone gives
   an offset; low and high give a line. Either sensor can be the anchor: with
   zero and span only on sensor 1, sensor 0 follows sensor 1.
3. **Otherwise** one own point (a zero or a span) gives an offset, and none
   leaves the sensor raw.

So after a differential calibration both sensors agree, with or without a high
point, and after zero or span steps on both sensors with the same gas, both read
that gas's value. A sensor with only one own point defers to the diff, whatever
the dates: in that case its own point is kept but not used.

| Sensor 0 own points | Sensor 1 own points | Diff points | Sensor 0 | Sensor 1 |
| --- | --- | --- | --- | --- |
| none | none | none | raw (0) | raw (0) |
| zero | zero | none | offset (1) | offset (1) |
| zero + span | zero + span | none, or older than both | line (2) | line (2) |
| zero + span | zero + span, older | newer than sensor 1's | line (2), the anchor | follows sensor 0 (5 or 6) |
| none | none | low | raw (0) | follows sensor 0 (5) |
| none | none | low + high | raw (0) | follows sensor 0 (6) |
| zero + span | none | low + high | line (2) | follows sensor 0's calibration (6) |
| none | zero + span | low + high | follows sensor 1's calibration (6) | line (2) |
| zero | zero | low | offset (1), the anchor | follows sensor 0 (5), own zero unused |
| zero | zero + span | low | follows sensor 1 (5) | line (2) |
| none | zero | low | follows sensor 1 (5) | offset (1), the anchor |

#### The newest calibration wins

A zero and span count as being as new as the newer of the two points, and a
differential as new as the newer of its low and high point. If the differential is
newer than a sensor's own zero and span, that sensor follows the other one; the
sensor calibrated last is the one followed. Redoing the zero or the span makes the
sensor's own calibration the newest again.

A point without a date counts as older than any point with one. Points have no
date if they were stored by firmware from before 18 December 2026, or while the
logger had no clock; the logger says so when that happens. `show_cal` lists the
dates, as does the Coefficients tab of YedaCalibrator. They are stored to the
minute. The calibration log on the SD card does not contain them.

#### Calibration flags

Every calibrated value in the data files has a `flag` column, also reported as
`flag` by `caljson`, `calstat` and `/api/cal`. It is a set of bits:

| Bit | Value | Meaning |
| --- | --- | --- |
| 0 | 1 | one point: an offset |
| 1 | 2 | two points: a line (gain and offset) |
| 2 | 4 | through the other sensor's differential points |

which gives these flags:

| Flag | Meaning |
| --- | --- |
| 0 | raw, no calibration |
| 1 | the sensor's own zero or span: an offset |
| 2 | the sensor's own zero and span: a line |
| 5 | follows the other sensor through one diff point: an offset onto it |
| 6 | follows the other sensor through the diff low and high points: a line onto it |

A sensor with flag 5 or 6 is only as well calibrated as the sensor it follows:
read that sensor's flag, in its own column, as well. -1 in `calstat` or on the
Calibration tab means no reading at all.

**Relative humidity** is computed from the calibrated temperature, pressure and
h2o, so `bme_RH.flag` holds all three of their flags, one digit each in that
order: `206` is temperature from its own zero and span, pressure raw, h2o
following the other sensor through two diff points. It is always three digits;
software that reads it as a number shows `006` as `6`.

**Data written before this change** used other flags: -1 raw, 0 own zero and
span, 1 differential plus an absolute offset, 2 differential only, 3 differential
offset, 4 single-point offset, and the RH flag was the sum of the three. A
logger with the new flags reports `"flags":2` in `calinfo`.

### `set` — enter values by hand

Stores a reference value and the corresponding sensor reading without measuring
anything. Useful for entering figures from a calibration certificate or from an
earlier session. Requires exactly five parameters.

```
set/<zero|span>/<quantity>/<sensor>/<reference>/<measured>
```

```
set/zero/co2/1/12.07/13.08      sensor 1 read 13.08 ppm when the true value was 12.07
set/span/co2/1/376.87/402.87    sensor 1 read 402.87 ppm when the true value was 376.87
```

Unlike `cal`, `set` ignores the timing rules above, so a `span` can be entered
without a preceding `zero`, and it does not disturb the timers of a measured
zero or low point. The type, quantity and sensor number are checked, and
`set/span/pressure` is refused.

### `show_cal`

Prints every stored calibration value, including values collected in a session
that has not been saved yet. Works with or without a session.

```
show_cal
```

```
Calibration coefficients:
  - sen_co2_0_zero: 13.08
  - sen_co2_0_span: 402.87
  - sen_co2_0_diff: nan
  ...
```

The names read `<sen|ref>_<quantity>_<sensor>_<type>`, where `ref_` is the known
reference value and `sen_` is what the sensor read. For the `diff` type, `ref_`
holds the low value and `sen_` the high one. `nan` means not calibrated.

### `cal_reset`

Clears every stored calibration coefficient, for every quantity and sensor.
This is the "Reset all" button on the Calibration tab. It does not need a
session: if none is open it opens and closes one itself, so the whole reset
costs a single write to flash.

```
cal_reset
```

### `cal_select`

Chooses which quantity and sensor the dashboard's live reading follows. It
changes nothing that gets logged and no calibration depends on it — `cal` and
`set` always take their quantity and sensor as explicit parameters.

```
cal_select/<quantity>/<sensor>[/<differential quantity>]
```

```
cal_select/co2/1
cal_select/co2/1/h2o
```

Until a selection is made the logger does not read a sensor for the dashboard
at all, which keeps the web interface off the I2C bus unless someone is
actually watching a value.

### Machine-readable replies

For programs driving a calibration over USB, such as
[`tools/calibrator`](tools/calibrator/README.md). Each command answers with one
line `@<type> <JSON>`, so a program can pick it out of everything else the
console prints. Missing values are `null`. On an ESP32-S3 the same lines can be
fetched over WiFi with [`GET /api/at/<n>`](#the--lines-over-wifi).

| Command | Reply |
| --- | --- |
| `calinfo` | `@info {"dev","ver","board","mac","utc","clock","avg","flags"}`: identity, the logger's clock as a UTC epoch (`null` if none), where that time came from, how many seconds a `cal` step averages (`calavg`), and `"flags":2` for the [calibration flags](#calibration-flags) as they are now |
| `caljson` | `@cal {"open","pending","utc","q":[{"name","unit","zu","su","modes","n","t_low","t_high","s":[{"gain","offset","flag","ref_zero","sen_zero","ref_span","sen_span","ref_diff","sen_diff","t_zero","t_span"}]}]}`: every quantity, its units (reading, zero and span reference), the steps it allows, its sensor count and per sensor the coefficients and every stored point at full precision. The `t_` fields say when the points were measured, in epoch seconds, `null` without a date |
| `calstat` | `@live {"open","pending","running","q","unit","utc","v":[{"s","raw","cal","flag"}]}`: session state and a fresh reading of every sensor of the selected quantity (`cal_select`) |
| `calstat/all` | The same, with `"all":true` and a reading of every sensor of **every** quantity, each element naming its quantity: `{"q","s","raw","cal","flag"}`. About 14 sensor reads on a COSIME board |

`calput/<stored name>/<value>` writes one stored point exactly as given, for
example `calput/sen_co2_1_diff/412.5`; `nan` as the value clears it. It reaches
every point `show_cal` lists, the differential ones included, needs a session,
and answers `@put {"name","ok"}`. The calibrator app uses it to restore a backup
after the filesystem has been flashed, which erases the stored calibration.

Writing a value drops the date of its point. The date is a stored value too,
`time_<quantity>_<sensor>_<zero|span>` in minutes since 2020-01-01 UTC, so write it
after the values. For the differential the sensor number says which point is meant:
`time_co2_0_diff` is the low one, `time_co2_1_diff` the high one.

While a `cal` step measures, it prints `@sample {"q","s","i","n","v"}` for each
reading: reading `i` of `n`. At the end it prints one `@step {"kind","q","s","point","ref","meas","n","ok","code","err","manual","utc"}`
per sensor, where `n` is how many readings `meas` averages; `set` prints one too,
with `"manual":true` and `n` 0. A step's `ref` is in
the quantity's own unit, so an h2o span reference appears already converted
from the dew point.

### Worked examples

A full zero and span calibration of one CO<sub>2</sub> sensor, saved in a single
write to flash:

```
cal_start
cal/zero/co2/1                 (flush with zero gas, wait ~10 s for the reading)
cal/span/co2/1/409.87          (flush with 409.87 ppm span gas, at least 10 s later)
show_cal                       (check the values before committing to them)
cal_stop
```

A differential calibration comparing two sensors, where the second run went
wrong and is thrown away:

```
cal_start
cal/diff/co2/low               (both sensors at the low concentration)
cal/diff/co2/high              (both sensors at the high concentration, at least 10 s later)
cal_discard                    (nothing is written; the old values remain)
```

Entering values from a certificate for both sensors:

```
cal_start
set/zero/co2/0/0.0/1.42
set/span/co2/0/400.0/398.15
set/zero/co2/1/0.0/2.07
set/span/co2/1/400.0/403.44
cal_stop
```

### Replies

A command that succeeds prints its own progress messages and nothing else. A
command that fails prints one of these, in addition to a line explaining what
was wrong:

| Reply | Meaning |
| --- | --- |
| `Unknown cmd` | No such command |
| `Too few parameters` | Not enough parameters |
| `Too many parameters` | Too many parameters |
| `Numeric value expected` | A sensor number or reference value was not a number |
| `Incorrect Payload Format` | An unknown quantity, calibration type, or something other than `low`/`high` |
| `Can't do now` | No session open, or a session is already open |
| `Value out of range` | A sensor number past the end, or a year `settime` refuses |

Calibrations rejected by the timing rules are reported in the step's summary
line, for example
`co2 s1 span: REJECTED (under 10 s since the zero - is the span gas stable?)`.

### Built-in commands

H4, the framework underneath, adds its own commands. Run `help` for the full
list, which depends on how the framework is configured — the reporting commands
(`h4/show/...`) are compiled out in this build, because `H4P_LOG_MESSAGES` is 0.
The ones worth knowing:

| Command | What it does |
| --- | --- |
| `help` | Lists every available command |
| `h4/reboot` | Restarts the logger |
| `h4/clear` | Erases all stored settings, but not the calibration |
| `h4/factory` | Factory reset; the calibration is kept here too |

The calibration lives in a file of its own, `/cal.dat`, which neither command
touches. To erase it, use `cal_reset`. `show_cal` prints the values, and every
`cal_stop` appends them to `calibration_<date>.csv` on the SD card.

`h4/factory` is also the way back into access-point mode: it clears the stored
Wi-Fi credentials, so the logger starts its own hotspot on the next boot.
Follow it with `h4/reboot`.

### Over HTTP

Every command above is also reachable at `GET /rest/<command>/<parameters>`,
protected by the same login as the dashboard on a joined network (on the
logger's own hotspot there is no login; the hotspot password is the protection):

```bash
curl -u admin:datalogger http://<logger-address>/rest/show_cal
curl -u admin:datalogger http://<logger-address>/rest/cal/zero/co2/1
```

The reply is JSON — `res` is 0 on success, and `lines` holds what the command
printed:

```json
{"res":0,"msg":"OK","lines":["Calibration coefficients:","  - sen_co2_0_zero: 13.08"]}
```

Alongside the commands there are a few read-only endpoints the dashboard uses,
which are also handy for scripted monitoring:

| Endpoint | What it returns |
| --- | --- |
| `GET /api/status` | One JSON snapshot of everything on the Status tab |
| `GET /api/events` | The same payload once a second, as a server-sent event stream |
| `GET /api/cal` | Stored calibration coefficients, as JSON |
| `GET /api/wifi/scan` | Networks the logger can see (access-point mode only) |
| `GET /api/at/<n>` | The `@` lines and messages from line `<n>` on (ESP32-S3 only, see below) |

#### The `@` lines over WiFi

`/rest` returns only a command's messages, and only those printed while it runs.
The [machine-readable `@` lines](#machine-readable-replies) go to USB, and a
calibration step's results arrive seconds after its command has returned. So an
ESP32-S3 logger also keeps its last 16 KB of `@` lines and messages, numbered, and
serves them at `GET /api/at/<n>`, as plain text:

```
next 43 first 7 more 0
41 @live {"open":false,...}
42 Calibration steps now average 20 s
```

The first line gives the number the next line will get, the oldest line still
kept, and whether the reply stopped early (`more 1`: ask again at once). Then come
the lines numbered `<n>` and up, each after its number. A program sends commands
to `/rest/<command>` and asks for `/api/at/<next>` about once a second. To start
without old lines, ask for a number past the end (`/api/at/4294967295`): the
reply carries only the first line. A `next` below the number asked for means the
logger has restarted and numbers from 1 again; a `first` above it means lines
were dropped before they were fetched. This is how YedaCalibrator works over WiFi.

## Prerequisites
- Requires a GPS module for date, time and location

The following sensors/components are implemented currently:
- [Texas Instruments ADS1115](https://www.ti.com/product/ADS1115) analogue multiplexer
- [Texas Instruments TCA9548](https://www.ti.com/product/TCA9548A) i<sup>2</sup>c multiplexer
- MicroSD card data storage with circular storage buffer: when the card is full,
  the oldest `data_` and `status_` files are deleted
- Analogue battery charge reading (voltage)
- Environmental physics equations
- [Sierra Wireless XA1110](https://source.sierrawireless.com/devices/positioning-modules/xa1110/) GPS module
- [Sensirion SCD-30](https://sensirion.com/products/catalog/SCD30) CO<sub>2</sub> sensor
- [DFRobot SEN0465](https://www.dfrobot.com/product-2510.html) O<sub>2</sub> sensor
- [Bosch BME280](https://www.bosch-sensortec.com/products/environmental-sensors/humidity-sensors-bme280/) air temperature, relative humidity & pressure sensor
- [Melexis MLX90614](https://www.melexis.com/en/product/MLX90614/Digital-Plug-Play-Infrared-Thermometer-TO-Can) thermal radiation sensor
- WIFI & web interface
- Zero, span and differential calibration of every measured quantity, controlled
  from the web interface or the serial port (see [Serial commands](#serial-commands)),
  collected into sessions so a calibration is written to flash only once

To be done:
- Single-bus operation (`I2C_MULTI 0` in `src/config.h`) does not currently
  compile; only the multiplexed dual-bus configuration builds
- When the dashboard pre-fills the "Span gas" box for water vapour it shows the
  stored mole fraction, although the box expects a dew point. Displaying it as a
  dew point needs a mole-fraction-to-dew-point conversion, which
  `lib/Environmental` does not have yet
- Guard the differential-to-absolute conversion against division by zero when
  the two differential calibration points are nearly equal
- The differential check that rejects a high calibration point too close to the
  low one uses a fixed threshold of 100, regardless of the unit of the quantity
  being calibrated
- Cache the calibration coefficients instead of re-reading twelve stored values
  on every conversion, once per second per quantity

## How to Cite

This citation does not work yet. Simply cite the github repository as a website for now:
Muller (2025). *yedalog_datalogger: Asynchronous datalogger*

## License

This software is distributed under the GNU GPL version 3. Any modification of the code in this repository may only be released under the same license, and with attribution of authorship of the original code (i.e., citation above).
