/*
  Read data from the BME280 sensor
*/

#include "BME280_sen.h"

#define SEALEVELPRESSURE_HPA (1013.15)

BME::BME(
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
void BME::setMultiplexer(MULTI* mux, uint8_t bus) {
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
    //if(mux) Serial.print("Enablebus (BME ");Serial.print(bus);Serial.print(")! ");
    if(mux) mux->enableBus(bus);
  }
  ~BusGuard() {
    //if(mux) Serial.print("Disablebus (BME ");Serial.print(bus);Serial.print(")! ");
    delay(5);
    if(mux) mux->disableBus(bus);
  }
};
#endif

bool BME::init(){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif

  if (! _bme.begin()) {
    sensorPresent = false;
    error_status = 1; // Initialisation failed
  } else {
    sensorPresent = true;
    _trim_ok = _read_trim();             // for airRH(): see _rh_exact()
  }
  
  /*
  _bme.setSampling(Adafruit_BME280::MODE_FORCED,
                  Adafruit_BME280::SAMPLING_X2, // temperature
                  Adafruit_BME280::SAMPLING_X16, // pressure
                  Adafruit_BME280::SAMPLING_X1, // humidity
                  Adafruit_BME280::FILTER_X16,
                  Adafruit_BME280::STANDBY_MS_0_5);
  */
  // Actually recommended for weather:
  /*_bme.setSampling(Adafruit_BME280::MODE_FORCED,
                  Adafruit_BME280::SAMPLING_X1, // temperature
                  Adafruit_BME280::SAMPLING_X1, // pressure
                  Adafruit_BME280::SAMPLING_X1, // humidity
                  Adafruit_BME280::FILTER_OFF); // NOTE: suggested sampling rate: 1min
  */
  // Recommended for high pressure accuracy:
  // TODO !!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!
  /*_bme.setSampling(Adafruit_BME280::MODE_FORCED,
                  Adafruit_BME280::SAMPLING_X2, // temperature
                  Adafruit_BME280::SAMPLING_X16, // pressure
                  Adafruit_BME280::SAMPLING_X1, // humidity
                  Adafruit_BME280::FILTER_X16, 
                  Adafruit_BME280::STANDBY_MS_0_5 ); // NOTE: suggested sampling rate: a lot more*/
  
  // Now tell the calling function if the initialisation was successful
  if(!sensorPresent){
    return(false);
  } else {
    return(true);
  }
}

void BME::update_pressure_cal(float cal){
  // Store calibration values
  _pressure_cal = cal; // Offset value in [Pa]
}

void BME::update_temperature_cal(float cal1, float cal2){
  // Based on T = -0.0075 * pow(T,2) + 1.1291 * T;
  // No correction would have cal1 = 0 and cal2 = 1
  _temperature_cal1 = cal1; // -0.0075
  _temperature_cal2 = cal2; // 1.1291
}


void  BME::update_measurements(int time_delay, int freq){
  //
  BME280::TempUnit tempUnit(BME280::TempUnit_Celsius);
  BME280::PresUnit presUnit(BME280::PresUnit_Pa);

  // Number of data-points
  int max_measurements = time_delay / freq;
  for(int i = 1; i <= max_measurements; i++){
    _bme.read(current_pressure, current_temperature, current_humidity, tempUnit, presUnit);
    delay(freq);
  }
}

float BME::airT(void){
  if(! sensorPresent) return float(NAN);
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  float T = 0.0;
  // Temperature [°C]
  T = _bme.temp();
  // Temperature correction: apply calibration curve
  //T = -0.0075 * pow(T,2) + 1.1291 * T;
  T = _temperature_cal1 * pow(T,2) + _temperature_cal2 * T;
  return(T);
}

float BME::airRH(void){
  // relative humidity [%]
  if(! sensorPresent) return float(NAN);
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  // The library starts the measurement (forced mode) and reads it; its result
  // is clamped to 0-100 % and rounded to 1/1024 %, so the value itself comes
  // from _rh_exact(), which reads the same registers.
  float lib = _bme.hum();
  if(isnan(lib)) return float(NAN);
  if(!_trim_ok) return lib;
  float rh;
  return _rh_exact(rh) ? rh : float(NAN);
}

