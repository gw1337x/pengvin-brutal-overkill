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
    uint32_t melee_dismember = 0;
    uint32_t blade_dismember = 0;
    uint32_t realistic_weapons = 0;
    uint32_t dismember_chance = 0;
    uint32_t damage_threshold_scale = 0;
    uint32_t brutal_fistfights = 0;
    uint32_t melee_training = 0;
    uint32_t melee_facial_injuries = 0;
    uint32_t melee_blood_pools = 0;
    uint32_t melee_start_scale = 0;
    uint32_t melee_step_pct = 0;
    uint32_t melee_max_pct = 0;
    uint32_t melee_reset_ms = 0;
    uint32_t melee_hitstop = 0;
    uint32_t hitstop_strong_only = 0;
    uint32_t hitstop_strong_threshold = 0;
    uint32_t hitstop_duration_ms = 0;
    uint32_t hitstop_scale_pct = 0;
    uint32_t hitstop_cooldown_ms = 0;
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
    case 13: apply(overkill::g_cfg.brutal_fistfights, "BrutalFistfights"); break;
    case 14: apply(overkill::g_cfg.melee_hitstop, "MeleeHitstop"); break;
    case 15: apply(overkill::g_cfg.melee_training, "MeleeTraining"); break;
    case 16: apply(overkill::g_cfg.melee_facial_injuries, "MeleeFacialInjuries"); break;
    case 17: apply(overkill::g_cfg.hitstop_strong_only, "HitstopStrongOnly"); break;
    case 18: apply(overkill::g_cfg.keep_corpses, "KeepCorpses"); break;
    case 19: apply(overkill::g_cfg.dismemberment, "Dismemberment"); break;
    case 20: apply(overkill::g_cfg.melee_blood_pools, "MeleeBloodPools"); break;
    case 21:
        // Apply on the game thread once started (and persist + update sync baseline only after overkill.ini is open).
        if (overkill::g_started.load(std::memory_order_acquire)) {
            overkill::g_pending_realistic.store(value ? 1 : 0, std::memory_order_release);
        }
        break;
    default: break;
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
    case 6: apply(overkill::g_cfg.melee_start_scale, "MeleeStartScale", 0.0, 1.0); break;
    case 7: apply(overkill::g_cfg.melee_step_pct, "MeleeStepPct", 0.0, 100.0); break;
    case 8: apply(overkill::g_cfg.melee_max_pct, "MeleeMaxPct", 1.0, 100.0); break;
    case 9: apply(overkill::g_cfg.melee_reset_ms, "MeleeResetMs", 500.0, 10000.0); break;
    case 10: apply(overkill::g_cfg.hitstop_duration_ms, "HitstopDurationMs", 10.0, 150.0); break;
    case 11: apply(overkill::g_cfg.hitstop_scale_pct, "HitstopScalePct", 5.0, 90.0); break;
    case 12: apply(overkill::g_cfg.hitstop_cooldown_ms, "HitstopCooldownMs", 0.0, 2000.0); break;
    case 13: apply(overkill::g_cfg.hitstop_strong_threshold, "HitstopStrongThreshold", 1.0, 100.0); break;
    case 14: apply(overkill::g_cfg.seamless_slowmo_chance, "SeamlessSlowMoChance", 0.0, 100.0); break;
    case 15: apply(overkill::g_cfg.slowmo_seconds, "KillSlowMoSeconds", 0.10, 3.0); break;
    case 16: apply(overkill::g_cfg.slowmo_recover, "KillSlowMoRecover", 0.05, 2.0); break;
    case 17: apply(overkill::g_cfg.slowmo_cooldown, "KillSlowMoCooldown", 0.0, 30.0); break;
    case 18: apply(overkill::g_cfg.corpse_seconds, "CorpseSeconds", 10.0, 900.0); break;
    case 19: apply(overkill::g_cfg.max_corpses, "MaxCorpses", 1.0, 32.0); break;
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
    const bool prev_realistic = overkill::g_cfg.realistic_weapons;
    const bool base_realistic = g_sync.get_bool("RealisticWeapons", false);
    merge_b(g_cfg_ids.enabled, "Enabled", true, overkill::g_cfg.enabled);
    merge_b(g_cfg_ids.dismemberment, "Dismemberment", true, overkill::g_cfg.dismemberment);
    merge_b(g_cfg_ids.melee_dismember, "MeleeDismember", false, overkill::g_cfg.melee_dismember);
    merge_b(g_cfg_ids.blade_dismember, "BladeDismember", true, overkill::g_cfg.blade_dismember);
    merge_b(g_cfg_ids.realistic_weapons, "RealisticWeapons", false, overkill::g_cfg.realistic_weapons);
    if (overkill::g_cfg.realistic_weapons != base_realistic || overkill::g_cfg.realistic_weapons != prev_realistic)
        overkill::apply_realistic_weapons(overkill::g_cfg.realistic_weapons, false);
    merge_b(g_cfg_ids.seamless_slowmo, "SeamlessSlowMo", true, overkill::g_cfg.seamless_slowmo);
    merge_b(g_cfg_ids.brutal_fistfights, "BrutalFistfights", true, overkill::g_cfg.brutal_fistfights);
    merge_b(g_cfg_ids.melee_training, "MeleeTraining", false, overkill::g_cfg.melee_training);
    merge_b(g_cfg_ids.melee_facial_injuries, "MeleeFacialInjuries", true, overkill::g_cfg.melee_facial_injuries);
    merge_b(g_cfg_ids.melee_blood_pools, "MeleeBloodPools", false, overkill::g_cfg.melee_blood_pools);
    merge_b(g_cfg_ids.melee_hitstop, "MeleeHitstop", true, overkill::g_cfg.melee_hitstop);
    merge_b(g_cfg_ids.hitstop_strong_only, "HitstopStrongOnly", true, overkill::g_cfg.hitstop_strong_only);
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
    merge_f(g_cfg_ids.melee_start_scale, "MeleeStartScale", 0.25f, 0.0, 1.0, overkill::g_cfg.melee_start_scale);
    merge_f(g_cfg_ids.melee_step_pct, "MeleeStepPct", 5.0f, 0.0, 100.0, overkill::g_cfg.melee_step_pct);
    merge_f(g_cfg_ids.melee_max_pct, "MeleeMaxPct", 100.0f, 1.0, 100.0, overkill::g_cfg.melee_max_pct);
    merge_f(g_cfg_ids.melee_reset_ms, "MeleeResetMs", 3500.0f, 500.0, 10000.0, overkill::g_cfg.melee_reset_ms);
    merge_f(g_cfg_ids.hitstop_duration_ms, "HitstopDurationMs", 30.0f, 10.0, 150.0, overkill::g_cfg.hitstop_duration_ms);
    merge_f(g_cfg_ids.hitstop_scale_pct, "HitstopScalePct", 25.0f, 5.0, 90.0, overkill::g_cfg.hitstop_scale_pct);
    merge_f(g_cfg_ids.hitstop_cooldown_ms, "HitstopCooldownMs", 400.0f, 0.0, 2000.0, overkill::g_cfg.hitstop_cooldown_ms);
    merge_f(g_cfg_ids.hitstop_strong_threshold, "HitstopStrongThreshold", 20.0f, 1.0, 100.0, overkill::g_cfg.hitstop_strong_threshold);
    merge_f(g_cfg_ids.seamless_slowmo_chance, "SeamlessSlowMoChance", 45.0f, 0.0, 100.0, overkill::g_cfg.seamless_slowmo_chance);
    merge_f(g_cfg_ids.kill_slowmo_speed, "KillSlowMoSpeed", 0.25f, 0.05, 1.0, overkill::g_cfg.slowmo_speed);
    merge_f(g_cfg_ids.slowmo_seconds, "KillSlowMoSeconds", 0.65f, 0.10, 3.0, overkill::g_cfg.slowmo_seconds);
    merge_f(g_cfg_ids.slowmo_recover, "KillSlowMoRecover", 0.25f, 0.05, 2.0, overkill::g_cfg.slowmo_recover);
    merge_f(g_cfg_ids.slowmo_cooldown, "KillSlowMoCooldown", 2.0f, 0.0, 30.0, overkill::g_cfg.slowmo_cooldown);
    merge_f(g_cfg_ids.corpse_seconds, "CorpseSeconds", 180.0f, 10.0, 900.0, overkill::g_cfg.corpse_seconds);
    merge_f(g_cfg_ids.max_corpses, "MaxCorpses", 24.0f, 1.0, 32.0, overkill::g_cfg.max_corpses);
    merge_f(g_cfg_ids.explosion_radius, "ExplosionRadius", 8.0f, 1.0, 50.0, overkill::g_cfg.explosion_radius);
    merge_f(g_cfg_ids.bleed_out_seconds, "BleedOutSeconds", 15.0f, 2.0, 120.0, overkill::g_cfg.bleed_seconds);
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
    sync_b(g_cfg_ids.melee_dismember, "MeleeDismember", before.melee_dismember, overkill::g_cfg.melee_dismember);
    sync_b(g_cfg_ids.blade_dismember, "BladeDismember", before.blade_dismember, overkill::g_cfg.blade_dismember);
    sync_b(g_cfg_ids.realistic_weapons, "RealisticWeapons", before.realistic_weapons, overkill::g_cfg.realistic_weapons);
    sync_b(g_cfg_ids.seamless_slowmo, "SeamlessSlowMo", before.seamless_slowmo, overkill::g_cfg.seamless_slowmo);
    sync_b(g_cfg_ids.brutal_fistfights, "BrutalFistfights", before.brutal_fistfights, overkill::g_cfg.brutal_fistfights);
    sync_b(g_cfg_ids.melee_training, "MeleeTraining", before.melee_training, overkill::g_cfg.melee_training);
    sync_b(g_cfg_ids.melee_facial_injuries, "MeleeFacialInjuries", before.melee_facial_injuries, overkill::g_cfg.melee_facial_injuries);
    sync_b(g_cfg_ids.melee_blood_pools, "MeleeBloodPools", before.melee_blood_pools, overkill::g_cfg.melee_blood_pools);
    sync_b(g_cfg_ids.melee_hitstop, "MeleeHitstop", before.melee_hitstop, overkill::g_cfg.melee_hitstop);
    sync_b(g_cfg_ids.hitstop_strong_only, "HitstopStrongOnly", before.hitstop_strong_only, overkill::g_cfg.hitstop_strong_only);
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
    sync_f(g_cfg_ids.melee_start_scale, "MeleeStartScale", before.melee_start_scale, overkill::g_cfg.melee_start_scale, 0.0, 1.0);
    sync_f(g_cfg_ids.melee_step_pct, "MeleeStepPct", before.melee_step_pct, overkill::g_cfg.melee_step_pct, 0.0, 100.0);
    sync_f(g_cfg_ids.melee_max_pct, "MeleeMaxPct", before.melee_max_pct, overkill::g_cfg.melee_max_pct, 1.0, 100.0);
    sync_f(g_cfg_ids.melee_reset_ms, "MeleeResetMs", before.melee_reset_ms, overkill::g_cfg.melee_reset_ms, 500.0, 10000.0);
    sync_f(g_cfg_ids.hitstop_duration_ms, "HitstopDurationMs", before.hitstop_duration_ms, overkill::g_cfg.hitstop_duration_ms, 10.0, 150.0);
    sync_f(g_cfg_ids.hitstop_scale_pct, "HitstopScalePct", before.hitstop_scale_pct, overkill::g_cfg.hitstop_scale_pct, 5.0, 90.0);
    sync_f(g_cfg_ids.hitstop_cooldown_ms, "HitstopCooldownMs", before.hitstop_cooldown_ms, overkill::g_cfg.hitstop_cooldown_ms, 0.0, 2000.0);
    sync_f(g_cfg_ids.hitstop_strong_threshold, "HitstopStrongThreshold", before.hitstop_strong_threshold, overkill::g_cfg.hitstop_strong_threshold, 1.0, 100.0);
    sync_f(g_cfg_ids.seamless_slowmo_chance, "SeamlessSlowMoChance", before.seamless_slowmo_chance, overkill::g_cfg.seamless_slowmo_chance, 0.0, 100.0);
    sync_f(g_cfg_ids.kill_slowmo_speed, "KillSlowMoSpeed", before.slowmo_speed, overkill::g_cfg.slowmo_speed, 0.05, 1.0);
    sync_f(g_cfg_ids.slowmo_seconds, "KillSlowMoSeconds", before.slowmo_seconds, overkill::g_cfg.slowmo_seconds, 0.10, 3.0);
    sync_f(g_cfg_ids.slowmo_recover, "KillSlowMoRecover", before.slowmo_recover, overkill::g_cfg.slowmo_recover, 0.05, 2.0);
    sync_f(g_cfg_ids.slowmo_cooldown, "KillSlowMoCooldown", before.slowmo_cooldown, overkill::g_cfg.slowmo_cooldown, 0.0, 30.0);
    sync_f(g_cfg_ids.corpse_seconds, "CorpseSeconds", before.corpse_seconds, overkill::g_cfg.corpse_seconds, 10.0, 900.0);
    sync_f(g_cfg_ids.max_corpses, "MaxCorpses", before.max_corpses, overkill::g_cfg.max_corpses, 1.0, 32.0);
    sync_f(g_cfg_ids.explosion_radius, "ExplosionRadius", before.explosion_radius, overkill::g_cfg.explosion_radius, 1.0, 50.0);
    sync_f(g_cfg_ids.bleed_out_seconds, "BleedOutSeconds", before.bleed_seconds, overkill::g_cfg.bleed_seconds, 2.0, 120.0);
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
    g_cfg_ids.enabled = reg_b("enabled", "Enable Brutal Overkill", "Master switch for dismemberment, slow-mo, and fistfights.", true, 0);
    g_cfg_ids.dismemberment = reg_b("dismemberment", "Enable dismemberment", "Turn off to disable limb/explosion dismemberment while keeping Brutal Fistfights and slow-mo.", true, 19);
    g_cfg_ids.melee_dismember = reg_b("melee_dismember", "Blunt / pistol-whip dismemberment", "Off stops pistol-whips and punches from blowing off heads.", false, 10);
    g_cfg_ids.blade_dismember = reg_b("blade_dismember", "Blade dismemberment", "Allow knives and bladed weapons to sever limbs.", true, 11);
    g_cfg_ids.realistic_weapons = reg_b("realistic_weapons", "Realistic caliber preset", "On: Realistic Weapons (no handgun/SMG limb cuts). Off: default weapon tuning.", false, 21);
    g_cfg_ids.dismember_chance = reg_f("dismember_chance", "Dismemberment chance (%)", "Chance for qualifying hits to sever a limb (0-100%).", 100.0, 0.0, 100.0, 5.0, 4);
    g_cfg_ids.damage_threshold_scale = reg_f("damage_threshold_scale", "Damage threshold scale", "Higher = heavier hits needed to sever (0.25x-3.0x).", 1.0, 0.25, 3.0, 0.05, 5);
    g_cfg_ids.brutal_fistfights = reg_b("brutal_fistfights", "Brutal fistfights", "Punches start lighter and ramp up so fistfights last longer.", true, 13);
    g_cfg_ids.melee_training = reg_b("melee_training", "Fistfight training mode", "Sparring mode: heavily reduces melee damage for you and NPCs.", false, 15);
    g_cfg_ids.melee_facial_injuries = reg_b("melee_facial_injuries", "Progressive facial injuries", "Stack bruising and head blood decals as fistfights go on.", true, 16);
    g_cfg_ids.melee_blood_pools = reg_b("melee_blood_pools", "Fistfight ground blood splats", "Optional small non-growing ground blood splats during prolonged fistfights.", false, 20);
    g_cfg_ids.melee_start_scale = reg_f("melee_start_scale", "Fistfight starting damage", "Initial melee damage fraction before combo ramp (0.0-1.0).", 0.25, 0.0, 1.0, 0.05, 6);
    g_cfg_ids.melee_step_pct = reg_f("melee_step_pct", "Fistfight ramp step (%)", "Damage percentage added per landed melee strike (0-100%).", 5.0, 0.0, 100.0, 1.0, 7);
    g_cfg_ids.melee_max_pct = reg_f("melee_max_pct", "Fistfight damage cap (%)", "Maximum melee damage percentage at full ramp (1-100%).", 100.0, 1.0, 100.0, 5.0, 8);
    g_cfg_ids.melee_reset_ms = reg_f("melee_reset_ms", "Fistfight combo reset (ms)", "Pause without hits before combo ramp resets (500-10000 ms).", 3500.0, 500.0, 10000.0, 250.0, 9);
    g_cfg_ids.melee_hitstop = reg_b("melee_hitstop", "Melee impact hit-stop", "Brief slow-mo punch impact without losing control.", true, 14);
    g_cfg_ids.hitstop_duration_ms = reg_f("hitstop_duration_ms", "Hit-stop duration (ms)", "Hold length before brief ease-out (10-150 ms).", 30.0, 10.0, 150.0, 5.0, 10);
    g_cfg_ids.hitstop_scale_pct = reg_f("hitstop_scale_pct", "Hit-stop speed (%)", "Simulation speed during melee hit-stop (5-90%).", 25.0, 5.0, 90.0, 5.0, 11);
    g_cfg_ids.hitstop_cooldown_ms = reg_f("hitstop_cooldown_ms", "Hit-stop cooldown (ms)", "Minimum time between melee hit-stop pulses (0-2000 ms).", 400.0, 0.0, 2000.0, 25.0, 12);
    g_cfg_ids.hitstop_strong_only = reg_b("hitstop_strong_only", "Hit-stop strong hits only", "Trigger hit-stop only when raw melee hit meets threshold.", true, 17);
    g_cfg_ids.hitstop_strong_threshold = reg_f("hitstop_strong_threshold", "Strong hit threshold", "Minimum pre-refund melee damage for strong hit-stop (1-100).", 20.0, 1.0, 100.0, 5.0, 13);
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
    g_cfg_ids.killcam_range = reg_f("killcam_range", "Slow-mo / Kill Cam range (m)", "Max distance for driving, explosion, and bleed-out slow-mo.", 60.0, 10.0, 2000.0, 5.0, 2);
    g_cfg_ids.logging = reg_b("logging", "Verbose logging", "Log cuts, slow-mo, and bleed-outs to the mod log.", false, 9);
}

void on_host_preset_synced(bool realistic)
{
    g_sync.set_bool("RealisticWeapons", realistic);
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
    if (state == Running) overkill::tick(dt);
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
