/*
 * SEN0465 O2 sensor
 */
 
#include "Arduino.h"
#include "SEN0465.h"

//SEN0465::SEN0465(TwoWire &wire) : sen(&wire){}

SEN0465::SEN0465(
#if I2C_MULTI
  MULTI* mux, uint8_t bus,
#endif
  TwoWire &wire) : _wire(&wire), sen(&wire){
#if I2C_MULTI
  _mux = mux;
  _mux_bus = bus;
#endif
}

#if I2C_MULTI
void SEN0465::setMultiplexer(MULTI* mux, uint8_t bus) {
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
    if(mux) mux->enableBus(bus);
  }
  ~BusGuard() {
    if(mux) mux->disableBus(bus);
  }
};
#endif

bool SEN0465::init(uint8_t addr){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  // Initialise, but disable autocalibration
  if (! sen.begin()) {
    // Valid SEN0465 sensor NOT found, check wiring!
    sensorPresent = false;
    error_status = 1; // Initialisation failed
    return(false);
  } else {
    // Mode of obtaining data: the main controller needs to request the sensor for data
    sen.changeAcquireMode(sen.PASSIVITY);
    // Turn on temperature compensation (sen.ON vs. sen.OFF)
    sen.setTempCompensation(sen.ON);
    // Specify that the sensor initialisation worked
    sensorPresent = true;
    return(true);
  }
}

String SEN0465::gasType(void){
  if(!sensorPresent){
    return("nan");
  }
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  return(sen.queryGasType());
}

// % vol (or ppm)
float SEN0465::airO2(void){
  if(!sensorPresent){
    return(float(NAN));
  }

#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif

  // The O2 sensor reports in %vol
  // To convert to mmol/mol, multiply by 10. To convert to ppm, multiply by 10000
  float pct;
  return _read_o2(pct) ? pct * 10.0f : float(NAN);
}

// ---------------------------------------------------------------------------
//  One concentration reading, or false
//
//  Not the library's readGasConcentrationPPM(): it starts from 0 and keeps 0
//  whenever the reply is bad, and a reply that never came leaves nine zero
//  bytes, which pass its checksum. So "no reading" came out as exactly 0 %vol,
//  indistinguishable from a real 0 in nitrogen zero gas. This does the same
//  exchange (command 0x86 in the library's frame) and checks what came back:
//  nine bytes, the reply's header (0xFF 0x86), and the checksum.
//
//  The module itself sends the concentration as an unsigned 16-bit number with
//  a count of decimals (byte 5), so it cannot report below 0 %vol and its
//  resolution is what that count allows. The first reading prints the count
//  ("[o2] sensor reports ...").
// ---------------------------------------------------------------------------
bool SEN0465::_read_o2(float& pct){
  uint8_t b[9];
  if(!_query(CMD_GET_GAS_CONCENTRATION, b)) return false;
  uint16_t raw = ((uint16_t)b[2] << 8) | b[3];
  uint8_t  dec = b[5];
  if(dec > 3) return false;
  if(dec != _decimals){
    _decimals = dec;
    Serial.printf("[o2] sensor reports %u decimal%s in %%vol\n", dec, dec == 1 ? "" : "s");
  }
  static const float scale[4] = {1.0f, 0.1f, 0.01f, 0.001f};
  pct = (float)raw * scale[dec];
  return true;
}

// One command and its nine-byte reply, checked: nine bytes arrived, the header
// echoes the command (0xFF <cmd>), and the checksum matches. The library checks
// only the checksum, which nine zero bytes (no reply at all) pass.
bool SEN0465::_query(uint8_t command, uint8_t b[9]){
  uint8_t cmd[6] = {command, 0, 0, 0, 0, 0};
  sProtocol_t p = sen.pack(cmd, sizeof(cmd));
  _wire->beginTransmission(_addr);
  _wire->write((uint8_t)0);
  _wire->write((const uint8_t*)&p, sizeof(p));
  if(_wire->endTransmission() != 0) return false;
  delay(100);                                    // as the library: the module needs it
  _wire->beginTransmission(_addr);
  _wire->write((uint8_t)0);
  if(_wire->endTransmission() != 0) return false;
  if(_wire->requestFrom(_addr, (uint8_t)9) != 9){
    while(_wire->available()) _wire->read();
    return false;
  }
  for(uint8_t i = 0; i < 9; i++) b[i] = (uint8_t)_wire->read();
  uint8_t sum = 0;
  for(uint8_t i = 1; i < 8; i++) sum += b[i];
  if((uint8_t)(~sum + 1) != b[8]) return false;
  return b[0] == 0xFF && b[1] == command;
}

// Temperature [°C]
float SEN0465::airT(void){
  if(!sensorPresent){
    return(float(NAN));
  }

#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif

  // Not the library's readTempC(): a reply that never came gave ADC 0, a
  // thermistor of 0 ohm and -273.15 °C. Same conversion as the library (10 k
  // NTC, beta 3380.13, against a 3.0 V reference).
  uint8_t b[9];
  if(!_query(CMD_GET_TEMP, b)) return float(NAN);
  float v   = 3.0f * (float)(((uint16_t)b[2] << 8) | b[3]) / 1024.0f;
  if(v <= 0.0f || v >= 3.0f) return float(NAN);
  float rth = v * 10000.0f / (3.0f - v);
  return 1.0f / (1.0f / (273.15f + 25.0f) + 1.0f / 3380.13f * logf(rth / 10000.0f)) - 273.15f;
}

// Raw sensor voltage
float SEN0465::rawV(void){
  if(!sensorPresent){
    return(float(NAN));
  }

#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif

  // Not the library's getSensorVoltage(): like its concentration read, it gave
  // 0.0 V for a reply that never came. Same scale as the library: 10-bit counts
  // of a 3.0 V reference, doubled.
  uint8_t b[9];
  if(!_query(CMD_SENSOR_VOLTAGE, b)) return float(NAN);
  return (float)(((uint16_t)b[2] << 8) | b[3]) * 3.0f / 1024.0f * 2.0f;
}
