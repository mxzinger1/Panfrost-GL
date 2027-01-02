#!/usr/bin/env python3
"""G52 / Bifrost v7 optimizations for the Mesa 27 build."""
import base64, gzip
from pathlib import Path

d = Path(__file__).resolve().parent


def load(prefix):
    i = 0
    payload = ""
    while (d / f"{prefix}.{i}").exists():
        payload += (d / f"{prefix}.{i}").read_text()
        i += 1
    return gzip.decompress(base64.b64decode(payload))


g = {"__name__": "__main__"}
exec(compile(load("mesa27_g52.b64"), "mesa27_g52_real.py", "exec"), g)
exec(compile(load("mesa27_g52_hr.b64"), "mesa27_g52_hr_real.py", "exec"), g)
