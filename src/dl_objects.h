#pragma once
// ============================================================================
//  Datalogger framework internals: Plugin + sensor objects, global state, buffers/structs
//  Auto-relocated verbatim from the old monolithic main.cpp. Included ONLY by
//  datalogger.h (one translation unit). Beginners never need to open this.
// ============================================================================

char* dev_name = "Datalogger";
#if H4P_USE_WIFI_AP
String wifitype = "WIFI: AP mode";
H4P_WiFi h4wifi(dev_name);
#if DL_BOARD_COSIME
// The radio stays off until the WiFi button asks for it. Set here because H4
// starts its services before h4setup(): setting it there was too late, and the
// radio spent every wake trying to join the placeholder network "h4".
static const bool dl_ap_manual_set = (h4wifi.apManual = true);
#endif
#else
String wifitype = "WIFI: Client mode";
H4P_WiFi h4wifi(WIFI_SSID, WIFI_PASS, dev_name);
#endif


#if USE_MQTT
#if H4P_USE_WIFI_AP
H4P_AsyncMQTT h4mqtt;
#else
H4P_AsyncMQTT h4mqtt(MQTT_SERVER);
#endif // H4P_USE_WIFI_AP
uint8_t big[BIG_SIZE];
H4_TIMER mqttSender;
H4_TIMER bigSender;
#endif // USE_MQTT

//H4P_Heartbeat h4hb; // Show uptime

#if USE_HTTPREQ
H4P_AsyncHTTP h4ah;
H4_TIMER httpReqTimer;
//void HTTPClient();
#endif
//void publishDevice(const std::string &topic, const std::string &payload);
//void publishDevice(const std::string &topic, long long payload);

int n_measurements = 0;

// Run a test
#if RUN_TEST
# include <test.h>
Test test;
#endif

// I2C multiplexer (TCA9548A). I2C_MULTI is always 1 (see config.h); it is the
// ABI-shared switch the sensor libraries are compiled against.
#include <TCA9548_multiplexer.h>
MULTI mp;

// --- Distinct set of multiplexer channels actually in use -------------------
// Filled by bind_sensors() as the union of every per-type bus list. All I2C
// health/recovery bookkeeping is indexed by POSITION into this array.
constexpr size_t MAX_I2C_BUSES = 8;               // the TCA9548A has 8 channels
uint8_t i2c_buses[MAX_I2C_BUSES];
size_t  num_i2c_buses = 0;
void i2c_bus_union_add(uint8_t ch) {
  for (size_t i = 0; i < num_i2c_buses; ++i) if (i2c_buses[i] == ch) return;
  if (num_i2c_buses < MAX_I2C_BUSES) i2c_buses[num_i2c_buses++] = ch;
}
int i2c_bus_pos(uint8_t ch) {                     // channel -> position, -1 if unused
  for (size_t i = 0; i < num_i2c_buses; ++i) if (i2c_buses[i] == ch) return (int)i;
  return -1;
}

// MicroSD card reader
#if USE_MICROSD
# include <MicroSD.h>
MicroSD sd;
#endif

// Battery
#if USE_BATTERY
# include <Battery.h>
Battery bat;
#endif

// GPS device
#if USE_GPS
# include <GPS.h>
// The XA1110 is wired to the main I2C bus, not through the TCA9548A (null mux).
GPS gps(nullptr, 0);
#endif

// Battery-backed clock. COSIME only - the Wemos has no such part and keeps using
// the ESP8266 RTC user memory instead. Like the GPS it is on the main I2C bus,
// beside the multiplexer rather than behind it.
#if DL_BOARD_COSIME
# include <DS3231.h>
DS3231 rtc;
bool ds3231_present = false;
// Set from A1F at boot, before it is cleared: true means the alarm woke us,
// false means the wake button or a cold power-on did. Reported, not acted on.
bool woke_on_alarm = false;

