/*
 * GPS sensor
 */
 
//#include "Arduino.h"
#include "GPS.h"

#if !DL_GPS_UART
I2CGPS myI2CGPS;
#endif

TinyGPSPlus gps_interpreter;

GPS::GPS(
#if I2C_MULTI
  MULTI* mux, uint8_t bus
#endif
) {
#if I2C_MULTI
  _mux = mux;
  _mux_bus = bus;
#endif
}

#if I2C_MULTI
void GPS::setMultiplexer(MULTI* mux, uint8_t bus) {
  _mux = mux;
  _mux_bus = bus;
}
#endif

// Simple RAII guard to enable/disable a mux channel while in scope
#if I2C_MULTI
struct BusGuard {
  MULTI* mux;
  uint8_t bus;
  BusGuard(MULTI* m, uint8_t b) : mux(m), bus(b) {
    //if(mux) Serial.print("Enablebus! ");
    if(mux) mux->enableBus(bus);
  }
  ~BusGuard() {
    //if(mux) Serial.print("Disablebus! ");
    if(mux) mux->disableAllBuses();
  }
};
#endif

#if DL_GPS_UART
// UART1. UART0 is the console and UART2 does not exist on every S3 variant.
// Hardware, not EspSoftwareSerial: bit-banging would burn CPU on every wake of a
// duty-cycled logger for no benefit, since the pins are free anyway.
static HardwareSerial gpsSerial(1);

// The ESP32 core's default is 256 bytes. At 9600 baud about 240 bytes arrive
// between two 250 ms polls, and a u-blox emits its NMEA set as one burst, so the
// default overflows and whole sentences are lost - including the RMC that carries
// the time. Has to be set before begin(); afterwards it is silently ignored.
static const size_t GPS_RX_BUFFER = 1024;

void GPS::configure(int rxPin, int txPin, uint32_t baud){
  _rx = rxPin; _tx = txPin; _baud = baud;
}

// Drain whatever has arrived into the interpreter. Shared by init() and detect().
static void gps_drain(HardwareSerial& port){
  while(port.available()) gps_interpreter.encode(port.read());
}

bool GPS::detect(const int* rxPins, size_t nRx,
                 const uint32_t* bauds, size_t nBauds,
                 uint16_t listen_ms, int& rxFound, uint32_t& baudFound){
  for(size_t r = 0; r < nRx; ++r){
    for(size_t b = 0; b < nBauds; ++b){
      gpsSerial.end();
      gpsSerial.setRxBufferSize(GPS_RX_BUFFER);
      // RX only while probing. Driving TX into whatever is on the other pin
      // before we know which is which would be impolite at best.
      gpsSerial.begin(bauds[b], SERIAL_8N1, rxPins[r], -1);
      uint32_t before = gps_interpreter.passedChecksum();
      uint32_t start  = millis();
      while((uint32_t)(millis() - start) < listen_ms){
        gps_drain(gpsSerial);
        if(gps_interpreter.passedChecksum() > before){
          rxFound = rxPins[r]; baudFound = bauds[b];
          _rx = rxFound; _baud = baudFound;
          _begun = true; error_status = 0;
          return true;
        }
        delay(5);
      }
    }
  }
  gpsSerial.end();
  return false;
}

bool GPS::init(){
  if(_rx < 0 || _baud == 0) { error_status = 1; return false; }
  gpsSerial.end();
  gpsSerial.setRxBufferSize(GPS_RX_BUFFER);
  gpsSerial.begin(_baud, SERIAL_8N1, _rx, _tx);
  // Poll-safe from here whether or not a receiver answers, which is what _begun
  // means - the same contract the I2C path documents below.
  _begun = true;

  // A UART has no address to probe, so presence has to be heard rather than
  // asked for. Require a checksummed sentence: bytes alone would call a wrong
  // baud rate a success. One second covers a 1 Hz module's sentence interval
  // with a little margin.
  uint32_t before = gps_interpreter.passedChecksum();
  uint32_t start  = millis();
  while((uint32_t)(millis() - start) < 1200){
    gps_drain(gpsSerial);
    if(gps_interpreter.passedChecksum() > before){ error_status = 0; return true; }
    delay(5);
  }
  error_status = 1;
  return false;
}

void GPS::end(){
  gpsSerial.end();
  if(_rx >= 0) pinMode(_rx, INPUT);
  if(_tx >= 0) pinMode(_tx, INPUT);
  _begun = false;
}

uint32_t GPS::update_values(uint16_t max_ms, uint16_t max_chars){
  if(!_begun) return 0;      // init() never ran: nothing to read from
  uint32_t chars = 0;
  uint32_t start_ms = millis();
  _last_poll_timed_out = false;
  while(gpsSerial.available()){
    gps_interpreter.encode(gpsSerial.read());
    chars++;
    if ((max_chars > 0 && chars >= max_chars) ||
        (max_ms > 0 && (millis() - start_ms) >= max_ms)) {
      _last_poll_timed_out = gpsSerial.available();
      break;
    }
  }
  return chars;
}
#else
bool GPS::init(){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  bool ok = myI2CGPS.begin();
  // I2CGPS::begin() assigns its _i2cPort before it probes the device, so the
  // object is safe to poll from here on even when the probe failed. Track that
  // separately from success: skipping init() altogether (bus stuck at boot)
  // leaves _i2cPort null, and polling it then is a null dereference.
  _begun = true;
  error_status = ok ? 0 : 1;
  return(ok);
}

