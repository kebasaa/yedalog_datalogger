#pragma once
// ============================================================================
//  Datalogger framework internals: calibration command handlers
//  Included ONLY by datalogger.h (one translation unit). Beginners never need
//  to open this.
//
//  Every calibration action is a command (see the h4p.addCmd calls in
//  dl_setup.h), reachable identically from the serial port and from the web UI
//  over /rest. There is no widget layer: the browser talks to exactly the same
//  command surface a serial cable does.
// ============================================================================

void absolute_calibration(const std::vector<String> gas_list, String abs_cal_type, int sensor, float ref_value);
void differential_calibration(const std::vector<String> gas_list, String dif_cal_type);

// Push a one-line message to any connected browser as an SSE "toast" event.
// Defined in dl_api.h, which is included after this file; both are part of the
// same translation unit, so a forward declaration is all that is needed.
void dl_toast(const std::string& msg);

// ---------------------------------------------------------------------------
//  The '@' lines over WiFi
//
//  Every '@' line (see DlAt below) and every dl_notify() message also goes into
//  this log, numbered, so a program on the hotspot can fetch them with
//  GET /api/at/<n> (dl_api.h) instead of reading the USB port. Over USB nothing
//  changes. The oldest lines make room for new ones; a reader that falls that
//  far behind is told how many it missed.
//
//  ESP32 only: on the ESP8266 these 20 KB would be most of the free heap.
// ---------------------------------------------------------------------------
#if defined(ARDUINO_ARCH_ESP32)
#define DL_AT_LOG_BYTES 16384    // lines kept for /api/at
#define DL_AT_LINE_MAX   4096    // longest line; caljson is about 2 KB
#else
#define DL_AT_LOG_BYTES 0
#endif

#if DL_AT_LOG_BYTES
struct DlAtLog {
  char     buf[DL_AT_LOG_BYTES];   // the lines, each ending in '\n', oldest first
  size_t   used  = 0;
  uint32_t first = 1;              // number of the oldest line kept
  uint32_t next  = 1;              // number the next line gets

  void add(const char* s, size_t n){
    if(n + 1 > sizeof(buf)){ next++; first = next; used = 0; return; }   // cannot keep it
    while(used + n + 1 > sizeof(buf)){
      const char* nl = (const char*)memchr(buf, '\n', used);
      size_t drop = nl ? (size_t)(nl - buf) + 1 : used;
      memmove(buf, buf + drop, used - drop);
      used -= drop;
      first++;
    }
    memcpy(buf + used, s, n);
    used += n;
    buf[used++] = '\n';
    next++;
  }

  // Appends the lines numbered `from` and up as "<n> <line>\n", stopping before
  // `max` bytes (but always at least one line). Returns the number of the first
  // line not appended: `next` when the reader is up to date.
  uint32_t collect(uint32_t from, std::string& out, size_t max) const {
    uint32_t n = first;
    size_t off = 0;
    if(from < first) from = first;
    while(off < used && n < from){
      off = (size_t)((const char*)memchr(buf + off, '\n', used - off) - buf) + 1;
      n++;
    }
    while(off < used){
      size_t len = (size_t)((const char*)memchr(buf + off, '\n', used - off) - (buf + off));
      if(!out.empty() && out.size() + len + 12 > max) break;
      char num[12];
      snprintf(num, sizeof(num), "%lu ", (unsigned long)n);
      out += num;
      out.append(buf + off, len);
      out += '\n';
      off += len + 1;
      n++;
    }
    return n;
  }
};
static DlAtLog dl_at_log;
#endif

// Where '@' lines are written: the serial port, and a copy of each finished
// line into the log above.
class DlAtOut : public Print {
 public:
  size_t write(uint8_t c) override {
    Serial.write(c);
  #if DL_AT_LOG_BYTES
    if(c == '\r') return 1;
    if(c == '\n'){
      if(!_too_long) dl_at_log.add(_line, _len);
      _len = 0; _too_long = false;
      return 1;
    }
    if(_len < sizeof(_line)) _line[_len++] = (char)c; else _too_long = true;
  #endif
    return 1;
  }
  size_t write(const uint8_t* b, size_t n) override {
    for(size_t k = 0; k < n; k++) write(b[k]);
    return n;
  }
 private:
#if DL_AT_LOG_BYTES
  char   _line[DL_AT_LINE_MAX];
  size_t _len = 0;
  bool   _too_long = false;
#endif
};
static DlAtOut dl_at_out;

// ---------------------------------------------------------------------------
//  Telling the user something
//
//  One helper for all user-facing messages. Where the old dashboard needed a
//  Serial.println() plus a guarded h4wifi.uiMessage(), this routes a single
//  message to every channel that can currently receive it:
//
//   - always to the serial port,
//   - to the /rest reply lines when the command came in over the web, so the
//     caller gets it back in the JSON "lines" array,
//   - to any open SSE stream as a toast.
//
//  Gating the reply on h4pSrc matters: these handlers are reachable from the
//  serial port too, and H4P_WiFi::_lines is only ever drained by a /rest or
//  websocket response. Pushing serial output into it would accumulate forever.
//
//  Keep the text to plain ASCII without double quotes or backslashes:
//  H4P_WiFi::_execute() builds the JSON by string concatenation and does not
//  escape reply lines, so either character produces a response the browser
//  cannot parse.
// ---------------------------------------------------------------------------
void dl_notify(const char* fmt, ...){
  char buf[160];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);

  Serial.println(buf);
#if DL_AT_LOG_BYTES
  dl_at_log.add(buf, strlen(buf));     // also for a program reading /api/at
#endif
  if(h4pSrc == wifiTag()){ h4wifi._reply(std::string(buf)); }
  dl_toast(std::string(buf));
}

// ---------------------------------------------------------------------------
//  Calibration sessions
//
//  Calibrating writes to flash, and the flash can only be rewritten so many
//  times, so a calibration is done inside a "session": cal_start, then as many
//  zero/span/differential calibrations as you like, then cal_stop to save them
//  all in one go. cal_discard throws the session away instead.
// ---------------------------------------------------------------------------

// Seconds since power-on, used to check how far apart two calibration steps
// were. The checks only ever look at the difference between two of these, so a
// monotonic count is exactly right. It used to be GPS seconds-since-midnight:
// 0 without a fix, which rejected every span as "less than 10 s after the zero",
// and wrapping at midnight on top.
unsigned long calibration_time_s(void){
  return(millis() / 1000UL);
}

// ---------------------------------------------------------------------------
//  What each quantity is measured in, and which calibrations make sense for it
//
//  The one place units live. The '@' lines, the status payload and through it
//  the web page all read from here, so a unit cannot be right in one and wrong
//  in another.
//
//  Pressure is offset-only: nobody can step the air pressure to a second known
//  value, so a span or a differential calibration of it is not something a user
//  can actually perform. A zero against a reference barometer gives the offset.
// ---------------------------------------------------------------------------
enum : uint8_t { DL_CAL_ZERO = 1, DL_CAL_SPAN = 2, DL_CAL_DIFF = 4 };
struct DlQtyInfo {
  const char* name;
  const char* unit;      // what the sensor reports
  const char* zero_ref;  // unit of the cal/zero reference
  const char* span_ref;  // unit of the cal/span reference, "" when there is no span
  uint8_t     modes;
  float       diff_min;  // how far apart the differential low and high must be
};
static const DlQtyInfo DL_QTY_INFO[] = {
  {"temperature", "°C",       "°C",       "°C",           DL_CAL_ZERO | DL_CAL_SPAN | DL_CAL_DIFF,   5.0f},
  {"h2o",         "mmol/mol", "mmol/mol", "°C dew point", DL_CAL_ZERO | DL_CAL_SPAN | DL_CAL_DIFF,   2.0f},
  {"pressure",    "Pa",       "Pa",       "",             DL_CAL_ZERO,                               0.0f},
  {"co2",         "ppm",      "ppm",      "ppm",          DL_CAL_ZERO | DL_CAL_SPAN | DL_CAL_DIFF, 100.0f},
  {"o2",          "mmol/mol", "mmol/mol", "mmol/mol",     DL_CAL_ZERO | DL_CAL_SPAN | DL_CAL_DIFF,  10.0f},
};
static const DlQtyInfo DL_QTY_UNKNOWN = {"", "", "", "", 0, 0.0f};

const DlQtyInfo& dl_qty(const String& name){
  for(const DlQtyInfo& q : DL_QTY_INFO) if(name == q.name) return q;
  return DL_QTY_UNKNOWN;
}

// How many sensors of this quantity exist. Not numSensors, which is the largest
// count of ANY type: one SCD30 next to two BME280s has one co2 sensor, not two.
int dl_sensor_count(const String& gas){
#if USE_BME280
  if(gas == "temperature" || gas == "h2o" || gas == "pressure") return (int)BME_COUNT;
#endif
#if USE_SCD30
  if(gas == "co2") return (int)SCD_COUNT;
#endif
#if USE_SEN0465
  if(gas == "o2") return (int)SEN_COUNT;
#endif
  return 0;
}

// ---------------------------------------------------------------------------
//  Machine-readable output: '@' lines
//
//  For programs talking to the logger over USB (tools/calibrator). Each is one
//  line, "@<type> <JSON object>", so a reader can pick them out of everything
//  else on the console - [ap] heartbeats, [dbg] lines, GPS chatter - without
//  parsing prose. Written straight to Serial, piece by piece, NOT built in
//  dl_api_buf: that buffer is shared with the HTTP handlers, and on the ESP8266
//  every byte of RAM counts.
//
//  Strings passed to str() must not need JSON escaping; callers use fixed names
//  or run dl_json_escape() first.
// ---------------------------------------------------------------------------

// About seven significant digits via %.*f (which both cores print reliably),
// or null for NaN/inf.
void dl_at_num(float v){
  if(isnan(v) || isinf(v)){ dl_at_out.print("null"); return; }
  float a = fabsf(v);
  int dp = 6;
  if(a >= 1.0f){ dp = 6 - (int)floorf(log10f(a)); }
  if(dp < 0) dp = 0;
  if(dp > 9) dp = 9;
  char buf[24];
  snprintf(buf, sizeof(buf), "%.*f", dp, v);
  dl_at_out.print(buf);
}

struct DlAt {
  bool first = true;
  bool top;
  // Top-level: "@type {". Nested (type == nullptr): just "{".
  explicit DlAt(const char* type = nullptr) : top(type != nullptr) {
    if(top){ dl_at_out.print('@'); dl_at_out.print(type); dl_at_out.print(' '); }
    dl_at_out.print('{');
  }
  void key(const char* k){
    if(!first) dl_at_out.print(',');
    first = false;
    dl_at_out.print('"'); dl_at_out.print(k); dl_at_out.print("\":");
  }
  void num(const char* k, float v)       { key(k); dl_at_num(v); }
  void i(const char* k, long v)          { key(k); dl_at_out.print(v); }
  void b(const char* k, bool v)          { key(k); dl_at_out.print(v ? "true" : "false"); }
  void str(const char* k, const char* v) {
    key(k);
    if(!v){ dl_at_out.print("null"); return; }
    dl_at_out.print('"'); dl_at_out.print(v); dl_at_out.print('"');
  }
  void end(){ if(top) dl_at_out.println('}'); else dl_at_out.print('}'); }
};

// The logger's clock right now, or 0 when it has none.
uint32_t dl_now_epoch(){
  const char* src = "";
  return calculated_timestamp_epoch(false, false, millis(), &src);
}