// --- User LED (GPIO2) -------------------------------------------------------
// One LED, several things worth saying, so they are ranked and the highest
// active state wins. Driven through one dl_led_update() rather than scattered
// flash calls, so two subsystems cannot fight over it and clearing an error
// returns to the right code instead of to darkness.
enum dl_led_state : uint8_t {
  DL_LED_RUNNING = 0,   // slow blink - alive, logging
  DL_LED_WIFI    = 1,   // faster blink - AP is up
  DL_LED_GPS     = 2,   // solid - GPS fix window open
  DL_LED_ERROR   = 3    // morse SOS - something is wrong
};
bool dl_led_wifi_on  = false;
bool dl_led_gps_on   = false;
bool dl_led_error_on = false;
dl_led_state dl_led_current = DL_LED_RUNNING;
bool dl_led_started = false;
const uint32_t DL_LED_RUN_PERIOD_MS  = 2000;   // slow
const uint32_t DL_LED_WIFI_PERIOD_MS = 400;    // noticeably faster
const uint32_t DL_LED_MORSE_TIMEBASE = 150;

// --- WiFi button (SW3, GPIO21) ----------------------------------------------
// H4 debounces the pin; the click classification is ours, because H4Plugins has
// no multi-click primitive and h4pMultifunctionButton hard-wires reboot/factory.
const uint32_t DL_BTN_DEBOUNCE_MS   = 25;
const uint32_t DL_BTN_MULTI_GAP_MS  = 400;   // window to collect further clicks
const uint32_t DL_BTN_LONG_MS       = 1000;  // held this long = long press
uint8_t  dl_btn_clicks       = 0;
uint32_t dl_btn_down_ms      = 0;
bool     dl_btn_long_fired   = false;
bool     dl_btn_was_down     = false;
H4_TIMER dl_btn_multi_timer  = nullptr;
h4pDebounced* dl_btn         = nullptr;

// The window during which a WiFi button press is honoured. Runs from boot: SW2
// reaches no GPIO, so there is no way to tell a button wake from an alarm wake,
// and with nothing sleeping yet it makes no difference.
const uint32_t DL_WIFI_WINDOW_MS = 300000;   // 5 minutes
// Grace period with zero stations before the AP is dropped again. Must exceed
// the time a phone takes to associate AND load the page, or the radio goes down
// just as somebody connects.
const uint32_t DL_WIFI_IDLE_MS = 120000;
uint32_t dl_wifi_last_station_ms = 0;

// --- GPS scheduling ---------------------------------------------------------
// A "window" is a bounded hunt for a fix. For the UART GPS on J11 it also governs
// power: the receiver is grounded only while a window is due or open (see
// dl_gps_uart_power). The Qwiic GPS on J12 cannot be switched off on this board
// revision, so for it a window governs only when we listen.
const char* const DL_GV_GPS_HOURS = "gps_hours";   // persisted, 0 = never
// Epoch of the last window ATTEMPT, fix or not. Persisted because a duty-cycled
// board reboots every few minutes, so no RAM timer ever reaches 24 h - scheduling
// has to be done against the wall clock. Recording attempts rather than fixes is
// what stops a unit with no sky view from holding a five-minute window open on
// every single wake.
const char* const DL_GV_GPS_LAST = "gps_last";
const char* const DL_GV_LOG_SECS  = "log_secs";    // persisted logging interval

// Which pin the UART GPS talks on and at what rate. Discovered once by
// GPS::detect() and then remembered, because a full sweep is eight combinations
// at about a second each - fine on a bench, ruinous on a five-second wake.
const char* const DL_GV_GPS_RX   = "gps_rx";
const char* const DL_GV_GPS_BAUD = "gps_baud";
// How long to listen on each candidate pin/baud before moving on. A 1 Hz module
// emits a sentence every second, so anything much under this reports a false
// negative on hardware that is present and working.
const uint16_t DL_GPS_DETECT_MS = 1300;

