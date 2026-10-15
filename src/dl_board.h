#pragma once
// ============================================================================
//  Board abstraction: pins and per-board constants
//
//  Everything that differs between the Wemos D1 mini (ESP8266) and the COSIME
//  baseboard (ESP32-S3) lives here. The rest of the project asks this header
//  rather than testing ARDUINO_ARCH_* inline, following the same pattern as
//  heap_free_now() / heap_max_block_now() in dl_core.h.
//
//  Selected by -DDL_BOARD_COSIME=1 in platformio.ini. Absent, everything below
//  resolves to exactly what the ESP8266 build has always used, so that build is
//  unchanged by the existence of this file.
// ============================================================================

#include <Arduino.h>
#include <Wire.h>       // dl_wire_begin()
#include <SPI.h>        // dl_spi_begin()

#ifndef DL_BOARD_COSIME
#define DL_BOARD_COSIME 0
#endif

// Duty cycling is milestone 5. Milestone 3 ports the logger always-on, so that a
// misbehaving sensor is unambiguously a sensor and not the power scheme.
#ifndef DL_DUTY_CYCLE
#define DL_DUTY_CYCLE 0
#endif

#if DL_BOARD_COSIME
// ---------------------------------------------------------------- COSIME ----
// Pin numbers read out of pcb/baseboard/kicad/COSIME.kicad_pcb, not guessed.
// They happen to match the ESP32-S3 Arduino variant defaults exactly (SDA=8,
// SCL=9, SS=10, MOSI=11, SCK=12, MISO=13, A0=1) - a coincidence worth naming,
// because it means a missing definition here fails silently rather than loudly.
#define DL_PIN_LATCH      3     // TURN_OFF: HIGH holds the 3V3 rail on
#define DL_PIN_LED        2     // User LED via R18
#define DL_PIN_BUTTON    21     // SW3 "WiFi" button, active low, ext pull-up + RC
#define DL_PIN_SDA        8
#define DL_PIN_SCL        9
#define DL_PIN_SD_CS     10
#define DL_PIN_SD_MOSI   11
#define DL_PIN_SD_SCK    12
#define DL_PIN_SD_MISO   13
#define DL_PIN_BATT       1     // ADC1_CH0, behind a 4k7/4k7 divider
#define DL_PIN_GPS_PWR   17     // PWR_SW1: low-side FET grounding the Qwiic GPS
#define DL_PIN_GPS2_PWR  18     // PWR_SW2: same again for J11 (Ext_2), the UART GPS
// J11 (Ext_2) carries the u-blox M8N: pin 1 is GROUND, switched by U8B from
// PWR_SW2 above; pin 2 is +3.3V; pins 3 and 4 are GPIO6 and GPIO7. Which of the
// two is the ESP32's RX is discovered at runtime rather than assumed - see
// GPS::detect(). Leaving PWR_SW2 low means the receiver has no ground and reads
// as silence, which is indistinguishable from a wiring fault; the Qwiic GPS lost
// an afternoon to exactly that on the first COSIME boot.
#define DL_PIN_GPS_RX_A   6
#define DL_PIN_GPS_RX_B   7
#define DL_PIN_PG        14     // charger power-good, open drain, active low
#define DL_PIN_MUX_A0    38     // TCA9548A address select - see dl_mux_address_begin
#define DL_PIN_MUX_A1    47
#define DL_PIN_MUX_A2    48

// Battery: R19/R20 are 4k7/4k7, so the pin sees exactly half the cell voltage.
// A full 4.2 V cell puts 2.1 V on the pin, well above the 0 dB full scale, so the
// ADC needs 11 dB attenuation - see dl_adc_begin().
#define DL_BATT_DIVIDER   2.0f
#define DL_BATT_ABSENT_MV 2500  // below this there is no cell, or none worth reading

// Latch polarity. HIGH holds the rail on, per the schematic annotation - but the
// bench procedure in tools/bringup exists precisely to confirm that with a jumper
// wire before anyone trusts it. If step 0.2 shows the opposite, flip this rather
// than hunting for the assumption in the code.
#define DL_LATCH_ACTIVE  HIGH

#define DL_RTC_SOURCE_NAME "ds3231"
#else
// ------------------------------------------------------ Wemos D1 mini -------
// The 8266 build has exactly two pin constants and inherits the rest from the
// core: SDA/SCL are core macros (D2/D1) and the SD card uses the default SPI.
// Reproduced here so both boards are described in one place.
#define DL_PIN_SD_CS     15     // D8
#define DL_PIN_BATT      A0
#define DL_BATT_DIVIDER   1.0f  // the divider is folded into the 4200 mV constant
#define DL_BATT_ABSENT_MV 1025  // == the historic raw<250 threshold, in mV