void dl_at_utc(DlAt& j){
  uint32_t now = dl_now_epoch();
  j.key("utc");
  if(now) dl_at_out.print((unsigned long)now); else dl_at_out.print("null");
}

// One reading taken during a calibration step, so a client can plot it live:
// reading i of n.
void dl_at_sample(const String& gas, int sensor, int i, int n, float v){
  DlAt j("sample");
  j.str("q", gas.c_str()); j.i("s", sensor); j.i("i", i); j.i("n", n); j.num("v", v);
  j.end();
}

const char* cal_error_text(int code);

// The outcome of one calibration step for one sensor. ok is true when the
// values were stored.
// readings: how many one-second readings meas averages (0 for values entered by hand).
void dl_at_step(const char* kind, const String& gas, int sensor, const char* point,
                float ref, float meas, int code, bool manual, int readings = 0){
  DlAt j("step");
  j.str("kind", kind); j.str("q", gas.c_str()); j.i("s", sensor); j.str("point", point);
  j.num("ref", ref); j.num("meas", meas); j.i("n", readings);
  j.b("ok", code == 0); j.i("code", code);
  j.str("err", code ? cal_error_text(code) : "");
  j.b("manual", manual);
  dl_at_utc(j);
  j.end();
}

// Session state, shown on the Calibration tab. Pushed once a second as part of
// the /api/status payload, so nothing has to refresh it explicitly.
String cal_status_text(void){
  if(!cal.session_open()){ return(String("idle - run cal_start to begin")); }
  size_t pending = cal.pending_count();
  if(!pending){ return(String("recording - no values changed yet")); }
  return(String("recording - ") + String((int)pending) + " value(s) not saved yet");
}

// Explains the numbered results of set_calibration_coeff() / set_differential_coeff().
// Kept short: these end up in a 95-character toast after "co2 s1 span: REJECTED ".
const char* cal_error_text(int code){
  switch(code){
    case 2: return "under 10 s since the zero - is the span gas stable?";
    case 3: return "under 10 s since the low point - is it stable?";
    case 5: return "no low point yet - do the low point first";
    case 6: return "high and low points too close";
    case 7: return "no zero for this sensor yet - do the zero first";
    case 8: return "unknown quantity or sensor";
    case 9: return "the sensor gave no reading";
    default: return "rejected";
  }
}

// Read a number out of a serial command parameter. Typing something that is not
// a number would otherwise abort the firmware: this build has C++ exceptions
// turned off, so std::stof/std::stoi have no way to report a bad value.
bool parse_cmd_float(const std::string& param, float& out){
  if(param.empty()){ return(false); }
  const char* first = param.c_str();
  char* last = nullptr;
  float val = strtof(first, &last);
  if((last == first) || (*last != '\0') || isnan(val)){ return(false); }
  out = val;
  return(true);
}

bool parse_cmd_int(const std::string& param, int& out){
  if(param.empty()){ return(false); }
  const char* first = param.c_str();
  char* last = nullptr;
  long val = strtol(first, &last, 10);
  if((last == first) || (*last != '\0')){ return(false); }
  out = (int)val;
  return(true);
}

// ---------------------------------------------------------------------------
//  settime - start the clock by hand
//
//  The logger records nothing at all until gps_boot_locked is true, so a unit
//  indoors or without a sky view sits idle indefinitely. This is the same trick
//  activate_rtc_boot_time() plays after a supervisor restart, from a different
//  source: anchor the clock, unblock logging, and let GPS overwrite it later.
//
//  Six segments rather than an epoch. parse_cmd_int() yields an int, and an
//  epoch sits uncomfortably close to its range; utc_to_epoch() already exists
//  and validates as it converts; and it matches the "/"-separated shape of every
//  other command here. The browser does the UTC conversion explicitly with
//  getUTC*(), so what arrives is UTC by construction.
//
//    /rest/settime/2026/7/31/13/45/9
// ---------------------------------------------------------------------------
#if DL_BOARD_COSIME
// --- User LED -------------------------------------------------------------
// One LED, four things worth saying, so the highest-priority active state wins
// and everything goes through here. Scattered flashX() calls would let two
// subsystems fight over the pin, and clearing an error would leave it dark
// rather than returning it to the code that should be showing.
void dl_led_update() {
  dl_led_state want = dl_led_error_on ? DL_LED_ERROR
                    : dl_led_gps_on   ? DL_LED_GPS
                    : dl_led_wifi_on  ? DL_LED_WIFI
                                      : DL_LED_RUNNING;
  if (dl_led_started && want == dl_led_current) return;   // don't restart a pattern
  dl_led_current = want;
  dl_led_started = true;
  auto* wink = h4puncheckedcall<H4P_Signaller>(winkTag());
  if (!wink) return;
  wink->stopPin(DL_PIN_LED);
  switch (want) {
    case DL_LED_ERROR:   wink->flashMorse("...---...", DL_LED_MORSE_TIMEBASE, DL_PIN_LED, ACTIVE_HIGH); break;
    case DL_LED_GPS:     digitalWrite(DL_PIN_LED, HIGH); break;   // solid while hunting a fix
    case DL_LED_WIFI:    wink->flashPin(DL_LED_WIFI_PERIOD_MS, DL_PIN_LED, ACTIVE_HIGH); break;
    default:             wink->flashPin(DL_LED_RUN_PERIOD_MS, DL_PIN_LED, ACTIVE_HIGH); break;
  }
}

// --- WiFi on/off ----------------------------------------------------------
void dl_power_cpu(bool fast);   // dl_power.h

void dl_wifi_set(bool on) {
  // Logged to the card, not just the console. Everything about the radio happens
  // when the board is running from its own supply with no cable attached, which
  // is precisely when dl_notify() reaches nobody - so "did the AP actually come
  // up?" was unanswerable after the fact. dbg.csv exists for exactly this.
  if (on) {
    if (h4wifi.apIsUp()) { dl_dbg("wifi on requested - already up"); return; }
    dl_wifi_last_station_ms = millis();   // start the idle clock, not at zero
    dl_power_cpu(true);
    h4wifi.apUp();
    dl_dbg("WiFi ON");
    dl_notify("WiFi on");
  } else {
    if (!h4wifi.apIsUp()) { dl_dbg("wifi off requested - already down"); return; }
    h4wifi.apDown();
    dl_dbg("WiFi OFF");
    dl_notify("WiFi off");
  }
  dl_led_wifi_on = on;
  dl_led_update();
  // Every teardown logs, at IDF error level:
  //   E (nnnnn) wifi_init_default: netstack cb reg failed with 12308
  // It is noise, not a fault. Two full off/on cycles were exercised on hardware
  // afterwards and the access point came back completely usable each time - a
  // phone associated, took a DHCP lease and set the clock over the web UI on the
  // SECOND cycle. Left unsuppressed deliberately: if repeated cycling ever does
  // break the radio, this line is the first place to look, and hiding it would
  // throw away the only clue.
}

// --- WiFi button gestures -------------------------------------------------
// Named no-ops on purpose: the brief asked for double, triple and long press to
// EXIST but stay unassigned, so giving one a job later is a one-line change here
// rather than a redesign of the classifier.
void dl_btn_single() {
  dl_dbg("button: single (wifi %s)", h4wifi.apIsUp() ? "up->down" : "down->up");
#if DL_DUTY_CYCLE
  // The window only means anything duty-cycled: a wake measures, then waits this
  // long for someone to ask for WiFi before handing back to the DS3231. On an
  // always-on board there is nothing to hand back to, so enforcing it merely
  // leaves the button dead for the rest of the run - which is exactly what it did
  // on the bench, five minutes after boot.
  if ((uint32_t)(millis() - boot_ms) > DL_WIFI_WINDOW_MS) {
    dl_notify("WiFi button ignored - the %lu min window has closed",
              (unsigned long)(DL_WIFI_WINDOW_MS / 60000));
    return;
  }
#endif
  dl_wifi_set(!h4wifi.apIsUp());
}
// Every gesture is logged to the card as well as announced. A button pressed on
// a board running from its own supply used to leave no evidence at all, so
// "nothing happened" could not be told apart from "the press was never seen".
void dl_btn_double() { dl_dbg("button: double"); dl_notify("Button: double click (unassigned)"); }
void dl_btn_triple() { dl_dbg("button: triple"); dl_notify("Button: triple click (unassigned)"); }
void dl_btn_long()   { dl_dbg("button: long");   dl_notify("Button: long press (unassigned)"); }

// Classify from the debounced level. H4 owns the debouncing - this only counts
// releases inside a window and watches for a hold, because H4Plugins has no
// multi-click primitive and h4pMultifunctionButton hard-wires reboot/factory.
// Debounce here rather than in H4's pin machine. Two separate reasons, both
// established on hardware rather than from the docs:
//
//  1. h4pGPIO::logicalRead() returns _normalise(_r) - the RAW pin, normalised for
//     sense. npSMOOTH sits in the publish pipeline, so a "debounced" pin object
//     read this way is not debounced at all. The debounce only reaches code that
//     consumes the flow/callback, which this classifier does not.
//  2. _r is only updated by H4P_PinMachine::_run(), which svcUp() hooks into the
//     loop - and require<>() (H4Service.h:332) clears H4PE_BOOT on a service it
//     creates, so svcUp() never runs and _run() is never hooked. Observed: the
//     pin was in h4pPinMap and was our own object, yet logicalRead() sat at 0
//     through a six-second press while digitalRead() showed the pin low.
//
// So read the pin directly and require the level to be stable for
// DL_BTN_DEBOUNCE_MS before believing it. The classification below is unchanged.
static uint8_t  dl_btn_raw_last = 1;          // idle high (external pull-up)
static uint32_t dl_btn_raw_since = 0;
static bool     dl_btn_stable = false;        // debounced level, true = pressed

void dl_button_poll() {
  uint8_t raw = digitalRead(DL_PIN_BUTTON);
  uint32_t now = millis();
  if (raw != dl_btn_raw_last) { dl_btn_raw_last = raw; dl_btn_raw_since = now; }
  else if ((uint32_t)(now - dl_btn_raw_since) >= DL_BTN_DEBOUNCE_MS) {
    dl_btn_stable = (raw == LOW);             // active low
  }
  bool down = dl_btn_stable;

  if (down && !dl_btn_was_down) {             // press
    dl_btn_down_ms = millis();
    dl_btn_long_fired = false;
  } else if (down && !dl_btn_long_fired &&
             (uint32_t)(millis() - dl_btn_down_ms) >= DL_BTN_LONG_MS) {
    // Fire on the hold itself, not on release: a long press should feel like it
    // happened when it happened.
    dl_btn_long_fired = true;
    dl_btn_clicks = 0;
    if (dl_btn_multi_timer) { h4.cancel(dl_btn_multi_timer); dl_btn_multi_timer = nullptr; }
    dl_btn_long();
  } else if (!down && dl_btn_was_down) {      // release
    if (dl_btn_long_fired) { dl_btn_was_down = down; return; }   // already dealt with
    dl_btn_clicks++;
    if (dl_btn_multi_timer) h4.cancel(dl_btn_multi_timer);
    dl_btn_multi_timer = h4.once(DL_BTN_MULTI_GAP_MS, [](){
      dl_btn_multi_timer = nullptr;
      uint8_t n = dl_btn_clicks;
      dl_btn_clicks = 0;
      if      (n == 1) dl_btn_single();
      else if (n == 2) dl_btn_double();
      else if (n >= 3) dl_btn_triple();
    });
  }
  dl_btn_was_down = down;
}

