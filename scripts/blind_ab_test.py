#!/usr/bin/env python3
"""
Sluga DAW — Blind A/B Listening Test Harness (Phase 7)

Prepares loudness-matched, randomized, anonymized A/B WAV pairs comparing
Sluga DAW renders against user-provided reference renders (e.g. Ableton Live 12
or Fender Studio Pro 8), then scores the completed sheet without bias.

Zero external dependencies (Python 3 standard library only — Windows 11 & Linux).

Usage:
  1) Generate Sluga WAV samples:
       SlugaTests --gen-samples ./eval_samples/sluga
  2) Render matching time-stretch & pitch-shift WAVs in your reference DAW into
     ./eval_samples/reference/<material>/<filename>.wav
     (matching relative paths like drums/stretch_0.80x.wav, vocal/pitch_+3st.wav).
  3) Prepare blind A/B package:
       python3 scripts/blind_ab_test.py prepare \
           --sluga-dir ./eval_samples/sluga \
           --ref-dir ./eval_samples/reference \
           --ref-label "Reference DAW" \
           --out-dir ./eval_samples/blind_ab
  4) Listen to Trial_XX_A.wav vs Trial_XX_B.wav and fill in score_sheet.csv.
  5) Unblind and compute statistics:
       python3 scripts/blind_ab_test.py score --ab-dir ./eval_samples/blind_ab
"""

import argparse
import csv
import json
import math
import random
import struct
import sys
import wave
from pathlib import Path
from typing import Dict, List, Tuple


TARGET_RMS_DBFS = -18.0
PEAK_CEILING_DBFS = -1.0


