/*
 * GPS sensor
 */
#pragma once

#ifndef GPSh_h
#define GPSh_h

#include "Arduino.h"
#include <TinyGPS++.h>

// Transport. Only init() and update_values() differ; every accessor below reads
// the TinyGPS++ interpreter, which neither knows nor cares where the bytes came
// from. DL_GPS_UART is set per-environment so the ESP8266 keeps the I2C path
// byte-for-byte unchanged.
#ifndef DL_GPS_UART
#define DL_GPS_UART 0
#endif
#if DL_GPS_UART
#include <HardwareSerial.h>
#else
#include <Wire.h>
#include <SparkFun_I2C_GPS_Arduino_Library.h>
#endif

#include "config.h"
#if I2C_MULTI
#include "TCA9548_multiplexer.h"
#endif

class GPS {
  public:
    // main Class
  #if I2C_MULTI
    GPS(MULTI* mux = nullptr, uint8_t bus = 0);
    void setMultiplexer(MULTI* mux, uint8_t bus);
  #else
    GPS(void);
  #endif
  
    // Functions
    //----------
#if DL_GPS_UART
    // Pins and baud are injected rather than compiled in, so this library stays
    // independent of the board header - the same rule lib/Battery and lib/DS3231
    // follow. txPin may be -1: reading NMEA needs only RX.
    void configure(int rxPin, int txPin, uint32_t baud);

    // Find which pin carries NMEA and at what rate, because neither is known on
    // this board: J11 brings out GPIO6 and GPIO7 without saying which is the
    // receiver's TX, and a u-blox M8N may have been reconfigured away from 9600.
    //
    // Acceptance is a CHECKSUMMED sentence, not merely bytes arriving. A wrong
    // baud rate produces a healthy stream of plausible-looking garbage, so
    // counting characters would "detect" every combination tried.
    //
    // Slow by nature - each candidate needs long enough for a 1 Hz module to emit
    // a sentence - so the caller is expected to persist the result and pass it to
    // configure() on later boots. A duty-cycled wake cannot afford to sweep.
    bool   detect(const int* rxPins, size_t nRx,
                  const uint32_t* bauds, size_t nBauds,
                  uint16_t listen_ms, int& rxFound, uint32_t& baudFound);

    // Release the port and float both pins. Call BEFORE removing the receiver's
    // ground: an idle UART TX sits high, and driving that into an unpowered
    // module's RX back-powers it through its ESD diode.
    void   end();
#endif
    bool   init();
    uint32_t update_values(uint16_t max_ms = 150, uint16_t max_chars = 512);
    bool   pollTimedOut(void);
    bool   dateValid(void);
    bool   timeValid(void);
    bool   locationValid(void);
    bool   altitudeValid(void);
    uint32_t charsProcessed(void);
    uint32_t gpsAgeMs(void);
    uint32_t locationAgeMs(void);
    uint32_t satellites(void);
    float  hdop(void);
    uint16_t year(void);
    uint8_t month(void);
    uint8_t day(void);
    uint8_t hour(void);
    uint8_t minute(void);
    uint8_t second(void);
    String get_timestamp(void);
    String get_date(void);
    String get_location(void);
    String get_short_location(void);
    float  get_lat(void);
    float  get_lon(void);
    float  get_alt(void);
    unsigned long seconds_since_midnight(void);

  private:
    int i2c_bus_id = 1;
    int error_status = 0;
    bool _last_poll_timed_out = false;
    bool _begun = false;   // init() has run, so the port is valid to poll
#if DL_GPS_UART
    int      _rx   = -1;
    int      _tx   = -1;
    uint32_t _baud = 0;
#endif

  #if I2C_MULTI
    MULTI* _mux = nullptr;
    uint8_t _mux_bus = 0;
  #endif
};

#endif