// --- GPS fix windows ------------------------------------------------------
// A window is a bounded hunt for a fix: ground the receiver (J11), find it if
// this boot has not already, poll it, and give up after DL_GPS_WINDOW_MAX_MS.
// On a fix the logger takes a row on the spot - that row is what carries the
// position into the CSV and the time into the DS3231 - and the receiver is
// switched off again.
//
// Scheduled against the wall clock, not a RAM timer: a duty-cycled board
// reboots every few minutes, so an h4.every(24 h) never fires. The first version
// did exactly that, and opened a window on every boot instead.
void processData(void);
void dl_try_sleep();

// The DS3231's time if it can be trusted, else 0.
uint32_t dl_rtc_now_epoch() {
  uint32_t now = 0;
  if (!ds3231_present || rtc.lost_power() || !rtc.read(now) || !is_rtc_epoch_sane(now)) return 0;
  return now;
}

// Record a window attempt, fix or not. Skipped without a trusted clock - there
// is nothing to measure the next interval from, and a clockless board is due
// anyway.
void dl_gps_mark_tried() {
  uint32_t now = dl_rtc_now_epoch();
  if (now) h4_gvSetInt(DL_GV_GPS_LAST, (int)now, true);
}

// Is a scheduled window due? now_epoch == 0 means no trusted clock, which is
// always due: getting a clock is the one thing the GPS can do that nothing else
// on an unattended board can.
bool dl_gps_window_due(uint32_t now_epoch, const char** why) {
  uint32_t hours = h4_gvExists(DL_GV_GPS_HOURS) ? (uint32_t)h4_gvGetInt(DL_GV_GPS_HOURS)
                                                : DL_GPS_HOURS_DEFAULT;
  if (!now_epoch)                    { *why = "no clock";         return true;  }
  if (!hours)                        { *why = "disabled";         return false; }
  if (!h4_gvExists(DL_GV_GPS_LAST))  { *why = "never tried";      return true;  }
  uint32_t last = (uint32_t)h4_gvGetInt(DL_GV_GPS_LAST);
  if (now_epoch < last)              { *why = "clock went back";  return true;  }
  if (now_epoch - last >= hours * 3600UL) { *why = "interval elapsed"; return true; }
  *why = "not due";
  return false;
}

void dl_gps_power_on() {
#if DL_GPS_UART
  if (gps_power_on_ms) return;
  dl_gps_uart_power(true);
  gps_power_on_ms = millis() | 1;   // never 0, which means "off"
#endif
}

// UART first, ground second - see GPS::end(). gps_present drops with the power:
// it means "answering now", and the next window re-finds the receiver from the
// saved pin and baud in about a second.
void dl_gps_power_off() {
#if DL_GPS_UART
  if (!gps_power_on_ms) return;
  gps.end();
  dl_gps_uart_power(false);
  gps_power_on_ms = 0;
  gps_present = false;
#endif
}

// Find the receiver; note gets a one-line result. The first boot that sees it
// sweeps both pins and four baud rates and saves the answer, so every later
// probe only confirms what is remembered.
bool dl_gps_probe(char* note, size_t n) {
#if USE_GPS
#if DL_GPS_UART
  dl_gps_power_on();
  while ((uint32_t)(millis() - gps_power_on_ms) < DL_GPS_SETTLE_MS) delay(10);
  int      rx   = h4_gvExists(DL_GV_GPS_RX)   ? h4_gvGetInt(DL_GV_GPS_RX)   : -1;
  uint32_t baud = h4_gvExists(DL_GV_GPS_BAUD) ? (uint32_t)h4_gvGetInt(DL_GV_GPS_BAUD) : 0;
  if (rx >= 0 && baud) {
    // Known good from a previous boot: the other candidate pin is TX.
    gps.configure(rx, rx == DL_PIN_GPS_RX_A ? DL_PIN_GPS_RX_B : DL_PIN_GPS_RX_A, baud);
    gps_present = gps.init();
    if (gps_present) snprintf(note, n, "Success (RX=GPIO%d, %lu baud)", rx, (unsigned long)baud);
  }
  if (!gps_present) {
    // Either nothing remembered, or what was remembered stopped working - a
    // receiver swapped, or the connector moved. Sweep, and remember the answer.
    static const int      cand_rx[]   = { DL_PIN_GPS_RX_A, DL_PIN_GPS_RX_B };
    static const uint32_t cand_baud[] = { 9600, 38400, 115200, 4800 };
    int found_rx = -1; uint32_t found_baud = 0;
    if (gps.detect(cand_rx, 2, cand_baud, 4, DL_GPS_DETECT_MS, found_rx, found_baud)) {
      gps.configure(found_rx,
                    found_rx == DL_PIN_GPS_RX_A ? DL_PIN_GPS_RX_B : DL_PIN_GPS_RX_A,
                    found_baud);
      h4_gvSetInt(DL_GV_GPS_RX,   found_rx,        true);
      h4_gvSetInt(DL_GV_GPS_BAUD, (int)found_baud, true);
      gps_present = true;
      snprintf(note, n, "Found (RX=GPIO%d, %lu baud, saved)", found_rx, (unsigned long)found_baud);
    } else {
      snprintf(note, n, "Failed (not fitted?)");
    }
  }
#else
  gps_present = i2c_bus_ok && gps.init();
  snprintf(note, n, "%s", !i2c_bus_ok ? "Skipped (bus stuck)"
                         : gps_present ? "Success" : "Failed (not fitted?)");
  dl_i2c_apply_limits();   // SparkFun_I2C_GPS calls Wire.begin(): resets the limit
#endif
  if (gps_present) gps_seen = true;
  return gps_present;
#else
  snprintf(note, n, "not compiled in");
  return false;
#endif
}

void dl_gps_window_close(const char* why) {
  if (!gps_window_open) return;
  gps_window_open = false;
  if (gps_window_timer) { h4.cancel(gps_window_timer); gps_window_timer = nullptr; }
#if USE_GPS
  if (gps_poll_timer) { h4.cancel(gps_poll_timer); gps_poll_timer = nullptr; }
#endif
  dl_led_gps_on = false;
  dl_led_update();
  dl_gps_mark_tried();
  // Except in setup mode with still no clock: the setup loop reopens a window
  // within 5 s, and cutting power in between would throw away whatever the
  // receiver had acquired so far - every retry a cold start, and a receiver that
  // needs more than one window's worth of sky would never get there.
  if (!(dl_setup_mode && !gps_boot_locked)) dl_gps_power_off();
  dl_notify("GPS window closed (%s)", why);
  // Satellites and character count say WHY a timeout timed out: no characters
  // is a wiring or power fault, characters with 0 satellites is no sky.
  dl_dbg("GPS window closed: %s after %lu s (sats=%lu, chars=%lu)", why,
         (unsigned long)((millis() - gps_window_start_ms) / 1000UL),
         (unsigned long)gps.satellites(), (unsigned long)gps.charsProcessed());
  // The window may have been the only thing keeping a duty-cycled board up, so
  // let it go now rather than at the next 30 s retry. dl_try_sleep() re-checks
  // everything, and a pending human window (duty_window_timer) is left alone.
  if (duty_sleep_enabled && !duty_window_timer) {
    if (duty_retry_timer) h4.cancel(duty_retry_timer);
    duty_retry_timer = h4.once(1, [](){ duty_retry_timer = nullptr; dl_try_sleep(); });
  }
}

void dl_gps_window_open(const char* why) {
#if USE_GPS
  if (gps_window_open) { dl_notify("GPS window already open"); return; }
  if (!gps_present) {
    // Worth saying rather than silently succeeding: the button did nothing.
    dl_notify("No GPS detected - nothing to listen to");
    return;
  }
  gps_window_open = true;
  gps_window_start_ms = millis();
  dl_led_gps_on = true;
  dl_led_update();
  dl_notify("GPS window open (%s) - hunting a fix", why);
  dl_dbg("GPS window open: %s", why);
  if (!gps_poll_timer) {
    gps_poll_timer = h4.every(GPS_POLL_INTERVAL_MS, [](){
      if (gps_quarantine_active) return;
      uint32_t chars = gps.update_values(GPS_SLICE_MAX_MS, GPS_SLICE_MAX_CHARS);
      gps_chars_since_sample += chars;
      if (gps.pollTimedOut()) gps_poll_timeout_count++;
      // A POSITION fix, not just a time. A u-blox reports the time from its
      // first satellite, before it has a solution, so time alone can be written
      // into the DS3231 several seconds wrong. A position fix cannot.
      if (!(isGPSTimeFresh() && isGPSTimeSane(millis()) && isGPSLocationFresh())) return;
      uint32_t was = dl_rtc_now_epoch();
      uint32_t fix = gps_epoch_now();
      dl_dbg("GPS fix after %lu s: %lu sats, hdop %.1f",
             (unsigned long)((millis() - gps_window_start_ms) / 1000UL),
             (unsigned long)gps.satellites(), gps.hdop());
      // Log a row now, while the position is fresh: the receiver is switched off
      // below, so this is the row that puts the position in the CSV. The same
      // pass disciplines the DS3231 (calculated_timestamp_epoch), and clearing
      // rtc_ever_synced makes sure it does so on every window, not once per day
      // of uptime - a duty-cycled board has no uptime to speak of.
      rtc_ever_synced = false;
      processData();
      if (was) dl_dbg("DS3231 was %ld s off GPS - corrected", (long)was - (long)fix);
      else     dl_dbg("DS3231 set from GPS (had no trusted time)");
      dl_gps_window_close("fix");
    });
  }
  gps_window_timer = h4.once(DL_GPS_WINDOW_MAX_MS, [](){
    gps_window_timer = nullptr;
    dl_gps_window_close("timeout");
  });
#else
  (void)why;
  dl_notify("GPS support is not compiled in");
#endif
}

// Ground the receiver, find it if this boot has not, and open a window. The
// probe waits out the receiver's start-up on a timer rather than inline, so a
// press of the web UI button gets its answer back at once.
void dl_gps_request(const char* why) {
  if (gps_window_open) { dl_notify("GPS window already open"); return; }
  if (gps_present) { dl_gps_window_open(why); return; }
  dl_gps_power_on();
  dl_notify("GPS powered - looking for the receiver");
  h4.once(DL_GPS_SETTLE_MS, [why](){
    char note[64];
    bool ok = dl_gps_probe(note, sizeof(note));
    dl_notify("GPS: %s", note);
    dl_dbg("GPS probe (%s): %s", why, note);
    if (ok) { dl_gps_window_open(why); return; }
    dl_gps_mark_tried();
    dl_gps_power_off();
  });
}

// gpsnow - the "Get GPS now" button, and a console command by the same name.
uint32_t gpsnow_cmd(std::vector<std::string> vs) {
  (void)vs;
  dl_gps_request("gpsnow");
  return H4_CMD_OK;
}

