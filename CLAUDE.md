# ParaWinch — Claude Code Context

## Repository
- **Mono repo:** https://github.com/Utskottet/parawinch

## Hardware
| Unit | MCU | LoRa module |
|---|---|---|
| Remote | Seeed XIAO nRF52840 | Wio SX1262 (SKU 102010710), B2B connector |
| Winch | ESP32 (M5Stack) | Waveshare SX1262 (Core1262-868M) |
| VESC | — | CAN bus to M5Stack, Lisp script for current ramping |

## RF Configuration (must match on all nodes)
- 868.1 MHz · SF9 · BW125 kHz · CR4/6 · 22 dBm
- OCP: 140 mA on XIAO/remote, disabled on winch (see known issues)

## LoRa Pin Mapping
**XIAO remote:**
```
CS=D4, DIO1=D1, BUSY=D3, RST=D2, RXEN=D5
SPI: SCK=D8, MISO=D9, MOSI=D10
```
**Winch ESP32:**
```
NSS=5, DIO1=34, RST=13, BUSY=26, SCK=18, MISO=19, MOSI=23
```

## Packet Protocol
```
0x01  CmdPacket      remote → winch   (type, seq, state 0-6)
0x02  MetricsPacket  winch → remote   (type, seq, lastCmdSeq, amps_x10, distance_m, vesc_mV, lineState, scaled_amps_x10, baseAmps[6])
0x03  AckPacket      winch → remote   (type, seq, pad, pad)
0x05  ConfigPacket   phone → winch    (type, seq, amps[6]) — relayed via BLE→remote→LoRa
```

## BLE Packet Layout (20 bytes, remote → phone)
```
[0]     state         uint8   0-6
[1-2]   distance_m    uint16  big-endian
[3]     lineState     uint8   0=READY, 1=ARMED, 2=STOPPED
[4-5]   amps_x10      uint16  big-endian (VESC actual)
[6]     temp          uint8   motor temp °C
[7]     rssi          int8
[8]     ampSlot       uint8   rotating 0-5, pairs with [19]
[9]     lostPct       uint8   packet loss 0-100%
[10]    winchBat      uint8   %
[11]    remoteBat     uint8   %
[12]    charging      uint8   0/1
[13]    snr           int8
[14-15] vescVolt_dV   uint16  big-endian (×10)
[16]    sleepMins     uint8
[17-18] scaledAmps_x10 uint16 big-endian (drum-compensated cmd amps × 10)
[19]    ampValue      uint8   baseAmps[ampSlot] for state (slot+1)
```
Note: BLE ATT MTU is 23 (20 payload). Do NOT exceed 20 bytes — causes data corruption.

## CAN Bus (M5Stack ↔ VESC)
- TWAI 500kbps, GPIO 17 (TX) / GPIO 16 (RX)
- M5Stack sends: `CAN_PACKET_SET_CURRENT` (EID, controller_id=1), int16 amps, every 200ms
- VESC sends: CAN SID 7 (distance i32), 8 (current i32), 9 (temp i32)
- VESC Lisp ramps current at 25A/s (0.4s ramp), 3s watchdog timeout → zero current

## Drum Compensation
- `scaledCurrent = baseCurrent × (drumDiam / 265.0)`, clamped [0, 200]
- Drum range: 150mm (core/empty) → 265mm (full), 1500m line
- Area model: `r = sqrt(rCore² + fraction × (rFull² - rCore²))`
- Factor ≤ 1.0 — only reduces current, never increases
- CAN sends scaledCurrent, not baseCurrents[state]

## Critical Firmware Fixes (already applied — do not revert)

### 1. RF switch pin — XIAO/Wio SX1262 only (~30 dB recovered)
```cpp
lora.setRfSwitchPins(LORA_RXEN_PIN, RADIOLIB_NC);  // in setup(), after begin()
```

### 2. OCP silent failure — both XIAO units
Fixed: `LORA_CURRENT_LIMIT_MA 140.0f` in `lorastruct.h`.

### 3. Waveshare SX1262 (winch) — RF switch
`setDio2AsRfSwitch(true)` called automatically by RadioLib. Do NOT add `setRfSwitchPins()`.

