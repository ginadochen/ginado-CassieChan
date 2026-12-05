#!/usr/bin/env python3
"""
Build an audiophile 7-Band 44.1kHz STEREO Hi-Fi Mercedes-AMG C63 S / GT V8
Real Exhaust Bank from .local/gt3_amg_sources/amg_c63s_pure.m4s & amg_gts_pure.m4s:
  - Plan B (Web Cockpit): 24-bit 44.1kHz STEREO Lossless FLAC (32-bit Float browser mix)
  - Plan A (ATOM Lite BT A2DP): Native 44.1kHz STEREO Uncompressed 16-bit PCM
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
SRC_DIR = ROOT / ".local" / "gt3_amg_sources"
OUT_WEB_JS = ROOT / "src" / "car-firmware" / "main" / "web" / "amgv8_bank.js"
OUT_BT_H = ROOT / "src" / "exhaust-bt-node" / "main" / "amgv8_bank.h"
TARGET_SR = 44100


def load_stereo_44k_f32(path: Path) -> tuple[list[float], list[float]]:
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
    vals = struct.unpack(f"<{len(raw)//4}f", raw)
    return list(vals[0::2]), list(vals[1::2])


def lerp(arr: list[float], idx: float) -> float:
    i0 = int(idx)
    if i0 < 0 or i0 + 1 >= len(arr):
        return 0.0
    f = idx - i0
    return arr[i0] * (1.0 - f) + arr[i0 + 1] * f


def extract_dechirped_stereo_band(
    src_l: list[float], src_r: list[float],
    start_s: float, dur_s: float, rpm_start: float, rpm_end: float,
    loop_sec: float = 0.24, target_rms: float = 0.25,
) -> tuple[float, list[float], list[float]]:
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
    xfade = int(min(0.072, loop_sec * 0.30) * TARGET_SR)
    if len(wl) < target_L + xfade + 700:
        target_L = max(4400, len(wl) - xfade - 500)

    i0 = min(320, max(0, (len(wl) - target_L - xfade) // 4))
    mono = [0.5 * (a + b) for a, b in zip(wl, wr)]
    ref = mono[i0 : i0 + 1024]
    best_L = target_L
    best_corr = -1e18
    for cand in range(target_L - 650, target_L + 650, 2):
        if i0 + cand + xfade >= len(mono) or cand < 4000:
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

    ml = sum(loop_l) / len(loop_l)
    mr = sum(loop_r) / len(loop_r)
    loop_l = [x - ml for x in loop_l]
    loop_r = [x - mr for x in loop_r]
    rms = math.sqrt((sum(x * x for x in loop_l) + sum(x * x for x in loop_r)) / (2.0 * len(loop_l))) + 1e-9
    gain = target_rms / rms
    peak = max(max(abs(x) for x in loop_l), max(abs(x) for x in loop_r)) * gain
    if peak > 0.94:
        gain *= (0.94 / peak)
    return rpm_ref, [max(-0.99, min(0.99, x * gain)) for x in loop_l], [max(-0.99, min(0.99, x * gain)) for x in loop_r]


def extract_stereo_oneshot(
    src_l: list[float], src_r: list[float],
    start_s: float, dur_s: float, target_peak: float = 0.94,
    fin_ms: float = 5.0, fout_ms: float = 95.0,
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
    interleaved = bytearray(len(left) * 8)
    for i, (l, r) in enumerate(zip(left, right)):
        struct.pack_into("<ff", interleaved, i * 8, l, r)
    with tempfile.TemporaryDirectory() as td:
        raw_p = Path(td) / "in.f32"
        flac_p = Path(td) / "out.flac"
        raw_p.write_bytes(interleaved)
        cmd = [
            "ffmpeg", "-y", "-f", "f32le", "-ar", str(TARGET_SR), "-ac", "2", "-i", str(raw_p),
            "-c:a", "flac", "-compression_level", "12",
            "-sample_fmt", "s32" if bits == 24 else "s16",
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


def render_preview(out_mp3: Path, start_lr, pop_lr, bands) -> None:
    dur = 10.0
    N = int(dur * TARGET_SR)
    out_l = [0.0] * N
    out_r = [0.0] * N
    pos = [0.0] * len(bands)

    sl, sr_ch = start_lr
    for i in range(min(len(sl), N)):
        out_l[i] += sl[i] * 0.94
        out_r[i] += sr_ch[i] * 0.94

    def add_pop(t_s: float, rate: float = 1.0, amp: float = 0.92):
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

    add_pop(4.45, 0.94, 0.85)
    add_pop(7.15, 0.98, 0.88)
    add_pop(8.15, 0.92, 0.96)
    add_pop(8.35, 1.04, 0.88)
    add_pop(8.58, 0.88, 0.80)

    for i in range(N):
        t = i / TARGET_SR
        if t < 1.45:
            rpm, thr, duck = 850.0, 0.0, (0.22 if t < 1.05 else 0.22 + 0.78 * (t - 1.05) / 0.40)
        elif t < 4.45:
            u = (t - 1.45) / (4.45 - 1.45)
            rpm, thr, duck = 850.0 + 6100.0 * (u ** 0.92), 1.0, 1.0
        elif t < 4.53:
            rpm, thr, duck = 4750.0, 0.2, 0.22
        elif t < 7.15:
            u = (t - 4.53) / (7.15 - 4.53)
            rpm, thr, duck = 4750.0 + 2250.0 * (u ** 0.94), 1.0, 1.0
        elif t < 7.23:
            rpm, thr, duck = 5150.0, 0.2, 0.22
        elif t < 8.10:
            u = (t - 7.23) / (8.10 - 7.23)
            rpm, thr, duck = 5150.0 + 1000.0 * u, 1.0, 1.0
        else:
            u = min(1.0, (t - 8.10) / 1.90)
            rpm, thr, duck = 6150.0 - 5000.0 * u, 0.0, 0.78

        bi = 0
        while bi < len(bands) - 2 and rpm > bands[bi + 1][0]:
            bi += 1
        r0, l0_a, r0_a = bands[bi]
        r1, l1_a, r1_a = bands[bi + 1]
        u = max(0.0, min(1.0, (rpm - r0) / max(1.0, r1 - r0)))
        w0, w1 = math.cos(u * math.pi * 0.5), math.sin(u * math.pi * 0.5)
        s0, s1 = max(0.70, min(1.36, rpm / r0)), max(0.70, min(1.36, rpm / r1))

        def step_b(idx, bl, br, st):
            p = pos[idx]
            ii = int(p) % len(bl)
            i2 = (ii + 1) % len(bl)
            fr = p - int(p)
            pos[idx] = (p + st) % len(bl)
            return bl[ii] * (1 - fr) + bl[i2] * fr, br[ii] * (1 - fr) + br[i2] * fr

        vl0, vr0 = step_b(bi, l0_a, r0_a, s0)
        vl1, vr1 = step_b(bi + 1, l1_a, r1_a, s1)
        lg = (0.72 + 0.45 * thr) * duck
        out_l[i] += (vl0 * w0 + vl1 * w1) * lg
        out_r[i] += (vr0 * w0 + vr1 * w1) * lg

    pcm = bytearray(N * 4)
    for i in range(N):
        struct.pack_into("<hh", pcm, i * 4, int(math.tanh(out_l[i] * 0.95) * 31000), int(math.tanh(out_r[i] * 0.95) * 31000))
    with tempfile.TemporaryDirectory() as td:
        raw_p = Path(td) / "p.s16"
        raw_p.write_bytes(pcm)
        subprocess.run(["ffmpeg", "-y", "-f", "s16le", "-ar", str(TARGET_SR), "-ac", "2", "-i", str(raw_p), "-b:a", "192k", str(out_mp3)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print(f"Rendered AMG V8 preview -> {out_mp3}")


def main() -> None:
    c63s_src = SRC_DIR / "amg_c63s_pure.m4s"
    gts_src = SRC_DIR / "amg_gts_pure.m4s"
    if not c63s_src.exists() or not gts_src.exists():
        raise SystemExit(f"Missing AMG V8 sources in {SRC_DIR}")

    print(f"Decoding Mercedes-AMG C63 S / GT V8 stereo sources -> {TARGET_SR} Hz float32...")
    cl, cr = load_stereo_44k_f32(c63s_src)
    gl, gr = load_stereo_44k_f32(gts_src)

    # Iconic Mercedes-AMG C63 S V8 thunderous cold-start bark (22.65s..24.00s = 1.35s)
    start_l, start_r = extract_stereo_oneshot(cl, cr, 22.65, 1.35, target_peak=0.95, fin_ms=5.0, fout_ms=110.0)
    # Brutal Mercedes-AMG GT S cannon-shot exhaust backfire pop (133.06s..133.26s = 0.20s)
    pop_l, pop_r = extract_stereo_oneshot(gl, gr, 133.06, 0.20, target_peak=0.96, fin_ms=2.0, fout_ms=45.0)

    # 7 pure WOT Mercedes-AMG C63 S cross-plane V8 stereo bands (1230 -> 6540 RPM native -> 760..7000 RPM!)
    band_specs = [
        # (name, start_s, dur_s, rpm0, rpm1, web_sec, bt_sec, target_rms)
        ("b0_1100", 28.20, 0.95, 1100.0, 1100.0, 0.26, 0.18, 0.21),  # Deep bubbling AMG V8 idle
        ("b1_2220", 86.05, 0.55, 1800.0, 2640.0, 0.23, 0.17, 0.24),  # 2220 RPM brutal low-end V8 growl
        ("b2_3080", 86.75, 0.65, 2760.0, 3400.0, 0.23, 0.17, 0.25),  # 3080 RPM subterranean V8 roar
        ("b3_4020", 87.55, 0.55, 3550.0, 4490.0, 0.22, 0.17, 0.26),  # 4020 RPM mid-range thunder
        ("b4_5020", 91.35, 0.85, 4820.0, 5220.0, 0.23, 0.17, 0.27),  # 5020 RPM 4th-gear WOT surge
        ("b5_5740", 92.20, 0.85, 5520.0, 5960.0, 0.23, 0.17, 0.28),  # 5740 RPM 4th-gear WOT fury
        ("b6_6340", 93.15, 0.95, 6140.0, 6540.0, 0.23, 0.17, 0.29),  # 6340 RPM 4th-gear redline roar (to 7000 RPM!)
    ]

    web_bands = []
    bt_bands = []
    for name, st, du, r0, r1, wsec, bsec, trms in band_specs:
        rpm_ref, wbl, wbr = extract_dechirped_stereo_band(cl, cr, st, du, r0, r1, wsec, trms)
        _, bbl, bbr = extract_dechirped_stereo_band(cl, cr, st, du, r0, r1, bsec, trms)
        web_bands.append((rpm_ref, wbl, wbr))
        bt_bands.append((rpm_ref, bbl, bbr))
        print(f"  {name:8s} : web={len(wbl):5d} ({len(wbl)/TARGET_SR:.3f}s) | bt={len(bbl):5d} ({len(bbl)/TARGET_SR:.3f}s) @ {rpm_ref:.0f} RPM")

    # 1. Plan B: 24-bit 44.1kHz Stereo Lossless FLAC
    start_flac = encode_stereo_flac(start_l, start_r, bits=24)
    pop_flac = encode_stereo_flac(pop_l, pop_r, bits=24)
    bands_flac = [(r, encode_stereo_flac(bl, br, bits=24)) for r, bl, br in web_bands]
    web_obj = {
        "fmt": "flac", "bits": 24, "ch": 2, "sr": TARGET_SR,
        "start": base64.b64encode(start_flac).decode("ascii"),
        "pop": base64.b64encode(pop_flac).decode("ascii"),
        "bands": [{"rpm": round(r), "d": base64.b64encode(fl).decode("ascii")} for r, fl in bands_flac],
    }
    js_str = "window.AMGV8_BANK=" + json.dumps(web_obj, separators=(",", ":")) + ";\n"
    OUT_WEB_JS.write_text(js_str, encoding="utf-8")
    print(f"Wrote {OUT_WEB_JS} ({len(js_str)/1024:.1f} KB, 24-bit {TARGET_SR}Hz Stereo FLAC)")

    # 2. Plan A: Native 44.1kHz Stereo Uncompressed 16-bit PCM
    bt_start_l, bt_start_r = extract_stereo_oneshot(cl, cr, 22.65, 0.95, target_peak=0.95, fin_ms=5.0, fout_ms=90.0)
    bt_pop_l, bt_pop_r = extract_stereo_oneshot(gl, gr, 133.06, 0.16, target_peak=0.96, fin_ms=2.0, fout_ms=40.0)
    bt_start_i16 = to_i16_interleaved(bt_start_l, bt_start_r)
    bt_pop_i16 = to_i16_interleaved(bt_pop_l, bt_pop_r)
    bt_bands_i16 = [(r, to_i16_interleaved(bl, br)) for r, bl, br in bt_bands]
    bt_total = (len(bt_start_i16) + len(bt_pop_i16) + sum(len(a) for _, a in bt_bands_i16)) * 2
    print(f"Plan-A AMG V8 Native 44.1kHz Stereo 16-bit PCM total: {bt_total:,} B ({bt_total/1024:.1f} KB)")

    lines = [
        "#pragma once",
        "// Auto-generated by tools/build_amgv8_bank.py",
        "// Native 44.1kHz STEREO 16-bit Uncompressed PCM 7-Band Mercedes-AMG C63 S / GT V8 Bank",
        "#include <cstdint>",
        "#define HAS_AMGV8_DYNO_BANK 1",
        "",
        "namespace amgv8_bank {",
        f"constexpr uint32_t kSampleRate = {TARGET_SR};",
        "constexpr uint32_t kChannels   = 2;",
        f"constexpr uint32_t kNumBands   = {len(bt_bands_i16)};",
        "",
        "struct DynoBandStereo {",
        "    float          rpm;",
        "    uint32_t       frames;",
        "    const int16_t* pcm;",
        "};",
        "",
    ]

    def emit(cname: str, arr: list[int]) -> None:
        lines.append(f"constexpr uint32_t {cname}_frames = {len(arr)//2};")
        lines.append(f"alignas(4) static const int16_t {cname}_pcm[{len(arr)}] = {{")
        for off in range(0, len(arr), 16):
            lines.append("  " + ",".join(str(x) for x in arr[off : off + 16]) + ",")
        lines.append("};")
        lines.append("")

    emit("k_start", bt_start_i16)
    emit("k_pop", bt_pop_i16)
    for i, (_, arr) in enumerate(bt_bands_i16):
        emit(f"k_band{i}", arr)
    lines.append("static const DynoBandStereo kBands[kNumBands] = {")
    for i, (r, _) in enumerate(bt_bands_i16):
        lines.append(f"    {{{r:.1f}f, k_band{i}_frames, k_band{i}_pcm}},")
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace amgv8_bank")
    OUT_BT_H.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {OUT_BT_H}")

    if "--preview" in sys.argv:
        idx = sys.argv.index("--preview")
        if idx + 1 < len(sys.argv):
            render_preview(Path(sys.argv[idx + 1]), (start_l, start_r), (pop_l, pop_r), web_bands)


if __name__ == "__main__":
    main()