// gpsevery/<hours> - 0 disables scheduled windows entirely.
//
// The interval is measured from the persisted last attempt (dl_gps_window_due),
// so it holds across power-offs. What this timer adds is the check itself for a
// board that never powers off: a duty-cycled one asks once per wake, at boot.
void dl_gps_schedule_apply(uint32_t hours) {
  if (gps_schedule_timer) { h4.cancel(gps_schedule_timer); gps_schedule_timer = nullptr; }
  if (!hours) { dl_notify("Scheduled GPS windows disabled"); return; }
  gps_schedule_timer = h4.every(DL_GPS_DUE_CHECK_MS, [](){
    if (gps_window_open) return;
    const char* why = "";
    uint32_t now = dl_rtc_now_epoch();
    // No clock is setup mode's business - it re-asks every 5 s while a human is
    // there. Here it would just re-probe an absent receiver every 10 minutes.
    if (now && dl_gps_window_due(now, &why)) dl_gps_request(why);
  });
  dl_notify("GPS window every %lu h", (unsigned long)hours);
}

uint32_t gpsevery_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("gpsevery needs a number of hours (0 = never)"); return H4_CMD_TOO_FEW_PARAMS; }
  uint32_t hours = (uint32_t)atol(vs[0].c_str());
  if (hours > 168) { dl_notify("gpsevery capped at 168 h"); return H4_CMD_PAYLOAD_FORMAT; }
  h4_gvSetInt(DL_GV_GPS_HOURS, (int)hours, true);
  dl_gps_schedule_apply(hours);
  return H4_CMD_OK;
}

// --- Logging interval -----------------------------------------------------
// Defined in dl_sampling.h, which is included after this file.
void processData(void);

// --- Warm-up --------------------------------------------------------------
bool dl_co2_fitted() {
#if USE_SCD30
  for (size_t i = 0; i < SCD_COUNT; ++i) if (scd_sensors[i]->is_present()) return true;
#endif
  return false;
}

// From power-on to the first sample of a duty-cycled wake.
uint32_t dl_warmup_ms() {
  uint32_t ms = warmup_s * 1000UL;
  return dl_co2_fitted() && ms > DL_DUTY_FIRST_SAMPLE_MS ? ms : DL_DUTY_FIRST_SAMPLE_MS;
}

// Below this interval the board stays on: a wake would not be over before the
// next one is due.
uint32_t dl_always_on_below_s() {
  return dl_co2_fitted() ? warmup_s + DL_WARMUP_MARGIN_S : DL_ALWAYS_ON_BELOW_S;
}

void dl_log_interval_apply(uint32_t seconds) {
  log_interval_s = seconds;
  if (sample_timer) h4.cancel(sample_timer);
  sample_timer = h4.every(log_interval_s * 1000UL, processData);
  // Say which mode this implies. A logger that quietly stopped sleeping because
  // somebody typed a small number is a support call nobody can diagnose.
  if (log_interval_s < dl_always_on_below_s())
    dl_notify("Logging every %lu s - ALWAYS ON (sleeping needs at least %lu s%s)",
              (unsigned long)log_interval_s, (unsigned long)dl_always_on_below_s(),
              dl_co2_fitted() ? " with this CO2 warm-up" : "");
  else
    dl_notify("Logging every %lu s - eligible for DS3231 handover",
              (unsigned long)log_interval_s);
}

uint32_t setlog_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("setlog needs a number of seconds"); return H4_CMD_TOO_FEW_PARAMS; }
  uint32_t seconds = (uint32_t)atol(vs[0].c_str());
  if (seconds < 1 || seconds > 86400) { dl_notify("setlog takes 1..86400 seconds"); return H4_CMD_PAYLOAD_FORMAT; }
  h4_gvSetInt(DL_GV_LOG_SECS, (int)seconds, true);
  dl_log_interval_apply(seconds);
  return H4_CMD_OK;
}

// warmup/<seconds> - how long after power-on a sleeping board waits before it
// measures. Only used when an SCD30 is fitted, and only between sleeps: a board
// that stays on samples at its interval as always.
uint32_t warmup_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("Warm-up is %lu s", (unsigned long)warmup_s); return H4_CMD_OK; }
  uint32_t seconds = (uint32_t)atol(vs[0].c_str());
  if (seconds < DL_WARMUP_MIN_S || seconds > DL_WARMUP_MAX_S) {
    dl_notify("warmup takes %lu..%lu seconds", (unsigned long)DL_WARMUP_MIN_S, (unsigned long)DL_WARMUP_MAX_S);
    return H4_CMD_PAYLOAD_FORMAT;
  }
  warmup_s = seconds;
  h4_gvSetInt(DL_GV_WARMUP, (int)seconds, true);
  if (log_interval_s < dl_always_on_below_s())
    dl_notify("Warm-up %lu s - logging every %lu s is too often to sleep, staying on",
              (unsigned long)seconds, (unsigned long)log_interval_s);
  else
    dl_notify("Warm-up %lu s, from the next wake", (unsigned long)seconds);
  return H4_CMD_OK;
}

// Hand over to the DS3231: arm Alarm1 `seconds` from now so it can switch the
// board back on. Returns false, and arms nothing, if it cannot prove the alarm
// will land in the future.
//
// That proof is the whole reason this is not a one-liner. An alarm in the past
// never fires, and on this board "never fires" means the rail stays down and the
// only way back is a human pressing the wake button - which is not a recovery
// path for a logger in a field. So: re-read the clock AFTER arming and confirm
// the target is still ahead of it. Arming takes I2C transactions, and a target
// only a second or two out can pass a before-check and fail a after-check.
bool dl_schedule_wake(uint32_t seconds) {
  if (!ds3231_present) { dl_notify("No DS3231: cannot schedule a wake"); return false; }
  if (seconds == 0)    { dl_notify("Wake interval of 0 refused"); return false; }
  // Alarm1 matches a day of month, so it cannot express a target more than a
  // month out, and near that boundary a short month silently swallows it.
  if (seconds > 20UL * 86400UL) { dl_notify("Wake interval over 20 days refused"); return false; }

  uint32_t now = 0;
  if (!rtc.read(now)) { dl_notify("DS3231 has no valid time: cannot schedule a wake"); return false; }
  uint32_t target = now + seconds;
  if (!rtc.arm_alarm(target)) { dl_notify("DS3231 refused the alarm"); return false; }

  uint32_t after = 0;
  if (!rtc.read(after) || (int32_t)(target - after) <= 0) {
    dl_notify("Alarm did not land in the future - NOT handing over");
    return false;
  }
  char when[24];
  format_utc_timestamp(target, when, sizeof(when));
  dl_dbg("alarm armed for %s (in %lu s)", when, (unsigned long)seconds);
  dl_notify("Wake armed for %s UTC", when);
  return true;
}

// Arm the wake, then let go of the latch. The board removes its own power here,
// so this function does not return on battery.
//
// Deliberately NOT called from any timer. Automatic sleep is milestone 5; today
// this exists so the handover can be exercised on the bench without the board
// putting itself to sleep behind anyone's back. When milestone 5 arrives it gets
// exactly one new caller.
void dl_power_off(uint32_t seconds) {
  if (!dl_schedule_wake(seconds)) {
    dl_notify("Staying awake: nothing would have woken us");
    return;
  }
  Serial.flush();

  // Two pull-downs hold the P-FET gate, so both have to let go. Release them in
  // this order, because it is the deterministic one: if SQW alone was holding the
  // rail the board stops at step 1, and if TURN_OFF was holding it too, step 2
  // finishes the job. The other order risks releasing TURN_OFF while SQW is still
  // low, which looks like the power-off silently failing.
  //
  // Step 1 - SQW. This is the DS3231 register write that is the actual off
  // switch: A1F holds SQW low, so clearing it lets SQW rise. Safe to do only
  // here, with the next alarm already armed AND verified to be in the future.
  rtc.clear_alarm_flag();

  // Step 2 - TURN_OFF, the pull-down that keeps the board alive after SW2 is
  // released on a button wake, when A1F is clear and SQW is high.
  digitalWrite(DL_PIN_LATCH, DL_LATCH_ACTIVE == HIGH ? LOW : HIGH);

  // Reaching this on USB does NOT mean the power-off failed, which is how the
  // old wording here read and how it was twice misread. The rail really does
  // drop - it takes the DS3231 and every sensor with it - but the ESP32 module
  // is fed from VBUS, so the MCU keeps running with its I2C slaves unpowered.
  // That half-powered state is what wedges the bus and loses the clock, so it is
  // worth saying rather than shrugging at. On battery, reaching this is a fault.
  delay(2000);
  dl_notify("Rail dropped but MCU still fed from USB - RTC and sensors are now unpowered");
}
#endif


uint32_t settime_cmd(std::vector<std::string> vs) {
  if(vs.size() < 6){
    dl_notify("settime needs year/month/day/hour/minute/second in UTC");
    return H4_CMD_TOO_FEW_PARAMS;
  }
  if(vs.size() > 6){
    dl_notify("settime takes exactly year/month/day/hour/minute/second");
    return H4_CMD_TOO_MANY_PARAMS;
  }

  int part[6];
  for(size_t i = 0; i < 6; i++){
    if(!parse_cmd_int(vs[i], part[i])){
      dl_notify("Every part of the time must be a number");
      return H4_CMD_NOT_NUMERIC;
    }
  }

  // The same window is enforced by is_gps_epoch_sane() and, more importantly, by
  // read_rtc_restart_record() - a year outside it would be accepted here and then
  // silently refused on the way back in after a restart.
  if(part[0] < (int)GPS_YEAR_MIN || part[0] > (int)GPS_YEAR_MAX){
    dl_notify("Year must be between %u and %u", (unsigned)GPS_YEAR_MIN, (unsigned)GPS_YEAR_MAX);
    return H4_CMD_OUT_OF_BOUNDS;
  }
  if(part[1] < 1 || part[1] > 12 || part[2] < 1 || part[2] > 31 ||
     part[3] > 23 || part[4] > 59 || part[5] > 59 ||
     part[3] < 0 || part[4] < 0 || part[5] < 0){
    dl_notify("That is not a valid date and time");
    return H4_CMD_OUT_OF_BOUNDS;
  }

  uint32_t epoch = utc_to_epoch((uint16_t)part[0], (uint8_t)part[1], (uint8_t)part[2],
                                (uint8_t)part[3], (uint8_t)part[4], (uint8_t)part[5]);

  // Anchor the clock. millis() now, NOT boot_ms: the offset is measured from this
  // instant, and using boot_ms would back-date the clock by the whole uptime.
  last_fresh_gps_epoch = epoch;
  last_fresh_gps_millis = millis();
  last_fresh_gps_epoch_valid = true;
  manual_time_active = true;

  // The actual gate on logging.
  gps_boot_locked = true;

  strncpy(boot_time_source_buf, "manual", sizeof(boot_time_source_buf) - 1);
  boot_time_source_buf[sizeof(boot_time_source_buf) - 1] = '\0';

  // write_status_row() refuses to write without this, so the status rows would go
  // missing even though data rows were being logged.
  format_utc_date(epoch, last_valid_gps_date, sizeof(last_valid_gps_date));

  // Survive a watchdog or supervisor restart. Not a power cycle - RTC user memory
  // does not, and pretending otherwise would be worse than saying so.
  write_rtc_restart_record(epoch, RTC_REASON_MANUAL_TIME);

  // Deliberately NOT setting gps_time_sane: it is recomputed every sample, and if
  // it were true this hand-set time would be written into the timestamp_utc
  // column, which is reserved for times that came straight off the GPS.
  char when[20];
  format_utc_timestamp(epoch, when, sizeof(when));
  dl_notify("Clock set to %s UTC. Logging started", when);
  return H4_CMD_OK;
}

