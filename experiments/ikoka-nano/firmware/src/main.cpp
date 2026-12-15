#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>
#include <Button2.h>
#include <nrf_gpio.h>
#include "utilities.h"
#include "lorastruct.h"
#include "lora_init.h"
#include "buzzer.h"
#include "ble_interface.h"

#define DEBUG
#ifdef DEBUG
  #define DBG(x)          Serial.println(x)
  #define DBGF(fmt, ...)  Serial.printf((fmt "\n"), ##__VA_ARGS__)
#else
  #define DBG(x)
  #define DBGF(fmt, ...)
#endif

// ─── LoRa ────────────────────────────────────────────────────────────────────
Module    radioMod(LORA_CS_PIN, LORA_DIO1_PIN, LORA_RST_PIN, LORA_BUSY_PIN, SPI);
SX1262    lora(&radioMod);
static bool loraReady = false;

volatile bool radioIRQ = false;
void dio1ISR() { radioIRQ = true; }   // no IRAM_ATTR on nRF52840

// ─── Packet loss tracking (20-second window, same as T3) ─────────────────────
static uint8_t  lastMetricsSeq          = 0;
static uint16_t metricsReceivedThisWindow = 0;
static uint16_t metricsLostThisWindow   = 0;
static float    packetLossPercent       = 0.0f;
static uint32_t windowStartTime        = 0;
const  uint32_t PACKET_LOSS_WINDOW_MS  = 20000;

// ─── State tracking (T3 convention) ──────────────────────────────────────────
uint8_t txSeq          = 0;
uint8_t awaitingSeq    = 0;
uint8_t desiredState   = 0;
uint8_t confirmedState = 0;

volatile bool metricsDirty = false;
uint32_t buttonEventCounter = 0;

#define IKOKA_FW_VERSION "ikoka-0.2"

// ─── Deep sleep ───────────────────────────────────────────────────────────────
// Sleep:  at state 0, hold DOWN 10 s -> constant alarm for SLEEP_CONFIRM_WINDOW_MS
//         -> double-click UP during it -> sleep. Otherwise nothing happens.
// Wake:   hold DOWN 5 s -> welcome jingle -> normal operation.
// Auto:   30 min without a button press or phone activity, at state 0.
// State handling is untouched: away from state 0 DOWN behaves exactly as before.
static const uint32_t SLEEP_TIMEOUT_MS        = 30UL * 60UL * 1000UL;  // 30 minutes
static const uint32_t SLEEP_HOLD_MS           = 10000;  // hold DOWN this long ...
static const uint32_t SLEEP_CONFIRM_WINDOW_MS = 2000;   // ... then double-click UP within this
static const uint32_t WAKE_HOLD_MS            = 5000;   // hold DOWN this long to wake
static uint32_t lastActivityTime       = 0;

// Manual sleep gesture state
static bool     sleepConfirmActive = false;
static uint32_t sleepConfirmStart  = 0;
static const uint32_t UP_LOCKOUT_MS = 1500;  // UP released this long before it counts again
static bool     upLockoutActive    = false;
static uint32_t upLockoutUntil     = 0;

static uint8_t  bootReason = BOOT_POWER_ON;

// Elapsed time since t, from a fresh millis() read. A button handler earlier in
// the same loop() iteration can set lastActivityTime a tick after loop()'s cached
// `now` was captured -- plain `now - lastActivityTime` would then underflow (both
// are uint32_t) and read as ~49 days idle, firing deep sleep on the very button
// press that should have reset the timer. The signed subtraction, clamped to 0,
// makes that structurally impossible: a timestamp that's (even momentarily) in
// the future relative to "now" always reads as zero elapsed, never as huge.
uint32_t elapsedSince(uint32_t t) {
  int32_t d = (int32_t)(millis() - t);
  return d > 0 ? (uint32_t)d : 0;
}

