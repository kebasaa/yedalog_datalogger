/*
 * Battery
 */

#ifndef Batteryh_h
#define Batteryh_h

// Arduino.h, not ESP8266WiFi.h. This class reads one ADC pin - analogRead() and
// A0, both of which Arduino.h declares on every core. It never touches WiFi; the
// old include only worked because ESP8266WiFi.h pulls in Arduino.h behind it, and
// it made this the single file in lib/ that could not compile for any other
// board.
#include <Arduino.h>
#include <math.h>

class Battery {
  public:
    // main Class
    Battery(void);
  
    // Functions
    //----------
    bool init(void);
	  float battery_mV(void);
	  float battery_pc(void);
    bool  is_battery_present(void);

  private:
    float read_mV(void);          // raw cell voltage, no presence handling
  public:

    // Board-specific scaling, injected at setup so lib/ stays independent of src/.
    // Defaults reproduce the Wemos D1 mini behaviour exactly, so a board that never
    // calls this behaves as it always has.
    void  configure(int pin, float divider, float absentMv);

    // One ADC read, both outputs. battery_mV() and battery_pc() each read
    // separately, so a CSV row sampled them at two different instants and could
    // straddle the absent threshold - a voltage in one column and an empty field
    // in the other, in the same row. Returns false when no cell is fitted, with
    // both outputs NAN.
    bool  read(float& mv, float& pc);
 
  private:
    int   analogPin  = A0;
    float _divider   = 1.0f;      // Vbatt / Vpin. Folded into the 4200 constant on 8266.
    float _absentMv  = 1025.0f;   // == the historic raw<250 threshold, in millivolts
    bool  batteryPresent = false;

};

#endif