#if DL_BOARD_COSIME
// setwake/<seconds> - arm the DS3231 to wake the board, WITHOUT powering off.
// Lets the handover be verified (does A1F set at the right moment?) separately
// from the thing that makes a mistake expensive.
uint32_t setwake_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("setwake needs a number of seconds"); return H4_CMD_TOO_FEW_PARAMS; }
  uint32_t seconds = (uint32_t)atol(vs[0].c_str());
  if (!dl_schedule_wake(seconds)) return H4_CMD_PAYLOAD_FORMAT;
  // Worth saying plainly, because "Wake armed" on its own overstates it: an alarm
  // cannot fire again while A1F is still set from the last one, and A1F is only
  // cleared at power-off. Armed here means armed for the next poweroff, not now.
  dl_notify("Armed only - it goes live at power-off, when A1F is cleared");
  return H4_CMD_OK;
}

// poweroff/<seconds> - arm the wake, then release the latch and die.
// Manual only. Nothing calls dl_power_off() on a timer; see the note there.
uint32_t poweroff_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("poweroff needs the seconds to sleep for"); return H4_CMD_TOO_FEW_PARAMS; }
  dl_power_off((uint32_t)atol(vs[0].c_str()));
  return H4_CMD_OK;
}

#if DL_DEBUG_LOG
// dbgdump - print dbg.csv to the SERIAL port only. Deliberately not routed
// through dl_notify(): the file is thousands of lines and dl_notify formats into
// a 160-byte buffer and pushes a toast per line, which would drown the browser
// and truncate everything worth reading. Reconnect USB and read it here.
uint32_t dbgdump_cmd(std::vector<std::string> vs) {
  (void)vs;
  Serial.println(F("---8<--- dbg.csv begin ---8<---"));
  bool ok = sd.dump_file("dbg.csv", Serial);
  Serial.println(F("---8<--- dbg.csv end ---8<---"));
  if (!ok) dl_notify("Could not open dbg.csv (no card, or nothing logged yet)");
  return H4_CMD_OK;
}

// rtcregs - decode the two DS3231 registers that decide whether SQW works.
//
// Exists because both of the faults that stopped it working were invisible from
// the console: A1IE=0 left the alarm disconnected from the pin, and BBSQW=0 put
// the pin into high impedance the moment VCC dropped. Both took a meter on SQW
// and a guess to find. This shows them directly.
uint32_t rtcregs_cmd(std::vector<std::string> vs) {
  (void)vs;
  if (!ds3231_present) { dl_notify("No DS3231"); return H4_CMD_OK; }
  uint8_t c = 0, s = 0;
  if (!rtc.read_registers(c, s)) { dl_notify("DS3231 register read failed"); return H4_CMD_OK; }
  dl_notify("ctrl=0x%02X EOSC=%d BBSQW=%d INTCN=%d A1IE=%d",
            c, (c & 0x80) ? 1 : 0, (c & 0x40) ? 1 : 0, (c & 0x04) ? 1 : 0, (c & 0x01) ? 1 : 0);
  dl_notify("stat=0x%02X OSF=%d A1F=%d (A1F set means SQW is pulled LOW)",
            s, (s & 0x80) ? 1 : 0, (s & 0x01) ? 1 : 0);
  // Raw bytes FIRST, and never gated on OSF. The interpreted line below needs a
  // trusted clock, so on a chip that has lost its time it printed nothing at all
  // - hiding the evidence exactly when it matters. ALARM1 shares the
  // battery-backed domain with the clock, so comparing these against the value
  // last armed says whether VBAT held the registers.
  uint8_t t[7], a[4];
  if (rtc.read_raw(t, a)) {
    dl_notify("raw time=%02X %02X %02X %02X %02X %02X %02X",
              t[0], t[1], t[2], t[3], t[4], t[5], t[6]);
    dl_notify("raw a1=%02X %02X %02X %02X (retained = VBAT held the registers)",
              a[0], a[1], a[2], a[3]);
  } else {
    dl_notify("raw register read failed");
  }
  uint32_t alarm_epoch = 0;
  char when[24];
  if (rtc.read_alarm(alarm_epoch)) {
    format_utc_timestamp(alarm_epoch, when, sizeof(when));
    dl_notify("alarm1 set for %s UTC", when);
  } else {
    dl_notify("alarm1 not decodable (no trusted clock) - use the raw bytes above");
  }
  return H4_CMD_OK;
}

// dumpfile/<name> - print any file on the card to the serial port. The same
// escape hatch as dbgdump, for the data and status files: after a run with both
// cables unplugged, this is how the CSV gets looked at without pulling the card.
uint32_t dumpfile_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("dumpfile needs a filename, e.g. data_20260828.csv"); return H4_CMD_TOO_FEW_PARAMS; }
  Serial.printf("---8<--- %s begin ---8<---\n", vs[0].c_str());
  bool ok = sd.dump_file(vs[0].c_str(), Serial);
  Serial.printf("\n---8<--- %s end ---8<---\n", vs[0].c_str());
  if (!ok) dl_notify("Could not open %s", vs[0].c_str());
  return H4_CMD_OK;
}

// dbgclear - start a fresh log. Worth doing before a test so the run under
// examination is not buried in the previous one.
uint32_t dbgclear_cmd(std::vector<std::string> vs) {
  (void)vs;
  dl_notify(sd.delete_file("dbg.csv") ? "dbg.csv cleared" : "Could not clear dbg.csv");
  return H4_CMD_OK;
}
#endif

// --- Duty cycling ---------------------------------------------------------
//
// The cycle: wake -> measure -> (maybe wait for a human) -> arm the alarm and
// drop the rail. Everything that could make that a one-way trip is checked
// before the latch is released, and each check re-tests later rather than
// giving up, because "decided once not to sleep" is how a battery empties.
void dl_try_sleep();

// Returns true (with a reason) when sleeping now would be wrong or unsafe.
bool dl_sleep_blocked(const char** why) {
  if (!duty_sleep_enabled)                   { *why = "duty cycling is off";            return true; }
  if (!ds3231_present)                       { *why = "no DS3231 to wake us";           return true; }
  if (!rtc.is_present() || rtc.lost_power()) { *why = "DS3231 has no trusted time";     return true; }
  // Below the threshold a wake cycle could not complete before the next one is
  // due, so handing over would mean missing samples - or worse, arming an alarm
  // that is already in the past by the time it is written.
  if (log_interval_s < dl_always_on_below_s()) { *why = "interval is too short for the warm-up"; return true; }
  if (!duty_sample_done)                     { *why = "no sample logged yet this wake"; return true; }
  // Somebody is using the UI. Dropping the rail underneath them would look
  // exactly like a crash, and they have no way to ask for it back except the
  // wake button.
  if (h4wifi.apIsUp())                       { *why = "WiFi is on";                     return true; }
  // Bounded by DL_GPS_WINDOW_MAX_MS. Without this an alarm wake slept ~5 s in,
  // and an M8N cold start needs ~30 s - no window would ever have reached a fix.
  if (gps_window_open)                       { *why = "GPS window open";                return true; }
#if USE_CAL
  // The steps of an open session are in memory only, so switching off loses them.
  // Bounded too: a forgotten session saves itself (CALIBRATION_TIMEOUT_MINUTES).
  if (cal.session_open())                    { *why = "calibration in progress";        return true; }
#endif
  return false;
}

void dl_try_sleep() {
  if (duty_retry_timer) { h4.cancel(duty_retry_timer); duty_retry_timer = nullptr; }
  const char* why = nullptr;
  if (dl_sleep_blocked(&why)) {
    dl_dbg("sleep blocked: %s", why);
    dl_notify("Not sleeping - %s", why);
    // Only keep re-testing while duty cycling is actually on, or a board with
    // sleep switched off would print this forever.
    if (duty_sleep_enabled)
      duty_retry_timer = h4.once(DL_SLEEP_RETRY_MS, [](){ duty_retry_timer = nullptr; dl_try_sleep(); });
    return;
  }

  // Keep the cadence honest: the next wake should land one interval after THIS
  // wake began, not one interval after we happened to finish deciding. Without
  // this every cycle drifts later by however long the board stayed awake.
  uint32_t secs = log_interval_s;
  uint32_t now = 0;
  if (rtc_boot_epoch && rtc.read(now)) {
    uint32_t target = rtc_boot_epoch + log_interval_s;
    int32_t remaining = (int32_t)(target - now);
    secs = remaining > 0 ? (uint32_t)remaining : log_interval_s;
  }

  // Logged as both numbers on purpose: "sleeping for 116 s" alone reads as if the
  // interval were measured from power-down. It is not - the anchor is the wake.
  dl_dbg("sleeping %lu s; next wake %lu s after this one began",
         (unsigned long)secs, (unsigned long)log_interval_s);
  dl_power_off(secs);
  // If this line ever appears in dbg.csv the latch did NOT cut the rail. On
  // battery that is a hardware fault worth knowing about; on USB it is expected.
  dl_dbg("latch released but still running");

  // Only reached when the latch did not cut power - i.e. on USB, where the
  // DevKitC's own regulator keeps the module alive. Re-arm on the interval so
  // the bench behaves like the field, minus the actual power cut.
  if (duty_sleep_enabled)
    duty_retry_timer = h4.once(log_interval_s * 1000UL, [](){ duty_retry_timer = nullptr; dl_try_sleep(); });
}

// The sample a duty-cycled wake exists for, once the warm-up is over.
void dl_first_sample() {
#if USE_SCD30
  uint32_t late = millis() - duty_first_sample_at;
  bool waiting = false;
  for (size_t i = 0; i < SCD_COUNT; ++i) {
    if (!scd_sensors[i]->is_present() || scd_sensors[i]->has_data()) continue;
    scd_sensors[i]->getData();
    if (!scd_sensors[i]->has_data()) waiting = true;
  }
  if (waiting && late < DL_CO2_WAIT_MAX_MS) { h4.once(DL_CO2_WAIT_STEP_MS, dl_first_sample); return; }
  dl_dbg("measuring %lu ms after start (CPU asleep %lu ms, CO2 %s)",
         (unsigned long)millis(), (unsigned long)dl_nap_ms,
         !dl_co2_fitted() ? "not fitted" : waiting ? "NOT READY" : "ready");
#endif
  duty_first_sample_at = 0;
  processData();
}

// Arm the cycle for THIS wake. An alarm wake has nobody standing at the board,
// so it sleeps as soon as a sample is safely written; a button or power-on wake
// means a human is present, and gets the full window to reach for the WiFi
// button first. Waiting five minutes on every unattended wake would put a floor
// under the duty cycle that defeats the point of having one.
void dl_duty_arm() {
  if (!duty_sleep_enabled) return;
  if (duty_window_timer) { h4.cancel(duty_window_timer); duty_window_timer = nullptr; }
  // Take the wake's measurement NOW rather than waiting a full interval for the
  // periodic timer to come round. Duty-cycled, the interval is realised by the
  // sleep, not by the timer - without this every wake would sit awake for a
  // whole logging interval before producing the row it woke up to produce.
  // Counted from power-on, because that is when the sensors started warming up.
  uint32_t now = millis(), warm = dl_warmup_ms();
  uint32_t first_ms = warm > now + DL_DUTY_FIRST_SAMPLE_MS ? warm - now : DL_DUTY_FIRST_SAMPLE_MS;
  duty_first_sample_at = now + first_ms;
  h4.once(first_ms, dl_first_sample);
  if (woke_on_alarm) {
    dl_notify("Alarm wake - measuring in %lu s, then sleeping", (unsigned long)(first_ms / 1000));
    // The sample itself puts the board to sleep. This is the fallback for one
    // that could not be written.
    duty_retry_timer = h4.once(first_ms + DL_CO2_WAIT_MAX_MS + DL_SLEEP_RETRY_MS,
                               [](){ duty_retry_timer = nullptr; dl_try_sleep(); });
    return;
  }
  dl_notify("Awake for %lu min before sleeping - press the WiFi button to stay up",
            (unsigned long)(DL_WIFI_WINDOW_MS / 60000));
  duty_window_timer = h4.once(DL_WIFI_WINDOW_MS, [](){ duty_window_timer = nullptr; dl_try_sleep(); });
}

