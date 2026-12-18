/*
 * SEN0465 O2 sensor (https://github.com/DFRobot/DFRobot_MultiGasSensor)
 */
#pragma once

#ifndef SEN0465h_h
#define SEN0465h_h

#include "Arduino.h"

// H4plugins has ON and OFF defined. These need to be de-activated for the code to work
#ifdef ON
  #undef ON
#endif
#ifdef OFF
  #undef OFF
#endif
#include <DFRobot_MultiGasSensor.h>

#include "config.h"
#if I2C_MULTI
#include "TCA9548_multiplexer.h"
#endif

class SEN0465 {
  public:
    // main Class
    //SEN0465(TwoWire &wire = Wire);
  #if I2C_MULTI
    // Defaults make the class default-constructible (SEN0465 sen_storage[N];),
    // with the mux channel bound later via setMultiplexer(). The definition in
    // SEN0465.cpp must NOT repeat these defaults.
    SEN0465(MULTI* mux = nullptr, uint8_t bus = 0, TwoWire &wire = Wire);
    void setMultiplexer(MULTI* mux, uint8_t bus);
  #else
    SEN0465(TwoWire &wire = Wire);
  #endif
  
    // Functions
    //----------
    bool   init(uint8_t addr = 0x77);
    String gasType(void);
	  float  airO2(void);
    float  airT(void);
    float  rawV(void);

    // Did the last init() succeed? Every reading below returns NAN when this is
    // false, so a caller that finds it false knows a re-init is worth trying -
    // this part is routinely not answering yet a couple of seconds into boot,
    // and used to come good only when an unrelated I2C error happened to trigger
    // recoverI2C(). Matches Battery::is_battery_present() and DS3231::is_present().
    bool   is_present(void) const { return sensorPresent; }
	
  private:
    // One reading, checked; false instead of the library's 0 (SEN0465.cpp)
    bool    _read_o2(float& pct);
    bool    _query(uint8_t command, uint8_t b[9]);
    TwoWire* _wire;
    uint8_t _addr = 0x74;               // the library's default, which sen uses
    uint8_t _decimals = 0xFF;           // as last reported by the module
    DFRobot_GAS_I2C sen;
    bool sensorPresent = false;
    int  error_status = 0;
    int  i2c_bus_id = 1;

  #if I2C_MULTI
    MULTI* _mux = nullptr;
    uint8_t _mux_bus = 0;
  #endif
};

#endif