// --- Duty cycling -----------------------------------------------------------
// Runtime, persisted, and OFF by default. A build flag would be simpler, but
// turning duty cycling off again would then mean reflashing - and reflashing
// needs the board awake and reachable, which is exactly what it stops being when
// this misbehaves. Off by default so a freshly flashed board never sleeps until
// somebody asks it to.
const char* const DL_GV_SLEEP = "sleep_on";
bool     duty_sleep_enabled = false;
bool     duty_sample_done   = false;   // at least one row written since this wake
H4_TIMER duty_window_timer  = nullptr;
H4_TIMER duty_retry_timer   = nullptr;
// How long to wait before re-testing a blocked sleep. Short enough that the board
// goes down promptly once WiFi drops, long enough not to spam the console.
const uint32_t DL_SLEEP_RETRY_MS = 30000;
// How long after a duty-cycled wake to take the measurement when no SCD30 is
// fitted: long enough for the sensors probed at boot to have settled.
const uint32_t DL_DUTY_FIRST_SAMPLE_MS = 3000;
// An SCD30 needs far longer. MEASURED on two sensors over two cold starts: CO2
// reads high after power-on, by 1-11 % at 31 s and by up to 3 % at 60 s. The wait
// is counted from power-on and can be changed with warmup/<s>.
const char* const DL_GV_WARMUP = "warm_secs";
const uint32_t DL_WARMUP_DEFAULT_S = 60;
const uint32_t DL_WARMUP_MIN_S     = 3;
const uint32_t DL_WARMUP_MAX_S     = 300;
uint32_t warmup_s = DL_WARMUP_DEFAULT_S;
// If an SCD30 still has no reading by then, keep asking this long before logging
// the row without it.
const uint32_t DL_CO2_WAIT_MAX_MS  = 10000;
const uint32_t DL_CO2_WAIT_STEP_MS = 250;
uint32_t duty_first_sample_at = 0;    // millis() of this wake's measurement, 0 = none pending
uint32_t dl_nap_ms = 0;               // CPU asleep this long during the warm-up (dl_power.h)
// How recently Alarm1 must have been due for A1F to count as a genuine wake
// rather than a flag left standing from a previous cycle. A real wake reaches
// the check about two seconds after its alarm; this is generous against a slow
// boot without being wide enough to mistake an old flag for a fresh one.
const uint32_t DL_ALARM_RECENT_S = 60;

// First-boot / set-device mode. A logger with no usable clock cannot log and
// cannot sleep, and with the radio off by default it cannot be reached either -
// so pressing the wake button on an unconfigured board used to leave a person
// standing in front of something with no way in short of a USB cable. In setup
// mode the AP comes up on its own and stays up until the clock is set.
bool dl_setup_mode = false;
// How long after h4setup() to raise the AP in setup mode. Long enough for H4's
// WiFi service to have finished starting; short enough that somebody standing at
// the board sees the network appear rather than wondering if it worked.
const uint32_t DL_SETUP_WIFI_DELAY_MS = 2000;

// --- Short-boot safe mode ---------------------------------------------------
// A board that resets a second into every boot is unreachable, which is the
// worst failure this thing has - it cannot even be reflashed. After enough
// consecutive short boots, stop doing the things that draw current or hold the
// board busy (the setup AP, the GPS window) so it stays up long enough to be
// plugged in and interrogated.
//
// Only touched on the risky path - incremented when setup mode is ENTERED and
// cleared once the board has survived DL_SHORT_BOOT_S - so a normal clocked
// boot, including every duty-cycled wake, writes nothing. Persisting a counter
// on every wake would be real flash wear for no benefit.
const char* const DL_GV_SHORT_BOOTS = "shortboots";
const uint32_t DL_SHORT_BOOT_S      = 30;   // survive this long and the count clears
const int      DL_SHORT_BOOT_LIMIT  = 3;    // this many in a row triggers safe mode
bool dl_safe_mode = false;
// Used from the shared (both-boards) GPS block, so it needs a compile-time
// spelling that exists everywhere. On the 8266 this folds to a constant false and
// the generated code is identical to having no safe mode at all.
#define DL_IN_SAFE_MODE dl_safe_mode
const uint32_t DL_GPS_HOURS_DEFAULT   = 24;
const uint32_t DL_GPS_WINDOW_MAX_MS   = 300000;    // give up on a fix after 5 min
// The M8N needs about a second after its ground is connected before the first
// NMEA sentence. Listening sooner would call a healthy receiver absent.
const uint32_t DL_GPS_SETTLE_MS       = 1000;
// How often an always-on board (duty cycling off) asks "is a window due?". A
// duty-cycled board asks once per wake instead.
const uint32_t DL_GPS_DUE_CHECK_MS    = 600000;
bool     gps_window_open   = false;
uint32_t gps_window_start_ms = 0;
H4_TIMER gps_window_timer  = nullptr;
H4_TIMER gps_schedule_timer = nullptr;
bool     gps_due           = false;   // decided once per boot, before the probe
const char* gps_due_why    = "";      // short reason, for the console and dbg.csv
uint32_t gps_power_on_ms   = 0;       // 0 = receiver unpowered
bool     gps_seen          = false;   // answered at least once this boot
char     gps_boot_note[64] = "";      // probe result, logged after the BOOT line

