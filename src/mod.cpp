// TP Remix Music - plays remixed .ast streams in place of the game's *sequenced* music.
//
// How it works (see docs/design.md):
//   * The game still starts the original sequenced track, so all of its logic keeps working
//     (IDs, fades, scene mutes, day/night, ...).
//   * Right after Z2SeqMgr::bgmStart we check whether that track has a remix in res/tracks.txt.
//     If so we start the remix as a *stream* via the game's own bgmStreamPrepare/Play.
//   * The game already ducks the sequence while any stream plays (Z2SeqMgr's stream master
//     volume), so the original goes silent and returns when the stream stops.
//   * bgmStart always calls bgmStop first, which also stops streams - so scene changes clean up
//     after themselves.

#include "mods/service.hpp"
#include "mods/svc/audio_res.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.h"
#include "mods/svc/resource.h"

#include "Z2AudioLib/Z2SeMgr.h"
#include "Z2AudioLib/Z2SeqMgr.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(ResourceService, svc_resource);
IMPORT_SERVICE(AudioResService, svc_audio_res);
IMPORT_SERVICE(HookService, svc_hook);

// Hook targets by display name (no signature in the name, so overloads would conflict;
// none of these are overloaded).
DEFINE_HOOK_SYMBOL("Z2SeqMgr::bgmStart", void(Z2SeqMgr*, uint32_t, uint32_t, int32_t), BgmStart);
DEFINE_HOOK_SYMBOL("Z2SeqMgr::subBgmStart", void(Z2SeqMgr*, uint32_t), SubBgmStart);
DEFINE_HOOK_SYMBOL("Z2SeqMgr::subBgmStop", void(Z2SeqMgr*), SubBgmStop);
// Runs after every zone change once the area's music has been decided (safety net, see below).
DEFINE_HOOK_SYMBOL("Z2SceneMgr::sceneBgmStart", void(void*), SceneBgmStart);

// --- Title "press Start" sound (Z2SE_TITLE_ENTER) ---
// The game builds that sound from three drum-set samples (SE bank, waves 4074/4077/4650).
// Those samples are *shared* with Link's sword sounds, so we only swap them while the title
// screen is up: on when the title actor is created, off again when Z2SE_ENTER_GAME plays
// (the file has been chosen and gameplay is about to start).
DEFINE_HOOK_SYMBOL("daTitle_c::create", int(void*), TitleCreate);
DEFINE_HOOK_SYMBOL("Z2SeMgr::seStart",
    bool(Z2SeMgr*, JAISoundID, const Vec*, u32, s8, f32, f32, f32, f32, u8), SeStart);

