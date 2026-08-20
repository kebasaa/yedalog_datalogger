/*
 * COSIME bring-up 2 - DS3231, the alarm, and the power latch together.
 *
 * This is the riskiest mechanism in the project, so it gets proven here in isolation
 * before H4 or the datalogger are anywhere near it.
 *
 * How the board wakes: the DS3231 SQW output is NOT connected to any GPIO. It goes to
 * a MOSFET gate (U7) and switches the 3.3V rail on. SQW stays low - and the rail stays
 * up - until the alarm flag A1F is cleared. GPIO3 is what holds the rail on afterwards.
 * Hence the one ordering rule that must never be broken:
 *
 *      assert GPIO3  BEFORE  clearing A1F
 *
 * Do it the other way round and the board switches itself off mid-boot, forever. The
 * "brick" command below demonstrates exactly that, on purpose, so the failure is
 * recognised once on a bench rather than discovered in a field deployment.
 *
 * RUN ON BATTERY. On USB the DevKitC regulator feeds the module from VBUS and none of
 * the power behaviour is real.
 */
#include <Arduino.h>
#include <Wire.h>

static const uint8_t PIN_LATCH  = 3;
static const uint8_t PIN_LED    = 2;
static const uint8_t PIN_BUTTON = 21;
static const uint8_t PIN_SDA    = 8;
static const uint8_t PIN_SCL    = 9;
static const uint8_t DS3231_ADDR = 0x68;

/* The TCA9548A address is GPIO-selected on this board, not strapped. Left alone it
   lands on 0x70 via the breakout's own pull-downs - confirmed by scanning before
   these were ever driven - but relying on that is relying on a part of the module
   the schematic does not show. Drive them, so 0x70 is a decision rather than luck. */
static const uint8_t PIN_MUX_A0 = 38;
static const uint8_t PIN_MUX_A1 = 47;
static const uint8_t PIN_MUX_A2 = 48;
static const uint8_t MUX_ADDR   = 0x70;

// Registers
static const uint8_t REG_TIME    = 0x00;   // ss mm hh dow dd mo yy
static const uint8_t REG_ALARM1  = 0x07;   // ss mm hh dy/dt, bit7 of each = mask
static const uint8_t REG_CONTROL = 0x0E;   // EOSC BBSQW CONV RS2 RS1 INTCN A2IE A1IE
static const uint8_t REG_STATUS  = 0x0F;   // OSF - - - EN32k BSY A2F A1F
static const uint8_t REG_TEMP    = 0x11;

/*
 * initVariant() is the earliest hook Arduino offers and the only one available to the
 * real firmware: H4 defines setup() itself (H4.cpp:392) and calls the weak h4setup()
 * from it. The core declares initVariant() weak (esp32-hal-misc.c:222) and calls it
 * from initArduino() at :308 - after init(), so the GPIO HAL is up and pinMode is
 * legal, but before the Arduino task and before any of our constructors.
 */
extern "C" void initVariant() {
    pinMode(PIN_LATCH, OUTPUT);
    digitalWrite(PIN_LATCH, HIGH);      // hold the rail on, first thing
}

static uint8_t bcd2dec(uint8_t v){ return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
static uint8_t dec2bcd(uint8_t v){ return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static bool rd(uint8_t reg, uint8_t* buf, uint8_t n) {
    Wire.beginTransmission(DS3231_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)DS3231_ADDR, (int)n) != n) return false;
    for (uint8_t i = 0; i < n; ++i) buf[i] = Wire.read();
    return true;
}
static bool wr(uint8_t reg, const uint8_t* buf, uint8_t n) {
    Wire.beginTransmission(DS3231_ADDR);
    Wire.write(reg);
    for (uint8_t i = 0; i < n; ++i) Wire.write(buf[i]);
    return Wire.endTransmission() == 0;
}
static bool rd1(uint8_t reg, uint8_t& v){ return rd(reg, &v, 1); }
static bool wr1(uint8_t reg, uint8_t v){ return wr(reg, &v, 1); }

