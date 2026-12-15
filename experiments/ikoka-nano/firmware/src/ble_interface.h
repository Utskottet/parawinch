/**
 * ble_interface.h - BLE NUS telemetry interface for XIAO nRF52840
 * Replaces the e-paper DisplayController from T3 remote.
 * Setter API mirrors DisplayController exactly for easy Phase 2 porting.
 *
 * BLE 20-byte packet layout (TX notify → phone):
 *  [0]     state       uint8   0-6
 *  [1-2]   distance_m  uint16  big-endian, metres
 *  [3]     lineState   uint8   0=READY, 1=ARMED, 2=STOPPED
 *  [4-5]   amps_x10    uint16  big-endian  (÷10 for display in Amps)
 *  [6]     temp        uint8   °C controller temperature
 *  [7]     rssi        int8    cast to uint8
 *  [8]     ampSlot     uint8   rotating 0-6, pairs with [19]; slot 6 = boot reason
 *  [9]     lostPct     uint8   packet loss 0-100%
 *  [10]    winchBat    uint8   winch battery %
 *  [11]    remoteBat   uint8   remote battery %
 *  [12]    charging    uint8   0/1
 *  [13]    snr         int8    cast to uint8
 *  [14-15] vescVolt_dV uint16  big-endian, voltage×10 (e.g. 480 = 48.0V)
 *  [16]    sleepMins   uint8   minutes until deep sleep (rounded up);
 *                              0x80|s = s seconds left (last minute);
 *                              0xFF = going to sleep now
 *  [17-18] scaledAmps  uint16  big-endian, compensated cmd amps × 10
 *  [19]    ampValue    uint8   baseAmps[ampSlot] for state (slot+1), or the
 *                              BootReason code when ampSlot == 6
 *
 * The old remote/ firmware never sends ampSlot 6 or sleepMins >= 0x80, so the
 * app can tell the two remotes apart without a version field.
 */

#pragma once
#include <Arduino.h>
#include <bluefruit.h>

#define BLE_DEVICE_NAME   "Winch"
#define BLE_SERVICE_UUID  "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_CHAR_TX_UUID  "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_CHAR_RX_UUID  "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"

#define SLEEP_MINS_SECONDS_FLAG  0x80
#define SLEEP_MINS_GOING_TO_SLEEP 0xFF

// Why the remote last started, sent in ampSlot 6. Brownout and plain power-on
// are indistinguishable on the nRF52840 (both leave RESETREAS empty).
enum BootReason : uint8_t {
  BOOT_POWER_ON   = 1,   // power-on or brownout
  BOOT_WAKE       = 2,   // woken from System OFF by the UP button
  BOOT_RESET_PIN  = 3,   // reset button
  BOOT_WATCHDOG   = 4,
  BOOT_SOFT_RESET = 5,   // software reset: firmware upload, SoftDevice fault
  BOOT_LOCKUP     = 6,   // CPU lockup (crash)
  BOOT_USB_PLUG   = 7    // woken from System OFF by USB power
};

class BLEInterface {
public:
  void begin();

  // ── Same setter API as T3's DisplayController ────────────────────────
  void setState(uint8_t newState);
  void setLineState(char c);               // 'R', 'A', 'S', '-'
  void setMetrics(uint16_t distance, float current_A, float voltage_V);
  void setSignalQuality(float rssi_dBm, float snr_dB, float lossPercent);
  void setBatteryLevel(float voltage, int percent); // remote battery

  // ── ItsyBitsy features kept ───────────────────────────────────────────
  void setWinchBattery(uint8_t pct);
  void setTempController(uint8_t degC);
  void setRemoteCharging(bool charging);
  void setSleepMins(uint8_t mins);   // minutes until deep sleep (byte [16])
  void setScaledAmps(uint16_t scaled_x10);
  void setBaseAmps(const uint8_t amps[6]);
  void setBootReason(uint8_t reason);

  // True once after a phone connects or writes anything; clears on read.
  bool takeActivity();
  void disconnectAndStopAdvertising();

  bool sendTelemetry();
  bool isConnected() const { return Bluefruit.connected(); }

private:
  uint8_t  _state       = 0;
  uint8_t  _lineState   = 0;
  uint16_t _distance_m  = 0;
  uint16_t _amps_x10    = 0;
  uint8_t  _temp        = 0;
  int8_t   _rssi        = 0;
  int8_t   _snr         = 0;
  uint8_t  _lostPct     = 0;
  uint8_t  _winchBat    = 0;
  uint8_t  _remoteBat   = 0;
  bool     _charging    = false;
  uint16_t _vescVolt_dV = 0;
  uint8_t  _sleepMins   = 30;
  uint16_t _scaledAmps_x10 = 0;
  uint8_t  _baseAmps[6] = {0};
  uint8_t  _ampSlot     = 0;
  uint8_t  _bootReason  = 0;
};

extern BLEInterface bleInterface;