// Only at state 0, and only once the winch has ACKed it (a failed command
// leaves confirmedState at the old value, so an un-ACKed DOWN-to-0 keeps the
// remote awake).
bool atStateZero() {
  return desiredState == 0 && confirmedState == 0;
}

static uint8_t decodeBootReason(uint32_t r) {
  if (r & POWER_RESETREAS_LOCKUP_Msk)   return BOOT_LOCKUP;
  if (r & POWER_RESETREAS_DOG_Msk)      return BOOT_WATCHDOG;
  if (r & POWER_RESETREAS_SREQ_Msk)     return BOOT_SOFT_RESET;
  if (r & POWER_RESETREAS_RESETPIN_Msk) return BOOT_RESET_PIN;
  if (r & POWER_RESETREAS_OFF_Msk)      return BOOT_WAKE;
  if (r & POWER_RESETREAS_VBUS_Msk)     return BOOT_USB_PLUG;
  return BOOT_POWER_ON;
}

// System OFF with only DOWN armed as wake source; UP does nothing while asleep.
// sd_power_system_off() needs the SoftDevice; the wake gate runs before
// Bluefruit.begin(), so it uses the register write instead.
[[noreturn]] static void powerOff() {
  nrf_gpio_cfg_sense_input(g_ADigitalPinMap[BTN_DN_PIN], NRF_GPIO_PIN_PULLUP, NRF_GPIO_PIN_SENSE_LOW);
  uint8_t sdEnabled = 0;
  sd_softdevice_is_enabled(&sdEnabled);
  if (sdEnabled) sd_power_system_off();   // POWER is SoftDevice-protected: no register write here
  else           NRF_POWER->SYSTEMOFF = 1;
  while (true) { __WFE(); }
}

// Woken from System OFF (DOWN press or USB plugged in): stay up only if DOWN
// is held for WAKE_HOLD_MS. Released early -> silently back to System OFF,
// with the E22 boost never enabled (RST/boost-EN is at its reset default:
// input, 300k pulldown). Cold boots (power-on, reset button, upload) are not
// gated. The welcome jingle plays here, at the 5 s mark, while DOWN is still
// held -- that is the cue to let go.
static void wakeHoldGate() {
  if (bootReason != BOOT_WAKE && bootReason != BOOT_USB_PLUG) return;

  pinMode(BTN_DN_PIN, INPUT_PULLUP);
  buzzer.begin();

  uint32_t start      = millis();
  uint32_t releasedAt = 0;     // 0 = currently held
  while (millis() - start < WAKE_HOLD_MS) {
    if (digitalRead(BTN_DN_PIN) == LOW) {
      releasedAt = 0;
    } else if (releasedAt == 0) {
      releasedAt = millis() | 1;
    } else if (millis() - releasedAt >= 50) {   // released for real, not a bounce
      powerOff();
    }
    delay(1);
  }

  buzzer.playWake();
  while (buzzer.isPlaying()) { buzzer.update(); delay(1); }
}

