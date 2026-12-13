"""
Range A/B logger: connects to two ParaWinch remotes over BLE at once and logs the
per-packet telemetry they already send to the phone (no firmware change).

Each notification = one MetricsPacket the remote received from the sim/winch.
BLE layout (20 B): [0] state, [7] rssi int8, [9] lostPct, [13] snr int8.

usage: python rangelog.py <seconds> ADDR=label [ADDR=label ...]
"""
import asyncio, csv, sys, time, datetime
from bleak import BleakClient

TX_CHAR = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"

def s8(b): return b - 256 if b > 127 else b

async def run_one(addr, label, writer, stop_at, counts):
    while time.time() < stop_at:
        try:
            async with BleakClient(addr, timeout=15.0) as c:
                print(f"[{label}] connected {addr}", flush=True)
                def on_notify(_, data: bytearray):
                    t = time.time()
                    row = [f"{t:.3f}", datetime.datetime.fromtimestamp(t).strftime("%H:%M:%S.%f")[:-3],
                           label, data[0], s8(data[7]), s8(data[13]), data[9]]
                    writer.writerow(row)
                    counts[label] = counts.get(label, 0) + 1
                    print(f"{row[1]}  {label:4s}  state={data[0]}  rssi={row[4]:4d}  snr={row[5]:3d}  lost={data[9]}%", flush=True)
                await c.start_notify(TX_CHAR, on_notify)
                while c.is_connected and time.time() < stop_at:
                    await asyncio.sleep(0.5)
                if time.time() < stop_at:
                    print(f"[{label}] disconnected, retrying", flush=True)
        except Exception as e:
            print(f"[{label}] connect failed: {e!r}, retrying", flush=True)
            await asyncio.sleep(2)

async def main():
    secs = float(sys.argv[1])
    pairs = [a.split("=") for a in sys.argv[2:]]
    fn = f"rangelog_{datetime.datetime.now():%Y%m%d_%H%M%S}.csv"
    with open(fn, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["epoch", "time", "remote", "state", "rssi_dBm", "snr_dB", "lost_pct"])
        counts = {}
        stop_at = time.time() + secs
        await asyncio.gather(*(run_one(a, l, w, stop_at, counts) for a, l in pairs))
    print(f"wrote {fn}  packets: {counts}")

asyncio.run(main())
