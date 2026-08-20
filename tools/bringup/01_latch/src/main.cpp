/*
 * COSIME bring-up 1 - the power latch, and nothing else.
 *
 * The board's 3.3V rail is switched by a P-FET (U9) whose gate is held by a latch
 * (U7). Two things can close that latch: the DS3231 SQW line going low (the alarm),
 * or the SW2 button. Once the rail is up, GPIO3 ("TURN_OFF") is what KEEPS it up -
 * release it and the board removes its own power.
 *
 * So the single most important instruction in the whole firmware is the one that
 * asserts GPIO3, and it has to happen before anything else can go wrong.
 *
 * RUN THIS ON BATTERY. On USB the DevKitC's own regulator feeds the module from
 * VBUS, the latch is not in control, and a successful "off" proves nothing.
 */
#include <Arduino.h>

static const uint8_t PIN_LATCH  = 3;    // TURN_OFF - HIGH holds the rail on
static const uint8_t PIN_LED    = 2;    // User_LED via R18
static const uint8_t PIN_BUTTON = 21;   // SW3 "WiFi" button, active low, ext pull-up

/*
 * initVariant() is the earliest hook Arduino offers and the ONLY one available here.
 * H4 defines setup() itself (H4.cpp:392) and calls the weak h4setup() from it, so in
 * the real firmware setup() is not ours to use. initVariant() is declared weak by the
 * core (esp32-hal-misc.c:222) and called from initArduino() at :308 - after init(),
 * so the GPIO HAL is up and pinMode/digitalWrite are legal, but before the Arduino
 * task and before any constructor of ours.
 *
 * The same hook exists on ESP8266, where it does nothing - which is what lets the
 * real dl_board.h carry one definition for both boards.
 */
extern "C" void initVariant() {
#ifndef BRINGUP_NO_LATCH
    pinMode(PIN_LATCH, OUTPUT);
    digitalWrite(PIN_LATCH, HIGH);      // hold our own power on
#endif
}

static bool latched = true;

static void release_latch() {
    Serial.println(F("releasing GPIO3 - on battery the board should die NOW"));
    Serial.flush();
    digitalWrite(PIN_LATCH, LOW);
    latched = false;
    /*
     * If we are still here two seconds later the latch is not in control. That is
     * the expected outcome on USB, and saying so out loud saves the classic hour of
     * "I released the pin and nothing happened, is the hardware broken?".
     */
    delay(2000);
    Serial.println(F("STILL ALIVE - the latch is not in control (USB attached?)"));
    Serial.println(F("re-asserting so the board stays usable"));
    digitalWrite(PIN_LATCH, HIGH);
    latched = true;
}

void setup() {
    Serial.begin(115200);
    delay(300);
    Serial.println();
    Serial.println(F("COSIME bring-up 1: latch"));
    Serial.printf("GPIO%u asserted in initVariant() before setup() ran\n", PIN_LATCH);
    Serial.println(F("type 'off' to release the latch"));
    pinMode(PIN_LED, OUTPUT);
    pinMode(PIN_BUTTON, INPUT);         // external pull-up + RC debounce on the board
}

void loop() {
    static uint32_t last_blink = 0, last_report = 0;
    static int      last_button = -1;
    uint32_t now = millis();

    if (now - last_blink >= 500) { last_blink = now; digitalWrite(PIN_LED, !digitalRead(PIN_LED)); }

    // Report the button on change only - it is a human input, not a signal to poll at.
    int b = digitalRead(PIN_BUTTON);
    if (b != last_button) {
        last_button = b;
        Serial.printf("[%7lu] button %s\n", (unsigned long)now, b ? "released" : "PRESSED");
    }

    if (now - last_report >= 2000) {
        last_report = now;
        Serial.printf("[%7lu] alive, latch=%s\n", (unsigned long)now, latched ? "HIGH" : "low");
    }

    if (Serial.available()) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        if (cmd == "off") release_latch();
        else if (cmd.length()) Serial.println(F("commands: off"));
    }
}
