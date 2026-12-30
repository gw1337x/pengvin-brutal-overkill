// Included inside namespace overkill. One snapshot per live ped pool generation.
#pragma once
namespace reactions {

struct Tuning {
    static constexpr uint32_t attrs[] = {3, 55, 56};
    static constexpr bool desired[] = {true, false, false};
    static constexpr uint32_t indices[] = {12, 69};
    static constexpr float chances[] = {.80f, .50f};
    uint8_t changed = 0;
    float original[2]{};
    bool disarm = false, stumble = false;
    double next_check = 0;

    bool active() const { return disarm || stumble; }

    void restore(const vise::NativeHandle& h)
    {
        using namespace vise::natives::PED;
        // A changed boolean was necessarily the opposite. Leave subsequent external edits alone.
        for (int i = 0; i < 3; ++i) {
            if ((changed & (1 << i)) && g_inv.try_call<bool>(_GET_PED_COMBAT_ATTRIBUTE, h, attrs[i]) == desired[i])
                g_inv.invoke_void(SET_PED_COMBAT_ATTRIBUTES, h, attrs[i], !desired[i]);
        }
        for (int i = 0; i < 2; ++i) {
            if ((changed & (8 << i)) && g_inv.try_call<float>(GET_COMBAT_FLOAT, h, indices[i]) == chances[i])
                g_inv.invoke_void(SET_COMBAT_FLOAT, h, indices[i], original[i]);
        }
        *this = {};
    }

    void sync(const vise::NativeHandle& h, const vise::NativeHandle& player, bool eligible)
    {
        using namespace vise::natives::PED;
        if (!eligible || disarm != g_cfg.shot_disarms || stumble != g_cfg.near_miss_stumbles) {
            if (active()) restore(h);
        }
        if (!eligible || (!g_cfg.shot_disarms && !g_cfg.near_miss_stumbles) || g_time < next_check) return;
        next_check = g_time + .35;
        if (!g_inv.call<bool>(IS_PED_IN_COMBAT, h, player) || g_inv.call<bool>(IS_PED_IN_MELEE_COMBAT, h) ||
            !is_firearm_type(weapon_type(vise::game::Weapon(g_inv).current_weapon(h).value_or(0)))) {
            if (active()) restore(h);
            return;
        }
        if (active()) return;
        disarm = g_cfg.shot_disarms;
        stumble = g_cfg.near_miss_stumbles;
        if (disarm) {
            for (int i = 0; i < 3; ++i) {
                const auto prev = g_inv.try_call<bool>(_GET_PED_COMBAT_ATTRIBUTE, h, attrs[i]);
                if (prev && *prev != desired[i] && g_inv.invoke_void(SET_PED_COMBAT_ATTRIBUTES, h, attrs[i], desired[i]))
                    changed |= 1 << i;
            }
        }
        for (int i = 0; i < 2; ++i) {
            if (!(i == 0 ? disarm : stumble)) continue;
            const auto prev = g_inv.try_call<float>(GET_COMBAT_FLOAT, h, indices[i]);
            if (prev && std::isfinite(*prev) && *prev >= 0 && *prev < chances[i] &&
                g_inv.invoke_void(SET_COMBAT_FLOAT, h, indices[i], chances[i])) {
                original[i] = *prev;
                changed |= 8 << i;
            }
        }
    }
};
} // namespace reactions
