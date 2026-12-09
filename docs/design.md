# TP Remix Music plugin - design notes

Goal: play your own remixes (as streamed .ast) in place of the game's 172 *sequenced* music tracks.

How: hook Z2SeqMgr::bgmStart (post). If the requested sequence id is mapped in res/tracks.txt, call
bgmStreamPrepare(0x02000000|idx) + bgmStreamPlay(). The original sequence still starts underneath
and is ducked by the game's stream-master volume. Streams are registered at runtime via
AudioResService::add_sound_table_stream, so Z2Sound.baa is never modified or shipped.

Hooks: Z2SeqMgr::bgmStart, subBgmStart, subBgmStop (display names; no overloads exist in 2.0.3).
Sub-BGM hooks make the remix step aside for battle music (option yield_to_battle).

Unverified (needs a run on a real install; check the Dusklight log):
- hooks resolving (MOD_UNAVAILABLE -> mod reports an error)
- ducked sequence fully inaudible, stream stops on scene change (0x71 vs 0x70 ids)
- dynamic layers (combat/Epona/day-night variants) do not follow the remix
- max 2 stream channels (stereo only)

Build: push this folder to a GitHub repo; the included Actions workflow builds windows-amd64.
Output: the .dusk artifact. Put it in %APPDATA%\TwilitRealm\Dusklight\mods.
First-run test: Kakariko Village should play a placeholder music box loop.

## Title "press Start" sound (Z2SE_TITLE_ENTER, sound id 0x00000003)
Traced on disc: the effect script plays SE bank 0x33, program 1 (a drum set), keys 11, 6, 3
(key 6 twice, the second slightly delayed). Those keys map to SE waves 4650, 4077, 4074.
The same three waves are also used by Link's sword sounds (e.g. Z2SE_SWORD_POWER_COME,
Z2SE_AL_SWORD_COLLIDE), so a permanent swap would change those too.
So: on daTitle_c::create the plugin replaces 4074 with res/sfx/title_enter.wav and 4077/4650
with silence; on Z2SE_ENTER_GAME (file picked, gameplay starting) it removes the replacements.
Dusklight applies wave changes at frame end, and a playing sound keeps its own sample data.
Dusklight's WAV loader takes mono 16-bit PCM only -> the remix is a mono mixdown (48 kHz).
Unverified: hooks resolving; the swap landing before the first press; sound level vs the original.
