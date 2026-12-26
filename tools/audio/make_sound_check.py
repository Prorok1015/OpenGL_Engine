#!/usr/bin/env python3
"""The sounds of projects/sandbox/res/levels/sound_check.desc (#1974): blip.wav, and tune.ogg encoded by ffmpeg (libvorbis).

    make_sound_check.py [folder]     default: projects/sandbox/res/sounds
"""
import math
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

BLIP_RATE = 24000
TUNE_RATE = 48000
TUNE_SECONDS = 8
CHORDS = [(220, 261.63, 329.63), (174.61, 220, 261.63), (130.81, 196, 329.63), (196, 246.94, 293.66)]


def save(path, rate, samples):
    with wave.open(str(path), 'wb') as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(rate)
        out.writeframes(b''.join(struct.pack('<h', round(32767 * max(-1, min(1, x)))) for x in samples))


def tone(pitch, t):
    return sum(part * math.sin(2 * math.pi * pitch * k * t) for k, part in ((1, 1), (2, .35), (3, .12))) / 1.47


def note(pitch, t, decay):
    return tone(pitch, t) * min(1, t / .005) * math.exp(-t / decay)


def blip():
    return [.6 * note(1046.5, i / BLIP_RATE, .05) * min(1, (1 - i / BLIP_RATE) / .01) for i in range(BLIP_RATE)]


def tune():
    out = [0.0] * (TUNE_RATE * TUNE_SECONDS)
    for bar, chord in enumerate(CHORDS):
        for n in range(8):
            start = int((bar * 2 + n * .25) * TUNE_RATE)
            pitch = chord[(0, 1, 2, 1)[n % 4]] * (2 if n >= 4 else 1)
            for i in range(int(TUNE_RATE * 2.5)):
                # Past the end it goes on at the start, so the loop has no seam.
                out[(start + i) % len(out)] += .2 * note(pitch, i / TUNE_RATE, .5)
    peak = max(map(abs, out))
    return [x * .5 / peak for x in out]


def main():
    default = Path(__file__).resolve().parents[2] / 'projects/sandbox/res/sounds'
    folder = Path(sys.argv[1]) if len(sys.argv) > 1 else default
    save(folder / 'blip.wav', BLIP_RATE, blip())
    with tempfile.TemporaryDirectory() as scratch:
        plain = Path(scratch) / 'tune.wav'
        save(plain, TUNE_RATE, tune())
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(plain), '-map_metadata', '-1', '-bitexact', '-c:a', 'libvorbis',
                        '-q:a', '3', str(folder / 'tune.ogg')], check=True)


if __name__ == '__main__':
    main()
