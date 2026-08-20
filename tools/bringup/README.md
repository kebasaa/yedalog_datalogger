# COSIME bring-up

The baseboard has never been powered. These steps prove the power scheme **before**
any datalogger firmware exists, so that a later fault is unambiguously firmware and
not wiring.

Work through them in order. Do not skip to the datalogger.

---

## Milestone 0 — bench, no firmware, module not fitted

You need a current-limited bench supply (set ~200 mA) and a multimeter. Feed the
battery input (J1) rather than USB, so the latch is actually in control.

### 0.1 Rails

| Check | Expected |
|---|---|
| Current draw at power-on | a few mA, not the limit |
| U3 (S7V8F3) VOUT, net `+VIN` | 3.3 V |
| Net `+3.3V` (after the U9 P-FET) | 0 V until the latch closes |

**If `+VIN` is 0 V, stop.** `U3` pin 1 `~SHDN` is wired to GND in the design
(`COSIME.kicad_pcb:3810`). That pin is active-low with an internal pull-up, so as
drawn the regulator is held permanently disabled. Lift the pin and let it float, or
tie it to `+VIN`, and re-check. This is the one issue that blocks everything else.

### 0.2 The latch — the most important measurement in the project

Every line of power-management firmware depends on the answers.

1. **Short the DS3231 `SQW` pin to GND.** Does `+3.3V` come up?
   *Expected yes* — this is the RTC alarm switching the board on.
2. With the rail up, **tie the `GPIO3` pad to 3V3**, then **remove the SQW short**.
   Does the rail stay up?
   *Expected yes* — this is firmware holding itself alive.
3. **Tie `GPIO3` to GND.** Does the rail drop?
   *Expected yes* — this is the board powering itself off.
4. **Press SW2** ("Turn_On"). Does the rail come up?

Record the actual answers. **If step 2 or 3 behaves opposite to the above, the latch
polarity is inverted** and `DL_LATCH_ACTIVE` in `src/dl_board.h` must flip — far
cheaper to discover here than in a field deployment.

### 0.3 Battery sense

With a known voltage (say 3.80 V) on the battery input, measure at `GPIO1`.
*Expected half the input* — R19/R20 are 4k7/4k7, so ~1.90 V. Confirm the ratio;
`DL_BATT_DIVIDER` depends on it.

> Note: that divider is a permanent ~450 µA drain on the raw cell and is **not**
> switched with the 3.3 V rail. It will show up in any sleep-current measurement.

---

## Provisioning a new board

A board needs BOTH the firmware and the filesystem:

```bash
pio run -e esp32s3-devkitc -t upload -t uploadfs
```

LittleFS is not formatted from the factory and H4 mounts it without format-on-fail
(`H4PStatic.cpp:101`), so skipping `uploadfs` gives `mount failed (-84)` at every
boot. It is not fatal - the logger runs - but the config service has nowhere to
keep WiFi credentials or calibration globals.

Flash over the NATIVE USB socket (auto-reset works there) and watch the console on
the UART socket. The CDC console is not trustworthy: it delivers for a few seconds
after reset, then stops permanently, never accepts input, and under load drops
whole flushed lines.

## Milestone 1 — `01_latch`

Fit the module. Standalone sketch, no H4, no datalogger.

```bash
cd tools/bringup/01_latch && pio run -t upload && pio device monitor
```

It asserts the latch in `initVariant()` — before `setup()`, before anything else —
blinks the LED, prints uptime, and reports the WiFi button.

**Run it on battery, not USB.** On USB the DevKitC's own regulator keeps the module
alive from VBUS and the latch proves nothing.

Type `off` to release the latch. On battery the board must die within milliseconds.

## Milestone 2 — `02_ds3231`

```bash
cd tools/bringup/02_ds3231 && pio run -t upload && pio device monitor
```

Scans I2C, reads/sets the clock, arms an alarm, and can power off. `help` lists the
commands. The sequence that matters:

```
scan                 -> expect 0x68 (DS3231) and 0x70 (TCA9548A)
set 2026 8 18 14 30 0
alarm 60
off                  -> board dies, and wakes ~60 s later
```

Then **deliberately break it twice**, so you have seen both failure signatures:

- `badalarm` arms an alarm in the past. The board powers off and **never wakes** —
  you must press SW2. This is what an overrunning wake cycle would cause, and it is
  why the real firmware re-reads the clock and verifies the alarm is in the future.
- `brick` clears the alarm flag *before* asserting the latch. The board dies
  instantly, mid-boot. This is the one ordering mistake that must never ship.

Also confirm what **SW2** actually does to the DS3231 — it pulls the `!RST`/`BAT` net
through R3, which the schematic does not fully explain. Watch whether it sets `A1F`,
clears it, or resets the clock. The answer decides whether wake classification can
rely on `A1F` alone.