### 4. Winch OCP — supply desense (known hardware problem)
`setCurrentLimit()` commented out in winch `LoRaComm.cpp`. Needs hardware fix (decoupling caps).

### 5. BLE RX characteristic — variable length
Must use `setMaxLen(20)` not `setFixedLen(20)` for RX char, otherwise phone config writes (8 bytes) are rejected.

### 6. BLE TX characteristic — 20 byte limit
Must use `setFixedLen(20)`. 26-byte packets exceed default ATT MTU and cause data corruption.

## Project Structure
```
parawinch/
├── winch/src/         M5Stack ESP32 winch controller
├── remote/src/        XIAO nRF52840 remote (BLE + LoRa) — the standard remote
├── sim/src/           XIAO winch simulator
├── experiments/
│   ├── ikoka-nano/    Fork Ikoka Nano remote (XIAO Plus + E22-900M30S), under test
│   │   ├── firmware/  PlatformIO project (envs: ikoka, selftest)
│   │   └── hardware/  KiCad project, enclosure, JLCPCB files
│   └── towmonitor/    Research
├── archive/           Old ItsyBitsy firmware
├── docs/              Specs, lisp, calibration, flight logs, range-tests/, bench-tests/
├── index.html         Phone web app (GitHub Pages)
└── CLAUDE.md          This file
```

## Session Handoff (2026-12-15)

### Ikoka Nano — sleep/wake gestures, state tones, app v2.12 (branch `ikoka-remote-port`)

**Firmware `ikoka-0.2`, verified on hardware** (details: `experiments/ikoka-nano/firmware/README.md` item 8):
- Sleep: state 0 only, hold DOWN 10 s → constant alarm 2 s → double-click UP → off.
  UP is dead during the alarm and 1.5 s after (a late click once raised the state to 1 — fixed).
- Wake: hold DOWN 5 s → da-da-da-DAA. UP and USB plug do not wake it.
- Auto sleep 30 min at state 0 (desired + ACK-confirmed); BLE connect/write reset the timer.
- State tones 1–6 compressed to 2800–3400 Hz (states 1–3 were too quiet); jump-to-1 uses the state-1 tone.
- BLE: sleep byte `0x80|s` / `0xFF` = asleep; ampSlot 6 = boot reason. Old remote sends neither.
- **User rejected extra complexity**: no line-out sleep gate, no warning beeps, no
  swallowed presses. Keep state handling exactly as the proven remote.

**App v2.12** (`index.html`): 5 s stale-data indicator (forces reconnect at 15 s),
"Remote asleep", seconds countdown, boot reason for 30 s per connection. Backwards
compatible with the old remote — the old remote does **not** need reflashing for it.

**Safety finding:** the winch has **no remote-absent watchdog** (only the VESC Lisp 3 s CAN
watchdog). Planned in `docs/upgrade_plan.md` ("Remote-absent watchdog"), with the command-link
notes from today's two-serial sim test (12/12 ACKed; ACK timeout 200 ms is tight).

**Test tooling:** log remote + LilyGo sim together, each port picked by USB VID
(remote `2886`, sim `303A`; DTR on, RTS low for the sim) → one PC clock across both.

**App v2.12 is live** on `main` (`e4e2add`, cherry-picked alone; firmware stays on the
branch). Phone test passed: "Remote asleep", reconnect, "boot: wake button", countdown.
Bench report + logs: `docs/bench-tests/2026-12-15-ikoka-sleep/README.md`.

**Later the same day:**
- **App v2.13** live on `main` (`5fba105`): **Docs** tab (remote manual: buttons, sounds,
  sleep/wake, auto sleep, status indicators) and Battery card moved above Ctrl Temp.
  Add new manual chapters there.
- **Blue LED fix** (`62aa7be`, verified by eye): Bluefruit's connection LED stayed lit
  through System OFF (pin states are retained). Now `autoConnLed(false)` + LED pins floated
  before sleep. The old remote probably has the same bug (not checked, not reflashed).
- **Flashing hazard:** with the remote asleep, `pio` auto-detected the LilyGo sim (COM10) and
  sent the nRF upload there. Always `--upload-port` chosen by USB VID (Ikoka `2886`, sim
  `303A`). The sim needed a power cycle — check it boots and prints normally.

