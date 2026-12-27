#!/usr/bin/env python3
"""The sounds of projects/sandbox (levels sound_check.desc, #1974, and sound_desk.desc, #1977): blip.wav, and tune.ogg and
march.ogg encoded by ffmpeg (libvorbis).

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
MARCH_CHORDS = [(146.83, 220, 293.66), (164.81, 246.94, 329.63), (130.81, 196, 261.63), (146.83, 220, 293.66)]
MARCH_STEPS = (0, 0, 2, 0, 1, 1, 2, 1)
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


def march():
    out = [0.0] * (TUNE_RATE * TUNE_SECONDS)
    for bar, chord in enumerate(MARCH_CHORDS):
        for n, step in enumerate(MARCH_STEPS):
            start = int((bar * 2 + n * .25) * TUNE_RATE)
            for i in range(int(TUNE_RATE * .6)):
                out[(start + i) % len(out)] += (.3 if n % 4 == 0 else .18) * note(chord[step] / 2, i / TUNE_RATE, .12)
    peak = max(map(abs, out))
    return [x * .5 / peak for x in out]


def save_ogg(path, samples):
    with tempfile.TemporaryDirectory() as scratch:
        plain = Path(scratch) / 'plain.wav'
        save(plain, TUNE_RATE, samples)
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(plain), '-map_metadata', '-1', '-bitexact', '-c:a', 'libvorbis',
                        '-q:a', '3', str(path)], check=True)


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
    save_ogg(folder / 'tune.ogg', tune())
    save_ogg(folder / 'march.ogg', march())


if __name__ == '__main__':
    main()
