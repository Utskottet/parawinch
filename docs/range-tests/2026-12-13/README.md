# Ikoka Nano remote vs Wio remote — bench + short walk, 2026-12-13

**Question:** can the new Fork Ikoka Nano remote (XIAO Plus + E22-900M30S, ~1 W,
small PCB antenna, in enclosure) replace the summer remote (XIAO + Wio SX1262,
22 dBm, ½-wave antenna) without losing range?

**Decision:** go ahead with the new remote design, **Seeed A-03 PCB antenna**.
Final confirmation on the first real flying day with both remotes along.

RF: 868.1 MHz · SF9 · BW125 · CR4/6. Sim = LilyGo ESP32-S3 (COM10, code not in
this repo; prints `CMD RECEIVED seq/state` + `RSSI/SNR` per command, needs DTR
asserted to emit serial, RTS low to avoid reset). Sim transmits telemetry ~1 Hz.

## Method

- **Downlink (sim → remote):** both remotes already send per-packet RSSI / SNR /
  loss % over BLE (bytes 7 / 13 / 9). `tools/rangelog.py` connects the PC to
  **both remotes at once** (bleak) and logs them side by side — no firmware
  change on either remote. Old = `D0:C7:A4:2F:0F:6F`, new = `E1:3E:5D:43:6C:51`
  (both advertise as "Winch").
- **Uplink (remote → sim):** `tools/simlog.ps1` logs every command the sim hears.
- Remotes are listen-only unless a button is pressed (or the app sends config),
  so two remotes on at once do not collide.
- Keep remotes in state ≥ 1 during tests — state 0 sleeps after 30 min idle
  (the old remote did, mid-test).
- BLE notifications include a 2 s heartbeat that repeats the last RSSI, so use
  medians; `lost_pct` is computed by the remote from sequence gaps and is exact.

## Caveat that governs every RSSI number below

The E22 has an **LNA ahead of the SX1262**, so the new remote's reported RSSI
is inflated by the LNA gain (unknown, not measured). "New − old = −3 dB" in
RSSI therefore means the new remote's *receive* side is somewhat worse than
that, partly offset by the LNA's lower noise figure. SNR is unbiased, but it
sat at its 10–11 dB ceiling in every test today, so it could not separate the
two. Antenna-vs-antenna comparisons **on the same remote** are unaffected.

## Bench results (`bench/`, sim across the room, 30 s each)

All figures are median RSSI; the old remote is the fixed reference.

| Test | New | Old | New − old |
|---|---|---|---|
| Desk spot A/B, position 1 (`pos1`) | −25 | −26 | +1 |
| Desk spots swapped (`pos2`) | −21 | −31 | +10 |
| → per spot: A +6 dB, B +5 dB (position alone is worth ~5 dB indoors) | | | |
| Seeed A-03, open (`ant1_open`) | −30 | −33 | **+3** |
| 2J 868 flex, 10 cm cable, open (`ant2_open`) | −47 | −34 | **−13** |
| 2J reseated (`ant2_reseat`) | −57 (−63…−54) | −34 | **−23**, unstable |
| Seeed A-03 **in enclosure** (`ant1_encl`) | −33 | −31 | **−2** |
| Handheld, old L / new R (`hand1`) | −33 | −27 | −6 |
| Handheld, swapped (`hand2`) | −30 | −30 | 0 |
| **Handheld average, Seeed in enclosure** | | | **≈ −3** |

- **Seeed A-03 (860–930 MHz, 5 cm cable) is the antenna to use.** It fits the
  enclosure. The enclosure + placement costs it ~5 dB vs open air.
- **2J is 16–26 dB worse and unstable** — a connector/cable fault or wrong
  connector type (MHF4 vs U.FL), not an antenna-design effect (that would be a
  few dB, and gain does not change with distance). The E22 socket is fine: the
  Seeed antenna read back stable afterwards.
- In the hand, the PCB antenna varies much more (6–10 dB spread) than the
  ½-wave whip (2–3 dB).

## Walk results (`walk/`, sim indoors at the PC, 2 × ~66 m)

Phone app logging, same route, button presses every ~10 s.

| Distance | Old RSSI | New RSSI | New − old | SNR (both) |
|---|---|---|---|---|
| 0–19 m | −15 | −23 | (GPS jitter near house) | 10.5–11 |
| 20–39 m | −51 | −49 | +2 | 11 |
| 40–59 m | −54 | −57 | −3 | 10–11 |
| 60+ m | −52 | −57 | −5 | 10–11 |

Uplink, new remote (`sim_uplink_new_remote.csv`): 19 commands, **all ACKed
first try, no retries**; −50…−56 dBm at 20–30 m, −62…−67 at 40–60 m, −82 once
at 63 m. **The old remote's uplink walk was lost** to a logger bug (PowerShell
`-f` precedence, fixed in `tools/simlog.ps1`), so there is no uplink A/B.

## Conclusions

1. The new remote works end-to-end in the field: commands, ACKs, telemetry.
2. Downlink RSSI is within ~0 to −5 dB of the old remote at the same distance,
   matching the handheld bench result (≈ −3 dB). dB differences hold at any
   distance, so this carries to 500 m+ — **except** for the unknown LNA gain
   inflating the new remote's numbers.
3. **1 W output is configured (22 dBm into a +7.25 dB PA) but not confirmed
   over the air** — needs the uplink A/B.

## Open

- **Uplink A/B:** repeat the 60 m walk with the old remote while the sim logs
  (5 min). The sim measures both remotes with the same radio and no LNA — the
  unbiased comparison and the 1 W check.
- **LNA gain:** measure each remote's noise floor (idle RSSI); the difference
  corrects the downlink numbers. Needs a temporary build on the new remote only.
- Test the new remote on **battery** (boost fed via Q1, ~1 A per transmit), not
  just USB.
- First real flying day with both remotes; check SNR / loss near the far end.
- 2J: check connector type and cable, or drop it.

## Tools (`tools/`)

| File | What |
|---|---|
| `rangelog.py` | BLE logger for both remotes at once: `python rangelog.py 30 ADDR=OLD ADDR=NEW` |
| `summarize.py` | median RSSI / SNR / max loss per remote, and new − old |
| `simlog.ps1` | logs sim command receptions to CSV with PC timestamps |
| `boosttest_main.cpp` | holds D3 (boost EN) HIGH 60 s to measure `VCC_E22` before fitting the E22 |
| `buzztest_main.cpp` | differential vs single-ended piezo A/B and frequency sweep (NRF_PWM1) |