uint32_t GPS::update_values(uint16_t max_ms, uint16_t max_chars){
  if(!_begun) return 0;      // init() never ran: nothing to read from
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  uint32_t chars = 0;
  uint32_t start_ms = millis();
  _last_poll_timed_out = false;
  while(myI2CGPS.available()){
    gps_interpreter.encode(myI2CGPS.read());
    chars++;
    if ((max_chars > 0 && chars >= max_chars) ||
        (max_ms > 0 && (millis() - start_ms) >= max_ms)) {
      _last_poll_timed_out = myI2CGPS.available();
      break;
    }
  }
  return chars;
}
#endif

bool GPS::pollTimedOut(void){
  return _last_poll_timed_out;
}

bool GPS::dateValid(void){
  return gps_interpreter.date.isValid();
}

bool GPS::timeValid(void){
  return gps_interpreter.time.isValid();
}

bool GPS::locationValid(void){
  return gps_interpreter.location.isValid();
}

bool GPS::altitudeValid(void){
  return gps_interpreter.altitude.isValid();
}

uint32_t GPS::charsProcessed(void){
  return gps_interpreter.charsProcessed();
}

uint32_t GPS::gpsAgeMs(void){
  uint32_t dateAge = gps_interpreter.date.age();
  uint32_t timeAge = gps_interpreter.time.age();
  return max(dateAge, timeAge);
}

uint32_t GPS::locationAgeMs(void){
  return gps_interpreter.location.age();
}

uint32_t GPS::satellites(void){
  return gps_interpreter.satellites.value();
}

float GPS::hdop(void){
  return gps_interpreter.hdop.value() / 100.0;
}

uint16_t GPS::year(void){
  return gps_interpreter.date.year();
}

uint8_t GPS::month(void){
  return gps_interpreter.date.month();
}

uint8_t GPS::day(void){
  return gps_interpreter.date.day();
}

uint8_t GPS::hour(void){
  return gps_interpreter.time.hour();
}

uint8_t GPS::minute(void){
  return gps_interpreter.time.minute();
}

uint8_t GPS::second(void){
  return gps_interpreter.time.second();
}

String GPS::get_timestamp(void){
  String timestamp = "";

  timestamp += String(gps_interpreter.date.year()) + "-";
  if (gps_interpreter.date.month() < 10) timestamp += "0";
  timestamp += String(gps_interpreter.date.month()) + "-";
  if (gps_interpreter.date.day() < 10) timestamp += "0";
  timestamp += String(gps_interpreter.date.day()) + " ";
  if (gps_interpreter.time.hour() < 10) timestamp += "0";
  timestamp += String(gps_interpreter.time.hour()) + ":";
  if (gps_interpreter.time.minute() < 10) timestamp += "0";
  timestamp += String(gps_interpreter.time.minute()) + ":";
  if (gps_interpreter.time.second() < 10) timestamp += "0";
  timestamp += String(gps_interpreter.time.second()); //+ ".";
  //if (gps_interpreter.time.centisecond() < 10) timestamp += "0";
  //timestamp += String(gps_interpreter.time.centisecond());
  
  return(timestamp);
}

String GPS::get_date(void){
  String timestamp = "";

  timestamp += String(gps_interpreter.date.year());
  if (gps_interpreter.date.month() < 10) timestamp += "0";
  timestamp += String(gps_interpreter.date.month());
  if (gps_interpreter.date.day() < 10) timestamp += "0";
  timestamp += String(gps_interpreter.date.day());
  
  return(timestamp);
}


String GPS::get_location(void){
  String loc = "";

  if(gps_interpreter.location.isValid()){
    error_status = 0;
    loc += String(gps_interpreter.location.lat(),8) + ",";
    loc += String(gps_interpreter.location.lng(),8) + ",";
  }else{
    error_status = 2;
    loc += ",,";
  }

  if(gps_interpreter.altitude.isValid()){
    error_status = 0;
    loc += String(gps_interpreter.altitude.meters(),2) + ",";
  }else{
    error_status = 2;
    loc += ",";
  }

  loc += String(gps_interpreter.satellites.value()) + ","; // Number of satellites in view
  loc += String(gps_interpreter.hdop.value()/100.0, 2);    // HDOP
  
  return(loc);
}

String GPS::get_short_location(void){
  String loc = "";

  if(gps_interpreter.location.isValid()){
    error_status = 0;
    loc += String(gps_interpreter.location.lat(),4) + ",";
    loc += String(gps_interpreter.location.lng(),4) + ",";
    loc += String(gps_interpreter.altitude.meters(),0);
  }else{
    loc += "NO GPS SIGNAL";
  }
  
  return(loc);
}

float GPS::get_lat(void){
  float latitude = 0;
  if (gps_interpreter.location.isValid()){
    error_status = 0;
    latitude = gps_interpreter.location.lat();
  }else{
    error_status = 2;
    latitude = float(NAN);
  }
  return(latitude);
}

float GPS::get_lon(void){
  float longitude = 0;
  if (gps_interpreter.location.isValid()){
    error_status = 0;
    longitude = gps_interpreter.location.lng();
  }else{
    error_status = 2;
    longitude = float(NAN);
  }
  return(longitude);
}

float GPS::get_alt(void){
  float alt = 0;
  if (gps_interpreter.altitude.isValid()){
    error_status = 0;
    alt = gps_interpreter.altitude.meters();
  }else{
    error_status = 2;
    alt = float(NAN);
  }
  return(alt);
}

unsigned long GPS::seconds_since_midnight(void){
  if (gps_interpreter.time.isValid()){
    return gps_interpreter.time.hour() * 3600UL +
           gps_interpreter.time.minute() * 60UL +
           gps_interpreter.time.second();
  } else {
    return 0; // or some error flag
  }
}
