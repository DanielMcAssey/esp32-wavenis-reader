"""Synthetic GFSK+FHSS burst generator, used only to sanity-check the rest of
this package before real captures exist.

This is NOT a model of the real Wavenis signal - every parameter here is our
own config.h hypothesis (9.6 ksym/s, ~15 kHz deviation, a repeating `10`
wake-up, an arbitrary sync word), not a measurement. Passing the tests in
../tests against this generator proves the *pipeline* works, not that it will
decode a real meter.
"""
from __future__ import annotations

from typing import Sequence, Tuple

import numpy as np

from .channelize import CHANNEL_FREQS_HZ


def gfsk_modulate(bits: np.ndarray, fs: float, symbol_rate_sps: float, deviation_hz: float) -> np.ndarray:
    samples_per_symbol = int(round(fs / symbol_rate_sps))
    symbols = np.repeat(bits.astype(np.float64) * 2 - 1, samples_per_symbol)

    # One-pole smoothing as a cheap stand-in for a real Gaussian pulse filter
    # (BT product is Unknown anyway - reference §44).
    alpha = 0.3
    smoothed = np.empty_like(symbols)
    acc = 0.0
    for i, s in enumerate(symbols):
        acc = alpha * s + (1 - alpha) * acc
        smoothed[i] = acc

    phase = 2 * np.pi * deviation_hz * np.cumsum(smoothed) / fs
    return np.exp(1j * phase).astype(np.complex64)


def make_wakeup_bits(n_symbols: int) -> np.ndarray:
    return np.tile([1, 0], n_symbols // 2 + 1)[:n_symbols].astype(np.uint8)


def synthesize_capture(
    fs: float = 2_400_000.0,
    center_freq_hz: float = None,
    channel_freqs_hz: Sequence[float] = CHANNEL_FREQS_HZ,
    active_channel_idx: int = 3,
    symbol_rate_sps: float = 9_600.0,
    deviation_hz: float = 15_000.0,
    wakeup_ms: float = 100.0,
    sync: np.ndarray = None,
    payload_bytes: bytes = b"WAVENIS!",
    burst_start_s: float = 0.05,
    silence_s: float = 0.2,
    noise_std: float = 0.02,
    rng_seed: int = 0,
) -> Tuple[np.ndarray, dict]:
    """Build one synthetic burst (wake-up + sync + payload) on
    channel_freqs_hz[active_channel_idx], embedded in noise, long enough that
    burst_detect/fm_demod/wakeup_sync can be exercised end to end.

    Returns (iq, ground_truth) where ground_truth records what was actually
    embedded, so tests can assert the pipeline recovered it.
    """
    if center_freq_hz is None:
        center_freq_hz = channel_freqs_hz[len(channel_freqs_hz) // 2]
    if sync is None:
        sync = np.array([1, 1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0], dtype=np.uint8)

    rng = np.random.default_rng(rng_seed)

    n_wakeup_symbols = int(wakeup_ms * 1e-3 * symbol_rate_sps)
    wakeup_bits = make_wakeup_bits(n_wakeup_symbols)
    payload_bits = np.unpackbits(np.frombuffer(payload_bytes, dtype=np.uint8))
    frame_bits = np.concatenate([sync, payload_bits]).astype(np.uint8)
    all_bits = np.concatenate([wakeup_bits, frame_bits])

    burst_iq = gfsk_modulate(all_bits, fs, symbol_rate_sps, deviation_hz)

    lead_samples = int(burst_start_s * fs)
    tail_samples = int(silence_s * fs)
    total_len = lead_samples + burst_iq.size + tail_samples
    iq = (
        rng.normal(scale=noise_std, size=total_len) + 1j * rng.normal(scale=noise_std, size=total_len)
    ).astype(np.complex64)

    freq_offset = channel_freqs_hz[active_channel_idx] - center_freq_hz
    t = np.arange(burst_iq.size) / fs
    shifted = burst_iq * np.exp(2j * np.pi * freq_offset * t).astype(np.complex64)
    iq[lead_samples : lead_samples + shifted.size] += shifted

    ground_truth = {
        "active_channel_idx": active_channel_idx,
        "start_idx": lead_samples,
        "n_samples": shifted.size,
        "wakeup_bits": wakeup_bits,
        "sync": sync,
        "payload_bytes": payload_bytes,
        "symbol_rate_sps": symbol_rate_sps,
        "deviation_hz": deviation_hz,
    }
    return iq, ground_truth
