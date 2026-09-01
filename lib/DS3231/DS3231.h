/*
 * DS3231 - battery-backed real-time clock
 *
 * Unlike every other I2C device in this project, the DS3231 sits on the MAIN bus
 * next to the TCA9548A, not behind it. There is deliberately no setMultiplexer()
 * here: adding one would invite a caller to select a channel first, which would
 * point the bus away from the very chip it is trying to read.
 *
 * Arduino.h and Wire.h only - like lib/Battery, this stays independent of src/ so
 * it can compile for any board.
 */

#ifndef DS3231_h
#define DS3231_h

#include <Arduino.h>
#include <Wire.h>

class DS3231 {
  public:
    DS3231(void);

    // Probe the chip. False means nothing acknowledged at the address - no cell
    // fitted, wrong bus, or held in reset. Records the oscillator-stop flag so
    // lost_power() can be asked afterwards.
    bool init(void);

    // Current time as a UTC epoch. False when the chip is absent OR when the
    // oscillator has stopped since the clock was last set.
    //
    // That second case is the one that matters. A DS3231 that has never had a
    // coin cell fitted comes up RUNNING, from an arbitrary register state, and
    // will happily report a well-formed timestamp from the year 2000 or 2165.
    // Refusing to return it is what stops a whole day of samples being written
    // under a garbage date - a reading that is not obviously wrong is far more
    // expensive than no reading at all.
    bool read(uint32_t& epoch);

    // Set the clock and clear the oscillator-stop flag, which is the act of
    // saying "this time is now trusted".
    bool write(uint32_t epoch);

    // True if the oscillator stopped since the last write() - i.e. the time in
    // the chip is meaningless. Sampled by init() and refreshed by read().
    bool lost_power(void) const { return _osf; }

    bool is_present(void) const { return _present; }

    // --- Alarm 1: the power switch -----------------------------------------
    //
    // On the COSIME board SQW is not a wake pulse, it is a level. U7/U9 are a
    // discrete FET soft-latch and SQW is one of two parallel pull-downs on the
    // P-FET gate (the other is the MCU's TURN_OFF pin). A1F holds SQW low, so:
    //
    //     alarm fires -> A1F set -> SQW low  -> rail ON
    //     A1F cleared          -> SQW high -> that hold released
    //
    // clear_alarm_flag() is therefore the off switch, not housekeeping.

    // Put INT/SQW into the state this board needs, and do it at boot rather than
    // waiting until an alarm is armed. Two bits decide whether the pin works at
    // all, and both default AGAINST us on a chip that has just powered up:
    //
    //   A1IE  - power-on default 0, so alarm 1 is not connected to the pin and it
    //           simply idles high however correctly the alarm is set.
    //   BBSQW - power-on default 0, which puts INT/SQW into HIGH IMPEDANCE
    //           whenever VCC falls below VPF. That is exactly the sleep
    //           condition, so the alarm sets A1F but the pin cannot pull the gate
    //           and the board never wakes itself.
    //
    // Also clears EOSC (oscillator keeps running on the cell) and sets INTCN
    // (alarm interrupt, not square wave). Read-modify-write: A2IE and the RS bits
    // belong to whoever set them.
    bool configure_output(void);

    // Raw control and status, for a diagnostic that can explain the pin rather
    // than requiring a meter on it.
    bool read_registers(uint8_t& control, uint8_t& status);

    // The seven timekeeping bytes and the four ALARM1 bytes, exactly as stored.
    // Deliberately raw and deliberately not gated on OSF: read()/read_alarm()
    // both refuse without a trusted clock, which hides the evidence at precisely
    // the moment it is wanted.
    //
    // ALARM1 shares the battery-backed register domain with the clock, so
    // comparing it against the value last armed separates the two ways backup can
    // fail: bytes retained with OSF set means VBAT holds the registers but the
    // oscillator stopped, while zeroed bytes mean VBAT is not reaching the chip
    // at all. Those need completely different fixes.
    bool read_raw(uint8_t time[7], uint8_t alarm1[4]);

    // Arm Alarm1 for one instant (full date match) and enable the interrupt
    // output. Does NOT clear A1F and does NOT power anything off, so the caller
    // can still verify afterwards. Does NOT check that the target is in the
    // future either - the caller must, because an alarm in the past means the
    // board powers off and never wakes, recoverable only by pressing SW2.
    bool arm_alarm(uint32_t epoch);

    // Release SQW. This is the power-off action: call it only when the board is
    // meant to stop, after the next alarm is armed and verified. While TURN_OFF
    // is still asserted the rail survives this, which is what lets a diagnostic
    // clear the flag without dying - but do not rely on that as a safety net.
    bool clear_alarm_flag(void);

    // Has Alarm1 fired? Read at boot BEFORE clearing, to learn whether the alarm
    // or the button woke us.
    bool alarm_fired(void);

    // The instant Alarm1 is set for, as a UTC epoch. A1F alone cannot tell a
    // genuine wake from a flag left standing since the last cycle - and a stale
    // one matters, because it pulls SQW low the moment power is applied and turns
    // the board on before any firmware exists to have an opinion. Comparing this
    // against the clock does distinguish them: a real wake boots seconds after
    // its alarm, a stale flag is minutes or days past.
    //
    // ALARM1 stores only second/minute/hour/day-of-month, so the month and year
    // come from the current time; a target that lands in the future is resolved
    // to the previous month. Needs a trusted clock and returns false without one.
    bool read_alarm(uint32_t& epoch);

  private:
    bool rd(uint8_t reg, uint8_t* buf, uint8_t n);
    bool wr(uint8_t reg, const uint8_t* buf, uint8_t n);
    bool read_status(uint8_t& status);

    bool _present = false;
    bool _osf     = true;   // assume untrusted until proven otherwise
};

#endif