// sleep/<0|1> - turn duty cycling on or off, persisted across reboots.
uint32_t sleep_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("sleep needs 1 (sleep between samples) or 0 (stay awake)"); return H4_CMD_TOO_FEW_PARAMS; }
  duty_sleep_enabled = atoi(vs[0].c_str()) != 0;
  h4_gvSetInt(DL_GV_SLEEP, duty_sleep_enabled ? 1 : 0, true);
  if (!duty_sleep_enabled) {
    if (duty_window_timer) { h4.cancel(duty_window_timer); duty_window_timer = nullptr; }
    if (duty_retry_timer)  { h4.cancel(duty_retry_timer);  duty_retry_timer  = nullptr; }
    dl_notify("Duty cycling off - staying awake");
    return H4_CMD_OK;
  }
  // Enabling does NOT sleep immediately: whoever just typed this is standing at
  // the board, so give them the same window a button wake gets.
  dl_notify("Duty cycling on");
  if (duty_window_timer) h4.cancel(duty_window_timer);
  duty_window_timer = h4.once(DL_WIFI_WINDOW_MS, [](){ duty_window_timer = nullptr; dl_try_sleep(); });
  return H4_CMD_OK;
}
#endif

void save_calibration_coefficients(void);
void cal_session_commit(const char* reason);

// Restart the "user walked away" countdown. Called after every calibration action.
void cal_session_touch(void){
  if(cal_session_timeout_timer){ h4.cancel({cal_session_timeout_timer}); cal_session_timeout_timer = nullptr; }
  if(!cal.session_open() || !CAL_SESSION_TIMEOUT_MIN){ return; }
  cal_session_timeout_timer = h4.once(CAL_SESSION_TIMEOUT_MIN * 60UL * 1000UL, [](){
    cal_session_timeout_timer = nullptr;
    cal_session_commit("Calibration session was left open - saved automatically");
  });
}

void cal_session_open(void){
  cal.open_session();
  cal_session_touch();
  dl_notify("Calibration started. Nothing is saved until the session is closed");
}

// Save everything collected during the session: write once, then append one
// row to the calibration log on the SD card. Only measured or entered points
// are saved; coefficients are worked out from them on every lookup.
void cal_session_commit(const char* reason){
  if(!cal.session_open()){ return; }
  if(cal_session_timeout_timer){ h4.cancel({cal_session_timeout_timer}); cal_session_timeout_timer = nullptr; }

  // The log on the SD card gets a row whenever something was actually saved
  bool saved_something = (cal.pending_count() > 0);
  if(!cal.commit_session()){
    // Never report a save that did not happen. The session stays open with all
    // its values, and the countdown restarts, so it is also tried again unasked.
    cal_session_touch();
    dl_notify("Calibration NOT saved: memory write failed. Session still open - run cal_stop again");
    return;
  }
  if(saved_something){ save_calibration_coefficients(); }

  dl_notify("%s", reason);
}

void cal_session_discard(void){
  if(!cal.session_open()){
    dl_notify("No calibration in progress");
    return;
  }
  if(cal_session_timeout_timer){ h4.cancel({cal_session_timeout_timer}); cal_session_timeout_timer = nullptr; }
  cal.discard_session();
  dl_notify("Calibration discarded, nothing was saved");
}

// Calibrating is only allowed inside a session, so that it is always clear when
// values get written to flash.
bool cal_require_session(void){
  if(cal.session_open()){ return(true); }
  dl_notify("No calibration in progress. Run cal_start first");
  return(false);
}

// Start, save or throw away a calibration session. The Calibration tab's
// buttons issue exactly these, so a session is shared between the browser and
// the serial port. The syntax is:
// cal_start
// cal_stop
// cal_discard
uint32_t cal_start_cmd(std::vector<std::string> vs) {
  if(cal.session_open()){
    dl_notify("A calibration is already in progress");
    return H4_CMD_NOT_NOW;
  }
  cal_session_open();
  return H4_CMD_OK;
}

uint32_t cal_stop_cmd(std::vector<std::string> vs) {
  if(!cal.session_open()){
    dl_notify("No calibration in progress. Run cal_start first");
    return H4_CMD_NOT_NOW;
  }
  cal_session_commit("Calibration saved");
  return H4_CMD_OK;
}

uint32_t cal_discard_cmd(std::vector<std::string> vs) {
  if(!cal.session_open()){
    dl_notify("No calibration in progress");
    return H4_CMD_NOT_NOW;
  }
  cal_session_discard();
  return H4_CMD_OK;
}

// Show calibration coefficients. The syntax is:
// show_cal
uint32_t cal_show_cmd(std::vector<std::string> vs) {
  dl_notify("Calibration coefficients:");
  cal.show_all_calibrations(quantities, numSensors);
  // When the points were measured, where known. The differential covers both
  // sensors: 0 holds the date of its low point, 1 of its high one.
  for (auto& gas : quantities) {
    for (auto& type : cal.calTypes) {
      for (int s = 0; s < numSensors; s++) {
        uint32_t t = cal.point_time(gas, s, type);
        if (!t) continue;
        char when[24];
        format_utc_timestamp(t, when, sizeof(when));
        Serial.printf_P(PSTR("  - %s %s %s: done %s UTC\n"), gas.c_str(), type.c_str(),
                        type != "diff" ? (s ? "1" : "0") : (s ? "high" : "low"), when);
      }
    }
  }
  return H4_CMD_OK;
}

// Clear every stored calibration coefficient. Was the dashboard's "reset"
// button; now a command so it works from the serial port too. The syntax is:
// cal_reset
uint32_t cal_reset_cmd(std::vector<std::string> vs) {
  // Clearing everything is a calibration change like any other, so it goes
  // through a session too and costs a single flash write.
  bool own_session = !cal.session_open();
  if(own_session){ cal.open_session(); }
  bool written = cal.reset_all_calibrations(quantities, numSensors);
  if(own_session){ cal.commit_session(); } else { cal_session_touch(); }
  if(!written){
    dl_notify("Calibration NOT reset: memory write failed - run cal_reset again");
    return H4_CMD_OK;
  }
  dl_notify("All calibration coefficients reset");
  return H4_CMD_OK;
}

// calavg/<seconds> - how long a calibration step averages, one reading a
// second; calavg alone says what it is. Kept across restarts. Not while a step
// is measuring: that step keeps the period it started with anyway, but a
// change in the middle would make its result hard to read.
uint32_t calavg_cmd(std::vector<std::string> vs) {
  if (vs.size() < 1) { dl_notify("Calibration steps average %lu s", (unsigned long)cal_avg_s); return H4_CMD_OK; }
  if (vs.size() > 1) { dl_notify("calavg takes one number of seconds"); return H4_CMD_TOO_MANY_PARAMS; }
  int seconds = 0;
  if (!parse_cmd_int(vs[0], seconds) || seconds < (int)DL_CAL_AVG_MIN_S || seconds > (int)DL_CAL_AVG_MAX_S) {
    dl_notify("calavg takes %lu..%lu seconds", (unsigned long)DL_CAL_AVG_MIN_S, (unsigned long)DL_CAL_AVG_MAX_S);
    return H4_CMD_PAYLOAD_FORMAT;
  }
  if (calibration_running) {
    dl_notify("A calibration step is measuring - change calavg after it");
    return H4_CMD_NOT_NOW;
  }
  cal_avg_s = (uint32_t)seconds;
  h4_gvSetInt(DL_GV_CAL_AVG, seconds, true);
  dl_notify("Calibration steps now average %lu s", (unsigned long)cal_avg_s);
  return H4_CMD_OK;
}

// Choose which quantity/sensor the live readout on the Calibration tab tracks.
// Purely a display selection - it changes nothing that gets logged, and no
// calibration command depends on it (they all take explicit parameters).
// The syntax is:
// cal_select/co2/1
// cal_select/co2/1/h2o     (third parameter sets the differential quantity)
uint32_t cal_select_cmd(std::vector<std::string> vs) {
  if(vs.size() < 2){
    dl_notify("cal_select needs a quantity and a sensor number");
    return H4_CMD_TOO_FEW_PARAMS;
  }
  if(vs.size() > 3){
    dl_notify("cal_select takes at most quantity, sensor number and differential quantity");
    return H4_CMD_TOO_MANY_PARAMS;
  }
  String gas = vs[0].c_str();
  if((gas != "all") && !utils.in_list(quantities, gas)){
    dl_notify("Unknown quantity: %s", vs[0].c_str());
    return H4_CMD_PAYLOAD_FORMAT;
  }
  int sensor = 0;
  if(!parse_cmd_int(vs[1], sensor)){
    dl_notify("The sensor number must be a number");
    return H4_CMD_NOT_NUMERIC;
  }
  currentGas = gas;
  currentSensor = sensor;
  if(vs.size() == 3){
    String dgas = vs[2].c_str();
    if((dgas != "all") && !utils.in_list(quantities, dgas)){
      dl_notify("Unknown differential quantity: %s", vs[2].c_str());
      return H4_CMD_PAYLOAD_FORMAT;
    }
    currentDiffGas = dgas;
  }
  dl_notify("Watching %s sensor %d", vs[0].c_str(), sensor);
  return H4_CMD_OK;
}

// Manually set calibration coefficients through the Serial Port. Needs a session
// (cal_start). Documented in README.md. The syntax is:
// set/zero/co2/1/12.07/13.08
// set/span/co2/1/376.87/402.87
// Where the first number is the reference, and the second the measured value by the sensor for that reference
uint32_t cal_set_cmd(std::vector<std::string> vs) {
  if (vs.size() < 5) {
    dl_notify("Min. 5 parameters: type (zero/span), gas, sensor number, ref. value and measured value");
    return H4_CMD_TOO_FEW_PARAMS;
  } else if(vs.size() > 5){
    dl_notify("Max. 5 parameters: type (zero/span), gas, sensor number, ref. value and measured value");
    return H4_CMD_TOO_MANY_PARAMS;
  }
  // Collect the values
  String abs_cal_type = vs[0].c_str();
  String cal_gas = vs[1].c_str();
  int sensor_nb = 0;
  float ref_value = 0.0;
  float sen_value = 0.0;
  if(!parse_cmd_int(vs[2], sensor_nb) || !parse_cmd_float(vs[3], ref_value) || !parse_cmd_float(vs[4], sen_value)){
    dl_notify("Sensor number, reference value and measured value must all be numbers");
    return H4_CMD_NOT_NUMERIC;
  }
  // Validated here because nothing downstream does: an unknown type or quantity
  // used to be accepted, reported as set, and silently dropped at save time.
  if((abs_cal_type != "zero") && (abs_cal_type != "span")){
    dl_notify("set takes zero or span, not %s", vs[0].c_str());
    return H4_CMD_PAYLOAD_FORMAT;
  }
  const DlQtyInfo& q = dl_qty(cal_gas);
  if(!q.modes){
    dl_notify("Unknown quantity: %s", vs[1].c_str());
    return H4_CMD_PAYLOAD_FORMAT;
  }
  if((abs_cal_type == "span") && !(q.modes & DL_CAL_SPAN)){
    dl_notify("%s has no span calibration - only zero (an offset)", vs[1].c_str());
    return H4_CMD_PAYLOAD_FORMAT;
  }
  int count = dl_sensor_count(cal_gas);
  if(sensor_nb < 0 || sensor_nb >= count){
    dl_notify("%s has %d sensor(s): use 0 to %d", vs[1].c_str(), count, count - 1);
    return H4_CMD_OUT_OF_BOUNDS;
  }
  // Only calibrate inside a session (start one with cal_start)
  if(!cal.session_open()){
    dl_notify("No calibration in progress. Run cal_start first");
    return H4_CMD_NOT_NOW;
  }
  // Values copied from a certificate: no timing rules apply, and nothing here
  // touches the timers a measured zero or low point started.
  cal.set_calibration_point(abs_cal_type, cal_gas, sensor_nb, ref_value, sen_value);
  dl_at_step(abs_cal_type.c_str(), cal_gas, sensor_nb, nullptr, ref_value, sen_value, 0, true);
  cal_session_touch();
  dl_notify("%s s%d %s set: ref %.4g, measured %.4g", vs[1].c_str(), sensor_nb, vs[0].c_str(),
            ref_value, sen_value);
  return H4_CMD_OK;
}

