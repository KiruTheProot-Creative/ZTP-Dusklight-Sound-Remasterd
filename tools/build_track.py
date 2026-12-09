#!/usr/bin/env python3
"""Turn a finished remix WAV into a game-ready .ast stream.

Steps: gain (+ lookahead limiter at -1 dBFS so the gain can't clip) -> crossfade loop -> PCM16 AST.

Crossfade loop (default 100 ms): the last X ms of the file are blended with the X ms that come
right *after* the loop start, and the loop start is moved forward by X. When playback jumps from
the end back to the (new) loop start, the audio is continuous, so there's no click and the
tail of the last bar melts into the loop instead of being cut. Timing is unchanged: the jump
still happens at exactly the same musical point.

Examples:
  build_track.py ordon.wav out.ast --gain-db 4.7 --loop-bars 4 --bpm 139
  build_track.py demo.wav  out.ast --gain-db 4.4 --loop-start 67.9
  build_track.py title.wav out.ast --no-loop
"""
import argparse, os, subprocess, sys, tempfile, wave
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
RATE = 48000

def load(path, gain_db):
    af = f"volume={gain_db}dB,alimiter=limit=0.891:attack=5:release=60:level=false:latency=1"
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-af", af, "-ac", "2", "-ar", str(RATE),
                          "-f", "f32le", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(raw, dtype="<f4").reshape(-1, 2).astype(np.float64)

def crossfade_loop(x, loop_start, xfade):
    end = len(x)
    if xfade <= 0:
        return x, loop_start
    if loop_start + xfade >= end - xfade:
        raise SystemExit("loop region too short for the crossfade")
    t = (np.arange(xfade) + 0.5) / xfade
    fade_out = np.cos(t * np.pi / 2)[:, None]   # equal-power
    fade_in = np.sin(t * np.pi / 2)[:, None]
    y = x.copy()
    y[end - xfade:end] = x[end - xfade:end] * fade_out + x[loop_start:loop_start + xfade] * fade_in
    return y, loop_start + xfade

def write_wav16(path, x):
    rng = np.random.default_rng(1)
    d = (rng.random(x.shape) - rng.random(x.shape))  # TPDF dither, +-1 LSB
    pcm = np.clip(np.round(x * 32767 + d), -32768, 32767).astype("<i2")
    with wave.open(path, "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(RATE); w.writeframes(pcm.tobytes())

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input"); ap.add_argument("output")
    ap.add_argument("--gain-db", type=float, default=0.0)
    ap.add_argument("--loop-start", type=float, help="loop start in seconds")
    ap.add_argument("--loop-bars", type=float, help="loop start after N bars (needs --bpm)")
    ap.add_argument("--bpm", type=float); ap.add_argument("--beats-per-bar", type=int, default=4)
    ap.add_argument("--xfade-ms", type=float, default=100.0)
    ap.add_argument("--no-loop", action="store_true")
    a = ap.parse_args()

    x = load(a.input, a.gain_db)
    args = [sys.executable, "-I", os.path.join(HERE, "wav2ast.py"), None, a.output,
            "--rate", str(RATE), "--channels", "2"]
    if a.no_loop:
        args.append("--no-loop"); ls = None
    else:
        if a.loop_bars is not None:
            if not a.bpm: raise SystemExit("--loop-bars needs --bpm")
            ls_sec = a.loop_bars * a.beats_per_bar * 60.0 / a.bpm
        else:
            ls_sec = a.loop_start or 0.0
        ls = int(round(ls_sec * RATE))
        x, ls = crossfade_loop(x, ls, int(round(a.xfade_ms / 1000 * RATE)))
        args += ["--loop-start", str(ls), "--loop-end", str(len(x))]
    with tempfile.TemporaryDirectory() as td:
        tmp = os.path.join(td, "t.wav"); write_wav16(tmp, x); args[3] = tmp
        subprocess.run(args, check=True)
    peak = 20 * np.log10(np.abs(x).max() + 1e-12)
    print(f"{os.path.basename(a.output)}: {len(x)/RATE:.3f} s, peak {peak:.1f} dBFS, "
          + (f"loop {ls/RATE:.4f} s -> end" if ls is not None else "no loop"))

if __name__ == "__main__":
    main()
