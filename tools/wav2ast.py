#!/usr/bin/env python3
"""wav2ast.py - convert audio to a Twilight Princess / Dusklight .ast stream (PCM16).

Layout verified against Dusklight's JASAramStream.{h,cpp}:
  Header 0x40 bytes, big-endian: 'STRM', size-of-blocks, format(1=PCM16), bits(16),
  channels, loop flag, sample rate, sample count, loop start, loop end, block size (0x2760),
  pad, volume byte (0x7F).
  Then blocks: 'BLCK' + per-channel data size + 0x18 bytes ADPCM state (unused for PCM16),
  followed by each channel's PCM16 data back-to-back (not interleaved by sample).

Usage: wav2ast.py in.wav out.ast [--rate 32000] [--loop-start N] [--loop-end N] [--no-loop]
Input can be anything ffmpeg reads. Loop points are in samples at the output rate.
"""
import argparse
import struct
import subprocess
import sys

import numpy as np

BLOCK_SIZE = 0x2760          # bytes per channel per block (JAUInitializer default)
BLOCK_SAMPLES = BLOCK_SIZE // 2   # PCM16
MAX_CHANNELS = 2             # JAUInitializer default aramChannelNum_


def decode(path, rate, channels):
    cmd = ["ffmpeg", "-v", "error", "-i", path, "-f", "s16be", "-acodec", "pcm_s16be",
           "-ar", str(rate), "-ac", str(channels), "-"]
    raw = subprocess.run(cmd, check=True, stdout=subprocess.PIPE).stdout
    data = np.frombuffer(raw, dtype=">i2").reshape(-1, channels)
    return data


def build_ast(pcm, rate, loop, loop_start, loop_end):
    total = pcm.shape[0]
    channels = pcm.shape[1]
    if loop_end is None:
        loop_end = total
    if loop_start is None:
        loop_start = 0
    if loop:
        if not (0 <= loop_start < loop_end <= total):
            sys.exit(f"bad loop points: start={loop_start} end={loop_end} total={total}")
        # game requires loop_start_block < loop_end_block and a few blocks of loop
        if loop_start // BLOCK_SAMPLES >= (loop_end - 1) // BLOCK_SAMPLES:
            sys.exit("loop is too short (needs to span more than one 5040-sample block)")
    # Data after loop_end is never played; trim so the final block ends the loop
    last_sample = loop_end if loop else total
    pcm = pcm[:last_sample]
    nblocks = (pcm.shape[0] + BLOCK_SAMPLES - 1) // BLOCK_SAMPLES
    pad = nblocks * BLOCK_SAMPLES - pcm.shape[0]
    if pad:
        pcm = np.concatenate([pcm, np.zeros((pad, channels), dtype=">i2")])
    blocks = bytearray()
    for b in range(nblocks):
        chunk = pcm[b * BLOCK_SAMPLES:(b + 1) * BLOCK_SAMPLES]
        blocks += b"BLCK" + struct.pack(">I", BLOCK_SIZE) + bytes(0x18)
        for ch in range(channels):
            blocks += chunk[:, ch].astype(">i2").tobytes()
    hdr = bytearray(0x40)
    hdr[0:4] = b"STRM"
    struct.pack_into(">I", hdr, 0x04, len(blocks))
    struct.pack_into(">HHHH", hdr, 0x08, 1, 16, channels, 0xFFFF if loop else 0)
    struct.pack_into(">IIII", hdr, 0x10, rate, last_sample, loop_start if loop else 0,
                     loop_end if loop else last_sample)
    struct.pack_into(">I", hdr, 0x20, BLOCK_SIZE)
    hdr[0x28] = 0x7F
    return bytes(hdr) + bytes(blocks)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--rate", type=int, default=32000)
    ap.add_argument("--channels", type=int, default=2)
    ap.add_argument("--loop-start", type=int)
    ap.add_argument("--loop-end", type=int)
    ap.add_argument("--no-loop", action="store_true")
    a = ap.parse_args()
    if a.channels > MAX_CHANNELS:
        sys.exit("vanilla stream buffer supports 2 channels")
    pcm = decode(a.input, a.rate, a.channels)
    out = build_ast(pcm, a.rate, not a.no_loop, a.loop_start, a.loop_end)
    with open(a.output, "wb") as f:
        f.write(out)
    print(f"wrote {a.output}: {len(out)} bytes, {pcm.shape[0]} samples @ {a.rate} Hz, "
          f"{a.channels} ch, loop={'no' if a.no_loop else 'yes'}")


if __name__ == "__main__":
    main()
