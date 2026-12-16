// MicroSD.cpp

#include "MicroSD.h"

MicroSD::MicroSD() {}

bool MicroSD::init(uint8_t chipSelect, uint32_t spiSpeed) {
  _chipSelect = chipSelect;
  _spiSpeed = spiSpeed;
  _freeBytes = -1;               // may be another card
  // Initialize SPI and mount SD card
  if (!SD.begin(chipSelect, spiSpeed)) {
    cardPresent = false;
    return false;
  }
  cardPresent = true;
  return true;
}

/**
 * Get SD card free space in MB
 */
float MicroSD::getCapacityMB() {
  if (!cardPresent) return 0.0f;
  // Total sectors on card
  uint64_t sectors = SD.card()->sectorCount();
  uint64_t bytes = sectors * 512ULL;
  return bytes / (1024.0f * 1024.0f);
}

// Space taken by everything in this folder and below it, in whole clusters.
bool MicroSD::_add_used(SdFile& dir, uint32_t clusterBytes, uint64_t& used, uint8_t depth) {
  SdFile entry;
  while (entry.openNext(&dir, O_READ)) {
    if (entry.isDir()) {
      // Every level costs stack, which the ESP8266 has little of.
      if (depth < 5 && !_add_used(entry, clusterBytes, used, depth + 1)) return false;
    } else {
      used += (entry.fileSize() + clusterBytes - 1) / clusterBytes * clusterBytes;
    }
    entry.close();
    yield();                     // a full card holds thousands of files
  }
  return dir.getError() == 0;
}

bool MicroSD::_measure_free() {
  _freeBytes = -1;
  uint32_t clusterBytes = uint32_t(SD.sectorsPerCluster()) * 512UL;
  SdFile root;
  if (!clusterBytes || !root.open("/", O_READ)) return false;
  uint64_t used = 0;
  bool ok = _add_used(root, clusterBytes, used, 0);
  root.close();
  if (!ok) return false;         // a half-read card must not look emptier or fuller than it is
  uint64_t total = uint64_t(SD.clusterCount()) * clusterBytes;
  _freeBytes = used < total ? int64_t(total - used) : 0;
  return true;
}

float MicroSD::getFreeMB() {
  if (!cardPresent) return 0.0f;
  if (_freeBytes < 0 && !_measure_free()) return -1.0f;
  return _freeBytes / (1024.0f * 1024.0f);
}

// The date of data_<YYYYMMDD>.csv or status_<YYYYMMDD>.csv as a number, or 0
// for any other name. From the name, because files written here have no usable
// modification date.
static uint32_t log_file_date(const char* name) {
  const char* p = !strncmp(name, "data_", 5)   ? name + 5
                : !strncmp(name, "status_", 7) ? name + 7 : nullptr;
  if (!p) return 0;
  uint32_t date = 0;
  for (uint8_t i = 0; i < 8; i++, p++) {
    if (*p < '0' || *p > '9') return 0;
    date = date * 10 + (*p - '0');
  }
  return strcmp(p, ".csv") ? 0 : date;
}

// Delete the oldest logs until `needed` bytes are free, or no log from before
// `today` is left.
void MicroSD::_make_room(uint64_t needed, uint32_t today) {
  if (_freeBytes < 0 && !_measure_free()) return;   // unknown is not full
  while (uint64_t(_freeBytes) < needed) {
    char name[32], oldest[32];
    uint32_t oldestDate = today;
    SdFile root, entry;
    if (!root.open("/", O_READ)) return;
    while (entry.openNext(&root, O_READ)) {
      // Ours always fit; a longer name is cut or empty, and so never matches.
      if (!entry.isDir() && entry.getName(name, sizeof(name))) {
        uint32_t date = log_file_date(name);
        if (date && date < oldestDate) {
          oldestDate = date;
          strcpy(oldest, name);
        }
      }
      entry.close();
      yield();
    }
    root.close();
    if (oldestDate == today) return;                // nothing left that may go
    if (!SD.remove(oldest)) return;
    Serial.print(F("SD card nearly full - deleted the oldest log: "));
    Serial.println(oldest);
    if (!_measure_free()) return;
  }
}

String MicroSD::make_str(uint8_t count, float first, ...) {
  if (count == 0) return String();

  String result = String(first, 2);
  va_list args;
  va_start(args, first);
  for (uint8_t i = 1; i < count; ++i) {
    float val = va_arg(args, double); // floats promoted to double
    result += ",";
    result += String(val, 2);
  }
  va_end(args);
  return result;
}