**Overnight test running:** Ikoka asleep on battery from **76 %** (2026-12-15 evening).
Next session: wake (hold DOWN 5 s), read % on battery (not USB — readings jump on USB),
expect ≈ unchanged and "boot: wake button". A clear drop → measure sleep current.

**Open:** overnight result; confirm window 2 s vs 3 s (user hit it 1 of 3 tries); sleep
current; sim health check; remote ID design — two questions to the user: bind the active ID
to the remote's chip serial (prevents two remotes with the same ID), and is there ever more
than one winch at a site. Proposed ID design: ID 1–5 set from the phone (state 0 only), BLE
name `Winch-N`, active ID chosen only on the M5Stack, app remembers its own remote and shows
ACTIVE/STANDBY, config accepted only from the active remote, old remote as "legacy".
Do it together with the watchdog (same packets).

---

## Session Handoff (2026-12-13)

### Ikoka Nano — second board bring-up, buzzer retune, antenna + range tests

**Firmware source of truth = branch `ikoka-remote-port`** (pushed). The 2026-09-04
local copy below was older and had wrong pins; it is kept untracked as
`ikoka-remote.old-0904/` (plus `ikoka-remote.zip`, same content) — delete when sure.
Branch not merged to `main` yet.

**Layout (moved 2026-12-15):** the Ikoka stays an experiment until it replaces
`remote/`. Firmware `ikoka-remote/` → `experiments/ikoka-nano/firmware/`, hardware
`experiments/Fork Ikoka Nano/` → `experiments/ikoka-nano/hardware/` (submodule
`symbols/OPL_Kicad_Library` re-registered there; not checked out locally).
Paths in the 09-04 section below are pre-move.
Build: `cd experiments/ikoka-nano/firmware && ~/.platformio/penv/Scripts/pio.exe run -e ikoka --target upload`

**Corrections to the 2026-09-04 section below:**
- **RXEN is D7, not D5** — confirmed in the KiCad PCB (`U1` pad 8 → `SX126X_RXEN`).
  D5 "worked" only because DIO2 also switches the E22.
- **Piezo resonance is 2900 Hz, not ~4000 Hz** (weaker second peak ~4000).
- The 09-04 buzzer was *not* differential (tone() on one leg, other LOW).

**Changed this session (branch, firmware):**
- `buzzer.cpp`: true differential drive on `NRF_PWM1` (leg B polarity-inverted,
  6.6 Vpp) — clearly louder in A/B. All tones shifted −300 Hz; state 4 + button
  beep on 2900 Hz. `tone()` no longer used by the firmware (selftest still uses it).
- `main.cpp` sleep path calls `buzzer.stopTone()` (was `noTone()`).

**Second board verified** (see `experiments/ikoka-nano/firmware/README.md`): boost 5.2 V before
fitting E22, E22 `begin()` first try, SPI/TCXO clean, buttons, buzzer, LoRa ACKs.
Boost is fed from VBUS via D1 on USB, VBAT via Q1 on battery.

**Antenna + range tests → `docs/range-tests/2026-12-13/README.md`.** Summary:
- **Use the Seeed A-03 PCB antenna** (fits the enclosure). 2J flex antenna was
  16–26 dB worse and unstable (connector/cable fault or MHF4 vs U.FL).
- Seeed in enclosure, handheld: ≈ −3 dB RSSI vs old Wio/½-wave remote; 66 m walk
  agreed (0 to −5 dB). New remote's RSSI is inflated by the E22 LNA (gain unknown).
- User decided to proceed with the new remote design.

**Test tooling learned:**
- PC can log **both remotes at once over BLE** (`tools/rangelog.py`, bleak) —
  no firmware change. Old = `D0:C7:A4:2F:0F:6F`, new = `E1:3E:5D:43:6C:51`.
- Remotes only transmit on button press / app config → safe to run two at once.
- State 0 sleeps after 30 min idle → keep remotes in state ≥ 1 during tests.
- LilyGo ESP32-S3 sim (COM10, code not in repo): needs **DTR asserted** to emit
  serial, RTS low to avoid reset. Prints per-command RSSI/SNR. Its ~1 Hz telemetry
  blocks reception ~20 % of the time → ~45 % ping loss in selftest `T` is the sim.
