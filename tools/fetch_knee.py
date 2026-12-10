"""Download the example knee k-space used during development.

Fully sampled 8-coil knee scan from mridata.org, as redistributed in the
mikgroup/espirit-python repository. Writes data/knee.cfl and data/knee.hdr,
which the desktop app loads with "Load .cfl" (path: data/knee).

    python tools/fetch_knee.py
"""
import os
import urllib.request

BASE = "https://raw.githubusercontent.com/mikgroup/espirit-python/master/data/"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")

os.makedirs(OUT, exist_ok=True)
for name in ("knee.hdr", "knee.cfl"):
    dest = os.path.join(OUT, name)
    print("downloading", name, "->", dest)
    urllib.request.urlretrieve(BASE + name, dest)
print("done")