// --- Logging interval -------------------------------------------------------
// Runtime-settable; MEASUREMENT_INTERVAL stays the compile-time default so an
// unconfigured board behaves exactly as it always has.
//
// Below the threshold the board must never hand over to the DS3231: a wake cycle
// shorter than the boot it needs could not complete, and the alarm's resolution
// is one second so there is no margin to borrow. MEASURED: boot to "sampling can
// start" is 1.93 s on this hardware with SEN0465_BUSES declaring an unpopulated
// channel (~0.9 s of that is the probe timeout for the absent one). Plus the
// half-second margin asked for, rounded up to a whole second.
// With an SCD30 the warm-up is added on top - see dl_always_on_below_s().
const uint32_t DL_ALWAYS_ON_BELOW_S = 3;
const uint32_t DL_WARMUP_MARGIN_S   = 15;   // start-up, a late CO2 reading, writing the row
uint32_t log_interval_s = MEASUREMENT_INTERVAL;
H4_TIMER sample_timer = nullptr;
#endif

// How long a calibration step averages, in seconds: one reading a second.
// calavg/<s>; kept across restarts. The default is the 10 s it always was.
const char* const DL_GV_CAL_AVG = "cal_avg_s";
const uint32_t DL_CAL_AVG_DEFAULT_S = 10;
const uint32_t DL_CAL_AVG_MIN_S     = 5;
const uint32_t DL_CAL_AVG_MAX_S     = 300;
uint32_t cal_avg_s = DL_CAL_AVG_DEFAULT_S;

// --- Multiplexer sensors ----------------------------------------------------
// One storage/pointer/count trio per type, sized from the *_BUSES list the user
// wrote in main.cpp. Objects are default-constructed here and bound to their
// channel in bind_sensors(). See main.cpp for how to add/remove sensors.

// T, RH, P sensor
#if USE_BME280
#include <BME280_sen.h>
static const uint8_t bme_buses[] = { BME280_BUSES };
constexpr size_t BME_COUNT = sizeof(bme_buses) / sizeof(bme_buses[0]);
static_assert(BME_COUNT <= 2, "Max 2 BME280 sensors (differential calibration compares 2 sensors)");
BME  bme_storage[BME_COUNT];
BME* bme_sensors[BME_COUNT];
#endif

// CO2 sensor
#if USE_SCD30
#include <SCD30.h>
static const uint8_t scd_buses[] = { SCD30_BUSES };
constexpr size_t SCD_COUNT = sizeof(scd_buses) / sizeof(scd_buses[0]);
static_assert(SCD_COUNT <= 2, "Max 2 SCD30 sensors (differential calibration compares 2 sensors)");
SCD  scd_storage[SCD_COUNT];
SCD* scd_sensors[SCD_COUNT];
#endif