void enterDeepSleep() {
  DBGF("[SLEEP] Entering System OFF — %lu ms idle", millis() - lastActivityTime);
  Serial.flush();
  sleepConfirmActive = false;

  // Tell the phone first, while the link is still up, so it shows "asleep"
  // rather than a dropped connection. Sent twice in case one notify is lost.
  bleInterface.setSleepMins(SLEEP_MINS_GOING_TO_SLEEP);
  bleInterface.sendTelemetry();
  delay(30);
  bleInterface.sendTelemetry();

  // Play obnoxious sleep alarm and block until it finishes
  buzzer.playSleep();
  while (buzzer.isPlaying()) {
    buzzer.update();
    delay(1);
  }
  buzzer.stopTone();   // release the PWM, both piezo legs LOW through System OFF

  // Put LoRa to sleep (prevents ~4 mA draw in System OFF)
  if (loraReady) lora.sleep();

  // On this board the reset line is also the E22's 5 V boost enable, so taking
  // it low powers the module down completely instead of leaving it in its own
  // sleep mode. nRF52 System OFF retains GPIO state, so it stays down. Wake is
  // a full reset through setup(), which brings the rail back up.
  digitalWrite(LORA_RST_PIN, LOW);

  bleInterface.disconnectAndStopAdvertising();
  delay(100);

  // The XIAO's RGB LED: Bluefruit drives blue as its connection light, and
  // System OFF keeps every pin as it was -- a lit LED stayed lit (~1 mA) for
  // the whole sleep. Take the LED away from Bluefruit, then float all three
  // pins (input = undriven = off, whatever the LED polarity).
  Bluefruit.autoConnLed(false);
  pinMode(LED_RED,   INPUT);
  pinMode(LED_GREEN, INPUT);
  pinMode(LED_BLUE,  INPUT);

  // DOWN is the wake source and SENSE is level-triggered: arming it while DOWN
  // is still down would wake the remote straight back up.
  uint32_t t = millis();
  while (digitalRead(BTN_DN_PIN) == LOW && millis() - t < 3000) delay(5);

  // Enter System OFF — never returns; wake = full reset via setup()
  powerOff();
}

// ─── DOWN button state ────────────────────────────────────────────────────────
struct SimpleButtonState {
  bool     lastRawState;
  bool     lastStableState;
  uint32_t lastChangeTime;
  uint32_t pressStartTime;
  uint32_t lastClickTime;
  uint32_t clickCount;
  bool     isPressed;
  bool     pressConsumed;
} downBtn = {true, true, 0, 0, 0, 0, false, false};

const uint32_t SIMPLE_DEBOUNCE_MS  = 20;
const uint32_t MIN_PRESS_MS        = 30;
const uint32_t DOUBLE_CLICK_WINDOW = 300;
const uint32_t MULTI_CLICK_WINDOW  = 800;

// ─── UP button ────────────────────────────────────────────────────────────────
Button2 btnUp(BTN_UP_PIN);

// ─── Forward declarations ─────────────────────────────────────────────────────
bool sendCmd(uint8_t st);
void processDownButton();
void processMetricsPacket(const MetricsPacket* m);
extern bool bleHasPendingConfig(ConfigPacket& out);

// ─── Remote battery (XIAO nRF52840 Plus) ─────────────────────────────────────
// Same charger hardware as the plain XIAO, and the same BSP pin numbers; only
// PIN_VBAT's index moves (32 on the plain variant, 35 here), which is why it is
// used symbolically. Port assignments below are from the Plus variant.cpp.
// PIN_VBAT  = 35 = P0.31  battery sense (1MΩ:510kΩ divider output)
// pin 14    = P0.14       enable divider, active LOW
// pin 23    = P0.17       charge state (~CHG), LOW = charging
// pin 22    = P0.13       charge current (HICHG), LOW=100mA HIGH=50mA
#define VBAT_ENABLE_PIN  14   // P0.14, OUTPUT LOW to connect divider
#define CHG_STATE_PIN    23   // P0.17, INPUT, LOW = charging
#define CHG_CURR_PIN     22   // P0.13, OUTPUT, LOW=100mA

float readRemoteBatteryVoltage() {
  // 10-bit ADC, nRF52840 SAADC internal ref ~3.6V, 1MΩ:510kΩ divider
  int raw = analogRead(PIN_VBAT);
  return raw * 3.6f / 1023.0f * (1510.0f / 510.0f);
}

int voltageToPercent(float v) {
  if (v >= 4.20f) return 100;
  if (v <= 3.00f) return 0;
  return (int)((v - 3.00f) / (4.20f - 3.00f) * 100.0f);
}

