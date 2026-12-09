# Track build settings

Every track is built with `tools/build_track.py` (gain + limiter at -1 dBFS, 100 ms crossfade loop,
PCM16 48 kHz stereo AST). Loudness target: about -16 LUFS for sequenced tracks; streamed tracks are
matched to their original.

## Sequenced (this plugin; mapping in res/tracks.txt)
| Game track | Source WAV | Gain | Loop start |
|---|---|---|---|
| Z2BGM_MENU_SELECT 0x010000A9 (file select) | fairy fountain.wav | 0 dB | 0 (whole file) |
| Z2BGM_TOAL_VILLEGE 0x01000005 (Ordon day) | ordonvillage_day.wav | +4.7 dB | after 4 bars @ 139 BPM |

## Streamed (separate overlay mod, ztp_title_remix.dusk)
| Stream | Source WAV | Gain | Loop start |
|---|---|---|---|
| title_back | title_back.wav | 0 dB | no loop |
| demo01_01 | demo01_01.wav | +4.4 dB | 67.900 s (same as original) |
| demo01_02 | demo01_02.wav | +1.3 dB | 57.219 s (same as original) |

Example: `python3 tools/build_track.py ordonvillage_day.wav overlay/Audiores/Stream/remix/ordon_day.ast --gain-db 4.7 --loop-bars 4 --bpm 139`
