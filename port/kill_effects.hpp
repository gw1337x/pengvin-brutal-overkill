// Included inside namespace overkill. Frontend audio slots are reference counted.
#pragma once
namespace kill_effects {
int32_t sound_set = -1, sound = -1, modifier = -1;
uint32_t started_ms = 0;

inline bool transition_idle()
{
#ifndef _WIN32
    int32_t next = 0;
    uint8_t fading = 0;
    return pengvin::host && pengvin::host->title_timestamp == 1794606036u && rd(g_base + 0xAB4BB0C, next) && next == -1 &&
           rd(g_base + 0xAB4BB18, fading) && !fading;
#else
    return false;
#endif
}

inline void release_audio()
{
    using namespace vise::natives::AUDIO;
    if (sound >= 0) g_inv.invoke_void(_AUDIO_SOUND_SET_SOUND_CLEANUP, sound);
    if (sound_set >= 0) g_inv.invoke_void(_AUDIO_SOUND_SET_CLEANUP, sound_set);
    sound = sound_set = -1;
}

inline void update(bool enabled)
{
    using namespace vise::natives::GRAPHICS;
    if (modifier < 0 && sound_set < 0) return;
    const uint32_t age = os::tick_ms() - started_ms;
    if (sound_set >= 0 && (!enabled || !g_cfg.kill_audio || age >= 2000)) release_audio();
    if (modifier < 0) return;
    const auto current = g_inv.try_call<int32_t>(GET_TIMECYCLE_MODIFIER_INDEX);
    if (!current) return;
    if (*current != modifier || !transition_idle()) {
        modifier = -1;
    } else if (!enabled || !g_cfg.kill_pulse || age >= 260) {
        if (g_inv.invoke_void(CLEAR_TIMECYCLE_MODIFIER)) modifier = -1;
    } else {
        const float fade = 1.f - float(age) / 260.f;
        g_inv.invoke_void(SET_TIMECYCLE_MODIFIER_STRENGTH, .22f * fade * fade);
    }
}

inline void start(bool head)
{
    using namespace vise::natives;
    update(false);
    started_ms = os::tick_ms();
    if (g_cfg.kill_pulse && modifier < 0 && transition_idle() &&
        g_inv.try_call<int32_t>(GRAPHICS::GET_TIMECYCLE_MODIFIER_INDEX) == -1 &&
        g_inv.invoke_void(GRAPHICS::_SET_TIMECYCLE_MODIFIER_BY_HASH, 0x7B0BEC77u)) {
        modifier = g_inv.try_call<int32_t>(GRAPHICS::GET_TIMECYCLE_MODIFIER_INDEX).value_or(-1);
        update(true);
    }
    if (!g_cfg.kill_audio) return;
    const auto bank = g_inv.try_call<int32_t>(AUDIO::_AUDIO_SOUND_SET_CREATE, 0x25C4B95Du);
    if (!bank || *bank < 0 || *bank >= 4) return;
    sound_set = *bank;
    const auto cue = g_inv.try_call<int32_t>(AUDIO::_AUDIO_SOUND_SET_SOUND_CREATE, sound_set,
                                             head ? 0x84533F51u : 0x8C255AA8u);
    if (!cue || *cue < 0 || *cue >= 16) { release_audio(); return; }
    sound = *cue;
    if (!g_inv.invoke_void(AUDIO::_AUDIO_SOUND_SET_SOUND_PLAY_FRONTEND, sound)) release_audio();
}
} // namespace kill_effects
