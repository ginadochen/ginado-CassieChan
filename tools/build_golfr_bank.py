#!/usr/bin/env python3
"""
Build an audiophile 7-Band 44.1kHz STEREO Hi-Fi Volkswagen Golf R (EA888 2.0T + Akrapovic)
Real Exhaust Bank directly from the original 44.1kHz stereo source streams in .local/golfr_sources/:
  - Plan B (Web Cockpit): 44.1kHz STEREO Lossless FLAC (24-bit, zero ADPCM hiss, zero MP3 loop gap!)
  - Plan A (ATOM Lite BT A2DP): Native 44.1kHz STEREO Uncompressed 16-bit PCM (1:1 match to Classic BT A2DP!)

Also renders a verification preview clip in scratch if --preview <path.mp3> is passed.
"""

from __future__ import annotations

import base64
import json
import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC_DIR = ROOT / ".local" / "golfr_sources"
OUT_WEB_JS = ROOT / "src" / "car-firmware" / "main" / "web" / "golfr_bank.js"
OUT_BT_H = ROOT / "src" / "exhaust-bt-node" / "main" / "golfr_bank.h"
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
    return list(vals[0::2]), list(vals[1::2])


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
    loop_sec: float = 0.24,
    target_rms: float = 0.25,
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
    xfade = int(0.065 * TARGET_SR)
    if len(wl) < target_L + xfade + 800:
        target_L = max(4800, len(wl) - xfade - 600)

    i0 = min(360, max(0, (len(wl) - target_L - xfade) // 4))
    mono = [0.5 * (a + b) for a, b in zip(wl, wr)]
    ref = mono[i0 : i0 + 1024]
    best_L = target_L
    best_corr = -1e18
    for cand in range(target_L - 700, target_L + 700, 2):
        if i0 + cand + xfade >= len(mono) or cand < 4400:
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

    # DC removal + matched stereo RMS normalization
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
    src_l: list[float],
    src_r: list[float],
    start_s: float,
    dur_s: float,
    target_peak: float = 0.94,
    fin_ms: float = 8.0,
    fout_ms: float = 65.0,
) -> tuple[list[float], list[float]]:
    i0 = int(start_s * TARGET_SR)
    n = int(dur_s * TARGET_SR)
    sl = list(src_l[i0 : i0 + n])
    sr = list(src_r[i0 : i0 + n])
    ml = sum(sl) / max(1, len(sl))
    mr = sum(sr) / max(1, len(sr))
    sl = [x - ml for x in sl]
    sr = [x - mr for x in sr]
    fin = min(int(fin_ms * 0.001 * TARGET_SR), len(sl) // 6)
    fout = min(int(fout_ms * 0.001 * TARGET_SR), len(sl) // 3)
    for k in range(fin):
        w = k / max(1, fin)
        sl[k] *= w
        sr[k] *= w
    for k in range(fout):
        w = math.cos((k / max(1, fout)) * math.pi * 0.5)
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


def render_preview(
    out_mp3: Path,
    start_lr: tuple[list[float], list[float]],
    pop_lr: tuple[list[float], list[float]],
    bands: list[tuple[float, list[float], list[float]]],
) -> None:
    """Simulate a 9.5s Golf R Cold Start -> 1st/2nd/3rd Gear Full-Throttle Pull + DSG Fart + Pops & Bangs."""
    dur = 9.5
    N = int(dur * TARGET_SR)
    out_l = [0.0] * N
    out_r = [0.0] * N
    pos = [0.0] * len(bands)

    # Overlay cold start at t=0.0s
    sl, sr_ch = start_lr
    for i in range(min(len(sl), N)):
        out_l[i] += sl[i] * 0.92
        out_r[i] += sr_ch[i] * 0.92

    # Helper to stamp pop
    def add_pop(t_s: float, rate: float = 1.0, amp: float = 0.95):
        pl, pr = pop_lr
        idx0 = int(t_s * TARGET_SR)
        p = 0.0
        k = 0
        while int(p) + 1 < len(pl) and idx0 + k < N:
            i0 = int(p)
            f = p - i0
            out_l[idx0 + k] += (pl[i0] * (1 - f) + pl[i0 + 1] * f) * amp
            out_r[idx0 + k] += (pr[i0] * (1 - f) + pr[i0 + 1] * f) * amp
            p += rate
            k += 1

    # Pop events: DSG upshift farts at t=4.2s, t=6.8s + lift-off popcorn burst at t=7.7s..8.4s
    add_pop(4.18, 0.92, 0.85)
    add_pop(6.78, 0.96, 0.88)
    add_pop(7.72, 1.02, 0.95)
    add_pop(7.88, 0.88, 0.88)
    add_pop(8.06, 1.08, 0.82)
    add_pop(8.26, 0.93, 0.72)

    for i in range(N):
        t = i / TARGET_SR
        if t < 1.35:
            rpm = 1050.0
            thr = 0.0
            duck = 0.25 if t < 1.0 else (0.25 + 0.75 * (t - 1.0) / 0.35)
        elif t < 4.18:
            # 1st gear pull 1050 -> 6750 RPM
            u = (t - 1.35) / (4.18 - 1.35)
            rpm = 1050.0 + (6750.0 - 1050.0) * (u ** 0.92)
            thr = 1.0
            duck = 1.0
        elif t < 4.26:
            # Crisp DSG shift dip
            rpm = 4500.0
            thr = 0.2
            duck = 0.22
        elif t < 6.78:
            # 2nd gear pull 4500 -> 6800 RPM
            u = (t - 4.26) / (6.78 - 4.26)
            rpm = 4500.0 + (6800.0 - 4500.0) * (u ** 0.94)
            thr = 1.0
            duck = 1.0
        elif t < 6.86:
            rpm = 4900.0
            thr = 0.2
            duck = 0.22
        elif t < 7.65:
            # 3rd gear surge 4900 -> 5850 RPM
            u = (t - 6.86) / (7.65 - 6.86)
            rpm = 4900.0 + 950.0 * u
            thr = 1.0
            duck = 1.0
        else:
            # Lift off decel 5850 -> 1400 RPM
            u = min(1.0, (t - 7.65) / 1.85)
            rpm = 5850.0 - 4450.0 * u
            thr = 0.0
            duck = 0.78

        bi = 0
        while bi < len(bands) - 2 and rpm > bands[bi + 1][0]:
            bi += 1
        r0, l0_arr, r0_arr = bands[bi]
        r1, l1_arr, r1_arr = bands[bi + 1]
        u = max(0.0, min(1.0, (rpm - r0) / max(1.0, r1 - r0)))
        w0 = math.cos(u * math.pi * 0.5)
        w1 = math.sin(u * math.pi * 0.5)
        s0 = max(0.68, min(1.38, rpm / r0))
        s1 = max(0.68, min(1.38, rpm / r1))

        def step_band(idx: int, bl: list[float], br: list[float], step: float) -> tuple[float, float]:
            p = pos[idx]
            ii = int(p) % len(bl)
            i2 = (ii + 1) % len(bl)
            fr = p - int(p)
            pos[idx] = (p + step) % len(bl)
            return bl[ii] * (1 - fr) + bl[i2] * fr, br[ii] * (1 - fr) + br[i2] * fr

        vl0, vr0 = step_band(bi, l0_arr, r0_arr, s0)
        vl1, vr1 = step_band(bi + 1, l1_arr, r1_arr, s1)
        lg = (0.70 + 0.45 * thr) * duck
        out_l[i] += (vl0 * w0 + vl1 * w1) * lg
        out_r[i] += (vr0 * w0 + vr1 * w1) * lg

    # Soft limiter & encode MP3
    pcm = bytearray(N * 4)
    for i in range(N):
        l = math.tanh(out_l[i] * 0.95)
        r = math.tanh(out_r[i] * 0.95)
        struct.pack_into("<hh", pcm, i * 4, int(l * 31000), int(r * 31000))
    with tempfile.TemporaryDirectory() as td:
        raw_p = Path(td) / "prev.s16"
        raw_p.write_bytes(pcm)
        subprocess.run(
            ["ffmpeg", "-y", "-f", "s16le", "-ar", str(TARGET_SR), "-ac", "2", "-i", str(raw_p),
             "-b:a", "192k", str(out_mp3)],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
    print(f"Rendered audition preview -> {out_mp3}")


def main() -> None:
    s8r_src = SRC_DIR / "sound_8r.m4s"
    ak75_src = SRC_DIR / "akrapovic_75r.m4s"
    if not s8r_src.exists() or not ak75_src.exists():
        raise SystemExit(f"Missing Golf R source audio in {SRC_DIR}")

    print(f"Decoding Golf R stereo sources -> {TARGET_SR} Hz float32 (soxr HQ)...")
    s8_l, s8_r = load_stereo_44k_f32(s8r_src)
    a75_l, a75_r = load_stereo_44k_f32(ak75_src)

    # Real Golf R MK7.5 Akrapovic starter + cold-start bark (1.20s)
    start_l, start_r = extract_stereo_oneshot(a75_l, a75_r, 15.05, 1.20, target_peak=0.93, fin_ms=6.0, fout_ms=105.0)
    # Real Golf R Akrapovic crisp gunshot pop crackle (0.19s)
    pop_l, pop_r = extract_stereo_oneshot(a75_l, a75_r, 136.74, 0.19, target_peak=0.96, fin_ms=2.0, fout_ms=42.0)

    # 7 densely-spaced PURE ON-THROTTLE Golf R Akrapovic close-mic stereo bands (1110 -> 5880 RPM native -> 850..6800 RPM!)
    band_specs = [
        # (name, src_l, src_r, start_s, dur_s, rpm_start, rpm_end, loop_sec, target_rms)
        ("b0_1110", a75_l, a75_r,  19.40, 0.90, 1110.0, 1110.0, 0.22, 0.20),  # Deep Akrapovic titanium idle
        ("b1_2010", s8_l,  s8_r,   74.55, 0.90, 2010.0, 2010.0, 0.21, 0.23),  # 2010 RPM low-end load
        ("b2_2850", s8_l,  s8_r,  164.15, 0.55, 2550.0, 3150.0, 0.20, 0.25),  # 2850 RPM 1st-gear WOT low-mid growl
        ("b3_3960", s8_l,  s8_r,  153.50, 0.90, 3630.0, 4290.0, 0.20, 0.26),  # 3960 RPM WOT strong turbo boost
        ("b4_4750", s8_l,  s8_r,  167.85, 0.70, 4530.0, 4980.0, 0.19, 0.27),  # 4755 RPM 3rd-gear WOT pull
        ("b5_5325", s8_l,  s8_r,  168.75, 0.70, 5130.0, 5520.0, 0.19, 0.28),  # 5325 RPM 3rd-gear WOT high-rev surge
        ("b6_5720", s8_l,  s8_r,  169.45, 0.60, 5520.0, 5920.0, 0.19, 0.29),  # 5720 RPM 3rd-gear WOT redline (ends before shift!)
    ]

    bands: list[tuple[float, list[float], list[float]]] = []
    for name, sl, sr_ch, st, du, r0, r1, lsec, trms in band_specs:
        rpm_ref, bl, br = extract_dechirped_stereo_band(sl, sr_ch, st, du, r0, r1, lsec, trms)
        bands.append((rpm_ref, bl, br))
        print(f"  {name:8s} : {len(bl):6d} stereo frames ({len(bl)/TARGET_SR:.3f}s) @ {rpm_ref:.0f} RPM")

    # 1. Encode Plan-B Web Cockpit as 24-bit 44.1kHz Stereo Lossless FLAC
    bits = 24
    start_flac = encode_stereo_flac(start_l, start_r, bits=bits)
    pop_flac = encode_stereo_flac(pop_l, pop_r, bits=bits)
    bands_flac = [(rpm_ref, encode_stereo_flac(bl, br, bits=bits)) for rpm_ref, bl, br in bands]
    total_flac = len(start_flac) + len(pop_flac) + sum(len(b) for _, b in bands_flac)
    print(f"Plan-B 24-bit 44.1kHz Stereo FLAC total: {total_flac:,} B ({total_flac/1024:.1f} KB, ~{total_flac*1.34/1024:.1f} KB Base64)")

    if total_flac * 1.35 > 720 * 1024:
        print("  -> Tight for K151 Flash at 24-bit, switching Golf R FLAC to lossless 16-bit 44.1kHz Stereo...")
        bits = 16
        start_flac = encode_stereo_flac(start_l, start_r, bits=bits)
        pop_flac = encode_stereo_flac(pop_l, pop_r, bits=bits)
        bands_flac = [(rpm_ref, encode_stereo_flac(bl, br, bits=bits)) for rpm_ref, bl, br in bands]
        total_flac = len(start_flac) + len(pop_flac) + sum(len(b) for _, b in bands_flac)
        print(f"Plan-B 16-bit 44.1kHz Stereo FLAC total: {total_flac:,} B ({total_flac/1024:.1f} KB, ~{total_flac*1.34/1024:.1f} KB Base64)")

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
    js_str = "window.GOLFR_BANK=" + json.dumps(web_obj, separators=(",", ":")) + ";\n"
    OUT_WEB_JS.write_text(js_str, encoding="utf-8")
    print(f"Wrote {OUT_WEB_JS} ({len(js_str)/1024:.1f} KB, {bits}-bit {TARGET_SR}Hz Stereo FLAC)")

    # 2. Emit Plan-A ATOM Lite native 44.1kHz STEREO 16-bit uncompressed PCM C header
    bt_start_l, bt_start_r = extract_stereo_oneshot(a75_l, a75_r, 15.05, 1.15, target_peak=0.93, fin_ms=6.0, fout_ms=100.0)
    bt_start_i16 = to_i16_interleaved(bt_start_l, bt_start_r)
    bt_pop_i16 = to_i16_interleaved(pop_l, pop_r)
    bt_bands_i16 = [(rpm_ref, to_i16_interleaved(bl, br)) for rpm_ref, bl, br in bands]
    bt_total_bytes = (len(bt_start_i16) + len(bt_pop_i16) + sum(len(a) for _, a in bt_bands_i16)) * 2
    print(f"Plan-A Native 44.1kHz Stereo 16-bit PCM total: {bt_total_bytes:,} B ({bt_total_bytes/1024:.1f} KB)")

    lines = [
        "#pragma once",
        "// Auto-generated by tools/build_golfr_bank.py",
        "// Native 44.1kHz STEREO 16-bit Uncompressed PCM 7-Band VW Golf R Akrapovic Bank (personal DIY use)",
        "#include <cstdint>",
        "#define HAS_GOLFR_DYNO_BANK 1",
        "",
        "namespace golfr_bank {",
        f"constexpr uint32_t kSampleRate = {TARGET_SR};",
        "constexpr uint32_t kChannels   = 2;",
        f"constexpr uint32_t kNumBands   = {len(bt_bands_i16)};",
        "",
        "struct DynoBandStereo {",
        "    float          rpm;",
        "    uint32_t       frames;",
        "    const int16_t* pcm;  // Interleaved L, R (length = frames * 2)",
        "};",
        "",
    ]

    def emit_i16_array(cname: str, arr: list[int]) -> None:
        lines.append(f"constexpr uint32_t {cname}_frames = {len(arr)//2};")
        lines.append(f"alignas(4) static const int16_t {cname}_pcm[{len(arr)}] = {{")
        for off in range(0, len(arr), 16):
            lines.append("  " + ",".join(str(x) for x in arr[off : off + 16]) + ",")
        lines.append("};")
        lines.append("")

    emit_i16_array("k_start", bt_start_i16)
    emit_i16_array("k_pop", bt_pop_i16)
    for i, (rpm_ref, arr) in enumerate(bt_bands_i16):
        emit_i16_array(f"k_band{i}", arr)

    lines.append("static const DynoBandStereo kBands[kNumBands] = {")
    for i, (rpm_ref, _) in enumerate(bt_bands_i16):
        lines.append(f"    {{{rpm_ref:.1f}f, k_band{i}_frames, k_band{i}_pcm}},")
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace golfr_bank")
    OUT_BT_H.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {OUT_BT_H}")

    if "--preview" in sys.argv:
        idx = sys.argv.index("--preview")
        if idx + 1 < len(sys.argv):
            render_preview(Path(sys.argv[idx + 1]), (start_l, start_r), (pop_l, pop_r), bands)


if __name__ == "__main__":
    main()
