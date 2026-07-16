"""Cross-channel burst-timeline correlation - the offline route to closing
Blocker 1's remaining unknown: hop order + dwell timing (channel
*frequencies* already have a bench-observed candidate, see
wavenis_868_technical_reference.md §42/§65).

Works best on one channelize.channelize() output (sample-exact alignment,
since it's all one recording - the "one long wideband capture" case in
REVERSE_ENGINEERING.md SS SDR quick-start). It also accepts independent
per-channel captures if you convert each file's burst offsets to a shared
absolute timebase first (e.g. using iq_io.parse_rtl433_filename's start_time)
- alignment is then only as good as each file's timestamp.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, List, Tuple

import numpy as np

from .burst_detect import Burst


@dataclass
class TimedBurst:
    channel_index: int
    freq_hz: float
    abs_start_s: float
    abs_end_s: float
    duration_s: float
    peak_db: float


def build_timeline(channel_bursts: Dict[int, Tuple[float, List[Burst]]]) -> List[TimedBurst]:
    """channel_bursts: {channel_index: (freq_hz, [Burst, ...])}, where each
    Burst's start_s/end_s are already relative to a shared time origin."""
    timeline: List[TimedBurst] = []
    for idx, (freq_hz, bursts) in channel_bursts.items():
        for b in bursts:
            timeline.append(
                TimedBurst(
                    channel_index=idx,
                    freq_hz=freq_hz,
                    abs_start_s=b.start_s,
                    abs_end_s=b.end_s,
                    duration_s=b.duration_s,
                    peak_db=b.peak_db,
                )
            )
    timeline.sort(key=lambda tb: tb.abs_start_s)
    return timeline


def infer_hop_order(timeline: List[TimedBurst], dedup_s: float = 0.05) -> List[int]:
    """Chronological sequence of channel indices, collapsing detections that
    start within dedup_s of each other (spectral leakage from one real burst
    can trip the detector on adjacent channelised streams too)."""
    order: List[int] = []
    last_t = None
    for tb in timeline:
        if last_t is not None and tb.abs_start_s - last_t <= dedup_s:
            continue
        order.append(tb.channel_index)
        last_t = tb.abs_start_s
    return order


def dwell_time_stats(timeline: List[TimedBurst]) -> dict:
    """Gaps between the start of consecutive (deduped) detections - the
    working estimate for hop dwell time until a real hop-order model exists."""
    starts = sorted({tb.abs_start_s for tb in timeline})
    if len(starts) < 2:
        return {"n": 0}
    gaps = np.diff(starts)
    return {
        "n": int(gaps.size),
        "median_s": float(np.median(gaps)),
        "mean_s": float(np.mean(gaps)),
        "std_s": float(np.std(gaps)),
        "min_s": float(np.min(gaps)),
        "max_s": float(np.max(gaps)),
    }
