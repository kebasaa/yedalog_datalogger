/*
  Calibration routines for sensors. 
*/

#include "Calibration.h"

// Calibration must survive with no SD card in the slot, so it stores its values
// on the internal filesystem, not through lib/MicroSD.
#include <FS.h>
#include <LittleFS.h>
#define CAL_FS LittleFS
#include "h4_wrapper.h"
#include <cmath>
#include <algorithm>
#include "Utils.h"

// Per-lookup trace, compiled out unless CAL_VERBOSE (see Calibration.h).
#if CAL_VERBOSE
#define CAL_TRACE(g, s, msg) do { Serial.print(g); Serial.print(" sensor "); \
                                  Serial.print(s); Serial.print(": "); Serial.println(msg); } while (0)
#else
#define CAL_TRACE(g, s, msg) do {} while (0)
#endif

// "time" itself, or the name of a stored date
static bool cal_is_time(const char* name){ return name[0] == 't'; }
static bool cal_is_time(const String& name){ return cal_is_time(name.c_str()); }
static bool cal_is_time(const std::string& name){ return cal_is_time(name.c_str()); }

// About seven significant digits, via %.*f rather than %g: %f is what the rest
// of this firmware already relies on, on both cores. "nan" for NaN.
static const char* cal_fmt(float v, char* buf, size_t n){
  if(std::isnan(v)){ snprintf(buf, n, "nan"); return buf; }
  float a = std::fabs(v);
  int dp = 6;
  if(a >= 1.0f){ dp = 6 - (int)std::floor(std::log10(a)); }
  if(dp < 0) dp = 0;
  if(dp > 9) dp = 9;
  snprintf(buf, n, "%.*f", dp, v);
  return buf;
}

Cal::Cal(){
  for(size_t g = 0; g < MAX_QUANTITIES; g++){
    for(size_t s = 0; s < MAX_SENSORS; s++) _zero_time[g][s] = NO_CAL_TIME;
    _diff_low_time[g] = NO_CAL_TIME;
  }
}

int Cal::_qidx(const String& gas) const {
  for(size_t i = 0; i < _quantities.size(); i++) if(_quantities[i] == gas) return (int)i;
  return -1;
}

/*
bool Cal::is_near_zero(float x, float eps){
    return std::fabs(x) <= eps;
}*/

// ---------------------------------------------------------------------------
//  Calibration sessions
//
//  H4 rewrites its whole persistent-globals file every time a stored variable
//  changes, so calibrating one value at a time meant one full flash write per
//  value. A session collects the changes in RAM and writes them once.
// ---------------------------------------------------------------------------

// How a value is turned into stored text and back again (defined further down)
static std::string encode_cal_value(float val);
static float decode_cal_value(const std::string& stored);

// ---------------------------------------------------------------------------
//  Where calibration values live
//
//  In the fixed _values array, and on LittleFS in /cal.dat. NOT in H4's
//  persistent-globals map, which is where they used to be: each entry there cost
//  roughly 120 bytes (an unordered_map node, plus the name stored twice because
//  h4proxy keeps its own copy of the key, plus two heap buffers whenever the name
//  passed the 15-character small-string limit). Sixty of those is about 7 KB, and
//  this board has around 10 KB of heap free with the access point running - so a
//  fully calibrated logger could not serve its own dashboard.
//
//  File format, one entry per line, then a checksum line:
//
//      sen_co2_0_zero=398.000000
//      ref_co2_0_zero=400.000000
//      crc=A31F
//
//  Name-keyed rather than positional on purpose. A positional record would
//  silently shift every value into the wrong slot the day someone adds a
//  quantity or changes the sensor count; here an unrecognised name is ignored
//  and a missing one simply stays NaN.
//
//  Only values that are actually set are written. "Absent" and "nan" mean the
//  same thing to read_var(), so there is nothing to gain by storing placeholders
//  - which is exactly the mistake the globals map version made.
// ---------------------------------------------------------------------------
#define CAL_FILE      "/cal.dat"
#define CAL_FILE_NEW  "/cal.new"

