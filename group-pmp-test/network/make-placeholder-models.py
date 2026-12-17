#!/usr/bin/env python3
"""Synthetic wiring fixtures ONLY. Not calibration, measurements or evidence."""
import argparse
import hashlib
from pathlib import Path

p=argparse.ArgumentParser(description=__doc__)
p.add_argument("--output",required=True)
a=p.parse_args()
root=Path(a.output); root.mkdir(parents=True,exist_ok=True)
for workload in ("hmac","json"):
    # Illustrative capacities and power, intentionally NOT claimed as board data.
    capacities=(800,1100,1600,3000) if workload=="hmac" else (1000,1400,2100,4000)
    powers=(3400,3550,3800,4600)
    rows=[]
    for opp,capacity in enumerate(capacities):
        for rate in range(100,2001,100):
            duration=max(17990/rate,18000/capacity)+.02
            latency=10*1000/max(1,capacity-rate) if rate<capacity else 1000*(18000/capacity-17990/rate)
            rows.append(f"{opp},{rate},{max(1,latency):.6f},{powers[opp]},{duration:.6f},0")
    recipe="SYNTHETIC-NOT-MEASURED-v1\n"+workload+"\n"+"\n".join(rows)
    text="\n".join(["web-http-interpolation-curves-v1",workload,"placeholder",
        hashlib.sha256(recipe.encode()).hexdigest(),"async",
        "18000,%d,10,95,200"%(0 if workload=="json" else 256),
        ",".join(map(str,capacities))]+rows)+"\n"
    path=root/(workload+"-placeholder.csv")
    path.write_text(text,encoding="ascii")
    print("PLACEHOLDER NOT MEASURED: "+str(path))
