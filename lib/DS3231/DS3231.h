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

    // --- Alarm 1: the wake source ------------------------------------------
    //
    // SQW is what closes the power latch, and A1F is what holds SQW low. The
    // alarm flag is therefore not housekeeping on this board - it is the power
    // switch, and the order these are called in decides whether the board lives.

    // Arm Alarm1 for one instant (full date match), enable the interrupt output,
    // and clear A1F last. Does NOT check that the target is in the future - the
    // caller must, because an alarm in the past means the board powers off and
    // never wakes, recoverable only by pressing the wake button.
    bool arm_alarm(uint32_t epoch);

    // Clear A1F. MUST NOT run before the latch pin is asserted: A1F holds SQW
    // low, SQW holds the rail on, so clearing it while the firmware is not yet
    // holding GPIO3 kills the board instantly, mid-boot.
    bool clear_alarm_flag(void);

    // Has Alarm1 fired? Read at boot BEFORE clearing, to learn whether the alarm
    // or the button woke us.
    bool alarm_fired(void);

  private:
    bool rd(uint8_t reg, uint8_t* buf, uint8_t n);
    bool wr(uint8_t reg, const uint8_t* buf, uint8_t n);
    bool read_status(uint8_t& status);

    bool _present = false;
    bool _osf     = true;   // assume untrusted until proven otherwise
};

#endif
