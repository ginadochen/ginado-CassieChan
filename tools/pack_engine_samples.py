#!/usr/bin/env python3
"""
Pack real recorded engine audio headers from .local/Rc_Engine_Sound_ESP32/
into:
  1) src/exhaust-bt-node/main/engine_samples_real.h  (ESP32 Flash C arrays)
  2) src/car-firmware/main/web/exhaust_samples.js    (Base64 real PCM pack for Plan-B Web Cockpit)

Personal DIY use: generated assets are gitignored; repository remains clean MIT.
"""

from __future__ import annotations

import base64
import json
import os
import re
import struct
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC_DIR = ROOT / ".local" / "Rc_Engine_Sound_ESP32" / "src" / "vehicles" / "sounds"
LOCAL_WAVS: dict[str, Path] = {}
OUT_BT_H = ROOT / "src" / "exhaust-bt-node" / "main" / "engine_samples_real.h"
OUT_WEB_JS = ROOT / "src" / "car-firmware" / "main" / "web" / "exhaust_samples.js"

# All 4 primary car profiles now use dedicated Hi-Fi 44.1kHz stereo multi-band banks
# (Ferrari 812 GTS, Porsche 911 GT3, Mercedes-AMG C63/GT V8, VW Golf R Akrapovic).
# Keep only compact turbo whistle + wastegate flutter aux layers for Golf R (Profile 3).
SAMPLES = {
    "turbo_whistle": ("TurboWhistle.h", None),
    "wastegate": ("UnimogU1000TurboWastegate.h", 20000),
}


def parse_header(path: Path, max_samples: int | None) -> tuple[int, bytes]:
    text = path.read_text(encoding="utf-8", errors="ignore")
    rate_m = re.search(r"SampleRate\s*=\s*(\d+)", text, re.IGNORECASE)
    rate = int(rate_m.group(1)) if rate_m else 22050

    arr_m = re.search(r"\{([^}]*)\}", text, re.DOTALL)
    if not arr_m:
        raise ValueError(f"No array found in {path}")

    nums = [int(x) for x in re.findall(r"-?\d+", arr_m.group(1))]
    if max_samples is not None and len(nums) > max_samples:
        nums = nums[:max_samples]
        # Smooth 15ms fade-out at truncation point to prevent click
        fade = min(350, len(nums))
        for i in range(fade):
            k = (fade - 1 - i) / fade
            nums[len(nums) - fade + i] = int(round(nums[len(nums) - fade + i] * k))

    # Convert signed int8 (-128..127) to unsigned bytes (two's complement)
    raw = bytes((v & 0xFF) for v in nums)
    return rate, raw


def main() -> None:
    if not SRC_DIR.exists():
        raise SystemExit(f"Missing {SRC_DIR}. Clone Rc_Engine_Sound_ESP32 into .local/ first.")

    parsed: dict[str, tuple[int, bytes]] = {}
    total_bytes = 0
    for key, (fname, cap) in SAMPLES.items():
        fpath = SRC_DIR / fname
        rate, raw = parse_header(fpath, cap)
        parsed[key] = (rate, raw)
        total_bytes += len(raw)
        print(f"  {key:18s}: {len(raw):6d} bytes @ {rate} Hz ({len(raw)/rate:.2f}s) <- {fname}")

    for key, wpath in LOCAL_WAVS.items():
        if wpath.exists():
            with wave.open(str(wpath), "rb") as w:
                rate = w.getframerate()
                n = w.getnframes()
                s16 = struct.unpack(f"<{n}h", w.readframes(n))
            raw = bytes((max(-128, min(127, int(round(v / 256.0)))) & 0xFF) for v in s16)
            parsed[key] = (rate, raw)
            total_bytes += len(raw)
            print(f"  {key:18s}: {len(raw):6d} bytes @ {rate} Hz ({len(raw)/rate:.2f}s) <- {wpath.name}")

    print(f"TOTAL REAL ENGINE PCM PACK: {total_bytes:,} bytes ({total_bytes/1024:.1f} KB)")

    # 1. Emit C header for ATOM Lite (src/exhaust-bt-node/main/engine_samples_real.h)
    lines = [
        "#pragma once",
        "// Auto-generated from .local/Rc_Engine_Sound_ESP32 by tools/pack_engine_samples.py",
        "// Real recorded 22050Hz signed 8-bit PCM supercar/V8 engine loops (personal DIY use)",
        "#include <cstdint>",
        "#define HAS_REAL_ENGINE_SAMPLES 1",
        "",
        "namespace real_sfx {",
        "",
    ]
    for key, (rate, raw) in parsed.items():
        lines.append(f"constexpr uint32_t k_{key}_rate = {rate};")
        lines.append(f"constexpr uint32_t k_{key}_len  = {len(raw)};")
        lines.append(f"alignas(4) static const int8_t k_{key}_pcm[{len(raw)}] = {{")
        for off in range(0, len(raw), 24):
            chunk = raw[off : off + 24]
            vals = ",".join(str(b - 256 if b >= 128 else b) for b in chunk)
            lines.append(f"  {vals},")
        lines.append("};")
        lines.append("")
    lines.append("}  // namespace real_sfx")
    OUT_BT_H.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {OUT_BT_H}")

    # 2. Emit compact JS asset bundle for Plan-B Web Cockpit (Base64 signed-8 PCM)
    web_obj = {
        key: {
            "r": rate,
            "b": base64.b64encode(raw).decode("ascii"),
        }
        for key, (rate, raw) in parsed.items()
    }
    js_text = "window.REAL_ENGINE_PACK=" + json.dumps(web_obj, separators=(",", ":")) + ";\n"
    OUT_WEB_JS.write_text(js_text, encoding="utf-8")
    print(f"Wrote {OUT_WEB_JS} ({len(js_text)/1024:.1f} KB)")


if __name__ == "__main__":
    main()