// ---------------------------------------------------------------------------
//  Humidity as measured, not clamped
//
//  Bosch's compensation (BME280 datasheet 4.2.3, as the BME280 library runs
//  it) clamps relative humidity to 0..100 %. In dry zero gas a sensor that
//  reads a little low then shows exactly 0, and a zero calibration of h2o
//  cannot see its offset. The library keeps the raw values and the trim
//  private, so this reads both itself: the trim once at init, the raw
//  temperature and humidity at every reading. The arithmetic is the library's
//  (and Bosch's) integer code, without the clamp and without rounding to
//  1/1024 %.
// ---------------------------------------------------------------------------
bool BME::_read_regs(uint8_t reg, uint8_t* buf, uint8_t len){
  uint8_t addr = (uint8_t)_bme.getSettings().bme280Addr;
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if(Wire.endTransmission() != 0) return false;
  if(Wire.requestFrom(addr, len) != len){
    while(Wire.available()) Wire.read();
    return false;
  }
  for(uint8_t i = 0; i < len; i++) buf[i] = (uint8_t)Wire.read();
  return true;
}

// Same layout as the library's m_dig: 0x88..0x9F, then 0xA1, then 0xE1..0xE7.
bool BME::_read_trim(void){
  return _read_regs(0x88, &_dig[0], 24) &&
         _read_regs(0xA1, &_dig[24], 1) &&
         _read_regs(0xE1, &_dig[25], 7);
}

bool BME::_rh_exact(float& rh){
  uint8_t d[5];                         // 0xFA..0xFE: temperature (3), humidity (2)
  if(!_read_regs(0xFA, d, sizeof(d))) return false;
  int32_t rawT = ((int32_t)d[0] << 12) | ((int32_t)d[1] << 4) | (d[2] >> 4);
  int32_t rawH = ((int32_t)d[3] << 8) | d[4];
  if(rawH == 0x8000 || rawT == 0x80000) return false;   // "no measurement" pattern

  uint16_t dig_T1 = (_dig[1] << 8) | _dig[0];
  int16_t  dig_T2 = (_dig[3] << 8) | _dig[2];
  int16_t  dig_T3 = (_dig[5] << 8) | _dig[4];
  int32_t v1 = ((((rawT >> 3) - ((int32_t)dig_T1 << 1))) * ((int32_t)dig_T2)) >> 11;
  int32_t v2 = (((((rawT >> 4) - ((int32_t)dig_T1)) * ((rawT >> 4) - ((int32_t)dig_T1))) >> 12) *
                ((int32_t)dig_T3)) >> 14;
  int32_t t_fine = v1 + v2;

  uint8_t dig_H1 = _dig[24];
  int16_t dig_H2 = (_dig[26] << 8) | _dig[25];
  uint8_t dig_H3 = _dig[27];
  int16_t dig_H4 = (_dig[28] << 4) | (0x0F & _dig[29]);
  int16_t dig_H5 = (_dig[30] << 4) | ((_dig[29] >> 4) & 0x0F);
  int8_t  dig_H6 = (int8_t)_dig[31];
  int32_t var1 = (t_fine - ((int32_t)76800));
  var1 = (((((rawH << 14) - (((int32_t)dig_H4) << 20) - (((int32_t)dig_H5) * var1)) +
          ((int32_t)16384)) >> 15) * (((((((var1 * ((int32_t)dig_H6)) >> 10) * (((var1 *
          ((int32_t)dig_H3)) >> 11) + ((int32_t)32768))) >> 10) + ((int32_t)2097152)) *
          ((int32_t)dig_H2) + 8192) >> 14));
  var1 = (var1 - (((((var1 >> 15) * (var1 >> 15)) >> 7) * ((int32_t)dig_H1)) >> 4));
  // No clamp here (Bosch: var1 < 0 -> 0, var1 > 419430400 -> 100 %).
  rh = (float)var1 / 4194304.0f;        // Q22.10 fixed point -> % (var1 >> 12 / 1024)
  return true;
}

float BME::airP(void){
  // Pressure [Pa] (This makes sure that the unit is Pa)
  BME280::PresUnit presUnit(BME280::PresUnit_Pa);
  if(! sensorPresent) return float(NAN);
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  return(_bme.pres(presUnit) + _pressure_cal); // correction factor due to sensor inaccuracy, sea level calibration 584 Pa
}
