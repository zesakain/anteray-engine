#!/usr/bin/env python3
"""Deterministic generator for original WAV assets in projects/AudioTest/Assets/Audio."""

import math
import os
import struct
import wave


def write_wav_pcm16(path: str, sample_rate: int, channels: int, samples: list[float]) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        frames = bytearray()
        for s in samples:
            clamped = max(-1.0, min(1.0, s))
            frames.extend(struct.pack("<h", int(clamped * 32767.0)))
        wf.writeframes(bytes(frames))


def gen_click_48k_mono(path: str) -> None:
    sr = 48000
    n = int(sr * 0.15)
    samples = []
    for i in range(n):
        t = i / sr
        env = math.exp(-t * 35.0)
        val = env * (0.6 * math.sin(2.0 * math.pi * 1200.0 * t) +
                     0.4 * math.sin(2.0 * math.pi * 2400.0 * t))
        samples.append(val * 0.7)
    write_wav_pcm16(path, sr, 1, samples)


def gen_explosion_44k_mono(path: str) -> None:
    sr = 44100
    n = int(sr * 0.6)
    samples = []
    # Deterministic LCG for noise without random module global state
    seed = 0x12345678
    lp = 0.0
    for i in range(n):
        t = i / sr
        seed = (1664525 * seed + 1013904223) & 0xFFFFFFFF
        noise = ((seed >> 16) / 32768.0) - 1.0
        lp = lp * 0.85 + noise * 0.15
        sub = math.sin(2.0 * math.pi * (80.0 - 45.0 * (t / 0.6)) * t)
        env = math.exp(-t * 6.0)
        samples.append(env * (0.65 * lp + 0.35 * sub) * 0.85)
    write_wav_pcm16(path, sr, 1, samples)


def gen_theme_48k_stereo(path: str) -> None:
    sr = 48000
    dur = 6.0
    n = int(sr * dur)
    chords = [
        (261.63, 329.63, 392.00),  # C major
        (220.00, 261.63, 329.63),  # A minor
        (174.61, 220.00, 261.63),  # F major
        (196.00, 246.94, 293.66),  # G major
    ]
    samples = []
    for i in range(n):
        t = i / sr
        chord_idx = min(3, int(t / 1.5))
        f1, f2, f3 = chords[chord_idx]
        local_t = t - chord_idx * 1.5
        env = min(1.0, local_t / 0.05) * min(1.0, (1.5 - local_t) / 0.08)
        left = env * (0.35 * math.sin(2.0 * math.pi * f1 * t) +
                      0.25 * math.sin(2.0 * math.pi * f2 * t))
        right = env * (0.35 * math.sin(2.0 * math.pi * f1 * t) +
                       0.25 * math.sin(2.0 * math.pi * f3 * t))
        samples.append(left * 0.6)
        samples.append(right * 0.6)
    write_wav_pcm16(path, sr, 2, samples)


def gen_wind_loop_48k_mono(path: str) -> None:
    sr = 48000
    dur = 2.0
    n = int(sr * dur)
    # Integer cycles in 2.0s guarantees seamless loop boundaries
    samples = []
    for i in range(n):
        t = i / sr
        mod = 0.65 + 0.35 * math.sin(2.0 * math.pi * 0.5 * t)
        val = mod * (0.4 * math.sin(2.0 * math.pi * 110.0 * t) +
                     0.25 * math.sin(2.0 * math.pi * 165.0 * t) +
                     0.15 * math.sin(2.0 * math.pi * 220.0 * t))
        samples.append(val * 0.5)
    write_wav_pcm16(path, sr, 1, samples)


def gen_beacon_48k_mono(path: str) -> None:
    sr = 48000
    dur = 1.0
    n = int(sr * dur)
    samples = []
    for i in range(n):
        t = i / sr
        pulse = 1.0 if (t % 0.5) < 0.15 else 0.0
        freq = 880.0 if t < 0.5 else 440.0
        env = math.exp(-((t % 0.5) * 14.0)) * pulse
        samples.append(env * math.sin(2.0 * math.pi * freq * t) * 0.7)
    write_wav_pcm16(path, sr, 1, samples)


def gen_sine(path: str, sr: int, freq: float, dur: float = 1.0) -> None:
    n = int(sr * dur)
    samples = [0.5 * math.sin(2.0 * math.pi * freq * (i / sr)) for i in range(n)]
    write_wav_pcm16(path, sr, 1, samples)


def main() -> None:
    root = os.path.join("projects", "AudioTest", "Assets", "Audio")
    gen_click_48k_mono(os.path.join(root, "sfx", "click_48k_mono.wav"))
    gen_explosion_44k_mono(os.path.join(root, "sfx", "explosion_44k_mono.wav"))
    gen_theme_48k_stereo(os.path.join(root, "music", "theme_48k_stereo.wav"))
    gen_wind_loop_48k_mono(os.path.join(root, "ambient", "wind_loop_48k_mono.wav"))
    gen_beacon_48k_mono(os.path.join(root, "spatial", "beacon_48k_mono.wav"))
    gen_sine(os.path.join(root, "test-signals", "sine_440hz_48k_mono.wav"), 48000, 440.0)
    gen_sine(os.path.join(root, "test-signals", "sine_1000hz_44k_mono.wav"), 44100, 1000.0)
    print("Generated AudioTest WAV assets successfully.")


if __name__ == "__main__":
    main()
