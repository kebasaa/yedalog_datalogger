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
//  Not used: light sleep (stops the timers and USB) and a lower CPU clock.
//
//  Rollback, one rebuild each: -DDL_POWER_IDLE_MS=0 keeps the CPU busy as
//  before; -DDL_POWER_AWAKE_MS=UINT32_MAX keeps the radio awake.
// ============================================================================
#ifndef DL_POWER_IDLE_MS
#define DL_POWER_IDLE_MS  5          // longest wait for the next H4 task
#endif
#ifndef DL_POWER_AWAKE_MS
#define DL_POWER_AWAKE_MS 30000UL    // radio awake this long after a connection
#endif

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
  char b[96];
  if(dl_power_idle_pct < 0)
    snprintf_P(b, sizeof(b), PSTR("WiFi radio %s, CPU idle share not measured yet"), radio);
  else
    snprintf_P(b, sizeof(b), PSTR("WiFi radio %s, CPU idle %d%% of the last 10 s"), radio, (int)dl_power_idle_pct);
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