// ─── MetricsPacket handler (called from both sendCmd loop and main loop) ──────
void processMetricsPacket(const MetricsPacket* m) {
  uint32_t now = millis();

  // Initialise window on first packet
  if (metricsReceivedThisWindow == 0) {
    windowStartTime = now;
    lastMetricsSeq  = m->seq;
  }

  // Count gaps as lost packets
  if (metricsReceivedThisWindow > 0) {
    uint8_t expected = lastMetricsSeq + 1;
    if (m->seq != expected) {
      metricsLostThisWindow += (m->seq - expected) & 0xFF;
    }
  }
  metricsReceivedThisWindow++;
  lastMetricsSeq = m->seq;

  // Recalculate loss at end of each window
  if (now - windowStartTime >= PACKET_LOSS_WINDOW_MS) {
    uint16_t total = metricsReceivedThisWindow + metricsLostThisWindow;
    packetLossPercent = (total > 0) ? (metricsLostThisWindow * 100.0f / total) : 0.0f;
    metricsReceivedThisWindow = 0;
    metricsLostThisWindow     = 0;
    windowStartTime           = now;
  }

  bleInterface.setLineState(m->lineState);
  bleInterface.setMetrics(m->distance_m, m->amps_x10 / 10.0f, m->vesc_mV / 1000.0f);
  bleInterface.setScaledAmps(m->scaled_amps_x10);
  bleInterface.setBaseAmps(m->baseAmps);
  bleInterface.setSignalQuality(lora.getRSSI(), lora.getSNR(), packetLossPercent);
  metricsDirty = true;
}

// Accept both the current 18-byte MetricsPacket and the older 10-byte frame the
// bench simulator still sends; absent tail fields read as zero (lorastruct.h).
void processMetricsFrame(const uint8_t* buf, size_t len) {
  if (len < METRICS_BASE_LEN) return;
  MetricsPacket m{};                                   // zero-fill the tail
  memcpy(&m, buf, len < sizeof(m) ? len : sizeof(m));
  processMetricsPacket(&m);
}

// RadioLib's readData() does not write the received length back to the caller,
// so the real payload length has to be sampled first (getPacketLength() must be
// read *before* readData(), which clears the radio status). Returns
// RADIOLIB_ERR_NONE on a good frame and puts the true length in outLen.
int16_t readPacket(uint8_t* buf, size_t bufSize, size_t& outLen) {
  size_t plen = lora.getPacketLength();
  if (plen > bufSize) plen = bufSize;
  outLen = plen;
  size_t len = bufSize;
  return lora.readData(buf, len);
}

// ─── sendCmd() ── immediate BLE feedback, then LoRa ACK/retry if radio ready ─
bool sendCmd(uint8_t st) {
  uint8_t oldState = confirmedState;

  // Always give instant audio + BLE feedback regardless of LoRa state
  confirmedState = st;
  if (confirmedState == 0 && oldState == 0) buzzer.playStateChange(1, 0);
  else                                       buzzer.playStateChange(oldState, confirmedState);
  bleInterface.setState(confirmedState);
  bleInterface.sendTelemetry();

  if (!loraReady) {
    DBGF("[CMD] LoRa offline — local confirm only  %u→%u", oldState, st);
    return true;
  }

  // ─── LoRa ACK/retry loop ─────────────────────────────────────────────────
  confirmedState = oldState;  // revert until ACK confirms
  bleInterface.setState(confirmedState);

  CmdPacket pkt{};
  pkt.type  = 0x01;
  pkt.seq   = ++txSeq;
  pkt.state = st;

  DBGF("[CMD] %u→%u seq:%u", oldState, st, pkt.seq);

  for (uint8_t attempt = 1; attempt <= CMD_MAX_RETRIES; ++attempt) {
    DBGF("[CMD] attempt %u/%u", attempt, CMD_MAX_RETRIES);

    lora.transmit(reinterpret_cast<uint8_t*>(&pkt), sizeof(pkt));
    lora.startReceive();
    awaitingSeq = pkt.seq;
    uint32_t deadline = millis() + ACK_TIMEOUT_MS;

    while (awaitingSeq && (int32_t)(millis() - deadline) < 0) {
      if (radioIRQ) {
        radioIRQ = false;
        uint8_t buf[24];
        size_t  plen = 0;

        if (readPacket(buf, sizeof(buf), plen) == RADIOLIB_ERR_NONE && plen >= 1) {
          if (buf[0] == 0x03 && plen >= sizeof(AckPacket)) {
            auto* ack = reinterpret_cast<AckPacket*>(buf);
            if (ack->seq == awaitingSeq) {
              awaitingSeq    = 0;
              confirmedState = st;
              if (confirmedState == 0 && oldState == 0) buzzer.playStateChange(1, 0);
              else                                       buzzer.playStateChange(oldState, confirmedState);
              bleInterface.setState(confirmedState);
              bleInterface.sendTelemetry();
              DBGF("[CMD] ACK  confirmed:%u", confirmedState);
              return true;
            }
          } else if (buf[0] == 0x02) {
            processMetricsFrame(buf, plen);
          }
        }
        lora.startReceive();
      }
      buzzer.update();
    }

    if (!awaitingSeq) return true;
    DBGF("[CMD] timeout attempt %u", attempt);
  }

  DBGF("[CMD] FAILED — winch unreachable");
  bleInterface.setState(confirmedState);
  bleInterface.sendTelemetry();
  return false;
}

