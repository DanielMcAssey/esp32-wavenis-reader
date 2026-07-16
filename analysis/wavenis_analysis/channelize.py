"""Split a single wideband capture spanning the 15-channel Wavenis grid into
per-channel narrowband streams.

A stock RTL-SDR's ~2 MHz usable bandwidth covers the whole candidate
867.569-868.969 MHz span in one capture (REVERSE_ENGINEERING.md SS SDR
quick-start: rtl_433), so one long recording is enough to analyse hop timing
across all 15 channels without needing 15 separate captures.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import List, Sequence

import numpy as np
from scipy.signal import firwin, resample_poly

# Mirrors include/config.h WAVENIS_SCAN_F*/STEP - candidate channel table,
# Secondary-claim confidence (wavenis_868_technical_reference.md §42/§65).
CHANNEL_FSTART_HZ = 867_569_000.0
CHANNEL_STEP_HZ = 100_000.0
N_CHANNELS = 15
CHANNEL_FREQS_HZ = [CHANNEL_FSTART_HZ + i * CHANNEL_STEP_HZ for i in range(N_CHANNELS)]


@dataclass
class Channel:
    index: int
    freq_hz: float
    iq: np.ndarray
    fs: float


def channelize(
    iq: np.ndarray,
    fs: float,
    center_freq_hz: float,
    channel_freqs_hz: Sequence[float] = CHANNEL_FREQS_HZ,
    channel_bw_hz: float = 90_000.0,
    decim: int = 8,
) -> List[Channel]:
    """Mix each candidate channel to baseband and decimate.

    channel_bw_hz has two competing constraints: it must stay under the
    100 kHz channel spacing (CHANNEL_STEP_HZ) or neighbouring channels bleed
    into each other post-filter, but it should still comfortably exceed the
    ~50 kHz occupied-bandwidth secondary claim (reference §40) so real burst
    content isn't clipped. The default sits between the two; check
    phy_measure.measure_burst() output for clipping before widening it, and
    don't narrow it further from a guess.
    """
    n = iq.size
    t = np.arange(n) / fs
    taps = firwin(127, channel_bw_hz / 2.0, fs=fs)

    channels: List[Channel] = []
    for idx, freq_hz in enumerate(channel_freqs_hz):
        shift = np.exp(-2j * np.pi * (freq_hz - center_freq_hz) * t).astype(np.complex64)
        mixed = iq * shift
        filtered = np.convolve(mixed, taps, mode="same")
        decimated = resample_poly(filtered, 1, decim).astype(np.complex64)
        channels.append(Channel(index=idx, freq_hz=freq_hz, iq=decimated, fs=fs / decim))

    return channels
