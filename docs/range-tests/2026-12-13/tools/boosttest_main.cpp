// Bench test: hold D3 (E22 RST + MT3608B boost EN) HIGH so the E22 supply
// pad can be measured with a multimeter. No E22 fitted. Send '1' = boost on
// (auto-off after 60 s), '0' = off. Boots with boost OFF.
#include <Arduino.h>
#include <Adafruit_TinyUSB.h>
static uint32_t onSince = 0;
static bool on = false;
static void set(bool v) {
  on = v; digitalWrite(D3, v ? HIGH : LOW); onSince = millis();
  Serial.println(v ? "BOOST ON  (D3 HIGH) -- measure E22 VCC now, auto-off in 60 s"
                   : "BOOST OFF (D3 LOW)");
}
void setup() {
  pinMode(D3, OUTPUT); digitalWrite(D3, LOW);
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 4000) delay(10);
  Serial.println("boost test: '1' = on 60 s, '0' = off");
}
void loop() {
  if (Serial.available()) { int c = Serial.read(); if (c == '1') set(true); else if (c == '0') set(false); }
  if (on && millis() - onSince > 60000) set(false);
}