// ─── UP button handler ────────────────────────────────────────────────────────
void onUpClick(Button2& b) {
  // Inside the sleep confirm window UP is reserved for the confirm double-click
  // and must never change state.
  // The same holds for a click that started in the window but is reported after
  // it (Button2 reports 300 ms after release): see upLockoutUntil in loop().
  if (sleepConfirmActive || upLockoutActive) {
    DBG("[BTN] UP single ignored — sleep confirm window");
    return;
  }
  lastActivityTime = millis();
  buttonEventCounter++;
  buzzer.playButtonPress();
  if (desiredState < 6) {
    uint8_t old = desiredState++;
    DBGF("[BTN] UP #%lu  %u→%u", buttonEventCounter, old, desiredState);
    sendCmd(desiredState);
  } else {
    DBGF("[BTN] UP #%lu  at MAX", buttonEventCounter);
  }
}

// UP double-click: only meaningful as the sleep confirmation. Outside the
// confirm window it does nothing, exactly as before (Button2 never reports a
// double as a single click).
void onUpDoubleClick(Button2& b) {
  if (!sleepConfirmActive) return;
  // Button2 reports the double one doubleclick-time after the second release,
  // so allow that much past the end of the alarm.
  if (millis() - sleepConfirmStart > SLEEP_CONFIRM_WINDOW_MS + BTN_DOUBLECLICK_MS) return;
  if (!atStateZero()) { sleepConfirmActive = false; buzzer.cancel(); return; }
  DBG("[SLEEP] confirmed by UP double-click");
  enterDeepSleep();
}

