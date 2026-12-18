#pragma once
// ============================================================================
//  Datalogger framework internals: let the CPU and the radio rest when idle
//  Included ONLY by datalogger.h (one translation unit). Beginners never need
//  to open this.
//
//  Two things kept the chip at full power whether or not it had work to do:
//
//  - The CPU. H4's loop() returns at once when nothing is due, so it spun at
//    100 %. H4 calls h4UserLoop() after each pass (-DH4_USERLOOP=1, set in
//    platformio.ini), and that now waits in delay() until the next H4 task is
//    due. delay() hands the CPU to the idle task, which halts it until the next
//    interrupt. Timers still run on time; work queued from a WiFi callback
//    starts at most DL_POWER_IDLE_MS later.
//
//  - The radio, when joined to a network. H4Plugins forced it permanently awake
//    at every station start (removed: h4plugins.patch, H4HARDEN:sleep_policy).
//    It now uses modem sleep while nobody is connected: the receiver wakes for
//    the access point's beacons, and the access point holds packets meanwhile,
//    so the first request after a quiet spell arrives ~100 ms later and nothing
//    is lost. Any connection wakes it fully, until DL_POWER_AWAKE_MS after the
//    last one. The dashboard polls every 10 s, so it never dozes while open.
//
//  In hotspot mode the radio cannot sleep - it has to be listening for phones -
//  so there only the CPU part applies.
//
//  Two more on the ESP32:
//
//  - The clock. 80 MHz while WiFi is off, 240 MHz while it is on. Nothing the
//    logger does between samples needs more, and the idle current is lower.
//
//  - The warm-up. A duty-cycled COSIME wakes a minute before it measures, so that
//    the CO2 sensors can settle. Only they need to be on for that, so the CPU
//    goes into light sleep until the sample is due. Only on an alarm wake: a
//    button wake means somebody is standing there. The WiFi button ends it, and
//    it does not happen with a computer on USB, whose connection it would drop.
//
//  Rollback, one rebuild each: -DDL_POWER_IDLE_MS=0 keeps the CPU busy as
//  before; -DDL_POWER_AWAKE_MS=UINT32_MAX keeps the radio awake;
//  -DDL_POWER_SLOW_CPU=0 keeps 240 MHz; -DDL_POWER_NAP=0 stays awake during the
//  warm-up.
// ============================================================================
#ifndef DL_POWER_IDLE_MS
#define DL_POWER_IDLE_MS  5          // longest wait for the next H4 task
#endif
#ifndef DL_POWER_AWAKE_MS
#define DL_POWER_AWAKE_MS 30000UL    // radio awake this long after a connection
#endif

#ifndef DL_POWER_SLOW_CPU
#define DL_POWER_SLOW_CPU 1
#endif
#ifndef DL_POWER_NAP
#define DL_POWER_NAP 1
#endif

#if DL_BOARD_COSIME && DL_POWER_NAP
#include <esp_sleep.h>
#include <driver/gpio.h>
#endif

// 80 MHz is the slowest clock the radio and the peripherals run at unchanged.
void dl_power_cpu(bool fast){
#if defined(ARDUINO_ARCH_ESP32) && DL_POWER_SLOW_CPU
  uint32_t mhz = fast ? 240 : 80;
  if(getCpuFrequencyMhz() != mhz) setCpuFrequencyMhz(mhz);
#else
  (void)fast;
#endif
}

#if defined(ARDUINO_ARCH_ESP8266) || defined(ARDUINO_ARCH_ESP32)

const uint32_t DL_POWER_WINDOW_US = 10000000UL;   // idle % is measured over this

static uint32_t dl_power_used_ms  = 0;   // millis() when a connection was last open
static uint32_t dl_power_idle_us  = 0;   // spent waiting in the current window
static uint32_t dl_power_win_us   = 0;   // micros() when the window started
static int8_t   dl_power_idle_pct = -1;  // over the last full window, -1 before the first

static bool dl_power_radio_asleep(){
  if(WiFi.getMode() != WIFI_STA) return false;
#if defined(ARDUINO_ARCH_ESP8266)
  return WiFi.getSleepMode() != WIFI_NONE_SLEEP;
#else
  return WiFi.getSleep() != WIFI_PS_NONE;
#endif
}