// CRC-16/CCITT, fed incrementally so the file can be checked while it streams
// rather than held in memory. MicroSD has its own copy, but it is private and
// whole-buffer, and calibration has to work with no SD card in the slot.
static uint16_t cal_crc16(uint16_t crc, const char* data, size_t len){
  for(size_t i = 0; i < len; i++){
    crc ^= (uint16_t)((uint8_t)data[i]) << 8;
    for(uint8_t b = 0; b < 8; b++){
      crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

// Map a stored name onto an array index. Names are built everywhere as
// "<dataType>_<gas>_<sensor>_<calType>" and no quantity contains an underscore,
// so exactly four parts is both necessary and sufficient.
int Cal::_slot(const std::string& name) const {
  if(!_storage_ready){ return -1; }
  size_t p1 = name.find('_');
  if(p1 == std::string::npos){ return -1; }
  size_t p3 = name.rfind('_');
  size_t p2 = name.rfind('_', p3 ? p3 - 1 : 0);
  if(p3 == std::string::npos || p2 == std::string::npos || p2 <= p1){ return -1; }

  std::string dataType = name.substr(0, p1);
  std::string gas      = name.substr(p1 + 1, p2 - p1 - 1);
  std::string sensor   = name.substr(p2 + 1, p3 - p2 - 1);
  std::string calType  = name.substr(p3 + 1);

  int d = -1;
  for(size_t i = 0; i < _dataTypes.size(); i++) if(_dataTypes[i] == dataType.c_str()) d = (int)i;
  int c = -1;
  for(size_t i = 0; i < calTypes.size(); i++) if(calTypes[i] == calType.c_str()) c = (int)i;
  int g = -1;
  for(size_t i = 0; i < _quantities.size(); i++) if(_quantities[i] == gas.c_str()) g = (int)i;
  if(d < 0 || c < 0 || g < 0){ return -1; }

  if(sensor.empty()){ return -1; }
  for(char ch : sensor) if(ch < '0' || ch > '9'){ return -1; }
  int s = atoi(sensor.c_str());
  if(s < 0 || s >= _numSensors){ return -1; }

  return (((d * (int)_quantities.size() + g) * _numSensors) + s) * (int)calTypes.size() + c;
}

bool Cal::_slot_name(size_t idx, std::string& out) const {
  if(!_storage_ready){ return false; }
  size_t nC = calTypes.size(), nS = (size_t)_numSensors, nQ = _quantities.size();
  if(nC == 0 || nS == 0 || nQ == 0){ return false; }
  size_t c = idx % nC;            idx /= nC;
  size_t s = idx % nS;            idx /= nS;
  size_t g = idx % nQ;            idx /= nQ;
  size_t d = idx;
  if(d >= _dataTypes.size()){ return false; }
  out  = std::string(_dataTypes[d].c_str()) + "_" + std::string(_quantities[g].c_str());
  out += "_" + std::string(String((int)s).c_str()) + "_" + std::string(calTypes[c].c_str());
  return true;
}

// Checks a file's checksum line by line, without holding the file in memory.
struct CalChecksum {
  uint16_t crc = 0xFFFF;
  bool     seen = false;          // the crc= line was reached
  bool     ok   = false;
  // True for a line of content, false for the checksum line and anything after.
  bool feed(const char* line){
    if(seen || !line[0]){ return false; }
    if(strncmp(line, "crc=", 4) == 0){
      // Everything before this line is what the checksum covers.
      seen = true;
      ok   = ((uint16_t)strtoul(line + 4, nullptr, 16) == crc);
      return false;
    }
    // Feed the line to the checksum exactly as it was written, newline included.
    crc = cal_crc16(crc, line, strlen(line));
    crc = cal_crc16(crc, "\n", 1);
    return true;
  }
};

bool Cal::_load_file(const char* path){
  fs::File f = CAL_FS.open(path, "r");
  if(!f){ return false; }
  bool ok = _read_values([&f](const std::function<void(const char*)>& line){
    while(f.available()){
      String raw = f.readStringUntil('\n');
      raw.trim();
      line(raw.c_str());
    }
    return true;
  }, path);
  f.close();
  return ok;
}

bool Cal::_read_values(const LineSource& source, const char* what){
  float staged[CAL_SLOTS];
  for(size_t i = 0; i < CAL_SLOTS; i++){ staged[i] = float(NAN); }

  CalChecksum sum;
  bool read = source([&](const char* text){
    if(!sum.feed(text)){ return; }
    std::string line = std::string(text);
    size_t eq = line.find('=');
    if(eq == std::string::npos){ return; }
    int idx = _slot(line.substr(0, eq));
    if(idx < 0){ return; }                         // not a name this build knows
    staged[idx] = decode_cal_value(line.substr(eq + 1));
  });
  if(!read){ return false; }

  if(!sum.ok){
    Serial.print(F("Calibration: ")); Serial.print(what);
    Serial.println(sum.seen ? F(" failed its checksum") : F(" has no checksum"));
    return false;
  }
  // Only now does anything reach the live array, so a rejected file cannot leave
  // half its contents behind.
  for(size_t i = 0; i < CAL_SLOTS; i++){ _values[i] = staged[i]; }
  return true;
}

uint16_t Cal::_emit(Print* out) const {
  uint16_t crc = 0xFFFF;
  for(size_t i = 0; i < CAL_SLOTS; i++){
    if(std::isnan(_values[i])){ continue; }        // absent == not calibrated
    std::string name;
    if(!_slot_name(i, name)){ continue; }
    std::string line = name + "=" + encode_cal_value(_values[i]);
    crc = cal_crc16(crc, line.c_str(), line.size());
    crc = cal_crc16(crc, "\n", 1);
    if(out){ out->print(line.c_str()); out->print("\n"); }
  }
  if(out){
    char tail[16];
    snprintf(tail, sizeof(tail), "crc=%04X\n", crc);
    out->print(tail);
  }
  return crc;
}

bool Cal::_write_file(const char* path){
  fs::File f = CAL_FS.open(path, "w");
  if(!f){ return false; }
  _emit(&f);
  f.close();
  return true;
}

bool Cal::matches(const LineSource& source) const {
  CalChecksum sum;
  if(!_storage_ready || !source([&sum](const char* line){ sum.feed(line); })){ return false; }
  return sum.ok && sum.crc == _emit(nullptr);
}

bool Cal::restore(const LineSource& source){
  if(!_storage_ready || !_read_values(source, "the copy")){ return false; }
  _persist_values();
  _has_saved = true;
  return true;
}

// Write staged, never in place: a power cut during the write must leave either
// the previous values or the new ones, never half of each. The new file is
// written, read back and checksum-verified, and only then replaces the old one.
// noinline: its snapshot must be off the stack again before the second copy is
// written, which needs the SD library's share of a 4 KB stack on the ESP8266.
__attribute__((noinline)) bool Cal::_persist_internal(){
  if(!_storage_ready){ return false; }
  if(!_write_file(CAL_FILE_NEW)){
    Serial.println(F("Calibration: could not write " CAL_FILE_NEW));
    return false;
  }
  // Verify what actually landed on flash, not what we believe we wrote.
  float snapshot[CAL_SLOTS];
  for(size_t i = 0; i < CAL_SLOTS; i++){ snapshot[i] = _values[i]; }
  if(!_load_file(CAL_FILE_NEW)){
    for(size_t i = 0; i < CAL_SLOTS; i++){ _values[i] = snapshot[i]; }
    Serial.println(F("Calibration: " CAL_FILE_NEW " did not verify, keeping the old file"));
    return false;
  }
  CAL_FS.remove(CAL_FILE);
  if(!CAL_FS.rename(CAL_FILE_NEW, CAL_FILE)){
    Serial.println(F("Calibration: could not rename " CAL_FILE_NEW));
  }
  return true;                   // even unrenamed, /cal.new is read at boot
}

bool Cal::_persist_values(){
  if(!_persist_internal()){ return false; }
  _has_saved = true;
  if(_on_saved){ _on_saved(); }
  return true;
}

// Pull values written by an older firmware out of H4's globals, then delete them
// from there so the heap they were costing is actually released.
size_t Cal::_migrate_from_globals(){
  size_t moved = 0;
  for(size_t i = 0; i < CAL_SLOTS; i++){
    std::string name;
    if(!_slot_name(i, name)){ continue; }
    if(!h4_gvExists(name)){ continue; }
    float v = decode_cal_value(h4_gvGetString(name));
    if(!std::isnan(v)){ _values[i] = v; moved++; }
    h4_gvSetSave(name, false);      // batch: one flash write at the end, not 60
    h4_gvErase(name);
  }
  if(moved){ _persist_values(); }
  h4_gvPersist();
  return moved;
}

void Cal::storage_begin(const std::vector<String>& quantities, int numSensors){
  _quantities = quantities;
  _numSensors = numSensors;
  if(_quantities.size() > MAX_QUANTITIES || (size_t)numSensors > MAX_SENSORS){
    Serial.println(F("Calibration: too many quantities or sensors for the value store"));
    _storage_ready = false;
    return;
  }
  for(size_t i = 0; i < CAL_SLOTS; i++){ _values[i] = float(NAN); }
  _storage_ready = true;

  // /cal.dat first; /cal.new is what survives a power cut between writing the
  // replacement and renaming it into place.
  if(_load_file(CAL_FILE)){ _has_saved = true; return; }
  if(_load_file(CAL_FILE_NEW)){
    Serial.println(F("Calibration: recovered from " CAL_FILE_NEW " after an interrupted write"));
    _persist_values();
    return;
  }
  size_t moved = _migrate_from_globals();
  if(moved){
    Serial.print(F("Calibration: migrated ")); Serial.print(moved);
    Serial.println(F(" value(s) out of the globals store"));
  }
}

bool Cal::session_open(void) const {
  return _session;
}


// The dates come with the values they belong to, so they are not counted
size_t Cal::pending_count(void) const {
  size_t n = 0;
  for(auto& entry : _pending){ if(!cal_is_time(entry.first)) n++; }
  return n;
}

void Cal::open_session(void){
  if(_session){ return; }
  _pending.clear();
  _session = true;
}

bool Cal::commit_session(void){
  if(!_session){ return true; }
  // Fold the session into the live array, then write the file exactly once.
  // Values that already match are skipped, so a session that changed nothing in
  // the end costs no write at all.
  //
  // Note what this does NOT do: it never reads the file back and merges. The
  // array was loaded complete at boot and has been the single source of truth
  // since, so a partial calibration rewrites every other value exactly as it
  // already was. There is no read-modify-write for a power cut to catch halfway.
  std::vector<std::pair<int, float>> before;      // to undo a write that failed
  size_t changed = 0;                             // without the dates
  for(auto& entry : _pending){
    int idx = _slot(entry.first);
    if(idx < 0){ continue; }
    bool same = (std::isnan(_values[idx]) && std::isnan(entry.second)) ||
                (_values[idx] == entry.second);
    if(same){ continue; }
    before.push_back({idx, _values[idx]});
    if(!cal_is_time(entry.first)){ changed++; }
    _values[idx] = entry.second;
  }
  if(!before.empty() && !_persist_values()){
    for(auto& p : before){ _values[p.first] = p.second; }
    return false;
  }
  _pending.clear();
  _session = false;

  if(!before.empty()){
    Serial.print("Calibration: saved "); Serial.print(changed); Serial.println(" value(s)");
  }
  return true;
}

void Cal::discard_session(void){
  if(!_session){ return; }
  size_t dropped = pending_count();
  _pending.clear();
  _session = false;
  Serial.print("Calibration session discarded, "); Serial.print(dropped); Serial.println(" change(s) thrown away");
}

// ---------------------------------------------------------------------------
//  Value encoding
//
//  Values are stored as plain decimal numbers, with "nan" for "not calibrated".
//  Older firmware stored them as the value multiplied by 100000 in a 32-bit
//  integer, which could not represent anything above 21474 (air pressure in Pa,
//  for example). decode_cal_value() still understands that older format, so
//  calibrations survive a firmware update; the next write converts them.
// ---------------------------------------------------------------------------

static std::string encode_cal_value(float val){
  if(isnan(val)){ return std::string("nan"); }
  return std::string(String(val, 6).c_str());
}

static float decode_cal_value(const std::string& stored){
  if(stored.empty()){ return float(NAN); }
  // A number with no decimal point, exponent, "nan" or "inf" in it was written
  // by the older firmware, so undo its multiplication by 100000.
  if(stored.find_first_of(".eEnNiI") == std::string::npos){
    long legacy = strtol(stored.c_str(), nullptr, 10);
    if(legacy == -9999){ return float(NAN); }  // the old "not calibrated" marker
    return (float)(legacy / 100000.0);
  }
  const char* first = stored.c_str();
  char* last = nullptr;
  float val = strtof(first, &last);
  if((last == first) || isnan(val)){ return float(NAN); }
  return val;
}

// Create all calibration variables in persistent storage
// ---------------------------------------------------------------------------
//  purge_placeholder_calibrations() used to live here.
//
//  It is gone rather than stubbed. Nothing seeds placeholders any more, and
//  _write_file() only ever writes slots holding a real measurement, so there is
//  nothing left to purge. Clearing out what an older firmware left in H4's
//  globals is now storage_begin()'s job, and it happens once.
// ---------------------------------------------------------------------------

void Cal::show_all_calibrations(std::vector<String> quantities, int numSensors) {
  for (auto& dataType : _dataTypes) {
    if(cal_is_time(dataType)){ continue; }       // the dates: show_cal prints them readably
    for (auto& gas : quantities) {
      for (int sensor = 0; sensor < numSensors; sensor++) {
        for (auto& calType : calTypes) {
          // In the case of differential calibration, dataType == "ref" is low values and "sen" is high values
          String var_name = dataType + "_" + gas + "_" + String(sensor) + "_" + calType;  // E.g., ref_h2o_1_zero
          // Full precision, not Serial.print(float): that rounds to 2 decimals,
          // which loses real information for a gain near 1.
          char num[24];
          Serial.printf("  - %s: %s\n", var_name.c_str(), cal_fmt(read_var(var_name), num, sizeof(num)));
        }
      }
    }
  }
}

// Reset all calibration variables in persistent storage.
// Deletes them rather than storing "nan": to every reader the two are identical
// (read_var() returns NaN either way), but writing them back would re-create the
// placeholders this firmware deliberately does not keep.
bool Cal::reset_all_calibrations(std::vector<String> quantities, int numSensors){
  size_t erased = 0;
  std::vector<float> before(_values, _values + CAL_SLOTS);   // to undo a write that failed
  for (auto& dataType : _dataTypes) {
    for (auto& gas : quantities) {
      for (int sensor = 0; sensor < numSensors; sensor++) {
        for (auto& calType : calTypes) {
          // In the case of differential calibration, dataType == "ref" is low values and "sen" is high values
          String var_name = dataType + "_" + gas + "_" + String(sensor) + "_" + calType;  // E.g., ref_h2o_1_zero
          std::string name = std::string(var_name.c_str());
          if(std::isnan(read_var(var_name)) && (_pending.find(name) == _pending.end())){ continue; }
          erase_var(name);
          if(!cal_is_time(dataType)){ erased++; }
        }
      }
    }
  }
  // erase_var() deliberately does not write, so the whole sweep costs one write.
  if(erased && !_persist_values()){
    std::copy(before.begin(), before.end(), _values);
    return false;
  }
  Serial.print("Reset "); Serial.print(erased); Serial.println(" calibration value(s)");
  return true;
}

int Cal::set_calibration_coeff(String calType, String currentGas, int currentSensor, float ref, float measured, unsigned long now_s){
  int g = _qidx(currentGas);
  if(g < 0 || currentSensor < 0 || currentSensor >= (int)MAX_SENSORS){ return(8); } // Error 8: no such quantity/sensor
  unsigned long& zero_time = _zero_time[g][currentSensor];

  if(calType == "zero"){
    zero_time = now_s;
  } else if(calType == "span"){
    // Any stored zero will do, however old: it may be from before the last power
    // cut, which forgets when it was done but not its values. YedaCalibrator asks
    // before it uses an old one.
    if(std::isnan(read_calibration_var("ref", "zero", currentGas, currentSensor)) ||
       std::isnan(read_calibration_var("sen", "zero", currentGas, currentSensor))){
      Serial.println("No zero stored for this sensor. Do the zero first");
      return(7); // Error 7: no zero calibration to compare against
    }
    // Only right after a zero is there a wait, for the gas to be changed. Monotonic
    // seconds, so a plain difference, and no dependence on a GPS fix.
    if(zero_time == NO_CAL_TIME){
      Serial.println("Using the stored zero, done before the last start");
    } else {
      unsigned long secs_since_zero_cal = now_s - zero_time;
      Serial.print("Secs since zero cal: "); Serial.println(secs_since_zero_cal);
      if(secs_since_zero_cal < 10){
        Serial.println("<10s since zero calibration. Are you sure the span gas is stable?");
        return(2); // Error 2: Too little time since zero calibration
      }
    }
  }
  set_calibration_point(calType, currentGas, currentSensor, ref, measured);
  return(0);
}

static const uint32_t CAL_TIME_BASE = 1577836800UL;   // 2020-01-01 00:00 UTC

String Cal::_time_name(const String& gas, int sensor, const String& calType){
  return "time_" + gas + "_" + String(sensor) + "_" + calType;
}

void Cal::_stamp(const String& gas, int sensor, const String& calType){
  uint32_t now = _clock ? _clock() : 0;
  String name = _time_name(gas, sensor, calType);
  if(now > CAL_TIME_BASE){ update_var(name, float((now - CAL_TIME_BASE) / 60)); return; }
  Serial.println(F("No clock set: this point is stored without a date and counts as old"));
  if(!std::isnan(read_var(name))){ update_var(name, float(NAN)); }
}

float Cal::_when(const String& gas, int sensor, const String& calType){
  float m = read_var(_time_name(gas, sensor, calType));
  return std::isnan(m) ? 0.0f : m;
}

uint32_t Cal::point_time(const String& gas, int sensor, const String& calType){
  float m = _when(gas, sensor, calType);
  return m > 0.0f ? CAL_TIME_BASE + (uint32_t)m * 60UL : 0;
}

bool Cal::put_value(String name, float val){
  if(_slot(std::string(name.c_str())) < 0){ return(false); }
  update_var(name, val);
  if(!cal_is_time(name)){
    // The date belonged to the value that was there before. A known name, so it
    // reads ref_<quantity>_<sensor>_<zero|span|diff>, each type 4 letters.
    int s = name.length() - 6;                            // the sensor digit
    String type = name.substring(s + 2);
    int which = (type == "diff") ? (name[0] == 'r' ? 0 : 1) : name[s] - '0';
    String date = _time_name(name.substring(4, s - 1), which, type);
    if(!std::isnan(read_var(date))){ update_var(date, float(NAN)); }
  }
  return(true);
}

void Cal::set_calibration_point(String calType, String currentGas, int currentSensor, float ref, float measured){
  String var_reference = "ref_" + currentGas + "_" + String(currentSensor) + "_" + calType; // Actual real value
  String var_measured =  "sen_" + currentGas + "_" + String(currentSensor) + "_" + calType; // Sensor measurement for it
  char a[24], b[24];
  Serial.printf("    %s = %s, %s = %s\n", var_reference.c_str(), cal_fmt(ref, a, sizeof(a)),
                var_measured.c_str(), cal_fmt(measured, b, sizeof(b)));
  update_var(var_reference, ref);
  update_var(var_measured, measured);
  _stamp(currentGas, currentSensor, calType);
}

float Cal::read_calibration_var(String dataType, String calType, String currentGas, int currentSensor){
  // Read only sensor measurement values from persistent storage. We assume that reference values are known
  // dataType is either "sen" or "ref"
  if((dataType != "sen") && (dataType != "ref")){
    return(float(NAN));
  }
  // calType is either "zero" or "span"
  if((calType != "zero") && (calType != "span")){
    return(float(NAN));
  }
  if((currentGas == "All") || (currentSensor == -9999)){
    return(float(NAN));
  }
  // No tracing here. This is called dozens of times per /api/cal request, and on
  // an ESP8266 every Serial.print blocks the cooperative H4 loop until the UART
  // has drained - at 115200 baud, during exactly the window a page transfer may
  // be in flight. E.g., sen_h2o_1_zero
  return(read_var(dataType + "_" + currentGas + "_" + String(currentSensor) + "_" + calType));
}

// ---------------------------------------------------------------------------
//  From stored points to gain and offset
//
//  Per quantity, per sensor:
//  1. A sensor with its own zero AND span uses them (flag 2). Complete own
//     points always win.
//  2. Otherwise, if differential points exist, the sensor is worked out from
//     the other one through them. That other sensor - the anchor - uses its own
//     best calibration: zero and span, else its one point as an offset, else
//     raw. The anchor is the sensor with more own points; on a tie, sensor 0.
//     The diff maps either way, so sensor 0 can follow a fully calibrated
//     sensor 1. Flags: 6 through the low and high diff points (a line onto
//     the anchor), 5 through one diff point (an offset onto the anchor).
//  3. Otherwise one own point gives an offset (flag 1), and none leaves the
//     sensor raw (0). The anchor's own flag, in its own column, says how it is
//
//  Both sensors then read the same wherever the diff points were taken.
//  Nothing derived is stored: it is worked out on every lookup, so it follows
//  the stored points as they change. Earlier firmware wrote derived points
//  into storage every minute, where they looked measured and stopped following.
// ---------------------------------------------------------------------------

// A sensor's own zero/span points. rank: 2 both (a line), 1 one of them (an
// offset), 0 none.
Cal::OwnCal Cal::_own(const String& gas, int sensor){
  OwnCal o;
  o.gain = 1.0f; o.offset = 0.0f; o.rank = 0; o.when = 0.0f;
  String p = "_" + gas + "_" + String(sensor) + "_";
  float rz = read_var("ref" + p + "zero"), sz = read_var("sen" + p + "zero");
  float rs = read_var("ref" + p + "span"), ss = read_var("sen" + p + "span");
  bool zero = !std::isnan(rz) && !std::isnan(sz);
  bool span = !std::isnan(rs) && !std::isnan(ss);
  if(zero && span && !Utils::is_near_zero(ss - sz)){
    o.gain = (rs - rz) / (ss - sz);
    o.offset = rz - o.gain * sz;
    o.rank = 2;
  } else if(zero){
    o.offset = rz - sz; o.rank = 1;
  } else if(span){
    o.offset = rs - ss; o.rank = 1;
  }
  // As new as its newest point
  if(zero){ o.when = _when(gas, sensor, "zero"); }
  if(span){ o.when = std::max(o.when, _when(gas, sensor, "span")); }
  return o;
}

// Maps sensor `other`'s raw value onto sensor `anchor`'s raw scale:
// anchor_raw = gd * other_raw + od. Returns how many diff pairs that rests on:
// 2 (low and high: a line), 1 (one of them: an offset) or 0 (none stored).
// ref_<q>_<s>_diff holds sensor s at the low point, sen_<q>_<s>_diff at the high.
int Cal::_diff_map(const String& gas, int anchor, int other, float& gd, float& od){
  float a_low  = read_var("ref_" + gas + "_" + String(anchor) + "_diff");
  float o_low  = read_var("ref_" + gas + "_" + String(other)  + "_diff");
  float a_high = read_var("sen_" + gas + "_" + String(anchor) + "_diff");
  float o_high = read_var("sen_" + gas + "_" + String(other)  + "_diff");
  bool low  = !std::isnan(a_low)  && !std::isnan(o_low);
  bool high = !std::isnan(a_high) && !std::isnan(o_high);
  gd = 1.0f; od = 0.0f;
  if(low && high && !Utils::is_near_zero(o_high - o_low) && !Utils::is_near_zero(a_high - a_low)){
    gd = (a_high - a_low) / (o_high - o_low);
    od = a_low - gd * o_low;
    return 2;
  }
  if(low){  od = a_low - o_low;   return 1; }
  if(high){ od = a_high - o_high; return 1; }
  return 0;
}

Cal::CalibrationCoeffs Cal::get_calibration_coefficients(String currentGas, int currentSensor){
  CalibrationCoeffs coeffs;
  coeffs.gain = 1.0f; coeffs.offset = 0.0f; coeffs.flag = 0;   // raw
  if(currentSensor < 0 || currentSensor >= (int)MAX_SENSORS){ return coeffs; }

  OwnCal own = _own(currentGas, currentSensor);
  if(_numSensors >= 2){
    int otherSensor = (currentSensor == 0) ? 1 : 0;
    OwnCal other = _own(currentGas, otherSensor);
    // The anchor keeps its own calibration; the other follows it. It is the
    // sensor with more own points, else the one calibrated last, else sensor 0.
    bool is_anchor = (own.rank != other.rank) ? own.rank > other.rank
                   : (own.when != other.when) ? own.when > other.when
                   : currentSensor == 0;
    float gd, od;
    int pairs = is_anchor ? 0 : _diff_map(currentGas, otherSensor, currentSensor, gd, od);
    // An own zero and span is given up only for a differential that is newer
    if(pairs && own.rank == 2 &&
       std::max(_when(currentGas, 0, "diff"), _when(currentGas, 1, "diff")) <= own.when){ pairs = 0; }
    if(pairs){
      // other_cal(anchor_raw) with anchor_raw = gd * raw + od
      coeffs.gain   = other.gain * gd;
      coeffs.offset = other.gain * od + other.offset;
      coeffs.flag   = CAL_VIA_OTHER | ((pairs == 2) ? CAL_TWO_POINT : CAL_ONE_POINT);
      CAL_TRACE(currentGas, currentSensor, "from the other sensor through the diff (flag 5 or 6)");
      return coeffs;
    }
  }

  if(own.rank == 2){
    coeffs.gain = own.gain; coeffs.offset = own.offset; coeffs.flag = CAL_TWO_POINT;
    CAL_TRACE(currentGas, currentSensor, "own zero and span (flag 2)");
  } else if(own.rank == 1){
    coeffs.offset = own.offset; coeffs.flag = CAL_ONE_POINT;
    CAL_TRACE(currentGas, currentSensor, "own single point (flag 1)");
  }
  // Otherwise raw, deliberately silent: "no calibration yet" is the normal
  // state, and /api/cal walks every quantity and sensor on each request.
  return coeffs;
}

Cal::CalibrationResult Cal::calibrate_linear(String currentGas, int currentSensor, float currentMeasurement){
  CalibrationCoeffs coeffs = get_calibration_coefficients(currentGas, currentSensor);
  CalibrationResult res; // To store the results

  // Apply calibration
  res.flag = coeffs.flag; // Indicate the type of calibration done
  res.calibratedValue = coeffs.gain * currentMeasurement + coeffs.offset;

  return(res);
}

// Read persistently stored variable
float Cal::read_var(String var_type){
  std::string name = std::string(var_type.c_str());
  // Values changed during an open session are still in RAM
  std::map<std::string, float>::const_iterator pending = _pending.find(name);
  if(pending != _pending.end()){
    return(pending->second);
  }
  // An unset slot and a slot holding nan are the same thing, and so is a name
  // this build has no slot for at all: all three read back as NaN, by the same
  // path, so a caller can never get a stale or wrong number out of one.
  int idx = _slot(name);
  if(idx < 0){ return(float(NAN)); }
  return(_values[idx]);
}

// Store one value. "save" controls whether the file is rewritten now; callers
// working through a set pass false and write once at the end.
void Cal::write_var(const std::string& name, float val, bool save){
  int idx = _slot(name);
  if(idx < 0){ return; }
  _values[idx] = val;
  if(save){ _persist_values(); }
}

void Cal::create_var(String var_type, float val){
  std::string name = std::string(var_type.c_str());
  // Only fill a slot that is genuinely empty - this check is what stops an
  // existing calibration being overwritten.
  if(!std::isnan(read_var(var_type)) || (_pending.find(name) != _pending.end())){
    return;
  }
  if(_session){
    _pending[name] = val;
  } else {
    write_var(name, val, true);
  }
}

void Cal::update_var(String var_type, float val){
  std::string name = std::string(var_type.c_str());
  if(_session){
    // Kept in RAM until the session is committed, so this costs no flash write
    _pending[name] = val;
    return;
  }
  write_var(name, val, true);
}

// Clear one calibration value, in RAM and in any open session. Deliberately does
// NOT write the file - callers erasing a set write once at the end.
void Cal::erase_var(const std::string& name){
  _pending.erase(name);
  int idx = _slot(name);
  if(idx < 0){ return; }
  _values[idx] = float(NAN);
}

// Cycles through all calibration variables and adds their names into a single string
String Cal::get_all_cal_header(std::vector<String> quantities, int numSensors){
  String cal_header = "";
  for (auto& gas : quantities) {
    for (int sensor = 0; sensor < numSensors; sensor++) {
      for (auto& dataType : _dataTypes) {
        if(cal_is_time(dataType)){ continue; }   // the columns of the log stay as they were
        for (auto& calType : calTypes) {
          cal_header += dataType + "_" + gas + "_" + String(sensor) + "_" + calType + ",";
        }
      }
      // Adds the coefficients (slope/gain & intercept/offset)
      cal_header += gas + "_" + String(sensor) + "_gain,";
      cal_header += gas + "_" + String(sensor) + "_offset,";
      cal_header += gas + "_" + String(sensor) + "_flag,";
    }
  }
  return(cal_header);
}

// Cycles through all calibration variables and adds their values into a single string
String Cal::get_all_cal_data(std::vector<String> quantities, int numSensors){
  String cal_data = "";
  CalibrationCoeffs coeffs;
  for (auto& gas : quantities) {
    for (int sensor = 0; sensor < numSensors; sensor++) {
      for (auto& dataType : _dataTypes) {
        if(cal_is_time(dataType)){ continue; }   // the columns of the log stay as they were
        for (auto& calType : calTypes) {
          cal_data += String(read_var(dataType + "_" + gas + "_" + String(sensor) + "_" + calType), 6) + ",";
        }
      }
      // Adds the coefficients (slope/gain & intercept/offset)
      // Full precision: String(float) rounds to 2 decimals, which turned a gain
      // of 1.00437 into "1.00" in the one record of the calibration on the card.
      coeffs = get_calibration_coefficients(gas, sensor);
      char num[24];
      cal_data += String(cal_fmt(coeffs.gain, num, sizeof(num))) + ",";
      cal_data += String(cal_fmt(coeffs.offset, num, sizeof(num))) + ",";
      cal_data += String(coeffs.flag) + ",";
    }
  }
  return(cal_data);
}

// dataType is "ref" or "sen", where "ref" is the low value and "sen" is high value
int Cal::set_differential_coeff(String dataType, String currentGas,
                                float sen0_measurement, float sen1_measurement,
                                unsigned long now_s, float min_separation){
  int g = _qidx(currentGas);
  if(g < 0){ return(8); } // Error 8: no such quantity
  unsigned long& low_time = _diff_low_time[g];
  // Save the variable to persistent storage
  String var_sen0 = dataType + "_" + currentGas + "_0_diff"; // Sensor 1 value, e.g. ref_co2_1_diff
  String var_sen1 = dataType + "_" + currentGas + "_1_diff"; // Sensor 2 value

  if(dataType == "sen"){
    // Any stored low point will do, however old, as for a zero and its span
    float var_sen0_low = read_var("ref_" + currentGas + "_0_diff");
    float var_sen1_low = read_var("ref_" + currentGas + "_1_diff");
    if(std::isnan(var_sen0_low) || std::isnan(var_sen1_low)){
      Serial.println("No low calibration stored. Do the low calibration first");
      return(5); // Error 5 = No "low" calibration to compare against
    }
    if((std::fabs(sen0_measurement - var_sen0_low) < min_separation) ||
       (std::fabs(sen1_measurement - var_sen1_low) < min_separation)){
      Serial.println("High calibration value too similar to the low one. Nothing stored; please repeat");
      return(6); // Error 6 = Not enough difference between high and low values
    }
    // Monotonic, so a plain difference
    if(low_time == NO_CAL_TIME){
      Serial.println("Using the stored low point, done before the last start");
    } else {
      unsigned long time_since_last_cal = now_s - low_time;
      Serial.print("Secs since diff low cal: "); Serial.println(time_since_last_cal);
      if(time_since_last_cal < 10){
        Serial.println("<10s since low calibration. Are you sure the high concentration is stable?");
        return(3); // Error 3 = Too little time since "low" calibration
      }
    }
  }

  update_var(var_sen0, sen0_measurement);
  update_var(var_sen1, sen1_measurement);
  _stamp(currentGas, dataType == "ref" ? 0 : 1, "diff");
  // A new low point starts a new pair: a high point from before it belongs
  // to another low point and would bend the line.
  if(dataType == "ref"){
    low_time = now_s;
    for(int s = 0; s < 2; s++){
      String high = "sen_" + currentGas + "_" + String(s) + "_diff";
      if(!std::isnan(read_var(high))) update_var(high, float(NAN));
    }
    if(_when(currentGas, 1, "diff") > 0.0f) update_var(_time_name(currentGas, 1, "diff"), float(NAN));
  }

  return(0); // No error
}
