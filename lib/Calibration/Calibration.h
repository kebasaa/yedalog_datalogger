/*
  Calculate parameters from sensor readings
*/
#pragma once

//#ifndef Calibrationh_h
//#define Calibrationh_h

#include "Arduino.h"
#include <vector>
#include <string>
#include <map>
#include <functional>

#include "config.h"

// Trace every coefficient lookup to Serial. Off by default: lookups happen on
// every sample, every 2 s for the live readout and for every /api/cal request,
// and one line each buried the console and broke anything parsing it.
#ifndef CAL_VERBOSE
#define CAL_VERBOSE 0
#endif

class Cal {
  public:
    // main Class
    Cal(void);

    // Structures
    // How a value was calibrated: a set of bits, written to the data files and
    // reported as "flag". 0 is raw. Documented in the README's flag table.
    static const int CAL_ONE_POINT = 1;   // an offset, from one point
    static const int CAL_TWO_POINT = 2;   // a line, from two points
    static const int CAL_VIA_OTHER = 4;   // through the other sensor's diff points
    // So: 0 raw, 1 own zero or span, 2 own zero and span, 5 one diff point,
    // 6 diff low and high points.

    struct CalibrationResult {
      float calibratedValue;
      int   flag;
    };

    struct CalibrationCoeffs {
      float offset;
      float gain;
      int   flag;
    };
  
    // ---- Calibration sessions -------------------------------------------
    // While a session is open, calibration values are kept in RAM only and
    // nothing is written to flash. commit_session() writes them all in one go;
    // discard_session() throws them away without writing anything. Everything
    // that reads a calibration value goes through read_var(), so the web UI and
    // the live measurements see the pending values straight away.
    //
    // commit_session() returns false if the values could not be written. The
    // session then stays open with everything in it.
    bool   session_open(void) const;
    void   open_session(void);
    bool   commit_session(void);
    void   discard_session(void);
    size_t pending_count(void) const;

    // ---- Value storage ----------------------------------------------------
    // Bind the store to this logger's quantity list and sensor count, load what
    // was saved, and migrate anything an older firmware left in H4's persistent
    // globals. Call once, after the quantities vector has been filled and before
    // anything reads a calibration.
    //
    // Values live in the fixed array below rather than in H4's globals map. That
    // map cost ~120 bytes per entry and a fully calibrated two-sensor logger has
    // 60 of them - around 7 KB, on a board that has about 10 KB of heap free with
    // the WiFi access point running. The array is 432 bytes and does not grow
    // with how much has been calibrated. See the .cpp for the file format.
    void  storage_begin(const std::vector<String>& quantities, int numSensors);

    // A second copy somewhere else. This class knows nothing about SD cards:
    // src/dl_calbackup.h supplies the reading and writing, in the same format as
    // the internal file, checksum included.
    //
    // A LineSource calls back once per line and returns false if it could not
    // read. has_saved_values() is false when the internal file was missing or
    // damaged at boot - a file that is valid but empty (after cal_reset) counts
    // as saved, so a deliberate reset is not undone from the copy.
    typedef std::function<bool(const std::function<void(const char*)>&)> LineSource;
    bool  has_saved_values(void) const { return _has_saved; }
    void  write_values(Print& out) const { _emit(&out); }
    bool  matches(const LineSource& source) const;   // intact, and the same values
    bool  restore(const LineSource& source);         // load it and save it internally
    void  on_saved(std::function<void()> fn) { _on_saved = fn; }

    // ---- When the points were measured ------------------------------------
    // Every zero, span and differential point is stored with its date, because
    // the newest calibration wins (get_calibration_coefficients). on_clock()
    // supplies the time: epoch seconds, or 0 while there is none, and then the
    // point gets no date and counts as older than any that has one.
    //
    // Stored like the values, as time_<quantity>_<sensor>_<zero|span|diff>, in
    // minutes since 2020: epoch seconds do not fit a float exactly, these do
    // until 2051. A differential point covers both sensors, so there the sensor
    // number says which point: 0 the low one, 1 the high one.
    void     on_clock(std::function<uint32_t()> fn) { _clock = fn; }
    uint32_t point_time(const String& gas, int sensor, const String& calType);   // epoch, 0: no date