// LWR sensor (thermal / IR)
#if USE_MLX90614
#include <MLX90614.h>
static const uint8_t mlx_buses[] = { MLX90614_BUSES };
constexpr size_t MLX_COUNT = sizeof(mlx_buses) / sizeof(mlx_buses[0]);
static_assert(MLX_COUNT <= 2, "Max 2 MLX90614 sensors");
MLX  mlx_storage[MLX_COUNT];
MLX* mlx_sensors[MLX_COUNT];
#endif

// ADS1115 analog-to-digital converter
#if USE_ADS1115
# include <ADS1115.h>
static const uint8_t ads_buses[] = { ADS1115_BUSES };
constexpr size_t ADS_COUNT = sizeof(ads_buses) / sizeof(ads_buses[0]);
static_assert(ADS_COUNT <= 1, "ADS1115 multi-bus is untested (shared driver object); use a single channel");
ADS  ads_storage[ADS_COUNT];
ADS* ads_sensors[ADS_COUNT];
#endif

// SEN0465 O2 sensor
#if USE_SEN0465
#include <SEN0465.h>
static const uint8_t sen_buses[] = { SEN0465_BUSES };
constexpr size_t SEN_COUNT = sizeof(sen_buses) / sizeof(sen_buses[0]);
static_assert(SEN_COUNT <= 2, "Max 2 SEN0465 sensors (differential calibration compares 2 sensors)");
SEN0465  sen_storage[SEN_COUNT];
SEN0465* sen_sensors[SEN_COUNT];
#endif

// Calculate environmental parameters
#if USE_ENV
#include <Environmental.h>
Env env;
#endif

#include <Utils.h>
Utils utils;

#if USE_CAL
#include <Calibration.h>
Cal cal;
// Everything that can be calibrated: gases plus temperature and air pressure.
std::vector<String> quantities;// = {"co2", "o2", "h2o"};
// Calibration stores coefficients per (quantity, sensor 0..numSensors-1). Sized
// to the largest per-type sensor count (<=2) by bind_sensors().
int numSensors = 1;
int currentSensor = -9999;
String currentGas = "all";
String currentDiffGas = "all";
bool calibration_running = false;
// Saves a calibration the user left switched on. Cancellable.
H4_TIMER cal_session_timeout_timer = nullptr;
#endif

// Bind every multiplexer sensor object to its channel, build the channel union,
// and size calibration storage. Must run once, first thing in h4setup(), before
// any sensor init / header build / sampling.
void bind_sensors() {
  num_i2c_buses = 0;
#if USE_BME280
  for (size_t i = 0; i < BME_COUNT; ++i) { bme_storage[i].setMultiplexer(&mp, bme_buses[i]); bme_sensors[i] = &bme_storage[i]; i2c_bus_union_add(bme_buses[i]); }
#endif
#if USE_SCD30
  for (size_t i = 0; i < SCD_COUNT; ++i) { scd_storage[i].setMultiplexer(&mp, scd_buses[i]); scd_sensors[i] = &scd_storage[i]; i2c_bus_union_add(scd_buses[i]); }
#endif
#if USE_SEN0465
  for (size_t i = 0; i < SEN_COUNT; ++i) { sen_storage[i].setMultiplexer(&mp, sen_buses[i]); sen_sensors[i] = &sen_storage[i]; i2c_bus_union_add(sen_buses[i]); }
#endif
#if USE_MLX90614
  for (size_t i = 0; i < MLX_COUNT; ++i) { mlx_storage[i].setMultiplexer(&mp, mlx_buses[i]); mlx_sensors[i] = &mlx_storage[i]; i2c_bus_union_add(mlx_buses[i]); }
#endif
#if USE_ADS1115
  for (size_t i = 0; i < ADS_COUNT; ++i) { ads_storage[i].setMultiplexer(&mp, ads_buses[i]); ads_sensors[i] = &ads_storage[i]; i2c_bus_union_add(ads_buses[i]); }
#endif
  // Sort the channel union ascending so status columns (i2c_busN_*) are stable.
  for (size_t i = 1; i < num_i2c_buses; ++i) {
    uint8_t key = i2c_buses[i];
    size_t j = i;
    while (j > 0 && i2c_buses[j - 1] > key) { i2c_buses[j] = i2c_buses[j - 1]; --j; }
    i2c_buses[j] = key;
  }
#if USE_CAL
  // Size calibration storage to the largest count among the gas-producing types.
  numSensors = 1;
  #if USE_BME280
  if ((int)BME_COUNT > numSensors) numSensors = (int)BME_COUNT;
  #endif
  #if USE_SCD30
  if ((int)SCD_COUNT > numSensors) numSensors = (int)SCD_COUNT;
  #endif
  #if USE_SEN0465
  if ((int)SEN_COUNT > numSensors) numSensors = (int)SEN_COUNT;
  #endif
#endif
}