def read_wav_float(path: Path) -> Tuple[int, int, List[List[float]]]:
    """Reads 16-bit PCM, 24-bit PCM, 32-bit PCM, or 32-bit IEEE float WAV."""
    raw = path.read_bytes()
    if len(raw) < 44 or raw[0:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise ValueError(f"Not a valid RIFF/WAVE file: {path}")

    pos = 12
    fmt_tag = None
    channels = 0
    sample_rate = 0
    bits_per_sample = 0
    data_bytes = b""

    while pos + 8 <= len(raw):
        chunk_id = raw[pos : pos + 4]
        chunk_size = struct.unpack_from("<I", raw, pos + 4)[0]
        pos += 8
        chunk_end = min(len(raw), pos + chunk_size)

        if chunk_id == b"fmt " and chunk_size >= 16:
            fmt_tag, channels, sample_rate, _, _, bits_per_sample = struct.unpack_from(
                "<HHIIHH", raw, pos
            )
            if fmt_tag == 0xFFFE and chunk_size >= 40:
                sub_tag = struct.unpack_from("<H", raw, pos + 24)[0]
                fmt_tag = sub_tag
        elif chunk_id == b"data":
            data_bytes = raw[pos:chunk_end]

        pos = chunk_end + (chunk_size & 1)

    if fmt_tag is None or channels <= 0 or sample_rate <= 0 or not data_bytes:
        raise ValueError(f"Missing WAV fmt/data chunks in: {path}")

    bytes_per_sample = bits_per_sample // 8
    frame_size = bytes_per_sample * channels
    num_frames = len(data_bytes) // frame_size
    out = [[0.0] * num_frames for _ in range(channels)]

    if fmt_tag == 3 and bits_per_sample == 32:
        vals = struct.unpack_from(f"<{num_frames * channels}f", data_bytes, 0)
        for ch in range(channels):
            out[ch] = list(vals[ch::channels])
    elif fmt_tag == 1 and bits_per_sample == 16:
        vals = struct.unpack_from(f"<{num_frames * channels}h", data_bytes, 0)
        scale = 1.0 / 32768.0
        for ch in range(channels):
            out[ch] = [v * scale for v in vals[ch::channels]]
    elif fmt_tag == 1 and bits_per_sample == 24:
        scale = 1.0 / 8388608.0
        idx = 0
        for i in range(num_frames):
            for ch in range(channels):
                b0 = data_bytes[idx]
                b1 = data_bytes[idx + 1]
                b2 = data_bytes[idx + 2]
                idx += 3
                val = b0 | (b1 << 8) | (b2 << 16)
                if val & 0x800000:
                    val -= 0x1000000
                out[ch][i] = val * scale
    elif fmt_tag == 1 and bits_per_sample == 32:
        vals = struct.unpack_from(f"<{num_frames * channels}i", data_bytes, 0)
        scale = 1.0 / 2147483648.0
        for ch in range(channels):
            out[ch] = [v * scale for v in vals[ch::channels]]
    else:
        raise ValueError(
            f"Unsupported WAV encoding (fmt={fmt_tag}, bits={bits_per_sample}) in {path}"
        )

    return sample_rate, channels, out


def write_wav_24bit(path: Path, sample_rate: int, channels: List[List[float]]) -> None:
    """Writes 24-bit stereo/mono PCM WAV cleanly."""
    path.parent.mkdir(parents=True, exist_ok=True)
    num_ch = len(channels)
    num_frames = len(channels[0]) if num_ch > 0 else 0
    buf = bytearray(num_frames * num_ch * 3)
    pos = 0
    for i in range(num_frames):
        for ch in range(num_ch):
            s = max(-1.0, min(0.99999988, channels[ch][i]))
            ival = int(round(s * 8388607.0))
            if ival < 0:
                ival += 0x1000000
            buf[pos] = ival & 0xFF
            buf[pos + 1] = (ival >> 8) & 0xFF
            buf[pos + 2] = (ival >> 16) & 0xFF
            pos += 3

    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(num_ch)
        wf.setsampwidth(3)
        wf.setframerate(sample_rate)
        wf.writeframes(bytes(buf))


def to_stereo(channels: List[List[float]]) -> List[List[float]]:
    if len(channels) == 1:
        return [list(channels[0]), list(channels[0])]
    return [list(channels[0]), list(channels[1])]


def rms_and_peak(channels: List[List[float]]) -> Tuple[float, float]:
    sq = 0.0
    peak = 0.0
    count = 0
    for ch in channels:
        for s in ch:
            a = abs(s)
            if a > peak:
                peak = a
            sq += s * s
        count += len(ch)
    rms = math.sqrt(sq / count) if count > 0 else 0.0
    return rms, peak


def loudness_match(
    channels: List[List[float]],
    target_rms_db: float = TARGET_RMS_DBFS,
    peak_ceiling_db: float = PEAK_CEILING_DBFS,
) -> Tuple[List[List[float]], float]:
    """Matches RMS loudness to target_rms_db while respecting peak_ceiling_db."""
    rms, peak = rms_and_peak(channels)
    if rms <= 1e-8 or peak <= 1e-8:
        return channels, 0.0
    target_rms = 10.0 ** (target_rms_db / 20.0)
    peak_ceil = 10.0 ** (peak_ceiling_db / 20.0)
    gain = target_rms / rms
    if peak * gain > peak_ceil:
        gain = peak_ceil / peak
    matched = [[s * gain for s in ch] for ch in channels]
    gain_db = 20.0 * math.log10(max(1e-9, gain))
    return matched, gain_db


def two_sided_binomial_p(wins: int, total_decided: int) -> float:
    """Exact two-sided binomial p-value under H0: p = 0.5."""
    if total_decided <= 0:
        return 1.0
    k = min(wins, total_decided - wins)
    tail = 0.0
    denom = float(2**total_decided)
    for i in range(0, k + 1):
        tail += math.comb(total_decided, i) / denom
    return min(1.0, 2.0 * tail)


def cmd_prepare(args: argparse.Namespace) -> int:
    sluga_dir = Path(args.sluga_dir).resolve()
    ref_dir = Path(args.ref_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    audio_dir = out_dir / "trials"
    audio_dir.mkdir(parents=True, exist_ok=True)

    sluga_files: Dict[str, Path] = {}
    for p in sorted(sluga_dir.rglob("*.wav")):
        rel = p.relative_to(sluga_dir).as_posix()
        if not args.include_orig and p.name.lower() == "orig.wav":
            continue
        sluga_files[rel] = p

    matched_rels: List[str] = []
    for rel in sorted(sluga_files.keys()):
        if (ref_dir / rel).is_file():
            matched_rels.append(rel)

    if not matched_rels:
        print(
            f"[ERROR] No matching WAV files found between:\n"
            f"  Sluga dir: {sluga_dir}\n"
            f"  Ref dir  : {ref_dir}\n"
            f"Ensure reference renders use matching relative paths (e.g. drums/stretch_0.80x.wav).",
            file=sys.stderr,
        )
        return 1

    rng = random.Random(args.seed)
    rng.shuffle(matched_rels)

    answer_key = {
        "sluga_label": "Sluga DAW",
        "reference_label": args.ref_label,
        "target_rms_dbfs": TARGET_RMS_DBFS,
        "seed": args.seed,
        "trials": [],
    }

    sheet_rows = []
    for idx, rel in enumerate(matched_rels, start=1):
        trial_id = f"Trial_{idx:02d}"
        s_sr, _, s_ch = read_wav_float(sluga_files[rel])
        r_sr, _, r_ch = read_wav_float(ref_dir / rel)
        if s_sr != r_sr:
            print(
                f"[WARN] Skipping {rel}: sample rate mismatch (Sluga {s_sr} Hz vs Ref {r_sr} Hz)",
                file=sys.stderr,
            )
            continue

        s_st = to_stereo(s_ch)
        r_st = to_stereo(r_ch)
        common_len = min(len(s_st[0]), len(r_st[0]))
        s_st = [s_st[0][:common_len], s_st[1][:common_len]]
        r_st = [r_st[0][:common_len], r_st[1][:common_len]]

        s_matched, s_gain_db = loudness_match(s_st)
        r_matched, r_gain_db = loudness_match(r_st)

        sluga_is_a = rng.choice([True, False])
        file_a = audio_dir / f"{trial_id}_A.wav"
        file_b = audio_dir / f"{trial_id}_B.wav"

        if sluga_is_a:
            write_wav_24bit(file_a, s_sr, s_matched)
            write_wav_24bit(file_b, r_sr, r_matched)
        else:
            write_wav_24bit(file_a, r_sr, r_matched)
            write_wav_24bit(file_b, s_sr, s_matched)

        parts = rel.split("/")
        material = parts[0] if len(parts) > 1 else "general"
        variant = Path(rel).stem

        answer_key["trials"].append(
            {
                "trial_id": trial_id,
                "relative_path": rel,
                "material": material,
                "variant": variant,
                "A": "sluga" if sluga_is_a else "reference",
                "B": "reference" if sluga_is_a else "sluga",
                "sluga_gain_db": round(s_gain_db, 2),
                "ref_gain_db": round(r_gain_db, 2),
                "sample_rate": s_sr,
                "samples": common_len,
            }
        )
        sheet_rows.append(
            {
                "trial_id": trial_id,
                "file_A": f"trials/{trial_id}_A.wav",
                "file_B": f"trials/{trial_id}_B.wav",
                "preferred_A_B_or_Tie": "",
                "quality_A_1_to_5": "",
                "quality_B_1_to_5": "",
                "notes": "",
            }
        )

    key_path = out_dir / "answer_key.json"
    sheet_path = out_dir / "score_sheet.csv"
    guide_path = out_dir / "README_BLIND_TEST.md"

    key_path.write_text(json.dumps(answer_key, indent=2), encoding="utf-8")
    with sheet_path.open("w", newline="", encoding="utf-8") as cf:
        writer = csv.DictWriter(
            cf,
            fieldnames=[
                "trial_id",
                "file_A",
                "file_B",
                "preferred_A_B_or_Tie",
                "quality_A_1_to_5",
                "quality_B_1_to_5",
                "notes",
            ],
        )
        writer.writeheader()
        writer.writerows(sheet_rows)

    guide_path.write_text(
        f"# Sluga DAW — Slijepi A/B Test ({len(sheet_rows)} parova)\n\n"
        f"- **Ne otvaraj `answer_key.json` prije dovršetka slušanja!**\n"
        f"- Sve datoteke u `trials/` su ujednačene po glasnoći (`{TARGET_RMS_DBFS:.1f} dBFS` RMS) "
        f"i skraćene na identično trajanje kako glasnoća ne bi utjecala na procjenu.\n"
        f"- Za svaki redak u `score_sheet.csv` poslušaj `Trial_XX_A.wav` i `Trial_XX_B.wav`, "
        f"upiši `A`, `B` ili `Tie` u stupac `preferred_A_B_or_Tie`, te po želji ocijeni kvalitetu "
        f"od `1` (jaki artefakti) do `5` (transparentno).\n"
        f"- Kad završiš, pokreni:\n\n"
        f"```bash\npython3 scripts/blind_ab_test.py score --ab-dir \"{out_dir}\"\n```\n",
        encoding="utf-8",
    )

    print(
        f"Prepared {len(sheet_rows)} loudness-matched blind A/B trials in: {out_dir}\n"
        f"  Score sheet : {sheet_path}\n"
        f"  Sealed key  : {key_path} (do not open until scoring!)\n"
        f"  Guide       : {guide_path}"
    )
    return 0


def cmd_score(args: argparse.Namespace) -> int:
    ab_dir = Path(args.ab_dir).resolve()
    key_path = ab_dir / "answer_key.json"
    sheet_path = ab_dir / "score_sheet.csv"

    if not key_path.is_file() or not sheet_path.is_file():
        print(f"[ERROR] Missing answer_key.json or score_sheet.csv in {ab_dir}", file=sys.stderr)
        return 1

    key_data = json.loads(key_path.read_text(encoding="utf-8"))
    trial_map = {t["trial_id"]: t for t in key_data["trials"]}

    sluga_wins = 0
    ref_wins = 0
    ties = 0
    unanswered = 0
    sluga_ratings: List[float] = []
    ref_ratings: List[float] = []
    by_material: Dict[str, Dict[str, int]] = {}

    with sheet_path.open("r", newline="", encoding="utf-8") as cf:
        for row in csv.DictReader(cf):
            tid = row["trial_id"].strip()
            if tid not in trial_map:
                continue
            info = trial_map[tid]
            mat = info["material"]
            by_material.setdefault(mat, {"sluga": 0, "reference": 0, "tie": 0})

            pref = row["preferred_A_B_or_Tie"].strip().upper()
            if pref == "A":
                winner = info["A"]
                if winner == "sluga":
                    sluga_wins += 1
                    by_material[mat]["sluga"] += 1
                else:
                    ref_wins += 1
                    by_material[mat]["reference"] += 1
            elif pref == "B":
                winner = info["B"]
                if winner == "sluga":
                    sluga_wins += 1
                    by_material[mat]["sluga"] += 1
                else:
                    ref_wins += 1
                    by_material[mat]["reference"] += 1
            elif pref in ("TIE", "T", "EQUAL", "="):
                ties += 1
                by_material[mat]["tie"] += 1
            else:
                unanswered += 1

            for col, side in (("quality_A_1_to_5", "A"), ("quality_B_1_to_5", "B")):
                raw_val = row.get(col, "").strip()
                if raw_val:
                    try:
                        score_val = float(raw_val)
                        if info[side] == "sluga":
                            sluga_ratings.append(score_val)
                        else:
                            ref_ratings.append(score_val)
                    except ValueError:
                        pass

    decided = sluga_wins + ref_wins
    p_val = two_sided_binomial_p(sluga_wins, decided)
    ref_label = key_data.get("reference_label", "Reference")

    print("\n=== Sluga DAW Blind A/B Test Results ===")
    print(f"Sluga DAW wins       : {sluga_wins}")
    print(f"{ref_label:20s} : {ref_wins}")
    print(f"Ties                 : {ties}")
    if unanswered:
        print(f"Unanswered           : {unanswered}")
    if decided > 0:
        print(f"Sluga preference     : {100.0 * sluga_wins / decided:.1f}% ({sluga_wins}/{decided} decided, two-sided p = {p_val:.4f})")
    if sluga_ratings and ref_ratings:
        print(
            f"Mean quality (1-5)   : Sluga = {sum(sluga_ratings)/len(sluga_ratings):.2f} | "
            f"{ref_label} = {sum(ref_ratings)/len(ref_ratings):.2f}"
        )

    print("\nBreakdown by material:")
    for mat, counts in sorted(by_material.items()):
        print(
            f"  {mat:10s} -> Sluga: {counts['sluga']:2d} | {ref_label}: {counts['reference']:2d} | Tie: {counts['tie']:2d}"
        )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Sluga DAW Blind A/B Listening Test Harness")
    sub = parser.add_subparsers(dest="command", required=True)

    p_prep = sub.add_parser("prepare", help="Create loudness-matched anonymized A/B WAV pairs")
    p_prep.add_argument("--sluga-dir", required=True, help="Directory with Sluga WAV renders")
    p_prep.add_argument("--ref-dir", required=True, help="Directory with reference DAW WAV renders")
    p_prep.add_argument("--out-dir", required=True, help="Output directory for blind A/B package")
    p_prep.add_argument("--ref-label", default="Reference DAW", help="Label for reference renders in final report")
    p_prep.add_argument("--seed", type=int, default=42, help="Random seed for A/B order")
    p_prep.add_argument("--include-orig", action="store_true", help="Include orig.wav files in blind test")
    p_prep.set_defaults(func=cmd_prepare)

    p_score = sub.add_parser("score", help="Unblind score_sheet.csv and compute statistics")
    p_score.add_argument("--ab-dir", required=True, help="Blind A/B package directory")
    p_score.set_defaults(func=cmd_score)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
