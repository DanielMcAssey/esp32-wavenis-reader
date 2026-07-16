"""B3 - wake-up pattern + sync-word search.

Known (wavenis_868_technical_reference.md §10, §45-46): the long wake-up is
normally ~1.1 s of "a succession of binary symbols", the short wake-up is
50 ms, and a fixed sync word follows before framed data starts. The exact
pattern and sync value are Unknown - this module automates the search rather
than assuming an answer.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, List, Optional

import numpy as np


@dataclass
class WakeupCandidate:
    period_symbols: int
    score: float


def find_repeating_period(bits: np.ndarray, max_period: int = 32) -> List[WakeupCandidate]:
    """Autocorrelate the bit stream against itself at each shift in
    [1, max_period] and rank candidate repeat periods by agreement fraction -
    a wake-up region should show a strong, sustained peak at its true
    symbol-repeat period (e.g. period 2 for `10101010...`)."""
    n = bits.size
    candidates = []
    for period in range(1, min(max_period, n - 1) + 1):
        agree = bits[: n - period] == bits[period:]
        candidates.append(WakeupCandidate(period_symbols=period, score=float(np.mean(agree))))
    candidates.sort(key=lambda c: c.score, reverse=True)
    return candidates


def find_wakeup_end(
    bits: np.ndarray,
    period_symbols: int,
    window: int = 64,
    drop_threshold: float = 0.2,
) -> Optional[int]:
    """Slide a window across the bit stream and report where agreement with
    the candidate repeating period collapses - the likely wake-up -> sync/
    data boundary. Returns a bit index, or None if no clear drop is found."""
    n = bits.size
    if period_symbols >= n:
        return None
    agree = (bits[: n - period_symbols] == bits[period_symbols:]).astype(np.float64)
    if agree.size < window:
        return None

    kernel = np.ones(window) / window
    smoothed = np.convolve(agree, kernel, mode="valid")
    baseline = np.median(smoothed[: max(1, smoothed.size // 4)])
    below = smoothed < (baseline - drop_threshold)
    if not np.any(below):
        return None
    drop_idx = int(np.argmax(below))
    return drop_idx + window // 2


def _popcount(x: int) -> int:
    return bin(x).count("1")


def search_sync_word(
    bits: np.ndarray,
    candidate_lengths=(16, 24, 32),
    max_hamming: int = 2,
    top_k: int = 50,
) -> Dict[int, dict]:
    """Find the most-repeated length-N bit pattern in `bits` for each
    candidate length, clustering near-duplicates within max_hamming bits of
    each other (since noise will flip the occasional bit even on a truly
    fixed sync word).

    Call this on the post-wake-up region of several *different* captures and
    compare results - a repeatable sync word should show up as an
    outlier-frequent near-exact match across captures, which one capture
    alone cannot confirm (it could just be coincidental payload bits).
    """
    results: Dict[int, dict] = {}
    n = bits.size
    for length in candidate_lengths:
        if length >= n:
            continue
        weights = (1 << np.arange(length - 1, -1, -1)).astype(np.uint64)
        counts: Dict[int, int] = {}
        for start in range(n - length + 1):
            window = bits[start : start + length].astype(np.uint64)
            key = int(np.dot(window, weights))
            counts[key] = counts.get(key, 0) + 1

        frequent = sorted(counts.items(), key=lambda kv: kv[1], reverse=True)[:top_k]
        clustered: Dict[int, int] = {}
        used = set()
        for key, count in frequent:
            if key in used:
                continue
            total = count
            used.add(key)
            for other_key, other_count in frequent:
                if other_key in used:
                    continue
                if _popcount(key ^ other_key) <= max_hamming:
                    total += other_count
                    used.add(other_key)
            clustered[key] = total

        if clustered:
            best_key, best_count = max(clustered.items(), key=lambda kv: kv[1])
            results[length] = {"pattern": format(best_key, f"0{length}b"), "count": best_count}
    return results
