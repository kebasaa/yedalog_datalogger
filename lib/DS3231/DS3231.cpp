#include "DS3231.h"

static const uint8_t DS3231_ADDR = 0x68;

// Registers
static const uint8_t REG_TIME    = 0x00;  // ss mm hh dow dd mo yy
static const uint8_t REG_ALARM1  = 0x07;  // ss mm hh dy/dt, bit7 of each = mask
static const uint8_t REG_CONTROL = 0x0E;  // EOSC BBSQW CONV RS2 RS1 INTCN A2IE A1IE
static const uint8_t REG_STATUS  = 0x0F;  // OSF - - - EN32k BSY A2F A1F

static const uint8_t OSF_BIT = 0x80;      // oscillator stopped since last set
static const uint8_t A1F_BIT = 0x01;      // alarm 1 fired
static const uint8_t EOSC_BIT  = 0x80;    // 0 = oscillator runs on the coin cell
static const uint8_t INTCN_BIT = 0x04;    // 1 = SQW is the alarm output
static const uint8_t A1IE_BIT  = 0x01;    // alarm 1 interrupt enable

static uint8_t bcd2dec(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
static uint8_t dec2bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

/* Civil <-> epoch (Howard Hinnant's days_from_civil). Self-contained on purpose:
   no TZ database and no mktime, so nothing can quietly apply a local offset to a
   logger whose every other timestamp is UTC. Lifted from the bring-up sketch in
   tools/bringup/02_ds3231, where it was verified against this same chip. */
static long days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (long)era * 146097 + (long)doe - 719468;
}

static void civil_from_days(long z, int& y, unsigned& m, unsigned& d) {
  z += 719468;
  const long era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const long yy = (long)yoe + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp + (mp < 10 ? 3 : -9);
  y = (int)(yy + (m <= 2));
}

struct Tm { int Y; uint8_t Mo, D, h, mi, s; };

static uint32_t to_epoch(int Y, uint8_t Mo, uint8_t D, uint8_t h, uint8_t mi, uint8_t s) {
  return (uint32_t)(days_from_civil(Y, Mo, D) * 86400L) + h * 3600UL + mi * 60UL + s;
}

static Tm from_epoch(uint32_t e) {
  Tm t;
  long days = (long)(e / 86400);
  uint32_t rem = e % 86400;
  unsigned m, d;
  int y;
  civil_from_days(days, y, m, d);
  t.Y = y; t.Mo = (uint8_t)m; t.D = (uint8_t)d;
  t.h = (uint8_t)(rem / 3600);
  t.mi = (uint8_t)((rem % 3600) / 60);
  t.s = (uint8_t)(rem % 60);
  return t;
}

DS3231::DS3231(void) {}

bool DS3231::rd(uint8_t reg, uint8_t* buf, uint8_t n) {
  Wire.beginTransmission(DS3231_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)DS3231_ADDR, (int)n) != n) return false;
  for (uint8_t i = 0; i < n; ++i) buf[i] = Wire.read();
  return true;
}

bool DS3231::wr(uint8_t reg, const uint8_t* buf, uint8_t n) {
  Wire.beginTransmission(DS3231_ADDR);
  Wire.write(reg);
  for (uint8_t i = 0; i < n; ++i) Wire.write(buf[i]);
  return Wire.endTransmission() == 0;
}

bool DS3231::read_status(uint8_t& status) {
  return rd(REG_STATUS, &status, 1);
}

bool DS3231::init(void) {
  uint8_t status;
  _present = read_status(status);
  // Leave OSF standing. It is the chip's own record that its time is untrusted,
  // and only write() may clear it - clearing it here would declare a garbage
  // clock valid purely because someone rebooted.
  _osf = _present ? ((status & OSF_BIT) != 0) : true;
  return _present;
}

bool DS3231::read(uint32_t& epoch) {
  uint8_t status;
  if (!read_status(status)) { _present = false; return false; }
  _present = true;
  _osf = (status & OSF_BIT) != 0;
  if (_osf) return false;

  uint8_t b[7];
  if (!rd(REG_TIME, b, 7)) return false;
  // Masks matter: bit 7 of seconds, bit 6 of hours (12/24) and the century bit in
  // the month register are not part of the value.
  epoch = to_epoch(2000 + bcd2dec(b[6]),          // year
                   bcd2dec(b[5] & 0x1F),          // month
                   bcd2dec(b[4] & 0x3F),          // day of month
                   bcd2dec(b[2] & 0x3F),          // hour, 24h
                   bcd2dec(b[1] & 0x7F),          // minute
                   bcd2dec(b[0] & 0x7F));         // second
  return true;
}

bool DS3231::write(uint32_t epoch) {
  Tm t = from_epoch(epoch);
  if (t.Y < 2000 || t.Y > 2099) return false;     // outside what the registers hold
  uint8_t b[7] = { dec2bcd(t.s), dec2bcd(t.mi), dec2bcd(t.h), 1,
                   dec2bcd(t.D), dec2bcd(t.Mo), dec2bcd((uint8_t)(t.Y - 2000)) };
  if (!wr(REG_TIME, b, 7)) return false;
  // The clock is trusted from here on, so clear OSF. Read-modify-write: the other
  // bits in this register are the alarm flags and the 32kHz enable.
  uint8_t status;
  if (read_status(status)) {
    uint8_t cleared = (uint8_t)(status & ~OSF_BIT);
    if (wr(REG_STATUS, &cleared, 1)) _osf = false;
  }
  _present = true;
  return true;
}

bool DS3231::alarm_fired(void) {
  uint8_t status;
  if (!read_status(status)) { _present = false; return false; }
  _present = true;
  return (status & A1F_BIT) != 0;
}

bool DS3231::clear_alarm_flag(void) {
  uint8_t status;
  if (!read_status(status)) return false;
  // Read-modify-write: the other bits here are OSF, the 32 kHz enable and the
  // alarm-2 flag, none of which this is entitled to disturb.
  uint8_t cleared = (uint8_t)(status & ~A1F_BIT);
  return wr(REG_STATUS, &cleared, 1);
}

bool DS3231::arm_alarm(uint32_t epoch) {
  Tm t = from_epoch(epoch);
  if (t.Y < 2000 || t.Y > 2099) return false;

  // Alarm 1, full date match: A1M1..A1M4 all 0 and DY/DT 0, so it matches one
  // instant rather than repeating. Note the consequence the caller must respect -
  // this matches a DAY OF MONTH, so a target dated the 31st in a 30-day month can
  // never occur. Only reachable with wake intervals of many days.
  uint8_t a[4] = { dec2bcd(t.s), dec2bcd(t.mi), dec2bcd(t.h), dec2bcd(t.D) };
  if (!wr(REG_ALARM1, a, 4)) return false;

  uint8_t c;
  if (!rd(REG_CONTROL, &c, 1)) return false;
  c &= (uint8_t)~EOSC_BIT;      // keep the oscillator running on the coin cell
  c |= INTCN_BIT;               // SQW becomes the alarm interrupt, not a square wave
  c |= A1IE_BIT;                // and alarm 1 is allowed to drive it
  if (!wr(REG_CONTROL, &c, 1)) return false;

  // Clear A1F LAST. Until this happens a previous alarm is still holding SQW
  // low; clearing it earlier in the sequence would release the latch before the
  // new alarm was armed, which on this board means powering off with no way back.
  return clear_alarm_flag();
}
