/**
 * buzzer.cpp - Buzzer implementation for XIAO nRF52840
 * Adapted from T3 remote: LEDC replaced with tone()/noTone().
 * All patterns identical to T3.
 *
 * Ikoka Nano: the J4 piezo has a pin per leg (D18/D19) instead of one buzzer
 * pin to ground, so it is driven differentially -- NRF_PWM1 puts both legs in
 * antiphase (6.6 Vpp across the piezo instead of 3.3 Vpp), audibly louder on
 * the bench. tone() is not used.
 *
 * Frequencies are the T3 patterns shifted down 300 Hz so the state-4 tone and
 * the button beep sit on the measured J4 piezo resonance, 2900 Hz (2026-12-13
 * sweep, differential drive; a weaker second peak sits near 4000 Hz).
 */

#include "buzzer.h"
#include "utilities.h"

BuzzerController buzzer;

const uint16_t BuzzerController::stateBaseFrequency[7] = {
  1700,  // State 0
  2100,  // State 1
  2400,  // State 2
  2700,  // State 3
  2900,  // State 4 (resonant)
  3100,  // State 5
  3300   // State 6
};

const uint16_t BUTTON_BEEP_FREQ     = 2900;
const uint16_t BUTTON_BEEP_DURATION = 20;
const uint16_t SWEEP_DURATION       = 150;
const uint16_t TONE_END_DELAY       = 50;

BuzzerController::BuzzerController() :
  buzzerState(BUZZER_IDLE),
  buzzerEndTime(0),
  patternStepTime(0),
  patternStep(0),
  sweepStartFreq(0),
  sweepEndFreq(0),
  sweepCurrentFreq(0),
  sweepStep(0),
  sweepStepTimeMs(0),
  sweepLastStepTime(0),
  _seqState(0),
  _seqBeeping(false)
{}

// Enable high drive mode (~50mA vs default ~10mA) for more volume.
// Resolved through g_ADigitalPinMap so it follows BUZZER_PIN rather than a
// hard-coded port/bit -- the piezo sits on P1.05/P1.03 here, not P1.12.
static void setHighDrive(uint8_t arduinoPin) {
  uint32_t nrfPin = g_ADigitalPinMap[arduinoPin];
  NRF_GPIO_Type* port = (nrfPin < 32) ? NRF_P0 : NRF_P1;
  uint32_t bit = nrfPin & 31;
  port->PIN_CNF[bit] &= ~(7UL << 8);
  port->PIN_CNF[bit] |=  (3UL << 8);   // H0H1
}

// ─── Differential PWM ─────────────────────────────────────────────────────────
// Channel 0 -> BUZZER_PIN, channel 1 -> BUZZER_GND_PIN with the polarity bit
// (0x8000) set, both at 50% duty: the two legs are always opposite. 8 MHz PWM
// clock keeps the 15-bit COUNTERTOP valid down to 245 Hz (sleep sweep ends at
// 300 Hz). tone() owns NRF_PWM2; this takes NRF_PWM1.
static NRF_PWM_Type* const BUZZ_PWM   = NRF_PWM1;
static const uint32_t      BUZZ_TOKEN = 0x425A5A52;  // "BZZR"
static const uint32_t      PWM_CLK_HZ = 8000000UL;
static uint16_t pwmSeq[4];        // EasyDMA source, must stay in RAM
static bool     pwmRunning = false;