// Station mode only: the hotspot cannot sleep, and a radio that is off stays off.
static void dl_power_radio(bool sleep){
  if(WiFi.getMode() != WIFI_STA || dl_power_radio_asleep() == sleep) return;
#if defined(ARDUINO_ARCH_ESP8266)
  WiFi.setSleepMode(sleep ? WIFI_MODEM_SLEEP : WIFI_NONE_SLEEP);
#else
  WiFi.setSleep(sleep ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
#endif
}

static bool dl_power_quiet(){ return (uint32_t)(millis() - dl_power_used_ms) >= DL_POWER_AWAKE_MS; }

#if DL_BOARD_COSIME && DL_POWER_NAP
// Sleep until shortly before the sample is due. The sensors stay powered.
static void dl_power_nap(){
  static bool done = false;              // one nap per wake
  if(done || !duty_first_sample_at || !duty_sleep_enabled || !woke_on_alarm) return;
  if(gps_window_open || WiFi.getMode() != WIFI_OFF || HWCDC::isPlugged()) return;
  int32_t left = (int32_t)(duty_first_sample_at - millis()) - 100;
  if(left < 500 || digitalRead(DL_PIN_BUTTON) == LOW) return;
  done = true;

  // GPIO3 keeps the board powered and the other two switch the GPS supplies, so
  // none of them may change while the CPU is off.
  static const gpio_num_t hold[] = { (gpio_num_t)DL_PIN_LATCH, (gpio_num_t)DL_PIN_GPS_PWR,
                                     (gpio_num_t)DL_PIN_GPS2_PWR };
  for(gpio_num_t p: hold) gpio_hold_en(p);
  gpio_wakeup_enable((gpio_num_t)DL_PIN_BUTTON, GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup((uint64_t)left * 1000ULL);

  // The USB port does not survive light sleep. A cable plugged in during the
  // nap or the rest of this wake gets no port until the next power cycle; four
  // ways of restarting the port from the firmware were tried and none worked.
  // On battery the board switches itself off after the sample anyway, so the
  // next wake starts with a working port.
  Serial.flush();

  uint32_t t0 = millis();
  esp_light_sleep_start();
  dl_nap_ms = millis() - t0;
  dl_power_idle_us += dl_nap_ms * 1000UL;

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_disable((gpio_num_t)DL_PIN_BUTTON);
  // Without this dl_power_off() could not let go of the latch.
  for(gpio_num_t p: hold) gpio_hold_dis(p);
}
#endif

// Called by H4::loop() after each pass.
void h4UserLoop(){
  // Somebody is connected: radio awake now rather than at the next tick, and no
  // waiting, so a page load runs exactly as fast as it did before.
  if(!H4AsyncClient::openConnections.empty()){
    bool was_quiet = dl_power_quiet();
    dl_power_used_ms = millis();
    if(was_quiet) dl_power_radio(false);
    return;
  }
#if DL_POWER_IDLE_MS > 0
  // H4P_SerialCmd::_run() takes ONE byte per loop pass. Waiting between bytes
  // would cut the console to ~200 characters a second and overflow the receive
  // buffer on the calibrator's command bursts.
  if(Serial.available()) return;

#if DL_BOARD_COSIME && DL_POWER_NAP
  dl_power_nap();
#endif

  uint64_t now = millis64();
  uint64_t due = now + DL_POWER_IDLE_MS;
  HAL_disableInterrupts();               // other tasks queue into h4 as well
  if(h4.size() && h4.top()->at < due) due = h4.top()->at;
  HAL_enableInterrupts();
  if(due <= now) return;                 // something is due already

  uint32_t t0 = micros();
  delay((uint32_t)(due - now));
  dl_power_idle_us += micros() - t0;
#endif
}

void dl_power_begin(){
  dl_power_used_ms = millis();           // awake for the first DL_POWER_AWAKE_MS
  dl_power_win_us  = micros();
  h4.every(1000, [](){
    dl_power_radio(dl_power_quiet());
    dl_power_cpu(WiFi.getMode() != WIFI_OFF);
    uint32_t span = micros() - dl_power_win_us;
    if(span < DL_POWER_WINDOW_US) return;
    uint32_t pct = dl_power_idle_us / (span / 100);
    dl_power_idle_pct = pct > 100 ? 100 : (int8_t)pct;
    dl_power_idle_us  = 0;
    dl_power_win_us   = micros();
  });
}

// power - what the radio is doing and how much of the time the CPU rests.
uint32_t power_cmd(std::vector<std::string> vs){
  (void)vs;
  WiFiMode_t m = WiFi.getMode();
  const char* radio = m == WIFI_OFF            ? "off"
                    : m != WIFI_STA            ? "on (hotspot)"
                    : dl_power_radio_asleep()  ? "sleeping between beacons"
                                               : "awake";
  char b[112];
  unsigned mhz = (unsigned)ESP.getCpuFreqMHz();
  if(dl_power_idle_pct < 0)
    snprintf_P(b, sizeof(b), PSTR("WiFi radio %s, CPU at %u MHz, idle share not measured yet"), radio, mhz);
  else
    snprintf_P(b, sizeof(b), PSTR("WiFi radio %s, CPU at %u MHz, idle %d%% of the last 10 s"), radio, mhz, (int)dl_power_idle_pct);
  dl_notify("%s", b);
  return H4_CMD_OK;
}

#else   // boards this has not been tried on keep H4's behaviour
void dl_power_begin(){}
uint32_t power_cmd(std::vector<std::string> vs){
  (void)vs;
  dl_notify("power is not available on this board");
  return H4_CMD_OK;
}
#endif