// Timezone setup
//H4P_Timekeeper h4tk(NTP1, NTP2, LocalTZO);  // Time support
//boolean ClockValid = false;  // Flag indicating whether to display the clock or not.

// Wifi
boolean WiFiValid = false;  // Flag indicating a valid WiFi Connection is active.

const size_t DATA_ROW_BUFFER_SIZE = 3072;
const uint16_t ROW_STATUS_TRUNCATED = 0x8000;
const uint32_t I2C_SLOW_THRESHOLD_MS = 1000;
const uint32_t I2C_RECOVERY_CONSECUTIVE_ERRORS = 3;
const uint32_t I2C_RECOVERY_COOLDOWN_MS = 300000UL;
// Microseconds any one bit-wait may spend waiting for a slave to release SCL.
// This CANNOT be tightened to bound a stuck bus: the SCD30 legitimately stretches
// SCL for tens of milliseconds while it prepares a measurement (its datasheet
// allows up to 150 ms), which is why SparkFun's driver sets 200 ms of its own
// accord. Undercutting that breaks real reads. We match the SCD30's figure so no
// driver silently fights another, and deal with a genuinely stuck bus by
// detecting it up front instead - see dl_i2c_bus_recover() and i2c_bus_ok.
const uint32_t I2C_CLOCK_STRETCH_US = 200000;

// Set once at boot. False means SCL was still held low after a recovery attempt,
// i.e. no I2C device can be reached and probing them would only burn the full
// stretch limit on every bit of every transaction (~50 s of boot time observed).
bool i2c_bus_ok = false;
const uint32_t GPS_FRESH_MAX_AGE_MS = 120000UL;
const uint32_t GPS_STALE_CONSECUTIVE_SAMPLES = 3;
const uint32_t GPS_RECOVERY_COOLDOWN_MS = 300000UL;
const uint16_t GPS_SLICE_MAX_MS = 20;
const uint16_t GPS_SLICE_MAX_CHARS = 64;
const uint32_t GPS_POLL_INTERVAL_MS = 250;
const uint32_t GPS_QUARANTINE_AFTER_RECOVERIES = 1;
const uint32_t GPS_QUARANTINE_MS = 1200000UL;
const uint32_t CRITICAL_SENSOR_LOSS_SAMPLES = 45;
const uint32_t GPS_I2C_HARD_FAULT_SAMPLES = 6;
const uint32_t SUPERVISOR_MIN_UPTIME_MS = 600000UL;
const uint32_t SUPERVISOR_RESTART_COOLDOWN_MS = 1800000UL;
// From dl_board.h. 120 s on the always-on 8266, which has all the time in the
// world to wait for a first fix. It becomes 0 on a duty-cycled COSIME, where a
// whole wake is shorter than the grace period - so the persisted-clock fallback
// would never fire and a unit with no GPS would never log at all.
// How often to re-probe for a GPS that was not there at boot. Slow on purpose:
// the point of detecting absence is to stop paying for it.
const uint32_t GPS_REPROBE_MS = 60000;

