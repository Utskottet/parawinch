# Ikoka Nano — sleep/wake gestures, state tones, app v2.12 — bench, 2026-12-15

**Question:** can the remote's deep sleep be trusted — never sleeping mid-tow,
never waking by accident, and the phone app able to tell "asleep" from "lost"?

**Setup:** Ikoka Nano (`ikoka-0.2`, branch `ikoka-remote-port`) on USB / COM8,
LilyGo ESP32-S3 sim on USB / COM10, both logged on one PC clock with
`tools/monvid.py` (port picked by USB VID: remote `2886`, sim `303A`). Phone app
v2.12 from GitHub Pages (`main`, `e4e2add`).

## Result: working

| Test | Log | Result |
|---|---|---|
| Sleep gesture: state 0, hold DOWN 10 s, alarm, double-click UP | 01, 02, 04 | ✅ sleeps |
| Alarm runs out without double-click | 01, 02 | ✅ stays on at 0 |
| UP pressed during / just after the alarm | 01 | ❌ **bug**: a click reported 300 ms after release, past the window, raised the state 0→1 (12:04:17) |
| Same, after the UP-lockout fix | 02 | ✅ 9× `UP single ignored`, state stays 0; UP works normally after 1.5 s released |
| Wake: hold DOWN 5 s → welcome rhythm | 01, 02, 04 | ✅ boot reason 2, LoRa up first try (36 ms), buttons armed |
| States 0→6→0 step-through against the sim | 03 | ✅ 12/12 ACKed, sim state matches (METRICS) |
| Phone: "Remote asleep", reconnect + "boot: wake button", countdown | 04 | ✅ confirmed by user |
| Blue LED off during sleep (after the LED fix) | — | ✅ by eye: was lit all through sleep when a phone had been connected |
| State tones 1–6 at 2800–3400 Hz, jump-to-1 on the state-1 tone | — | ✅ by ear: states 1–3 now audible, step still heard |

## Findings

- **UP-lockout bug (fixed):** Button2 reports a single click one doubleclick-time
  (300 ms) after release, so a confirm attempt that ran past the alarm counted as
  a normal UP. Fix: UP stays dead until released 1.5 s after the alarm.
- **Blue LED lit through sleep (fixed):** Bluefruit drives the XIAO's blue LED as
  its connection light, and System OFF keeps every pin's state, so a remote that
  slept while connected kept the LED on (~1 mA vs µA) until the next button
  press reset the chip. Fix: `autoConnLed(false)` and float the three LED pins
  before System OFF. The old remote runs the same sleep code without this —
  probably affected too (not checked, not reflashed).
- **Flashing hazard:** with the remote asleep (off USB), `pio` auto-detected the
  LilyGo sim's port and sent the nRF upload there; the sim needed a power cycle.
  Always pass `--upload-port` chosen by USB VID (remote `2886`, sim `303A`).
- **First design was rejected as too complex:** a line-out/current/ARMED sleep gate
  refused every sleep with the sim on (the sim reports ≥ 42 m line out), with
  warning beeps and swallowed presses on top. Simplified to: state 0 only,
  gestures only, state handling untouched.
- **Command link:** 3/12 commands lost the first attempt to a collision with the
  sim's own 1 Hz METRICS; the retry covered all of them. The ACK arrived ~155 ms
  into the 200 ms `ACK_TIMEOUT_MS` (130 ms is ACK airtime at SF9) — tight, fine
  at bench range. Noted in `docs/upgrade_plan.md`.
- **Sim e-paper:** a periodic `[DISPLAY] full refresh` drops a state update that
  arrives during it (13:07:16–18): METRICS show the sim at state 3, the screen
  stayed on 4 until the next change. Sim-side only; sim code is not in the repo.
- **Winch has no remote-absent watchdog** (found in code review, not on the
  bench) — planned in `docs/upgrade_plan.md`.

## Open

- Confirm window 2 s vs 3 s — the user hit the double-click 1 of 3 tries in the
  first test.
- Sleep current in System OFF not measured.
- Battery operation (no USB) not tested with the new gestures — left asleep on
  battery overnight after the LED fix, **starting at 76 %**; check it wakes
  ("boot: wake button") and read the % on battery, not USB.

## Files

| File | What |
|---|---|
| `logs/01-first-gesture-test-up-bug.log` | first test of the simplified gestures; shows the UP bug at 12:04:17 |
| `logs/02-up-lockout-fix.log` | UP-lockout fix, sleep + wake |
| `logs/03-stepthrough-remote.log` / `-sim.log` | 0→6→0 on both serials, same clock |
| `logs/04-phone-app-test-remote.log` | remote side of the phone app test |
| `tools/monvid.py` | serial logger by USB VID with ms timestamps, survives resets/sleep |
