"""End-to-end self-test using synth.py.

No real .cu8 captures exist yet, so this is what verifies the pipeline
actually works rather than just importing cleanly. Run with:
    python -m pytest analysis/tests -q
"""
from wavenis_analysis.burst_detect import detect_bursts
from wavenis_analysis.channelize import CHANNEL_FREQS_HZ, channelize
from wavenis_analysis.fm_demod import fm_discriminate, slice_bits
from wavenis_analysis.hop_timing import build_timeline, infer_hop_order
from wavenis_analysis.synth import synthesize_capture
from wavenis_analysis.wakeup_sync import find_repeating_period

FS = 2_400_000.0


def _channelize_synthetic():
    iq, truth = synthesize_capture(fs=FS)
    channels = channelize(iq, FS, center_freq_hz=CHANNEL_FREQS_HZ[7], channel_freqs_hz=CHANNEL_FREQS_HZ)
    return channels, truth


def test_burst_detect_finds_synthetic_burst():
    channels, truth = _channelize_synthetic()
    active = channels[truth["active_channel_idx"]]
    bursts = detect_bursts(active.iq, active.fs, margin_db=6.0)

    assert len(bursts) >= 1
    expected_start_s = truth["start_idx"] / FS
    assert any(abs(b.start_s - expected_start_s) < 0.02 for b in bursts)


def test_hop_order_reports_active_channel():
    channels, truth = _channelize_synthetic()

    channel_bursts = {}
    for ch in channels:
        bursts = detect_bursts(ch.iq, ch.fs, margin_db=6.0)
        if bursts:
            channel_bursts[ch.index] = (ch.freq_hz, bursts)

    timeline = build_timeline(channel_bursts)
    order = infer_hop_order(timeline)

    assert truth["active_channel_idx"] in order


def test_wakeup_period_detected():
    channels, truth = _channelize_synthetic()
    active = channels[truth["active_channel_idx"]]
    bursts = detect_bursts(active.iq, active.fs, margin_db=6.0)
    assert bursts

    b = bursts[0]
    burst_iq = active.iq[b.start_sample : b.end_sample]
    freq_hz = fm_discriminate(burst_iq, active.fs)
    bits = slice_bits(freq_hz, active.fs, truth["symbol_rate_sps"])

    candidates = find_repeating_period(bits[:40], max_period=8)
    assert candidates[0].period_symbols == 2
