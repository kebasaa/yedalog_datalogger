#pragma once
// ============================================================================
//  Datalogger framework internals: a copy of the calibration on the SD card
//  Included ONLY by datalogger.h (one translation unit). Beginners never need
//  to open this.
//
//  The calibration lives in /cal.dat on the internal filesystem. Updating the
//  web page ("uploadfs") replaces that whole filesystem, calibration included.
//  So a second copy is kept on the card:
//
//  - written after every save and every reset, and at boot if the card's copy is
//    missing or out of date (a new card, or a calibration done with no card in);
//  - read back at boot only if the internal file is missing or damaged. A valid
//    internal file always wins, also one that cal_reset has emptied, so an old
//    copy can never replace a newer calibration.
//
//  The name carries this logger's hardware ID. A calibration belongs to one set
//  of sensors, and cards do get swapped between loggers.
//
//  Same text format as /cal.dat, checksum included. Replaced the same way too:
//  written under a second name, read back, then moved into place.
// ============================================================================
#if USE_CAL && USE_MICROSD

static char dl_calbk_file[32];      // cal_backup_XXXXXX.dat
static char dl_calbk_new[32];       // cal_backup_XXXXXX.new

static uint32_t dl_hardware_id(){
#if defined(ARDUINO_ARCH_ESP8266)
  return ESP.getChipId();                                 // last 3 bytes of the MAC
#elif defined(ARDUINO_ARCH_ESP32)
  // getEfuseMac() holds the MAC's first byte lowest. Put its last three bytes in
  // reading order, so the name matches the end of the MAC that calinfo prints.
  uint64_t m = ESP.getEfuseMac();
  return ((uint32_t)(m >> 24) & 0xFF) << 16 | ((uint32_t)(m >> 32) & 0xFF) << 8 | ((uint32_t)(m >> 40) & 0xFF);
#else
  uint32_t id = 0;
  for(const char* p = rp2040.getChipID(); *p; p++) id = id * 31 + (uint8_t)*p;
  return id & 0xFFFFFF;
#endif
}

static Cal::LineSource dl_calbk_source(const char* name){
  return [name](const std::function<void(const char*)>& line){ return sd.read_lines(name, line); };
}

static void dl_calbk_save(){
  bool ok = sd.write_file(dl_calbk_new, [](Print& out){ cal.write_values(out); })
         && cal.matches(dl_calbk_source(dl_calbk_new))     // what is really on the card
         && sd.replace_file(dl_calbk_new, dl_calbk_file);
  if(ok) Serial.printf_P(PSTR("Calibration: copied to the SD card (%s)\n"), dl_calbk_file);
  else   Serial.println(F("Calibration: NOT copied to the SD card - will retry at the next start"));
}

// Right after cal.storage_begin(), with the card already initialised.
void dl_calbk_begin(){
  uint32_t id = dl_hardware_id();
  snprintf_P(dl_calbk_file, sizeof(dl_calbk_file), PSTR("cal_backup_%06X.dat"), (unsigned)id);
  snprintf_P(dl_calbk_new,  sizeof(dl_calbk_new),  PSTR("cal_backup_%06X.new"), (unsigned)id);

  if(!cal.has_saved_values()){
    // .new is what a power cut between the two steps of replace_file() leaves.
    if(cal.restore(dl_calbk_source(dl_calbk_file)) || cal.restore(dl_calbk_source(dl_calbk_new)))
      Serial.println(F("Calibration: restored from the SD card"));
  }
  cal.on_saved(dl_calbk_save);
  if(cal.has_saved_values() && !cal.matches(dl_calbk_source(dl_calbk_file))) dl_calbk_save();
}

#else
void dl_calbk_begin(){}
#endif
