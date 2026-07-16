"""Load/save raw 8-bit unsigned interleaved I/Q captures (rtl_433 `.cu8`
format - see REVERSE_ENGINEERING.md SS SDR quick-start: rtl_433)."""
from __future__ import annotations

import re
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import Optional

import numpy as np

# rtl_433 `-S all` names files like `g20260716_153000-f868300000.cu8`.
_FILENAME_RE = re.compile(r"g(?P<date>\d{8})_(?P<time>\d{6})-f(?P<freq_hz>\d+)")


@dataclass
class CaptureMeta:
    path: Path
    center_freq_hz: Optional[float]
    start_time: Optional[datetime]


def parse_rtl433_filename(path) -> CaptureMeta:
    """Best-effort parse of an rtl_433 `-S all` filename. Fields are None if
    the name doesn't match the expected pattern - callers should fall back to
    an explicit frequency/start-time in that case rather than assume."""
    path = Path(path)
    m = _FILENAME_RE.search(path.name)
    if not m:
        return CaptureMeta(path=path, center_freq_hz=None, start_time=None)
    start_time = datetime.strptime(m.group("date") + m.group("time"), "%Y%m%d%H%M%S")
    return CaptureMeta(path=path, center_freq_hz=float(m.group("freq_hz")), start_time=start_time)


def load_cu8(path) -> np.ndarray:
    """Load a raw 8-bit unsigned interleaved I/Q file into complex64 samples
    in [-1, 1)."""
    raw = np.fromfile(path, dtype=np.uint8)
    if raw.size % 2:
        raw = raw[:-1]
    i = (raw[0::2].astype(np.float32) - 127.5) / 127.5
    q = (raw[1::2].astype(np.float32) - 127.5) / 127.5
    return (i + 1j * q).astype(np.complex64)


def save_cu8(path, iq: np.ndarray) -> None:
    """Inverse of load_cu8 - used by synth.py to write fixtures that other
    tools (rtl_433, inspectrum, GNU Radio) can also read."""
    i = np.clip(np.round(iq.real * 127.5 + 127.5), 0, 255).astype(np.uint8)
    q = np.clip(np.round(iq.imag * 127.5 + 127.5), 0, 255).astype(np.uint8)
    interleaved = np.empty(i.size + q.size, dtype=np.uint8)
    interleaved[0::2] = i
    interleaved[1::2] = q
    interleaved.tofile(path)
