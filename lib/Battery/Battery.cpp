/*
 * Battery reading
 */

#include "Battery.h"

Battery::Battery(void){
  // Battery
}

void Battery::configure(int pin, float divider, float absentMv){
  analogPin = pin;
  _divider  = divider;
  _absentMv = absentMv;
}

bool Battery::init(void){
  pinMode(analogPin, INPUT);

  return(is_battery_present());
}

bool Battery::is_battery_present(void){
  // A voltage test, not a raw-count test. The raw scale differs between a 10-bit
  // 8266 and a 12-bit S3, so a threshold expressed in counts means two different
  // voltages on the two boards.
  float mv = read_mV();
  batteryPresent = (mv >= _absentMv);
  return(batteryPresent);
}
    
float Battery::read_mV(void){
#if defined(ARDUINO_ARCH_ESP32)
  // Do NOT port the 8266 arithmetic. That line folds a 10-bit ADC, the Wemos
  // 220k/100k divider and a 4.2 V full scale into a single constant, and none of
  // those hold here: the S3 ADC is 12-bit and its front end is 0-3.3 V through a
  // nonlinear 11 dB attenuator.
  //
  // analogReadMilliVolts() applies the chip factory calibration and returns
  // millivolts AT THE PIN, sidestepping both the resolution and the attenuator
  // curve. Multiply by the divider ratio and the answer is the cell voltage.
  return analogReadMilliVolts(analogPin) * _divider;
#else
  return (analogRead(analogPin) / 1024.0 * 4200) * _divider;   // _divider is 1.0 here
#endif
}

float Battery::battery_mV(void){
  float mv, pc;
  read(mv, pc);
  return mv;
}

// Percentage from millivolts, clamped.
//
// The clamp is not cosmetic. DL_BATT_ABSENT_MV (2500) sits BELOW the 0 % point
// (3000), so a node at 2.6 V is declared present and reported at -33 %; a freshly
// charged 4.3 V cell reports 108 %. Both are real readings this has produced.
// A flat cell should read 0 % and still show its true voltage, which is more use
// than either a negative number or vanishing from the log entirely.
static float mv_to_pc(float mv){
  if(isnan(mv)) return NAN;
  float pc = (mv - 3000) * 100 / 1200;   // 3000 mV = 0 %, 4200 mV = 100 %
  if(pc < 0)   pc = 0;
  if(pc > 100) pc = 100;
  return pc;
}

bool Battery::read(float& mv, float& pc){
  float v = read_mV();
  batteryPresent = (v >= _absentMv);
  mv = batteryPresent ? v : NAN;
  pc = mv_to_pc(mv);
  return batteryPresent;
}

float Battery::battery_pc(void){
  float mv, pc;
  read(mv, pc);
  return pc;
}
