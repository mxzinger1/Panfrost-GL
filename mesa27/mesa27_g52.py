#!/usr/bin/env python3
"""G52 / Bifrost v7 optimizations for the Mesa 27 build."""
import base64, gzip
from pathlib import Path

d = Path(__file__).resolve().parent
parts = ("mesa27_g52.b64.0", "mesa27_g52.b64.1", "mesa27_g52.b64.2", "mesa27_g52.b64.3")
payload = "".join((d / p).read_text() for p in parts)
exec(compile(gzip.decompress(base64.b64decode(payload)), "mesa27_g52_real.py", "exec"),
     {"__name__": "__main__"})