#define DL_RTC_SOURCE_NAME "rtc"
#endif

// Debug log to dbg.csv on the card. Set to 0 in platformio.ini for a production
// build: at 1 every logged event costs an open/append/flush/close on the SD card,
// which is real time and real energy on a duty-cycled wake. It exists because a
// test with both cables unplugged has no other witness.
#ifndef DL_DEBUG_LOG
#define DL_DEBUG_LOG 0
#endif

// How long to wait for a first GPS fix before falling back to the persisted clock.
// Two minutes is right for an always-on 8266 that has all the time in the world.
// It becomes 0 on a duty-cycled COSIME, where a wake is shorter than the grace
// period and the fallback would otherwise never fire - which is the whole reason a
// unit with no GPS currently never logs at all.
#ifndef DL_BOOT_GPS_GRACE_MS
#if DL_BOARD_COSIME && DL_DUTY_CYCLE
#define DL_BOOT_GPS_GRACE_MS 0
#else
#define DL_BOOT_GPS_GRACE_MS 120000
#endif
#endif

// ---------------------------------------------------------------------------
//  The power latch
//
//  COSIME switches its own 3V3 rail with a discrete FET soft-latch: U9
//  (FDC658AP, P-FET) passes the rail, U7 (FDC6561AN, N-FET) pulls its gate down.
//  TWO things pull that gate in PARALLEL - the DS3231 SQW line, and GPIO3
//  (TURN_OFF). Either one alone holds the rail up, so BOTH must be released to
//  power down. SQW is a level, not a pulse: it stays low for as long as A1F is
//  set, which is why A1F is left standing for the whole wake and cleared only in
//  dl_power_off().
//
//  GPIO3 still has to be asserted here, and the reason is the SW2 button wake
//  rather than the alarm. SW2 pulls the gate only while it is physically held;
//  A1F is clear on that path so SQW is high, and nothing else would keep the
//  board alive the moment the button is released.
//
//  This has to happen before anything else can go wrong, and setup() is not
//  available: H4 defines it (H4.cpp:392) and calls the weak h4setup() from there.
//  initVariant() is the only earlier hook, declared weak by both cores
//  (esp32-hal-misc.c:222, called from initArduino() at :308) and running after
//  init() - so the GPIO HAL is up - but before the Arduino task and before any
//  constructor of ours. On the ESP8266 the core's empty version is used.
// ---------------------------------------------------------------------------
#if DL_BOARD_COSIME
extern "C" void initVariant() {
  pinMode(DL_PIN_LATCH, OUTPUT);
  digitalWrite(DL_PIN_LATCH, DL_LATCH_ACTIVE);

  // PWR_SW1 must be defined this early too, for a different reason. It gates the
  // GPS's GROUND through one half of the FDC6561AN, there is no gate pull-down,
  // and ESP32-S3 pins are high-Z until configured - so between power-on and the
  // first pinMode the GPS's state is whatever the gate happens to float to.
  //
  // Driven HIGH, and never dropped on this board revision. Low-side switching
  // does not actually remove power: J12 pin 2 sits on +3V3 permanently and J12
  // pins 3/4 are on the main I2C bus behind the 4k7 pull-ups, so opening the
  // ground makes the GPS back-power through those pull-ups and its own ESD
  // diodes. Its local ground floats to about a diode below 3V3 - alive enough to
  // keep loading, or holding, a bus that also carries the DS3231 and the
  // TCA9548A. A held SDA there hangs everything in a way no soft reset clears.
  // Nothing in this firmware calls dl_gps_power(false); see the note there.
  // (J11's switch, PWR_SW2, is different and IS switched - see below.)
  pinMode(DL_PIN_GPS_PWR, OUTPUT);
  digitalWrite(DL_PIN_GPS_PWR, HIGH);

  // PWR_SW2 is the opposite case: driven LOW, and switched at runtime. J11 is not
  // on the I2C bus, so opening its ground strands nothing - provided the UART pins
  // are floated first (GPS::end()). Defined here for the same no-pull-down reason
  // as PWR_SW1: left floating, the gate decides for itself whether the receiver
  // is on. It is off until a GPS window is due - see dl_gps_uart_power().
  pinMode(DL_PIN_GPS2_PWR, OUTPUT);
  digitalWrite(DL_PIN_GPS2_PWR, LOW);
}
#endif

// Bring up I2C on the right pins. The 8266 has always used the core defaults and
// keeps doing so; passing pins there would change nothing but adds a way to be wrong.
inline void dl_wire_begin() {
#if DL_BOARD_COSIME
  Wire.begin(DL_PIN_SDA, DL_PIN_SCL);
#else
  Wire.begin();
#endif
}

