/*
 * SCD CO2 sensor
 */
#pragma once

#ifndef SCD30h_h
#define SCD30h_h

#include "Arduino.h"
#include <SparkFun_SCD30_Arduino_Library.h>

#include "config.h"
#if I2C_MULTI
#include "TCA9548_multiplexer.h"
#endif

class SCD {
  public:
    public:
    // main Class
  #if I2C_MULTI
    SCD(MULTI* mux = nullptr, uint8_t bus = 0);
    void setMultiplexer(MULTI* mux, uint8_t bus);
  #else
    SCD(void);
  #endif
  
    // Functions
    //----------
    bool  init(void);
    bool  is_present(void) const { return sensorPresent; }
    // False until the sensor has delivered a reading since power-on
    bool  has_data(void) const { return !isnan(co2_value); }
    void  getData(void);
    float airT(void);
    float airRH(void);
    float airCO2(void);
	
	  void set_interval(int interval);
	  bool set_air_pressure(float pressure_Pa);
    bool calibrate_with_reference(uint16_t reference_gas);
	  void read_calibration_value(void);
    void enable_self_calibration(bool enable=false);
	
  private:
    // One measurement as sent, CRC-checked: CO2 in ppm as a float, so below 0
    // and fractions of a ppm come through (the library rounds to whole ppm).
    bool  _read_exact(float& co2, float& t, float& rh);
    SCD30 co2sensor;
    bool  sensorPresent = false;
    int   error_status = 0;
    int   i2c_bus_id = 1;
    bool  _started = false;          // measurement started since boot
    // NAN, not 0: a reading of 0 that was never measured looks like data
    float co2_value = NAN;
    float rh_value = NAN;
    float t_value = NAN;

  #if I2C_MULTI
    MULTI* _mux = nullptr;
    uint8_t _mux_bus = 0;
  #endif
};

#endif
