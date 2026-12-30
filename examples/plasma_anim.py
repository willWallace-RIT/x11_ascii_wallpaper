#!/usr/bin/env python3
import math
import os
import time

cols = int(os.environ.get("ASCII_WP_COLS", os.environ.get("COLUMNS", "120")))
rows = int(os.environ.get("ASCII_WP_ROWS", os.environ.get("LINES", "40")))
fps = max(1, int(os.environ.get("ASCII_WP_FPS", "15")))

ramp = " .:-=+*#%@"
t = 0.0
dt = 1.0 / fps

while True:
    for r in range(rows):
        ny = (r / max(1, rows - 1)) * 2.0 - 1.0
        row_chars = []
        for c in range(cols):
            nx = (c / max(1, cols - 1)) * 2.0 - 1.0
            v = math.sin(nx * 3.5 + t * 1.4) + math.cos(ny * 4.0 - t * 1.1)
            v += math.sin(math.sqrt((nx * 2.0) ** 2 + (ny * 2.0) ** 2) * 4.5 - t * 2.0)
            norm = max(0.0, min(0.999999, (v + 3.0) / 6.0))
            idx = int(norm * len(ramp))
            row_chars.append(ramp[idx])
        print("".join(row_chars))
    print("---FRAME---", flush=True)
    t += dt
    time.sleep(dt)