    // Functions
    void  show_all_calibrations(std::vector<String> quantities, int numSensors);
    bool  reset_all_calibrations(std::vector<String> quantities, int numSensors);   // false: not written
    void  create_var(String var_type, float val);
    void  update_var(String var_type, float val);
    void  erase_var(const std::string& name);
    float read_var(String var_type);
    // now_s is a MONOTONIC seconds count (seconds since power-on). Only
    // differences between two calls are used, and they are checked per quantity
    // and sensor: a zero on co2 sensor 1 says nothing about a span on sensor 0.
    int   set_calibration_coeff(String calType, String currentGas, int currentSensor, float zero_ref, float zero_measured, unsigned long now_s);
    // Store a reference/measured pair as given, with no timing checks. For values
    // copied from a certificate (the "set" command), not measured here.
    void  set_calibration_point(String calType, String currentGas, int currentSensor, float ref, float measured);
    // Write one stored value by its name (e.g. sen_co2_1_diff), exactly as given;
    // NaN clears it. For restoring a backup. False when this build has no slot
    // by that name. Writing a ref_ or sen_ value drops its point's date, so write
    // the date (time_...) after the values.
    bool  put_value(String name, float val);
    CalibrationCoeffs get_calibration_coefficients(String currentGas, int currentSensor);
    CalibrationResult calibrate_linear(String currentGas, int currentSensor, float currentMeasurement);
    float read_calibration_var(String dataType, String calType, String currentGas, int currentSensor);

    // min_separation: how far apart (in the quantity's own unit) the high point
    // must be from the low point. A fixed 100 used to apply to everything, which
    // no temperature or humidity step could ever pass.
    int   set_differential_coeff(String dataType, String currentGas, float sen1, float sen2, unsigned long now_s, float min_separation);

    String get_all_cal_header(std::vector<String> quantities, int numSensors);
    String get_all_cal_data(std::vector<String> quantities, int numSensors);

    std::vector<String> calTypes = {"zero", "span", "diff"};

    // "No calibration recorded" marker for the timestamps below. Distinct from
    // 0, which is a valid time (power-on).
    static const unsigned long NO_CAL_TIME = (unsigned long)-1;

  private:
    // ---- Value storage ----------------------------------------------------
    // Sized for the compile-time maximum, not the configured one, so the array
    // is a fixed 3 * 6 * 2 * 3 floats regardless of how many quantities this
    // build ends up using. 360 bytes of that is live for the usual five. Loading
    // and saving each need a copy of it on the stack, 4 KB in all on the ESP8266.
    static const size_t MAX_QUANTITIES = 6;
    static const size_t MAX_SENSORS    = 2;
    static const size_t CAL_SLOTS      = 3 * MAX_QUANTITIES * MAX_SENSORS * 3;

    float               _values[CAL_SLOTS];
    std::vector<String> _quantities;      // copied once in storage_begin()
    int                 _numSensors = 0;
    bool                _storage_ready = false;

    // Name -> array index. Returns -1 for a name this build has no slot for,
    // which is how an unknown line in the saved file is ignored rather than
    // landing on the wrong value.
    int   _slot(const std::string& name) const;
    // Reverse: rebuild the stored name for a slot, for writing the file out.
    bool  _slot_name(size_t idx, std::string& out) const;

    bool  _load_file(const char* path);
    bool  _read_values(const LineSource& source, const char* what);
    uint16_t _emit(Print* out) const;    // out may be null: checksum only
    bool  _write_file(const char* path);
    bool  _persist_internal();
    bool  _persist_values();
    bool  _has_saved = false;
    std::function<void()> _on_saved;
    size_t _migrate_from_globals();

    // Functions
    //bool is_near_zero(float x, float eps = 1e-6f);
    // Encode and hand a single value to persistent storage. "save" controls
    // whether the file is rewritten straight away.
    void write_var(const std::string& name, float val, bool save);
    // Measured sensor value ("sen") or reference ("ref"), as the reference value also needs to be stored
    // and its date ("time", see on_clock)
    std::vector<String> _dataTypes = {"sen", "ref", "time"};
    std::function<uint32_t()> _clock;
    static String _time_name(const String& gas, int sensor, const String& calType);
    void  _stamp(const String& gas, int sensor, const String& calType);   // date it now
    float _when(const String& gas, int sensor, const String& calType);    // as stored, 0: no date

    // Calibration values changed since the session was opened, not yet written
    // to flash. Empty whenever no session is open.
    std::map<std::string, float> _pending;
    bool _session = false;

    // When each step last happened, in monotonic seconds. Per quantity and
    // sensor for zero, per quantity for the differential low point (which
    // measures both sensors at once). RAM only: the checks are about whether the
    // reference gas was stable a moment ago, not about anything worth keeping
    // across a reboot.
    unsigned long _zero_time[MAX_QUANTITIES][MAX_SENSORS];
    unsigned long _diff_low_time[MAX_QUANTITIES];
    int   _qidx(const String& gas) const;   // index into _quantities, or -1

    // How stored points become coefficients: see get_calibration_coefficients().
    struct OwnCal { float gain; float offset; int rank; float when; };
    OwnCal _own(const String& gas, int sensor);
    int    _diff_map(const String& gas, int anchor, int other, float& gd, float& od);
};

//#endif
