"""wavinfo.py: how much of a recording made by QEMU's wav audio backend
is sound.  quaketest.py and q3test.py attach an AC'97 card whose output
goes to a WAV file and use this to check that the game was heard.

SPDX-License-Identifier: MIT
"""
import array
import math
import os
import struct
import wave


def card(path):
    """QEMU options for an AC'97 card that records to path."""
    return ["-audiodev", "wav,id=snd0,path=" + path, "-device", "AC97,audiodev=snd0"]


def loudness(path, window=0.01):
    """(seconds recorded, seconds of sound, loudest window's RMS) for a
    16-bit WAV; a window counts as sound when its RMS is above 1% of
    full scale.  (0, 0, 0) if there is no recording."""
    if not os.path.exists(path) or os.path.getsize(path) <= 44:
        return 0.0, 0.0, 0.0
    try:
        with wave.open(path, "rb") as w:
            if w.getsampwidth() != 2:
                return 0.0, 0.0, 0.0
            rate, ch = w.getframerate(), w.getnchannels()
            data = array.array("h", w.readframes(w.getnframes()))
    except (wave.Error, EOFError):
        # QEMU writes the sizes into the header when it closes the file; a
        # QEMU that was killed leaves them 0.  Its header is always 44 bytes.
        with open(path, "rb") as f:
            raw = f.read()
        ch, rate, bits = struct.unpack_from("<HIxxxxxxH", raw, 22)
        if raw[:4] != b"RIFF" or bits != 16 or not ch or not rate:
            return 0.0, 0.0, 0.0
        body = raw[44:]
        data = array.array("h", body[:len(body) // 2 * 2])
    n = max(1, int(rate * window)) * ch
    whole = len(data) // n
    try:
        import numpy
        x = numpy.frombuffer(data, dtype=numpy.int16)[:whole * n].astype(numpy.float64)
        rms = list(numpy.sqrt((x.reshape(whole, n) ** 2).mean(axis=1)) / 32768) if whole else []
    except ImportError:  # slower, same answer
        rms = [math.sqrt(sum(v * v for v in data[i * n:(i + 1) * n]) / n) / 32768 for i in range(whole)]
    loud = sum(1 for r in rms if r > 0.01)
    return len(data) / ch / rate, loud * window, max(rms, default=0.0)
