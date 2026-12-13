// Piezo bench test for Fork Ikoka Nano: PIEZO_A = P1.05, PIEZO_B = P1.07.
// Differential drive uses NRF_PWM1 directly: both channels 50% duty, channel B
// with inverted polarity, so the piezo sees +/-3.3 V (6.6 Vpp) instead of 3.3 Vpp.
//
// Commands (type then Enter):
//   s            sweep 1500..6000 Hz, 100 Hz steps, differential, prints each freq
//   d<hz>        2 s differential tone        e.g. d4000
//   e<hz>        2 s single-ended (A toggles, B LOW) for comparison
//   c<hz>        compare: 1 s single-ended, 0.5 s gap, 1 s differential
#include <Arduino.h>
#include <Adafruit_TinyUSB.h>

static const uint32_t PIN_A = 32 + 5;   // P1.05
static const uint32_t PIN_B = 32 + 7;   // P1.07
static uint16_t seq[4];

static void highDrive(uint32_t pin) {
  NRF_P1->PIN_CNF[pin - 32] = (GPIO_PIN_CNF_DIR_Output << GPIO_PIN_CNF_DIR_Pos) |
                              (GPIO_PIN_CNF_DRIVE_H0H1 << GPIO_PIN_CNF_DRIVE_Pos);
  NRF_P1->OUTCLR = 1UL << (pin - 32);
}

static void stopTone() {
  NRF_PWM1->TASKS_STOP = 1;
  delay(1);
  NRF_PWM1->ENABLE = 0;
  NRF_PWM1->PSEL.OUT[0] = NRF_PWM1->PSEL.OUT[1] = 0xFFFFFFFF;
  NRF_P1->OUTCLR = (1UL << 5) | (1UL << 7);
}

// diff = true: B is the inverse of A. diff = false: B stays LOW.
static void startTone(uint32_t hz, bool diff) {
  stopTone();
  uint16_t top = (uint16_t)(16000000UL / hz);
  seq[0] = top / 2;                              // ch0 (A), falling-first
  seq[1] = (uint16_t)((top / 2) | 0x8000);       // ch1 (B), rising-first = inverted
  seq[2] = seq[3] = 0;
  NRF_PWM1->PSEL.OUT[0] = PIN_A;
  NRF_PWM1->PSEL.OUT[1] = diff ? PIN_B : 0xFFFFFFFF;
  NRF_PWM1->ENABLE     = 1;
  NRF_PWM1->MODE       = PWM_MODE_UPDOWN_Up;
  NRF_PWM1->PRESCALER  = PWM_PRESCALER_PRESCALER_DIV_1;
  NRF_PWM1->COUNTERTOP = top;
  NRF_PWM1->LOOP       = 0;
  NRF_PWM1->DECODER    = (PWM_DECODER_LOAD_Individual << PWM_DECODER_LOAD_Pos) |
                         (PWM_DECODER_MODE_RefreshCount << PWM_DECODER_MODE_Pos);
  NRF_PWM1->SEQ[0].PTR = (uint32_t)seq;
  NRF_PWM1->SEQ[0].CNT = 4;
  NRF_PWM1->SEQ[0].REFRESH  = 0;
  NRF_PWM1->SEQ[0].ENDDELAY = 0;
  NRF_PWM1->TASKS_SEQSTART[0] = 1;   // holds the last value after the sequence
}

static uint32_t readNum() {
  uint32_t v = 0, t = millis();
  while (millis() - t < 300) {
    if (!Serial.available()) continue;
    int c = Serial.peek();
    if (c < '0' || c > '9') break;
    v = v * 10 + (Serial.read() - '0'); t = millis();
  }
  return v;
}

void setup() {
  highDrive(PIN_A); highDrive(PIN_B);
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 4000) delay(10);
  Serial.println("buzz test: s = sweep, d<hz> diff, e<hz> single, c<hz> compare");
}

void loop() {
  if (!Serial.available()) return;
  int c = Serial.read();
  if (c == 's') {
    Serial.println("SWEEP differential 1500..6000 Hz, 100 Hz steps, 400 ms each");
    for (uint32_t f = 1500; f <= 6000; f += 100) {
      Serial.printf("  %u Hz\n", f);
      startTone(f, true); delay(400);
    }
    stopTone(); Serial.println("sweep done");
  } else if (c == 'd' || c == 'e') {
    uint32_t f = readNum(); if (!f) f = 4000;
    Serial.printf("%s %u Hz, 2 s\n", c == 'd' ? "DIFF" : "SINGLE", f);
    startTone(f, c == 'd'); delay(2000); stopTone();
  } else if (c == 'c') {
    uint32_t f = readNum(); if (!f) f = 4000;
    Serial.printf("COMPARE %u Hz: single-ended 1 s ... then differential 1 s\n", f);
    startTone(f, false); delay(1000); stopTone(); delay(500);
    startTone(f, true);  delay(1000); stopTone();
    Serial.println("done");
  }
}