void BuzzerController::begin() {
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(BUZZER_GND_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(BUZZER_GND_PIN, LOW);
  setHighDrive(BUZZER_PIN);
  setHighDrive(BUZZER_GND_PIN);

  HwPWM1.takeOwnership(BUZZ_TOKEN);
  BUZZ_PWM->MODE        = PWM_MODE_UPDOWN_Up;
  BUZZ_PWM->PRESCALER   = PWM_PRESCALER_PRESCALER_DIV_2;
  BUZZ_PWM->LOOP        = 0;
  BUZZ_PWM->DECODER     = (PWM_DECODER_LOAD_Individual     << PWM_DECODER_LOAD_Pos) |
                          (PWM_DECODER_MODE_RefreshCount   << PWM_DECODER_MODE_Pos);
  BUZZ_PWM->SEQ[0].PTR      = (uint32_t)pwmSeq;
  BUZZ_PWM->SEQ[0].CNT      = 4;
  BUZZ_PWM->SEQ[0].REFRESH  = 0;
  BUZZ_PWM->SEQ[0].ENDDELAY = 0;
}

void BuzzerController::startTone(uint16_t frequency) {
  if (frequency < 250) frequency = 250;
  uint16_t top = (uint16_t)(PWM_CLK_HZ / frequency);
  pwmSeq[0] = top / 2;
  pwmSeq[1] = (top / 2) | 0x8000;
  pwmSeq[2] = pwmSeq[3] = 0;

  if (!pwmRunning) {
    BUZZ_PWM->PSEL.OUT[0] = g_ADigitalPinMap[BUZZER_PIN];
    BUZZ_PWM->PSEL.OUT[1] = g_ADigitalPinMap[BUZZER_GND_PIN];
    BUZZ_PWM->ENABLE      = 1;
    pwmRunning = true;
  }
  BUZZ_PWM->COUNTERTOP        = top;
  BUZZ_PWM->TASKS_SEQSTART[0] = 1;   // plays once, then holds the last value
}

void BuzzerController::stopTone() {
  if (!pwmRunning) return;
  BUZZ_PWM->EVENTS_STOPPED = 0;
  BUZZ_PWM->TASKS_STOP     = 1;
  for (uint16_t i = 0; i < 1000 && !BUZZ_PWM->EVENTS_STOPPED; i++) { }
  BUZZ_PWM->ENABLE      = 0;
  BUZZ_PWM->PSEL.OUT[0] = 0xFFFFFFFF;
  BUZZ_PWM->PSEL.OUT[1] = 0xFFFFFFFF;
  pwmRunning = false;
  // Pins fall back to their GPIO output latch, LOW from begin(): no DC across the piezo.
}

void BuzzerController::playButtonPress() {
  if (buzzerState != BUZZER_IDLE && buzzerState != BUZZER_BEEP) return;
  buzzerState  = BUZZER_BEEP;
  buzzerEndTime = millis() + BUTTON_BEEP_DURATION;
  startTone(BUTTON_BEEP_FREQ);
}

void BuzzerController::playStateChange(uint8_t fromState, uint8_t toState) {
  fromState = (fromState > 6) ? 6 : fromState;
  toState   = (toState   > 6) ? 6 : toState;
  if (fromState == toState) return;

  if (toState == 1 && (fromState == 0 || fromState >= 2)) {
    playJumpToOne(); return;
  }
  if (toState == 0 && fromState == 1) {
    playJumpToZero(); return;
  }
  if (toState > fromState) {
    playUpwardSweep(stateBaseFrequency[fromState], stateBaseFrequency[toState], SWEEP_DURATION);
  } else {
    playDownwardSweep(stateBaseFrequency[fromState], stateBaseFrequency[toState], SWEEP_DURATION);
  }
}

void BuzzerController::playJumpToOne() {
  buzzerState   = BUZZER_PATTERN_TO_1;
  patternStep   = 0;
  patternStepTime = millis();
  startTone(2700);
}

void BuzzerController::playJumpToZero() {
  buzzerState   = BUZZER_PATTERN_TO_0;
  patternStep   = 0;
  patternStepTime = millis();
  startTone(3200);
}

void BuzzerController::playSleep() {
  // Obnoxious alarm: rapid 2500/500 Hz warble x8, then descending sweep
  buzzerState     = BUZZER_SLEEP;
  patternStep     = 0;
  patternStepTime = millis();
  startTone(2500);
}

void BuzzerController::playWake() {
  // Rising chime: 900 → 1700 → 3200 Hz
  buzzerState     = BUZZER_WAKE;
  patternStep     = 0;
  patternStepTime = millis();
  startTone(900);
}

void BuzzerController::setStateIndicator(uint8_t state) {
  _seqState = (state > 6) ? 6 : state;
  if (_seqState == 0) {
    _seqBeeping = false;
    if (buzzerState == BUZZER_IDLE) stopTone();
  }
}

void BuzzerController::update() {
  uint32_t now = millis();

  // ─── State indicator sequencer ────────────────────────────────────────────
  // 6 equal slots per 1000ms; slot=166ms, beep=120ms.
  // Slots 0..(state-1) active; rest silence. One-shot sounds override.
  if (_seqState > 0) {
    const uint32_t SLOT_MS = 166;
    const uint32_t BEEP_MS = 120;
    uint32_t posInCycle = now % 1000;
    uint8_t  slot       = (uint8_t)(posInCycle / SLOT_MS);
    if (slot > 5) slot  = 5;
    uint32_t posInSlot  = posInCycle % SLOT_MS;
    bool shouldBeep = (slot < _seqState) && (posInSlot < BEEP_MS);

    if (buzzerState == BUZZER_IDLE) {
      if (shouldBeep != _seqBeeping) {
        if (shouldBeep) startTone(stateBaseFrequency[_seqState]);
        else            stopTone();
        _seqBeeping = shouldBeep;
      }
    } else {
      _seqBeeping = false;  // one-shot playing — restart cleanly when done
    }
  }

  switch (buzzerState) {
    case BUZZER_IDLE:
      break;

    case BUZZER_BEEP:
      if (now >= buzzerEndTime) { stopTone(); buzzerState = BUZZER_IDLE; }
      break;

    case BUZZER_SWEEP_UP:
      if (now - sweepLastStepTime >= sweepStepTimeMs) {
        sweepLastStepTime = now;
        sweepCurrentFreq += sweepStep;
        if (sweepCurrentFreq >= sweepEndFreq) {
          startTone(sweepEndFreq);
          buzzerState   = BUZZER_ENDING;
          buzzerEndTime = now + TONE_END_DELAY;
        } else {
          startTone(sweepCurrentFreq);
        }
      }
      break;

    case BUZZER_SWEEP_DOWN:
      if (now - sweepLastStepTime >= sweepStepTimeMs) {
        sweepLastStepTime = now;
        sweepCurrentFreq += sweepStep; // sweepStep is negative
        if (sweepCurrentFreq <= sweepEndFreq) {
          startTone(sweepEndFreq);
          buzzerState   = BUZZER_ENDING;
          buzzerEndTime = now + TONE_END_DELAY;
        } else {
          startTone(sweepCurrentFreq);
        }
      }
      break;

    case BUZZER_PATTERN_TO_1:
      switch (patternStep) {
        case 0: if (now >= patternStepTime + 50) { startTone(900); patternStep++; patternStepTime = now; } break;
        case 1: if (now >= patternStepTime + 50) { startTone(2700); patternStep++; patternStepTime = now; } break;
        case 2: if (now >= patternStepTime + 50) { startTone(900); patternStep++; patternStepTime = now; } break;
        case 3: if (now >= patternStepTime + 80) { buzzerState = BUZZER_ENDING; buzzerEndTime = now + TONE_END_DELAY; } break;
      }
      break;

    case BUZZER_PATTERN_TO_0:
      if (now >= patternStepTime + 10) {
        patternStepTime = now;
        if (patternStep < 30) {
          float t = patternStep / 30.0f;
          uint16_t freq = 3200 - (uint16_t)(2700 * t * t);
          startTone(freq);
          patternStep++;
        } else {
          buzzerState   = BUZZER_ENDING;
          buzzerEndTime = now + TONE_END_DELAY;
        }
      }
      break;

    case BUZZER_SLEEP:
      // 8 warble steps (2500/500 Hz, 60 ms each) then descending sweep to 300 Hz
      switch (patternStep) {
        case 0: if (now >= patternStepTime + 60) { startTone(500);  patternStep++; patternStepTime = now; } break;
        case 1: if (now >= patternStepTime + 60) { startTone(2500); patternStep++; patternStepTime = now; } break;
        case 2: if (now >= patternStepTime + 60) { startTone(500);  patternStep++; patternStepTime = now; } break;
        case 3: if (now >= patternStepTime + 60) { startTone(2500); patternStep++; patternStepTime = now; } break;
        case 4: if (now >= patternStepTime + 60) { startTone(500);  patternStep++; patternStepTime = now; } break;
        case 5: if (now >= patternStepTime + 60) { startTone(2500); patternStep++; patternStepTime = now; } break;
        case 6: if (now >= patternStepTime + 60) { startTone(500);  patternStep++; patternStepTime = now; } break;
        case 7: if (now >= patternStepTime + 60) { playDownwardSweep(2500, 300, 500); } break;
      }
      break;

    case BUZZER_WAKE:
      // Rising chime: 900 → gap → 1700 → gap → 3200 Hz
      switch (patternStep) {
        case 0: if (now >= patternStepTime + 70)  { stopTone();      patternStep++; patternStepTime = now; } break;
        case 1: if (now >= patternStepTime + 25)  { startTone(1700); patternStep++; patternStepTime = now; } break;
        case 2: if (now >= patternStepTime + 70)  { stopTone();      patternStep++; patternStepTime = now; } break;
        case 3: if (now >= patternStepTime + 25)  { startTone(3200); patternStep++; patternStepTime = now; } break;
        case 4: if (now >= patternStepTime + 130) { buzzerState = BUZZER_ENDING; buzzerEndTime = now + TONE_END_DELAY; } break;
      }
      break;

    case BUZZER_ENDING:
      if (now >= buzzerEndTime) { stopTone(); buzzerState = BUZZER_IDLE; }
      break;
  }
}

void BuzzerController::playUpwardSweep(uint16_t startFreq, uint16_t endFreq, uint16_t durationMs) {
  uint16_t freqDiff = endFreq - startFreq;
  uint8_t  numSteps = 20;
  sweepStartFreq    = startFreq;
  sweepEndFreq      = endFreq;
  sweepCurrentFreq  = startFreq;
  sweepStep         = freqDiff / numSteps;
  if (sweepStep < 1) sweepStep = 1;
  sweepStepTimeMs   = durationMs / numSteps;
  sweepLastStepTime = millis();
  buzzerState       = BUZZER_SWEEP_UP;
  startTone(sweepStartFreq);
}

void BuzzerController::playDownwardSweep(uint16_t startFreq, uint16_t endFreq, uint16_t durationMs) {
  uint16_t freqDiff = startFreq - endFreq;
  uint8_t  numSteps = 20;
  sweepStartFreq    = startFreq;
  sweepEndFreq      = endFreq;
  sweepCurrentFreq  = startFreq;
  sweepStep         = -((int16_t)freqDiff / numSteps);
  if (sweepStep > -1) sweepStep = -1;
  sweepStepTimeMs   = durationMs / numSteps;
  sweepLastStepTime = millis();
  buzzerState       = BUZZER_SWEEP_DOWN;
  startTone(sweepStartFreq);
}