/* Civil <-> epoch, days_from_civil. Self-contained on purpose: no TZ database and no
   mktime, so nothing can quietly apply a local offset to a UTC logger. */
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
static uint32_t to_epoch(int Y, uint8_t Mo, uint8_t D, uint8_t h, uint8_t mi, uint8_t s) {
    return (uint32_t)(days_from_civil(Y, Mo, D) * 86400L) + h * 3600UL + mi * 60UL + s;
}

struct Tm { int Y; uint8_t Mo, D, h, mi, s; };
static Tm from_epoch(uint32_t e) {
    Tm t; long days = (long)(e / 86400); uint32_t rem = e % 86400;
    unsigned m, d; int y; civil_from_days(days, y, m, d);
    t.Y = y; t.Mo = (uint8_t)m; t.D = (uint8_t)d;
    t.h = (uint8_t)(rem / 3600); t.mi = (uint8_t)((rem % 3600) / 60); t.s = (uint8_t)(rem % 60);
    return t;
}

static bool read_clock(uint32_t& epoch) {
    uint8_t b[7];
    if (!rd(REG_TIME, b, 7)) return false;
    epoch = to_epoch(2000 + bcd2dec(b[6]), bcd2dec(b[5] & 0x1F), bcd2dec(b[4]),
                     bcd2dec(b[2] & 0x3F), bcd2dec(b[1]), bcd2dec(b[0] & 0x7F));
    return true;
}
static bool write_clock(uint32_t epoch) {
    Tm t = from_epoch(epoch);
    uint8_t b[7] = { dec2bcd(t.s), dec2bcd(t.mi), dec2bcd(t.h), 1,
                     dec2bcd(t.D), dec2bcd(t.Mo), dec2bcd((uint8_t)(t.Y - 2000)) };
    if (!wr(REG_TIME, b, 7)) return false;
    uint8_t st;                                   // clear OSF: the clock is trusted now
    if (rd1(REG_STATUS, st)) wr1(REG_STATUS, (uint8_t)(st & ~0x80));
    return true;
}

/* Alarm 1, full date match (A1M1..A1M4 = 0, DY/DT = 0) - fires once, at one instant. */
static bool arm_alarm(uint32_t epoch) {
    Tm t = from_epoch(epoch);
    uint8_t a[4] = { dec2bcd(t.s), dec2bcd(t.mi), dec2bcd(t.h), dec2bcd(t.D) };
    if (!wr(REG_ALARM1, a, 4)) return false;
    uint8_t c;
    if (!rd1(REG_CONTROL, c)) return false;
    c &= ~0x80;             // EOSC = 0, oscillator keeps running on the coin cell
    c |=  0x04;             // INTCN = 1, SQW becomes the alarm interrupt output
    c |=  0x01;             // A1IE = 1
    if (!wr1(REG_CONTROL, c)) return false;
    uint8_t st;             // clear A1F last - see the ordering rule at the top
    if (!rd1(REG_STATUS, st)) return false;
    return wr1(REG_STATUS, (uint8_t)(st & ~0x01));
}

static void print_time(const char* label, uint32_t e) {
    Tm t = from_epoch(e);
    Serial.printf("%s %04d-%02u-%02u %02u:%02u:%02u UTC (epoch %lu)\n",
                  label, t.Y, t.Mo, t.D, t.h, t.mi, t.s, (unsigned long)e);
}

static void cmd_scan() {
    Serial.println(F("scanning main I2C bus..."));
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; ++a) {
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0) {
            const char* who = (a == 0x68) ? " DS3231"
                            : (a == 0x70) ? " TCA9548A"
                            : (a == 0x10) ? " XA1110 GPS"
                            : (a == 0x57) ? " AT24C32 EEPROM" : "";
            Serial.printf("  0x%02X%s\n", a, who);
            ++found;
        }
    }
    Serial.printf("%d device(s)\n", found);
    if (!found) Serial.println(F("  none - check pull-ups, and that the mux address pins are driven"));
}

/* Scan behind one TCA9548A channel. The sensor heads hang off channels 0 and 1
   (J13/J14), so nothing on them can ever appear in a main-bus scan - which is the
   usual reason a working sensor board looks absent. */
