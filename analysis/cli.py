#!/usr/bin/env python3
"""Command-line entry points tying the wavenis_analysis modules together.

Run from analysis/ once requirements.txt is installed, e.g.:
    python -m venv .venv
    .venv/Scripts/pip install -r requirements.txt
    .venv/Scripts/python cli.py hopmap capture.cu8 --fs 2400000 --center-freq-hz 868269000
"""
from __future__ import annotations

import argparse
import sys

from wavenis_analysis.burst_detect import detect_bursts
from wavenis_analysis.channelize import channelize
from wavenis_analysis.fm_demod import bits_to_bytes, fm_discriminate, slice_bits
from wavenis_analysis.hop_timing import build_timeline, dwell_time_stats, infer_hop_order
from wavenis_analysis.iq_io import load_cu8
from wavenis_analysis.phy_measure import measure_burst
from wavenis_analysis.wakeup_sync import find_repeating_period, find_wakeup_end, search_sync_word


def cmd_hopmap(args):
    iq = load_cu8(args.file)
    channels = channelize(iq, args.fs, args.center_freq_hz, channel_bw_hz=args.channel_bw_hz)

    channel_bursts = {}
    for ch in channels:
        bursts = detect_bursts(ch.iq, ch.fs, margin_db=args.margin_db)
        if bursts:
            channel_bursts[ch.index] = (ch.freq_hz, bursts)
        print(f"ch{ch.index:2d} {ch.freq_hz / 1e6:9.4f} MHz  {len(bursts)} burst(s)")

    timeline = build_timeline(channel_bursts)
    order = infer_hop_order(timeline)
    stats = dwell_time_stats(timeline)

    print()
    print(f"{len(timeline)} total detections across {len(channel_bursts)} channels")
    print(f"chronological channel order: {order}")
    print(f"dwell/gap stats (s): {stats}")


def cmd_measure(args):
    iq = load_cu8(args.file)
    m = measure_burst(iq, args.fs)
    print(f"carrier offset:  {m.carrier_offset_hz / 1e3:+.3f} kHz")
    print(f"deviation:       {m.deviation_hz / 1e3:.3f} kHz")
    print(f"symbol rate:     {m.symbol_rate_sps / 1e3:.3f} ksym/s")
    print(f"occupied BW:     {m.occupied_bw_hz / 1e3:.3f} kHz")


def cmd_wakeup(args):
    iq = load_cu8(args.file)
    freq_hz = fm_discriminate(iq, args.fs)
    bits = slice_bits(freq_hz, args.fs, args.symbol_rate_sps, invert=args.invert)

    candidates = find_repeating_period(bits, max_period=args.max_period)
    print("top candidate wake-up periods (symbols, agreement fraction):")
    for c in candidates[:5]:
        print(f"  period={c.period_symbols:3d}  score={c.score:.4f}")

    best = candidates[0]
    end_idx = find_wakeup_end(bits, best.period_symbols)
    if end_idx is None:
        print("no clear wake-up -> data transition found")
        return
    print(f"candidate wake-up end at bit {end_idx}")

    post = bits[end_idx:]
    sync_hits = search_sync_word(post, candidate_lengths=tuple(args.sync_lengths))
    print("candidate sync words (post-wake-up region):")
    for length, hit in sync_hits.items():
        print(f"  len={length:3d}  pattern={hit['pattern']}  count={hit['count']}")


def cmd_demod(args):
    iq = load_cu8(args.file)
    freq_hz = fm_discriminate(iq, args.fs)
    bits = slice_bits(freq_hz, args.fs, args.symbol_rate_sps, invert=args.invert)
    data = bits_to_bytes(bits, bit_order=args.bit_order)
    if args.out:
        with open(args.out, "wb") as f:
            f.write(data)
        print(f"wrote {len(data)} bytes to {args.out}")
    else:
        print(data.hex())


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("hopmap", help="channelize a wideband capture and infer FHSS hop order/timing (Blocker 1)")
    p.add_argument("file", help=".cu8 wideband capture spanning the 15-channel grid")
    p.add_argument("--fs", type=float, required=True, help="sample rate of the capture, Hz")
    p.add_argument("--center-freq-hz", type=float, required=True, dest="center_freq_hz")
    p.add_argument("--channel-bw-hz", type=float, default=90_000.0, dest="channel_bw_hz")
    p.add_argument("--margin-db", type=float, default=8.0, dest="margin_db")
    p.set_defaults(func=cmd_hopmap)

    p = sub.add_parser("measure", help="measure deviation/symbol-rate/occupied-BW from a single-burst capture (B1)")
    p.add_argument("file", help=".cu8 capture containing one burst, already tuned to its channel")
    p.add_argument("--fs", type=float, required=True)
    p.set_defaults(func=cmd_measure)

    p = sub.add_parser("wakeup", help="find the wake-up repeat period, its end, and candidate sync words (B3)")
    p.add_argument("file", help=".cu8 capture containing one long-wake-up burst")
    p.add_argument("--fs", type=float, required=True)
    p.add_argument("--symbol-rate-sps", type=float, default=9_600.0, dest="symbol_rate_sps")
    p.add_argument("--invert", action="store_true")
    p.add_argument("--max-period", type=int, default=32, dest="max_period")
    p.add_argument("--sync-lengths", type=int, nargs="+", default=[16, 24, 32], dest="sync_lengths")
    p.set_defaults(func=cmd_wakeup)

    p = sub.add_parser("demod", help="FM-discriminate + hard-slice a capture to raw bytes (B2)")
    p.add_argument("file", help=".cu8 capture")
    p.add_argument("--fs", type=float, required=True)
    p.add_argument("--symbol-rate-sps", type=float, default=9_600.0, dest="symbol_rate_sps")
    p.add_argument("--invert", action="store_true")
    p.add_argument("--bit-order", choices=["msb", "lsb"], default="msb", dest="bit_order")
    p.add_argument("--out", help="write raw bytes here instead of printing hex")
    p.set_defaults(func=cmd_demod)

    return parser


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    args.func(args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