uint16_t MicroSD::write_data(const char* filename,
                             const char* header_str,
                             const char* data_str,
                             uint32_t logFreq_s) {
  uint16_t status = WRITE_OK;
  if (!cardPresent && !init(_chipSelect, _spiSpeed)) {
    _cardMissingCount++;
    return WRITE_CARD_MISSING;
  }

  // Estimate required space for one full day of logs.
  // logFreq_s == 0 used to divide by zero here and panic the board
  // (IntegerDivideByZero) - a caller asking to append a one-off line with no
  // periodicity is a reasonable thing to do, and crashing is not a reasonable
  // answer to it. Treat 0 as once a minute: conservative enough to keep the
  // free-space check meaningful without pretending to know a rate.
  size_t entrySize = strlen(data_str) + 2; // data + newline
  uint32_t entriesPerDay = 86400UL / (logFreq_s ? logFreq_s : 60UL);
  uint64_t requiredBytes = uint64_t(entrySize) * entriesPerDay;

  // Make room, for the daily logs only. A new file takes space of its own, so
  // that is also the moment to measure again.
  bool isNew = !SD.exists(filename);
  if (isNew) _freeBytes = -1;
  uint32_t today = log_file_date(filename);
  if (today) _make_room(requiredBytes + SD_RESERVE_BYTES, today);

  // If file does not exist, create and write header
  String header_out_str = String(header_str) + "CRC16";
  if (isNew) {
    dataFile.open(filename, O_CREAT | O_WRITE);
    if (dataFile) {
      if(!dataFile.println(header_out_str)) {
        status |= WRITE_PRINT_ERR;
        _printFailCount++;
      }
      if(!dataFile.sync()) {
        status |= WRITE_FLUSH_ERR;
        _flushFailCount++;
      }
      if(!dataFile.close()) {
        status |= WRITE_CLOSE_ERR;
        _closeFailCount++;
      }
    } else {
      status |= WRITE_HEADER_OPEN_ERR;
      _headerOpenFailCount++;
    }
  }

  // Append data line
  // First compute CRC16 and add it
  uint16_t crc = crc16_ccitt_compute(data_str); // Append CRC as last CSV field, e.g. "23.5,47.1,1023,AB3F"
  String out_str = String(data_str) + hex4(crc);
  // Now write data
  dataFile.open(filename, O_WRITE | O_APPEND);
  if (dataFile) {
    //dataFile.println(data_str);
    if(!dataFile.println(out_str)) {
      status |= WRITE_PRINT_ERR;
      _printFailCount++;
    }
    if(!dataFile.sync()) {
      status |= WRITE_FLUSH_ERR;
      _flushFailCount++;
    }
    if(!dataFile.close()) {
      status |= WRITE_CLOSE_ERR;
      _closeFailCount++;
    }
    if (_freeBytes > 0) {
      _freeBytes -= out_str.length() + 2;
      if (_freeBytes < 0) _freeBytes = 0;
    }
  } else {
    status |= WRITE_APPEND_OPEN_ERR;
    _appendOpenFailCount++;
  }
  return status;
}

uint32_t MicroSD::cardMissingCount() const { return _cardMissingCount; }
uint32_t MicroSD::headerOpenFailCount() const { return _headerOpenFailCount; }
uint32_t MicroSD::appendOpenFailCount() const { return _appendOpenFailCount; }
uint32_t MicroSD::printFailCount() const { return _printFailCount; }
uint32_t MicroSD::flushFailCount() const { return _flushFailCount; }
uint32_t MicroSD::closeFailCount() const { return _closeFailCount; }

bool MicroSD::delete_file(const char* filename) {
  if (!cardPresent) return false;
  _freeBytes = -1;
  return SD.remove(filename);
}

bool MicroSD::dump_file(const char* filename, Print& out) {
  if (!cardPresent) return false;
  SdFile f;
  if (!f.open(filename, O_READ)) return false;
  // Buffered rather than byte-at-a-time: a debug log from an overnight run is
  // tens of kilobytes, and one SPI transaction per character makes dumping it
  // take longer than the run did.
  uint8_t buf[64];
  int n;
  while ((n = f.read(buf, sizeof(buf))) > 0) out.write(buf, (size_t)n);
  f.close();
  return true;
}

bool MicroSD::write_file(const char* filename, const std::function<void(Print&)>& writer) {
  if (!cardPresent && !init(_chipSelect, _spiSpeed)) return false;
  SdFile f;
  if (!f.open(filename, O_CREAT | O_WRITE | O_TRUNC)) return false;
  writer(f);
  bool ok = !f.getWriteError();
  if (!f.sync()) ok = false;
  if (!f.close()) ok = false;
  return ok;
}

bool MicroSD::read_lines(const char* filename, const std::function<void(const char*)>& line) {
  if (!cardPresent) return false;
  SdFile f;
  if (!f.open(filename, O_READ)) return false;
  char buf[80];
  int n;
  while ((n = f.fgets(buf, sizeof(buf))) > 0) {
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';
    line(buf);
  }
  f.close();
  return n == 0;                 // 0 = end of file, negative = read error
}

bool MicroSD::replace_file(const char* from, const char* to) {
  if (!cardPresent) return false;
  if (SD.exists(to) && !SD.remove(to)) return false;
  return SD.rename(from, to);
}

uint16_t MicroSD::crc16_ccitt_compute(const char* data, uint16_t init, uint16_t poly) {
  const uint8_t *ptr = (const uint8_t*)data;
  size_t len = strlen(data);
  uint16_t crc = init;
  while (len--) {
    crc ^= ((uint16_t)(*ptr++) << 8);
    for (uint8_t i = 0; i < 8; ++i) {
      if (crc & 0x8000) crc = (crc << 1) ^ poly;
      else crc <<= 1;
    }
  }
  return crc;
}

// Helper: convert uint16_t to 4-digit hex string (uppercase)
String MicroSD::hex4(uint16_t v) {
  char buf[5];
  sprintf(buf, "%04X", v & 0xFFFF);
  return String(buf);
}
