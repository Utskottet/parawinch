import csv, sys, statistics as st
rows = list(csv.DictReader(open(sys.argv[1])))
by = {}
for r in rows: by.setdefault(r["remote"], []).append(r)
med = {}
for k, v in sorted(by.items()):
    rs = [int(r["rssi_dBm"]) for r in v]; sn = [int(r["snr_dB"]) for r in v]; lo = [int(r["lost_pct"]) for r in v]
    med[k] = st.median(rs)
    print(f"{k:4s} n={len(v):3d}  RSSI median {st.median(rs):6.1f}  min {min(rs):4d}  max {max(rs):4d}   SNR median {st.median(sn):5.1f}   lost max {max(lo)}%")
if "NEW" in med and "OLD" in med:
    print(f"NEW - OLD = {med['NEW'] - med['OLD']:+.1f} dB")