static void cmd_mux(int ch) {
    Wire.beginTransmission(MUX_ADDR);
    Wire.write(ch < 0 ? 0x00 : (uint8_t)(1 << ch));
    if (Wire.endTransmission() != 0) { Serial.println(F("mux not responding at 0x70")); return; }
    if (ch < 0) { Serial.println(F("all mux channels closed")); return; }

    delay(20);                                   // let the channel settle
    Serial.printf("scanning behind mux channel %d...\n", ch);
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; ++a) {
        if (a == MUX_ADDR) continue;                 // the mux answers on every channel
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0) {
            /* 0x77 is ambiguous on this hardware: it is the SEN0465's default
               (lib/SEN0465/SEN0465.h) and also a BME280 alternate. Say so rather
               than guess - on a head carrying both, only one of them can be there. */
            const char* who = (a == 0x61) ? " SCD30 (CO2)"
                            : (a == 0x76) ? " BME280 (T/RH/P)"
                            : (a == 0x77) ? " SEN0465 (O2), or a BME280 on its alt address"
                            : (a == 0x5A) ? " MLX90614 (IR)"
                            : (a == 0x48) ? " ADS1115 (ADC)" : "";
            Serial.printf("  0x%02X%s\n", a, who);
            ++found;
        }
    }
    Serial.printf("%d device(s) on channel %d\n", found, ch);
    Wire.beginTransmission(MUX_ADDR);                // leave the bus closed behind us
    Wire.write((uint8_t)0x00);
    Wire.endTransmission();
}

/* Scan a sensor head plugged into J8 "Ext_1" instead of J13.
 *
 * J8 is NOT on the I2C bus - its pins 3/4 are raw GPIO5/GPIO4 - but it carries the
 * same GND/+3V3/SDA/SCL pin ORDER as J13, so a head plugged in there is powered and
 * its bus lines land on two spare GPIOs. The ESP32 has a second I2C peripheral, so
 * we can simply put a bus on them and talk to the head with the TCA9548A entirely
 * out of the picture. That separates "is the head alive?" from "is the mux path
 * working?", which is the one question the mux scans cannot answer.
 *
 * J8 has no pull-up resistors of its own (the mux channels do), so this leans on the
 * ESP32 internal pull-ups - around 45k, weak for I2C. Fine at 50 kHz on a short
 * cable; if it is marginal you get nothing rather than corruption, so a positive
 * result here is trustworthy and a negative one is not conclusive on its own.
 */
static const uint8_t PIN_ALT_SDA = 5;      // J8 pin 3 - same position as SDA on J13
static const uint8_t PIN_ALT_SCL = 4;      // J8 pin 4 - same position as SCL on J13
static bool alt_started = false;

static void cmd_alt() {
    if (!alt_started) {
        pinMode(PIN_ALT_SDA, INPUT_PULLUP);
        pinMode(PIN_ALT_SCL, INPUT_PULLUP);
        Wire1.begin(PIN_ALT_SDA, PIN_ALT_SCL, 50000);
        Wire1.setTimeOut(300);
        alt_started = true;
        delay(50);
    }
    Serial.printf("scanning J8 (GPIO%u=SDA, GPIO%u=SCL, internal pull-ups)...\n",
                  PIN_ALT_SDA, PIN_ALT_SCL);
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; ++a) {
        Wire1.beginTransmission(a);
        if (Wire1.endTransmission() == 0) {
            const char* who = (a == 0x61) ? " SCD30 (CO2)"
                            : (a == 0x76) ? " BME280 (T/RH/P)"
                            : (a == 0x77) ? " SEN0465 (O2), or a BME280 on its alt address"
                            : "";
            Serial.printf("  0x%02X%s\n", a, who);
            ++found;
        }
    }
    Serial.printf("%d device(s) on J8\n", found);
    if (!found)
        Serial.println(F("  nothing - head unpowered, cable reversed, or the internal pull-ups are too weak"));
}

/* Read the bus lines as plain inputs, before any I2C peripheral touches them.
 *
 * An idle I2C bus reads HIGH on both lines. A line stuck LOW means something is
 * holding it down - a short, a reversed cable putting GND on a bus pin, or a device
 * clamping it. This distinguishes those from "no pull-ups" (lines float, read
 * unpredictably) and from "no device" (lines HIGH, scan NACKs instantly).
 *
 * Worth doing before trusting any scan result: a scan that times out on every
 * address is reporting a stuck bus, not an empty one, and those look identical if
 * you only read the device count.
 */
