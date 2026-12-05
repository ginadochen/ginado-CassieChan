#!/usr/bin/env python3
"""
Build an audiophile 9-Band 44.1kHz STEREO Hi-Fi Ferrari 812 GTS Real Dyno Bank
directly from the original 48kHz stereo source streams in .local/f812_sources/:
  - Plan B (Web Cockpit): 44.1kHz STEREO Lossless FLAC (24-bit when fits, zero ADPCM hiss, zero MP3 loop gap!)
  - Plan A (ATOM Lite BT A2DP): Native 44.1kHz STEREO Uncompressed 16-bit PCM (1:1 match to Classic BT A2DP!)
"""

from __future__ import annotations

import base64
import json
import math
import struct
import subprocess
import tempfile
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC_DIR = ROOT / ".local" / "f812_sources"
OUT_WEB_JS = ROOT / "src" / "car-firmware" / "main" / "web" / "ferrari812_bank.js"
OUT_BT_H = ROOT / "src" / "exhaust-bt-node" / "main" / "ferrari812_bank.h"
TARGET_SR = 44100


def load_stereo_44k_f32(path: Path) -> tuple[list[float], list[float]]:
    """Decode original stereo m4s/wav cleanly to 44.1kHz stereo 32-bit float via ffmpeg soxr resampler."""
    tmp = path.with_suffix(".44k_st.tmp.raw")
    subprocess.run(
        [
            "ffmpeg", "-y", "-i", str(path),
            "-ac", "2", "-ar", str(TARGET_SR),
            "-af", "aresample=resampler=soxr:precision=28",
            "-f", "f32le", "-acodec", "pcm_f32le", str(tmp),
        ],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    raw = tmp.read_bytes()
    tmp.unlink(missing_ok=True)
    n_floats = len(raw) // 4
    vals = struct.unpack(f"<{n_floats}f", raw)
    left = list(vals[0::2])
    right = list(vals[1::2])
    return left, right


def lerp(arr: list[float], idx: float) -> float:
    i0 = int(idx)
    if i0 < 0 or i0 + 1 >= len(arr):
        return 0.0
    f = idx - i0
    return arr[i0] * (1.0 - f) + arr[i0 + 1] * f


def extract_dechirped_stereo_band(
    src_l: list[float],
    src_r: list[float],
    start_s: float,
    dur_s: float,
    rpm_start: float,
    rpm_end: float,
    loop_sec: float = 0.30,
    target_rms: float = 0.24,
) -> tuple[float, list[float], list[float]]:
    """De-chirp stereo pair identically and lock loop length via L+R mono autocorrelation."""
    rpm_ref = 0.5 * (rpm_start + rpm_end)
    slope = (rpm_end - rpm_start) / max(0.05, dur_s)

    wl: list[float] = []
    wr: list[float] = []
    t_src = 0.0
    dt = 1.0 / TARGET_SR
    while t_src < dur_s:
        idx = (start_s + t_src) * TARGET_SR
        wl.append(lerp(src_l, idx))
        wr.append(lerp(src_r, idx))
        r_inst = rpm_start + slope * t_src
        t_src += dt * (rpm_ref / max(300.0, r_inst))

    target_L = int(loop_sec * TARGET_SR)
    xfade = int(0.08 * TARGET_SR)
    if len(wl) < target_L + xfade + 1000:
        target_L = max(6000, len(wl) - xfade - 800)

    i0 = min(400, max(0, (len(wl) - target_L - xfade) // 4))
    mono = [0.5 * (a + b) for a, b in zip(wl, wr)]
    ref = mono[i0 : i0 + 1024]
    best_L = target_L
    best_corr = -1e18
    for cand in range(target_L - 640, target_L + 640, 2):
        if i0 + cand + xfade >= len(mono) or cand < 4800:
            continue
        seg = mono[i0 + cand : i0 + cand + 1024]
        if len(seg) < 1024:
            continue
        c = sum(a * b for a, b in zip(ref, seg))
        if c > best_corr:
            best_corr = c
            best_L = cand

    L = best_L
    loop_l = wl[i0 : i0 + L]
    loop_r = wr[i0 : i0 + L]
    tail_l = wl[i0 + L : i0 + L + xfade]
    tail_r = wr[i0 + L : i0 + L + xfade]
    for k in range(xfade):
        u = k / xfade
        wh = math.sin(u * math.pi * 0.5)
        wt = math.cos(u * math.pi * 0.5)
        loop_l[k] = loop_l[k] * wh + tail_l[k] * wt
        loop_r[k] = loop_r[k] * wh + tail_r[k] * wt

    # DC removal + matched stereo RMS normalization (preserves L/R stereo image!)
    ml = sum(loop_l) / len(loop_l)
    mr = sum(loop_r) / len(loop_r)
    loop_l = [x - ml for x in loop_l]
    loop_r = [x - mr for x in loop_r]
    rms = math.sqrt((sum(x * x for x in loop_l) + sum(x * x for x in loop_r)) / (2.0 * len(loop_l))) + 1e-9
    gain = target_rms / rms
    peak = max(max(abs(x) for x in loop_l), max(abs(x) for x in loop_r)) * gain
    if peak > 0.94:
        gain *= (0.94 / peak)
    loop_l = [max(-0.99, min(0.99, x * gain)) for x in loop_l]
    loop_r = [max(-0.99, min(0.99, x * gain)) for x in loop_r]
    return rpm_ref, loop_l, loop_r


def extract_stereo_oneshot(
    src_l: list[float], src_r: list[float], start_s: float, dur_s: float, target_peak: float = 0.92
) -> tuple[list[float], list[float]]:
    i0 = int(start_s * TARGET_SR)
    n = int(dur_s * TARGET_SR)
    sl = list(src_l[i0 : i0 + n])
    sr = list(src_r[i0 : i0 + n])
    ml = sum(sl) / max(1, len(sl))
    mr = sum(sr) / max(1, len(sr))
    sl = [x - ml for x in sl]
    sr = [x - mr for x in sr]
    fin = min(440, len(sl) // 6)
    fout = min(3500, len(sl) // 3)
    for k in range(fin):
        w = k / fin
        sl[k] *= w
        sr[k] *= w
    for k in range(fout):
        w = math.cos((k / fout) * math.pi * 0.5)
        sl[len(sl) - fout + k] *= w
        sr[len(sr) - fout + k] *= w
    peak = max(max(abs(x) for x in sl), max(abs(x) for x in sr)) + 1e-9
    g = target_peak / peak
    return [max(-0.99, min(0.99, x * g)) for x in sl], [max(-0.99, min(0.99, x * g)) for x in sr]


def encode_stereo_flac(left: list[float], right: list[float], bits: int = 24) -> bytes:
    """Encode stereo float [-1, 1] into sample-exact lossless 24-bit (or 16-bit) 44.1kHz FLAC."""
    interleaved = bytearray(len(left) * 8)
    for i, (l, r) in enumerate(zip(left, right)):
        struct.pack_into("<ff", interleaved, i * 8, l, r)
    with tempfile.TemporaryDirectory() as td:
        raw_p = Path(td) / "in.f32"
        flac_p = Path(td) / "out.flac"
        raw_p.write_bytes(interleaved)
        sample_fmt = "s32" if bits == 24 else "s16"
        cmd = [
            "ffmpeg", "-y", "-f", "f32le", "-ar", str(TARGET_SR), "-ac", "2", "-i", str(raw_p),
            "-c:a", "flac", "-compression_level", "12", "-sample_fmt", sample_fmt,
        ]
        if bits == 24:
            cmd += ["-bits_per_raw_sample", "24"]
        cmd.append(str(flac_p))
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return flac_p.read_bytes()


def to_i16_interleaved(left: list[float], right: list[float]) -> list[int]:
    out: list[int] = []
    for l, r in zip(left, right):
        out.append(max(-32767, min(32767, int(round(l * 32767.0)))))
        out.append(max(-32767, min(32767, int(round(r * 32767.0)))))
    return out


def main() -> None:
    dyno_src = SRC_DIR / "dyno_812_gts.m4s"
    ipe_src = SRC_DIR / "start_812_ipe.m4s"
    if not dyno_src.exists():
        dyno_src = SRC_DIR / "dyno_812_gts.wav"
    if not ipe_src.exists():
        ipe_src = SRC_DIR / "start_812_ipe.wav"

    print(f"Decoding original 48kHz STEREO sources -> {TARGET_SR} Hz float32 (soxr HQ)...")
    dyno_l, dyno_r = load_stereo_44k_f32(dyno_src)
    ipe_l, ipe_r = load_stereo_44k_f32(ipe_src)

    start_l, start_r = extract_stereo_oneshot(ipe_l, ipe_r, 5.90, 1.55, target_peak=0.92)
    pop_l, pop_r = extract_stereo_oneshot(ipe_l, ipe_r, 10.65, 0.22, target_peak=0.95)

    band_specs = [
        ("b0_1050", ipe_l,  ipe_r,   7.72, 0.72, 1050.0, 1050.0, 0.30, 0.19),
        ("b1_2400", dyno_l, dyno_r, 210.75, 0.85, 2360.0, 2520.0, 0.30, 0.23),
        ("b2_3300", dyno_l, dyno_r, 213.70, 0.85, 3220.0, 3440.0, 0.29, 0.24),
        ("b3_4350", dyno_l, dyno_r, 217.50, 0.85, 4240.0, 4480.0, 0.28, 0.25),
        ("b4_5350", dyno_l, dyno_r, 220.65, 0.85, 5240.0, 5520.0, 0.27, 0.26),
        ("b5_6350", dyno_l, dyno_r, 223.50, 0.85, 6260.0, 6540.0, 0.27, 0.27),
        ("b6_7450", dyno_l, dyno_r, 226.45, 0.85, 7350.0, 7640.0, 0.26, 0.28),
        ("b7_8200", dyno_l, dyno_r, 228.70, 0.80, 8100.0, 8360.0, 0.25, 0.29),
        ("b8_8620", dyno_l, dyno_r, 230.15, 0.80, 8540.0, 8640.0, 0.25, 0.30),
    ]

    bands: list[tuple[float, list[float], list[float]]] = []
    for name, sl, sr_ch, st, du, r0, r1, lsec, trms in band_specs:
        rpm_ref, bl, br = extract_dechirped_stereo_band(sl, sr_ch, st, du, r0, r1, lsec, trms)
        bands.append((rpm_ref, bl, br))
        print(f"  {name:8s} : {len(bl):6d} stereo frames ({len(bl)/TARGET_SR:.3f}s) @ {rpm_ref:.0f} RPM")

    # 1. Encode Plan-B Web Cockpit as 24-bit 44.1kHz Stereo Lossless FLAC!
    #    Check size: if Base64 fits comfortably in K151's remaining Flash (<950 KB), ship full 24-bit Stereo FLAC!
    bits = 24
    start_flac = encode_stereo_flac(start_l, start_r, bits=bits)
    pop_flac = encode_stereo_flac(pop_l, pop_r, bits=bits)
    bands_flac = [(rpm_ref, encode_stereo_flac(bl, br, bits=bits)) for rpm_ref, bl, br in bands]
    total_flac = len(start_flac) + len(pop_flac) + sum(len(b) for _, b in bands_flac)
    print(f"Plan-B 24-bit 44.1kHz Stereo FLAC total: {total_flac:,} B ({total_flac/1024:.1f} KB)")

    if total_flac * 1.35 > 1100 * 1024:
        print("  -> Exceeds K151 budget at 24-bit, switching FLAC to lossless 16-bit 44.1kHz Stereo...")
        bits = 16
        start_flac = encode_stereo_flac(start_l, start_r, bits=bits)
        pop_flac = encode_stereo_flac(pop_l, pop_r, bits=bits)
        bands_flac = [(rpm_ref, encode_stereo_flac(bl, br, bits=bits)) for rpm_ref, bl, br in bands]
        total_flac = len(start_flac) + len(pop_flac) + sum(len(b) for _, b in bands_flac)
        print(f"Plan-B 16-bit 44.1kHz Stereo FLAC total: {total_flac:,} B ({total_flac/1024:.1f} KB)")

    web_obj = {
        "fmt": "flac",
        "bits": bits,
        "ch": 2,
        "sr": TARGET_SR,
        "start": base64.b64encode(start_flac).decode("ascii"),
        "pop": base64.b64encode(pop_flac).decode("ascii"),
        "bands": [
            {"rpm": round(rpm_ref), "d": base64.b64encode(fl).decode("ascii")}
            for rpm_ref, fl in bands_flac
        ],
    }
    js_str = "window.FERRARI812_BANK=" + json.dumps(web_obj, separators=(",", ":")) + ";\n"
    OUT_WEB_JS.write_text(js_str, encoding="utf-8")
    print(f"Wrote {OUT_WEB_JS} ({len(js_str)/1024:.1f} KB, {bits}-bit {TARGET_SR}Hz Stereo FLAC)")

    # 2. Emit Plan-A ATOM Lite Header: Native 44.1kHz STEREO Uncompressed 16-bit PCM (1:1 match to BT A2DP!)
    lines = [
        "#pragma once",
        "// Auto-generated 9-Band Native 44.1kHz STEREO 16-bit Uncompressed Ferrari 812 GTS Dyno Bank",
        "// Built by tools/build_ferrari812_bank.py (personal DIY use, gitignored)",
        "#include <cstdint>",
        "#define HAS_FERRARI812_DYNO_BANK 1",
        "#define FERRARI812_IS_STEREO 1",
        "",
        "namespace f812_bank {",
        f"constexpr uint32_t kSampleRate = {TARGET_SR};",
        f"constexpr uint32_t kNumBands   = {len(bands)};",
        "",
    ]

    total_bt_bytes = 0

    def emit_stereo_i16(sym: str, l_arr: list[float], r_arr: list[float]):
        nonlocal total_bt_bytes
        inter = to_i16_interleaved(l_arr, r_arr)
        frames = len(l_arr)
        total_bt_bytes += len(inter) * 2
        lines.append(f"constexpr uint32_t k_{sym}_frames = {frames};")
        lines.append(f"alignas(4) static const int16_t k_{sym}_pcm[{len(inter)}] = {{")
        for off in range(0, len(inter), 16):
            lines.append("  " + ",".join(str(v) for v in inter[off : off + 16]) + ",")
        lines.append("};")
        lines.append("")

    # Cap cold-start on ATOM Lite to 1.25s stereo (~220 KB) -> total ~700 KB (fits easily in 3.5MB app partition!)
    cap_start = int(1.25 * TARGET_SR)
    emit_stereo_i16("start", start_l[:cap_start], start_r[:cap_start])
    emit_stereo_i16("pop", pop_l, pop_r)
    for idx, (rpm_ref, bl, br) in enumerate(bands):
        emit_stereo_i16(f"band{idx}", bl, br)

    lines.append("struct BandDesc { float rpm; const int16_t* pcm; uint32_t frames; };")
    lines.append("static const BandDesc kBands[kNumBands] = {")
    for idx, (rpm_ref, _, _) in enumerate(bands):
        lines.append(f"  {{ {rpm_ref:.1f}f, k_band{idx}_pcm, k_band{idx}_frames }},")
    lines.append("};")
    lines.append("}  // namespace f812_bank")
    OUT_BT_H.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {OUT_BT_H} (Native 44.1kHz Stereo 16-bit PCM = {total_bt_bytes/1024:.1f} KB)")


if __name__ == "__main__":
    main()