// SEN0465 boot probe. sen.begin() is only an address ACK, and this part does not
// answer it for the first few seconds after power-up - so a single probe at boot
// reports "Failed" for a sensor that is perfectly alive. It used to be rescued by
// accident, when recoverI2C() re-ran init() after an unrelated bus error; a
// duty-cycled wake that sees no bus error would simply log NAN for O2 and sleep.
//
// Retried as a group rather than per instance, so an unpopulated channel costs
// one timeout for the whole set instead of one each.
// MEASURED, not guessed: the fitted sensor answers 210-211 ms into the probe
// loop, over three consecutive boots. 1000 ms is roughly five times that, which
// is margin for a colder or slower part without being a boot-time tax.
//
// The bound is paid IN FULL on every boot for any channel with nothing on it,
// because the loop cannot know the difference between absent and still-warming.
// With SEN0465_BUSES declaring 0 and 1 while only 0 is fitted, that is the single
// largest term in boot time - it was 5 s before this was measured. Narrowing the
// *_BUSES lists to the hardware actually present is worth more than tuning this.
#if DL_BOARD_COSIME
const uint32_t SEN_BOOT_PROBE_TIMEOUT_MS  = 1000;
const uint32_t SEN_BOOT_PROBE_INTERVAL_MS = 100;
// Safety net for a warm-up longer than the bound above. Rate-limited so the three
// reads in one sample do not each cost an I2C probe when the part is absent.
const uint32_t SEN_REPROBE_MS = 10000;
uint32_t sen_last_reprobe_ms = 0;
// ...and bounded, because it cannot tell "still warming up" from "nothing on this
// channel". Left unbounded it probes an empty connector forever, and each failed
// probe is a real bus error: it showed up as i2c_error_count and
// i2c_recovery_count climbing on a board whose sensors were all perfectly happy.
// Three rounds is ~30 s, already two orders of magnitude beyond the 210 ms the
// fitted part actually needs, and it stops quickly on a channel that is simply
// empty. Measured with the net disabled: bus errors still appear by the third
// sample, because the sampler reads the unpopulated bus-1 instances every cycle
// regardless - that is the real source, and narrowing SEN0465_BUSES is its fix.
const uint8_t  SEN_REPROBE_MAX_ROUNDS = 3;
uint8_t sen_reprobe_rounds = 0;
#endif

const uint32_t BOOT_GPS_GRACE_MS = DL_BOOT_GPS_GRACE_MS;
const uint16_t GPS_YEAR_MIN = 2026;
const uint16_t GPS_YEAR_MAX = 2030;
const uint32_t GPS_MAX_TIME_JUMP_SECONDS = 86400UL;

char data_header[DATA_ROW_BUFFER_SIZE] = "";
char data_row_buf[DATA_ROW_BUFFER_SIZE] = "";
char status_row_buf[1024] = "";
char reset_reason_buf[48] = "unknown";
char supervisor_restart_reason_buf[32] = "";
char boot_time_source_buf[12] = "none";
char timestamp_calc_buf[20] = "";
char timestamp_file_date_buf[9] = "";
uint32_t boot_ms = 0;
uint32_t boot_id = 0;
uint32_t sample_counter = 0;
uint16_t last_data_write_status = 0;
bool data_header_ready = false;
bool gps_boot_locked = false;
bool boot_status_written = false;
bool sd_status_pending = false;
char last_valid_gps_date[9] = "";
uint32_t gps_stale_count = 0;
uint32_t gps_recovery_count = 0;
uint32_t gps_poll_timeout_count = 0;
uint32_t gps_i2c_recovery_count = 0;
uint32_t gps_stale_recovery_count = 0;
uint32_t gps_quarantine_count = 0;
uint32_t gps_quarantine_until_ms = 0;
uint32_t last_gps_recovery_ms = 0;
bool gps_stale_active = false;
// Is a GPS actually there? gps.init() probes the device, but its result used to be
// printed and thrown away: the 250 ms poll timer was armed regardless. With no GPS
// fitted that means an I2C transaction to an absent address every quarter second -
// and on ESP32, where Wire has a 200 ms timeout rather than an immediate NACK, most
// of the H4 loop is then spent waiting. It also drives the stale/recovery/quarantine
// ladder into repeatedly "recovering" a device that was never present.
bool gps_present = false;
H4_TIMER gps_probe_timer = nullptr;   // slow re-probe while absent

