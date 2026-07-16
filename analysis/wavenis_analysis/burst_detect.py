"""Envelope-based burst detector - the offline analogue of wavenis_radio.cpp's
on-device RSSI-threshold detection (WAVENIS_BURST_MARGIN_DB in config.h), run
here against recorded IQ instead of live RSSI reads."""
from __future__ import annotations

from dataclasses import dataclass
from typing import List

import numpy as np


@dataclass
class Burst:
    start_sample: int
    end_sample: int
    start_s: float
    end_s: float
    duration_s: float
    peak_db: float


def power_envelope_db(iq: np.ndarray, avg_window: int = 32) -> np.ndarray:
    power = np.abs(iq).astype(np.float64) ** 2
    if avg_window > 1:
        kernel = np.ones(avg_window) / avg_window
        power = np.convolve(power, kernel, mode="same")
    return 10.0 * np.log10(np.maximum(power, 1e-12))


def detect_bursts(
    iq: np.ndarray,
    fs: float,
    margin_db: float = 8.0,
    avg_window: int = 32,
    min_duration_s: float = 0.005,
    hold_s: float = 0.02,
) -> List[Burst]:
    """Threshold the power envelope above its own noise floor (median), merge
    gaps shorter than hold_s so a brief envelope dip inside one burst doesn't
    split it, then drop anything shorter than min_duration_s.

    margin_db mirrors WAVENIS_BURST_MARGIN_DB (config.h) so the on-device and
    offline detectors default to the same threshold.
    """
    env_db = power_envelope_db(iq, avg_window)
    noise_floor_db = np.median(env_db)
    above = env_db > (noise_floor_db + margin_db)

    padded = np.concatenate(([False], above, [False]))
    edges = np.diff(padded.astype(np.int8))
    starts = np.flatnonzero(edges == 1)
    ends = np.flatnonzero(edges == -1)

    hold_samples = max(1, int(hold_s * fs))
    merged_starts: List[int] = []
    merged_ends: List[int] = []
    for s, e in zip(starts, ends):
        if merged_ends and s - merged_ends[-1] <= hold_samples:
            merged_ends[-1] = e
        else:
            merged_starts.append(s)
            merged_ends.append(e)

    min_samples = max(1, int(min_duration_s * fs))
    bursts: List[Burst] = []
    for s, e in zip(merged_starts, merged_ends):
        if e - s < min_samples:
            continue
        bursts.append(
            Burst(
                start_sample=int(s),
                end_sample=int(e),
                start_s=s / fs,
                end_s=e / fs,
                duration_s=(e - s) / fs,
                peak_db=float(np.max(env_db[s:e])),
            )
        )
    return bursts
