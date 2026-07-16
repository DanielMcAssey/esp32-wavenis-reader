"""B1 - measure real GFSK parameters (deviation, symbol rate, occupied
bandwidth) from a captured burst, to replace the config.h hypotheses
(WAVENIS_DEVIATION_KHZ / WAVENIS_DATARATE_KSPS / WAVENIS_RXBW_KHZ) with
measured values once real captures exist."""
from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from .fm_demod import estimate_symbol_rate, fm_discriminate


@dataclass
class PhyMeasurement:
    deviation_hz: float
    symbol_rate_sps: float
    occupied_bw_hz: float
    carrier_offset_hz: float


def occupied_bandwidth_hz(iq: np.ndarray, fs: float, power_fraction: float = 0.99) -> float:
    """Bandwidth containing power_fraction of total energy, expanded outward
    from the spectral peak - a simple stand-in for a proper 99%-power OBW
    measurement."""
    spectrum = np.abs(np.fft.fftshift(np.fft.fft(iq))) ** 2
    freqs = np.fft.fftshift(np.fft.fftfreq(iq.size, d=1.0 / fs))
    total = np.sum(spectrum)
    if total <= 0:
        return float("nan")

    peak_idx = int(np.argmax(spectrum))
    target = power_fraction * total
    lo = hi = peak_idx
    enclosed = spectrum[peak_idx]
    while enclosed < target and (lo > 0 or hi < spectrum.size - 1):
        step_lo = spectrum[lo - 1] if lo > 0 else -1.0
        step_hi = spectrum[hi + 1] if hi < spectrum.size - 1 else -1.0
        if step_hi >= step_lo:
            hi += 1
            enclosed += step_hi
        else:
            lo -= 1
            enclosed += step_lo
    return float(freqs[hi] - freqs[lo])


def measure_burst(iq: np.ndarray, fs: float) -> PhyMeasurement:
    freq_hz = fm_discriminate(iq, fs)
    carrier_offset_hz = float(np.mean(freq_hz))
    centred = freq_hz - carrier_offset_hz
    # Robust stand-in for "the two dominant tones' half-separation": mean
    # absolute discriminator deviation around its own mean.
    deviation_hz = float(np.mean(np.abs(centred)))
    symbol_rate_sps = estimate_symbol_rate(freq_hz, fs)
    obw_hz = occupied_bandwidth_hz(iq, fs)
    return PhyMeasurement(
        deviation_hz=deviation_hz,
        symbol_rate_sps=symbol_rate_sps,
        occupied_bw_hz=obw_hz,
        carrier_offset_hz=carrier_offset_hz,
    )
