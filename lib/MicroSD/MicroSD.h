// MicroSD.h
#pragma once

#ifndef MICROSD_H
#define MICROSD_H

#include <Arduino.h>
#include <SPI.h>
#include <SdFat.h>
#include <stdarg.h>
#include <functional>

// Kept free on the card on top of a day of logging. Covers what the free-space
// figure leaves out: the folders themselves, and space lost to power cuts.
#ifndef SD_RESERVE_BYTES
#define SD_RESERVE_BYTES (10ULL * 1024ULL * 1024ULL)
#endif

class MicroSD {
public:
  enum WriteStatus : uint16_t {
    WRITE_OK              = 0x0000,
    WRITE_CARD_MISSING    = 0x0001,
    WRITE_HEADER_OPEN_ERR = 0x0002,
    WRITE_APPEND_OPEN_ERR = 0x0004,
    WRITE_PRINT_ERR       = 0x0008,
    WRITE_FLUSH_ERR       = 0x0010,
    WRITE_CLOSE_ERR       = 0x0020
  };

  MicroSD();
  /**
   * Initialize the SD card. Returns true on success.
   * chipSelect: CS pin (default D8 on Wemos D1 Mini).
   * spiSpeed: SPI clock speed in Hz (use SD_SCK_MHZ macro).
   */
  bool init(uint8_t chipSelect = 15, uint32_t spiSpeed = SD_SCK_MHZ(50));

  /**
   * Get approximate SD card capacity in MB.
   * Note: free space calculation via cluster scanning is too slow on ESP8266.
   */
  float getCapacityMB();
  
  /**
   * Get free SD card space in MB: the size of the volume less every file on it,
   * subfolders included. Adding up files is far quicker than reading the whole
   * allocation table. Measured once, then kept up to date as rows are written,
   * and measured again when a new file is started. -1 if it could not be read.
   */
  float getFreeMB();

  /**
   * Build a comma‐separated string of `count` float values, each printed to two decimals.
   * Usage: make_str(3, 1.23, 4.56, 7.89) --> "1.23,4.56,7.89"
   */
  String make_str(uint8_t count, float first, ...);

  /**
   * Append a line to file. If file did not exist, create it & write header_str first.
   *
   * Circular storage: before a row goes into data_<YYYYMMDD>.csv or
   * status_<YYYYMMDD>.csv, the oldest of those files are deleted if a day of
   * logging plus SD_RESERVE_BYTES no longer fits. Only those two kinds, and only
   * from days before the file being written: calibration logs, dbg.csv and
   * anything else on the card are never touched.
   */
  uint16_t write_data(const char* filename,
                      const char* header_str,
                      const char* data_str,
                      uint32_t logFreq_s);

  uint32_t cardMissingCount() const;
  uint32_t headerOpenFailCount() const;
  uint32_t appendOpenFailCount() const;
  uint32_t printFailCount() const;
  uint32_t flushFailCount() const;
  uint32_t closeFailCount() const;

  /**
   * Delete a file from the card. Returns true on success.
   */
  bool delete_file(const char* filename);

  /**
   * Copy a file's contents to a stream. Exists so a log written while the board
   * was running on battery can be pulled back over the serial console, without
   * anyone having to take the card out. Takes a Print& rather than naming Serial
   * so this library stays independent of how the caller talks to anyone.
   * Returns false if the card is absent or the file will not open.
   */
  bool dump_file(const char* filename, Print& out);

  /**
   * Small whole files, e.g. the calibration copy. write_file() creates or
   * overwrites one with whatever the writer prints; read_lines() hands over each
   * line without its line ending; replace_file() moves one file over another.
   * To update a file safely, write it under a second name, read that back, and
   * only then replace the original. All return false on any failure.
   */
  bool write_file(const char* filename, const std::function<void(Print&)>& writer);
  bool read_lines(const char* filename, const std::function<void(const char*)>& line);
  bool replace_file(const char* from, const char* to);

private:
  bool     cardPresent = false;  // true if init() succeeded
  uint8_t  _chipSelect = 15;
  uint32_t _spiSpeed = SD_SCK_MHZ(50);
  int      error_status = 0;
  uint32_t _cardMissingCount = 0;
  uint32_t _headerOpenFailCount = 0;
  uint32_t _appendOpenFailCount = 0;
  uint32_t _printFailCount = 0;
  uint32_t _flushFailCount = 0;
  uint32_t _closeFailCount = 0;
  int64_t  _freeBytes = -1;      // last measured, less what was written since; -1 = unknown
  bool     _add_used(SdFile& dir, uint32_t clusterBytes, uint64_t& used, uint8_t depth);
  bool     _measure_free();
  void     _make_room(uint64_t needed, uint32_t today);
  SdFat    SD;                   // SdFat card object
  SdFile   dataFile;             // file handle
  // CRC functions that allow to ensure data integrity
  uint16_t crc16_ccitt_compute(const char* data, uint16_t init = 0xFFFF, uint16_t poly = 0x1021) ;
  String   hex4(uint16_t v);

};

#endif  // MICROSD_H