// ─── DOWN button handler (same reliable logic as T3) ─────────────────────────
void processDownButton() {
  uint32_t now    = millis();
  bool     curRaw = digitalRead(BTN_DN_PIN);

  if (curRaw != downBtn.lastRawState)
    downBtn.lastChangeTime = now;

  if ((now - downBtn.lastChangeTime) >= SIMPLE_DEBOUNCE_MS) {
    if (curRaw != downBtn.lastStableState) {
      downBtn.lastStableState = curRaw;

      if (!curRaw) {
        downBtn.pressStartTime = now;
        downBtn.isPressed      = true;
        downBtn.pressConsumed  = false;
      } else if (downBtn.isPressed) {
        uint32_t dur = now - downBtn.pressStartTime;
        downBtn.isPressed = false;

        if (dur >= MIN_PRESS_MS && !downBtn.pressConsumed) {
          downBtn.pressConsumed = true;
          uint32_t gap = now - downBtn.lastClickTime;

          if (gap <= MULTI_CLICK_WINDOW && downBtn.lastClickTime > 0)
            downBtn.clickCount++;
          else
            downBtn.clickCount = 1;

          downBtn.lastClickTime = now;

          if (downBtn.clickCount >= 2) {
            lastActivityTime = millis();
            buttonEventCounter++;
            DBGF("[BTN] DN_EMERGENCY #%lu  desired:%u→0", buttonEventCounter, desiredState);
            desiredState = 0;
            sendCmd(0);
            buzzer.playJumpToZero();
            downBtn.clickCount = 0;
          }
        }
      }
    }
  }

  // Long hold at state 0 -> manual sleep gesture. Marking the press consumed
  // means its release is not counted as a click. Away from state 0 this never
  // triggers and DOWN behaves exactly as before.
  if (downBtn.isPressed && !downBtn.pressConsumed && atStateZero() &&
      (now - downBtn.pressStartTime) >= SLEEP_HOLD_MS) {
    downBtn.pressConsumed = true;
    lastActivityTime = millis();
    DBG("[SLEEP] DOWN held 10 s — double-click UP during the alarm to sleep");
    sleepConfirmActive = true;
    sleepConfirmStart  = millis();
    buzzer.playSleepConfirm(SLEEP_CONFIRM_WINDOW_MS);
  }

  // Single-click: process after double-click window expires
  if (downBtn.clickCount == 1 && (now - downBtn.lastClickTime) > DOUBLE_CLICK_WINDOW) {
    lastActivityTime = millis();
    buttonEventCounter++;
    if (desiredState > 0) {
      uint8_t old = desiredState--;
      DBGF("[BTN] DN_SINGLE #%lu  %u→%u", buttonEventCounter, old, desiredState);
    } else {
      DBGF("[BTN] DN_SINGLE #%lu  at ZERO", buttonEventCounter);
    }
    sendCmd(desiredState);
    buzzer.playButtonPress();
    downBtn.clickCount = 0;
  }

  downBtn.lastRawState = curRaw;
}