- `pio` is not on PATH: use `~/.platformio/penv/Scripts/pio.exe`.
- XIAO COM port number changes after each flash (COM6 → COM8 …) — re-detect.

**Open TODO (Ikoka):**
1. Uplink A/B: 60 m walk with the **old** remote while the sim logs (old run lost
   to a logger bug) — unbiased comparison + confirms the 1 W over the air.
2. Measure LNA gain (noise-floor difference) to correct downlink RSSI.
3. Test new remote on battery (≈1 A per TX through Q1/boost), not just USB.
4. First flying day with both remotes; merge `ikoka-remote-port` → `main` after.
5. Do **not** reflash the old `remote/` unit for tests — it is the proven remote.

---

## Session Handoff (2026-09-04 evening)

> ⚠ Partly superseded by 2026-12-13 above: RXEN is **D7**, resonance is **2900 Hz**.

### Fork Ikoka Nano port — COMPLETE and verified

New firmware lives in `parawinch/ikoka-remote/` (separate from `remote/`).
Board: XIAO nRF52840 **Plus** + E22-900M30S (SX1262/SX1268 compatible).

**Confirmed working:**
- BLE — phone app connects, battery reads 4.08V / 90% / charging
- Buttons — D11 (UP) and D12 (DN) both respond; manual polling used (Button2 silently failed on Plus BSP pin 30)
- Buzzer — differential drive P1.05/P1.07 via 100Ω, resonance ~4000 Hz, all patterns ported
- LoRa — `[CMD] ACK confirmed:1` from winch verified end-to-end

**Correct Ikoka Nano LoRa pin mapping (confirmed from schematic):**
```
NSS=D0, DIO1=D1, BUSY=D2, RST=D3 (+ boost EN), RXEN=D7   ← was D5, wrong
SPI: SCK=D8, MISO=D9, MOSI=D10
```
Note: Plus BSP may default to SPI1 (D17/D18/D19). Must call `SPI.setPins(D9, D8, D10)` before `SPI.begin()` to force SPI0.

**RF switch — E22 needs both:**
```cpp
lora.setDio2AsRfSwitch(true);
lora.setRfSwitchPins(LORA_RXEN_PIN, RADIOLIB_NC);
```

**BSP quirks (Plus variant):**
- D17/D19 labels are swapped vs physical pads — use raw BSP indices for buzzer/buttons
- BUZZER_A = BSP 37 = P1.05, BUZZER_B = BSP 36 = P1.07
- BTN_UP = BSP 30 = D11, BTN_DN = BSP 31 = D12

**Build & flash Ikoka Nano:**
```
cd ikoka-remote && pio run --target upload   (auto-detects COM port)
```
Monitor: `pio device monitor` (DTR/RTS disabled in platformio.ini — safe to open without reset)

**Open TODO for Ikoka Nano:**
- Field test alongside original remote to compare RSSI/range (E22 PA is higher power than Wio SX1262)
- Verify 30-minute sleep timeout wakes correctly on either button

---

## Session Handoff (2026-08-10 evening)

### Changes shipped this session

**1. VESC Lisp `get-current` fix (committed af2fdc6, uploaded to VESC)**
- `docs/vesc-lisp/v2-direct-current.lisp` lines 13 and 88: `(get-current N)` queries a remote motor by CAN ID N — we don't have any. Dropped the arg to read the local motor. Fixed 0-A telemetry. Verified in flight log `winch_v2.10_2026-08-10-19-48-53.csv` — `vescA` now tracks `cmdA` closely.

**2. VESC Lisp ERPM low-state limit lowered to 1500**
- Line 78: `(conf-set 'l-max-erpm 1500)` for states 0–1 (was 5000). Tensioning states spin more slowly.