static void cmd_pins() {
    const uint8_t pins[]  = { PIN_SDA, PIN_SCL, PIN_ALT_SDA, PIN_ALT_SCL };
    const char*   names[] = { "main SDA (GPIO8)", "main SCL (GPIO9)",
                              "J8 pin3  (GPIO5)", "J8 pin4  (GPIO4)" };
    Serial.println(F("floating read (no pull-up):"));
    for (int i = 0; i < 4; ++i) { pinMode(pins[i], INPUT); }
    delay(5);
    for (int i = 0; i < 4; ++i) Serial.printf("  %-18s %s\n", names[i], digitalRead(pins[i]) ? "HIGH" : "LOW");
    Serial.println(F("with internal pull-up:"));
    for (int i = 0; i < 4; ++i) { pinMode(pins[i], INPUT_PULLUP); }
    delay(5);
    for (int i = 0; i < 4; ++i) Serial.printf("  %-18s %s\n", names[i], digitalRead(pins[i]) ? "HIGH" : "LOW");
    Serial.println(F("expect: main bus HIGH/HIGH (4k7 externals). A J8 line stuck LOW"));
    Serial.println(F("        with the pull-up on = shorted, or a reversed cable."));
}

static void cmd_regs() {
    uint8_t c, st, tb[2];
    if (!rd1(REG_CONTROL, c) || !rd1(REG_STATUS, st)) { Serial.println(F("read failed")); return; }
    Serial.printf("control 0x%02X  EOSC=%u INTCN=%u A1IE=%u\n", c, (c >> 7) & 1, (c >> 2) & 1, c & 1);
    Serial.printf("status  0x%02X  OSF=%u  A1F=%u  (OSF set = oscillator stopped, time not trustworthy)\n",
                  st, (st >> 7) & 1, st & 1);
    if (rd(REG_TEMP, tb, 2))
        Serial.printf("temp    %.2f C\n", (float)(int8_t)tb[0] + ((tb[1] >> 6) * 0.25f));
}

static void power_off(bool brick) {
    if (brick) Serial.println(F("BRICK: opening the latch, then clearing A1F - wrong order on purpose"));
    Serial.println(F("releasing GPIO3..."));
    Serial.flush();
    digitalWrite(PIN_LATCH, LOW);
    if (brick) { uint8_t st; if (rd1(REG_STATUS, st)) wr1(REG_STATUS, (uint8_t)(st & ~0x01)); }
    /* Still here two seconds later means the latch is not in control - the expected
       outcome on USB. Saying so saves the classic hour of "I released the pin and
       nothing happened, is the hardware broken?". */
    delay(2000);
    Serial.println(F("STILL ALIVE - the latch is not in control (USB attached?)"));
    digitalWrite(PIN_LATCH, HIGH);
}

void setup() {
    Serial.begin(115200);
    delay(300);
    pinMode(PIN_LED, OUTPUT);
    pinMode(PIN_BUTTON, INPUT);         // external pull-up + RC debounce are on the board
    pinMode(PIN_MUX_A0, OUTPUT); digitalWrite(PIN_MUX_A0, LOW);
    pinMode(PIN_MUX_A1, OUTPUT); digitalWrite(PIN_MUX_A1, LOW);
    pinMode(PIN_MUX_A2, OUTPUT); digitalWrite(PIN_MUX_A2, LOW);
    Wire.begin(PIN_SDA, PIN_SCL);
    /* The SCD30 stretches SCL for up to 150 ms (see dl_objects.h:229 in the main
       project). ESP32 Wire defaults to a 50 ms timeout, so a stretching device is
       reported as absent rather than slow - the ESP8266 build raises this via
       setClockStretchLimit(), which has no ESP32 equivalent in dl_i2c_apply_limits().
       Slow the bus down too: long ribbon cables to a sensor head are not 400 kHz. */
    Wire.setTimeOut(300);
    Wire.setClock(50000);
    Serial.println();
    Serial.println(F("COSIME bring-up 2: DS3231 + alarm + latch"));
    Serial.printf("GPIO%u asserted in initVariant() before setup() ran\n", PIN_LATCH);

    uint8_t st;
    if (!rd1(REG_STATUS, st)) {
        Serial.println(F("DS3231 NOT RESPONDING - run 'scan'"));
    } else {
        Serial.printf("woke with A1F=%u OSF=%u -> %s\n", st & 1, (st >> 7) & 1,
                      (st & 1) ? "ALARM wake" : "button / first power-on");
        uint32_t e;
        if (read_clock(e)) print_time("clock now:", e);
    }
    Serial.println(F("type 'help'"));
}