// Write one stored calibration value exactly as given, by its stored name. For
// restoring a backup (tools/calibrator): unlike set, it reaches every stored
// point, the differential ones included, and "nan" clears a value. Needs a
// session, so a restore is still one flash write and can still be discarded.
// Answers with one '@put' line, which a program waits for before sending the
// next - firing sixty of these at once could overrun the serial input buffer.
// calput/sen_co2_1_diff/412.5
// calput/ref_co2_1_zero/nan
uint32_t cal_put_cmd(std::vector<std::string> vs) {
  if (vs.size() != 2) {
    dl_notify("calput needs a stored name and a value, e.g. calput/sen_co2_1_zero/2.49");
    return vs.size() < 2 ? H4_CMD_TOO_FEW_PARAMS : H4_CMD_TOO_MANY_PARAMS;
  }
  // Only these characters can form a stored name, and checking them also makes
  // the name safe to echo inside the JSON reply below.
  for (char c : vs[0]) {
    if (!(isalnum((unsigned char)c) || c == '_')) {
      dl_notify("Not a calibration value name: %s", vs[0].c_str());
      return H4_CMD_PAYLOAD_FORMAT;
    }
  }
  float val = NAN;
  if (vs[1] != "nan" && !parse_cmd_float(vs[1], val)) {
    dl_notify("The value must be a number or nan");
    return H4_CMD_NOT_NUMERIC;
  }
  if (!cal.session_open()) {
    dl_notify("No calibration in progress. Run cal_start first");
    return H4_CMD_NOT_NOW;
  }
  bool ok = cal.put_value(String(vs[0].c_str()), val);
  DlAt j("put");
  j.str("name", vs[0].c_str()); j.b("ok", ok);
  j.end();
  if (!ok) {
    dl_notify("No calibration value called %s on this logger", vs[0].c_str());
    return H4_CMD_PAYLOAD_FORMAT;
  }
  cal_session_touch();
  return H4_CMD_OK;
}

// Calibration through the Serial Port. Needs a session (cal_start).
// Documented in README.md. The syntax is:
// cal/zero/co2/1
// cal/zero/co2/1/0.54
// cal/span/h2o/0/1.31
// cal/span/co2/1/409.87
// cal/diff/co2/low
// cal/diff/co2/high
// cal/zero/pressure/0/96210     (pressure: a reference barometer reading, in Pa)
uint32_t cal_cmd(std::vector<std::string> vs) {
    if (vs.size() < 2) {
        dl_notify("Calibration needs at least 2 parameters: type and quantity");
        return H4_CMD_TOO_FEW_PARAMS;
    }
    std::string cal_type = vs[0];
    std::string cal_gas = vs[1];
    // Validate calibration type
    if (!utils.in_list(cal.calTypes, String(cal_type.c_str()))) {
        dl_notify("Invalid calibration type: %s (must be %s)", cal_type.c_str(), utils.make_text_list(cal.calTypes));
        return H4_CMD_PAYLOAD_FORMAT;
    }
    // Validate quantity. "all" means every quantity at once, which the old
    // dashboard offered as the first dropdown entry. It is rejected for span:
    // a span calibration needs one reference value per quantity.
    bool all_gases = (cal_gas == "all");
    if (all_gases && (cal_type == "span")) {
        dl_notify("Span must be calibrated one quantity at a time");
        return H4_CMD_PAYLOAD_FORMAT;
    }
    if (!all_gases && !utils.in_list(quantities, String(cal_gas.c_str()))) {
        dl_notify("Invalid quantity: %s (must be %s or all)", cal_gas.c_str(), utils.make_text_list(quantities));
        return H4_CMD_PAYLOAD_FORMAT;
    }
    // What this quantity allows. Pressure is zero (offset) only: nobody can step
    // the air pressure to a second known value.
    if (!all_gases) {
        const DlQtyInfo& q = dl_qty(String(cal_gas.c_str()));
        if ((cal_type == "span" && !(q.modes & DL_CAL_SPAN)) ||
            (cal_type == "diff" && !(q.modes & DL_CAL_DIFF))) {
            dl_notify("%s can only be offset-calibrated: cal/zero/%s/<sensor>/<reference %s>",
                      cal_gas.c_str(), cal_gas.c_str(), q.zero_ref);
            return H4_CMD_PAYLOAD_FORMAT;
        }
    }
    int cal_sensor = 0;
    float cal_ref_value = 0.0;
    // Checked now, not ten seconds later inside the measurement: a sensor number
    // past the end used to be measured as NaN and quietly skipped.
    auto sensor_ok = [&](int s) -> bool {
        int count = dl_sensor_count(String(cal_gas.c_str()));
        if (s >= 0 && s < count) return true;
        dl_notify("%s has %d sensor(s): use 0 to %d", cal_gas.c_str(), count, count - 1);
        return false;
    };
    if (cal_type == "zero") {
        // Requires sensor (3 params), cal_ref_value optional (default 0.0)
        if (vs.size() == 2) {
            dl_notify("Zero calibration requires a sensor number");
            return H4_CMD_TOO_FEW_PARAMS;
        } else if (vs.size() == 3 || vs.size() == 4) {
            if(!parse_cmd_int(vs[2], cal_sensor)){
              dl_notify("The sensor number must be a number");
              return H4_CMD_NOT_NUMERIC;
            }
            if(vs.size() == 4 && !parse_cmd_float(vs[3], cal_ref_value)){
              dl_notify("The reference value must be a number");
              return H4_CMD_NOT_NUMERIC;
            }
            if(!all_gases && !sensor_ok(cal_sensor)) return H4_CMD_OUT_OF_BOUNDS;
            dl_notify("Zero calibration: %s, sensor %d, reference %.4g - measuring for %lu s",
                      cal_gas.c_str(), cal_sensor, cal_ref_value, (unsigned long)cal_avg_s);
            // "all" zeroes every sensor of every quantity in one pass (sensor -1).
            if(all_gases) absolute_calibration(quantities, "zero", -1, cal_ref_value);
            else          absolute_calibration({cal_gas.c_str()}, "zero", cal_sensor, cal_ref_value);
        } else {
            dl_notify("Too many parameters for zero calibration");
            return H4_CMD_TOO_MANY_PARAMS;
        }
    } else if (cal_type == "span") {
        // Requires sensor and cal_ref_value (4 params)
        if (vs.size() < 4) {
            dl_notify("Span calibration requires a sensor number and a reference value");
            return H4_CMD_TOO_FEW_PARAMS;
        } else if (vs.size() == 4) {
            if(!parse_cmd_int(vs[2], cal_sensor) || !parse_cmd_float(vs[3], cal_ref_value)){
              dl_notify("The sensor number and the reference value must be numbers");
              return H4_CMD_NOT_NUMERIC;
            }
            if(!sensor_ok(cal_sensor)) return H4_CMD_OUT_OF_BOUNDS;
            dl_notify("Span calibration: %s, sensor %d, reference %.4g - measuring for %lu s",
                      cal_gas.c_str(), cal_sensor, cal_ref_value, (unsigned long)cal_avg_s);
            absolute_calibration({cal_gas.c_str()}, "span", cal_sensor, cal_ref_value);
        } else {
            dl_notify("Too many parameters for span calibration");
            return H4_CMD_TOO_MANY_PARAMS;
        }
    } else if (cal_type == "diff") {
        // Requires type, gas and low/high (3 params), no sensor/cal_ref_value
        if(vs.size() < 3) {
            dl_notify("Differential calibration needs low or high as the third parameter");
            return H4_CMD_TOO_FEW_PARAMS;
        } else if (vs.size() > 3) {
            dl_notify("Differential calibration takes no sensor number or reference value");
            return H4_CMD_TOO_MANY_PARAMS;
        } else {
            // "sen" is for the high calibration, "ref" for low
            String low_high = "";
            if(vs[2] == "low"){
              low_high = "ref";
            } else if (vs[2] == "high"){
              low_high = "sen";
            } else {
              dl_notify("Differential calibration takes low or high, not %s", vs[2].c_str());
              return H4_CMD_PAYLOAD_FORMAT;
            }
            if(!all_gases && dl_sensor_count(String(cal_gas.c_str())) < 2){
              dl_notify("Differential calibration needs two %s sensors", cal_gas.c_str());
              return H4_CMD_NOT_NOW;
            }
            dl_notify("Differential calibration: %s, %s point - measuring for %lu s", cal_gas.c_str(), vs[2].c_str(),
                      (unsigned long)cal_avg_s);
            if(all_gases) differential_calibration(quantities, low_high);
            else          differential_calibration({cal_gas.c_str()}, low_high);
        }
    }
    return H4_CMD_OK;
}

// Measure for 5s and average, when button is pressed
float measure_gas(String gas, int sensor){
  float gas_measured = float(NAN);
  if((gas == "all") || (gas == "") || (sensor == -9999)){
    return(float(NAN));
  }
  // Note that the sensor list is 0-indexed, i.e. the number needs to be -1
  //sensor -= 1;

  // Bounds-check the sensor index against how many of that type actually exist.
  // A type may have fewer instances than another (e.g. one SCD30 but two BME280),
  // so out-of-range requests (including differential's fixed sensor 1) return NaN.
  if(gas == "co2"){
  #if USE_SCD30
    // airCO2() is only the value the last getData() kept. Without asking the
    // sensor here, CO2 changed only when the logger took a sample (every
    // setlog seconds): the live readout and calstat stayed empty after a start,
    // and a calibration step averaged one stale value ten times. getData()
    // reads only when the SCD30 has a new value (every 2 s) and keeps the last
    // one otherwise, so asking every second costs one status read.
    if(sensor >= 0 && sensor < (int)SCD_COUNT){
      scd_sensors[sensor]->getData();
      gas_measured = scd_sensors[sensor]->airCO2();
    }
  #endif
  }
  if (gas == "o2"){
  #if USE_SEN0465
    if(sensor >= 0 && sensor < (int)SEN_COUNT) gas_measured = sen_sensors[sensor]->airO2();
  #endif
  }
  if (gas == "h2o"){
  #if USE_BME280
    // This sensor measures RH, but that's not useful for calibration, so the mole fraction has to be calculated
    if(sensor >= 0 && sensor < (int)BME_COUNT)
      gas_measured = env.air_water_mole_frac(bme_sensors[sensor]->airT(),
                                             bme_sensors[sensor]->airRH(),
                                             bme_sensors[sensor]->airP());
  #endif
  }
  if (gas == "temperature"){
  #if USE_BME280
    if(sensor >= 0 && sensor < (int)BME_COUNT) gas_measured = bme_sensors[sensor]->airT();
  #endif
  }
  if (gas == "pressure"){
  #if USE_BME280
    if(sensor >= 0 && sensor < (int)BME_COUNT) gas_measured = bme_sensors[sensor]->airP();
  #endif
  }
  
  return(gas_measured);
}

