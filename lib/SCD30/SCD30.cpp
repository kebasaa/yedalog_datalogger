/*
 * SCD CO2 sensor
 */
 
#include "Arduino.h"
#include "SCD30.h"

#include <Wire.h>
#include <SparkFun_SCD30_Arduino_Library.h>

SCD::SCD(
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
void SCD::setMultiplexer(MULTI* mux, uint8_t bus) {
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

bool SCD::init(void){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  // Only checks that the sensor answers. The library would also start the
  // measurement and write the interval and self-calibration settings. The sensor
  // keeps all of those in permanent memory, and a logger that powers down between
  // samples would rewrite them at every wake. set_interval() and
  // enable_self_calibration() write only what differs; set_air_pressure() or
  // getData() starts the measurement.
  if (! co2sensor.begin(Wire, false, false)) {
    // Valid SCD-30 sensor NOT found, check wiring!
    sensorPresent = false;
    error_status = 1; // Initialisation failed
    return(false);
  } else {
    sensorPresent = true;
    return(true);
  }
}

void SCD::getData(void){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  if(!sensorPresent){
    t_value   = float(NAN);
    rh_value  = float(NAN);
    co2_value = float(NAN);
    return;
  }

  if(!_started){                     // no air pressure available to start it with
    co2sensor.beginMeasuring();
    _started = true;
  }

  // False when there is no new reading or it arrived damaged: keep the last one.
  // co2_value starts as NaN, so "no reading yet" stays NaN on its own; any value
  // taken here is a real measurement, 0 and below included.
  float co2, t, rh;
  if(co2sensor.dataAvailable() && _read_exact(co2, t, rh)){
    co2_value = co2;
    t_value   = t;
    rh_value  = rh;
  }
  return;
}

// The measurement exactly as the sensor sends it.
//
// Not the library's readMeasurement()/getCO2(): getCO2() hands CO2 on as a
// uint16_t, which rounds down to whole ppm and cannot carry a value below zero
// (in zero gas a negative float becomes 0, or worse - the conversion is
// undefined in C++). A zero calibration needs what the sensor really measured,
// so this does the same read the library does (Sensirion SCD30 interface
// description, "Read measurement", command 0x0300) and keeps the float:
// 18 bytes, three big-endian float32 values (CO2 ppm, temperature °C, RH %),
// each sent as two 16-bit words followed by its own CRC-8.
bool SCD::_read_exact(float& co2, float& t, float& rh){
  Wire.beginTransmission(SCD30_ADDRESS);
  Wire.write(COMMAND_READ_MEASUREMENT >> 8);
  Wire.write(COMMAND_READ_MEASUREMENT & 0xFF);
  if(Wire.endTransmission() != 0) return false;   // no ACK
  delay(3);                                       // as the library: the sensor needs it
  if(Wire.requestFrom((uint8_t)SCD30_ADDRESS, (uint8_t)18) != 18){
    while(Wire.available()) Wire.read();
    return false;
  }
  uint8_t b[18];
  for(uint8_t i = 0; i < 18; i++) b[i] = (uint8_t)Wire.read();
  for(uint8_t w = 0; w < 18; w += 3){             // every word carries its CRC
    if(co2sensor.computeCRC8(&b[w], 2) != b[w + 2]) return false;
  }
  float v[3];
  for(uint8_t k = 0; k < 3; k++){
    const uint8_t* p = &b[k * 6];
    uint32_t u = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                 ((uint32_t)p[3] << 8)  |  (uint32_t)p[4];
    memcpy(&v[k], &u, sizeof(float));
    if(isnan(v[k]) || isinf(v[k])) return false;
  }
  co2 = v[0];
  t   = v[1];
  rh  = v[2];
  return true;
}

float SCD::airT(void){
  /*
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  if(!sensorPresent){
    return(float(NAN));
  }
  
  if(co2sensor.dataAvailable()){
    t_value = co2sensor.getTemperature();
  }*/
  return(t_value);
}

float SCD::airRH(void){
  /*
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  if(!sensorPresent){
    return(float(NAN));
  }
  
  if(co2sensor.dataAvailable()){
    rh_value = co2sensor.getHumidity();
  }*/
  return(rh_value);
}

float SCD::airCO2(void){
  /*
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  if(!sensorPresent){
    return(float(NAN));
  }
  
  if(co2sensor.dataAvailable()){
    co2_value = co2sensor.getCO2();
  }*/
  return(co2_value);
}

void SCD::set_interval(int interval){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
	// Set measurement interval in s
  if(sensorPresent){
    uint16_t stored = 0;
    if(co2sensor.getMeasurementInterval(&stored) && stored == interval) return;
    co2sensor.setMeasurementInterval(interval);
    //delay(200); // When changing settings, the sensor isn't ready right away
    // Note: delay commands are bad in async programming, and measurements don't start right away, i.e. this is not strictly needed
  }
}

// Starts the measurement, corrected for this air pressure. Also used to update
// the pressure while it is running. Returns false if nothing was sent.
bool SCD::set_air_pressure(float pressure_Pa){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
	// Set air pressure in mBar or hPa
  if(!sensorPresent || isnan(pressure_Pa)) return(false);
  if(!co2sensor.setAmbientPressure(pressure_Pa/100)) return(false);
  _started = true;
  return(true);
}

void SCD::read_calibration_value(void){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
	  uint16_t settingVal;

    if(sensorPresent){
      if (co2sensor.getForcedRecalibration(&settingVal) == true){
        Serial.print(F("Forced recalibration factor (ppm) is "));
        Serial.println(settingVal);
      } else {
        Serial.print(F("getForcedRecalibration failed!"));
      }
    }
}

bool SCD::calibrate_with_reference(uint16_t reference_gas){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  if(sensorPresent){
    if (!co2sensor.setForcedRecalibrationFactor(reference_gas)){
      Serial.println("Failed to force recalibration with reference");
      return(false);
    }
  }
  return(true);
}

void SCD::enable_self_calibration(bool enable){
#if I2C_MULTI
  BusGuard guard(_mux, _mux_bus);
#endif
  if(sensorPresent){
    uint16_t stored = 0;
    if(co2sensor.getSettingValue(COMMAND_AUTOMATIC_SELF_CALIBRATION, &stored) && stored == (enable ? 1 : 0)) return;
    co2sensor.setAutoSelfCalibration(enable);
  }
}