// ─── setup() ─────────────────────────────────────────────────────────────────
void setup() {
  // RESETREAS is captured and cleared by the core before setup() (wiring.c).
  // The wake gate goes first: an accidental wake must cost as little as possible.
  bootReason = decodeBootReason(readResetReason());
  wakeHoldGate();

  Serial.begin(115200);
  delay(200);
  DBG("=== Ikoka Nano Winch Remote (XIAO nRF52840 Plus + E22-900M30S) " IKOKA_FW_VERSION " ===");
  DBGF("[BOOT] reason %u (RESETREAS 0x%08lX)", bootReason, readResetReason());

  // Battery divider enable (active LOW), charge current and sense
  pinMode(VBAT_ENABLE_PIN, OUTPUT);
  digitalWrite(VBAT_ENABLE_PIN, LOW);   // connect divider permanently
  pinMode(CHG_CURR_PIN, OUTPUT);
  digitalWrite(CHG_CURR_PIN, LOW);      // 100mA charging
  pinMode(CHG_STATE_PIN, INPUT);

  // Buttons
  pinMode(BTN_UP_PIN, INPUT_PULLUP);
  pinMode(BTN_DN_PIN, INPUT_PULLUP);
  downBtn.lastRawState    = digitalRead(BTN_DN_PIN);
  downBtn.lastStableState = downBtn.lastRawState;
  downBtn.lastChangeTime  = millis();
  btnUp.setClickHandler(onUpClick);
  btnUp.setDoubleClickHandler(onUpDoubleClick);

  // Buzzer
  buzzer.begin();

  // BLE
  bleInterface.begin();
  bleInterface.setState(confirmedState);
  bleInterface.setBootReason(bootReason);

  // E22 power-up. The module's 5 V boost is enabled by the reset line, so reset
  // has to be released and the rail allowed to settle before the first SPI
  // transaction. RXEN is parked LOW at the same time: RXEN+TXEN both low is the
  // E22's idle state, and RXEN must not float while the module boots.
  pinMode(LORA_RST_PIN, OUTPUT);
  digitalWrite(LORA_RST_PIN, HIGH);
  pinMode(LORA_RXEN_PIN, OUTPUT);
  digitalWrite(LORA_RXEN_PIN, LOW);
  delay(LORA_BOOT_SETTLE_MS);

  // LoRa SPI (XIAO defaults: D8=SCK, D9=MISO, D10=MOSI)
  SPI.begin();
  pinMode(LORA_CS_PIN, OUTPUT);
  digitalWrite(LORA_CS_PIN, HIGH);

  DBG("[LoRa] initialising...");
  uint32_t loraStart = millis();
  // Every argument except tcxoVoltage is RadioLib's own default and is re-applied
  // by the explicit setters below. DIO3/TCXO is the one that cannot wait: it
  // powers the E22's 32 MHz TCXO, which has to be running for begin()'s
  // calibration, and RadioLib's default of 1.6 V is below what EBYTE specify.
  // loraBeginWithRetry() retries with a full rail power cycle: on this board
  // RST is also the boost EN, so a single-shot begin() comes back -2 most of
  // the time (see lora_init.h).
  int16_t  loraErr   = loraBeginWithRetry(lora);
  DBGF("[LoRa] begin() took %lu ms, code %d", millis() - loraStart, loraErr);

  if (loraErr == RADIOLIB_ERR_NONE) {
    lora.setBandwidth(LORA_BANDWIDTH_KHZ);
    lora.setSpreadingFactor(LORA_SPREADING_FACTOR);
    lora.setCodingRate(LORA_CODING_RATE);
    lora.setOutputPower(LORA_OUTPUT_POWER_DBM);
    lora.setCurrentLimit(LORA_CURRENT_LIMIT_MA);
    lora.setDio2AsRfSwitch(true);
    lora.setRfSwitchPins(LORA_RXEN_PIN, RADIOLIB_NC);  // D7 HIGH=RX, LOW=TX
                                                       // (E22 TXEN is driven by the module's own DIO2)
    lora.setDio1Action(dio1ISR);
    lora.startReceive();
    loraReady = true;
    DBG("[LoRa] ready  868.1 MHz  SF9  BW125  CR4/6  22dBm");
  } else {
    DBGF("[LoRa] init failed (code %d) — buttons/BLE still work", loraErr);
  }
  DBG("UP: increment state  |  DN single: decrement  |  DN double: emergency→0");
  DBG("Sleep: at state 0 hold DN 10 s, then double-click UP during the alarm  |  Wake: hold DN 5 s");

  lastActivityTime = millis();
  // A wake already played the welcome jingle in wakeHoldGate()
  if (bootReason != BOOT_WAKE && bootReason != BOOT_USB_PLUG) buzzer.playWake();
}