bool gps_quarantine_active = false;
bool gps_time_sane = false;
bool gps_stale_status_pending = false;
bool gps_recovered_status_pending = false;
bool gps_i2c_stale_status_pending = false;
bool gps_i2c_recovery_status_pending = false;
bool gps_i2c_quarantine_status_pending = false;
bool gps_i2c_recovered_status_pending = false;
bool gps_time_rejected_status_pending = false;
bool boot_time_from_rtc_status_pending = false;
uint32_t last_fresh_gps_epoch = 0;
uint32_t last_fresh_gps_millis = 0;
bool last_fresh_gps_epoch_valid = false;
// The clock currently in use came from the web UI, not from GPS or the RTC.
// Load-bearing for two things: is_gps_epoch_sane() must not measure a real GPS
// fix against a hand-entered clock (a phone more than a day out would otherwise
// reject the fix forever), and the size of the correction is reported once when
// GPS does take over.
bool manual_time_active = false;
bool manual_time_jump_pending = false;
long manual_time_jump_s = 0;
bool rtc_time_valid = false;
bool boot_time_from_rtc = false;
uint32_t rtc_boot_epoch = 0;
uint32_t gps_rejected_time_count = 0;
uint32_t valid_sensor_value_count = 0;
uint32_t missing_sensor_value_count = 0;
uint32_t critical_sensor_loss_count = 0;
uint32_t gps_i2c_hard_fault_count = 0;
uint32_t supervisor_reset_count = 0;
uint32_t last_supervisor_reset_ms = 0;
bool sensor_data_lost_status_pending = false;
bool supervisor_restart_pending = false;
bool supervisor_restart_status_pending = false;
H4_TIMER gps_poll_timer;
uint32_t gps_chars_since_sample = 0;

// I2C health/recovery counters, indexed by POSITION in i2c_buses[] (0..num_i2c_buses-1).
uint32_t i2c_slow_count[MAX_I2C_BUSES] = {0};
uint32_t i2c_error_count[MAX_I2C_BUSES] = {0};
uint32_t i2c_consecutive_error_count[MAX_I2C_BUSES] = {0};
uint32_t i2c_recovery_count[MAX_I2C_BUSES] = {0};
uint32_t i2c_last_recovery_ms[MAX_I2C_BUSES] = {0};
bool i2c_recovery_status_pending = false;

struct RtcRestartRecord {
  uint32_t magic;
  uint32_t version;
  uint32_t epoch;
  uint32_t sample_counter;
  uint32_t reason;
  uint32_t crc;
};

const uint32_t RTC_RESTART_MAGIC = 0xDACE2026UL;
const uint32_t RTC_RESTART_VERSION = 1;
const uint32_t RTC_RESTART_OFFSET = 64;
const uint32_t RTC_REASON_GPS_I2C_HARD_FAULT = 1;
// A clock set by hand from the web UI. Distinct from the fault code above so the
// stored record still says why it was written; the reason is carried through to
// the CSV, and reusing 1 would report a hardware fault that never happened.
const uint32_t RTC_REASON_MANUAL_TIME = 2;
const uint32_t RTC_REASON_GPS_SYNC = 3;

// Disciplining the battery-backed clock from GPS. Once per boot when GPS first
// comes good, then no more than daily: a DS3231 drifts by a couple of minutes a
// YEAR, so anything more often is I2C traffic in the sampling path for nothing.
#if DL_BOARD_COSIME
const uint32_t RTC_SYNC_INTERVAL_MS = 86400000UL;   // 24 h
uint32_t rtc_last_sync_ms = 0;
bool rtc_ever_synced = false;
#endif

struct CsvBuffer {
  char* buf;
  size_t size;
  size_t len;
  bool truncated;
};

// Boards without the COSIME power hardware have no safe mode to be in. Folds to
// a constant so the generated code is exactly as it was before it existed.
#ifndef DL_IN_SAFE_MODE
#define DL_IN_SAFE_MODE false
#endif