namespace {

constexpr uint32_t kStreamSection = 0x02000000;  // JAISoundID: section 2 = streamed music
constexpr const char* kStreamDir = "AudioRes/Stream/";  // same style the game's own table uses

struct Remix {
    uint32_t streamId = 0;  // full JAISoundID of the stream we registered
};

std::unordered_map<uint32_t, Remix> g_remix;          // sequenced BGM id -> remix stream
std::unordered_set<uint32_t> g_ourStreams;            // set of our stream IDs
std::vector<AudioSoundTableHandle> g_tableHandles;    // for removal on shutdown
bool g_yieldToBattle = true;

// Title sound swap.
constexpr uint32_t kSeEnterGame = 0x00000001;       // Z2SE_ENTER_GAME (section 0, group 0)
constexpr uint16_t kTitleMainWave = 4074;   // drum key 3: plays at normal speed
constexpr uint16_t kTitleDoubleWave = 4650; // drum key 11: plays at the same moment, but the game
                                            // pitches it to ~0.8375x, so its file is tagged with a
                                            // higher sample rate (57314 Hz) to cancel that out.
                                            // Same samples -> the two copies stack (~+5 dB).
constexpr uint16_t kTitleSilentWave = 4077; // drum key 6: also replays ~0.2 s later -> silenced
constexpr const char* kTitleSound = "res/sfx/title_enter.wav";
constexpr const char* kTitleSoundDouble = "res/sfx/title_enter_slotb.wav";
constexpr const char* kSilence = "res/sfx/silence.wav";
std::vector<AudioWaveHandle> g_titleWaves;  // non-empty = swap active
bool g_titleSoundEnabled = true;

void title_sound_on() {
    if (!g_titleSoundEnabled || !g_titleWaves.empty()) {
        return;
    }
    AudioWaveHandle h = 0;
    if (svc_audio_res->replace_wave(mod_ctx, AUDIO_WAVE_BANK_SOUND_EFFECTS, kTitleMainWave,
            kTitleSound, nullptr, &h) != MOD_OK) {
        svc_log->error(mod_ctx, "title sound: could not load res/sfx/title_enter.wav");
        g_titleSoundEnabled = false;  // don't retry every time the title opens
        return;
    }
    g_titleWaves.push_back(h);
    if (svc_audio_res->replace_wave(mod_ctx, AUDIO_WAVE_BANK_SOUND_EFFECTS, kTitleDoubleWave,
            kTitleSoundDouble, nullptr, &h) == MOD_OK) {
        g_titleWaves.push_back(h);
    }
    if (svc_audio_res->replace_wave(mod_ctx, AUDIO_WAVE_BANK_SOUND_EFFECTS, kTitleSilentWave,
            kSilence, nullptr, &h) == MOD_OK) {
        g_titleWaves.push_back(h);
    }
    svc_log->info(mod_ctx, "title sound: swapped in");
}

void title_sound_off() {
    if (g_titleWaves.empty()) {
        return;
    }
    for (const auto h : g_titleWaves) {
        svc_audio_res->remove_wave(mod_ctx, h);
    }
    g_titleWaves.clear();
    svc_log->info(mod_ctx, "title sound: original sword samples restored");
}

void on_title_create_post(ModContext*, void*, void*, void*) {
    title_sound_on();
}

HookAction on_se_start_pre(ModContext*, void* args, void*, void*) {
    const auto& id = mods::arg_ref<JAISoundID>(args, 1);
    if (static_cast<u32>(id) == kSeEnterGame) {
        title_sound_off();
    }
    return HOOK_CONTINUE;
}

void start_remix(Z2SeqMgr* seq, uint32_t bgmId) {
    const auto it = g_remix.find(bgmId);
    if (it == g_remix.end() || seq == nullptr) {
        return;
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "starting remix for bgm 0x%08X", bgmId);
    svc_log->info(mod_ctx, msg);
    seq->bgmStreamPrepare(it->second.streamId);
    // bgmStreamPrepare starts a 60-frame crossfade of the sequence (BGM_CROSS_FADEOUT_TIME),
    // so the original would be audible for ~1 s while the stream loads. Silence it right away.
    // (The game restores this fader itself once no stream is playing.)
    seq->mStreamBgmMaster.forceOut();
    seq->bgmStreamPlay();
}

// Runs after the game has started a new main BGM.
void on_bgm_start_post(ModContext*, void* args, void*, void*) {
    auto* seq = mods::arg<Z2SeqMgr*>(args, 0);
    const auto bgmId = mods::arg<uint32_t>(args, 1);
    start_remix(seq, bgmId);
}

// Battle / sub music is about to start: let the remix step aside so the battle track is audible.
HookAction on_sub_bgm_start_pre(ModContext*, void* args, void*, void*) {
    if (!g_yieldToBattle) {
        return HOOK_CONTINUE;
    }
    auto* seq = mods::arg<Z2SeqMgr*>(args, 0);
    if (seq != nullptr && g_ourStreams.contains(seq->getStreamBgmID())) {
        svc_log->info(mod_ctx, "sub bgm starting: remix yields");
        seq->bgmStreamStop(30);
    }
    return HOOK_CONTINUE;
}

// Battle / sub music ended: bring the remix back (restarts from the beginning).
void on_sub_bgm_stop_post(ModContext*, void* args, void*, void*) {
    if (!g_yieldToBattle) {
        return;
    }
    auto* seq = mods::arg<Z2SeqMgr*>(args, 0);
    if (seq == nullptr) {
        return;
    }
    const uint32_t mainId = seq->getMainBgmID();
    const auto it = g_remix.find(mainId);
    if (it != g_remix.end() && seq->getStreamBgmID() != it->second.streamId) {
        svc_log->info(mod_ctx, "sub bgm ended: remix resumes");
        start_remix(seq, mainId);
    }
}

// Safety net after a zone change: some stage changes stop *all* streams while the sequence keeps
// playing (the game doesn't restart music that is already running, so bgmStart never fires).
// If this area's music is one of ours and nothing is streaming, start the remix again.
void on_scene_bgm_start_post(ModContext*, void*, void*, void*) {
    Z2SeqMgr* seq = Z2GetSeqMgr();
    if (seq == nullptr) {
        return;
    }
    const uint32_t mainId = seq->getMainBgmID();
    if (!g_remix.contains(mainId)) {
        return;
    }
    if (seq->getStreamBgmID() != 0xFFFFFFFF) {
        return;  // our remix (or a game stream, e.g. a cutscene) is already playing
    }
    if (g_yieldToBattle && seq->getSubBgmID() != 0xFFFFFFFF) {
        return;  // battle music is up; on_sub_bgm_stop_post brings the remix back
    }
    svc_log->info(mod_ctx, "zone change: remix was stopped, restarting it");
    start_remix(seq, mainId);
}

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) {
        return {};
    }
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// Returns number of tracks registered.
int load_tracks() {
    ResourceBuffer buf = RESOURCE_BUFFER_INIT;
    if (svc_resource->load(mod_ctx, "tracks.txt", &buf) != MOD_OK) {
        svc_log->error(mod_ctx, "res/tracks.txt is missing");
        return 0;
    }
    const std::string text(reinterpret_cast<const char*>(buf.data), buf.size);
    svc_resource->free(mod_ctx, &buf);

    int count = 0;
    std::istringstream in(text);
    std::string raw;
    while (std::getline(in, raw)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        if (const auto eq = line.find('='); eq != std::string::npos) {
            const std::string key = trim(line.substr(0, eq));
            const std::string val = trim(line.substr(eq + 1));
            if (key == "yield_to_battle") {
                g_yieldToBattle = (val != "0");
            } else {
                svc_log->warn(mod_ctx, ("unknown option: " + key).c_str());
            }
            continue;
        }
        std::istringstream ls(line);
        std::string idText, file;
        ls >> idText >> file;
        char* end = nullptr;
        const uint32_t seqId = static_cast<uint32_t>(std::strtoul(idText.c_str(), &end, 16));
        if (end == idText.c_str() || file.empty() || (seqId >> 24) != 1) {
            svc_log->warn(mod_ctx, ("skipping bad line: " + line).c_str());
            continue;
        }

        const std::string discPath = std::string(kStreamDir) + file;
        AudioSoundTableStreamInfo info = *svc_audio_res->default_stream_info;
        // On a zone change, Z2SceneMgr stops every stream whose type is NOT the "alt" stream type
        // (Z2SceneMgr.cpp, the stream_list loop before the scene BGM is decided). The SDK maps
        // stop_on_scene_change = true to that alt type, so despite the name, *true* is the setting
        // that keeps the remix alive between zones that share the same music (e.g. Ordon's areas).
        // It still stops whenever the game stops or changes the music (bgmStop / bgmStart /
        // another stream), so it never leaks into an area with different music.
        info.stop_on_scene_change = true;
        AudioSoundTableHandle handle = 0;
        uint16_t streamIndex = 0;
        const ModResult r = svc_audio_res->add_sound_table_stream(
            mod_ctx, discPath.c_str(), &info, &handle, &streamIndex);
        if (r != MOD_OK) {
            svc_log->error(mod_ctx, ("could not register stream for: " + line).c_str());
            continue;
        }
        g_tableHandles.push_back(handle);
        Remix remix;
        remix.streamId = kStreamSection | streamIndex;
        g_remix[seqId] = remix;
        g_ourStreams.insert(remix.streamId);
        svc_log->info(mod_ctx, ("mapped " + idText + " -> " + discPath).c_str());
        ++count;
    }
    return count;
}

}  // namespace

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError* error) {
    const int n = load_tracks();
    svc_log->info(mod_ctx, ("tracks mapped: " + std::to_string(n)).c_str());

    if (mods::hook::add_post<BgmStart>(on_bgm_start_post) != MOD_OK) {
        return mods::set_error(error, MOD_UNAVAILABLE,
            "could not hook Z2SeqMgr::bgmStart (this Dusklight build may not allow it)");
    }
    // Battle yielding is a nice-to-have: if these hooks fail, keep going without it.
    if (mods::hook::add_post<SceneBgmStart>(on_scene_bgm_start_post) != MOD_OK) {
        svc_log->warn(mod_ctx, "could not hook Z2SceneMgr::sceneBgmStart; no restart after zone changes");
    }
    if (mods::hook::add_pre<SubBgmStart>(on_sub_bgm_start_pre) != MOD_OK ||
        mods::hook::add_post<SubBgmStop>(on_sub_bgm_stop_post) != MOD_OK)
    {
        svc_log->warn(mod_ctx, "could not hook sub-bgm functions; battle yielding disabled");
        g_yieldToBattle = false;
    }

    // Title "press Start" sound. Optional: if the hooks don't resolve, just skip it, because
    // without the "off" hook the sword sounds would keep the new sample.
    if (mods::hook::add_post<TitleCreate>(on_title_create_post) != MOD_OK ||
        mods::hook::add_pre<SeStart>(on_se_start_pre) != MOD_OK)
    {
        svc_log->warn(mod_ctx, "could not hook title/seStart; title sound swap disabled");
        g_titleSoundEnabled = false;
    }
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    for (const auto handle : g_tableHandles) {
        svc_audio_res->remove_sound_table(mod_ctx, handle);
    }
    g_tableHandles.clear();
    g_remix.clear();
    g_ourStreams.clear();
    title_sound_off();
    return MOD_OK;
}

}  // extern "C"
