#!/usr/bin/env python3
"""Check that the RadioLib members the raw radio hooks reach still exist at upstream's RadioLib pin."""

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RADIOLIB_URL = "https://github.com/jgromes/RadioLib.git"
PIN_RE = re.compile(r"jgromes/RadioLib\s*@\s*([^\s;]+)")
GODMODE_RE = re.compile(r"-D\s*RADIOLIB_GODMODE=1\b")

# (header, member, what reaches it): members, not methods, because GODMODE exposes them and a rename only shows at compile time.
MEMBERS = [
    ("src/hal/Arduino/ArduinoHal.h", "spi", "one-pass switch"),
    ("src/Module.h", "hal", "one-pass switch"),
] + [("src/modules/SX126x/SX126x.h", m, "ULP scripts and adopt") for m in (
    "freqMHz", "bandwidthKhz", "bandwidth", "spreadingFactor", "codingRate", "ldrOptimize",
    "preambleLengthLoRa", "headerType", "implicitLen", "crcTypeLoRa", "invertIQEnabled")] + [
    ("src/modules/LR11x0/LR_common.h", m, "LR1110 retune (subclass access)") for m in (
    "freqMHz", "bandwidthKhz", "bandwidth", "spreadingFactor", "codingRate", "ldrOptimize",
    "preambleLengthLoRa", "headerType", "implicitLen", "crcTypeLoRa", "invertIQEnabled")]


def declared(text, member):
    return re.search(rf"\b{re.escape(member)}\s*(=(?!=)|;|,)", text) is not None


def pin_of(tree):
    text = (Path(tree) / "platformio.ini").read_text(encoding="utf-8")
    m = PIN_RE.search(text)
    return (m.group(1) if m else None), GODMODE_RE.search(text) is not None


def check(radiolib):
    missing = []
    for header, member, user in MEMBERS:
        path = Path(radiolib) / header
        if not path.exists() or not declared(path.read_text(encoding="utf-8"), member):
            missing.append(f"`{member}` ({header.split('/')[-1]}, {user})")
    return missing


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tree", required=True, help="upstream MeshCore checkout")
    ap.add_argument("--radiolib", help="RadioLib checkout to use instead of fetching the pinned tag")
    args = ap.parse_args()
    pin, godmode = pin_of(args.tree)
    if not pin:
        print("- upstream's RadioLib pin couldn't be found in platformio.ini, so the raw radio hooks' RadioLib members weren't checked")
        return 2
    problems = [] if godmode else ["`-DRADIOLIB_GODMODE=1` is gone from upstream's build flags, so every raw radio hook loses access to RadioLib's members"]
    if args.radiolib:
        missing = check(args.radiolib)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            got = subprocess.run(["git", "clone", "--quiet", "--depth", "1", "--branch", pin, RADIOLIB_URL, tmp],
                                 capture_output=True, text=True)
            if got.returncode != 0:
                print(f"- RadioLib `{pin}` couldn't be fetched, so the raw radio hooks' RadioLib members weren't checked")
                return 2
            missing = check(tmp)
    if missing:
        problems.append("missing " + ", ".join(missing))
    if problems:
        print(f"- RadioLib `{pin}`: " + "; ".join(problems) + ". Update the raw radio hooks in scripts/generate-board-config.py before adopting this pin.")
        return 2
    print(f"- RadioLib `{pin}`: every member the raw radio hooks reach is still there, and GODMODE is on")
    return 0


if __name__ == "__main__":
    sys.exit(main())