**3. Stepper limit-switch rewrite — DEFERRED, still under investigation**
- Previous agent's commit `881f459` introduced a `limitHitDirection` direction-guard that only allowed reversing on one end (`false != false` passes, `true != false` fails → second-end hit ignored).
- Replaced with a **release-edge gate** (`switchReleasedSinceHit` set only when pin reads HIGH). Cleaner logic, cycles correctly at both ends.
- Then added a **FALLING-edge GPIO interrupt** on `limitSwitchPin` as backup so a slow main loop can't miss the transition. ISR sets `g_limitInterruptFlag`; `isLimitPressed()` OR's the flag with the polled level.
- Added **display hysteresis** on drum-diameter (`abs >= 2`) so CAN encoder jitter doesn't fire `updateDisplay()` every loop and starve the stepper poll (SPI mutex is shared).
- Added an **on-screen diagnostic line** (cyan, Y=195): `S:motorState R:reversalCount D:msSinceLastReverse BT:buttonToggled`. Purpose: reading counters off the LCD is the only way to inspect a hang state, since opening a serial monitor toggles DTR/RTS and resets the ESP32 — that erases the hung state.
- **Status: still hangs occasionally.** Read one hang state showing `S:0 R:21 D:9072ms BT:0` → motor reached IDLE cleanly via the centering sequence, which means `buttonToggled` went to 0 without the user pressing Button A. Either a phantom button press or a mechanical/electrical issue is flipping BT. Investigation ongoing next session.

### Drum-comp validation — DONE
- Physical test using "tape line to drum + spin motor via VESC Tool" trick to fake encoder to high line-out without paying line out.
- At `lineOut=867m` command 20A base → cmdA shown 15A (theory says 20 × 0.78 ≈ 15.6, truncates to 15) ✓
- At `lineOut=435m`, state 1 base 20A → cmdA=17A on LCD (theory 20 × 0.90 = 18) ✓
- Log `winch_v2.10_2026-08-10-19-48-53.csv` shows compensation applied end-to-end (M5Stack computes → CAN to VESC → back via CAN → LoRa → BLE → phone).

### Open TODO (carry into next session)
1. **Stepper hang root cause (HIGH priority, safety)** — inspect why `buttonToggled` flips to 0 unexpectedly. Suspects: (a) M5Stack Button A wearing / phantom press, (b) mechanical noise on the level-wind limit-switch wiring inducing something upstream, (c) still-undiagnosed code bug. Next session: catch a hang, read LCD diag line, check if BT flipped on its own. Consider adding an on-screen counter for Button-A press events too.
2. **VESC battery voltage over CAN (PRIORITY next time code is touched)** — `(get-batt)` is being read in Lisp but never sent. Add CAN ID 11 send in Lisp (dV = V×10 as int32), receive handler in `winch/src/CAN.cpp`, populate `m.vesc_mV = can_voltage_dV * 100` at both MetricsPacket build sites in `winch/src/main.cpp`. Also clean up the `_mV` vs `_dV` name mismatch (BLE packet [14-15] parses as `vescVolt_dV`).
3. **Remove the diagnostic LCD line** once stepper is solid — it's temporary.
4. **Field-test drum comp with real line-out** (not the tape-trick) at 500m+, compare force ratios to today's spoofed numbers.
5. **Verify VESC ERPM=1500 change** on real hardware feels right at tensioning states.
6. **Hardware**: decoupling caps on Waveshare SX1262 VDD to fix supply desense.

### Diagnostic tips (learned this session)
- **Serial monitor on COM5 resets the ESP32** via CH9102 DTR/RTS. Kills any hung-state investigation. Use the on-LCD diagnostic line instead, or open the port with DTR/RTS disabled from PowerShell.
- **VESC Lisp on estop**: unclear if Lisp keeps running or halts. Test if you need reliable CAN traffic during estop scenarios.
- **VESC Tool RT sliders**: current slider is torque control (may stall under friction), RPM slider actually spins. Stop the LispBM script first or its 3-second watchdog zeros your manual command.

### Build & flash
- Winch: `cd winch && pio run --target upload --upload-port COM5` (port varies)
- Remote: `cd remote && pio run --target upload` (check port)
- VESC Lisp: VESC Tool → LispBM Editor → Stop → paste → Upload → Run (→ Flash for persistence)

## Open Items (long-standing, not this session)
- Hardware: decoupling caps on Waveshare SX1262 VDD to fix supply desense
- Voltage telemetry: vesc_mV hardcoded 3700, need CAN ID for real voltage
- Field test for drum compensation at real distance still pending
