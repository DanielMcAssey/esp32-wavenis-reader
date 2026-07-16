"""FM discriminator + hard symbol slicing - turns baseband GFSK IQ into a bit
stream (REVERSE_ENGINEERING.md B1/B2)."""
from __future__ import annotations

import numpy as np


def fm_discriminate(iq: np.ndarray, fs: float) -> np.ndarray:
    """Instantaneous frequency (Hz) via the standard delay-and-conjugate
    discriminator. Output has one fewer sample than the input."""
    prod = iq[1:] * np.conj(iq[:-1])
    return np.angle(prod) * fs / (2.0 * np.pi)


def estimate_symbol_rate(freq_hz: np.ndarray, fs: float, min_ksps: float = 2.0, max_ksps: float = 40.0) -> float:
    """Estimate the symbol rate from the spectrum of the discriminator's
    zero-crossings (the classic clock-tone approach). Returns the strongest
    spectral peak in [min_ksps, max_ksps] kHz.

    A starting point for B1, not a substitute for eyeballing the spectrum in
    inspectrum/GNU Radio - low SNR or a narrow acquisition window can fool it.
    """
    sign = np.sign(freq_hz - np.mean(freq_hz))
    edges = (np.abs(np.diff(sign)) > 0).astype(np.float64)
    spectrum = np.abs(np.fft.rfft(edges))
    freqs = np.fft.rfftfreq(edges.size, d=1.0 / fs)
    band = (freqs >= min_ksps * 1e3) & (freqs <= max_ksps * 1e3)
    if not np.any(band):
        return float("nan")
    peak_idx = np.argmax(spectrum[band])
    return float(freqs[band][peak_idx])


def slice_bits(freq_hz: np.ndarray, fs: float, symbol_rate_sps: float, invert: bool = False) -> np.ndarray:
    """Hard-slice the discriminator output at one sample per symbol (nearest-
    sample recovery, no PLL) - matches this project's on-device async slicer
    (wavenis_radio.cpp) closely enough for a first pass.

    Thresholds around the stream's own mean rather than absolute zero, since
    a residual carrier/AFC offset (frequency error is Unknown - config.h's
    freqErr tracking exists precisely because this isn't guaranteed to be
    zero) would otherwise bias every slice the same way.
    """
    samples_per_symbol = fs / symbol_rate_sps
    n_symbols = int(freq_hz.size / samples_per_symbol)
    idx = (np.arange(n_symbols) * samples_per_symbol).astype(int)
    centred = freq_hz[idx] - np.mean(freq_hz)
    bits = (centred > 0).astype(np.uint8)
    if invert:
        bits = 1 - bits
    return bits


def bits_to_bytes(bits: np.ndarray, bit_order: str = "msb") -> bytes:
    n_bytes = bits.size // 8
    trimmed = bits[: n_bytes * 8].reshape(n_bytes, 8)
    if bit_order == "lsb":
        trimmed = trimmed[:, ::-1]
    weights = (1 << np.arange(7, -1, -1)).astype(np.uint16)
    values = (trimmed.astype(np.uint16) * weights).sum(axis=1)
    return bytes(values.astype(np.uint8))