// ─── loop() ──────────────────────────────────────────────────────────────────
void loop() {
  uint32_t now = millis();

  buzzer.setStateIndicator(confirmedState);

  // Buttons stay ignored after boot until both have been released for 100 ms,
  // so the UP hold that woke the remote can never be read as a command. Both
  // handlers are then re-initialised from the released state.
  static bool     buttonsArmed    = false;
  static uint32_t bothReleasedAt  = 0;
  if (!buttonsArmed) {
    if (digitalRead(BTN_UP_PIN) == HIGH && digitalRead(BTN_DN_PIN) == HIGH) {
      if (bothReleasedAt == 0) bothReleasedAt = now | 1;
      else if (now - bothReleasedAt >= 100) {
        btnUp.begin(BTN_UP_PIN);
        downBtn = {true, true, now, 0, 0, 0, false, false};
        buttonsArmed = true;
        DBG("[BTN] armed");
      }
    } else {
      bothReleasedAt = 0;
    }
  } else {
    btnUp.loop();
    processDownButton();
  }
  buzzer.update();

  // Sleep confirm window over (alarm finished plus Button2's report delay)
  if (sleepConfirmActive &&
      millis() - sleepConfirmStart > SLEEP_CONFIRM_WINDOW_MS + BTN_DOUBLECLICK_MS + 50) {
    sleepConfirmActive = false;
    upLockoutActive    = true;
    upLockoutUntil     = millis() + UP_LOCKOUT_MS;
    DBG("[SLEEP] confirm window expired — staying awake");
  }
  // After the window, UP stays dead until it has been released for
  // UP_LOCKOUT_MS, so a late or slow confirm attempt can never raise the state.
  if (upLockoutActive) {
    if (digitalRead(BTN_UP_PIN) == LOW) upLockoutUntil = millis() + UP_LOCKOUT_MS;
    else if ((int32_t)(millis() - upLockoutUntil) >= 0) upLockoutActive = false;
  }

  // Phone connected or wrote something -> counts as activity
  if (bleInterface.takeActivity()) lastActivityTime = millis();

  // LoRa receive (metrics from winch, idle mode)
  if (radioIRQ) {
    radioIRQ = false;
    uint8_t buf[24];
    size_t  plen = 0;

    if (readPacket(buf, sizeof(buf), plen) == RADIOLIB_ERR_NONE && plen >= 1) {
      if (buf[0] == 0x02) processMetricsFrame(buf, plen);
    }
    lora.startReceive();
  }

  // Send BLE notification when new metrics arrived
  if (metricsDirty) {
    bleInterface.sendTelemetry();
    metricsDirty = false;
  }

  // Relay config packet from phone (BLE RX) to winch (LoRa TX), 3x retry
  ConfigPacket cfgPkt;
  if (loraReady && bleHasPendingConfig(cfgPkt)) {
    DBGF("[CFG] Relaying config to winch: %d %d %d %d %d %d",
         cfgPkt.amps[0], cfgPkt.amps[1], cfgPkt.amps[2],
         cfgPkt.amps[3], cfgPkt.amps[4], cfgPkt.amps[5]);
    for (int attempt = 0; attempt < 3; attempt++) {
      lora.transmit(reinterpret_cast<uint8_t*>(&cfgPkt), sizeof(cfgPkt));
      if (attempt < 2) delay(50);
    }
    lora.startReceive();
  }

  // Remote battery update every 10 s
  static uint32_t lastBatUpdate = 0;
  if (now - lastBatUpdate >= 10000) {
    float v      = readRemoteBatteryVoltage();
    int   pct    = voltageToPercent(v);
    bool  chrg   = (digitalRead(CHG_STATE_PIN) == LOW);
    DBGF("[BAT] %.2fV  %d%%  charging:%d", v, pct, chrg);
    bleInterface.setBatteryLevel(v, pct);
    bleInterface.setRemoteCharging(chrg);
    lastBatUpdate = now;
  }

  // Idle timer only runs at state 0
  if (!atStateZero()) lastActivityTime = millis();

  // elapsedSince() guarantees a button press this same iteration can never look
  // like idle time, no matter how the millis() reads happen to line up.
  uint32_t idle      = elapsedSince(lastActivityTime);
  uint32_t remaining = (idle >= SLEEP_TIMEOUT_MS) ? 0 : SLEEP_TIMEOUT_MS - idle;

  // Heartbeat BLE send every 2 s (keeps screen live when no LoRa traffic).
  // Countdown rounds up; the last minute is sent in seconds (0x80 | s).
  static uint32_t lastHeartbeat = 0;
  if (now - lastHeartbeat >= 2000) {
    uint8_t sleepByte;
    if (remaining > 60000UL) sleepByte = (uint8_t)((remaining + 59999UL) / 60000UL);
    else                     sleepByte = SLEEP_MINS_SECONDS_FLAG | (uint8_t)((remaining + 999UL) / 1000UL);
    bleInterface.setSleepMins(sleepByte);
    bleInterface.sendTelemetry();
    lastHeartbeat = now;
  }

  // Auto deep sleep after 30 min idle at state 0
  if (atStateZero() && remaining == 0) {
    enterDeepSleep();
  }
}