void loop() {
    static uint32_t last = 0;
    if (millis() - last >= 1000) { last = millis(); digitalWrite(PIN_LED, !digitalRead(PIN_LED)); }

    if (!Serial.available()) return;
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (!line.length()) return;

    if (line == "help") {
        Serial.println(F("scan                I2C scan (main bus)"));
        Serial.println(F("mux N               scan behind mux channel N (heads are on 0 and 1)"));
        Serial.println(F("muxoff              close all mux channels"));
        Serial.println(F("alt                 scan a head plugged into J8 (GPIO5/GPIO4)"));
        Serial.println(F("pins                read bus lines as inputs (stuck-low check)"));
        Serial.println(F("time                read the clock"));
        Serial.println(F("set Y M D h m s     set the clock (UTC)"));
        Serial.println(F("regs                control / status / temperature"));
        Serial.println(F("alarm N             wake N seconds from now"));
        Serial.println(F("off                 release the latch"));
        Serial.println(F("badalarm            arm an alarm in the PAST - will never wake"));
        Serial.println(F("brick               clear A1F with the latch open - dies instantly"));
    }
    else if (line == "scan") cmd_scan();
    else if (line.startsWith("mux ")) cmd_mux(line.substring(4).toInt());
    else if (line == "muxoff") cmd_mux(-1);
    else if (line == "alt") cmd_alt();
    else if (line == "pins") cmd_pins();
    else if (line == "regs") cmd_regs();
    else if (line == "time") {
        uint32_t e;
        if (read_clock(e)) print_time("clock now:", e); else Serial.println(F("read failed"));
    }
    else if (line.startsWith("set ")) {
        int Y, Mo, D, h, mi, s;
        if (sscanf(line.c_str() + 4, "%d %d %d %d %d %d", &Y, &Mo, &D, &h, &mi, &s) == 6) {
            uint32_t e = to_epoch(Y, (uint8_t)Mo, (uint8_t)D, (uint8_t)h, (uint8_t)mi, (uint8_t)s);
            Serial.println(write_clock(e) ? F("clock set") : F("write failed"));
            print_time("now:", e);
        } else Serial.println(F("usage: set 2026 8 18 14 30 0"));
    }
    else if (line.startsWith("alarm ")) {
        uint32_t now_e;
        if (!read_clock(now_e)) { Serial.println(F("clock read failed")); return; }
        long n = line.substring(6).toInt();
        if (n < 5) { Serial.println(F("use at least 5 s of lead")); return; }
        uint32_t next = now_e + (uint32_t)n;
        if (!arm_alarm(next)) { Serial.println(F("alarm write failed")); return; }
        /* Verify against the clock, not against what we think we wrote. An alarm in
           the past never fires, and that is indistinguishable from a dead board. The
           real firmware must do this same check after every arm. */
        uint32_t check;
        if (read_clock(check) && next <= check) Serial.println(F("WARNING: alarm is already in the past"));
        print_time("alarm at:", next);
        Serial.println(F("now type 'off' - on battery the board dies and comes back then"));
    }
    else if (line == "badalarm") {
        uint32_t now_e;
        if (!read_clock(now_e)) { Serial.println(F("clock read failed")); return; }
        arm_alarm(now_e - 60);
        Serial.println(F("armed 60 s in the PAST. 'off' now and it will NEVER wake -"));
        Serial.println(F("press SW2 to recover. This is what an overrunning wake looks like."));
    }
    else if (line == "off")   power_off(false);
    else if (line == "brick") power_off(true);
    else Serial.println(F("unknown - type 'help'"));
}
