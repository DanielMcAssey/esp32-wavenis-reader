"""Offline IQ analysis tools for the Wavenis 868 discovery project.

Companion to the on-device firmware (see ../../REVERSE_ENGINEERING.md Phase B).
Nothing here talks to the ESP32 or CC1101 - it operates on recorded IQ
captures (rtl_433 `.cu8` files or equivalent) to attack Blockers 1-3 in
wavenis_868_technical_reference.md §65 (hop timing, wake-up/sync, GFSK
parameters) faster than eyeballing captures by hand.
"""
