// Modified by gw1337x, 2026-12-21: Brutal Overkill's settings are registered with PengVIn and applied live.
//
// Overkill as a native Linux mod for PengVIn. All logic is in overkill_core.hpp, which talks to a VISE host:
// this file is that host, over PengVIn's mod ABI.
#include "overkill_core.hpp"
#include <filesystem>
#include <map>

namespace {
namespace pv = overkill::pengvin;

struct Callbacks {
    uint32_t size;
    uintptr_t user;
    void (*tick)(uintptr_t user, uint32_t frame, double dt, bool player_ready);
    uintptr_t overlay, on_key, on_mouse, on_gamepad;
    void (*shutdown)(uintptr_t user);
};
static_assert(offsetof(Callbacks, tick) == 16 && sizeof(Callbacks) == 64);

void write_log(void*, vise_log_level_t level, vise_str_view_t message)
{
    const uint8_t to = level >= VISE_LOG_ERROR ? 0 : level == VISE_LOG_WARN ? 1 : level == VISE_LOG_INFO ? 2 : 3;
    pv::host->log(pv::host->ctx, to, {message.data, message.len});
}

vise_status_t query_capability(void*, vise_str_view_t name, int32_t* present)
{
    *present = vise::view(name) == "natives" || vise::view(name) == "script_tick";
    return VISE_OK;
}

vise_status_t invoke_native(void*, uint64_t hash, vise_native_ctx_v1* call)
{
    if (!call || call->arg_count > VISE_NATIVE_MAX_ARGS) return VISE_ERR_INVALID_ARG;
    call->return_count = 0;
    if (!pv::host->natives.invoke(hash, call->args, call->arg_count, call->returns, VISE_NATIVE_MAX_RETURNS))
        return VISE_ERR_UNAVAILABLE;
    call->return_count = VISE_NATIVE_MAX_RETURNS;
    return VISE_OK;
}

vise_host_api_v1 g_vise{};
std::string g_ini_path;

struct HostConfigIds {
    uint32_t enabled = 0;
    uint32_t dismemberment = 0;
    uint32_t block_vanilla_cuts = 0;
    uint32_t melee_dismember = 0;
    uint32_t blade_dismember = 0;
    uint32_t weapon_preset = 0;
    uint32_t dismember_chance = 0;
    uint32_t damage_threshold_scale = 0;
    uint32_t locational_trauma = 0;
    uint32_t accumulative_dismember = 0;
    uint32_t partial_limb_damage = 0;
    uint32_t arterial_bleeding = 0;
    uint32_t functional_maiming = 0;
    uint32_t mortal_hits_only = 0;
    uint32_t shot_disarms = 0;
    uint32_t near_miss_stumbles = 0;
    uint32_t armour_protection = 0;
    uint32_t kill_pulse = 0;
    uint32_t kill_audio = 0;
    uint32_t animal_dismember = 0;
    uint32_t gore_seconds = 0;
    uint32_t bullet_impact_scale = 0;
    uint32_t seamless_slowmo = 0;
    uint32_t seamless_slowmo_chance = 0;
    uint32_t kill_cam = 0;
    uint32_t kill_slowmo_speed = 0;
    uint32_t slowmo_seconds = 0;
    uint32_t slowmo_recover = 0;
    uint32_t slowmo_cooldown = 0;
    uint32_t fatal_cuts = 0;
    uint32_t dying_state = 0;
    uint32_t blood_pools = 0;
    uint32_t full_limbs = 0;
    uint32_t post_mortem = 0;
    uint32_t keep_corpses = 0;
    uint32_t corpse_seconds = 0;
    uint32_t max_corpses = 0;
    uint32_t spare_companions = 0;
    uint32_t spare_story = 0;
    uint32_t explosion_radius = 0;
    uint32_t bleed_out_seconds = 0;
    uint32_t burn_seconds = 0;
    uint32_t killcam_range = 0;
    uint32_t logging = 0;
} g_cfg_ids;

// Tracks the last-synced value of each shared setting in data_dir/.overkill-sync.ini so startup performs a
// 3-way merge between overkill.ini and PengVIn's persisted Mod Settings:
//   - Host differs from last-synced -> host wins and updates overkill.ini.
//   - Host equals last-synced and INI differs -> offline INI edit wins and pushes to host.
class SyncStore {
public:
    void init(const std::string& path)
    {
        path_ = path;
        values_.clear();
        loaded_ = false;
        existed_ = false;
        dirty_ = false;
    }
    void load()
    {
        if (loaded_ || path_.empty()) return;
        loaded_ = true;
        values_.clear();
        std::ifstream in(path_);
        existed_ = in.good();
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t eq = line.find('=');
            if (eq == std::string::npos || eq == 0) continue;
            values_[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
    bool existed()
    {
        load();
        return existed_;
    }
    bool get_bool(const char* key, bool def)
    {
        load();
        const auto it = values_.find(key);
        if (it == values_.end()) return def;
        return overkill::os::same_text(it->second.c_str(), "true") || it->second == "1" ||
               overkill::os::same_text(it->second.c_str(), "on") || overkill::os::same_text(it->second.c_str(), "yes");
    }
    float get_float(const char* key, float def)
    {
        load();
        const auto it = values_.find(key);
        if (it == values_.end()) return def;
        char* end = nullptr;
        const double v = std::strtod(it->second.c_str(), &end);
        return (end != it->second.c_str() && std::isfinite(v)) ? static_cast<float>(v) : def;
    }
    int get_int(const char* key, int def)
    {
        load();
        const auto it = values_.find(key);
        if (it == values_.end()) return def;
        char* end = nullptr;
        const long v = std::strtol(it->second.c_str(), &end, 10);
        return end != it->second.c_str() ? static_cast<int>(v) : def;
    }
    void set_bool(const char* key, bool v)
    {
        load();
        const std::string s = v ? "true" : "false";
        auto it = values_.find(key);
        if (it != values_.end() && it->second == s) return;
        values_[key] = s;
        dirty_ = true;
    }
    void set_float(const char* key, float v)
    {
        load();
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.4f", v);
        auto it = values_.find(key);
        if (it != values_.end() && it->second == buf) return;
        values_[key] = buf;
        dirty_ = true;
    }
    void set_int(const char* key, int v)
    {
        load();
        char buf[32];
        std::snprintf(buf, sizeof buf, "%d", v);
        auto it = values_.find(key);
        if (it != values_.end() && it->second == buf) return;
        values_[key] = buf;
        dirty_ = true;
    }
    void flush()
    {
        if (!dirty_ || path_.empty()) return;
        const std::string part = path_ + ".new";
        {
            std::ofstream out(part, std::ios::trunc);
            for (const auto& [k, v] : values_) out << k << '=' << v << '\n';
            if (!out.flush()) { std::remove(part.c_str()); return; }
        }
        if (std::rename(part.c_str(), path_.c_str()) == 0) dirty_ = false;
    }

private:
    std::string path_;
    std::map<std::string, std::string> values_;
    bool loaded_ = false;
    bool existed_ = false;
    bool dirty_ = false;
} g_sync;

inline pv::Text tv(std::string_view s) { return {s.data(), s.size()}; }

void init_ini_path(const pv::Host* host)
{
    const std::string data_dir(host->data_dir.data ? host->data_dir.data : "", host->data_dir.len);
    const std::string mod_dir(host->mod_dir.data ? host->mod_dir.data : "", host->mod_dir.len);
    const std::string base = !data_dir.empty() ? data_dir : mod_dir;
    if (!base.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(base, ec);
    }
    g_ini_path = base + "/overkill.ini";
    g_sync.init(base + "/.overkill-sync.ini");
    if (!data_dir.empty() && !mod_dir.empty() && data_dir != mod_dir) {
        std::error_code ec;
        const std::string legacy = mod_dir + "/overkill.ini";
        if (!std::filesystem::exists(g_ini_path, ec) && std::filesystem::exists(legacy, ec))
            std::filesystem::copy_file(legacy, g_ini_path, ec);
    }
}

bool write_ini_bool(const char* key, bool value)
{
    return overkill::host_wrote_ini(key, value ? "true" : "false");
}

bool write_ini_float(const char* key, float value)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f", value);
    return overkill::host_wrote_ini(key, buf);
}

void on_bool_change(uintptr_t user, uint32_t, bool value)
{
    auto apply = [&](bool& dst, const char* key) {
        if (dst == value) return;
        dst = value;
        if (write_ini_bool(key, value)) {
            g_sync.set_bool(key, value);
            g_sync.flush();
        }
    };
    switch (user) {
    case 0: apply(overkill::g_cfg.enabled, "Enabled"); break;
    case 1: apply(overkill::g_cfg.kill_cam, "KillCam"); break;
    case 2: apply(overkill::g_cfg.fatal_cuts, "FatalCuts"); break;
    case 3: apply(overkill::g_cfg.dying, "DyingState"); break;
    case 4: apply(overkill::g_cfg.blood_pools, "BloodPools"); break;
    // these two change the game's code: overkill::tick puts them in place on its next run, on the game thread
    case 5: apply(overkill::g_cfg.full_limbs, "FullLimbs"); break;
    case 6: apply(overkill::g_cfg.post_mortem, "PostMortem"); break;
    case 7: apply(overkill::g_cfg.spare_companions, "SpareCompanions"); break;
    case 8: apply(overkill::g_cfg.spare_story, "SpareStoryCharacters"); break;
    case 9: apply(overkill::g_cfg.log, "Logging"); break;
    case 10: apply(overkill::g_cfg.melee_dismember, "MeleeDismember"); break;
    case 11: apply(overkill::g_cfg.blade_dismember, "BladeDismember"); break;
    case 12: apply(overkill::g_cfg.seamless_slowmo, "SeamlessSlowMo"); break;
    case 18: apply(overkill::g_cfg.keep_corpses, "KeepCorpses"); break;
    case 19: apply(overkill::g_cfg.dismemberment, "Dismemberment"); break;
    case 20: apply(overkill::g_cfg.block_vanilla_cuts, "BlockVanillaCuts"); break;
    case 22: apply(overkill::g_cfg.locational_trauma, "LocationalTrauma"); break;
    case 23: apply(overkill::g_cfg.accumulative_dismember, "AccumulativeDismember"); break;
    case 24: apply(overkill::g_cfg.partial_limb_damage, "PartialLimbDamage"); break;
    case 25: apply(overkill::g_cfg.arterial_bleeding, "ArterialBleeding"); break;
    case 26: apply(overkill::g_cfg.functional_maiming, "FunctionalMaiming"); break;
    case 27: apply(overkill::g_cfg.mortal_hits_only, "MortalHitsOnly"); break;
    case 29: apply(overkill::g_cfg.shot_disarms, "ShotDisarms"); break;
    case 30: apply(overkill::g_cfg.near_miss_stumbles, "NearMissStumbles"); break;
    case 31: apply(overkill::g_cfg.armour_protection, "ArmourProtection"); break;
    case 32: apply(overkill::g_cfg.kill_pulse, "KillPulse"); break;
    case 33: apply(overkill::g_cfg.kill_audio, "KillAudio"); break;
    case 28: apply(overkill::g_cfg.animal_dismember, "AnimalDismember"); break;
    default: break;
    }
}

void on_choice_change(uintptr_t user, uint32_t, uint32_t value)
{
    if (user == 0 && value <= 2u && overkill::g_started.load(std::memory_order_acquire)) {
        overkill::g_pending_preset.store(static_cast<int>(value), std::memory_order_release);
    }
}

void on_float_change(uintptr_t user, uint32_t, double value)
{
    if (!std::isfinite(value)) return;
    auto apply = [&](float& dst, const char* key, double lo, double hi) {
        const float next = static_cast<float>(std::clamp(value, lo, hi));
        if (std::fabs(dst - next) <= 1e-4f) return;
        dst = next;
        if (write_ini_float(key, next)) {
            g_sync.set_float(key, next);
            g_sync.flush();
        }
    };
    switch (user) {
    case 0: apply(overkill::g_cfg.explosion_radius, "ExplosionRadius", 1.0, 50.0); break;
    case 1: apply(overkill::g_cfg.bleed_seconds, "BleedOutSeconds", 2.0, 120.0); break;
    case 2: apply(overkill::g_cfg.killcam_range, "KillCamRange", 10.0, 2000.0); break;
    case 3: apply(overkill::g_cfg.slowmo_speed, "KillSlowMoSpeed", 0.05, 1.0); break;
    case 4: apply(overkill::g_cfg.dismember_chance, "DismemberChance", 0.0, 100.0); break;
    case 5: apply(overkill::g_cfg.damage_threshold_scale, "DamageThresholdScale", 0.25, 3.0); break;
    case 14: apply(overkill::g_cfg.seamless_slowmo_chance, "SeamlessSlowMoChance", 0.0, 100.0); break;
    case 15: apply(overkill::g_cfg.slowmo_seconds, "KillSlowMoSeconds", 0.10, 3.0); break;
    case 16: apply(overkill::g_cfg.slowmo_recover, "KillSlowMoRecover", 0.05, 2.0); break;
    case 17: apply(overkill::g_cfg.slowmo_cooldown, "KillSlowMoCooldown", 0.0, 30.0); break;
    case 18: apply(overkill::g_cfg.corpse_seconds, "CorpseSeconds", 10.0, 900.0); break;
    case 19: apply(overkill::g_cfg.max_corpses, "MaxCorpses", 1.0, 32.0); break;
    case 20: apply(overkill::g_cfg.gore_seconds, "GoreSeconds", 0.0, 600.0); break;
    case 21: apply(overkill::g_cfg.bullet_impact_scale, "BulletImpactScale", 1.0, 3.0); break;
    case 22: apply(overkill::g_cfg.burn_seconds, "BurnSeconds", 0.0, 13.0); break;
    default: break;
    }
}

void reconcile_host_config()
{
    if (!pv::host || !pv::host->config.get_bool || !pv::host->config.get_float) return;
    const auto ctx = pv::host->config.ctx;
    // On first startup before .overkill-sync.ini exists, PengVIn's persisted Mod Settings win over any older
    // overkill.ini values (e.g. a setting the user explicitly turned off in PengVIn) so the baseline is seeded cleanly.
    const bool first_sync = !g_sync.existed();
    auto merge_b = [&](uint32_t id, const char* key, bool def, bool& field) {
        if (!id) return;
        const bool base = g_sync.get_bool(key, def);
        const bool host_v = pv::host->config.get_bool(ctx, id);
        if (first_sync || host_v != base) {
            field = host_v;
            g_sync.set_bool(key, host_v);
        } else if (field != base) {
            if (pv::host->config.set_bool) pv::host->config.set_bool(ctx, id, field);
            g_sync.set_bool(key, field);
        } else {
            g_sync.set_bool(key, field);
        }
    };
    auto merge_f = [&](uint32_t id, const char* key, float def, double lo, double hi, float& field) {
        if (!id) return;
        const float base = g_sync.get_float(key, def);
        const float host_v = static_cast<float>(std::clamp(pv::host->config.get_float(ctx, id), lo, hi));
        const float ini_v = std::isfinite(field) ? static_cast<float>(std::clamp(static_cast<double>(field), lo, hi)) : def;
        if (first_sync || std::fabs(host_v - base) > 1e-4f) {
            field = host_v;
            g_sync.set_float(key, host_v);
        } else if (std::fabs(ini_v - base) > 1e-4f) {
            field = ini_v;
            if (pv::host->config.set_float) pv::host->config.set_float(ctx, id, ini_v);
            g_sync.set_float(key, ini_v);
        } else {
            field = ini_v;
            g_sync.set_float(key, ini_v);
        }
    };
    const int prev_preset = overkill::g_cfg.weapon_preset;
    const int base_preset = g_sync.get_int("WeaponPreset", 1);
    merge_b(g_cfg_ids.enabled, "Enabled", true, overkill::g_cfg.enabled);
    merge_b(g_cfg_ids.dismemberment, "Dismemberment", true, overkill::g_cfg.dismemberment);
    merge_b(g_cfg_ids.block_vanilla_cuts, "BlockVanillaCuts", false, overkill::g_cfg.block_vanilla_cuts);
    merge_b(g_cfg_ids.melee_dismember, "MeleeDismember", false, overkill::g_cfg.melee_dismember);
    merge_b(g_cfg_ids.blade_dismember, "BladeDismember", true, overkill::g_cfg.blade_dismember);
    if (g_cfg_ids.weapon_preset && pv::host->config.get_choice) {
        const int host_v = std::clamp(static_cast<int>(pv::host->config.get_choice(ctx, g_cfg_ids.weapon_preset)), 0, 2);
        const int ini_v = std::clamp(overkill::g_cfg.weapon_preset, 0, 2);
        if (first_sync || host_v != base_preset) {
            overkill::g_cfg.weapon_preset = host_v;
            g_sync.set_int("WeaponPreset", host_v);
        } else if (ini_v != base_preset) {
            overkill::g_cfg.weapon_preset = ini_v;
            if (pv::host->config.set_choice)
                pv::host->config.set_choice(ctx, g_cfg_ids.weapon_preset, static_cast<uint32_t>(ini_v));
            g_sync.set_int("WeaponPreset", ini_v);
        } else {
            g_sync.set_int("WeaponPreset", ini_v);
        }
        overkill::g_cfg.realistic_weapons = (overkill::g_cfg.weapon_preset == 0);
        if (overkill::g_cfg.weapon_preset != base_preset || overkill::g_cfg.weapon_preset != prev_preset)
            overkill::apply_weapon_preset(overkill::g_cfg.weapon_preset, false);
    }
    merge_b(g_cfg_ids.locational_trauma, "LocationalTrauma", true, overkill::g_cfg.locational_trauma);
    merge_b(g_cfg_ids.accumulative_dismember, "AccumulativeDismember", true, overkill::g_cfg.accumulative_dismember);
    merge_b(g_cfg_ids.partial_limb_damage, "PartialLimbDamage", true, overkill::g_cfg.partial_limb_damage);
    merge_b(g_cfg_ids.arterial_bleeding, "ArterialBleeding", true, overkill::g_cfg.arterial_bleeding);
    merge_b(g_cfg_ids.functional_maiming, "FunctionalMaiming", true, overkill::g_cfg.functional_maiming);
    merge_b(g_cfg_ids.mortal_hits_only, "MortalHitsOnly", true, overkill::g_cfg.mortal_hits_only);
    merge_b(g_cfg_ids.shot_disarms, "ShotDisarms", false, overkill::g_cfg.shot_disarms);
    merge_b(g_cfg_ids.near_miss_stumbles, "NearMissStumbles", false, overkill::g_cfg.near_miss_stumbles);
    merge_b(g_cfg_ids.armour_protection, "ArmourProtection", true, overkill::g_cfg.armour_protection);
    merge_b(g_cfg_ids.kill_pulse, "KillPulse", false, overkill::g_cfg.kill_pulse);
    merge_b(g_cfg_ids.kill_audio, "KillAudio", false, overkill::g_cfg.kill_audio);
    merge_b(g_cfg_ids.animal_dismember, "AnimalDismember", true, overkill::g_cfg.animal_dismember);
    merge_b(g_cfg_ids.seamless_slowmo, "SeamlessSlowMo", true, overkill::g_cfg.seamless_slowmo);
    merge_b(g_cfg_ids.kill_cam, "KillCam", false, overkill::g_cfg.kill_cam);
    merge_b(g_cfg_ids.fatal_cuts, "FatalCuts", true, overkill::g_cfg.fatal_cuts);
    merge_b(g_cfg_ids.dying_state, "DyingState", true, overkill::g_cfg.dying);
    merge_b(g_cfg_ids.blood_pools, "BloodPools", true, overkill::g_cfg.blood_pools);
    merge_b(g_cfg_ids.full_limbs, "FullLimbs", true, overkill::g_cfg.full_limbs);
    merge_b(g_cfg_ids.post_mortem, "PostMortem", true, overkill::g_cfg.post_mortem);
    merge_b(g_cfg_ids.keep_corpses, "KeepCorpses", false, overkill::g_cfg.keep_corpses);
    merge_b(g_cfg_ids.spare_companions, "SpareCompanions", true, overkill::g_cfg.spare_companions);
    merge_b(g_cfg_ids.spare_story, "SpareStoryCharacters", true, overkill::g_cfg.spare_story);
    merge_b(g_cfg_ids.logging, "Logging", false, overkill::g_cfg.log);
    merge_f(g_cfg_ids.dismember_chance, "DismemberChance", 100.0f, 0.0, 100.0, overkill::g_cfg.dismember_chance);
    merge_f(g_cfg_ids.damage_threshold_scale, "DamageThresholdScale", 1.0f, 0.25, 3.0, overkill::g_cfg.damage_threshold_scale);
    merge_f(g_cfg_ids.gore_seconds, "GoreSeconds", 120.0f, 0.0, 600.0, overkill::g_cfg.gore_seconds);
    merge_f(g_cfg_ids.bullet_impact_scale, "BulletImpactScale", 1.5f, 1.0, 3.0, overkill::g_cfg.bullet_impact_scale);
    merge_f(g_cfg_ids.seamless_slowmo_chance, "SeamlessSlowMoChance", 45.0f, 0.0, 100.0, overkill::g_cfg.seamless_slowmo_chance);
    merge_f(g_cfg_ids.kill_slowmo_speed, "KillSlowMoSpeed", 0.25f, 0.05, 1.0, overkill::g_cfg.slowmo_speed);
    merge_f(g_cfg_ids.slowmo_seconds, "KillSlowMoSeconds", 0.65f, 0.10, 3.0, overkill::g_cfg.slowmo_seconds);
    merge_f(g_cfg_ids.slowmo_recover, "KillSlowMoRecover", 0.25f, 0.05, 2.0, overkill::g_cfg.slowmo_recover);
    merge_f(g_cfg_ids.slowmo_cooldown, "KillSlowMoCooldown", 2.0f, 0.0, 30.0, overkill::g_cfg.slowmo_cooldown);
    merge_f(g_cfg_ids.corpse_seconds, "CorpseSeconds", 180.0f, 10.0, 900.0, overkill::g_cfg.corpse_seconds);
    merge_f(g_cfg_ids.max_corpses, "MaxCorpses", 24.0f, 1.0, 32.0, overkill::g_cfg.max_corpses);
    merge_f(g_cfg_ids.explosion_radius, "ExplosionRadius", 8.0f, 1.0, 50.0, overkill::g_cfg.explosion_radius);
    merge_f(g_cfg_ids.bleed_out_seconds, "BleedOutSeconds", 15.0f, 2.0, 120.0, overkill::g_cfg.bleed_seconds);
    merge_f(g_cfg_ids.burn_seconds, "BurnSeconds", 8.0f, 0.0, 13.0, overkill::g_cfg.burn_seconds);
    merge_f(g_cfg_ids.killcam_range, "KillCamRange", 60.0f, 10.0, 2000.0, overkill::g_cfg.killcam_range);
    g_sync.flush();
}

// Push only settings that actually changed via the VISE menu, presets, or live overkill.ini edits back to
// PengVIn's config store so PengVIn Mod Settings stays synchronized without clobbering unrelated keys.
void push_host_config(const overkill::Config& before)
{
    if (!pv::host || !pv::host->config.get_bool || !pv::host->config.set_bool ||
        !pv::host->config.get_float || !pv::host->config.set_float)
        return;
    const auto ctx = pv::host->config.ctx;
    auto sync_b = [&](uint32_t id, const char* key, bool prev, bool cur) {
        if (!id || prev == cur) return;
        if (pv::host->config.get_bool(ctx, id) != cur) pv::host->config.set_bool(ctx, id, cur);
        g_sync.set_bool(key, cur);
    };
    auto sync_f = [&](uint32_t id, const char* key, float prev, float cur, double lo, double hi) {
        if (!id || !std::isfinite(cur) || std::fabs(prev - cur) <= 1e-4f) return;
        const double clamped = std::clamp(static_cast<double>(cur), lo, hi);
        if (std::fabs(pv::host->config.get_float(ctx, id) - clamped) > 1e-4)
            pv::host->config.set_float(ctx, id, clamped);
        g_sync.set_float(key, static_cast<float>(clamped));
    };
    sync_b(g_cfg_ids.enabled, "Enabled", before.enabled, overkill::g_cfg.enabled);
    sync_b(g_cfg_ids.dismemberment, "Dismemberment", before.dismemberment, overkill::g_cfg.dismemberment);
    sync_b(g_cfg_ids.block_vanilla_cuts, "BlockVanillaCuts", before.block_vanilla_cuts, overkill::g_cfg.block_vanilla_cuts);
    sync_b(g_cfg_ids.melee_dismember, "MeleeDismember", before.melee_dismember, overkill::g_cfg.melee_dismember);
    sync_b(g_cfg_ids.blade_dismember, "BladeDismember", before.blade_dismember, overkill::g_cfg.blade_dismember);
    if (g_cfg_ids.weapon_preset && before.weapon_preset != overkill::g_cfg.weapon_preset &&
        pv::host->config.get_choice && pv::host->config.set_choice) {
        const uint32_t cur = static_cast<uint32_t>(std::clamp(overkill::g_cfg.weapon_preset, 0, 2));
        if (pv::host->config.get_choice(ctx, g_cfg_ids.weapon_preset) != cur)
            pv::host->config.set_choice(ctx, g_cfg_ids.weapon_preset, cur);
        g_sync.set_int("WeaponPreset", static_cast<int>(cur));
    }
    sync_b(g_cfg_ids.locational_trauma, "LocationalTrauma", before.locational_trauma, overkill::g_cfg.locational_trauma);
    sync_b(g_cfg_ids.accumulative_dismember, "AccumulativeDismember", before.accumulative_dismember, overkill::g_cfg.accumulative_dismember);
    sync_b(g_cfg_ids.partial_limb_damage, "PartialLimbDamage", before.partial_limb_damage, overkill::g_cfg.partial_limb_damage);
    sync_b(g_cfg_ids.arterial_bleeding, "ArterialBleeding", before.arterial_bleeding, overkill::g_cfg.arterial_bleeding);
    sync_b(g_cfg_ids.functional_maiming, "FunctionalMaiming", before.functional_maiming, overkill::g_cfg.functional_maiming);
    sync_b(g_cfg_ids.mortal_hits_only, "MortalHitsOnly", before.mortal_hits_only, overkill::g_cfg.mortal_hits_only);
    sync_b(g_cfg_ids.shot_disarms, "ShotDisarms", before.shot_disarms, overkill::g_cfg.shot_disarms);
    sync_b(g_cfg_ids.near_miss_stumbles, "NearMissStumbles", before.near_miss_stumbles, overkill::g_cfg.near_miss_stumbles);
    sync_b(g_cfg_ids.armour_protection, "ArmourProtection", before.armour_protection, overkill::g_cfg.armour_protection);
    sync_b(g_cfg_ids.kill_pulse, "KillPulse", before.kill_pulse, overkill::g_cfg.kill_pulse);
    sync_b(g_cfg_ids.kill_audio, "KillAudio", before.kill_audio, overkill::g_cfg.kill_audio);
    sync_b(g_cfg_ids.animal_dismember, "AnimalDismember", before.animal_dismember, overkill::g_cfg.animal_dismember);
    sync_b(g_cfg_ids.seamless_slowmo, "SeamlessSlowMo", before.seamless_slowmo, overkill::g_cfg.seamless_slowmo);
    sync_b(g_cfg_ids.kill_cam, "KillCam", before.kill_cam, overkill::g_cfg.kill_cam);
    sync_b(g_cfg_ids.fatal_cuts, "FatalCuts", before.fatal_cuts, overkill::g_cfg.fatal_cuts);
    sync_b(g_cfg_ids.dying_state, "DyingState", before.dying, overkill::g_cfg.dying);
    sync_b(g_cfg_ids.blood_pools, "BloodPools", before.blood_pools, overkill::g_cfg.blood_pools);
    sync_b(g_cfg_ids.full_limbs, "FullLimbs", before.full_limbs, overkill::g_cfg.full_limbs);
    sync_b(g_cfg_ids.post_mortem, "PostMortem", before.post_mortem, overkill::g_cfg.post_mortem);
    sync_b(g_cfg_ids.keep_corpses, "KeepCorpses", before.keep_corpses, overkill::g_cfg.keep_corpses);
    sync_b(g_cfg_ids.spare_companions, "SpareCompanions", before.spare_companions, overkill::g_cfg.spare_companions);
    sync_b(g_cfg_ids.spare_story, "SpareStoryCharacters", before.spare_story, overkill::g_cfg.spare_story);
    sync_b(g_cfg_ids.logging, "Logging", before.log, overkill::g_cfg.log);
    sync_f(g_cfg_ids.dismember_chance, "DismemberChance", before.dismember_chance, overkill::g_cfg.dismember_chance, 0.0, 100.0);
    sync_f(g_cfg_ids.damage_threshold_scale, "DamageThresholdScale", before.damage_threshold_scale, overkill::g_cfg.damage_threshold_scale, 0.25, 3.0);
    sync_f(g_cfg_ids.gore_seconds, "GoreSeconds", before.gore_seconds, overkill::g_cfg.gore_seconds, 0.0, 600.0);
    sync_f(g_cfg_ids.bullet_impact_scale, "BulletImpactScale", before.bullet_impact_scale, overkill::g_cfg.bullet_impact_scale, 1.0, 3.0);
    sync_f(g_cfg_ids.seamless_slowmo_chance, "SeamlessSlowMoChance", before.seamless_slowmo_chance, overkill::g_cfg.seamless_slowmo_chance, 0.0, 100.0);
    sync_f(g_cfg_ids.kill_slowmo_speed, "KillSlowMoSpeed", before.slowmo_speed, overkill::g_cfg.slowmo_speed, 0.05, 1.0);
    sync_f(g_cfg_ids.slowmo_seconds, "KillSlowMoSeconds", before.slowmo_seconds, overkill::g_cfg.slowmo_seconds, 0.10, 3.0);
    sync_f(g_cfg_ids.slowmo_recover, "KillSlowMoRecover", before.slowmo_recover, overkill::g_cfg.slowmo_recover, 0.05, 2.0);
    sync_f(g_cfg_ids.slowmo_cooldown, "KillSlowMoCooldown", before.slowmo_cooldown, overkill::g_cfg.slowmo_cooldown, 0.0, 30.0);
    sync_f(g_cfg_ids.corpse_seconds, "CorpseSeconds", before.corpse_seconds, overkill::g_cfg.corpse_seconds, 10.0, 900.0);
    sync_f(g_cfg_ids.max_corpses, "MaxCorpses", before.max_corpses, overkill::g_cfg.max_corpses, 1.0, 32.0);
    sync_f(g_cfg_ids.explosion_radius, "ExplosionRadius", before.explosion_radius, overkill::g_cfg.explosion_radius, 1.0, 50.0);
    sync_f(g_cfg_ids.bleed_out_seconds, "BleedOutSeconds", before.bleed_seconds, overkill::g_cfg.bleed_seconds, 2.0, 120.0);
    sync_f(g_cfg_ids.burn_seconds, "BurnSeconds", before.burn_seconds, overkill::g_cfg.burn_seconds, 0.0, 13.0);
    sync_f(g_cfg_ids.killcam_range, "KillCamRange", before.killcam_range, overkill::g_cfg.killcam_range, 10.0, 2000.0);
    g_sync.flush();
}

void register_host_config(const pv::Host* host)
{
    if (!host || !host->config.register_bool || !host->config.register_float) return;
    const auto ctx = host->config.ctx;
    auto reg_b = [&](std::string_view key, std::string_view label, std::string_view desc, bool def, uintptr_t slot) {
        return host->config.register_bool(ctx, tv(key), tv(label), tv(desc), def, on_bool_change, slot);
    };
    auto reg_f = [&](std::string_view key, std::string_view label, std::string_view desc, double def,
                     double lo, double hi, double step, uintptr_t slot) {
        return host->config.register_float(ctx, tv(key), tv(label), tv(desc), def, lo, hi, step, on_float_change, slot);
    };
    g_cfg_ids.enabled = reg_b("enabled", "Enable Brutal Overkill", "Master switch for dismemberment, locational trauma, bleed-out, and kill slow-mo.", true, 0);
    g_cfg_ids.dismemberment = reg_b("dismemberment", "Enable dismemberment", "Turn off to let Enhanced Gore or other gore mods handle dismemberment while keeping slow-mo, maiming, and bleed-out.", true, 19);
    g_cfg_ids.block_vanilla_cuts = reg_b("block_vanilla_cuts", "Block vanilla bullet cuts when off", "Only applies when Enable dismemberment is off. Keep off to let Enhanced Gore or other gore mods run untouched.", false, 20);
    g_cfg_ids.melee_dismember = reg_b("melee_dismember", "Blunt / pistol-whip dismemberment", "Off stops pistol-whips and punches from blowing off heads.", false, 10);
    g_cfg_ids.blade_dismember = reg_b("blade_dismember", "Blade dismemberment", "Allow knives and bladed weapons to sever limbs.", true, 11);
    if (host->config.register_choice) {
        static const pv::Text kPresetOptions[3] = {tv("Realistic"), tv("Balanced"), tv("Overkill")};
        g_cfg_ids.weapon_preset = host->config.register_choice(
            ctx, tv("weapon_preset"), tv("Weapon caliber preset"),
            tv("Realistic: strict calibers. Balanced: punchy default. Overkill: maximum carnage."),
            kPresetOptions, 3, 1, on_choice_change, 0);
    }
    g_cfg_ids.dismember_chance = reg_f("dismember_chance", "Dismemberment chance (%)", "Global multiplier on qualifying cut probability (0-100%).", 100.0, 0.0, 100.0, 5.0, 4);
    g_cfg_ids.damage_threshold_scale = reg_f("damage_threshold_scale", "Damage threshold scale", "Higher = heavier hits needed to sever (0.25x-3.0x).", 1.0, 0.25, 3.0, 0.05, 5);
    g_cfg_ids.locational_trauma = reg_b("locational_trauma", "Locational trauma staging", "Per-zone layered wounds, trauma buildup, and multi-zone blast damage.", true, 22);
    g_cfg_ids.accumulative_dismember = reg_b("accumulative_dismember", "Accumulative limb severing", "Repeated hits to the same limb escalate from mangled fracture to full sever.", true, 23);
    g_cfg_ids.partial_limb_damage = reg_b("partial_limb_damage", "Compound fractures & head blasts", "Engine mangled limbs (non-fatal bone breaks), heavy head blasts, and charred gore.", true, 24);
    g_cfg_ids.arterial_bleeding = reg_b("arterial_bleeding", "Arterial bleeding & blood trails", "Bone-tracked bleeding wounds, directional exit splatters, and crawling blood trails.", true, 25);
    g_cfg_ids.functional_maiming = reg_b("functional_maiming", "Functional maiming", "Arm trauma disarms/ruins aim; leg trauma cripples movement; head hits knock props off.", true, 26);
    g_cfg_ids.mortal_hits_only = reg_b("mortal_hits_only", "Head & heart only instant kills", "Only head and heart shots kill instantly; other lethal hits drop victims to bleed out.", true, 27);
    g_cfg_ids.shot_disarms = reg_b("shot_disarms", "Animated hand-shot disarms", "Let armed enemies lose one-handed or last weapons when shot. Raises the disarm chance to at least 80%.", false, 29);
    g_cfg_ids.near_miss_stumbles = reg_b("near_miss_stumbles", "Near-miss stumbles", "Raise the chance of armed enemies stumbling when shot at to at least 50%. The title controls the cooldown.", false, 30);
    g_cfg_ids.armour_protection = reg_b("armour_protection", "Armour absorbs trauma", "Intact armour reduces firearm trauma on the covered zone and blocks fractures and severing there.", true, 31);
    g_cfg_ids.kill_pulse = reg_b("kill_pulse", "Crimson kill pulse", "Brief red lens effect on Kill Cam and seamless slow-mo. Yields to existing grading.", false, 32);
    g_cfg_ids.kill_audio = reg_b("kill_audio", "Kill Cam impact audio", "Play the built-in head or body cue when Kill Cam or seamless slow-mo starts.", false, 33);
    g_cfg_ids.animal_dismember = reg_b("animal_dismember", "Animal attack dismemberment", "Predators (alligators, cougars, dogs) tear off grabbed limbs on release.", true, 28);
    g_cfg_ids.gore_seconds = reg_f("gore_seconds", "Loose gore lifetime (s)", "Seconds fingers, skull, brain, eyes, and bones remain on the ground (0 = vanilla, up to 600 s).", 120.0, 0.0, 600.0, 15.0, 20);
    g_cfg_ids.bullet_impact_scale = reg_f("bullet_impact_scale", "Bullet impact blood scale", "Multiplier on built-in bullet impact blood spray/mist (1.0x-3.0x).", 1.5, 1.0, 3.0, 0.1, 21);
    g_cfg_ids.seamless_slowmo = reg_b("seamless_slowmo", "Seamless kill slow-mo", "Smooth slow-mo on kills without moving the camera (Kill Cam off).", true, 12);
    g_cfg_ids.seamless_slowmo_chance = reg_f("seamless_slowmo_chance", "Seamless slow-mo chance (%)", "Chance for eligible kills to trigger seamless slow-mo (0-100%).", 45.0, 0.0, 100.0, 5.0, 14);
    g_cfg_ids.kill_cam = reg_b("kill_cam", "Kill Cam", "Cinematic slow-mo camera on qualifying kills.", false, 1);
    g_cfg_ids.kill_slowmo_speed = reg_f("kill_slowmo_speed", "Slow-mo speed", "Time scale during kill slow motion (0.05-1.0).", 0.25, 0.05, 1.0, 0.05, 3);
    g_cfg_ids.slowmo_seconds = reg_f("slowmo_seconds", "Slow-mo duration (s)", "Seconds held in kill slow-mo before easing back (0.1-3.0 s).", 0.65, 0.10, 3.0, 0.05, 15);
    g_cfg_ids.slowmo_recover = reg_f("slowmo_recover", "Slow-mo recovery (s)", "Seconds to ease smoothly back to normal speed (0.05-2.0 s).", 0.25, 0.05, 2.0, 0.05, 16);
    g_cfg_ids.slowmo_cooldown = reg_f("slowmo_cooldown", "Slow-mo cooldown (s)", "Delay after recovery before another kill slow-mo (0-30 s).", 2.0, 0.0, 30.0, 0.25, 17);
    g_cfg_ids.fatal_cuts = reg_b("fatal_cuts", "Fatal cuts", "Losing a head kills instantly; losing a limb causes bleed-out.", true, 2);
    g_cfg_ids.dying_state = reg_b("dying_state", "Injured dying state", "Maimed peds crawl and writhe instead of going limp.", true, 3);
    g_cfg_ids.blood_pools = reg_b("blood_pools", "Blood pools", "Spawn blood pools under dismembered and bleeding-out peds.", true, 4);
    g_cfg_ids.full_limbs = reg_b("full_limbs", "Full limb bullet cuts", "Allow gunshots to sever entire hit limbs.", true, 5);
    g_cfg_ids.post_mortem = reg_b("post_mortem", "Post-mortem cuts", "Allow dismembering bodies after death.", true, 6);
    g_cfg_ids.keep_corpses = reg_b("keep_corpses", "Keep ambient corpses", "Retain nearby ambient corpses longer before engine cleanup.", false, 18);
    g_cfg_ids.corpse_seconds = reg_f("corpse_seconds", "Corpse retention (s)", "Seconds to retain ambient corpses within 80 m (10-900 s).", 180.0, 10.0, 900.0, 15.0, 18);
    g_cfg_ids.max_corpses = reg_f("max_corpses", "Max retained corpses", "Maximum ambient corpses retained at once (1-32).", 24.0, 1.0, 32.0, 1.0, 19);
    g_cfg_ids.spare_companions = reg_b("spare_companions", "Spare companions", "Protect Lucia, Jason, and group members.", true, 7);
    g_cfg_ids.spare_story = reg_b("spare_story", "Spare story characters", "Protect persistent story characters.", true, 8);
    g_cfg_ids.explosion_radius = reg_f("explosion_radius", "Explosion radius (m)", "Max distance in metres for explosion dismemberment.", 8.0, 1.0, 50.0, 0.5, 0);
    g_cfg_ids.bleed_out_seconds = reg_f("bleed_out_seconds", "Bleed-out duration (s)", "Seconds a maimed ped takes to bleed out.", 15.0, 2.0, 120.0, 1.0, 1);
    g_cfg_ids.burn_seconds = reg_f("burn_seconds", "Burn death duration (s)", "Seconds burning NPCs stay alive before dying (0 = vanilla ~3-4 s, max 13 s engine cap).", 8.0, 0.0, 13.0, 1.0, 22);
    g_cfg_ids.killcam_range = reg_f("killcam_range", "Slow-mo / Kill Cam range (m)", "Max distance for driving, explosion, and bleed-out slow-mo.", 60.0, 10.0, 2000.0, 5.0, 2);
    g_cfg_ids.logging = reg_b("logging", "Verbose logging", "Log cuts, slow-mo, and bleed-outs to the mod log.", false, 9);
}

void on_host_preset_synced(int preset)
{
    g_sync.set_int("WeaponPreset", std::clamp(preset, 0, 2));
    g_sync.flush();
}

// Once the player is in the world: the first time Overkill may call the game.
void on_tick(uintptr_t, uint32_t, double dt, bool player_ready)
{
    static enum { Waiting, Running, Off } state = Waiting;
    if (state == Waiting && player_ready) {
        state = overkill::start(&g_vise, 0, g_ini_path.c_str(), false) ? Running : Off;
        if (state == Off) {
            constexpr std::string_view why = "Overkill is off: see its log";
            pv::host->toast(pv::host->ctx, {why.data(), why.size()}, 6000);
        }
    }
    if (state == Running) {
        static bool suspended = false;
        if (!player_ready) {
            if (!suspended) {
                overkill::restore_reactions();
                overkill::slowmo::stop();
                overkill::mortal_hook::disable();
                overkill::g_settle_until = overkill::g_time + 3.0;
                suspended = true;
            }
            return;
        }
        suspended = false;
        overkill::tick(dt);
    }
}

void on_shutdown(uintptr_t) { overkill::stop(); }
} // namespace

extern "C" VISE_PLUGIN_EXPORT bool pengvin_mod_entry(const pv::Host* host, Callbacks* callbacks)
{
    if (!host || !callbacks || host->abi_version != pv::kAbiVersion || host->size < sizeof(pv::Host) ||
        callbacks->size < sizeof(Callbacks))
        return false;
    pv::host = host;
    init_ini_path(host);
    register_host_config(host);
    overkill::g_host_settings = reconcile_host_config; // 3-way merge between PengVIn settings and overkill.ini on startup
    overkill::g_sync_host_settings = push_host_config; // VISE menu / preset edits sync back to PengVIn's settings
    overkill::g_on_host_preset_synced = on_host_preset_synced;
    g_vise.size = sizeof g_vise;
    g_vise.abi_major = VISE_ABI_MAJOR;
    g_vise.abi_minor = VISE_ABI_MINOR;
    g_vise.log = write_log;
    g_vise.query_capability = query_capability;
    g_vise.invoke_native = invoke_native;
    callbacks->tick = on_tick;
    callbacks->shutdown = on_shutdown;
    return true;
}