void save_calibration_coefficients(void){
  // Save calibration data to file
  // Stamped from the logger's clock - GPS, the DS3231 or a manual settime - not
  // from a GPS fix alone. That used to be required, and a board whose GPS is off
  // between windows (or indoors) never wrote this log at all, even with its
  // clock set by hand.
  uint32_t now = dl_now_epoch();
  if (!now) {
    dl_notify("No clock set - calibration saved, but not logged to the SD card");
    return;
  }
  char date[12], stamp[24];
  format_utc_date(now, date, sizeof(date));
  format_utc_timestamp(now, stamp, sizeof(stamp));
  String calibration_fn = String("calibration_") + date + ".csv";
  String cal_header   = "timestamp_utc,";
  String cal_data_str = String(stamp) + ",";
  cal_header   += cal.get_all_cal_header(quantities, numSensors);
  cal_data_str += cal.get_all_cal_data(quantities, numSensors);
  #if USE_MICROSD
    // Write data to disk
    sd.write_data(calibration_fn.c_str(),
                  cal_header.c_str(),
                  cal_data_str.c_str(),
                  86400); // logging max 1x/day, used to calculate space on the SD
                          // (should always be enough as there is only little data from calibrations)
  #endif
  return;
}

// One sensor of one quantity being measured for a calibration step.
struct DlCalTarget {
  String gas;
  int    sensor;
  float  sum = 0.0f;
  int    n   = 0;      // readings that were numbers
};

// Readings per step: one a second for cal_avg_s seconds (calavg/<s>, 10 by
// default), fixed when the step starts. At least half of them must be numbers
// for the average to count: an occasional NaN (a bus hiccup) no longer poisons
// the whole average, and a sensor that mostly fails is reported as such instead
// of stored.
static int dl_cal_min_readings(int readings){ return (readings + 1) / 2; }

static float dl_cal_mean(const DlCalTarget& t, int readings){
  return (t.n >= dl_cal_min_readings(readings)) ? t.sum / (float)t.n : float(NAN);
}

// sensor >= 0: that one sensor of the single quantity in gas_list.
// sensor <  0: every sensor of every quantity in gas_list ("cal/zero/all").
//
// The result is stored under the sensor that was MEASURED. It used to be stored
// under the loop counter, which is 0 for a single quantity - so calibrating
// sensor 1 measured sensor 1 and saved the result as sensor 0.
void absolute_calibration(const std::vector<String> gas_list, String abs_cal_type, int sensor, float ref_value = 0.0){
  // A span calibration needs one reference value per quantity, so it cannot be
  // run across several at once. Tested on the actual argument rather than on the
  // display selection, which has nothing to do with what was asked for.
  if((abs_cal_type == "span") && (gas_list.size() > 1)){
    dl_notify("Span must be calibrated one quantity at a time");
    return;
  }
  // Only calibrate inside a session, so it is clear when values get saved
  if (!cal_require_session()) { return; }
  // Don't run another calibration if it's already running
  if (calibration_running) {
    dl_notify("Calibration already running - ignoring request");
    return;
  }

  auto targets = std::make_shared<std::vector<DlCalTarget>>();
  for (const String& gas : gas_list) {
    if (sensor >= 0) { targets->push_back({gas, sensor}); continue; }
    for (int s = 0; s < dl_sensor_count(gas); s++) targets->push_back({gas, s});
  }
  if (targets->empty()) { dl_notify("No sensor to calibrate"); return; }
  calibration_running = true;
  auto reading = std::make_shared<int>(0);
  const int readings = (int)cal_avg_s;

  h4.nTimesRandom(
        // Measure once a second (every ~1.0-1.1 s) for cal_avg_s seconds & average
        readings, 1000, 1100,
        [targets, reading, readings]() {
            (*reading)++;
            for (DlCalTarget& t : *targets) {
              float v = measure_gas(t.gas, t.sensor);
              dl_at_sample(t.gas, t.sensor, *reading, readings, v);
              if (!isnan(v)) { t.sum += v; t.n++; }
            }
        },
        // Run when timer finishes: average and store each target
        [targets, abs_cal_type, ref_value, readings]() {
            const unsigned long ts = calibration_time_s(); // single timestamp
            int accepted = 0, rejected = 0;
            int last_code = 0;
            float last_ref = NAN, last_meas = NAN;
            for (const DlCalTarget& t : *targets) {
              float ref_val = ref_value;
              if((t.gas == "h2o") && (abs_cal_type == "span")){
                // A span calibration uses a dew-point generator, so the reference
                // is a dewpoint in °C: convert it to a mole fraction using THIS
                // sensor's pressure (it used to take sensor 0's, whichever sensor
                // was being calibrated). A zero calibration uses dry gas instead,
                // so its reference is already a mole fraction and needs no
                // conversion.
                float airp = 101325.0f;
              #if USE_BME280
                if(t.sensor < (int)BME_COUNT) airp = bme_sensors[t.sensor]->airP();
              #endif
                ref_val = env.dewpoint_to_mole_frac(ref_value, airp);
              }
              float meas = dl_cal_mean(t, readings);
              int code = isnan(meas) ? 9
                       : cal.set_calibration_coeff(abs_cal_type, t.gas, t.sensor, ref_val, meas, ts);
              dl_at_step(abs_cal_type.c_str(), t.gas, t.sensor, nullptr, ref_val, meas, code, false,
                         readings);
              // Per-sensor detail on the console only; the toast gets one line below.
              Serial.printf("%s s%d %s: %s, measured %.4f, reference %.4f %s\n",
                            t.gas.c_str(), t.sensor, abs_cal_type.c_str(),
                            code ? cal_error_text(code) : "accepted", meas, ref_val,
                            dl_qty(t.gas).unit);
              if (code) rejected++; else accepted++;
              last_code = code; last_ref = ref_val; last_meas = meas;
            }

            // Values are only written to flash when the session is closed
            calibration_running = false;
            cal_session_touch();

            // LAST, so it is what stays in the single toast slot: the browser only
            // ever sees the newest message, and the per-sensor result or the
            // reason for a rejection used to be overwritten before it got there.
            const DlCalTarget& t = targets->front();
            if (targets->size() == 1) {
              if (last_code) dl_notify("%s s%d %s: REJECTED (%s)", t.gas.c_str(), t.sensor,
                                       abs_cal_type.c_str(), cal_error_text(last_code));
              else           dl_notify("%s s%d %s: ACCEPTED meas %.4g ref %.4g", t.gas.c_str(), t.sensor,
                                       abs_cal_type.c_str(), last_meas, last_ref);
            } else {
              dl_notify("%s, all sensors: %d accepted, %d rejected", abs_cal_type.c_str(), accepted, rejected);
            }
        },
        0, false
    );
}

// Differential calibration: both sensors of each quantity measured together,
// sensor 0 being the reference. Quantities that cannot do it - pressure, or
// anything with fewer than two sensors - are left out of "all".
void differential_calibration(const std::vector<String> gas_list, String dif_cal_type){
  // Only calibrate inside a session, so it is clear when values get saved
  if (!cal_require_session()) { return; }
  if (calibration_running) {
    dl_notify("Calibration already running - ignoring request");
    return;
  }

  // Two targets per quantity, sensor 0 then sensor 1, side by side.
  auto targets = std::make_shared<std::vector<DlCalTarget>>();
  for (const String& gas : gas_list) {
    if (!(dl_qty(gas).modes & DL_CAL_DIFF) || dl_sensor_count(gas) < 2) continue;
    targets->push_back({gas, 0});
    targets->push_back({gas, 1});
  }
  if (targets->empty()) { dl_notify("No quantity with two sensors to compare"); return; }
  calibration_running = true;
  auto reading = std::make_shared<int>(0);
  const char* point = (dif_cal_type == "ref") ? "low" : "high";
  const int readings = (int)cal_avg_s;

    h4.nTimesRandom(
        readings, 1000, 1100,
        [targets, reading, readings]() {
            (*reading)++;
            for (DlCalTarget& t : *targets) {
              float v = measure_gas(t.gas, t.sensor);
              dl_at_sample(t.gas, t.sensor, *reading, readings, v);
              if (!isnan(v)) { t.sum += v; t.n++; }
            }
        },
        [targets, dif_cal_type, point, readings]() {
            const unsigned long ts = calibration_time_s(); // single timestamp
            int accepted = 0, rejected = 0;
            int last_code = 0;
            float last0 = NAN, last1 = NAN;
            for (size_t i = 0; i + 1 < targets->size(); i += 2) {
                const DlCalTarget& t0 = (*targets)[i];
                const DlCalTarget& t1 = (*targets)[i + 1];
                float avg0 = dl_cal_mean(t0, readings);
                float avg1 = dl_cal_mean(t1, readings);
                int code = (isnan(avg0) || isnan(avg1)) ? 9
                         : cal.set_differential_coeff(dif_cal_type, t0.gas, avg0, avg1, ts,
                                                      dl_qty(t0.gas).diff_min);
                dl_at_step("diff", t0.gas, 0, point, NAN, avg0, code, false, readings);
                dl_at_step("diff", t0.gas, 1, point, NAN, avg1, code, false, readings);
                Serial.printf("%s diff %s: %s, sensor 0 avg %.4f, sensor 1 avg %.4f %s\n",
                              t0.gas.c_str(), point, code ? cal_error_text(code) : "accepted",
                              avg0, avg1, dl_qty(t0.gas).unit);
                if (code == 0) accepted++; else rejected++;
                last_code = code; last0 = avg0; last1 = avg1;
            }

            // Values are only written to flash when the session is closed
            calibration_running = false;
            cal_session_touch();

            // LAST, so it survives in the toast slot - see absolute_calibration().
            if (targets->size() == 2) {
              const String& gas = targets->front().gas;
              if (last_code)
                dl_notify("%s diff %s: REJECTED (%s)", gas.c_str(), point, cal_error_text(last_code));
              else
                dl_notify("%s diff %s: ACCEPTED s0 %.4g s1 %.4g", gas.c_str(), point, last0, last1);
            } else {
              dl_notify("diff %s, all quantities: %d accepted, %d rejected", point, accepted, rejected);
            }
        },
        0, false
    );
}

/*
void onRTC(){
  Serial.println("Clock valid!");
  ClockValid = true;
  Serial.printf("\nReceived NTP time: %s (UTC)\n\n", CSTR(h4tk.strfDateTime( "%a %Y-%m-%d %H:%M:%S", h4tk.clockEPOCHLocal()) ));
}
*/