// The TCA9548A address is GPIO-selected on COSIME rather than strapped. Scanning
// showed it lands on 0x70 anyway via the breakout's own pull-downs, but that is a
// property of the module the schematic does not show. Drive them, so 0x70 is a
// decision rather than luck.
inline void dl_mux_address_begin() {
#if DL_BOARD_COSIME
  pinMode(DL_PIN_MUX_A0, OUTPUT); digitalWrite(DL_PIN_MUX_A0, LOW);
  pinMode(DL_PIN_MUX_A1, OUTPUT); digitalWrite(DL_PIN_MUX_A1, LOW);
  pinMode(DL_PIN_MUX_A2, OUTPUT); digitalWrite(DL_PIN_MUX_A2, LOW);
#endif
}

// The SD card is on the default SPI bus on the 8266. On the S3 nothing is default -
// SdFat would silently drive whatever the core picked - so name the pins.
inline void dl_spi_begin() {
#if DL_BOARD_COSIME
  SPI.begin(DL_PIN_SD_SCK, DL_PIN_SD_MISO, DL_PIN_SD_MOSI, DL_PIN_SD_CS);
#endif
}

// ADC front end. A 4.2 V cell reads 2.1 V at the pin, above the 1.1 V full scale of
// the default 0 dB attenuation, so without this every reading pins at maximum.
inline void dl_adc_begin() {
#if DL_BOARD_COSIME
  analogSetPinAttenuation(DL_PIN_BATT, ADC_11db);
#endif
}

// The Qwiic GPS connector's ground is switched by a low-side FET on COSIME, so the
// GPS is dead until this is asserted. On the 8266 the GPS is simply always powered.
//
// NOTHING CALLS THIS WITH false ON THIS BOARD REVISION, and that is deliberate -
// see the reasoning in initVariant() above. The signature is kept because a
// respin that moves the switch high-side onto J12 pin 2 makes a real cutoff
// possible, at which point scheduling can start using it. Until then GPIO17 is
// asserted once, at reset, and left alone.
inline void dl_gps_power(bool on) {
#if DL_BOARD_COSIME
  pinMode(DL_PIN_GPS_PWR, OUTPUT);
  digitalWrite(DL_PIN_GPS_PWR, on ? HIGH : LOW);
#else
  (void)on;
#endif
}

// J11, the UART GPS. Switched for real, unlike J12 above: nothing else shares
// the connector's signals, so opening the ground removes the receiver's power
// instead of rerouting it through a bus. Grounded only while a GPS window is due
// or open - the M8N draws ~25 mA, five times the duty-cycled average of the rest
// of the board.
//
// This was missing entirely at first: dl_gps_power() above drove both switches,
// nothing ever called it, and PWR_SW2 floated. The receiver had no ground, read
// as silence, and detection reported "not fitted" for a module that was wired
// correctly.
//
// Callers float the UART pins (GPS::end()) BEFORE switching off.
inline void dl_gps_uart_power(bool on) {
#if DL_BOARD_COSIME
  pinMode(DL_PIN_GPS2_PWR, OUTPUT);
  digitalWrite(DL_PIN_GPS2_PWR, on ? HIGH : LOW);
#else
  (void)on;
#endif
}

// ---------------------------------------------------------------------------
//  External power (charger power-good)
//
//  Answers a question the battery ADC cannot: is anything feeding the charger?
//  Without it, "no battery" and "no battery but the charger is holding the
//  divider above the absent threshold" are indistinguishable, and a log file can
//  never say whether a unit was on charge.
//
//  U1's PG output is OPEN DRAIN and active low - it pulls down when external
//  power is good and floats otherwise - so the pin needs a pull-up and the sense
//  is inverted. Tri-state rather than bool, because "this board has no such pin"
//  is a different answer from "no external power", and the ESP8266 must be able
//  to say so instead of reporting a convincing false.
// ---------------------------------------------------------------------------
enum dl_power_state : int8_t {
  DL_PWR_UNKNOWN = -1,   // no power-good input on this board
  DL_PWR_ABSENT  =  0,
  DL_PWR_PRESENT =  1
};

inline void dl_ext_power_begin() {
#if DL_BOARD_COSIME
  pinMode(DL_PIN_PG, INPUT_PULLUP);
#endif
}

inline dl_power_state dl_ext_power() {
#if DL_BOARD_COSIME
  return digitalRead(DL_PIN_PG) == LOW ? DL_PWR_PRESENT : DL_PWR_ABSENT;
#else
  return DL_PWR_UNKNOWN;
#endif
}
