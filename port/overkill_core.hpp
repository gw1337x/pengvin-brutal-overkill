// Modified by gw1337x, 2026-12-21: this is the Brutal Overkill fork of WinterMeat's Overkill 1.3.0 (GPL-3.0-only).
// Changes: pistol-whip and bare-fist detection, blunt/blade dismemberment switches, dismemberment chance and damage
// threshold scale, seamless kill slow motion, Brutal Fistfights (melee damage ramp, hit-stop, blood), live host settings.
//
// Overkill core: shared by the standalone overkill.asi and by plugins that bundle it
// (Quicksilver World Controls). GTA VI 1.0.2.1, VISE.
//
// Any ped that loses a large share of its health in one hit has the part that was hit
// cut off through the game's own dismemberment manager: a headshot takes the head, a
// hit on an arm or leg takes that limb. Direct explosions and crushing explosion or
// vehicle hits to the torso tear the whole body apart.
//
// Detection: every tick, walk the game's ped pool and compare each ped's health with
// the previous tick. A big one-tick drop is classified (explosion nearby, vehicle
// damage flag, anything else) and the hit bone is read with GET_PED_LAST_DAMAGE_BONE.
//
// Game ABI (dismemberment request layout, manager, ped pool, handle conversion) comes
// from fxceless/bbc-mods' chainsaw research, as verified in Quicksilver World Controls.
//
// Use:  overkill::start(host, image_base, ini_path, bundled)   once, at plugin init
//       overkill::tick(dt)                                     every VISE script tick
//       overkill::stop()                                       at plugin shutdown
// A bundled copy stands down while the standalone overkill.asi is loaded.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <type_traits>

#include "overkill_os.hpp"
#include "vise.hpp"
#include "vise_natives.hpp"
#ifdef _WIN32
#include "kerosene_abi.h"
#pragma comment(lib, "user32.lib") // the setup guide reads the keyboard
#endif
#include "vise_game.hpp"

// ------------------------------------------------------------------ gore API (C ABI)
// Other plugins hand a ped to Overkill's gore through overkill_gore_get_v1(), exported by every module that
// builds Overkill (OVERKILL_EXPORT_GORE_API below). Only the copy that is running answers; the others return
// NULL. Find it with GetProcAddress on each loaded module and use the first non-NULL table, or, in a plugin that
// bundles this file, just call overkill::bite(), which finds the running copy itself.
#ifndef OVERKILL_GORE_API_V1
#define OVERKILL_GORE_API_V1
extern "C" {
typedef struct OverkillHandle { uint64_t lo, hi; } OverkillHandle;   // same layout as vise::NativeHandle
typedef struct OverkillVec3 { float x, y, z; } OverkillVec3;         // same layout as vise::Vec3
enum { OVERKILL_BITE_KILL = 1u << 0 };                               // kill the ped (a tick later) if anything was cut
typedef struct OverkillGoreV1 {
    uint32_t size;    // sizeof(OverkillGoreV1)
    uint32_t version; // 1
    // Tear the parts of `ped` (a human NPC; never the player) whose bones lie within `radius` m of `at` off; the
    // torso, pelvis or root in reach bursts the whole body. Then the usual aftermath (blood pools, dying and
    // bleeding out, death for a lost head or a burst), and Overkill's damage scan leaves the ped alone for 1.5 s.
    // `attacker` may be NULL or not a ped. Returns the limb mask cut (> 0); 0 = nothing cut or refused (Overkill
    // off, not a human NPC, nothing left in reach); < 0 = the dismemberment request is unavailable or faulted.
    // Call from a VISE script tick (the game thread) only.
    int64_t(VISE_CALL* bite)(const OverkillHandle* ped, const OverkillHandle* attacker, const OverkillVec3* at, float radius,
                             uint32_t flags);
} OverkillGoreV1;
typedef const OverkillGoreV1*(VISE_CALL* OverkillGoreGetV1)(void);
}
#endif

namespace overkill {

inline constexpr const char* kVersion = "1.1.7 (Brutal Overkill, based on Overkill 1.3.0)";

namespace {

// ------------------------------------------------------------------ state

vise::Host g_host{nullptr};
vise::game::NativeInvoker g_inv;
uintptr_t g_base = 0;
double g_time = 0;
char g_ini[os::kPathMax] = {};
const char* g_section = "overkill"; // ini section read and written: the live settings, or a preset

// kill cam kinds, in Config::cam_on / cam_chance order (ini keys KillCam<Kind> and KillCam<Kind>Chance)
enum KillKind { KillDriving, KillHeadshot, KillGunshot, KillExplosion, KillBleedOut };
constexpr const char* kKillKinds[5] = {"Driving", "Headshot", "Gunshot", "Explosion", "BleedOut"};
// How the advanced kill cam gets from your view to the victim. Kills past kAlwaysZoomFrom always zoom.
enum Approach { ApproachAuto, ApproachFly, ApproachZoom, ApproachCut };
constexpr const char* kApproachKeys[4] = {"Auto", "Fly", "Zoom", "Cut"};
constexpr float kAlwaysZoomFrom = 200.f;
constexpr const char* kKillNames[5] = {"driving", "headshot", "gunshot", "explosion", "bleed-out"};

struct Config {
    bool enabled = true;
    bool dismemberment = true;   // master switch for limb/explosion dismemberment (off = Brutal Fistfights / slow-mo only)
    bool explosions = true;
    bool vehicles = true;
    bool gunshots = true;        // gunshots and any other cause
    float share = 0.5f;          // fraction of max health lost in one tick
    float explosion_radius = 8.f;
    float burst_radius = 3.f;     // explosion this close = direct hit, whole body goes
    bool fatal_cuts = true;     // head or burst: instant death; leg: drop and bleed out
    float bleed_seconds = 15.f; // how long someone who lost a leg takes to bleed out
    bool blood_pools = true;    // pool blood on the floor where bodies land
    int blood_amount = 6;       // pools per whole-body burst (limb cuts get fewer)
    bool dying = true;          // maimed or badly hurt peds go down into the game's dying state (crawl, bleed out)
    float survive_small = 100.f; // % chance someone who loses a hand or a foot lives on, down and writhing
    float survive_large = 0.f;   // % chance someone who loses a forearm, calf, whole arm or whole leg lives on
    bool spare_companions = true; // your partner (Lucia or Jason) and peds in your group are left alone
    bool spare_story = true;      // story characters (the game's persistent characters, and anyone it won't let die)
    int dying_level = 5;        // injury level held while dying (0..6)
    float slowmo_speed = .25f;
    float slowmo_seconds = .65f;
    float slowmo_recover = .25f;
    float slowmo_cooldown = 2.0f;
    float seamless_slowmo_chance = 45.f;  // % chance for seamless kill slow-mo when KillCam is off (0..100)
    float killcam_range = 60.f;  // metres; kills further away do not count (gunshot kills: no limit)
    bool kill_cam = false;       // kill cam: your kills slow the game and a camera watches the victim die (off: seamless_slowmo)
    float killcam_seconds = 1.5f; // how long the kill cam holds (slow motion lasts at least this long)
    // which kills set it off, and how likely (percent): driving, headshot, other gunshot, explosion, bleed-out
    bool cam_on[5] = {true, true, true, true, false};
    float cam_chance[5] = {85.f, 100.f, 60.f, 85.f, 50.f};
    float cam_seconds[5] = {1.5f, 1.5f, 1.5f, 1.5f, 1.5f}; // how long it lingers, per kind
    // advanced kill cam: time freezes at the kill, the camera flies to the victim, then it plays in slow motion
    bool cam_adv[5] = {false, true, false, false, false};
    float adv_long_from = 100.f; // m; past this (0 = never) time stays frozen while the view zooms to them and their area loads
    int cam_approach[5] = {ApproachAuto, ApproachAuto, ApproachAuto, ApproachAuto, ApproachAuto}; // per kind
    float adv_long_hold = .45f;  // seconds that zoom-and-load hold lasts at adv_long_from (longer shots: up to twice)
    float adv_freeze = .8f;      // seconds frozen on the close-up after a long shot, before the slow motion
    float adv_fly_speed = 1.f;   // how fast the camera flies in (1 = normal)
    bool full_limbs = true;     // gunshots remove the piece they hit (game's own path, mask unlocked)
    bool post_mortem = true;    // allow cuts long after death
    float bullet_chance = 75.f; // gunshot dismemberment chance, %; 0 = the game's own roll
    // Per body part: the share of max health one hit must remove to take that piece off. While on, the game's
    // own bullet gore roll is held at (almost) never, so bullets also cut only when the part's threshold is met.
    bool part_thresholds = true;
    float part_share[7] = {.50f, .10f, .20f, .35f, .10f, .20f, .35f}; // PartKind order
    bool melee_dismember = false;         // blunt/unarmed/pistol-whip dismemberment (off by default)
    bool blade_dismember = true;          // knives/machetes can sever limbs
    bool realistic_weapons = false;       // false = default weapon tuning, true = Realistic Weapons preset
    float dismember_chance = 100.f;       // global % chance for qualifying cuts (0..100)
    float damage_threshold_scale = 1.0f;  // multiplier on part damage thresholds (0.25..3.0)
    bool seamless_slowmo = true;          // smooth kill slow-mo without hijacking camera when KillCam is off
    bool brutal_fistfights = true;        // dynamic melee damage scaling for longer, heavier fistfights
    float melee_start_scale = 0.25f;      // starting melee damage multiplier (0.00..1.00)
    float melee_step_pct = 5.f;           // percentage points added per landed melee hit (0..100)
    float melee_max_pct = 100.f;          // max melee damage percentage cap (1..100)
    float melee_reset_ms = 3500.f;        // inactivity ms before melee combo resets (500..10000)
    bool melee_training = false;          // sparring mode: heavily reduces melee damage for you and NPCs
    bool melee_facial_injuries = true;    // progressive facial bruising/blood damage packs during fistfights
    bool melee_blood_pools = false;       // optional small bounded ground blood splats during fistfights (off by default)
    bool melee_hitstop = true;            // brief impact slow-mo on landed player melee strikes
    float hitstop_duration_ms = 30.f;     // melee hit-stop duration in ms (10..150)
    float hitstop_scale_pct = 25.f;       // simulation speed % during melee hit-stop (5..90)
    float hitstop_cooldown_ms = 400.f;    // minimum ms between melee hit-stop pulses (0..2000)
    bool hitstop_strong_only = true;      // only trigger hit-stop on strong hits >= threshold
    float hitstop_strong_threshold = 20.f;// minimum pre-refund raw damage for strong hit-stop (1..100)
    bool keep_corpses = false;            // retain nearby ambient corpses before releasing to engine cleanup
    float corpse_seconds = 180.f;         // seconds to retain claimed ambient corpses (10..900)
    float max_corpses = 24.f;             // max simultaneously retained ambient corpses (1..32)
    bool log = false;
    int ini_changes = 0;        // when overkill.ini is edited by hand while the game runs: IniChanges order
} g_cfg;
bool g_setup_done = false; // the setup guide was finished or closed once (SetupDone; kept out of presets)
bool g_training_applied = false; // whether AI melee damage modifier is lowered for sparring mode
enum IniChanges { IniAsk, IniAlways, IniOff };
constexpr const char* kIniChangesKeys[3] = {"Ask", "Always", "Off"};

enum PartKind { PartHead, PartHand, PartForearm, PartUpperArm, PartFoot, PartCalf, PartThigh };
constexpr const char* kPartKeys[7] = {"Head", "Hand", "Forearm", "UpperArm", "Foot", "Calf", "Thigh"};
// Which threshold a limb uses, or -1 (torso, unknown): those use HealthShare.
inline int part_kind(int limb)
{
    switch (limb) {
    case 0: return PartHead;
    case 3: case 6: return PartHand;
    case 4: case 7: return PartForearm;
    case 5: case 8: return PartUpperArm;
    case 9: case 12: return PartFoot;
    case 10: case 13: return PartCalf;
    case 11: case 14: return PartThigh;
    default: return -1;
    }
}
// The game's bullet gore roll Overkill asks for: the GunshotChance, or (nearly) never while per-part thresholds
// decide (0 would mean "leave the game's own roll", so a tiny chance stands for never).
// Overkill's weapon tuning decides every cut, so the game's own roll is always held at (almost) never.
inline float bullet_roll() { return .0001f; }

void logf(vise_log_level_t level, const char* fmt, ...)
{
    if (!g_host.get()) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) g_host.log(level, std::string_view(buf, std::min<size_t>(n, sizeof buf - 1)));
}

#ifdef _WIN32
// ------------------------------------------------------------------ ViceHook
// ViceHook's exports, looked up at run time: the real ViceHook under Kerosene, or VISE's own ViceHook bridge
// (VISE loads it beside vise_core.dll). The setup guide draws with them; a ViceHook-only install also runs
// Overkill through them (overkill.cpp).
namespace vh {
struct Api {
    HMODULE mod = nullptr;
    void (*drawRect)(float, float, float, float, uint32_t) = nullptr;
    void (*drawText)(const char*, float, float, float, uint32_t, int) = nullptr;
    float (*getTextWidth)(const char*, float) = nullptr;
    void (*blockGameInput)(uint32_t) = nullptr;
    BOOL (*getPadState)(VhPad*) = nullptr;
    void (*showNotification)(const char*) = nullptr;
    void (*logLine)(const char*) = nullptr;
    void* (*getGameBase)() = nullptr;
    void (*scriptRegister)(HMODULE, void (*)()) = nullptr;
    void (*scriptWait)(DWORD) = nullptr;
    void (*unloadHandlerRegister)(HMODULE, void (*)()) = nullptr;
    void (*nativeInit)(uint64_t) = nullptr;
    void (*nativePush64)(uint64_t) = nullptr;
    uint64_t* (*nativeCall)() = nullptr;
    BOOL (*nativeExists)(uint64_t) = nullptr;
    using KeyFn = void (*)(DWORD, WORD, BYTE, BOOL, BOOL, BOOL, BOOL);
    void (*keyboardHandlerRegister)(KeyFn) = nullptr;
    void (*keyboardHandlerUnregister)(KeyFn) = nullptr;
    bool load()
    {
        if (mod) return true;
        HMODULE m = GetModuleHandleW(L"ViceHook.dll");
        if (!m) return false;
        auto get = [m](auto& f, const char* name) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(GetProcAddress(m, name)); };
        get(drawRect, "drawRect"); get(drawText, "drawText"); get(getTextWidth, "getTextWidth");
        get(blockGameInput, "blockGameInput"); get(getPadState, "getPadState"); get(showNotification, "showNotification");
        get(logLine, "logLine"); get(getGameBase, "getGameBase"); get(scriptRegister, "scriptRegister");
        get(scriptWait, "scriptWait"); get(unloadHandlerRegister, "unloadHandlerRegister");
        get(nativeInit, "nativeInit"); get(nativePush64, "nativePush64"); get(nativeCall, "nativeCall");
        get(nativeExists, "nativeExists");
        get(keyboardHandlerRegister, "keyboardHandlerRegister"); get(keyboardHandlerUnregister, "keyboardHandlerUnregister");
        mod = m;
        return true;
    }
    bool can_draw() { return load() && drawRect && drawText; }
};
inline Api api;
} // namespace vh
#endif

// ------------------------------------------------------------------ memory

using os::safe_copy;

template <typename T>
bool rd(uintptr_t addr, T& out)
{
    return addr > 0x10000 && safe_copy(&out, reinterpret_cast<const void*>(addr), sizeof(T));
}

// ------------------------------------------------------------------ game ABI (1.0.2.1)

namespace game {
constexpr uintptr_t manager_rva = 0x0AB56D88;
constexpr uintptr_t pool_rva = 0x0ABB6918;
constexpr uintptr_t ctor_rva = 0x01BFC6F0;
constexpr uintptr_t execute_rva = 0x033A8E00;
constexpr uintptr_t mask_helper_rva = 0x01B77B50;
constexpr uintptr_t entity_to_handle_rva = 0x1FBBAC0; // (entity, NativeHandle* out, int mode)
constexpr uint32_t invalid_ped = 0x1FFFF;
// CDismembermentMgr limb bits (bbc-mods chainsaw research, 1.0.2.1)
enum Limb : int {
    Head = 0,
    LHand = 3, LForearm = 4, LUpperArm = 5,
    RHand = 6, RForearm = 7, RUpperArm = 8,
    LFoot = 9, LCalf = 10, LThigh = 11,
    RFoot = 12, RCalf = 13, RThigh = 14,
    Torso = -1, // no limb: chest, pelvis, root
};
// whole-body burst: head, both upper arms, both thighs
constexpr uint64_t burst_mask = (1ull << Head) | (1ull << LUpperArm) | (1ull << RUpperArm) | (1ull << LThigh) | (1ull << RThigh);

constexpr uint8_t ctor_sig[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xC4, 0xE2, 0x79, 0x18, 0x05};
constexpr uint8_t execute_sig[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
constexpr uint8_t mask_sig[] = {0xB8, 1, 0, 0, 0, 0xC4, 0xE2, 0xE9, 0xF7, 0xC0, 0xC1, 0xEA, 6, 0x48, 0x09, 0x44, 0xD1, 0x60, 0xC3};
constexpr uint8_t force_sig[] = {0x80, 0x7D, 0x6E, 0};

struct alignas(16) Request {
    uint32_t victim, attacker, other, reserved;
    float impulse[4], spin[4];
    uint8_t private_fields[0x30];
    uint64_t limbs;
    uint32_t effect;
    uint8_t effects, partial, force, padding;
    uint8_t tail[0x10];
};
static_assert(sizeof(Request) == 0x80 && offsetof(Request, limbs) == 0x60 && offsetof(Request, force) == 0x6E);

bool available = false;

template <size_t N>
bool matches(uintptr_t at, const uint8_t (&want)[N])
{
    uint8_t got[N]{};
    return safe_copy(got, reinterpret_cast<const void*>(at), N) && std::memcmp(got, want, N) == 0;
}

bool signatures_match(uintptr_t base)
{
    return base && matches(base + ctor_rva, ctor_sig) && matches(base + execute_rva, execute_sig) &&
           matches(base + mask_helper_rva, mask_sig) && matches(base + 0x033A8EDD, force_sig);
}
bool verify()
{
    available = signatures_match(g_base);
    return available;
}

#ifdef _WIN32
// A mapped 64-bit image big enough to be the game, whose code is the code Overkill calls.
bool is_game(uintptr_t base)
{
    uint16_t mz = 0, magic = 0;
    uint32_t pe = 0, sig = 0, size = 0;
    return rd(base, mz) && mz == IMAGE_DOS_SIGNATURE && rd(base + 0x3C, pe) && pe < 0x1000 && rd(base + pe, sig) &&
           sig == IMAGE_NT_SIGNATURE && rd(base + pe + 24, magic) && magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
           rd(base + pe + 24 + 56, size) && size > pool_rva && signatures_match(base);
}

// The game's image: larp and VODKA name it larp-image-*; other runtimes name it differently or map it without
// the Windows loader, so failing that it is the image whose code matches.
uintptr_t find_image_base()
{
    uintptr_t found = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W e{};
        e.dwSize = sizeof e;
        for (BOOL ok = Module32FirstW(snap, &e); ok; ok = Module32NextW(snap, &e)) {
            const auto base = reinterpret_cast<uintptr_t>(e.modBaseAddr);
            if (wcsstr(e.szModule, L"larp-image")) { found = base; break; }
            if (!found && is_game(base)) found = base;
        }
        CloseHandle(snap);
    }
    MEMORY_BASIC_INFORMATION m{};
    for (uintptr_t at = 0x10000; !found && VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof m);) {
        const auto base = reinterpret_cast<uintptr_t>(m.BaseAddress);
        if (m.State == MEM_COMMIT && m.BaseAddress == m.AllocationBase && is_game(base)) found = base;
        if (base + m.RegionSize <= at) break;
        at = base + m.RegionSize;
    }
    return found;
}
#else
uintptr_t find_image_base() { return pengvin::host->title_base; }
#endif

struct Pool {
    uintptr_t storage = 0, flags = 0;
    uint32_t stride = 0, capacity = 0, live_mask = 0;
};

bool read_pool(Pool& p)
{
    uintptr_t pool = 0;
    if (!rd(g_base + pool_rva, pool) || !rd(pool, p.storage) || !rd(pool + 8, p.stride) || !rd(pool + 12, p.capacity) ||
        !rd(pool + 0x28, p.flags) || !rd(pool + 0x30, p.live_mask))
        return false;
    return p.storage && p.flags && p.stride && p.stride <= 0x10000 && p.capacity && p.capacity <= 0x20000 && p.live_mask;
}

// pool id of a ped (index | generation bits), as the dismemberment manager expects
bool pool_id(const Pool& p, uint32_t index, uint32_t& id)
{
    uint32_t entry = 0;
    if (index >= p.capacity || !rd(p.flags + index * 4ull, entry) || (entry & p.live_mask) != p.live_mask) return false;
    id = index | (entry & 0x07FE0000u);
    return id != invalid_ped;
}

bool to_handle(void* ent, vise::NativeHandle& h)
{
    uint64_t ret = 0;
    return os::call_game(g_base + entity_to_handle_rva, ret, reinterpret_cast<uintptr_t>(ent), reinterpret_cast<uintptr_t>(&h), 2) &&
           h.valid();
}

int submit(uint32_t victim, uint32_t attacker, uint64_t limbs, float up, float spin, bool sever = false)
{
    uintptr_t manager = 0;
    if (!available || !rd(g_base + manager_rva, manager) || manager < 0x10000) return -1;
    Request r{};
    const auto request = reinterpret_cast<uintptr_t>(&r);
    uint64_t ret = 0;
    if (!os::call_game(g_base + ctor_rva, ret, request)) {
        available = false;
        return -2;
    }
    r.victim = victim;
    r.attacker = attacker;
    r.other = invalid_ped;
    r.impulse[0] = 0; r.impulse[1] = 0; r.impulse[2] = up; r.impulse[3] = 0;
    r.spin[0] = spin; r.spin[1] = -spin; r.spin[2] = spin * .5f; r.spin[3] = 0;
    r.limbs = limbs;
    r.effects = 1;
    r.partial = sever ? 1 : 0; // the game's other cut path (+0x6D): checks clothing first
    r.force = 1;
    if (!os::call_game(g_base + execute_rva, ret, manager, request)) {
        available = false;
        return -2;
    }
    return static_cast<uint8_t>(ret) ? 1 : 0;
}
} // namespace game


// ------------------------------------------------------------------ native gore switches (1.0.2.1)
// Three switches in the game's own dismemberment code, the ones GoreVI by Ridz showed can be turned on
// (found by Ridz; written anew here against the game's code, nothing of GoreVI's is used):
//  - bullet chance: the call that rolls a gunshot's dismemberment probability returns a fixed chance instead;
//  - full limbs: the gunshot path stops masking the limbs it may remove (and rdx,[rcx+60h] -> mov rdx,[rcx+60h]),
//    so the piece the bullet hit (hand, forearm, foot, calf...) comes off;
//  - post-mortem: the "more than 10 s after death" refusal is skipped.
// Each is written only where the game's bytes are exactly the original ones, with one aligned 8-byte store, and
// put back on stop. If another mod (GoreVI) already changed them, they are left alone.
namespace native_gore {
constexpr uintptr_t chance_site = 0x026D8970; // ... c5 f8 28 d6 | e8 <rel32 -> 0x1ACEE60> | 48 8b
constexpr uint8_t chance_orig[8] = {0xD6, 0xE8, 0xEA, 0x64, 0x3F, 0xFF, 0x48, 0x8B};
constexpr uintptr_t limbs_site = 0x026D8BD8;  // 00 | 48 23 51 60 | e8 6e 5f
constexpr uint8_t limbs_orig[8] = {0x00, 0x48, 0x23, 0x51, 0x60, 0xE8, 0x6E, 0x5F};
constexpr uintptr_t death_site = 0x033AB0F8;  // 27 00 00 | 7f c7 (jg) | 48 89 f1
constexpr uint8_t death_orig[8] = {0x27, 0x00, 0x00, 0x7F, 0xC7, 0x48, 0x89, 0xF1};

struct Site { uintptr_t at = 0; uint64_t orig = 0; bool on = false; };
Site g_chance, g_limbs, g_death;
uintptr_t g_stub = 0; // movss xmm0,[rip+8]; ret; <padding>; at +16 <float chance>

// Writes `value` over the 8 bytes at base+rva if they are exactly `orig`.
const char* apply(Site& s, uintptr_t rva, const uint8_t (&orig)[8], uint64_t value)
{
    if (s.on) return "on";
    uint64_t now = 0, want = 0;
    std::memcpy(&want, orig, 8);
    if (!rd(g_base + rva, now)) return "unreadable";
    if (now != want) return "already changed (GoreVI installed?)";
    if (!os::write_code(g_base + rva, &value)) return "write failed";
    s = {g_base + rva, want, true};
    return "on";
}
void undo(Site& s)
{
    if (s.on) os::write_code(s.at, &s.orig);
    s.on = false;
}

void set_chance(float chance)
{
    float slot[2] = {chance, 0.f};
    if (g_stub) os::write_code(g_stub + 16, slot);
}

void enable(bool full_limbs, bool post_mortem, float bullet_chance)
{
    if (full_limbs) {
        uint64_t v; std::memcpy(&v, limbs_orig, 8);
        reinterpret_cast<uint8_t*>(&v)[2] = 0x8B; // and -> mov
        logf(VISE_LOG_INFO, "overkill: full limbs from gunshots: %s", apply(g_limbs, limbs_site, limbs_orig, v));
    }
    if (post_mortem) {
        uint64_t v; std::memcpy(&v, death_orig, 8);
        reinterpret_cast<uint8_t*>(&v)[3] = 0x90; reinterpret_cast<uint8_t*>(&v)[4] = 0x90;
        logf(VISE_LOG_INFO, "overkill: cuts long after death: %s", apply(g_death, death_site, death_orig, v));
    }
    if (bullet_chance > 0.f) {
        const uintptr_t call_at = g_base + chance_site + 1;
        if (!g_stub) {
            const uint8_t code[24] = {0xF3, 0x0F, 0x10, 0x05, 0x08, 0x00, 0x00, 0x00, 0xC3};
            g_stub = reinterpret_cast<uintptr_t>(os::place_near(call_at, code, sizeof code));
        }
        if (!g_stub) {
            logf(VISE_LOG_WARN, "overkill: gunshot chance: no memory near the game");
        } else {
            set_chance(bullet_chance / 100.f);
            uint64_t v; std::memcpy(&v, chance_orig, 8);
            const int32_t rel = static_cast<int32_t>(static_cast<intptr_t>(g_stub) - static_cast<intptr_t>(call_at + 5));
            std::memcpy(reinterpret_cast<uint8_t*>(&v) + 2, &rel, 4);
            logf(VISE_LOG_INFO, "overkill: gunshot dismemberment chance %.0f%%: %s", bullet_chance,
                 apply(g_chance, chance_site, chance_orig, v));
        }
    }
}

void disable()
{
    undo(g_chance);
    undo(g_limbs);
    undo(g_death);
}
} // namespace native_gore

// ------------------------------------------------------------------ hit limb

using vise::game::joaat32;

struct BonePart { uint32_t bone; int limb; const char* name; };
// Bones the game reports for a hit, by JOAAT name hash, and the limb they belong to.
constexpr BonePart kBones[] = {
    {joaat32("SKEL_Head"), game::Head, "head"},        {joaat32("SKEL_Neck_1"), game::Head, "neck"},
    {joaat32("SKEL_Neck0"), game::Head, "neck"},       {joaat32("SKEL_Neck1"), game::Head, "neck"},
    {joaat32("SKEL_L_Hand"), game::LHand, "left hand"}, {joaat32("SKEL_R_Hand"), game::RHand, "right hand"},
    {joaat32("SKEL_L_Forearm"), game::LForearm, "left forearm"}, {joaat32("SKEL_R_Forearm"), game::RForearm, "right forearm"},
    {joaat32("RB_L_ForeArmRoll"), game::LForearm, "left forearm"}, {joaat32("RB_R_ForeArmRoll"), game::RForearm, "right forearm"},
    {joaat32("SKEL_L_UpperArm"), game::LUpperArm, "left upper arm"}, {joaat32("SKEL_R_UpperArm"), game::RUpperArm, "right upper arm"},
    {joaat32("RB_L_ArmRoll"), game::LUpperArm, "left upper arm"}, {joaat32("RB_R_ArmRoll"), game::RUpperArm, "right upper arm"},
    {joaat32("SKEL_L_Clavicle"), game::LUpperArm, "left shoulder"}, {joaat32("SKEL_R_Clavicle"), game::RUpperArm, "right shoulder"},
    {joaat32("SKEL_L_Foot"), game::LFoot, "left foot"}, {joaat32("SKEL_R_Foot"), game::RFoot, "right foot"},
    {joaat32("SKEL_L_Toe0"), game::LFoot, "left foot"}, {joaat32("SKEL_R_Toe0"), game::RFoot, "right foot"},
    {joaat32("SKEL_L_Calf"), game::LCalf, "left calf"}, {joaat32("SKEL_R_Calf"), game::RCalf, "right calf"},
    {joaat32("SKEL_L_Thigh"), game::LThigh, "left thigh"}, {joaat32("SKEL_R_Thigh"), game::RThigh, "right thigh"},
    {joaat32("RB_L_ThighRoll"), game::LThigh, "left thigh"}, {joaat32("RB_R_ThighRoll"), game::RThigh, "right thigh"},
    {joaat32("SKEL_ROOT"), game::Torso, "root"},       {joaat32("SKEL_Pelvis"), game::Torso, "pelvis"},
    {joaat32("SKEL_Spine_Root"), game::Torso, "torso"}, {joaat32("SKEL_Spine0"), game::Torso, "torso"},
    {joaat32("SKEL_Spine1"), game::Torso, "torso"},    {joaat32("SKEL_Spine2"), game::Torso, "chest"},
    {joaat32("SKEL_Spine3"), game::Torso, "chest"},
};
// Reference bones for hits on bones not listed above (fingers, toes, face...):
// the hit counts as the nearest of these.
constexpr uint32_t kNearest[] = {
    joaat32("SKEL_Head"), joaat32("SKEL_L_Hand"), joaat32("SKEL_R_Hand"), joaat32("SKEL_L_Forearm"),
    joaat32("SKEL_R_Forearm"), joaat32("SKEL_L_UpperArm"), joaat32("SKEL_R_UpperArm"), joaat32("SKEL_L_Foot"),
    joaat32("SKEL_R_Foot"), joaat32("SKEL_L_Calf"), joaat32("SKEL_R_Calf"), joaat32("SKEL_L_Thigh"),
    joaat32("SKEL_R_Thigh"), joaat32("SKEL_Spine2"), joaat32("SKEL_Pelvis"), joaat32("SKEL_Spine0"),
};

// Cuts the game is confirmed to show: head, upper arm (whole arm), thigh (whole leg).
int whole_limb(int limb)
{
    switch (limb) {
    case game::LHand: case game::LForearm: return game::LUpperArm;
    case game::RHand: case game::RForearm: return game::RUpperArm;
    case game::LFoot: case game::LCalf: return game::LThigh;
    case game::RFoot: case game::RCalf: return game::RThigh;
    default: return limb;
    }
}
const char* limb_name(int limb)
{
    switch (limb) {
    case game::Head: return "head";
    case game::LUpperArm: return "left arm"; case game::RUpperArm: return "right arm";
    case game::LThigh: return "left leg"; case game::RThigh: return "right leg";
    default: return "limb";
    }
}

const BonePart* part_of(uint32_t bone)
{
    for (const auto& b : kBones) if (b.bone == bone) return &b;
    return nullptr;
}

bool bone_position(const vise::NativeHandle& ped, uint32_t bone, vise::Vec3& at)
{
    const auto index = g_inv.try_call<int32_t>(vise::natives::ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME, ped, bone);
    if (!index || *index < 0) return false;
    at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_WORLD_POSITION_OF_ENTITY_BONE, ped, *index);
    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z) && (at.x || at.y || at.z);
}

// Which part of the body took the last hit. nullptr if the game recorded none.
const BonePart* hit_part(const vise::NativeHandle& ped, uint32_t& raw)
{
    alignas(16) uint32_t bone = 0;
    raw = 0;
    // GTA VI 1.0.2.1 GET_PED_LAST_DAMAGE_BONE: handle (2 cells), u32* out; returns bool.
    // The out value is the JOAAT hash of the bone name; SKEL_ROOT when none is recorded.
    const auto ok = g_inv.try_call<bool>(vise::natives::PED::GET_PED_LAST_DAMAGE_BONE, ped, &bone);
    if (!ok || !*ok) return nullptr;
    raw = bone;
    if (const BonePart* p = part_of(bone)) return p;
    vise::Vec3 hit{};
    if (!bone_position(ped, bone, hit)) return nullptr;
    const BonePart* best = nullptr;
    float best_d = 1e9f;
    for (uint32_t ref : kNearest) {
        vise::Vec3 at{};
        if (!bone_position(ped, ref, at)) continue;
        const float dx = at.x - hit.x, dy = at.y - hit.y, dz = at.z - hit.z, d = dx * dx + dy * dy + dz * dz;
        if (d < best_d) { best_d = d; best = part_of(ref); }
    }
    return best;
}

// ------------------------------------------------------------------ rng (blood spread)

struct Rng {
    uint32_t s;
    float next() { s = s * 1664525u + 1013904223u; return float((s >> 8) & 0xFFFF) / 65535.f; } // 0..1
};


// ------------------------------------------------------------------ kill slow motion
//
// A nearby kill slows the game briefly, then eases back to normal speed. Only when the game is running at
// normal speed (a time-control mod's slow world, time stop or anything else changing game speed wins), and it stops
// at once, without touching the speed, if someone else changes it meanwhile.
// While the game is slowed it never takes a step shorter than 1/30 s: it saves up slowed time and moves the
// world in 1/30 s jumps, a few times a second, so slow motion is choppy and a near-freeze barely freezes.
// The two loads of that minimum in the engine timer are pointed at our own value, made tiny during the kill
// cam (as Quicksilver does for its slow world). Standalone only: bundled, the host plugin owns these sites
// and asks kill_cam_running() instead.
namespace fine_time {
constexpr uintptr_t kMinRva = 0x06847660;                  // the engine's minimum slowed step (1/30 s)
constexpr uintptr_t kSites[2] = {0x0222607D, 0x0222609C};  // vmovss xmm1|xmm3, [rip -> kMinRva]
constexpr size_t kSiteGap = size_t(kSites[1] - kSites[0]);
constexpr size_t kSpan = kSiteGap + 8;                     // both sites live in one 39-byte span on the same page
constexpr uint8_t kRegs[2] = {0x0D, 0x1D};
constexpr float kTinyStep = 1e-9f;
const void* value = nullptr;
float* rw_value = nullptr; // writable near float: zero runtime code-patching when available
float original = 1.f / 30.f;
uint8_t saved_span[kSpan]{};
uint8_t patched_span[kSpan]{};
bool ready = false, fine = false;
bool patched = false;       // true while the tiny step is active (for hit-stop guard)
bool sites_patched = false; // true while the two instructions point at value/rw_value
bool warned_differ = false;

inline void store_rw(float v)
{
    if (!rw_value) return;
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
#if defined(__GNUC__) || defined(__clang__)
    __atomic_store_n(reinterpret_cast<uint32_t*>(rw_value), bits, __ATOMIC_RELEASE);
#else
    std::memcpy(rw_value, &bits, sizeof bits);
#endif
}

bool patch_sites(bool on)
{
    if (on == sites_patched) return true;
    const uint8_t* want = on ? saved_span : patched_span;
    const uint8_t* next = on ? patched_span : saved_span;
    if (os::write_code_n(g_base + kSites[0], next, kSpan, want)) {
        sites_patched = on;
        return true;
    }
    // If anything touched the 23 middle bytes, fall back to patching/restoring each 8-byte site individually.
    if (on) {
        if (!os::write_code(g_base + kSites[0], patched_span, saved_span)) return false;
        if (!os::write_code(g_base + kSites[1], patched_span + kSiteGap, saved_span + kSiteGap)) {
            os::write_code(g_base + kSites[0], saved_span, patched_span);
            return false;
        }
        sites_patched = true;
        return true;
    } else {
        os::write_code(g_base + kSites[0], saved_span, patched_span);
        os::write_code(g_base + kSites[1], saved_span + kSiteGap, patched_span + kSiteGap);
        const bool still0 = std::memcmp(reinterpret_cast<const void*>(g_base + kSites[0]), patched_span, 8) == 0;
        const bool still1 = std::memcmp(reinterpret_cast<const void*>(g_base + kSites[1]), patched_span + kSiteGap, 8) == 0;
        sites_patched = still0 || still1;
        return !sites_patched;
    }
}

// Checks the two sites and allocates a writable near float (falling back to a read-only stub if none fits).
// With a writable near float, the two sites are redirected once here and toggled via a 1-ns float write.
void install()
{
    if (ready || !g_base) return;
    float v = 0;
    if (!rd(g_base + kMinRva, v) || !std::isfinite(v) || v <= 0 || v > .1f) return;
    original = v;
    uint8_t expect[2][8];
    for (int i = 0; i < 2; ++i) {
        const uintptr_t site = g_base + kSites[i];
        const int32_t disp = int32_t(intptr_t(g_base + kMinRva) - intptr_t(site + 8));
        const uint8_t e[8] = {0xC5, 0xFA, 0x10, kRegs[i], 0, 0, 0, 0};
        std::memcpy(expect[i], e, 8);
        std::memcpy(expect[i] + 4, &disp, 4);
        if (std::memcmp(reinterpret_cast<const void*>(site), expect[i], 8) != 0) {
            if (!warned_differ) {
                warned_differ = true;
                logf(VISE_LOG_WARN, "overkill: timer step site differs (another mod owns it?); smooth slow-mo disabled");
            }
            return;
        }
    }
    sites_patched = false; // stock bytes verified above
    if (!rw_value && !value) {
        rw_value = static_cast<float*>(os::place_near_rw(g_base + kSites[0], &original, sizeof original));
        if (rw_value) value = rw_value;
        else value = os::place_near(g_base + kSites[0], &kTinyStep, sizeof kTinyStep);
    }
    if (!value) return;
    std::memcpy(saved_span, reinterpret_cast<const void*>(g_base + kSites[0]), kSpan);
    std::memcpy(patched_span, saved_span, kSpan);
    for (int i = 0; i < 2; ++i) {
        const uintptr_t site = g_base + kSites[i];
        const size_t off = i == 0 ? 0 : kSiteGap;
        const int32_t disp = int32_t(reinterpret_cast<intptr_t>(value) - intptr_t(site + 8));
        std::memcpy(patched_span + off + 4, &disp, 4);
    }
    if (rw_value) {
        store_rw(original);
        if (!patch_sites(true)) return;
    }
    ready = true;
    logf(rw_value ? VISE_LOG_INFO : VISE_LOG_WARN,
         "overkill: smooth slow motion ready (%s, game minimum step %.4f s)",
         rw_value ? "zero-patch rw float" : "fallback live patch", original);
}

// Mirrors the game's own minimum step while idle so Focus / built-in slow-mo works identically to stock.
void sync_idle()
{
    if (!ready || !rw_value || fine) return;
    float cur = original;
    if (rd(g_base + kMinRva, cur) && std::isfinite(cur) && cur > 0 && cur <= 1.f) store_rw(cur);
}

void set(bool on)
{
    if (!ready || on == patched) return;
    if (rw_value) {
        if (on) {
            store_rw(kTinyStep);
        } else {
            float cur = original;
            if (!rd(g_base + kMinRva, cur) || !std::isfinite(cur) || cur <= 0 || cur > 1.f) cur = original;
            store_rw(cur);
        }
        patched = fine = on;
        return;
    }
    if (!patch_sites(on)) return;
    patched = fine = on;
}
void remove()
{
    if (!ready) return;
    if (rw_value) {
        set(false);
        patch_sites(false);
    } else {
        set(false);
    }
    ready = fine = patched = false; // the value page is kept: a game thread may still be reading it
}
} // namespace fine_time

// True when a real explosive (excluding Molotov fire shatters) is active within `radius` m of `at`.
// Sets `molotov_near` to true whenever a Molotov/MolotovVolatile tag is present in the sphere.
bool has_explosive_blast(const vise::game::Fire& fire_api, const vise::Vec3& at, float radius, bool& molotov_near)
{
    molotov_near = false;
    if (!fire_api.is_explosion_in_sphere(vise::game::ExplosionTag::DontCare, at, radius)) return false;
    molotov_near =
        fire_api.is_explosion_in_sphere(vise::game::ExplosionTag::Molotov, at, radius) ||
        fire_api.is_explosion_in_sphere(vise::game::ExplosionTag::MolotovVolatile, at, radius);
    if (!molotov_near) return true;
    using E = vise::game::ExplosionTag;
    static constexpr E kRealBlasts[] = {
        E::Grenade, E::StickyBomb, E::HiOctane, E::Car, E::Plane, E::PetrolPump, E::Boat, E::Train,
        E::DirFlameExplode, E::Firework, E::Torpedo, E::TorpedoUnderwater, E::Dynamite, E::DynamiteStack,
        E::DynamiteVolatile, E::PlacedDynamite, E::DynamiteArrow, E::Motorbike, E::Rocket, E::Tanker,
        E::TankShell, E::GasCanister, E::GasCanisterSmall, E::GasCanisterMedium, E::GasCanisterLarge,
        E::PetrolCan, E::Truck, E::ProximityMine, E::GasBarrel, E::Heli, E::CarEngine, E::BreachingCharge,
        E::CarElectric,
    };
    for (E tag : kRealBlasts)
        if (fire_api.is_explosion_in_sphere(tag, at, radius)) return true;
    return false;
}

namespace slowmo {
// The game keeps a time scale per system (scripts, Focus and other slowdowns of its own) and runs at the slowest
// of them, written to its current time scale. SET_TIME_SCALE sets only the scripts' one, so the kill cam stacks
// with Focus (the slower wins) and the checks below read that one: Focus is not someone else taking the speed.
constexpr uintptr_t scale_rva = 0x06DD88F4;      // the scripts' time scale (float), set by SET_TIME_SCALE
constexpr uintptr_t scale_lock_rva = 0x098F8278; // SET_TIME_SCALE's lock byte (as Quicksilver clears it)
bool active = false;
double fine_hold_until = 0;
bool is_hitstop = false; // the slowdown running is a melee hit-stop: a kill may take over from it
double started = 0, next_allowed = 0, next_hitstop_allowed = 0, last_shot = -100, cam_last = 0;
float last_set = 1.f, hold = 0;
float cur_speed = .25f, cur_recover = .25f, cur_cooldown = 2.f;
uint32_t rng = 0x5EED1234u;

// kill cam
constexpr uint64_t POINT_CAM_AT_ENTITY = 0xF8B2C59E03D79819ull; // (cam, entity, Vec3 offset, bool), 1.0.2.1 handler
constexpr uint64_t SET_CAM_ACTIVE_WITH_INTERP = 0x783E537074EA51D6ull; // (to, from, ms, ease pos, ease rot)
constexpr uint64_t SET_HD_AREA = 0x05CA34B247746FA5ull;   // (Vec3 pos, float radius), 1.0.2.1 handler
constexpr uint64_t CLEAR_HD_AREA = 0xB1AD8D7227C4DDBCull;
constexpr uint64_t IS_CAM_INTERPOLATING = 0x55E842D4A87070E3ull; // (cam) -> bool
constexpr uint64_t HAS_DAMAGED_BY_ENTITY = 0xEEBC537984918413ull; // (entity, entity, bool, bool) -> bool
int32_t cam = 0, cam_mid = 0, cam_end = 0, cam_zoom = 0;
bool focused = false; // a high-detail area set round a far victim
bool cam_checked = false;
// advanced kill cam: frozen while the camera flies from your view to the victim, then slow motion
constexpr float kFreezeScale = .01f; // as near a stop as the game takes through SET_TIME_SCALE
bool adv = false;
double frozen_for = 0, fly_for = 0;
vise::NativeHandle adv_victim{};
vise::Vec3 fly_from{}, fly_to{}, adv_head{};
float fov_from = 50.f, adv_side = 1.f, adv_angle = 0.f, adv_lift = .6f;

bool read_scale(float& out)
{
    return rd(g_base + scale_rva, out) && std::isfinite(out);
}
void set_scale(float v)
{
    os::clear_byte(g_base + scale_lock_rva);
    g_inv.invoke_void(vise::natives::MISC::SET_TIME_SCALE, v);
    last_set = v;
}

void release_cam()
{
    adv = false;
    if (focused) {
        g_inv.invoke_void(CLEAR_HD_AREA); // drop the extra high-detail area round the victim
        focused = false;
    }
    vise::game::Camera c(g_inv);
    if (cam || cam_zoom || cam_mid || cam_end) c.render_script_cams(false, true, 300, true, false, 0);
    for (int32_t* k : {&cam, &cam_zoom, &cam_mid, &cam_end}) {
        if (!*k) continue;
        c.set_active(*k, false);
        c.destroy_cam(*k, false);
        *k = 0;
    }
}
// Two cameras around the victim, both looking at them; the game blends from the first to the second every
// frame (smooth, unlike moving one camera from a script tick): a slow arc round them and a gentle push in.
void start_cam(const vise::NativeHandle& victim, const vise::Vec3& at, const vise::Vec3& from, float seconds)
{
    float dx = from.x - at.x, dy = from.y - at.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < .1f) { dx = 1; dy = 0; } else { dx /= len; dy /= len; }
    rng = rng * 1664525u + 1013904223u;
    const float side = (rng >> 31) ? 1.f : -1.f;
    // start between you and them, off to one side; end further round and a little closer
    const float a0 = std::atan2(dy, dx) + side * .7f, a1 = a0 - side * .75f;
    const float r0 = 3.0f, r1 = 2.3f;
    const vise::Vec3 p0{at.x + std::cos(a0) * r0, at.y + std::sin(a0) * r0, at.z + .6f};
    const vise::Vec3 p1{at.x + std::cos(a1) * r1, at.y + std::sin(a1) * r1, at.z + .35f};
    vise::game::Camera c(g_inv);
    const uint32_t kind = vise::game::joaat32("DEFAULT_SCRIPTED_CAMERA");
    cam = c.create_camera_with_params(kind, p0, vise::Vec3{0, 0, 0}, 42.f, true, 2);
    cam_end = c.create_camera_with_params(kind, p1, vise::Vec3{0, 0, 0}, 34.f, false, 2);
    if (!cam || !cam_end) {
        if (g_cfg.log) logf(VISE_LOG_WARN, "overkill: kill cam could not be created");
        release_cam();
        return;
    }
    const vise::Vec3 aim{0, 0, .15f};
    g_inv.invoke_void(POINT_CAM_AT_ENTITY, cam, victim, aim, true);
    g_inv.invoke_void(POINT_CAM_AT_ENTITY, cam_end, victim, aim, true);
    c.render_script_cams(true, false, 0, true, false, 0);
    g_inv.invoke_void(SET_CAM_ACTIVE_WITH_INTERP, cam_end, cam, int32_t(seconds * 1000.f), int32_t(1), int32_t(1));
    cam_checked = false;
}
inline float smooth(float k) { k = k < 0 ? 0 : k > 1 ? 1 : k; return k * k * (3.f - 2.f * k); }
// Advanced: three cameras, and the game's own camera blends between them every rendered frame. (Moving a
// camera from the script tick looked choppy: while the game is slowed, script ticks come only about four
// times a second.) Your view -> close-up of the head (while frozen) -> a slow drift back round them.
bool adv_drift = false, adv_flying = false, adv_cut = false;
double adv_logged = 0, load_for = 0;
// Long shots: the game has to load the victim's area in full detail before the camera gets there, or it
// hitches and video memory jumps. The approach (per kind of kill) picks how the camera gets there:
//   Auto: fly; past the long-shot distance, first zoom down the line of fire while their area loads, then fly.
//   Fly: fly from your view.  Zoom: zoom while their area loads, then cut.  Cut: straight to the close-up.
// Past kAlwaysZoomFrom it always zooms and cuts, so only the one place has to load.
bool start_adv(const vise::NativeHandle& victim, const vise::Vec3& at, int kill)
{
    vise::game::Camera c(g_inv);
    // start exactly where the screen is looking from, at its zoom (through a scope: the scope's zoom)
    fly_from = g_inv.call<vise::Vec3>(vise::natives::CAMERA::GET_FINAL_RENDERED_CAM_COORD);
    fov_from = g_inv.call<float>(vise::natives::CAMERA::GET_FINAL_RENDERED_CAM_FOV);
    if (!(fov_from > .5f && fov_from < 130.f)) { fly_from = c.coords(); fov_from = c.fov(); }
    if (!(fov_from > .5f && fov_from < 130.f)) fov_from = 50.f;
    if (!bone_position(victim, joaat32("SKEL_Head"), adv_head)) adv_head = vise::Vec3{at.x, at.y, at.z + .6f};
    {
        // Aiming down a scope the view sits inside the rifle: a camera there shows the inside of the scope
        // (black, then a ring). Start a little way out in front of it, along the line to them, instead.
        const bool scoped = g_inv.call<bool>(vise::natives::CAMERA::IS_FIRST_PERSON_AIM_CAM_ACTIVE) || fov_from < 25.f;
        const float ex = adv_head.x - fly_from.x, ey = adv_head.y - fly_from.y, ez = adv_head.z - fly_from.z;
        const float d = std::sqrt(ex * ex + ey * ey + ez * ez);
        if (scoped && d > 3.f) {
            const float k = 1.2f / d;
            fly_from = vise::Vec3{fly_from.x + ex * k, fly_from.y + ey * k, fly_from.z + ez * k};
        }
    }
    adv_lift = adv_head.z - at.z;
    float dx = fly_from.x - adv_head.x, dy = fly_from.y - adv_head.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < .1f) { dx = 1; dy = 0; } else { dx /= len; dy /= len; }
    rng = rng * 1664525u + 1013904223u;
    adv_side = (rng >> 31) ? 1.f : -1.f;
    adv_angle = std::atan2(dy, dx) + adv_side * .45f; // from your side, a little off the line of fire
    fly_to = vise::Vec3{adv_head.x + std::cos(adv_angle) * 1.6f, adv_head.y + std::sin(adv_angle) * 1.6f, adv_head.z + .12f};
    // where the drift ends: further round, a little back and above, looking down at where they fall
    const float a2 = adv_angle - adv_side * .6f;
    const vise::Vec3 drift_to{at.x + std::cos(a2) * 2.3f, at.y + std::sin(a2) * 2.3f, at.z + 1.1f};
    // longer flights for longer shots: .7 s up close, up to 1.6 s from far off
    fly_for = (std::min)(1.6, .7 + double(len) / 250.0) / g_cfg.adv_fly_speed;
    const bool long_shot = (g_cfg.adv_long_from > 0 && len > g_cfg.adv_long_from) || len > kAlwaysZoomFrom;
    const int approach = len > kAlwaysZoomFrom ? ApproachZoom : g_cfg.cam_approach[kill];
    const bool zoom = approach == ApproachZoom || (approach == ApproachAuto && long_shot);
    adv_cut = approach == ApproachZoom || approach == ApproachCut;
    load_for = 0;
    if (long_shot) {
        // an extra high-detail area round them; loading stays centred on you, so your surroundings keep their
        // detail (moving the loading focus there made everything round you go rough for a moment)
        g_inv.invoke_void(SET_HD_AREA, adv_head, 60.f);
        focused = true;
    }
    if (zoom) {
        // time stays stopped while it loads, zoomed in on them (below): .45 s (by default), up to twice that
        // for the longest shots. Short, and the zoom starts at once, so it reads as part of the shot.
        const double base = g_cfg.adv_long_hold;
        const double past = g_cfg.adv_long_from > 0 && len > g_cfg.adv_long_from ? double(len - g_cfg.adv_long_from) : 0.0;
        load_for = (std::min)(2.0 * base, base + past / 450.0);
    }
    // then a beat on the close-up before it moves again; longer after a long shot, so the last of their
    // area finishes loading while everything is still stopped
    frozen_for = load_for + (adv_cut ? 0.0 : fly_for) + (long_shot ? double(g_cfg.adv_freeze) : .3);
    if (g_cfg.log)
        logf(VISE_LOG_INFO, "overkill: advanced kill cam %.0f m: %s%s", len, zoom ? "zoom, then " : "", adv_cut ? "cut" : "fly");
    const uint32_t kind = vise::game::joaat32("DEFAULT_SCRIPTED_CAMERA");
    cam = c.create_camera_with_params(kind, fly_from, vise::Vec3{0, 0, 0}, fov_from, true, 2);
    cam_mid = c.create_camera_with_params(kind, fly_to, vise::Vec3{0, 0, 0}, 38.f, false, 2);
    cam_end = c.create_camera_with_params(kind, drift_to, vise::Vec3{0, 0, 0}, 42.f, false, 2);
    if (!cam || !cam_mid || !cam_end) {
        if (g_cfg.log) logf(VISE_LOG_WARN, "overkill: advanced kill cam could not be created");
        release_cam();
        return false;
    }
    adv_victim = victim;
    g_inv.invoke_void(POINT_CAM_AT_ENTITY, cam, victim, vise::Vec3{0, 0, adv_lift}, true);
    g_inv.invoke_void(POINT_CAM_AT_ENTITY, cam_mid, victim, vise::Vec3{0, 0, adv_lift}, true);
    g_inv.invoke_void(POINT_CAM_AT_ENTITY, cam_end, victim, vise::Vec3{0, 0, .3f}, true);
    c.render_script_cams(true, false, 0, true, false, 0);
    if (load_for > 0) {
        // While their area loads, zoom down the line of fire to them like a scope. The game picks a ped's
        // high-detail model by distance from the camera scaled by its zoom, so this close framing makes it start
        // loading theirs now, not only once the camera reaches them (it used to arrive a second too early and
        // show the rough model through the whole close-up).
        const float zoom = (std::clamp)(2.f * std::atan(2.5f / len) * 57.2958f, 1.5f, 12.f);
        cam_zoom = c.create_camera_with_params(kind, fly_from, vise::Vec3{0, 0, 0}, zoom, false, 2);
        if (cam_zoom) {
            g_inv.invoke_void(POINT_CAM_AT_ENTITY, cam_zoom, victim, vise::Vec3{0, 0, adv_lift}, true);
            g_inv.invoke_void(SET_CAM_ACTIVE_WITH_INTERP, cam_zoom, cam, int32_t(load_for * .6 * 1000.0),
                              int32_t(1), int32_t(1));
        }
    }
    adv = true;
    adv_flying = false;
    adv_drift = false;
    adv_logged = 0;
    return true;
}
void move_adv()
{
    if (!adv || !cam_end) return;
    const double t = g_time - started;
    if (g_cfg.log && t >= adv_logged) {
        // how far the blend has got (the game runs it; this shows whether it keeps going while frozen)
        adv_logged = t + .25;
        const auto at = g_inv.call<vise::Vec3>(vise::natives::CAMERA::GET_FINAL_RENDERED_CAM_COORD);
        const float tx = fly_to.x - fly_from.x, ty = fly_to.y - fly_from.y, tz = fly_to.z - fly_from.z;
        const float d2 = tx * tx + ty * ty + tz * tz;
        const float k = d2 > 1e-4f ? ((at.x - fly_from.x) * tx + (at.y - fly_from.y) * ty + (at.z - fly_from.z) * tz) / d2 : 1.f;
        logf(VISE_LOG_INFO, "overkill: advanced kill cam t=%.2fs fly %.0f%% (%s)", t, k * 100.f, adv_drift ? "drift" : "frozen");
    }
    if (!adv_flying && t >= load_for) {
        // loaded (or close): fly in, or cut straight there for very long shots
        adv_flying = true;
        g_inv.invoke_void(SET_CAM_ACTIVE_WITH_INTERP, cam_mid, cam_zoom ? cam_zoom : cam, int32_t(adv_cut ? 0 : fly_for * 1000.0),
                          int32_t(1), int32_t(1));
        if (g_cfg.log && load_for > 0)
            logf(VISE_LOG_INFO, "overkill: zoomed while their area loaded for %.2fs, then %s", load_for, adv_cut ? "cut" : "fly");
    }
    if (!adv_drift && t >= frozen_for) {
        adv_drift = true;
        g_inv.invoke_void(SET_CAM_ACTIVE_WITH_INTERP, cam_end, cam_mid, int32_t((std::max)(.5f, hold) * 1000.f), int32_t(1), int32_t(1));
    }
}
void move_cam()
{
    if (adv) { move_adv(); return; }
    // The game moves the camera. Once, halfway through, log whether its blend is still running, to learn
    // whether the blend runs in real time or slowed game time.
    if (cam_end && !cam_checked && g_cfg.log && g_time - started >= hold * .5f) {
        cam_checked = true;
        logf(VISE_LOG_INFO, "overkill: kill cam halfway: blend running=%d",
             g_inv.call<bool>(IS_CAM_INTERPOLATING, cam_end) ? 1 : 0);
    }
}

// What kind of kill it was, or -1 when it does not count (someone else's kill, a fall...).
int kill_kind(const vise::NativeHandle& victim, const vise::NativeHandle& player, const vise::Vec3& at, const vise::Vec3& you,
              bool bleeding, bool head)
{
    const bool by_you = g_inv.call<bool>(HAS_DAMAGED_BY_ENTITY, victim, player, true, true);
    const bool shot = by_you && g_time - last_shot < 1.0;
    if (bleeding && !shot) return KillBleedOut; // bled out (a finishing shot counts as a shot)
    const float dx = at.x - you.x, dy = at.y - you.y;
    if (g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE, victim) &&
        g_inv.call<bool>(vise::natives::PED::IS_PED_IN_ANY_VEHICLE, player, false) && dx * dx + dy * dy < 20.f * 20.f)
        return KillDriving;
    if (!by_you) return -1;
    bool molotov_near = false;
    if (has_explosive_blast(vise::game::Fire(g_inv), at, g_cfg.explosion_radius, molotov_near))
        return KillExplosion;
    if (shot) return head ? KillHeadshot : KillGunshot;
    return -1;
}
void on_kill(const vise::NativeHandle& victim, const vise::NativeHandle& player, bool bleeding, bool head)
{
    const bool over_hitstop = active && is_hitstop;
    if ((!g_cfg.kill_cam && !g_cfg.seamless_slowmo) || (active && !over_hitstop) || g_time < next_allowed || !player.valid()) return;
    float now = 0;
    if (!read_scale(now)) return;
    // another script or mod has the game's speed (during a hit-stop it should be the one that set)
    if (over_hitstop ? std::fabs(now - last_set) > .02f : (now < .99f || now > 1.01f)) return;
    const auto a = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, victim, true);
    const auto b = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, player, true);
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    const int kind = kill_kind(victim, player, a, b, bleeding, head);
    if (kind < 0 || !g_cfg.cam_on[kind]) return;
    // your shots count at any distance (sniper kills); other kills only within the range
    const bool shot = kind == KillHeadshot || kind == KillGunshot;
    if (!shot && dx * dx + dy * dy + dz * dz > g_cfg.killcam_range * g_cfg.killcam_range) return;
    const float roll_chance = g_cfg.kill_cam ? g_cfg.cam_chance[kind] : g_cfg.seamless_slowmo_chance;
    rng = rng * 1664525u + 1013904223u;
    if (float((rng >> 8) & 0xFFFF) / 655.35f >= roll_chance) {
        if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: %s kill, slow-mo not rolled (%.0f%%)", kKillNames[kind], roll_chance);
        return;
    }
    active = true;
    is_hitstop = false;
    started = g_time;
    cur_speed = g_cfg.slowmo_speed;
    cur_recover = g_cfg.slowmo_recover;
    cur_cooldown = g_cfg.slowmo_cooldown;
    frozen_for = 0;
    fine_hold_until = g_time + 4.0;
    fine_time::set(true);
    if (g_cfg.kill_cam) {
        hold = (std::max)(g_cfg.slowmo_seconds, g_cfg.cam_seconds[kind]);
        if (g_cfg.cam_adv[kind] && start_adv(victim, a, kind)) {
            set_scale(kFreezeScale);
        } else {
            set_scale(cur_speed);
            start_cam(victim, a, b, hold);
        }
    } else {
        // Seamless slow-mo: smooth combat slowdown without hijacking camera or player control.
        adv = false;
        hold = g_cfg.slowmo_seconds;
        set_scale(cur_speed);
    }
    if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: %s kill, %s (%.2fx)%s", kKillNames[kind],
                        g_cfg.kill_cam ? (adv ? "advanced kill cam" : "basic kill cam") : "seamless slow-mo",
                        cur_speed, cam ? "" : " without camera");
}
void trigger_hitstop(float speed, float duration_s, float cooldown_s)
{
    if (!g_cfg.melee_hitstop || active || g_time < next_hitstop_allowed) return;
    float now = 0;
    if (!read_scale(now) || now < .99f || now > 1.01f) return;
    fine_time::set(true);
    if (!fine_time::patched) return; // avoid 1/30 s step freeze when fine_time is unavailable
    fine_hold_until = g_time + 4.0;
    active = true;
    is_hitstop = true;
    adv = false;
    started = g_time;
    hold = duration_s;
    frozen_for = 0;
    cur_speed = speed;
    cur_recover = (std::min)(.04f, duration_s);
    cur_cooldown = cooldown_s;
    set_scale(cur_speed);
}
void end()
{
    release_cam();
    active = false;
    fine_hold_until = g_time + 4.0;
    // each has its own cooldown: a punch never holds back a kill's slow motion
    (is_hitstop ? next_hitstop_allowed : next_allowed) = g_time + cur_cooldown;
    is_hitstop = false;
}
void tick()
{
    // With a writable near float, toggling is a 1-ns store with no Focus overlap; fallback keeps the 4 s hold.
    if (fine_time::rw_value) {
        fine_time::set(active);
        if (!active) fine_time::sync_idle();
    } else {
        fine_time::set(active || g_time < fine_hold_until);
    }
    const auto player = vise::game::Player::local(g_inv).ped_handle();
    if (player.valid() && g_inv.call<bool>(vise::natives::PED::IS_PED_SHOOTING, player)) last_shot = g_time;
    if (!active) return;
    float now = 0;
    if (!read_scale(now) || std::fabs(now - last_set) > .02f) { end(); return; } // another script or mod changed the speed: theirs now
    move_cam();
    const double t = g_time - started - frozen_for;
    if (t < 0) {
        set_scale(kFreezeScale); // advanced: frozen while the camera flies in
    } else if (t < hold) {
        set_scale(cur_speed);
    } else if (t < hold + cur_recover) {
        release_cam(); // ease back to your view while the speed comes back
        const float k = float((t - hold) / cur_recover);
        set_scale(cur_speed + (1.f - cur_speed) * k * k * (3.f - 2.f * k));
    } else {
        set_scale(1.f);
        end();
    }
}
void stop()
{
    release_cam();
    if (active) set_scale(1.f);
    active = is_hitstop = false;
    fine_hold_until = 0;
    fine_time::set(false);
}
} // namespace slowmo

// Progressive facial bruising & blood decals for Brutal Fistfights.
void apply_facial_injury(const vise::NativeHandle& ped, int hits)
{
    if (!g_cfg.melee_facial_injuries || hits < 2) return;
    // Verified 1.0.2.1 head/neck wound pack hash from vfxbloodinfo (applied with delay=0.0, mult=1.0).
    constexpr uint32_t kHeadNeckPack = 0xCE0CA3B7u;
    g_inv.invoke_void(vise::natives::PED::APPLY_PED_DAMAGE_PACK, ped, kHeadNeckPack, 0.0f, 1.0f);
}

// Optional ambient-only corpse retention (off by default). Only retains street population types 1..5,
// never story mission (7) or scripted scene (8) peds, and releases everything on expiry, range, or disable.
namespace corpses {
struct Claimed {
    vise::NativeHandle ped{};
    double claimed_at = 0;
};
std::vector<Claimed> g_list;

void release_one(vise::NativeHandle ped)
{
    if (ped.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, ped)) {
        g_inv.invoke_void(vise::natives::ENTITY::SET_PED_AS_NO_LONGER_NEEDED, &ped);
    }
}

void release_all()
{
    for (const auto& c : g_list) release_one(c.ped);
    g_list.clear();
}

void claim(const vise::NativeHandle& ped)
{
    if (!g_cfg.keep_corpses || !ped.valid()) return;
    for (const auto& c : g_list) if (c.ped.lo == ped.lo && c.ped.hi == ped.hi) return;
    const uint32_t pop = g_inv.call<uint32_t>(vise::natives::ENTITY::GET_ENTITY_POPULATION_TYPE, ped);
    if (pop < 1u || pop > 5u) return; // ambient street peds only; never mission (7) or scene (8)
    const size_t cap = size_t(std::clamp(g_cfg.max_corpses, 1.f, 32.f));
    while (g_list.size() >= cap) {
        release_one(g_list.front().ped);
        g_list.erase(g_list.begin());
    }
    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_AS_MISSION_ENTITY, ped, true, true);
    g_list.push_back({ped, g_time});
}

void tick()
{
    if (!g_cfg.keep_corpses) {
        if (!g_list.empty()) release_all();
        return;
    }
    if (g_list.empty()) return;
    static double next_check = 0;
    if (g_time < next_check) return;
    next_check = g_time + 0.25; // 4 Hz is plenty for distance/TTL cleanup
    const auto player = vise::game::Player::local(g_inv).ped_handle();
    const bool have_player = player.valid();
    const auto you = have_player ? g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, player, true) : vise::Vec3{};
    const double ttl = std::clamp(double(g_cfg.corpse_seconds), 10.0, 900.0);
    const size_t cap = size_t(std::clamp(g_cfg.max_corpses, 1.f, 32.f));
    while (g_list.size() > cap) {
        release_one(g_list.front().ped);
        g_list.erase(g_list.begin());
    }
    for (size_t i = 0; i < g_list.size();) {
        auto& c = g_list[i];
        bool drop_it = !g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, c.ped) || (g_time - c.claimed_at >= ttl);
        if (!drop_it && have_player) {
            const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, c.ped, true);
            const float dx = at.x - you.x, dy = at.y - you.y, dz = at.z - you.z;
            if (dx * dx + dy * dy + dz * dz > 80.f * 80.f) drop_it = true;
        }
        if (drop_it) {
            release_one(c.ped);
            g_list.erase(g_list.begin() + ptrdiff_t(i));
        } else {
            ++i;
        }
    }
}
} // namespace corpses

// ------------------------------------------------------------------ aftermath: blood
//
// After a cut, follow the body until it lands, then pool blood on the floor around it.

struct Fall {
    vise::NativeHandle ped{};
    double cut_at = 0;
    bool whole = false;     // whole-body burst
    int parts = 0;          // pieces cut off
    bool airborne = false;
    bool kill = false;      // fatal cut still to be applied
};
std::vector<Fall> g_falls;
Rng g_rng{0xC0FFEEu};

void spill(const vise::NativeHandle& ped, const vise::Vec3& at, bool whole, int parts)
{
    if (!g_cfg.blood_pools) return;
    g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOLS_FOR_PED, ped);
    // more pools, spread wider, for bigger messes
    const int pools = whole ? g_cfg.blood_amount : (std::max)(1, g_cfg.blood_amount * (1 + parts) / 4);
    const float spread = whole ? 1.4f : .8f;
    for (int i = 0; i < pools; ++i) {
        const float a = g_rng.next() * 6.2831853f, r = spread * std::sqrt(g_rng.next());
        const vise::Vec3 p{at.x + std::cos(a) * r, at.y + std::sin(a) * r, at.z};
        g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, p);
    }
}



constexpr uint64_t kHeadMask = 1ull;            // head: instant death
constexpr uint64_t kLegMask = 0x3Full << 9;      // feet, calves, thighs (bits 9..14): bleed out
constexpr uint64_t kSmallMask = (1ull << 3) | (1ull << 6) | (1ull << 9) | (1ull << 12); // hands and feet

void kill_now(const vise::NativeHandle& ped)
{
    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, ped, int32_t(0), vise::NativeHandle{}, false, false);
}

// Limp ragdoll ("relax"), the same request Quicksilver's touch-ragdoll uses.
bool drop_limp(const vise::NativeHandle& ped, int32_t ms)
{
    alignas(16) static int32_t req[64]{};
    std::memset(req, 0, sizeof req);
    req[0] = static_cast<int32_t>(0x4349E22Bu); // joaat("relax")
    req[1] = ms;
    req[2] = ms + 1000;
    g_inv.invoke_void(vise::natives::PED::SET_PED_CAN_RAGDOLL, ped, true);
    g_inv.invoke_void(vise::natives::PED::CLEAR_RAGDOLL_BLOCKING_FLAGS, ped, static_cast<int>(0x3FFFFu & ~0x1000u));
    return g_inv.call<bool>(vise::natives::PED::_REQUEST_RAGDOLL_FOR_PED, ped, static_cast<void*>(req));
}

// The game's own dying state. Argument shapes read from the 1.0.2.1 native handlers.
// The ped does not die when injured, is held at an injury level, gets the game's bleed-out time and its
// injured locomotion. What the game then reports (dying, writhing) is logged.
constexpr uint64_t SET_PED_DIES_WHEN_INJURED = 0x3AF3ADE13DC2D490ull;   // (ped, bool)
constexpr uint64_t SET_PED_MIN_INJURY_LEVEL = 0xD4284D0DB6C62766ull;    // (ped, int 0..6)
constexpr uint64_t SET_PED_BLEEDOUT_TIME = 0xF7BC525D02CEA2CFull;       // (ped, float)
constexpr uint64_t FAKE_SET_PED_LOCO_INJURED = 0xA7167B7E74C34F7Eull;   // (ped, bool, float)
constexpr uint64_t IS_PED_DYING = 0x8056C6514B649B62ull;                // (ped) -> bool

// Maimed or badly hurt: down in the dying state, health drained to zero, blood keeps pooling under them.
struct Bleeder {
    vise::NativeHandle ped{};
    double start = 0, next_pool = 0, next_drop = 0, next_report = 0;
    int32_t from = 0;
    int reports = 0;
    bool survive = false; // lives on: down and writhing, never bled out
};
std::vector<Bleeder> g_bleeders;

struct BledOut { vise::NativeHandle ped{}; double until = 0; };
BledOut g_bled[16]{};
int g_bled_next = 0;
bool is_bleeding(const vise::NativeHandle& ped)
{
    for (auto& b : g_bleeders) if (b.ped.lo == ped.lo && b.ped.hi == ped.hi) return true;
    for (auto& b : g_bled) if (b.until > g_time && b.ped.lo == ped.lo && b.ped.hi == ped.hi) return true;
    return false;
}

void enter_dying(const vise::NativeHandle& ped, bool survive = false)
{
    g_inv.invoke_void(SET_PED_DIES_WHEN_INJURED, ped, false);
    g_inv.invoke_void(SET_PED_MIN_INJURY_LEVEL, ped, int32_t(g_cfg.dying_level));
    g_inv.invoke_void(SET_PED_BLEEDOUT_TIME, ped, survive ? 3600.f : g_cfg.bleed_seconds); // survivors: the game never bleeds them out
    g_inv.invoke_void(FAKE_SET_PED_LOCO_INJURED, ped, true, 1.0f);
}

void start_bleeding(const vise::NativeHandle& ped, const char* why, bool survive = false)
{
    for (auto& b : g_bleeders)
        if (b.ped.lo == ped.lo && b.ped.hi == ped.hi) {
            // already down: a fatal loss on top of a survivable one ends the survival
            if (b.survive && !survive) {
                b.survive = false;
                b.start = g_time;
                b.from = (std::max)(g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, ped), int32_t(2));
                if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: %s on top, now bleeding out over %.0fs", why, g_cfg.bleed_seconds);
            }
            return;
        }
    if (g_bleeders.size() >= 32) {
        // full: let the longest survivor go (it stays as it is), or kill a new fatal one at once
        size_t oldest = g_bleeders.size();
        for (size_t i = 0; i < g_bleeders.size(); ++i)
            if (g_bleeders[i].survive && (oldest == g_bleeders.size() || g_bleeders[i].start < g_bleeders[oldest].start)) oldest = i;
        if (oldest == g_bleeders.size()) { if (!survive) kill_now(ped); return; }
        g_bleeders[oldest] = g_bleeders.back();
        g_bleeders.pop_back();
    }
    const int32_t hp = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, ped);
    if (g_cfg.dying) enter_dying(ped, survive);
    else drop_limp(ped, 8000);
    Bleeder b{ped, g_time, g_time + 1.5, g_time + 1.0, g_time + 1.0, (std::max)(hp, int32_t(2)), 0};
    b.survive = survive;
    g_bleeders.push_back(b);
    if (g_cfg.log) {
        if (survive) logf(VISE_LOG_INFO, "overkill: %s, %s and lives on", why, g_cfg.dying ? "down writhing" : "down");
        else logf(VISE_LOG_INFO, "overkill: %s, %s over %.0fs", why,
                  g_cfg.dying ? "dying state (crawl and bleed out)" : "down and bleeding out", g_cfg.bleed_seconds);
    }
}


void bleed_tick()
{
    for (size_t i = 0; i < g_bleeders.size();) {
        Bleeder& b = g_bleeders[i];
        const bool exists = g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, b.ped);
        bool done = !exists || g_inv.call<bool>(vise::natives::PED::IS_PED_DEAD_OR_DYING, b.ped, true);
        if (done && exists && b.survive && g_cfg.log)
            logf(VISE_LOG_INFO, "overkill: a survivor died anyway after %.1fs (health %d)", g_time - b.start,
                 g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped));
        if (!done && b.survive) {
            // lives on: held well clear of death, whatever the game's injured state does to their health
            const int32_t keep = (std::max)(b.from, int32_t(60));
            if (g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped) < keep)
                g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, b.ped, keep, vise::NativeHandle{}, false, false);
        }
        if (!done) {
            const double t = b.survive ? 0.0 : (g_time - b.start) / g_cfg.bleed_seconds;
            if (t >= 1.0) {
                kill_now(b.ped);
                if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: bled out");
                done = true;
            } else {
                if (g_cfg.dying) {
                    // keep the game's dying state asked for; report what the game makes of it
                    if (g_time >= b.next_drop) { enter_dying(b.ped, b.survive); b.next_drop = g_time + 1.0; }
                    if (g_cfg.log && b.reports < 4 && g_time >= b.next_report) {
                        ++b.reports;
                        b.next_report = g_time + 2.0;
                        // (not IS_PED_IN_WRITHE: in 1.0.2.1 it faults inside the game's native lock and hangs the game)
                        logf(VISE_LOG_INFO, "overkill: dying ped after %.1fs: dying=%d ragdoll=%d health=%d",
                             g_time - b.start, g_inv.call<bool>(IS_PED_DYING, b.ped) ? 1 : 0,
                             g_inv.call<bool>(vise::natives::PED::IS_PED_RAGDOLL, b.ped) ? 1 : 0,
                             g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped));
                    }
                } else if (g_time >= b.next_drop && !g_inv.call<bool>(vise::natives::PED::IS_PED_RAGDOLL, b.ped)) {
                    // stay down: ask again whenever they are not ragdolled (trying to get up)
                    drop_limp(b.ped, 8000);
                    b.next_drop = g_time + .5;
                }
                const int32_t hp = (std::max)(int32_t(1), int32_t(b.from * (1.0 - t)));
                if (hp < g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped))
                    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, b.ped, hp, vise::NativeHandle{}, false, false);
                if (g_cfg.blood_pools && g_time >= b.next_pool && g_time - b.start < g_cfg.bleed_seconds) {
                    b.next_pool = g_time + 2.0;
                    const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, b.ped, true);
                    const float h = g_inv.call<float>(vise::natives::ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, b.ped);
                    const float a = g_rng.next() * 6.2831853f, r = .5f * g_rng.next();
                    const vise::Vec3 p{at.x + std::cos(a) * r, at.y + std::sin(a) * r, at.z - (std::isfinite(h) ? h : 0.f)};
                    g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, p);
                }
            }
        }
        if (done) {
            g_bled[g_bled_next++ % 16] = {b.ped, g_time + 5.0};
            g_bleeders[i] = g_bleeders.back();
            g_bleeders.pop_back();
        }
        else ++i;
    }
}

void queue_aftermath(const vise::NativeHandle& ped, uint64_t limbs, bool whole, bool alive)
{
    int parts = 0;
    for (uint64_t m = limbs; m; m &= m - 1) ++parts;
    const bool kill = alive && g_cfg.fatal_cuts && (whole || (limbs & kHeadMask));
    if (alive && g_cfg.fatal_cuts && !kill && limbs) {
        // a hand or a foot, or a larger piece: each with its own chance to live on
        const bool hand_foot = (limbs & ~kSmallMask) == 0;
        const bool lives = g_rng.next() * 100.f < (hand_foot ? g_cfg.survive_small : g_cfg.survive_large);
        const char* why = hand_foot ? ((limbs & kLegMask) ? "lost a foot" : "lost a hand") : ((limbs & kLegMask) ? "lost a leg" : "lost an arm");
        start_bleeding(ped, why, lives);
    }
    if (g_falls.size() < 64) g_falls.push_back({ped, g_time, whole, parts, false, kill});
    else if (kill) kill_now(ped);
}

void aftermath_tick()
{
    for (size_t i = 0; i < g_falls.size();) {
        Fall& f = g_falls[i];
        const double age = g_time - f.cut_at;
        bool done = age > 4.0 || !g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, f.ped);
        if (!done && f.kill && age > .05) {
            // a tick after the cut, so the dismemberment request is already processed
            f.kill = false;
            if (!g_inv.call<bool>(vise::natives::PED::IS_PED_DEAD_OR_DYING, f.ped, true)) {
                kill_now(f.ped);
                if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: fatal cut (%s), ped killed", f.whole ? "whole body" : "head");
            }
        }
        if (!done) {
            const float height = g_inv.call<float>(vise::natives::ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, f.ped);
            const auto vel = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_VELOCITY, f.ped);
            if (height > .9f || vel.z < -2.f) f.airborne = true;
            // on the floor: low and no longer dropping (thrown bodies must have left the ground first)
            const bool down = std::isfinite(height) && height < .6f && vel.z > -1.2f && (f.airborne || age > .35);
            if (down || age > 3.0) {
                const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, f.ped, true);
                const vise::Vec3 floor{at.x, at.y, at.z - (std::isfinite(height) ? height : 0.f)};
                spill(f.ped, floor, f.whole, f.parts);
                if (g_cfg.log)
                    logf(VISE_LOG_INFO, "overkill: body landed %.2fs after the cut (%s, %d part(s), height %.2f) -> blood=%d",
                         age, f.whole ? "whole body" : "limb", f.parts, height, g_cfg.blood_pools);
                done = true;
            }
        }
        if (done) { g_falls[i] = g_falls.back(); g_falls.pop_back(); }
        else ++i;
    }
}

// ------------------------------------------------------------------ weapon tuning
// What it takes to cut, in three layers: Simple (one set for everything), per weapon type, per weapon. A type or
// weapon without its own settings uses the layer above; the tuning mode says how deep to look.
enum TuneMode { ModeSimple, ModeType, ModeWeapon };
constexpr const char* kModeKeys[3] = {"Simple", "ByType", "ByWeapon"};
enum TunePart { TpHead, TpHand, TpForearm, TpUpperArm, TpFoot, TpCalf, TpThigh, TpTorso, kTuneParts };
constexpr const char* kTunePartKeys[kTuneParts] = {"head", "hand", "forearm", "upperarm", "foot", "calf", "thigh", "torso"};
constexpr float kNever = 2.f; // above any hit: this part never comes off

struct Tune {
    bool own = false; // types and weapons: off = use the layer above
    bool cut = true;  // can dismember at all (the torso's dying state still applies)
    // share of max health one hit must remove; the torso's puts them in the dying state
    float need[kTuneParts] = {.5f, .1f, .2f, .35f, .1f, .2f, .35f, .5f};
    float fall_from = 0, fall_to = 0, fall_min = 1; // range falloff: full to fall_from, fall_min left past fall_to (0: none)
    float drop = .4f;                               // chance a cut limb drops away rather than being blasted off
    // how much of the hit counts at this range
    float strength(float dist) const
    {
        if (fall_to <= 0 || dist <= fall_from) return 1.f;
        if (dist >= fall_to) return fall_min;
        return 1.f - (1.f - fall_min) * (dist - fall_from) / (std::max)(fall_to - fall_from, .1f);
    }
};

// Weapon types: the game's own weapon groups, SMGs split by whether the game calls them one-handed.
enum WType { TPistol, TRevolver, TCompactSmg, TSmg, TShotgun, TRifle, TRepeater, TSniper, TMg, TLauncher, TThrown,
             TBlade, TBlunt, TExplosion, TVehicle, TOther, kTypes };
constexpr const char* kTypeKeys[kTypes] = {"Pistols", "Revolvers", "CompactSMGs", "SMGs", "Shotguns", "Rifles",
                                           "Repeaters", "SniperRifles", "MachineGuns", "Launchers", "Thrown",
                                           "Blades", "Blunt", "Explosions", "Vehicles", "Other"};
constexpr const char* kTypeNames[kTypes] = {"Pistols", "Revolvers", "Compact SMGs", "SMGs", "Shotguns", "Rifles",
                                            "Repeaters", "Sniper rifles", "Machine guns", "Launchers", "Thrown",
                                            "Blades", "Blunt weapons", "Explosions (any source)", "Vehicles",
                                            "Fists and other"};
// The game's weapon group hashes (GET_WEAPONTYPE_GROUP).
constexpr uint32_t kGroupMg = 0x451B04BC, kGroupPistol = 0x18D5FA97, kGroupRepeater = 0xDC8FB3E9,
                   kGroupRevolver = 0xBE5B8969, kGroupRifle = 0x39D5C192, kGroupShotgun = 0x33431399,
                   kGroupSmg = 0xC6E9A5C5, kGroupSniper = 0xB7BBD827, kGroupMelee = 0xD49321D4,
                   kGroupThrown = 0x5C4C5883, kGroupHeavy = 0xA27A4F9F, kGroupLauncher = 0x992827F7;

// How hard a weapon hits, in real-world terms; each class has a Realistic Weapons and a Rockstar Weapons tuning.
enum PClass { PcNone, PcSmall, PcPistol, PcMagnum, PcIntermediate, PcFull, PcFifty, PcBuck, PcSawn, PcLongBuck,
              PcExplosive, PcHeavyBlade, PcKnife, PcHeavyBlunt, PcVehicle };

struct WeaponDef { uint32_t hash; const char* name; WType type; PClass cls; };
// GTA VI 1.0.2.1 weapons (hashes as the game gives them) and the closest real-world equivalent's power.
// `type` is the expected type: the game's own group decides at runtime.
constexpr WeaponDef kWeapons[] = {
    {0x63701876u, "Duke 1922", TPistol, PcPistol},            {0x29EB8AE0u, "Fairview Kalinga .50", TPistol, PcMagnum},
    {0xB46F4EFEu, "Girardi ES18", TPistol, PcPistol},         {0x362C337Eu, "Girardi ES9", TPistol, PcPistol},
    {0x5875B5DCu, "Klose K17", TPistol, PcPistol},            {0x58A6DAA2u, "Klose K17 MCD", TPistol, PcPistol},
    {0x9FCAD864u, "Schlamm DRX", TPistol, PcPistol},          {0xA0F6D6A7u, "Scorpio Nipper .38", TPistol, PcSmall},
    {0x63900E61u, "Duke Mustang .357", TRevolver, PcMagnum},  {0xB0942FB7u, "Hawk & Little .38", TRevolver, PcSmall},
    {0x796A1F2Au, "Hawk & Little Morgan", TRevolver, PcMagnum}, {0xA96D4140u, "Scorpio Akulus", TRevolver, PcMagnum},
    {0x40C2BFB8u, "Wortham WCR1", TRevolver, PcMagnum},
    {0x78F78BADu, "AdB PD-90", TSmg, PcPistol},               {0x5EA6E528u, "BZI Vatra", TCompactSmg, PcSmall},
    {0x3B209582u, "Deever Tech DSG", TCompactSmg, PcPistol},  {0x42A2194Au, "Schlamm DW-9", TCompactSmg, PcPistol},
    {0x9B877501u, "Vom Feuer VF5", TSmg, PcPistol},           {0xEDDA1BF8u, "Vom Feuer VF5C", TCompactSmg, PcPistol},
    {0x241C85A2u, "Wortham W-10", TCompactSmg, PcPistol},     {0x817F229Bu, "Zhang Wu Type 9", TSmg, PcPistol},
    {0x73C0E6BDu, "Fortune & Son Gorse 425", TShotgun, PcBuck}, {0xF238661Cu, "Fortune & Son Moreland 850", TShotgun, PcBuck},
    {0x2E40179Cu, "Girardi AZ1200", TShotgun, PcBuck},        {0xA4C51AAEu, "Girardi Super400", TShotgun, PcBuck},
    {0x218CBD7Du, "Girardi Verro", TShotgun, PcBuck},         {0x8A47693Cu, "Goodwin Comshot 12", TShotgun, PcBuck},
    {0x62315124u, "Kozlov KVGA-12", TShotgun, PcBuck},        {0x6EE185ACu, "Mason & Keen Longshot", TShotgun, PcLongBuck},
    {0xDD26FA33u, "Mason & Keen Shortstraw", TShotgun, PcSawn}, {0x3A7F4DE1u, "Shrewsbury Drifter", TShotgun, PcBuck},
    {0xF6A49C8Cu, "Shrewsbury Hobo", TShotgun, PcSawn},
    {0xD20C3144u, "AdB FRA", TRifle, PcFull},                 {0x298D4E30u, "Duke 556", TRifle, PcIntermediate},
    {0x1CDD313Eu, "Hillinger Heathen", TRifle, PcIntermediate}, {0x01B42DD9u, "Kozlov Hind", TRifle, PcIntermediate},
    {0x5DD5E66Du, "Kozlov KZ-59", TRifle, PcIntermediate},    {0xB371B958u, "Vom Feuer VF-G1", TRifle, PcFull},
    {0xE685E32Fu, "Hawk & Little Mediator", TRifle, PcIntermediate}, {0xACBF3E81u, "Hillinger M306", TRifle, PcIntermediate},
    {0xCF339C0Du, "Hillinger M306 TMR", TRifle, PcFull},      {0x77080F3Eu, "Wortham W-14", TRifle, PcFull},
    {0x5694B416u, "Wortham W-22", TRifle, PcSmall},
    {0xF6F083A9u, "Fairview FF-50", TSniper, PcFifty},        {0x2F824957u, "Fairview FF-SR", TSniper, PcFull},
    {0x13A8DC79u, "Fortune & Son Laird 350", TSniper, PcFull}, {0x3DB03763u, "Shrewsbury SM-69", TSniper, PcFull},
    {0xC4E9D4EDu, "Shrewsbury SMS-01", TSniper, PcFull},
    {0xD1882243u, "AdB M350 Combat MG", TMg, PcFull},         {0xF2FB85F4u, "Goodwin LMG 6", TMg, PcIntermediate},
    {0x9C7767FEu, "Arras Bullhead", TLauncher, PcExplosive},  {0x7115D13Au, "Deever Tech GLR40", TLauncher, PcExplosive},
    {0x1FEF3CBDu, "Hauners H-AT RPG", TLauncher, PcExplosive}, {0x9A605B86u, "Hillinger Boomer", TLauncher, PcExplosive},
    {0xCECD88ABu, "Arras Flasher", TLauncher, PcNone},        {0xF591E1D5u, "Coil Shocker", TOther, PcNone},
    {0x82ACE2D4u, "Flash Grenade", TThrown, PcNone},          {0xC24E18BFu, "Frag Grenade", TThrown, PcExplosive},
    {0x517AB3F0u, "Molotov", TThrown, PcNone},                {0x25EAE03Cu, "Sticky Bomb", TThrown, PcExplosive},
    {0xA856495Au, "Aluminum Bat", TBlunt, PcNone},            {0x29E48687u, "Baseball Bat", TBlunt, PcNone},
    {0x304358EDu, "Baton", TBlunt, PcNone},                   {0xE9578D10u, "Brass Knuckles", TBlunt, PcNone},
    {0x8D6185FCu, "Bushcraft Knife", TBlade, PcKnife},        {0x98E79C22u, "Chef's Knife", TBlade, PcKnife},
    {0xF59F9D17u, "Claw Hammer", TBlunt, PcNone},             {0xD5B28DE0u, "Cleaver", TBlade, PcHeavyBlade},
    {0x92B24A47u, "Club Hammer", TBlunt, PcNone},             {0x4969611Cu, "Combat Knife", TBlade, PcKnife},
    {0xD39BACD9u, "Crowbar", TBlunt, PcNone},                 {0xEC26DA4Au, "Diving Knife", TBlade, PcKnife},
    {0xBB98E9A9u, "EDC Knife", TBlade, PcKnife},              {0x1F1A340Cu, "Fillet Knife", TBlade, PcKnife},
    {0x6B992EEEu, "Hunting Knife", TBlade, PcKnife},          {0xED6E6008u, "Machete", TBlade, PcHeavyBlade},
    {0x72E7B75Cu, "Mallet", TBlunt, PcNone},                  {0x2EDAFB4Bu, "Pipe", TBlunt, PcNone},
    {0xDC972F17u, "Pipe Wrench", TBlunt, PcNone},             {0x25DCBACCu, "Pool Cue", TBlunt, PcNone},
    {0xFB1F3128u, "Shovel", TBlunt, PcNone},                  {0x027DF103u, "Sledgehammer", TBlunt, PcHeavyBlunt},
    {0x44B3E022u, "Spade", TBlunt, PcNone},                   {0xA17B7528u, "Survival Knife", TBlade, PcKnife},
    {0x3DEF9F33u, "Switchblade", TBlade, PcKnife},            {0xC64CC482u, "Torque Wrench", TBlunt, PcNone},
    {0x8A545EC9u, "Vegetable Knife", TBlade, PcKnife},        {0x6531E559u, "Wrench", TBlunt, PcNone},
};
constexpr int kWeaponCount = int(sizeof kWeapons / sizeof kWeapons[0]);
// the class a type's own settings come from
// Each weapon's damage per hit as the game sets it (its weapon data, 1.0.2.1: packs.rpf), and shotgun pellets per
// shot. Rockstar Weapons follows these, and a hit on a corpse counts as this share of a person's 150 health.
struct GameDamage { uint32_t hash; float damage; int pellets; };
constexpr GameDamage kGameDamage[] = {
    {0x63701876u, 40.f, 1}, {0x29EB8AE0u, 60.f, 1}, {0xB46F4EFEu, 23.f, 1}, {0x362C337Eu, 23.f, 1},
    {0x5875B5DCu, 25.f, 1}, {0x58A6DAA2u, 25.f, 1}, {0x9FCAD864u, 30.f, 1}, {0xA0F6D6A7u, 20.f, 1},
    {0x63900E61u, 45.f, 1}, {0xB0942FB7u, 35.f, 1}, {0x796A1F2Au, 50.f, 1}, {0xA96D4140u, 55.f, 1},
    {0x40C2BFB8u, 25.f, 1}, {0x78F78BADu, 26.f, 1}, {0x5EA6E528u, 18.f, 1}, {0x3B209582u, 16.f, 1},
    {0x42A2194Au, 22.f, 1}, {0x9B877501u, 22.f, 1}, {0xEDDA1BF8u, 22.f, 1}, {0x241C85A2u, 16.f, 1},
    {0x817F229Bu, 18.f, 1}, {0x73C0E6BDu, 18.f, 8}, {0xF238661Cu, 18.f, 8}, {0x2E40179Cu, 21.f, 8},
    {0xA4C51AAEu, 21.f, 8}, {0x218CBD7Du, 21.f, 8}, {0x8A47693Cu, 27.f, 8}, {0x62315124u, 21.f, 8},
    {0x6EE185ACu, 30.f, 8}, {0xDD26FA33u, 30.f, 8}, {0x3A7F4DE1u, 30.f, 8}, {0xF6A49C8Cu, 30.f, 8},
    {0xD20C3144u, 26.f, 1}, {0x298D4E30u, 22.f, 1}, {0x1CDD313Eu, 30.f, 1}, {0x01B42DD9u, 20.f, 1},
    {0x5DD5E66Du, 20.f, 1}, {0xB371B958u, 22.f, 1}, {0xE685E32Fu, 27.f, 1}, {0xACBF3E81u, 35.f, 1},
    {0xCF339C0Du, 35.f, 1}, {0x77080F3Eu, 30.f, 1}, {0x5694B416u, 14.f, 1}, {0xF6F083A9u, 120.f, 1},
    {0x2F824957u, 120.f, 1}, {0x13A8DC79u, 70.f, 1}, {0x3DB03763u, 70.f, 1}, {0xC4E9D4EDu, 70.f, 1},
    {0xD1882243u, 55.f, 1}, {0xF2FB85F4u, 65.f, 1}, {0x9C7767FEu, 50.f, 1}, {0x7115D13Au, 50.f, 1},
    {0x1FEF3CBDu, 90.f, 1}, {0x9A605B86u, 50.f, 1}, {0xCECD88ABu, 1.f, 1}, {0xF591E1D5u, 1.f, 1},
    {0x82ACE2D4u, 3.5f, 1}, {0xC24E18BFu, 3.5f, 1}, {0x517AB3F0u, 3.5f, 1}, {0x25EAE03Cu, 3.5f, 1},
    {0xA856495Au, 70.f, 1}, {0x29E48687u, 70.f, 1}, {0x304358EDu, 70.f, 1}, {0xE9578D10u, 15.f, 1},
    {0x8D6185FCu, 150.f, 1}, {0x98E79C22u, 150.f, 1}, {0xF59F9D17u, 70.f, 1}, {0xD5B28DE0u, 150.f, 1},
    {0x92B24A47u, 70.f, 1}, {0x4969611Cu, 150.f, 1}, {0xD39BACD9u, 70.f, 1}, {0xEC26DA4Au, 150.f, 1},
    {0xBB98E9A9u, 121.f, 1}, {0x1F1A340Cu, 150.f, 1}, {0x6B992EEEu, 150.f, 1}, {0xED6E6008u, 150.f, 1},
    {0x72E7B75Cu, 70.f, 1}, {0x2EDAFB4Bu, 70.f, 1}, {0xDC972F17u, 70.f, 1}, {0x25DCBACCu, 70.f, 1},
    {0xFB1F3128u, 90.f, 1}, {0x027DF103u, 90.f, 1}, {0x44B3E022u, 70.f, 1}, {0xA17B7528u, 150.f, 1},
    {0x3DEF9F33u, 121.f, 1}, {0xC64CC482u, 70.f, 1}, {0x8A545EC9u, 150.f, 1}, {0x6531E559u, 70.f, 1}};
float game_hit(uint32_t hash)
{
    for (const auto& g : kGameDamage) if (g.hash == hash) return (std::min)(1.f, g.damage * float(g.pellets) / 150.f);
    return -1.f;
}

constexpr PClass kTypeClass[kTypes] = {PcPistol, PcMagnum, PcPistol, PcPistol, PcBuck, PcIntermediate, PcFull,
                                       PcFull, PcFull, PcExplosive, PcExplosive, PcKnife, PcNone, PcExplosive,
                                       PcVehicle, PcNone};

// The two built-in tunings. Realistic Weapons: what the closest real weapon could plausibly do (most guns never take a
// limb off). Rockstar Weapons: the same order of power, scaled so every gun can cut given a heavy enough hit.
Tune class_tune(PClass c, bool scaled)
{
    constexpr float N = kNever;
    Tune t;
    t.own = true;
    auto set = [&](std::initializer_list<float> v) { int i = 0; for (float x : v) t.need[i++] = x; };
    auto fall = [&](float a, float b, float m) { t.fall_from = a; t.fall_to = b; t.fall_min = m; };
    t.cut = true;
    switch (c) {
    case PcNone: t.cut = false; set({N, N, N, N, N, N, N, .5f}); t.drop = .4f; break;
    case PcSmall:
        if (scaled) set({N, .3f, .5f, N, .3f, .55f, N, .5f}); else { t.cut = false; set({N, N, N, N, N, N, N, .5f}); }
        scaled ? fall(20, 80, .7f) : fall(15, 60, .5f); t.drop = .5f; break;
    case PcPistol:
        if (scaled) set({.9f, .25f, .4f, .7f, .25f, .45f, .8f, .5f}); else { t.cut = false; set({N, N, N, N, N, N, N, .5f}); }
        scaled ? fall(20, 80, .7f) : fall(15, 60, .5f); t.drop = .5f; break;
    case PcMagnum:
        if (scaled) set({.6f, .15f, .25f, .5f, .15f, .3f, .6f, .45f}); else set({N, .6f, N, N, N, N, N, .5f});
        scaled ? fall(25, 100, .75f) : fall(20, 75, .55f); t.drop = .5f; break;
    case PcIntermediate:
        if (scaled) set({.4f, .1f, .2f, .4f, .1f, .2f, .45f, .4f}); else set({N, .5f, N, N, .6f, N, N, .45f});
        scaled ? fall(75, 400, .85f) : fall(50, 300, .7f); t.drop = .4f; break;
    case PcFull:
        if (scaled) set({.3f, .1f, .15f, .3f, .1f, .15f, .35f, .35f}); else set({.9f, .4f, .7f, N, .4f, .8f, N, .4f});
        scaled ? fall(100, 500, .85f) : fall(75, 400, .75f); t.drop = .35f; break;
    case PcFifty:
        if (scaled) set({.15f, .1f, .1f, .2f, .1f, .1f, .2f, .3f}); else set({.25f, .15f, .25f, .35f, .15f, .25f, .4f, .3f});
        if (!scaled) fall(200, 1000, .9f);
        t.drop = .2f; break;
    case PcBuck: case PcSawn: case PcLongBuck:
        if (scaled) set({.25f, .1f, .15f, .3f, .1f, .15f, .35f, .35f}); else set({.6f, .3f, .5f, N, .3f, .6f, N, .4f});
        if (c == PcBuck) scaled ? fall(5, 15, 0) : fall(3, 12, 0);
        else if (c == PcSawn) scaled ? fall(3, 10, 0) : fall(2, 8, 0);
        else scaled ? fall(7, 20, 0) : fall(5, 18, 0);
        t.drop = c == PcSawn ? .1f : .2f; break;
    case PcExplosive:
        if (scaled) set({.1f, .1f, .1f, .1f, .1f, .1f, .1f, .25f}); else set({.3f, .2f, .2f, .25f, .2f, .2f, .3f, .3f});
        t.drop = .15f; break;
    case PcHeavyBlade:
        if (scaled) set({.8f, .2f, .35f, .7f, .3f, .5f, N, .5f}); else set({N, .4f, .6f, N, N, N, N, .5f});
        t.drop = 1.f; break;
    case PcKnife:
        if (scaled) set({N, .5f, N, N, N, N, N, .5f}); else { t.cut = false; set({N, N, N, N, N, N, N, .5f}); }
        t.drop = 1.f; break;
    case PcHeavyBlunt:
        if (scaled) set({.45f, .3f, .45f, .6f, .3f, .45f, .6f, .5f}); else { t.cut = false; set({N, N, N, N, N, N, N, .5f}); }
        t.drop = 0.f; break;
    case PcVehicle:
        if (scaled) set({.5f, .35f, .35f, .45f, .35f, .35f, .45f, .4f}); else set({.8f, .6f, .6f, .7f, .6f, .6f, .7f, .6f});
        t.drop = .75f; break;
    }
    // Rockstar Weapons: every gun has the same, fairly low bar, so what the game makes each gun's hit do (its own
    // damage, the body part's multiplier, range) ranks them: a magnum or a rifle round takes a limb, a .22 rarely.
    // Falloff and how limbs come off stay per kind (shotgun pellets still spread past close range).
    if (scaled && c >= PcSmall && c <= PcLongBuck && c != PcExplosive) set({.45f, .12f, .2f, .35f, .12f, .2f, .35f, .4f});
    return t;
}

struct Tuning {
    int mode = ModeWeapon;
    Tune simple{};
    Tune types[kTypes]{};
    Tune weapons[kWeaponCount]{};
} g_tune;

// Fill types and weapons with a built-in tuning; Simple is left as it is. A weapon gets its own settings only
// where it differs from its type, so tuning a type carries every ordinary weapon of it along.
void apply_style(bool scaled)
{
    for (int t = 0; t < kTypes; ++t) g_tune.types[t] = class_tune(kTypeClass[t], scaled);
    for (int w = 0; w < kWeaponCount; ++w) {
        g_tune.weapons[w] = class_tune(kWeapons[w].cls, scaled);
        g_tune.weapons[w].own = kWeapons[w].cls != kTypeClass[kWeapons[w].type];
    }
    g_tune.mode = ModeWeapon;
}

// The weapon's type as the game groups it (cached per hash); TOther for anything it does not group.
std::unordered_map<uint32_t, int> g_type_of;
int weapon_type(uint32_t hash)
{
    if (!hash) return TOther;
    if (auto it = g_type_of.find(hash); it != g_type_of.end()) return it->second;
    // listed weapons by their list: the game files the machete and cleaver under blunt melee (not knives)
    for (const auto& w : kWeapons) if (w.hash == hash) return g_type_of[hash] = w.type;
    int t = TOther;
    if (g_inv.call<bool>(vise::natives::WEAPON::IS_WEAPON_VALID, hash)) {
        const uint32_t g = static_cast<uint32_t>(g_inv.call<int32_t>(vise::natives::WEAPON::GET_WEAPONTYPE_GROUP, hash));
        switch (g) {
        case kGroupPistol: t = TPistol; break;
        case kGroupRevolver: t = TRevolver; break;
        case kGroupSmg: t = g_inv.call<bool>(vise::natives::WEAPON::_IS_WEAPON_ONE_HANDED, hash) ? TCompactSmg : TSmg; break;
        case kGroupShotgun: t = TShotgun; break;
        case kGroupRifle: t = TRifle; break;
        case kGroupRepeater: t = TRepeater; break;
        case kGroupSniper: t = TSniper; break;
        case kGroupMg: t = TMg; break;
        case kGroupHeavy: case kGroupLauncher: t = TLauncher; break;
        case kGroupThrown: t = TThrown; break;
        case kGroupMelee: t = g_inv.call<bool>(vise::natives::WEAPON::_IS_WEAPON_KNIFE, hash) ? TBlade : TBlunt; break;
        default: break;
        }
    }
    g_type_of[hash] = t;
    return t;
}
int weapon_index(uint32_t hash)
{
    for (int i = 0; i < kWeaponCount; ++i) if (kWeapons[i].hash == hash) return i;
    return -1;
}
// A listed weapon's type: the game's grouping once it can be asked, the expected one before.
int listed_type(int w) { return g_type_of.count(kWeapons[w].hash) ? g_type_of[kWeapons[w].hash] : kWeapons[w].type; }

// The settings that apply to a type or weapon (w < 0: the type itself) under the current mode.
const Tune& effective(int type, int w)
{
    if (g_tune.mode == ModeSimple) return g_tune.simple;
    if (g_tune.mode == ModeWeapon && w >= 0 && g_tune.weapons[w].own) return g_tune.weapons[w];
    if (type >= 0 && type < kTypes && g_tune.types[type].own) return g_tune.types[type];
    return g_tune.simple;
}
// What a type or weapon falls back on when it has no settings of its own.
const Tune& inherited(int type, int w)
{
    if (w >= 0 && type >= 0 && g_tune.types[type].own) return g_tune.types[type];
    return g_tune.simple;
}

// ini text of a tune: "inherit", or "cut head=0.30 ... torso=0.50 falloff=15-60:0.50 drop=0.40"
std::string tune_text(const Tune& t, bool layered)
{
    if (layered && !t.own) return "inherit";
    std::string s = t.cut ? "cut" : "nocut";
    char b[48];
    for (int p = 0; p < kTuneParts; ++p) {
        if (t.need[p] >= kNever) std::snprintf(b, sizeof b, " %s=never", kTunePartKeys[p]);
        else std::snprintf(b, sizeof b, " %s=%.2f", kTunePartKeys[p], t.need[p]);
        s += b;
    }
    if (t.fall_to > 0) std::snprintf(b, sizeof b, " falloff=%g-%g:%.2f", t.fall_from, t.fall_to, t.fall_min);
    else std::snprintf(b, sizeof b, " falloff=off");
    s += b;
    std::snprintf(b, sizeof b, " drop=%.2f", t.drop);
    return s + b;
}
// Reads what tune_text wrote; anything missing keeps `t`'s value. False for an empty text.
bool parse_tune(const char* text, Tune& t)
{
    std::string s = text;
    if (s.empty()) return false;
    if (os::same_text(s.c_str(), "inherit")) { t.own = false; return true; }
    t.own = true;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == ',' || s[i] == '\t')) ++i;
        size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != ',' && s[j] != '\t') ++j;
        std::string tok = s.substr(i, j - i);
        i = j;
        if (tok.empty()) continue;
        if (os::same_text(tok.c_str(), "cut")) { t.cut = true; continue; }
        if (os::same_text(tok.c_str(), "nocut")) { t.cut = false; continue; }
        const size_t eq = tok.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = tok.substr(0, eq), v = tok.substr(eq + 1);
        auto num = [&](const std::string& x, float lo, float hi, float def) {
            const float f = float(std::atof(x.c_str()));
            return std::isfinite(f) ? std::clamp(f, lo, hi) : def;
        };
        bool done = false;
        for (int p = 0; p < kTuneParts && !done; ++p)
            if (os::same_text(k.c_str(), kTunePartKeys[p])) {
                t.need[p] = os::same_text(v.c_str(), "never") ? kNever : num(v, .01f, 1.f, t.need[p]);
                done = true;
            }
        if (done) continue;
        if (os::same_text(k.c_str(), "drop")) t.drop = num(v, 0.f, 1.f, t.drop);
        else if (os::same_text(k.c_str(), "falloff")) {
            if (os::same_text(v.c_str(), "off")) { t.fall_to = 0; continue; }
            float a = 0, b = 0, m = 1;
            if (std::sscanf(v.c_str(), "%f-%f:%f", &a, &b, &m) >= 2 && b > a && a >= 0) {
                t.fall_from = a; t.fall_to = (std::min)(b, 5000.f); t.fall_min = std::clamp(m, 0.f, 1.f);
            }
        }
    }
    return true;
}
std::string type_key(int t) { return std::string("Type.") + kTypeKeys[t]; }
std::string weapon_key(int w) { return std::string("Weapon.") + kWeapons[w].name; }

// ------------------------------------------------------------------ detection

struct Tracked {
    uint32_t id = 0;        // pool id incl. generation; 0 = slot unused
    vise::NativeHandle handle{};
    int32_t health = 0;
    int32_t max_health = 0;
    bool skip = false;      // player or non-human
    uint64_t cut = 0;       // limbs already taken off
    double hold_until = 0;  // cut through the gore API (a bite): the scan leaves it alone until then
    double seen_at = 0;     // when the scan first saw it (just spawned: health still being set up)
    double dead_at = 0;     // when it died (0: alive)
    bool corpse_ready = false; // damage from before the death has been cleared: later hits are hits on the corpse
    int melee_hits = 0;     // landed player melee strikes in current fight
    int melee_splats = 0;   // bounded fistfight blood splats spawned for this ped
    double last_melee_at = 0;
    double last_splat_at = -100; // last blood added by a melee strike
    double last_veh_at = -100;   // rolling window for vehicle crush accumulation
    double last_veh_cut_at = -100; // cooldown between vehicle crush cuts on the same ped/corpse
    float veh_dmg = 0.f;
    bool spared_cached = false;
    double spared_checked_at = -100;
};
std::vector<Tracked> g_peds;
int g_bursts = 0;
uint32_t g_player_id = game::invalid_ped; // attacker credited for bursts
double g_settle_until = 0;                // health changes are not damage until then (loading, reload after death)
vise::NativeHandle g_last_melee_ped{};
double g_last_melee_at = -100;

// Story characters: the game's persistent characters (its named cast), and anyone it has made undamageable.
bool is_story(const vise::NativeHandle& h)
{
    if (!g_inv.call<bool>(vise::natives::ENTITY::GET_ENTITY_CAN_BE_DAMAGED, h)) return true;
    return g_inv.call<vise::NativeHandle>(vise::natives::PERSCHAR::_GET_PERSCHAR_INDEX_FROM_PED_INDEX, h).valid();
}
// Left alone like the player: your partner and your group (SpareCompanions), story characters (SpareStoryCharacters).
// partner and group: the partner ped and your group, or invalid handles to look them up here.
bool spared(const vise::NativeHandle& h, vise::NativeHandle partner = {}, vise::NativeHandle group = {})
{
    if (g_cfg.spare_story && is_story(h)) return true;
    if (!g_cfg.spare_companions) return false;
    if (!partner.valid()) partner = vise::game::Protagonist(g_inv).get_partner_ped();
    if (partner.valid() && h.lo == partner.lo && h.hi == partner.hi) return true;
    if (!group.valid()) {
        const auto player = vise::game::Player::local(g_inv).ped_handle();
        if (player.valid()) group = vise::game::Ped(g_inv, player).get_ped_group_index();
    }
    if (!group.valid()) return false;
    const vise::NativeHandle g = vise::game::Ped(g_inv, h).get_ped_group_index();
    return g.valid() && g.lo == group.lo && g.hi == group.hi;
}

// Native engine pre-damage melee scaling via PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE(player, DamageType::MELEE=2, mult).
// Scales player unarmed/blunt (and blade in training mode) damage inside Damage_ScaleByAttackerModifiers BEFORE
// Damage_ApplyToHealth, avoiding post-hit health-bar yoyo and premature injured/flee/knockout transitions.
namespace melee_scale {
constexpr int32_t kDamageTypeMelee = 2;
constexpr float kEngineMinScale = 0.05f;
bool active = false;
vise::NativeHandle ped{};
float orig_mod = 1.0f;
float applied_mod = 1.0f;
float last_written = 1.0f;
double next_refresh = 0;

inline bool same_ped(const vise::NativeHandle& h)
{
    return h.valid() && ped.valid() && h.lo == ped.lo && h.hi == ped.hi;
}

void restore()
{
    if (!active) return;
    if (ped.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, ped)) {
        // Only restore if a title script has not overwritten the modifier underneath us.
        bool script_changed = false;
        if (auto got = g_inv.try_call<float>(vise::natives::PED::_GET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE, ped, kDamageTypeMelee)) {
            if (std::isfinite(*got) && std::fabs(*got - last_written) > 1e-3f) script_changed = true;
        }
        if (!script_changed) {
            g_inv.invoke_void(vise::natives::PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE, ped, kDamageTypeMelee, orig_mod);
        }
    }
    active = false;
    ped = {};
    orig_mod = 1.0f;
    applied_mod = 1.0f;
    last_written = 1.0f;
    next_refresh = 0;
}

void update(const vise::NativeHandle& player, vise::NativeHandle partner, vise::NativeHandle your_group)
{
    if (!g_cfg.enabled || (!g_cfg.brutal_fistfights && !g_cfg.melee_training) || !player.valid()) {
        restore();
        return;
    }
    if (active && !same_ped(player)) restore();
    uint32_t cur_w = 0;
    if (auto w = vise::game::Weapon(g_inv).current_weapon(player)) cur_w = *w;
    const int wt = weapon_type(cur_w);
    const bool is_unarmed_or_blunt = cur_w == 0 || cur_w == 0x5595784Fu || wt == TBlunt;
    const bool want = g_cfg.melee_training ? (is_unarmed_or_blunt || wt == TBlade)
                                           : (g_cfg.brutal_fistfights && is_unarmed_or_blunt);
    if (!want) {
        restore();
        return;
    }
    float desired = 1.0f;
    if (g_cfg.melee_training) {
        desired = 0.10f;
    } else {
        const float max_s = std::clamp(g_cfg.melee_max_pct * 0.01f, 0.01f, 1.0f);
        const float start_s = (std::min)(max_s, std::clamp(g_cfg.melee_start_scale, 0.0f, 1.0f));
        const float step_s = std::clamp(g_cfg.melee_step_pct * 0.01f, 0.0f, 1.0f);
        const double reset_s = std::clamp(double(g_cfg.melee_reset_ms), 500.0, 10000.0) * 0.001;
        auto target = g_inv.call<vise::NativeHandle>(vise::natives::PED::GET_MELEE_TARGET_FOR_PED, player);
        bool leave_unscaled = false;
        int hits = 0;
        if (target.valid()) {
            bool matched = false;
            for (auto& t : g_peds) {
                if (t.id && t.handle.valid() && t.handle.lo == target.lo && t.handle.hi == target.hi) {
                    matched = true;
                    if (t.skip) {
                        leave_unscaled = true; // animals / non-human peds keep stock damage
                    } else {
                        if (g_time - t.spared_checked_at > 2.0) {
                            t.spared_cached = spared(target, partner, your_group);
                            t.spared_checked_at = g_time;
                        }
                        if (t.spared_cached) leave_unscaled = true; // story characters & companions keep stock damage
                        else if (g_time - t.last_melee_at <= reset_s) hits = t.melee_hits;
                    }
                    break;
                }
            }
            if (!matched) {
                if (!g_inv.call<bool>(vise::natives::PED::IS_PED_HUMAN, target) || spared(target, partner, your_group))
                    leave_unscaled = true;
            }
        } else if (g_last_melee_ped.valid() && g_time - g_last_melee_at <= reset_s) {
            // Free swing with no target lock: ramp from the most recently struck non-spared opponent.
            for (const auto& t : g_peds) {
                if (t.id && !t.skip && !t.spared_cached && t.handle.valid() &&
                    t.handle.lo == g_last_melee_ped.lo && t.handle.hi == g_last_melee_ped.hi) {
                    if (g_time - t.last_melee_at <= reset_s) hits = t.melee_hits;
                    break;
                }
            }
        }
        desired = leave_unscaled ? 1.0f : (std::max)(kEngineMinScale, (std::min)(max_s, start_s + step_s * float(hits)));
    }
    if (!active) {
        float cur = 1.0f;
        if (auto got = g_inv.try_call<float>(vise::natives::PED::_GET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE, player, kDamageTypeMelee)) {
            if (std::isfinite(*got) && *got >= 0.0f && *got <= 10.0f) cur = *got;
        }
        ped = player;
        orig_mod = cur;
        active = true;
        applied_mod = -1.0f; // force initial write
        last_written = cur;
    } else if (std::fabs(desired - applied_mod) > 1e-4f || g_time >= next_refresh) {
        // Respect script-driven modifier changes (including 0.0 disabled melee) made while we are active.
        if (auto got = g_inv.try_call<float>(vise::natives::PED::_GET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE, player, kDamageTypeMelee)) {
            if (std::isfinite(*got) && *got >= 0.0f && *got <= 10.0f && std::fabs(*got - last_written) > 1e-3f) {
                orig_mod = *got;
                last_written = *got;
            }
        }
    }
    if (orig_mod <= 0.0f) {
        applied_mod = 1.0f;
        last_written = 0.0f;
        next_refresh = g_time + 2.0;
        return;
    }
    if (std::fabs(desired - applied_mod) > 1e-4f || g_time >= next_refresh) {
        const float out = orig_mod * desired;
        g_inv.invoke_void(vise::natives::PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE, player, kDamageTypeMelee, out);
        applied_mod = desired;
        last_written = out;
        next_refresh = g_time + 2.0;
    }
}
} // namespace melee_scale

// What hurt a ped: the weapon's type and listed weapon (or vehicle, explosion), and how far away it was.
struct Source { int type = TOther; int weapon = -1; uint32_t hash = 0; float dist = 0; bool is_melee = false; bool by_player = false;
                bool unarmed = false; /* bare fists: the game has no weapon group for them, so their type is TOther */ };
constexpr uint32_t kUnarmed = 0x5595784Fu;
// How much of a person's health one shot takes, per weapon: learnt from hits on the living (not melee), used for hits on corpses
// (a corpse has no health left to lose). Until a weapon has hit someone alive, its type's usual share.
std::unordered_map<uint32_t, float> g_share;
constexpr float kTypeShare[kTypes] = {.35f, .65f, .3f, .35f, 1.f, .5f, .6f, 1.f, .5f, 1.f, 1.f, .5f, .4f, 1.f, .6f, .2f};
inline bool is_firearm_type(int t)
{
    return t == TPistol || t == TRevolver || t == TCompactSmg || t == TSmg || t == TShotgun ||
           t == TRifle || t == TRepeater || t == TSniper || t == TMg || t == TLauncher;
}
float corpse_share(const Source& s)
{
    if (s.is_melee && is_firearm_type(weapon_type(s.hash))) return kTypeShare[s.type]; // pistol-whip: not the gun's share
    if (s.hash) if (auto it = g_share.find(s.hash); it != g_share.end()) return it->second;
    if (s.type != TLauncher && s.type != TThrown && s.hash) if (const float g = game_hit(s.hash); g > 0) return g;
    return kTypeShare[s.type];
}
constexpr float kSmallestHit = .05f; // below this share of health a hit is never looked at
Source hit_source(const vise::NativeHandle& ped, const vise::NativeHandle& player, const vise::Vec3& at, bool blast, bool by_vehicle, bool dead)
{
    Source s;
    const auto who = g_inv.call<vise::NativeHandle>(vise::natives::ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER, ped);
    bool who_ped = false, who_vehicle = false, who_melee = false;
    if (who.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, who)) {
        who_ped = g_inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, who);
        who_vehicle = g_inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, who);
        if (who_ped && player.valid() && who.lo == player.lo && who.hi == player.hi) s.by_player = true;
        if (who_ped) {
            const bool shooting = g_inv.call<bool>(vise::natives::PED::IS_PED_SHOOTING, who);
            const bool in_melee = g_inv.call<bool>(vise::natives::PED::IS_PED_IN_MELEE_COMBAT, who) ||
                                  g_inv.call<bool>(vise::natives::PED::IS_PED_PERFORMING_MELEE_ACTION, who, int32_t(1), uint32_t(0));
            who_melee = in_melee && !shooting;
        }
        const auto from = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, who, true);
        const float dx = from.x - at.x, dy = from.y - at.y, dz = from.z - at.z;
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (std::isfinite(d)) s.dist = d;
    }
    // what killed them, if this was the kill; else what the one who hurt them holds
    if (dead) s.hash = g_inv.call<uint32_t>(vise::natives::PED::GET_PED_CAUSE_OF_DEATH, ped);
    if ((!s.hash || weapon_type(s.hash) == TOther) && who_ped)
        if (auto w = vise::game::Weapon(g_inv).current_weapon(who)) s.hash = *w;
    s.type = weapon_type(s.hash);
    s.weapon = weapon_index(s.hash);
    if (who_vehicle || (by_vehicle && s.type == TOther)) { s.type = TVehicle; s.weapon = -1; }
    else if (blast && s.type != TLauncher && s.type != TThrown) { s.type = TExplosion; s.weapon = -1; }
    else if (who_melee && is_firearm_type(s.type) && s.dist < 3.5f &&
             (!s.by_player || g_time - slowmo::last_shot > .15)) { // you just fired: a point-blank shot in a brawl
        // Pistol-whip / rifle-butt melee strike: classify as blunt melee, never a point-blank gunshot.
        s.type = TBlunt;
        s.weapon = -1;
        s.is_melee = true;
    } else if (s.type == TBlunt) {
        // Guard against burn ticks credited to a player holding a bat: require close range and melee/non-fire hit.
        s.is_melee = s.dist < 3.5f && (who_melee || !g_inv.call<bool>(vise::natives::FIRE::IS_ENTITY_ON_FIRE, ped));
    } else if (s.type == TBlade || (s.type == TOther && who_melee)) {
        s.is_melee = true;
    }
    // only what is left as TOther: a car or a grenade of someone with empty hands is not a punch
    s.unarmed = who_ped && s.type == TOther && (s.hash == 0 || s.hash == kUnarmed);
    return s;
}

void scan()
{
    game::Pool pool{};
    if (!game::read_pool(pool)) return;
    if (g_peds.size() < pool.capacity) g_peds.resize(pool.capacity);

    const auto player = vise::game::Player::local(g_inv).ped_handle();
    // Spawning, loading and reloading after a death set peds' health directly (150 down to 100, all at once):
    // health drops then are not damage. Hold off until a few seconds after the screen is back and you are alive.
    if (g_inv.call<bool>(vise::natives::DLC::GET_IS_LOADING_SCREEN_ACTIVE) ||
        g_inv.call<bool>(vise::natives::CAMERA::IS_SCREEN_FADED_OUT) ||
        (player.valid() && g_inv.call<bool>(vise::natives::PED::IS_PED_DEAD_OR_DYING, player, true)))
        g_settle_until = g_time + 3.0;
    const bool settling = g_time < g_settle_until;
    // your partner (the protagonist you are not playing), spared with the rest of your group
    vise::NativeHandle partner{};
    vise::NativeHandle your_group{};
    if (g_cfg.spare_companions) {
        partner = vise::game::Protagonist(g_inv).get_partner_ped();
        if (player.valid()) your_group = vise::game::Ped(g_inv, player).get_ped_group_index();
    }
    // Snapshot the engine melee multiplier that was active while this tick's damage happened before updating it
    // for the next strike (avoids double-refunding if the target or weapon changed on this tick).
    const bool prev_scale_active = melee_scale::active && melee_scale::same_ped(player);
    const float prev_scale_mod = melee_scale::applied_mod;
    const bool player_in_melee = player.valid() && (prev_scale_active ||
        g_inv.call<bool>(vise::natives::PED::IS_PED_IN_MELEE_COMBAT, player) ||
        g_inv.call<bool>(vise::natives::PED::IS_PED_PERFORMING_MELEE_ACTION, player, int32_t(1), uint32_t(0)));
    melee_scale::update(settling ? vise::NativeHandle{} : player, partner, your_group);
    for (uint32_t i = 0; i < pool.capacity; ++i) {
        uint32_t id = 0;
        Tracked& t = g_peds[i];
        if (!game::pool_id(pool, i, id)) { t.id = 0; t.handle = {}; continue; }
        void* ent = reinterpret_cast<void*>(pool.storage + i * uintptr_t(pool.stride));
        vise::NativeHandle h{};
        if (t.id != id) { // new ped in this slot
            t = Tracked{};
            t.id = id;
            t.seen_at = g_time;
            if (!game::to_handle(ent, h)) { t.skip = true; continue; }
            t.handle = h;
            const bool is_player = player.valid() && h.lo == player.lo && h.hi == player.hi;
            if (is_player) g_player_id = id;
            t.skip = is_player || !g_inv.call<bool>(vise::natives::PED::IS_PED_HUMAN, h);
            t.max_health = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_MAX_HEALTH, h);
            t.health = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, h);
            if (t.health <= 0) t.dead_at = g_time;
            continue;
        }
        if (t.skip) continue;
        if ((t.cut & game::burst_mask) == game::burst_mask && t.dead_at > 0) continue;
        if (!game::to_handle(ent, h)) continue;
        t.handle = h;
        if (player.valid() && h.lo == player.lo && h.hi == player.hi) { g_player_id = id; t.skip = true; continue; }

        const int32_t now = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, h);
        int32_t drop = t.health - now;
        const bool just_died = t.health > 0 && now <= 0;
        if (just_died) {
            uint32_t kb = 0;
            const BonePart* kp = hit_part(h, kb);
            slowmo::on_kill(h, player, is_bleeding(h), (t.cut & 1) || (kp && kp->limb == 0));
            t.dead_at = g_time;
            t.corpse_ready = false;
            if (g_cfg.keep_corpses && !settling && g_time - t.seen_at >= 3.0 && !spared(h, partner, your_group))
                corpses::claim(h);
        }
        if (now > 0) t.dead_at = 0;
        t.health = now;
        if ((t.cut & game::burst_mask) == game::burst_mask) continue;
        if (t.max_health <= 0) t.max_health = (std::max)(now, 1);

        // A corpse loses no health, so a hit on it shows only as damage from a ped or a vehicle: it is cut by the same
        // tuning, counting the share of health that weapon takes off the living.
        bool corpse = false;
        if (drop <= 0) {
            if (!g_cfg.dismemberment) continue;
            if (now > 0 || t.dead_at <= 0 || g_time - t.dead_at < .5) continue;
            if (!t.corpse_ready) { // forget what killed them: only later hits count
                g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
                t.corpse_ready = true;
                continue;
            }
            if (!g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED, h) &&
                !g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE, h))
                continue;
            corpse = true;
        }
        const bool small_hit = !corpse && drop < kSmallestHit * t.max_health;
        const bool by_vehicle = g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE, h);
        const bool by_ped = g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED, h);
        const bool allow_small = by_ped && (g_cfg.melee_training || g_cfg.brutal_fistfights) && player_in_melee;
        const bool allow_small_veh = g_cfg.dismemberment && by_vehicle;
        if (small_hit && !allow_small && !allow_small_veh) {
            // too small to matter: forget who did it, so an old hit can't vouch for a later health change
            g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
            continue;
        }
        if (g_time < t.hold_until) continue; // a bite cut it just now: not cut twice
        if (settling || g_time - t.seen_at < 3.0) continue; // just spawned or reloaded: health being set, not damage
        if (spared(h, partner, your_group)) {
            t.spared_cached = true;
            t.spared_checked_at = g_time;
            if (g_cfg.log && !corpse) logf(VISE_LOG_INFO, "overkill: %d of %d health off your partner, a companion or a story character -> spared", drop, t.max_health);
            g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
            continue;
        }
        t.spared_cached = false;
        t.spared_checked_at = g_time;

        // find out what did it, and with what
        const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, h, true);
        const auto fire_api = vise::game::Fire(g_inv);
        bool molotov_near = false;
        const bool blast = has_explosive_blast(fire_api, at, g_cfg.explosion_radius, molotov_near);
        const bool by_object = g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_OBJECT, h);
        const Source src = hit_source(h, player, at, blast, by_vehicle, now <= 0 && !corpse);
        g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
        if (corpse) drop = int32_t(corpse_share(src) * float(t.max_health) + .5f);
        else if (!small_hit && src.hash && !src.is_melee && (by_ped || by_vehicle)) g_share[src.hash] = float(drop) / float(t.max_health);
        if (!blast && !molotov_near && !by_vehicle && !by_ped && !by_object) {
            // health set by a script, or a short fall: nothing hit them
            if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: %d of %d health gone with nothing hitting them -> ignored", drop, t.max_health);
            continue;
        }

        uint32_t raw_bone = 0;
        const BonePart* part = hit_part(h, raw_bone);

        // Brutal Fistfights: dynamic melee damage scaling, sparring mode, hit-stop, facial injuries, and optional splats.
        const bool is_fist_or_blunt = (src.type == TBlunt && src.is_melee) || (src.unarmed && src.is_melee);
        const bool is_training_melee = g_cfg.melee_training && (is_fist_or_blunt || src.type == TBlade);
        if ((is_fist_or_blunt || is_training_melee) && src.by_player && !corpse) {
            const double reset_s = std::clamp(double(g_cfg.melee_reset_ms), 500.0, 10000.0) * 0.001;
            if (g_time - t.last_melee_at > reset_s) t.melee_hits = 0;
            ++t.melee_hits;
            t.last_melee_at = g_time;
            g_last_melee_ped = h;
            g_last_melee_at = g_time;
            const bool is_pistol_whip = src.type == TBlunt && is_firearm_type(weapon_type(src.hash));
            const bool engine_scaled = prev_scale_active && !is_pistol_whip &&
                                       (src.unarmed || src.type == TBlunt || (g_cfg.melee_training && src.type == TBlade));
            const float applied = engine_scaled ? prev_scale_mod : 1.0f;
            const int32_t raw_drop = (applied < 0.99f && applied > 0.01f) ? int32_t(float(drop) / applied + 0.5f) : drop;
            float want_scale = 1.0f;
            if (g_cfg.melee_training) {
                want_scale = 0.10f;
            } else if (g_cfg.brutal_fistfights && is_fist_or_blunt) {
                const float max_s = std::clamp(g_cfg.melee_max_pct * 0.01f, 0.01f, 1.0f);
                const float start_s = (std::min)(max_s, std::clamp(g_cfg.melee_start_scale, 0.0f, 1.0f));
                const float step_s = std::clamp(g_cfg.melee_step_pct * 0.01f, 0.0f, 1.0f);
                want_scale = (std::min)(max_s, start_s + step_s * float(t.melee_hits - 1));
            }
            // Engine modifier handles normal punches up front; only refund delta for pistol-whips, <5% start scale,
            // or an unlocked swing onto a fresher ped.
            if (now > 0 && raw_drop > 0 && want_scale < applied - 0.01f) {
                const int32_t target_keep = g_cfg.melee_training
                    ? (std::max)(1, int32_t(float(raw_drop) * want_scale + 0.5f))
                    : int32_t(float(raw_drop) * want_scale + 0.5f);
                const int32_t refund = drop - target_keep;
                if (refund > 0) {
                    const int32_t restored = (std::min)(t.max_health, now + refund);
                    if (restored > now) {
                        g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, h, restored, vise::NativeHandle{}, false, false);
                        t.health = restored;
                        drop = (std::max)(0, drop - (restored - now));
                    }
                }
            }
            melee_scale::update(player, partner, your_group);
            if (is_fist_or_blunt && g_cfg.melee_hitstop &&
                (!g_cfg.hitstop_strong_only || now <= 0 || float(raw_drop) >= g_cfg.hitstop_strong_threshold)) {
                const float hs_speed = std::clamp(g_cfg.hitstop_scale_pct * 0.01f, 0.05f, 0.90f);
                const float hs_dur = std::clamp(g_cfg.hitstop_duration_ms * 0.001f, 0.010f, 0.150f);
                const float hs_cd = std::clamp(g_cfg.hitstop_cooldown_ms * 0.001f, 0.0f, 2.0f);
                slowmo::trigger_hitstop(hs_speed, hs_dur, hs_cd);
            }
            if (is_fist_or_blunt) {
                const bool head_hit = !part || part->limb == 0;
                if (g_cfg.melee_facial_injuries && head_hit && t.melee_hits >= 2 && t.melee_hits <= 8 && (t.melee_hits % 2 == 0))
                    apply_facial_injury(h, t.melee_hits);
                if (g_cfg.melee_blood_pools && t.melee_hits >= 3 && t.melee_splats < 3 && g_time - t.last_splat_at >= 2.5) {
                    t.last_splat_at = g_time;
                    ++t.melee_splats;
                    const float height = g_inv.call<float>(vise::natives::ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, h);
                    const float a = g_rng.next() * 6.2831853f, r = 0.25f * g_rng.next();
                    const vise::Vec3 floor{at.x + std::cos(a) * r, at.y + std::sin(a) * r, at.z - (std::isfinite(height) ? height : 0.f)};
                    // Fixed small non-growing splat (growRate=0 completes in one tick instead of expanding for 20 s).
                    g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS_WITH_PARAMS,
                                      floor, 0.14f, 0.14f, 0.0f, int32_t(0), int32_t(0), false);
                }
            }
        }

        // What comes off, by the tuning of the weapon (or its type) that did it:
        //  - an explosion right on top of the body, heavy enough for the torso: everything
        //  - a hit on a limb or the head that clears that part's threshold: only that part
        //  - a vehicle impact/crush on the torso/root that clears the torso threshold: a limb (or both thighs on lethal crush)
        //  - a non-blunt torso hit that clears the torso's threshold: nothing comes off, they go down to bleed out
        // Range falloff scales how much of the hit counts first.
        const int tp = part && part->limb >= 0 ? part_kind(part->limb) : TpTorso;
        const bool blunt = src.type == TBlunt || src.unarmed;
        const Tune& base = effective(src.type, src.weapon);
        Tune tune = base;
        if (blunt && g_cfg.melee_dismember && !base.cut && &base == &g_tune.types[src.type]) {
            // the built-in tuning of blunt weapons and fists cuts nothing: switched on, they hit like a heavy blunt
            // weapon (a weapon's own settings, and Simple, are left as they are)
            tune = class_tune(PcHeavyBlunt, true);
            tune.need[TpTorso] = base.need[TpTorso];
        }
        const float strength = tune.strength(src.dist);
        float hit = float(drop) / float(t.max_health) * strength; // share of max health that counts
        // Accumulate slow wheel-crush vehicle damage across small ticks before the kSmallestHit exit.
        float veh_hit = 0.f;
        if (g_cfg.dismemberment && tune.cut && src.type == TVehicle && tp == TpTorso) {
            if (g_time - t.last_veh_at > 1.5) t.veh_dmg = 0.f;
            t.veh_dmg += hit;
            t.last_veh_at = g_time;
            veh_hit = (std::max)(hit, t.veh_dmg);
        }
        const float thresh_scale = std::clamp(g_cfg.damage_threshold_scale, 0.25f, 3.0f);
        const auto bar = [&](int p) { return tune.need[p] < kNever ? (std::min)(tune.need[p] * thresh_scale, 1.f) : kNever; };
        const bool veh_crush_ready = src.type == TVehicle && tp == TpTorso && tune.cut &&
                                     tune.need[TpTorso] < kNever && veh_hit >= bar(TpTorso) &&
                                     g_time - t.last_veh_cut_at >= 0.5;
        if (!corpse && drop < kSmallestHit * t.max_health && !veh_crush_ready) continue;
        // Only classify as Molotov when the hit itself is a Molotov (never let a nearby Molotov block guns/blades/vehicles/grenades).
        const bool is_molotov = src.hash == 0x517AB3F0u ||
            (molotov_near && !blast && (src.type == TExplosion || src.type == TThrown || src.type == TOther));
        const bool explosive = !is_molotov && (src.type == TExplosion || src.type == TLauncher || src.type == TThrown);
        bool direct_molotov = false;
        const bool direct_blast = blast && explosive &&
            has_explosive_blast(fire_api, at, g_cfg.burst_radius, direct_molotov);
        const auto clears = [&](int p) { return tune.need[p] < kNever && hit >= bar(p); };
        const bool melee_blocked = (blunt && !g_cfg.melee_dismember) ||
                                   (src.type == TBlade && !g_cfg.blade_dismember);
        uint64_t limbs = 0;
        const char* what = "nothing";
        if (g_cfg.dismemberment && !is_molotov && !melee_blocked && tune.cut && direct_blast && clears(TpTorso)) {
            limbs = game::burst_mask;
            what = "whole body (direct blast)";
        } else if (g_cfg.dismemberment && !is_molotov && !melee_blocked && tune.cut && part && part->limb >= 0 && clears(tp)) {
            limbs = 1ull << part->limb;
            what = part->name;
        } else if (g_cfg.dismemberment && !is_molotov && !melee_blocked && veh_crush_ready) {
            t.veh_dmg = 0.f;
            t.last_veh_cut_at = g_time;
            const uint64_t both_legs = ((1ull << game::LThigh) | (1ull << game::RThigh)) & ~t.cut;
            if (veh_hit >= 1.0f && both_legs) {
                limbs = both_legs;
                what = "both legs (vehicle crush)";
            } else {
                static constexpr int kCrushLimbs[4] = {game::LThigh, game::RThigh, game::LUpperArm, game::RUpperArm};
                const int start = int(g_rng.next() * 4.f) & 3;
                for (int k = 0; k < 4; ++k) {
                    const int lb = kCrushLimbs[(start + k) & 3];
                    if (!(t.cut & (1ull << lb))) {
                        limbs = 1ull << lb;
                        what = limb_name(lb);
                        break;
                    }
                }
            }
        }
        const bool rolled_off = limbs && g_cfg.dismember_chance < 99.9f && g_rng.next() * 100.f >= g_cfg.dismember_chance;
        if (rolled_off) limbs = 0;
        const bool whole = limbs == game::burst_mask;
        const uint64_t wanted = limbs;
        limbs &= ~t.cut; // what is already gone cannot come off again
        char by[96];
        if (src.weapon >= 0) std::snprintf(by, sizeof by, "%s (%s, %.0f m%s)", kWeapons[src.weapon].name, kTypeNames[src.type], src.dist, corpse ? ", corpse" : "");
        else std::snprintf(by, sizeof by, "%s (%.0f m%s)", kTypeNames[src.type], src.dist, corpse ? ", corpse" : "");
        if (!limbs) {
            // Unarmed/blunt fistfights never trigger lethal arterial bleed-out + blood-pool trails.
            const bool hurt = !blunt && !is_molotov && tp == TpTorso && hit >= tune.need[TpTorso];
            if (g_cfg.log) {
                // a body hit that is no direct blast can only put them down, which is not scaled
                const float need = tp == TpTorso && !direct_blast ? tune.need[tp] : bar(tp);
                char needs[24];
                if (need >= kNever || (!tune.cut && tp != TpTorso)) std::snprintf(needs, sizeof needs, "never");
                else std::snprintf(needs, sizeof needs, "%.0f%%", need * 100.f);
                logf(VISE_LOG_INFO, "overkill: %s took %d of %d health on the %s (%.0f%% counted at %.0f%% strength, needs %s) -> %s",
                     by, drop, t.max_health, part ? part->name : "unknown part", hit * 100.f, strength * 100.f, needs,
                     rolled_off ? "rolled off" : wanted ? "already gone" : hurt ? "badly hurt" : "left intact");
            }
            // badly hurt in the body: down into the dying state
            if (hurt && now > 0 && g_cfg.fatal_cuts && g_cfg.dying) start_bleeding(h, "badly hurt");
            continue;
        }

        // drop away, or be blasted off: explosions throw harder than cars and bullets
        const bool falls = !whole && g_rng.next() < tune.drop;
        const float up = falls ? .3f : src.type == TVehicle ? 1.5f : explosive ? 9.f : 3.f;
        const float spin = falls ? .4f : explosive ? 3.f : 2.f;
        const int result = game::submit(id, g_player_id, limbs, up, spin);
        if (result == 1) {
            t.cut |= limbs;
            ++g_bursts;
            queue_aftermath(h, limbs, whole, now > 0);
        }
        if (g_cfg.log)
            logf(result >= 0 ? VISE_LOG_INFO : VISE_LOG_WARN, "overkill: %s took %d of %d health (%.0f%% counted, bone 0x%08X) -> %s %s: %s",
                 by, drop, t.max_health, hit * 100.f, raw_bone, what, whole ? "" : falls ? "drops" : "blasted off",
                 result == 1 ? "accepted" : result == 0 ? "rejected" : result == -1 ? "unavailable" : "faulted (disabled)");
    }
}

// ------------------------------------------------------------------ config

bool read_bool(const char* key, bool def)
{
    char v[16];
    os::ini_read(g_section, key, def ? "true" : "false", v, sizeof v, g_ini);
    return os::same_text(v, "true") || std::strcmp(v, "1") == 0 || os::same_text(v, "on") || os::same_text(v, "yes");
}
float read_float(const char* key, float def, float lo, float hi)
{
    char v[32], d[32];
    std::snprintf(d, sizeof d, "%g", def);
    os::ini_read(g_section, key, d, v, sizeof v, g_ini);
    const float f = static_cast<float>(std::atof(v));
    return std::isfinite(f) ? std::clamp(f, lo, hi) : def;
}
// The tuning: Tuning, Simple, Type.<type>, Weapon.<weapon>. Missing keys get the selected base style
// (default weapon tuning when RealisticWeapons=false, Realistic Weapons when true); a missing Simple is made from
// 1.0's per-part keys (Cut<Part>, PartThresholds, HealthShare).
void read_tuning()
{
    char v[512];
    apply_style(!g_cfg.realistic_weapons);
    os::ini_read(g_section, "Tuning", kModeKeys[ModeWeapon], v, sizeof v, g_ini);
    for (int m = 0; m < 3; ++m) if (os::same_text(v, kModeKeys[m])) g_tune.mode = m;
    Tune simple{};
    os::ini_read(g_section, "Simple", "", v, sizeof v, g_ini);
    if (!parse_tune(v, simple)) {
        for (int k = 0; k < 7; ++k) simple.need[k] = g_cfg.part_thresholds ? g_cfg.part_share[k] : g_cfg.share;
        simple.need[TpTorso] = g_cfg.share;
    }
    simple.own = true;
    g_tune.simple = simple;
    for (int t = 0; t < kTypes; ++t) {
        os::ini_read(g_section, type_key(t).c_str(), "", v, sizeof v, g_ini);
        parse_tune(v, g_tune.types[t]);
    }
    for (int w = 0; w < kWeaponCount; ++w) {
        os::ini_read(g_section, weapon_key(w).c_str(), "", v, sizeof v, g_ini);
        parse_tune(v, g_tune.weapons[w]);
    }
}
void read_config()
{
    const Config d{};
    g_cfg.enabled = read_bool("Enabled", d.enabled);
    g_cfg.dismemberment = read_bool("Dismemberment", d.dismemberment);
    g_cfg.melee_dismember = read_bool("MeleeDismember", d.melee_dismember);
    g_cfg.blade_dismember = read_bool("BladeDismember", d.blade_dismember);
    g_cfg.realistic_weapons = read_bool("RealisticWeapons", d.realistic_weapons);
    g_cfg.dismember_chance = read_float("DismemberChance", d.dismember_chance, 0.f, 100.f);
    g_cfg.damage_threshold_scale = read_float("DamageThresholdScale", d.damage_threshold_scale, 0.25f, 3.f);
    g_cfg.brutal_fistfights = read_bool("BrutalFistfights", d.brutal_fistfights);
    g_cfg.melee_training = read_bool("MeleeTraining", d.melee_training);
    g_cfg.melee_facial_injuries = read_bool("MeleeFacialInjuries", d.melee_facial_injuries);
    g_cfg.melee_blood_pools = read_bool("MeleeBloodPools", d.melee_blood_pools);
    g_cfg.melee_start_scale = read_float("MeleeStartScale", d.melee_start_scale, 0.f, 1.f);
    g_cfg.melee_step_pct = read_float("MeleeStepPct", d.melee_step_pct, 0.f, 100.f);
    g_cfg.melee_max_pct = read_float("MeleeMaxPct", d.melee_max_pct, 1.f, 100.f);
    g_cfg.melee_reset_ms = read_float("MeleeResetMs", d.melee_reset_ms, 500.f, 10000.f);
    g_cfg.melee_hitstop = read_bool("MeleeHitstop", d.melee_hitstop);
    g_cfg.hitstop_duration_ms = read_float("HitstopDurationMs", d.hitstop_duration_ms, 10.f, 150.f);
    g_cfg.hitstop_scale_pct = read_float("HitstopScalePct", d.hitstop_scale_pct, 5.f, 90.f);
    g_cfg.hitstop_cooldown_ms = read_float("HitstopCooldownMs", d.hitstop_cooldown_ms, 0.f, 2000.f);
    g_cfg.hitstop_strong_only = read_bool("HitstopStrongOnly", d.hitstop_strong_only);
    g_cfg.hitstop_strong_threshold = read_float("HitstopStrongThreshold", d.hitstop_strong_threshold, 1.f, 100.f);
    g_cfg.seamless_slowmo = read_bool("SeamlessSlowMo", d.seamless_slowmo);
    g_cfg.seamless_slowmo_chance = read_float("SeamlessSlowMoChance", d.seamless_slowmo_chance, 0.f, 100.f);
    g_cfg.keep_corpses = read_bool("KeepCorpses", d.keep_corpses);
    g_cfg.corpse_seconds = read_float("CorpseSeconds", d.corpse_seconds, 10.f, 900.f);
    g_cfg.max_corpses = read_float("MaxCorpses", d.max_corpses, 1.f, 32.f);
    g_cfg.share = read_float("HealthShare", .5f, .05f, 1.f);
    g_cfg.explosion_radius = read_float("ExplosionRadius", 8.f, 1.f, 50.f);
    g_cfg.burst_radius = read_float("DirectBlastRadius", 3.f, 0.f, 50.f);
    g_cfg.fatal_cuts = read_bool("FatalCuts", true);
    g_cfg.bleed_seconds = read_float("BleedOutSeconds", 15.f, 2.f, 120.f);
    g_cfg.blood_pools = read_bool("BloodPools", true);
    g_cfg.blood_amount = int(read_float("BloodAmount", 6.f, 1.f, 20.f));
    g_cfg.dying = read_bool("DyingState", true);
    g_cfg.survive_small = read_float("SurviveHandFoot", 100.f, 0.f, 100.f);
    g_cfg.survive_large = read_float("SurviveLimb", 0.f, 0.f, 100.f);
    g_cfg.spare_companions = read_bool("SpareCompanions", true);
    g_cfg.spare_story = read_bool("SpareStoryCharacters", true);
    g_cfg.dying_level = int(read_float("DyingInjuryLevel", 5.f, 0.f, 6.f));
    g_cfg.slowmo_speed = read_float("KillSlowMoSpeed", .25f, .05f, 1.f);
    g_cfg.slowmo_seconds = read_float("KillSlowMoSeconds", .65f, .1f, 3.f);
    g_cfg.slowmo_recover = read_float("KillSlowMoRecover", .25f, .05f, 2.f);
    g_cfg.slowmo_cooldown = read_float("KillSlowMoCooldown", 2.0f, 0.f, 30.f);
    g_cfg.kill_cam = read_bool("KillCam", false);
    g_cfg.killcam_range = read_float("KillCamRange", 60.f, 10.f, 2000.f);
    g_cfg.killcam_seconds = read_float("KillCamSeconds", 1.5f, .3f, 6.f);
    g_cfg.adv_long_from = read_float("KillCamLongShotDistance", 100.f, 0.f, 2000.f);
    g_cfg.adv_long_hold = read_float("KillCamLongShotHold", .45f, .1f, 2.f);
    g_cfg.adv_freeze = read_float("KillCamCloseUpFreeze", .8f, .1f, 3.f);
    g_cfg.adv_fly_speed = read_float("KillCamFlySpeed", 1.f, .25f, 4.f);
    {
        const Config d{};
        for (int k = 0; k < 5; ++k) {
            char key[48];
            std::snprintf(key, sizeof key, "KillCam%s", kKillKinds[k]);
            g_cfg.cam_on[k] = read_bool(key, d.cam_on[k]);
            std::snprintf(key, sizeof key, "KillCam%sChance", kKillKinds[k]);
            g_cfg.cam_chance[k] = read_float(key, d.cam_chance[k], 0.f, 100.f);
            std::snprintf(key, sizeof key, "KillCam%sSeconds", kKillKinds[k]);
            g_cfg.cam_seconds[k] = read_float(key, g_cfg.killcam_seconds, .3f, 6.f);
            std::snprintf(key, sizeof key, "KillCam%sAdvanced", kKillKinds[k]);
            g_cfg.cam_adv[k] = read_bool(key, d.cam_adv[k]);
            std::snprintf(key, sizeof key, "KillCam%sApproach", kKillKinds[k]);
            char v[16];
            os::ini_read(g_section, key, kApproachKeys[d.cam_approach[k]], v, sizeof v, g_ini);
            g_cfg.cam_approach[k] = d.cam_approach[k];
            for (int a = 0; a < 4; ++a) if (os::same_text(v, kApproachKeys[a])) g_cfg.cam_approach[k] = a;
        }
    }
    g_cfg.full_limbs = read_bool("FullLimbs", true);
    g_cfg.post_mortem = read_bool("PostMortem", true);
    g_cfg.bullet_chance = read_float("GunshotChance", 75.f, 0.f, 100.f);
    g_cfg.part_thresholds = read_bool("PartThresholds", true);
    {
        const Config d{};
        for (int k = 0; k < 7; ++k) {
            char key[32];
            std::snprintf(key, sizeof key, "Cut%s", kPartKeys[k]);
            g_cfg.part_share[k] = read_float(key, d.part_share[k], .01f, 1.f);
        }
    }
    read_tuning();
    g_cfg.log = read_bool("Logging", false);
    g_setup_done = read_bool("SetupDone", false);
    {
        char v[16];
        os::ini_read(g_section, "IniChanges", kIniChangesKeys[IniAsk], v, sizeof v, g_ini);
        g_cfg.ini_changes = IniAsk;
        for (int a = 0; a < 3; ++a) if (os::same_text(v, kIniChangesKeys[a])) g_cfg.ini_changes = a;
    }
}
// A host with its own settings page puts its values back over overkill.ini's on startup, and receives only
// changed keys whenever the user edits settings via the VISE menu, presets, or live overkill.ini reloads.
void (*g_host_settings)() = nullptr;
void (*g_sync_host_settings)(const Config&) = nullptr;
void (*g_on_host_preset_synced)(bool) = nullptr;
std::atomic<int> g_pending_realistic{-1}; // -1: none, 0: default tuning, 1: realistic preset (applied on game thread)
void apply_host_settings() { if (g_host_settings) g_host_settings(); }
void sync_host_settings(const Config& before) { if (g_sync_host_settings) g_sync_host_settings(before); }
// overkill.ini's last write time, to tell hand edits from Overkill's own saves
uint64_t ini_stamp() { return os::file_stamp(g_ini); }
uint64_t g_ini_seen = 0;   // the stamp after Overkill last read or wrote it
bool g_ini_pending = false; // edited by hand, not applied yet (IniChanges=Ask)
// Called by a host when the user edits a setting in its native Mod Settings UI so overkill.ini stays in sync
// without triggering a false hand-edit prompt or hiding an unnoticed hand edit made before the 1 Hz poll.
inline bool host_wrote_ini(const char* key, const char* value)
{
    if (!g_ini[0] || !key || !value) return false;
    const uint64_t before_stamp = ini_stamp();
    const bool had_external_edit = before_stamp && g_ini_seen && before_stamp != g_ini_seen;
    os::ini_write("overkill", key, value, g_ini);
    if (!g_ini_pending && !had_external_edit) g_ini_seen = ini_stamp();
    return true;
}
// Every setting as ini key and text, through w(key, value).
template <class W> void emit_config(W&& w)
{
    auto f = [&](const char* k, float v) { char b[32]; std::snprintf(b, sizeof b, "%.2f", v); w(k, b); };
    w("Enabled", g_cfg.enabled ? "true" : "false");
    w("Dismemberment", g_cfg.dismemberment ? "true" : "false");
    w("MeleeDismember", g_cfg.melee_dismember ? "true" : "false");
    w("BladeDismember", g_cfg.blade_dismember ? "true" : "false");
    w("RealisticWeapons", g_cfg.realistic_weapons ? "true" : "false");
    f("DismemberChance", g_cfg.dismember_chance);
    f("DamageThresholdScale", g_cfg.damage_threshold_scale);
    w("BrutalFistfights", g_cfg.brutal_fistfights ? "true" : "false");
    w("MeleeTraining", g_cfg.melee_training ? "true" : "false");
    w("MeleeFacialInjuries", g_cfg.melee_facial_injuries ? "true" : "false");
    w("MeleeBloodPools", g_cfg.melee_blood_pools ? "true" : "false");
    f("MeleeStartScale", g_cfg.melee_start_scale);
    f("MeleeStepPct", g_cfg.melee_step_pct);
    f("MeleeMaxPct", g_cfg.melee_max_pct);
    f("MeleeResetMs", g_cfg.melee_reset_ms);
    w("MeleeHitstop", g_cfg.melee_hitstop ? "true" : "false");
    f("HitstopDurationMs", g_cfg.hitstop_duration_ms);
    f("HitstopScalePct", g_cfg.hitstop_scale_pct);
    f("HitstopCooldownMs", g_cfg.hitstop_cooldown_ms);
    w("HitstopStrongOnly", g_cfg.hitstop_strong_only ? "true" : "false");
    f("HitstopStrongThreshold", g_cfg.hitstop_strong_threshold);
    w("SeamlessSlowMo", g_cfg.seamless_slowmo ? "true" : "false");
    f("SeamlessSlowMoChance", g_cfg.seamless_slowmo_chance);
    w("KeepCorpses", g_cfg.keep_corpses ? "true" : "false");
    f("CorpseSeconds", g_cfg.corpse_seconds);
    f("MaxCorpses", g_cfg.max_corpses);
    f("ExplosionRadius", g_cfg.explosion_radius);
    f("DirectBlastRadius", g_cfg.burst_radius);
    w("FatalCuts", g_cfg.fatal_cuts ? "true" : "false");
    f("BleedOutSeconds", g_cfg.bleed_seconds);
    w("BloodPools", g_cfg.blood_pools ? "true" : "false");
    { char b[16]; std::snprintf(b, sizeof b, "%d", g_cfg.blood_amount); w("BloodAmount", b); }
    w("DyingState", g_cfg.dying ? "true" : "false");
    f("SurviveHandFoot", g_cfg.survive_small);
    f("SurviveLimb", g_cfg.survive_large);
    w("SpareCompanions", g_cfg.spare_companions ? "true" : "false");
    w("SpareStoryCharacters", g_cfg.spare_story ? "true" : "false");
    { char b[16]; std::snprintf(b, sizeof b, "%d", g_cfg.dying_level); w("DyingInjuryLevel", b); }
    f("KillSlowMoSpeed", g_cfg.slowmo_speed);
    f("KillSlowMoSeconds", g_cfg.slowmo_seconds);
    f("KillSlowMoRecover", g_cfg.slowmo_recover);
    f("KillSlowMoCooldown", g_cfg.slowmo_cooldown);
    w("KillCam", g_cfg.kill_cam ? "true" : "false");
    f("KillCamRange", g_cfg.killcam_range);
    f("KillCamSeconds", g_cfg.killcam_seconds);
    f("KillCamLongShotDistance", g_cfg.adv_long_from);
    f("KillCamLongShotHold", g_cfg.adv_long_hold);
    f("KillCamCloseUpFreeze", g_cfg.adv_freeze);
    f("KillCamFlySpeed", g_cfg.adv_fly_speed);
    for (int k = 0; k < 5; ++k) {
        char key[48];
        std::snprintf(key, sizeof key, "KillCam%s", kKillKinds[k]);
        w(key, g_cfg.cam_on[k] ? "true" : "false");
        std::snprintf(key, sizeof key, "KillCam%sChance", kKillKinds[k]);
        f(key, g_cfg.cam_chance[k]);
        std::snprintf(key, sizeof key, "KillCam%sSeconds", kKillKinds[k]);
        f(key, g_cfg.cam_seconds[k]);
        std::snprintf(key, sizeof key, "KillCam%sAdvanced", kKillKinds[k]);
        w(key, g_cfg.cam_adv[k] ? "true" : "false");
        std::snprintf(key, sizeof key, "KillCam%sApproach", kKillKinds[k]);
        w(key, kApproachKeys[g_cfg.cam_approach[k]]);
    }
    w("FullLimbs", g_cfg.full_limbs ? "true" : "false");
    w("PostMortem", g_cfg.post_mortem ? "true" : "false");
    w("Logging", g_cfg.log ? "true" : "false");
    w("IniChanges", kIniChangesKeys[g_cfg.ini_changes]);
    w("Tuning", kModeKeys[g_tune.mode]);
    w("Simple", tune_text(g_tune.simple, false).c_str());
    for (int t = 0; t < kTypes; ++t) w(type_key(t).c_str(), tune_text(g_tune.types[t], true).c_str());
    for (int i = 0; i < kWeaponCount; ++i) w(weapon_key(i).c_str(), tune_text(g_tune.weapons[i], true).c_str());
}

void save_config()
{
    emit_config([](const char* k, const char* v) { os::ini_write(g_section, k, v, g_ini); });
    if (std::strcmp(g_section, "overkill") == 0) g_ini_seen = ini_stamp();
}
using ConfigText = std::vector<std::pair<std::string, std::string>>;
ConfigText config_text()
{
    ConfigText out;
    emit_config([&](const char* k, const char* v) { out.emplace_back(k, v); });
    return out;
}
// Write only the settings that differ from before: a menu change then never overwrites hand edits to other
// keys that are waiting to be applied.
void save_changed(const ConfigText& before)
{
    const uint64_t before_stamp = ini_stamp();
    const bool had_external_edit = before_stamp && g_ini_seen && before_stamp != g_ini_seen;
    const ConfigText now = config_text();
    bool wrote = false;
    for (size_t i = 0; i < now.size() && i < before.size(); ++i)
        if (now[i].second != before[i].second) {
            os::ini_write("overkill", now[i].first.c_str(), now[i].second.c_str(), g_ini);
            wrote = true;
        }
    if (wrote && !g_ini_pending && !had_external_edit) g_ini_seen = ini_stamp(); // while edits wait, keep noticing them
}
// Switches between Realistic Weapons and the default weapon tuning live; returns true when persisted to overkill.ini.
inline bool apply_realistic_weapons(bool on, bool persist)
{
    const ConfigText before = persist ? config_text() : ConfigText{};
    g_cfg.realistic_weapons = on;
    apply_style(!on);
    if (persist && g_ini[0]) {
        save_changed(before);
        return true;
    }
    return false;
}
// Re-read overkill.ini after a hand edit: everything applies at once, as a script reload would.
void apply_ini_edit()
{
    const Config before = g_cfg;
    read_config();
    if (g_cfg.realistic_weapons != before.realistic_weapons) {
        // Flipping RealisticWeapons by hand resets the saved Type.*/Weapon.* keys to the chosen preset.
        apply_realistic_weapons(g_cfg.realistic_weapons, true);
    }
    sync_host_settings(before);
    g_ini_seen = ini_stamp();
    g_ini_pending = false;
    if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: applied the edits to overkill.ini");
}

// Presets: numbered slots in overkill.ini ([preset1] ...), each a full copy of the settings. Logging stays as it is.
constexpr int kPresets = 3;
int g_preset_known[kPresets] = {-1, -1, -1}; // cached: -1 not checked yet, 0 empty, 1 saved
bool preset_saved(int slot)
{
    if (g_preset_known[slot] < 0) {
        char sec[16], v[8];
        std::snprintf(sec, sizeof sec, "preset%d", slot + 1);
        os::ini_read(sec, "Saved", "", v, sizeof v, g_ini);
        g_preset_known[slot] = v[0] != 0;
    }
    return g_preset_known[slot] == 1;
}
void save_preset(int slot)
{
    char sec[16];
    std::snprintf(sec, sizeof sec, "preset%d", slot + 1);
    g_section = sec;
    save_config();
    os::ini_write(sec, "Saved", "true", g_ini);
    g_section = "overkill";
    g_preset_known[slot] = 1;
    g_ini_seen = ini_stamp();
}
bool load_preset(int slot)
{
    if (!preset_saved(slot)) return false;
    const Config before = g_cfg;
    char sec[16];
    std::snprintf(sec, sizeof sec, "preset%d", slot + 1);
    const bool log = g_cfg.log;
    const bool part_thresholds = g_cfg.part_thresholds;
    const float bullet_chance = g_cfg.bullet_chance;
    const float share = g_cfg.share;
    float part_share[7];
    std::memcpy(part_share, g_cfg.part_share, sizeof part_share);
    g_section = sec;
    read_config();
    g_section = "overkill";
    g_cfg.log = log;
    g_cfg.part_thresholds = part_thresholds;
    g_cfg.bullet_chance = bullet_chance;
    g_cfg.share = share;
    std::memcpy(g_cfg.part_share, part_share, sizeof part_share);
    save_config(); // the loaded preset becomes the live settings
    sync_host_settings(before);
    g_ini_pending = false;
    return true;
}

// ------------------------------------------------------------------ vise-menu page

struct MenuApi { // vise-menu public extension ABI v1
    uint32_t size; uint16_t major, minor;
    vise_status_t(VISE_CALL* submenu)(const char*, const char*, const char*, uint64_t*);
    vise_status_t(VISE_CALL* remove_submenu)(uint64_t);
    vise_status_t(VISE_CALL* action)(const char*, const char*, const char*, void(VISE_CALL*)(void*), void*, uint64_t*);
    vise_status_t(VISE_CALL* toggle)(const char*, const char*, const char*, int32_t, void(VISE_CALL*)(void*, int32_t), void*, uint64_t*);
    vise_status_t(VISE_CALL* remove_item)(uint64_t);
    vise_status_t(VISE_CALL* set_toggle)(uint64_t, int32_t);
    int32_t(VISE_CALL* is_open)();
};

namespace guide { bool available(); void open(); }

namespace menu {
enum Row { IniApply, IniAlwaysApply, IniStopAsking, Guide, Enabled, Dismemberment, MeleeDismember, BladeDismember,
           DismemberChance, ThresholdScale, BrutalFistfights, MeleeBloodPools, SeamlessSlowMo, SurviveSmall, SurviveLarge, Dying,
           Spare, SpareStory, Blood, Logging, IniMode,
           KillCam, CamRange, SlowSpeed, Cooldown, CamKind, CamFirst, CamLast = CamFirst + 5 * 5 - 1, CamMore, AdvLongFrom, AdvHold, AdvFreeze, AdvFly,
           TMode, TType, TWeapon, TOwn, TCut, TPartFirst, TPartLast = TPartFirst + kTuneParts - 1, TFallTo, TFallFrom, TFallMin,
           TDrop, TuneRealism, TuneScaled, PresetSlot, PresetFirst, PresetLast = PresetFirst + 2 * kPresets - 1, Count };
// kill cam rows come in fives (on, advanced, approach, chance, length), in KillKind order
inline int cam_kind(int row) { return row >= CamFirst && row <= CamLast ? (row - CamFirst) / 5 : -1; }
inline bool cam_adv_row(int row) { return cam_kind(row) >= 0 && (row - CamFirst) % 5 == 1; }
inline bool cam_approach_row(int row) { return cam_kind(row) >= 0 && (row - CamFirst) % 5 == 2; }
inline bool cam_chance_row(int row) { return cam_kind(row) >= 0 && (row - CamFirst) % 5 == 3; }
inline bool cam_length_row(int row) { return cam_kind(row) >= 0 && (row - CamFirst) % 5 == 4; }
// preset rows come in pairs (save, load)
int sel_cam = 1;        // kill cam page: which kind of kill is shown (headshots first)
bool cam_more = false;  // kill cam page: the long-shot and fly-in rows shown
int sel_preset = 0;     // presets page: which slot is shown
inline int preset_slot(int row) { return row >= PresetFirst && row <= PresetLast ? (row - PresetFirst) / 2 : -1; }
constexpr const char* page_id = "brutal_overkill_settings";
constexpr const char* cam_page_id = "brutal_overkill_killcam"; // the kill cam rows, on their own page
const MenuApi* api = nullptr;
constexpr const char* tune_page_id = "brutal_overkill_tuning"; // what it takes to cut, per weapon type and weapon
constexpr const char* presets_page_id = "brutal_overkill_presets"; // save and load whole sets of settings
uint64_t page = 0, cam_page = 0, tune_page = 0, presets_page = 0;
inline const char* page_of(int row)
{
    return row >= KillCam && row <= AdvFly ? cam_page_id : row >= TMode && row <= TDrop ? tune_page_id
         : row >= TuneRealism && row <= PresetLast ? presets_page_id : page_id;
}

// ---- weapon tuning page: which tune is being edited
int sel_type = TPistol;
int sel_weapon = -1; // -1: the type itself
int sel_w() { return g_tune.mode == ModeWeapon ? sel_weapon : -1; }
Tune* target()
{
    if (g_tune.mode == ModeSimple) return &g_tune.simple;
    if (sel_w() >= 0) return &g_tune.weapons[sel_weapon];
    return &g_tune.types[sel_type];
}
// what the rows show: the target's own settings, or what it falls back on
const Tune& shown_tune()
{
    const Tune* t = target();
    if (g_tune.mode == ModeSimple || t->own) return *t;
    return inherited(sel_type, sel_w());
}
// the target, given its own settings (a copy of what it showed) before a change
Tune& edit_target()
{
    Tune* t = target();
    if (g_tune.mode != ModeSimple && !t->own) {
        *t = inherited(sel_type, sel_w());
        t->own = true;
    }
    return *t;
}
bool type_has_weapons(int type)
{
    for (int w = 0; w < kWeaponCount; ++w) if (listed_type(w) == type) return true;
    return false;
}
void next_weapon()
{
    for (int w = sel_weapon + 1; w < kWeaponCount; ++w)
        if (listed_type(w) == sel_type) { sel_weapon = w; return; }
    sel_weapon = -1;
}
// press: the next step up, wrapping round to the first
void cycle(float& v, std::initializer_list<float> steps)
{
    float next = *steps.begin();
    for (float st : steps) if (st > v + .001f) { next = st; break; }
    v = next;
}
bool s_own = false, s_cut = false; // toggle states of the tune's own and cut rows

std::array<uint64_t, Count> items{};
std::string shown;
double retry = 0;
std::mutex mutex;
std::vector<std::pair<int, int>> pending;

const MenuApi* resolve(bool force = false)
{
    auto get = reinterpret_cast<const MenuApi*(VISE_CALL*)()>(os::menu_getter(force));
    const MenuApi* a = get ? get() : nullptr;
    return a && a->size >= offsetof(MenuApi, is_open) && a->major == 1 && a->submenu && a->toggle && a->action &&
           a->remove_item && a->set_toggle ? a : nullptr;
}
bool* flag(int row)
{
    if (const int k = cam_kind(row); k >= 0) return (cam_chance_row(row) || cam_length_row(row) || cam_approach_row(row)) ? nullptr : cam_adv_row(row) ? &g_cfg.cam_adv[k] : &g_cfg.cam_on[k];
    if (preset_slot(row) >= 0) return nullptr;
    switch (row) {
    case Enabled: return &g_cfg.enabled;
    case Dismemberment: return &g_cfg.dismemberment;
    case MeleeDismember: return &g_cfg.melee_dismember;
    case BladeDismember: return &g_cfg.blade_dismember;
    case BrutalFistfights: return &g_cfg.brutal_fistfights;
    case MeleeBloodPools: return &g_cfg.melee_blood_pools;
    case SeamlessSlowMo: return &g_cfg.seamless_slowmo;
    case TOwn: return &s_own;
    case TCut: return &s_cut;
    case Dying: return &g_cfg.dying;
    case KillCam: return &g_cfg.kill_cam;
    case Blood: return &g_cfg.blood_pools;
    case Spare: return &g_cfg.spare_companions;
    case SpareStory: return &g_cfg.spare_story;
    case Logging: return &g_cfg.log;
    default: return nullptr;
    }
}
void VISE_CALL on_toggle(void* user, int32_t on)
{
    std::lock_guard l(mutex);
    pending.push_back({int(reinterpret_cast<intptr_t>(user)) - 1, on});
}
void VISE_CALL on_action(void* user) { on_toggle(user, -1); }

std::array<std::string, Count> labels()
{
    std::array<std::string, Count> l;
    char b[96];
    if (guide::available()) l[Guide] = "Open the setup guide";
    l[Enabled] = "Enable Brutal Overkill";
    l[Dismemberment] = "Enable dismemberment";
    if (g_cfg.dismemberment) {
        l[MeleeDismember] = "Blunt / pistol-whip dismemberment";
        l[BladeDismember] = "Blade dismemberment";
        std::snprintf(b, sizeof b, "Dismemberment chance: %.0f%% (press to change)", g_cfg.dismember_chance);
        l[DismemberChance] = b;
        std::snprintf(b, sizeof b, "Damage threshold scale: %.3gx (press to change)", g_cfg.damage_threshold_scale);
        l[ThresholdScale] = b;
    }
    l[BrutalFistfights] = "Brutal fistfights";
    l[MeleeBloodPools] = "Fistfight ground blood splats";
    l[SeamlessSlowMo] = "Seamless kill slow-mo (when Kill cam is off)";
    l[Dying] = "Maimed peds crawl and die slowly";
    std::snprintf(b, sizeof b, "   Lose a hand or a foot: %.0f%% live on, writhing (press to change)", g_cfg.survive_small);
    l[SurviveSmall] = b;
    std::snprintf(b, sizeof b, "   Lose a larger piece of a limb: %.0f%% live on (press to change)", g_cfg.survive_large);
    l[SurviveLarge] = b;
    if (!g_cfg.fatal_cuts) { l[SurviveSmall].clear(); l[SurviveLarge].clear(); l[Dying].clear(); } // FatalCuts off in the ini
    l[KillCam] = "Kill cam (slow motion and camera) on";
    std::snprintf(b, sizeof b, "   Kill cam range: %.0f m, gunshots any distance (press to change)", g_cfg.killcam_range);
    l[CamRange] = b;
    std::snprintf(b, sizeof b, "   Slow motion speed: %.0f%% (press to change)", g_cfg.slowmo_speed * 100);
    l[SlowSpeed] = b;
    std::snprintf(b, sizeof b, "   Time between kill cams: %.2g seconds (press to change)", g_cfg.slowmo_cooldown);
    l[Cooldown] = b;
    if (g_cfg.adv_long_from > 0) std::snprintf(b, sizeof b, "   Advanced, long shots: from %.0f m (press to change)", g_cfg.adv_long_from);
    else std::snprintf(b, sizeof b, "   Advanced, long shots: off (press to change)");
    l[AdvLongFrom] = b;
    std::snprintf(b, sizeof b, "   Advanced, long shots: zoom hold %.2g seconds (press to change)", g_cfg.adv_long_hold);
    l[AdvHold] = b;
    std::snprintf(b, sizeof b, "   Advanced, long shots: frozen close-up %.2g seconds (press to change)", g_cfg.adv_freeze);
    l[AdvFreeze] = b;
    std::snprintf(b, sizeof b, "   Advanced: fly-in speed x%.2g (press to change)", g_cfg.adv_fly_speed);
    l[AdvFly] = b;
    static const char* what[5] = {"Driving kills", "Headshots", "Other gunshot kills", "Explosion kills", "Bleed-outs"};
    std::snprintf(b, sizeof b, "   Settings for: %s (press for the next kind of kill)", what[sel_cam]);
    l[CamKind] = b;
    l[CamMore] = cam_more ? "   Hide long-shot and fly-in settings" : "   More: long-shot and fly-in settings";
    for (int k = 0; k < 5; ++k) {
        static const char* approach[4] = {"by distance", "fly", "zoom, then cut", "cut"};
        l[CamFirst + 5 * k] = std::string("      Kill cam on ") + what[k];
        l[CamFirst + 5 * k + 1] = "      Advanced kill cam (off: basic)";
        std::snprintf(b, sizeof b, "         Advanced: %s (press to change)", approach[g_cfg.cam_approach[k]]);
        l[CamFirst + 5 * k + 2] = b;
        std::snprintf(b, sizeof b, "      Chance: %.0f%% (press to change)", g_cfg.cam_chance[k]);
        l[CamFirst + 5 * k + 3] = b;
        std::snprintf(b, sizeof b, "      Length: %.2g seconds (press to change)", g_cfg.cam_seconds[k]);
        l[CamFirst + 5 * k + 4] = b;
        // only the chosen kind; its settings only while it is on; the approach only for the advanced kill cam
        if (k != sel_cam) for (int j = 0; j < 5; ++j) l[CamFirst + 5 * k + j].clear();
        else if (!g_cfg.cam_on[k]) for (int j = 1; j < 5; ++j) l[CamFirst + 5 * k + j].clear();
        else if (!g_cfg.cam_adv[k]) l[CamFirst + 5 * k + 2].clear();
    }
    if (!cam_more) for (int r = AdvLongFrom; r <= AdvFly; ++r) l[r].clear();
    else if (g_cfg.adv_long_from <= 0) { l[AdvHold].clear(); l[AdvFreeze].clear(); }
    if (!g_cfg.kill_cam) for (int r = CamRange; r <= AdvFly; ++r) l[r].clear(); // off: nothing else on the page
    l[Blood] = "Blood pools where they land";
    l[Spare] = "Spare your partner and companions";
    l[SpareStory] = "Spare story characters";
    if (g_ini_pending) {
        l[IniApply] = "overkill.ini was edited: apply the changes now";
        l[IniAlwaysApply] = "   Apply now, and always apply edits from now on";
        l[IniStopAsking] = "   Don't apply, and stop asking (reload scripts yourself)";
    }
    static const char* ini_mode[3] = {"ask first", "apply them straight away", "ignore them (reload scripts yourself)"};
    l[IniMode] = std::string("When overkill.ini is edited: ") + ini_mode[g_cfg.ini_changes] + " (press to change)";
    l[Logging] = "Log each burst to vise.log";
    // weapon tuning page
    static const char* modes[3] = {"Simple (one setting for every weapon)", "by weapon type",
                                   "by weapon type, and by weapon where set"};
    l[TMode] = std::string("Gore is tuned: ") + modes[g_tune.mode] + " (press to change)";
    const Tune& t = shown_tune();
    s_own = g_tune.mode == ModeSimple || target()->own;
    s_cut = t.cut;
    std::string who = "Every weapon";
    if (g_tune.mode != ModeSimple) {
        std::snprintf(b, sizeof b, "Weapon type: %s (press for the next)", kTypeNames[sel_type]);
        l[TType] = b;
        if (g_tune.mode == ModeWeapon && type_has_weapons(sel_type)) {
            if (sel_weapon >= 0) std::snprintf(b, sizeof b, "   Weapon: %s (press for the next)", kWeapons[sel_weapon].name);
            else std::snprintf(b, sizeof b, "   Weapon: the whole type (press to pick one)");
            l[TWeapon] = b;
        }
        if (sel_w() >= 0) {
            who = kWeapons[sel_weapon].name;
            std::snprintf(b, sizeof b, "   %s has its own settings (off: uses the %s settings)", kWeapons[sel_weapon].name,
                          g_tune.types[sel_type].own ? kTypeNames[sel_type] : "Simple");
        } else {
            who = kTypeNames[sel_type];
            std::snprintf(b, sizeof b, "   %s have their own settings (off: use the Simple settings)", kTypeNames[sel_type]);
        }
        l[TOwn] = b;
    }
    l[TCut] = "   " + who + ": can take body parts off";
    static const char* part_rows[kTuneParts] = {"Head", "Hand", "Forearm", "Whole arm (upper arm hit)", "Foot", "Calf",
                                                "Whole leg (thigh hit)", "Body"};
    for (int k = 0; k < kTuneParts; ++k) {
        if (k != TpTorso && !t.cut) continue; // nothing comes off: only the body row matters
        if (k == TpTorso) std::snprintf(b, sizeof b, "   Body hit: down to bleed out at %.0f%% of health in one hit", t.need[k] * 100);
        else if (t.need[k] >= kNever) std::snprintf(b, sizeof b, "   %s: never comes off", part_rows[k]);
        else std::snprintf(b, sizeof b, "   %s comes off at %.0f%% of health in one hit", part_rows[k], t.need[k] * 100);
        l[TPartFirst + k] = b;
    }
    if (t.fall_to > 0) {
        std::snprintf(b, sizeof b, "   Range falloff: weakest from %.0f m", t.fall_to);
        l[TFallTo] = b;
        std::snprintf(b, sizeof b, "      Full strength up to %.0f m", t.fall_from);
        l[TFallFrom] = b;
        if (t.fall_min <= .001f) std::snprintf(b, sizeof b, "      From %.0f m on: no strength left (can't cut there)", t.fall_to);
        else std::snprintf(b, sizeof b, "      From %.0f m on: %.0f%% of the hit counts", t.fall_to, t.fall_min * 100);
        l[TFallMin] = b;
    } else l[TFallTo] = "   Range falloff: off (every distance counts in full)";
    if (t.cut) {
        std::snprintf(b, sizeof b, "   Cut limbs drop away %.0f%% of the time (else blasted off)", t.drop * 100);
        l[TDrop] = b;
    }
    l[TuneRealism] = "Load the Realistic Weapons tuning";
    l[TuneScaled] = "Load the Rockstar Weapons tuning (the default)";
    std::snprintf(b, sizeof b, "Your presets: slot %d of %d%s (press for the next)", sel_preset + 1, kPresets, preset_saved(sel_preset) ? "" : ", empty");
    l[PresetSlot] = b;
    for (int k = 0; k < kPresets; ++k) {
        if (k != sel_preset) continue;
        std::snprintf(b, sizeof b, "   Save current settings here%s", preset_saved(k) ? " (replaces it)" : "");
        l[PresetFirst + 2 * k] = b;
        if (preset_saved(k)) l[PresetFirst + 2 * k + 1] = "   Load these settings";
    }
    return l;
}
const char* describe(int row)
{
    if (row == Guide)
        return "A step-by-step guide through Overkill's main settings: what each one does, with the choice to change it as you go.";
    if (row >= TPartFirst && row < TPartLast)
        return "Share of max health one hit on this part must take (after falloff) to sever it. Lower cuts easier; 'never' keeps it on. Changing this gives the weapon/type its own settings (5% to 100%, or never).";
    if (const int k = cam_kind(row); k >= 0) {
        static const char* on[5] = {
            "Kill cam for people you kill with a vehicle you are driving.",
            "Kill cam for your headshot kills.",
            "Kill cam for your other gunshot kills (not the head).",
            "Kill cam for people your explosions kill.",
            "Kill cam when a maimed ped finally bleeds out near you."};
        if (cam_approach_row(row))
            return "How the advanced kill cam reaches the victim: By distance (flies, or zooms first on long shots), Fly, Zoom then cut, or Cut. Kills past 200 m always zoom, then cut.";
        if (cam_adv_row(row))
            return "Advanced kill cam freezes time on kill and flies to the victim before playing slow motion. Off uses the basic quick slow-motion sweep.";
        if (cam_length_row(row))
            return "How long the kill cam stays on the victim for this kind of kill, before easing back to your view. Each press steps through 0.75, 1, 1.5, 2, 3, 4 and 5 seconds.";
        return cam_chance_row(row) ? "How likely the kill cam is for this kind of kill. Each press steps through 0, 10, 25, 50, 75, 90 and 100%." : on[k];
    }
    switch (row) {
    case IniApply: return "You edited overkill.ini while the game was running. Apply those changes now, as a script reload would. You'll be asked again next time.";
    case IniAlwaysApply: return "Apply the changes now, and from now on apply edits to overkill.ini as soon as they're saved, without asking. Change this later with 'When overkill.ini is edited' on this page.";
    case IniStopAsking: return "Leave the changes unapplied and stop asking. Edits to overkill.ini then wait until you reload scripts yourself. Change this later with 'When overkill.ini is edited' on this page.";
    case IniMode: return "How live hand-edits to overkill.ini are handled: Ask first (prompt at top of page), Apply straight away, or Ignore until reload. Menu changes always apply immediately.";
    default: break;
    }
    if (const int k = preset_slot(row); k >= 0)
        return (row - PresetFirst) % 2 == 0
            ? "Saves every Overkill setting as it is now (all pages) to this preset slot in overkill.ini, replacing what was there."
            : "Loads every Overkill setting from this preset slot, replacing the current ones (logging stays as it is).";
    switch (row) {
    case Enabled: return "Master switch for Brutal Overkill dismemberment, slow motion, and fistfights.";
    case Dismemberment: return "Turn off to disable limb and explosion dismemberment while keeping Brutal Fistfights and slow motion.";
    case MeleeDismember: return "Off stops pistol-whips and punches from blowing off heads.";
    case BladeDismember: return "Allow knives and bladed weapons to sever limbs.";
    case DismemberChance: return "Global chance for qualifying hits to sever a limb. Each press steps through 0, 10, 25, 50, 75, 90 and 100%.";
    case ThresholdScale: return "Multiplier on all body-part damage thresholds: higher requires heavier hits. Each press steps through x0.25 to x3.";
    case BrutalFistfights: return "Punches start lighter and ramp up per strike so fistfights last longer (fine-tune in PengVIn Mod Settings).";
    case MeleeBloodPools: return "Optional small bounded blood splats on the ground during prolonged fistfights (off by default).";
    case SeamlessSlowMo: return "Smooth kill slow motion without moving your camera while Kill cam is off.";
    case TMode: return "Simple: one tuning for all weapons. By weapon type: per weapon class. By weapon: per type plus individual weapon overrides. Settings in each mode are preserved when switching.";
    case TType: return "The weapon type to show and change below. Types are the game's own weapon groups; SMGs are split into compact (one-handed) and full-size. Explosions, Vehicles and Fists cover hits with no listed weapon.";
    case TWeapon: return "Pick one weapon of this type to give it its own settings, or the whole type. Weapons without their own settings follow their type.";
    case TOwn: return "On: the rows below are this weapon's (or type's) own. Off: it uses the settings of the layer above (its type, or Simple), shown below. Changing any row below turns this on.";
    case TCut: return "Off: this never takes a body part off; heavy body hits can still put people down to bleed out.";
    case TPartLast: return "How much of a person's health one hit to the body must take (after range falloff) to put them down to bleed out (with 'Maimed peds crawl and die slowly' on). Nothing comes off.";
    case TFallTo: return "Hits lose strength with distance. Past this distance they are at their weakest; in between they weaken steadily. Shotgun spread, small rounds and far shots count for less. Each press steps up through 8 m to 1000 m, then off.";
    case TFallFrom: return "Up to this distance a hit counts in full. Each press steps up through 0 m to 500 m (always short of the weakest distance).";
    case TFallMin: return "How much of a hit still counts at and past the weakest distance. 0%: nothing comes off out there (shotguns). Each press steps 0% to 100% in tens.";
    case TDrop: return "When a limb comes off, how often it just drops away instead of being blasted off. Each press steps 0% to 100% in tens.";
    case TuneRealism: return "Realistic per-caliber tuning: most pistols and rifles do not sever limbs; shotguns up close, heavy rifles, and explosives do. Replaces weapon/type settings (save a preset first).";
    case TuneScaled: return "Default weapon tuning: ranked by the title's weapon damage so heavy hits can sever limbs while shotguns still fall off past close range. Replaces weapon/type settings.";
    case CamKind: return "Which kind of kill the rows below are for: driving kills, headshots, other gunshot kills, explosion kills or bleed-outs. Each kind has its own kill cam settings.";
    case CamMore: return "Shows or hides the settings for long shots (how far counts as one, the zoom hold, the frozen close-up) and how fast the advanced kill cam flies in.";
    case PresetSlot: return "Which of your preset slots the rows below save to and load from. Each slot holds every Overkill setting.";
    case SurviveSmall: return "How likely someone who loses a hand or a foot lives on: down, bleeding and writhing, but never bled out. The rest bleed out like any other lost limb.";
    case SurviveLarge: return "How likely someone who loses a forearm, a calf, a whole arm or a whole leg lives on, down and writhing. The rest bleed out (BleedOutSeconds). A head or a whole-body burst always kills.";
    case Dying: return "On: maimed and badly hurt peds go into the game's own injured state (crawling, writhing) while they bleed out. Off: they lie limp.";
    case SlowSpeed: return "Game speed while the kill cam plays, as a share of normal speed. Each press steps through 5, 10, 15, 20, 25, 35 and 50%.";
    case Cooldown: return "How long after one kill cam ends before the next one can start. Each press steps through 0, 1, 2, 3, 5 and 10 seconds.";
    case AdvLongFrom: return "Distance threshold for long-shot HD loading and zoom-first approach in advanced kill cam (50 to 200 m, then off). Kills past 200 m always count as long shots.";
    case AdvHold: return "How long the zoom toward a far victim holds while their area loads before flying or cutting in (up to 2x on very long shots). Steps 0.2 to 1.0 s.";
    case AdvFreeze: return "After a long shot, how long time stays frozen on the close-up of the victim before their death plays in slow motion. Each press steps through 0.3, 0.5, 0.8, 1.2, 1.6 and 2 seconds.";
    case AdvFly: return "How fast the advanced kill cam flies from your view to the victim. Each press steps through x0.5, x0.75, x1, x1.5 and x2.";
    case CamRange: return "How far away a driving, explosion or bleed-out kill can be and still get the kill cam. Your gunshot kills (sniper kills too) count at any distance. Each press steps through 30, 60, 100, 200 and 500 m.";
    case KillCam: return "Slows time and cuts to a camera on your kills, then eases back. Off disables the camera (use Seamless kill slow-mo for camera-free slow motion). Held off if another mod changes speed.";
    case Spare: return "On: your partner (Lucia or Jason, whoever you are not playing) and anyone in your group are left alone, like you: no cuts, no dying state, no bleeding out. They still take the game's own damage.";
    case SpareStory: return "On: the game's story characters (its persistent, named cast) and anyone the game won't let be hurt are left alone: no cuts, no dying state, no bleeding out. Off: only the game's own rules protect them.";
    case Blood: return "Bodies that burst or lose a limb leave pools of blood on the floor where they land. Whole-body bursts leave the most (BloodAmount in overkill.ini).";
    default: return "Writes one line per burst (and per ignored big hit) to vise.log for tuning.";
    }
}
void build()
{
    auto l = labels();
    std::string snap;
    for (auto& s : l) snap += s + '\n';
    if (snap == shown) {
        for (int r = 0; r < Count; ++r)
            if (bool* f = flag(r); f && items[r]) api->set_toggle(items[r], *f);
        return;
    }
    for (auto& it : items) if (it) api->remove_item(it);
    items.fill(0);
    for (int r = 0; r < Count; ++r) {
        if (l[r].empty()) continue; // hidden (the edit prompt when there is nothing to apply)
        void* user = reinterpret_cast<void*>(intptr_t(r + 1));
        if (bool* f = flag(r)) api->toggle(page_of(r), l[r].c_str(), describe(r), *f, on_toggle, user, &items[r]);
        else api->action(page_of(r), l[r].c_str(), describe(r), on_action, user, &items[r]);
    }
    shown = snap;
}
void tick()
{
    const MenuApi* now = resolve();
    if (now != api) { api = nullptr; page = 0; cam_page = 0; tune_page = 0; presets_page = 0; items.fill(0); shown.clear(); }
    if (!api && now && g_time >= retry) {
        if (now->submenu(page_id, "Brutal Overkill", "Configurable dismemberment, seamless slow-mo, and Brutal Fistfights.", &page) == VISE_OK &&
            now->submenu(cam_page_id, "Brutal Overkill: Kill cam", "Slow motion and a camera on your kills: which kills, basic or advanced, how often and how long.", &cam_page) == VISE_OK &&
            now->submenu(tune_page_id, "Brutal Overkill: Weapons and gore", "What it takes to cut, per weapon type and per weapon: each body part, range falloff, and whether limbs drop or fly.", &tune_page) == VISE_OK &&
            now->submenu(presets_page_id, "Brutal Overkill: Presets", "Load the built-in Realistic Weapons or Rockstar Weapons tuning, or save all your Overkill settings to a preset slot and load them back.", &presets_page) == VISE_OK) {
            api = now;
            logf(VISE_LOG_INFO, "overkill: VISE menu pages registered (Extensions & Custom Menus > Brutal Overkill)");
        } else {
            if (page && now->remove_submenu) now->remove_submenu(page);
            if (cam_page && now->remove_submenu) now->remove_submenu(cam_page);
            if (tune_page && now->remove_submenu) now->remove_submenu(tune_page);
            if (presets_page && now->remove_submenu) now->remove_submenu(presets_page);
            page = cam_page = tune_page = presets_page = 0;
            retry = g_time + 2;
        }
    }
    // hand edits to overkill.ini, checked once a second
    static double next_check = 0;
    if (g_time >= next_check) {
        next_check = g_time + 1;
        const uint64_t st = ini_stamp();
        if (st && st != g_ini_seen) {
            g_ini_seen = st;
            if (g_cfg.ini_changes == IniAlways || (g_cfg.ini_changes == IniAsk && (!os::kHasMenu || !api))) apply_ini_edit();
            else if (g_cfg.ini_changes == IniAsk && !g_ini_pending) {
                g_ini_pending = true;
                logf(VISE_LOG_INFO, "overkill: overkill.ini was edited; apply it from the Brutal Overkill menu page");
            }
        }
    }
    std::vector<std::pair<int, int>> todo;
    { std::lock_guard l(mutex); todo.swap(pending); }
    for (auto [row, value] : todo) {
        // which tune is shown: nothing saved
        if (row == TType) { sel_type = (sel_type + 1) % kTypes; sel_weapon = -1; continue; }
        if (row == CamKind) { sel_cam = (sel_cam + 1) % 5; continue; }
        if (row == CamMore) { cam_more = !cam_more; continue; }
        if (row == PresetSlot) { sel_preset = (sel_preset + 1) % kPresets; continue; }
        if (row == Guide) { guide::open(); continue; }
        if (row == TWeapon) { next_weapon(); continue; }
        const Config before_cfg = g_cfg;
        const ConfigText before = config_text();
        if (row == TMode) g_tune.mode = (g_tune.mode + 1) % 3;
        else if (row == TOwn) {
            if (value != 0) edit_target();
            else if (g_tune.mode != ModeSimple) target()->own = false;
        }
        else if (row == TCut) edit_target().cut = value != 0;
        else if (row >= TPartFirst && row <= TPartLast) {
            float& v = edit_target().need[row - TPartFirst];
            if (v >= kNever - .01f) v = .05f;
            else if (v >= .99f) v = row == TPartLast ? .05f : kNever; // the body always has a threshold
            else cycle(v, {.05f, .1f, .15f, .2f, .25f, .3f, .35f, .4f, .5f, .6f, .75f, .9f, 1.f});
        }
        else if (row == TFallTo) {
            Tune& t = edit_target();
            if (t.fall_to >= 999.f) t.fall_to = 0;
            else {
                do cycle(t.fall_to, {8.f, 10.f, 12.f, 15.f, 18.f, 20.f, 30.f, 45.f, 60.f, 80.f, 100.f, 150.f, 200.f, 300.f, 400.f, 500.f, 800.f, 1000.f});
                while (t.fall_to <= t.fall_from && t.fall_to < 999.f);
                if (t.fall_to <= t.fall_from) t.fall_from = 0;
            }
        }
        else if (row == TFallFrom) {
            Tune& t = edit_target();
            cycle(t.fall_from, {0.f, 2.f, 3.f, 5.f, 7.f, 10.f, 15.f, 20.f, 25.f, 30.f, 50.f, 75.f, 100.f, 150.f, 200.f, 300.f, 500.f});
            if (t.fall_from >= t.fall_to) t.fall_from = 0;
        }
        else if (row == TFallMin) {
            Tune& t = edit_target();
            if (t.fall_min >= .99f) t.fall_min = 0;
            else cycle(t.fall_min, {0.f, .1f, .2f, .3f, .4f, .5f, .6f, .7f, .8f, .9f, 1.f});
        }
        else if (row == TDrop) {
            Tune& t = edit_target();
            if (t.drop >= .99f) t.drop = 0;
            else cycle(t.drop, {0.f, .1f, .2f, .3f, .4f, .5f, .6f, .7f, .8f, .9f, 1.f});
        }
        else if (row == TuneRealism || row == TuneScaled) {
            g_cfg.realistic_weapons = (row == TuneRealism);
            apply_style(row == TuneScaled);
            if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: loaded the %s tuning", row == TuneScaled ? "Rockstar Weapons" : "Realistic Weapons");
        }
        else if (row == DismemberChance) {
            cycle(g_cfg.dismember_chance, {0.f, 10.f, 25.f, 50.f, 75.f, 90.f, 100.f});
        }
        else if (row == ThresholdScale) {
            cycle(g_cfg.damage_threshold_scale, {.25f, .5f, .75f, 1.f, 1.25f, 1.5f, 2.f, 2.5f, 3.f});
        }
        else if (row == SurviveSmall || row == SurviveLarge) {
            float& v = row == SurviveSmall ? g_cfg.survive_small : g_cfg.survive_large;
            cycle(v, {0.f, 10.f, 25.f, 50.f, 75.f, 90.f, 100.f});
        }
        else if (bool* f = flag(row)) *f = value != 0;
        else if (cam_chance_row(row)) {
            constexpr float steps[] = {0.f, 10.f, 25.f, 50.f, 75.f, 90.f, 100.f};
            float& c = g_cfg.cam_chance[cam_kind(row)];
            float next = steps[0];
            for (float st : steps) if (st > c + .01f) { next = st; break; }
            c = next;
        }
        else if (row == CamRange) {
            constexpr float steps[] = {30.f, 60.f, 100.f, 200.f, 500.f};
            float next = steps[0];
            for (float st : steps) if (st > g_cfg.killcam_range + .5f) { next = st; break; }
            g_cfg.killcam_range = next;
        }
        else if (row == SlowSpeed || row == Cooldown || (row >= AdvLongFrom && row <= AdvFly)) {
            // press: the next step up, wrapping round to the first
            auto cycle = [](float& v, std::initializer_list<float> steps) {
                float next = *steps.begin();
                for (float st : steps) if (st > v + .001f) { next = st; break; }
                v = next;
            };
            switch (row) {
            case SlowSpeed: cycle(g_cfg.slowmo_speed, {.05f, .1f, .15f, .2f, .25f, .35f, .5f}); break;
            case Cooldown: cycle(g_cfg.slowmo_cooldown, {0.f, 1.f, 2.f, 3.f, 5.f, 10.f}); break;
            case AdvLongFrom: // 50 .. 200, then off (0), then back to 50
                if (g_cfg.adv_long_from >= 199.f) g_cfg.adv_long_from = 0.f;
                else cycle(g_cfg.adv_long_from, {50.f, 75.f, 100.f, 150.f, 200.f});
                break;
            case AdvHold: cycle(g_cfg.adv_long_hold, {.2f, .3f, .45f, .6f, .8f, 1.f}); break;
            case AdvFreeze: cycle(g_cfg.adv_freeze, {.3f, .5f, .8f, 1.2f, 1.6f, 2.f}); break;
            case AdvFly: cycle(g_cfg.adv_fly_speed, {.5f, .75f, 1.f, 1.5f, 2.f}); break;
            }
        }
        else if (row == IniApply || row == IniAlwaysApply || row == IniStopAsking) {
            if (!g_ini_pending) continue; // already handled (a stale press)
            if (row == IniStopAsking) { g_cfg.ini_changes = IniOff; g_ini_pending = false; }
            else {
                apply_ini_edit();
                if (row == IniAlwaysApply) g_cfg.ini_changes = IniAlways;
            }
            os::ini_write("overkill", "IniChanges", kIniChangesKeys[g_cfg.ini_changes], g_ini);
            g_ini_seen = ini_stamp();
            continue; // only the choice is saved: the rest stays as edited
        }
        else if (row == IniMode) {
            g_cfg.ini_changes = (g_cfg.ini_changes + 1) % 3;
            if (g_cfg.ini_changes != IniAsk) g_ini_pending = false;
        }
        else if (cam_approach_row(row)) {
            int& a = g_cfg.cam_approach[cam_kind(row)];
            a = (a + 1) % 4;
        }
        else if (const int k = preset_slot(row); k >= 0) {
            if ((row - PresetFirst) % 2 == 0) save_preset(k);
            else if (load_preset(k)) { if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: loaded preset %d", k + 1); }
            shown.clear(); // labels and toggles change
            continue;      // already saved (or nothing to load)
        }
        else if (cam_length_row(row)) {
            constexpr float steps[] = {.75f, 1.f, 1.5f, 2.f, 3.f, 4.f, 5.f};
            float& len = g_cfg.cam_seconds[cam_kind(row)];
            float next = steps[0];
            for (float st : steps) if (st > len + .01f) { next = st; break; }
            len = next;
        }
        save_changed(before);
        sync_host_settings(before_cfg);
    }
    if (api) build();
}
} // namespace menu

#ifdef _WIN32
// ------------------------------------------------------------------ Kerosene menu
// Under Kerosene (no vise-menu), the same rows as Kerosene addon pages: every row made once, then its label,
// visibility and switch kept in step with the VISE rows' text each frame.
namespace kero {
const KeroseneApiV1* api = nullptr;
KeroMenu root = 0, cam = 0, tune = 0, presets = 0;
std::array<KeroItem, menu::Count> item{};
std::array<std::string, menu::Count> label;
std::array<int8_t, menu::Count> tog{}, vis{};
bool built = false;

void reset() { built = false; item.fill(0); root = cam = tune = presets = 0; }
void attach(const KeroseneApiV1* a)
{
    if (a && !KEROSENE_API_HAS(a, item_set_description)) {
        logf(VISE_LOG_WARN, "overkill: this Kerosene is too old for Overkill's pages (needs addon ABI 1.1, Kerosene 0.10 or later)");
        a = nullptr;
    }
    if (a != api) { api = a; reset(); }
}
std::string clip(const std::string& t) { return t.size() > 96 ? t.substr(0, 93) + "..." : t; }
const char* text_or(const char* t) { return t ? t : ""; }
KeroMenu page_menu(int r)
{
    const char* p = menu::page_of(r);
    return p == menu::cam_page_id ? cam : p == menu::tune_page_id ? tune : p == menu::presets_page_id ? presets : root;
}
void build()
{
    void* c = api->context;
    root = api->menu_create(c, "Overkill");
    cam = api->menu_create(c, "Overkill: Kill cam");
    tune = api->menu_create(c, "Overkill: Weapons and gore");
    presets = api->menu_create(c, "Overkill: Presets");
    if (!root || !cam || !tune || !presets) {
        logf(VISE_LOG_WARN, "overkill: Kerosene would not make Overkill's pages");
        api = nullptr;
        return;
    }
    const auto l = menu::labels();
    for (int r = 0; r < menu::Count; ++r) {
        void* user = reinterpret_cast<void*>(intptr_t(r + 1));
        const std::string text = clip(l[r].empty() ? std::string("-") : l[r]);
        if (bool* f = menu::flag(r)) {
            item[r] = api->add_toggle(c, page_menu(r), text.c_str(), text_or(menu::describe(r)), *f ? 1 : 0,
                                      reinterpret_cast<KeroToggleFn>(&menu::on_toggle), user);
            tog[r] = *f ? 1 : 0;
        } else {
            item[r] = api->add_action(c, page_menu(r), text.c_str(), text_or(menu::describe(r)),
                                      reinterpret_cast<KeroActionFn>(&menu::on_action), user);
        }
        label[r] = l[r];
        vis[r] = 1;
        if (l[r].empty() && item[r]) { api->item_set_visible(c, item[r], 0); vis[r] = 0; }
    }
    api->add_link(c, root, "Overkill: Kill cam", "Slow motion and a camera on your kills: which kills, basic or advanced, how often and how long.", cam);
    api->add_link(c, root, "Overkill: Weapons and gore", "What it takes to cut, per weapon type and per weapon: each body part, range falloff, and whether limbs drop or fly.", tune);
    api->add_link(c, root, "Overkill: Presets", "Load the built-in Realistic Weapons or Rockstar Weapons tuning, or save all your Overkill settings to a preset slot and load them back.", presets);
    built = true;
    logf(VISE_LOG_INFO, "overkill: settings pages added to Kerosene (Addons > Overkill)");
}
void sync()
{
    if (!api) return;
    if (!built) { build(); if (!built) return; }
    void* c = api->context;
    const auto l = menu::labels();
    for (int r = 0; r < menu::Count; ++r) {
        if (!item[r]) continue;
        if (l[r] != label[r]) {
            if (!l[r].empty()) {
                api->item_set_label(c, item[r], clip(l[r]).c_str());
                api->item_set_description(c, item[r], text_or(menu::describe(r)));
            }
            label[r] = l[r];
        }
        const int8_t v = l[r].empty() ? 0 : 1;
        if (v != vis[r]) { api->item_set_visible(c, item[r], v); vis[r] = v; }
        if (bool* f = menu::flag(r)) {
            const int8_t t = *f ? 1 : 0;
            if (t != tog[r]) { api->item_set_toggle(c, item[r], t); tog[r] = t; }
        }
    }
}
} // namespace kero

// ------------------------------------------------------------------ setup guide
// A window over the game that walks through the main settings, one step at a time, using the menu's own rows
// (their text, explanation and press), so a choice here is the same as one in the menu. Opens by itself once,
// on the first run, and from the menu any time. Drawn with ViceHook's overlay (Kerosene's ViceHook, or VISE's
// ViceHook bridge). Keyboard: arrows, Enter, Backspace, Esc. Pad: d-pad, A, B.
namespace guide {
using namespace menu;
struct Step { const char* title; const char* text; std::vector<int> rows; };
const std::vector<Step>& steps()
{
    static const std::vector<Step> s = [] {
        std::vector<Step> v = {
            {"Welcome to Overkill",
             "Overkill makes heavy hits tear people apart, piece by piece, and gives your best kills a slow-motion kill cam. "
             "This guide goes through the main settings and says what each one does. Every choice is saved as you make it, "
             "and you can open this guide again from the Overkill menu.",
             {Enabled}},
            {"How easily limbs come off",
             "Every weapon has its own damage needed to take off each body part. Start from one of the two built-in tunings. "
             "You can fine-tune single weapons later on the Overkill: Weapons and gore page.",
             {TuneScaled, TuneRealism, TMode}},
            {"After a limb comes off",
             "Losing the head always kills. Someone who loses a hand, a foot or a bigger piece goes down in the game's injured "
             "state, conscious and writhing. These chances decide who lives on and who bleeds out.",
             {SurviveSmall, SurviveLarge, Dying, Blood}},
            {"Who is left alone",
             "Overkill can leave your partner, your group and the game's story characters alone. They still take the game's "
             "own damage.",
             {Spare, SpareStory}},
            {"Kill cam",
             "Your kills can get slow motion and a camera on the victim. Basic sweeps round them; advanced freezes time and "
             "flies the camera in to a close-up.",
             {KillCam, SlowSpeed, Cooldown, CamRange}},
            {"Kill cam for each kind of kill",
             "Driving, headshot, other gunshot, explosion and bleed-out kills each have their own kill cam settings. "
             "Pick a kind of kill, then set it up; pick the next kind to set that one.",
             {CamKind}},
            {"All set",
             "That's the main settings done. More are in the Overkill menu: long shots on Overkill: Kill cam, every weapon on "
             "Overkill: Weapons and gore, and three slots to save your setup on Overkill: Presets.",
             {IniMode}},
        };
        for (int r = CamFirst; r <= CamLast; ++r) v[5].rows.push_back(r);
        return v;
    }();
    return s;
}

bool is_open = false;
int step = 0, sel = 0;
bool auto_tried = false;
double flash_until = 0;
std::string flash;
enum Key { KUp, KDown, KLeft, KRight, KOk, KBack, KClose, KCount };
bool prev[KCount]{};
double next_repeat[KCount]{};
// Keys and pad buttons as ViceHook's key handler sees them: under ViceHook, blocking the game's keyboard (below)
// also hides it from GetAsyncKeyState, but the handler still gets every key, and pad buttons as VK_GAMEPAD_*.
bool g_key[256]{};
bool g_handler = false;
void on_key(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL, BOOL up)
{
    if (key < 256) g_key[key] = !up;
}
// The game's own controls, turned off each frame while the guide is open, as VISE's menu does while it is open
// (the same set, pads 0 and 2). Under Kerosene, ViceHook's blockGameInput also holds the keyboard and pad.
constexpr int32_t kControls[] = {-1860390754, 1141111167, -1384133541, 1710877787, 1138488863, 814057702, -69749786, -875187602, 285921746, 1662638961, 97156178, -1503741260, -558677229, -944425974, 359624985, 1840825903, 2080465600, 1291350480, -578604409, 1477198963, -824104112, -640622144, -1879280170, -822242784, -17122892, 130948705, -128997553, 559666674, 1925351654, -485697785, -1404316431, -1220818313, -719620017, -562475458, -197984200, -674562833, 1671483992, 1708280984};
void disable_controls()
{
    for (int32_t pad : {0, 2})
        for (int32_t c : kControls) g_inv.invoke_void(vise::natives::PAD::DISABLE_CONTROL_ACTION, pad, c, true);
}
void hook_keys(bool on)
{
    if (on == g_handler) return;
    if (on && vh::api.keyboardHandlerRegister) { vh::api.keyboardHandlerRegister(on_key); g_handler = true; }
    else if (!on && g_handler) {
        if (vh::api.keyboardHandlerUnregister) vh::api.keyboardHandlerUnregister(on_key);
        g_handler = false;
        std::memset(g_key, 0, sizeof g_key);
    }
}

bool available() { return vh::api.can_draw(); }
void open()
{
    if (!available()) return;
    is_open = true;
    step = 0;
    sel = 0;
    for (bool& p : prev) p = true; // the key that opened it does not act at once
    hook_keys(true);
}
void close()
{
    is_open = false;
    hook_keys(false);
    if (!g_setup_done) {
        g_setup_done = true;
        os::ini_write("overkill", "SetupDone", "true", g_ini);
        g_ini_seen = ini_stamp();
    }
}

// a row's menu text without the menu's "(press ...)" hints, and with its switch state
std::string shown_text(int r, const std::string& l)
{
    std::string t = l;
    for (size_t p; (p = t.find(" (press")) != std::string::npos;) {
        const size_t e = t.find(')', p);
        t.erase(p, e == std::string::npos ? std::string::npos : e - p + 1);
    }
    const size_t b = t.find_first_not_of(' ');
    t = b == std::string::npos ? std::string() : t.substr(b);
    if (bool* f = flag(r)) t += *f ? ":  On" : ":  Off";
    return t;
}

struct Entry { int row; int kind; std::string text; }; // kind 0 row, 1 next/finish, 2 back, 3 close
std::vector<Entry> entries(const std::array<std::string, Count>& l)
{
    std::vector<Entry> e;
    const Step& s = steps()[step];
    for (int r : s.rows) if (!l[r].empty()) e.push_back({r, 0, shown_text(r, l[r])});
    const bool last = step + 1 == int(steps().size());
    e.push_back({-1, 1, last ? "Finish" : "Next"});
    if (step > 0) e.push_back({-1, 2, "Back"});
    if (!last) e.push_back({-1, 3, "Close the guide"});
    return e;
}

bool focused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}
void poll(bool down[KCount])
{
    const bool f = focused();
    auto k = [f](int vk) { return g_key[vk] || (f && (GetAsyncKeyState(vk) & 0x8000) != 0); };
    down[KUp] = k(VK_UP) || g_key[0xCB] || g_key[0xD3];    // VK_GAMEPAD_DPAD_UP, left stick up
    down[KDown] = k(VK_DOWN) || g_key[0xCC] || g_key[0xD4];
    down[KLeft] = k(VK_LEFT) || g_key[0xCD] || g_key[0xD6];
    down[KRight] = k(VK_RIGHT) || g_key[0xCE] || g_key[0xD5];
    down[KOk] = k(VK_RETURN) || g_key[0xC3];               // VK_GAMEPAD_A
    down[KBack] = k(VK_BACK) || g_key[0xC4];               // VK_GAMEPAD_B
    down[KClose] = k(VK_ESCAPE);
    VhPad p{};
    if (vh::api.getPadState && vh::api.getPadState(&p)) {
        down[KUp] |= (p.buttons & 0x0001) != 0 || p.thumbLY > 16000;
        down[KDown] |= (p.buttons & 0x0002) != 0 || p.thumbLY < -16000;
        down[KLeft] |= (p.buttons & 0x0004) != 0 || p.thumbLX < -16000;
        down[KRight] |= (p.buttons & 0x0008) != 0 || p.thumbLX > 16000;
        down[KOk] |= (p.buttons & 0x1000) != 0;   // A / cross
        down[KBack] |= (p.buttons & 0x2000) != 0; // B / circle
    }
}
// pressed this frame, with repeats while up/down/left/right are held
bool pressed(int k, const bool down[KCount])
{
    const double now = GetTickCount64() / 1000.0;
    bool hit = false;
    if (down[k] && !prev[k]) { hit = true; next_repeat[k] = now + .4; }
    else if (down[k] && k <= KRight && now >= next_repeat[k]) { hit = true; next_repeat[k] = now + .12; }
    return hit;
}

void press_row(int r)
{
    void* user = reinterpret_cast<void*>(intptr_t(r + 1));
    if (bool* f = flag(r)) on_toggle(user, *f ? 0 : 1);
    else on_action(user);
    if (r == TuneScaled || r == TuneRealism) {
        flash = r == TuneScaled ? "Rockstar Weapons tuning loaded" : "Realistic Weapons tuning loaded";
        flash_until = g_time + 2.5;
    }
}
void go(int to)
{
    if (to >= int(steps().size())) { close(); return; }
    step = (std::max)(0, to);
    sel = 0;
}

float text_width(const std::string& t, float size)
{
    const float w = vh::api.getTextWidth ? vh::api.getTextWidth(t.c_str(), size) : 0.f;
    return w > 0.f ? w : float(t.size()) * size * .3f;
}
std::vector<std::string> wrap(const std::string& text, float size, float max_w)
{
    std::vector<std::string> out;
    std::string line, word;
    auto flush_word = [&] {
        if (word.empty()) return;
        const std::string tryline = line.empty() ? word : line + " " + word;
        if (!line.empty() && text_width(tryline, size) > max_w) { out.push_back(line); line = word; }
        else line = tryline;
        word.clear();
    };
    for (char ch : text) {
        if (ch == ' ') flush_word();
        else word += ch;
    }
    flush_word();
    if (!line.empty()) out.push_back(line);
    return out;
}

void draw(const std::vector<Entry>& e)
{
    auto& d = vh::api;
    const float x = .27f, w = .46f, y = .13f, h = .74f, pad = .02f, inner = w - 2 * pad;
    d.drawRect(x, y, w, h, 0x0C0E13EEu);
    d.drawRect(x, y, w, .006f, 0xB3202AFFu);
    char head[64];
    std::snprintf(head, sizeof head, "OVERKILL SETUP   %d / %d", step + 1, int(steps().size()));
    d.drawText(head, x + pad, y + .022f, .015f, 0x8A909CFFu, 0);
    const Step& s = steps()[step];
    d.drawText(s.title, x + pad, y + .045f, .03f, 0xFFFFFFFFu, 0);
    float cy = y + .095f;
    for (const auto& line : wrap(s.text, .018f, inner)) { d.drawText(line.c_str(), x + pad, cy, .018f, 0xD2D6DEFFu, 0); cy += .025f; }
    cy += .02f;
    for (int i = 0; i < int(e.size()); ++i) {
        const bool on = i == sel;
        const float rh = .036f;
        if (e[i].kind != 0 && (i == 0 || e[i - 1].kind == 0)) cy += .012f; // a gap before the buttons
        if (on) {
            d.drawRect(x + pad - .006f, cy - .006f, inner + .012f, rh, 0x2A303CFFu);
            d.drawRect(x + pad - .006f, cy - .006f, .003f, rh, 0xB3202AFFu);
        }
        const uint32_t col = e[i].kind == 0 ? (on ? 0xFFFFFFFFu : 0xC8CCD4FFu) : (on ? 0xFFFFFFFFu : 0x9CA3B0FFu);
        d.drawText(e[i].text.c_str(), x + pad + .006f, cy, .02f, col, 0);
        cy += rh + .004f;
    }
    // what the chosen row does
    const char* about = nullptr;
    if (sel < int(e.size())) {
        if (e[sel].kind == 0) about = describe(e[sel].row);
        else if (e[sel].kind == 1) about = step + 1 == int(steps().size()) ? "Close the guide. Open it again from the Overkill menu." : "On to the next step.";
        else if (e[sel].kind == 2) about = "Back to the previous step.";
        else about = "Close the guide; everything you set so far is kept. Open it again from the Overkill menu.";
    }
    float ay = y + h - .155f;
    if (about) {
        int n = 0;
        for (const auto& line : wrap(about, .016f, inner)) {
            if (++n > 4) break;
            d.drawText(line.c_str(), x + pad, ay, .016f, 0xA7AEBBFFu, 0);
            ay += .022f;
        }
    }
    if (g_time < flash_until) d.drawText(flash.c_str(), x + w - pad, y + .022f, .015f, 0x7CD992FFu, 2);
    d.drawText("Up/Down: choose   Enter or Left/Right: change   Backspace: back   Esc: close   (pad: d-pad, A, B)",
               x + w / 2, y + h - .032f, .014f, 0x707786FFu, 1);
}

void tick()
{
    if (!is_open && !g_setup_done && !auto_tried && g_time > 20 && !slowmo::active && available()) {
        // the first run: open once the player is in the world, not on a loading screen
        const auto player = vise::game::Player::local(g_inv).ped_handle();
        if (player.valid() && !g_inv.call<bool>(vise::natives::CAMERA::IS_SCREEN_FADED_OUT) &&
            !g_inv.call<bool>(vise::natives::DLC::GET_IS_LOADING_SCREEN_ACTIVE)) {
            auto_tried = true;
            open();
            if (vh::api.showNotification) vh::api.showNotification("Overkill: first-time setup. Esc closes it; it's also in the Overkill menu.");
        }
    }
    if (!is_open) return;
    if (!available()) { is_open = false; hook_keys(false); return; }
    if (vh::api.blockGameInput) vh::api.blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
    disable_controls();
    const auto l = labels();
    auto e = entries(l);
    sel = std::clamp(sel, 0, int(e.size()) - 1);
    bool down[KCount]{};
    poll(down);
    bool hit[KCount];
    for (int k = 0; k < KCount; ++k) hit[k] = pressed(k, down);
    for (int k = 0; k < KCount; ++k) prev[k] = down[k];
    if (hit[KClose]) { close(); return; }
    if (hit[KUp]) sel = (sel + int(e.size()) - 1) % int(e.size());
    if (hit[KDown]) sel = (sel + 1) % int(e.size());
    const Entry cur = e[sel];
    if (hit[KBack]) { if (step > 0) go(step - 1); else { close(); return; } }
    else if (hit[KOk] || hit[KLeft] || hit[KRight]) {
        if (cur.kind == 0) press_row(cur.row);
        else if (hit[KLeft] && !hit[KOk]) { if (step > 0) go(step - 1); }
        else if (cur.kind == 1) { go(step + 1); if (!is_open) return; }
        else if (cur.kind == 2) go(step - 1);
        else if (hit[KOk]) { close(); return; }
    }
    draw(entries(l));
}
} // namespace guide
#else
// Kerosene and the ViceHook overlay the guide is drawn with are Windows only.
namespace guide {
bool available() { return false; }
void open() {}
} // namespace guide
#endif

// ------------------------------------------------------------------ lifecycle

std::atomic<bool> g_started{false};
bool g_bundled = false;
bool g_deferring = false;   // bundled copy standing down for the standalone plugin
double g_defer_check = -1;
bool g_own_timer = false;   // this copy lifts the engine's minimum slowed step itself (standalone, or a bundling
                            // host that does not do it)
double g_timer_retry = 0;

#ifdef _WIN32
constexpr wchar_t kStandaloneMarker[] = L"OVERKILL_STANDALONE_ACTIVE";
// Which bundled copy runs when the standalone plugin is absent: the first to claim it (its module address).
constexpr wchar_t kBundledMarker[] = L"OVERKILL_BUNDLED_ACTIVE";

HMODULE own_module()
{
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&g_started), &m);
    return m;
}
// True if this bundled copy holds (or now takes) the claim; false if another loaded copy holds it.
bool claim_bundled()
{
    wchar_t v[32]{}, mine[32];
    std::swprintf(mine, 32, L"%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(own_module())));
    if (GetEnvironmentVariableW(kBundledMarker, v, 32) > 0 && std::wcscmp(v, mine) != 0) {
        // held by another copy: still loaded? (a module that went without releasing it leaves a stale claim)
        HMODULE other = nullptr;
        const auto addr = static_cast<uintptr_t>(std::wcstoull(v, nullptr, 16));
        if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCWSTR>(addr), &other) &&
            reinterpret_cast<uintptr_t>(other) == addr)
            return false;
    }
    SetEnvironmentVariableW(kBundledMarker, mine);
    return true;
}
void release_bundled()
{
    wchar_t v[32]{}, mine[32];
    std::swprintf(mine, 32, L"%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(own_module())));
    if (GetEnvironmentVariableW(kBundledMarker, v, 32) > 0 && std::wcscmp(v, mine) == 0)
        SetEnvironmentVariableW(kBundledMarker, nullptr);
}
bool standalone_active()
{
    wchar_t v[4];
    return GetEnvironmentVariableW(kStandaloneMarker, v, 4) > 0;
}
void mark_standalone(bool on) { SetEnvironmentVariableW(kStandaloneMarker, on ? L"1" : nullptr); }
#else
// No other Linux mod builds Overkill in: the one copy always runs.
bool claim_bundled() { return true; }
void release_bundled() {}
bool standalone_active() { return false; }
void mark_standalone(bool) {}
#endif

void drop_menu()
{
    if (menu::api && menu::resolve(true) == menu::api) {
        for (auto it : menu::items) if (it) menu::api->remove_item(it);
        if (menu::page && menu::api->remove_submenu) menu::api->remove_submenu(menu::page);
        if (menu::cam_page && menu::api->remove_submenu) menu::api->remove_submenu(menu::cam_page);
        if (menu::tune_page && menu::api->remove_submenu) menu::api->remove_submenu(menu::tune_page);
        if (menu::presets_page && menu::api->remove_submenu) menu::api->remove_submenu(menu::presets_page);
    }
    menu::api = nullptr;
    menu::page = 0;
    menu::cam_page = 0;
    menu::tune_page = 0;
    menu::presets_page = 0;
    menu::items.fill(0);
    menu::shown.clear();
}

// The bite, in the copy that is running.
int64_t bite_here(const vise::NativeHandle& ped, const vise::NativeHandle& attacker, const vise::Vec3& at, float radius,
                  uint32_t flags)
{
    if (!g_cfg.enabled || !g_cfg.dismemberment) return 0;
    if (!game::available) return -1;
    if (!ped.valid() || !(radius > 0.f) || !std::isfinite(radius) || !std::isfinite(at.x) || !std::isfinite(at.y) ||
        !std::isfinite(at.z))
        return 0;
    const auto player = vise::game::Player::local(g_inv).ped_handle();
    if (player.valid() && ped.lo == player.lo && ped.hi == player.hi) return 0;
    if (!g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, ped) || !g_inv.call<bool>(vise::natives::PED::IS_PED_HUMAN, ped))
        return 0;
    if (spared(ped)) return 0; // your partner, your group, story characters
    // the ped's (and the attacker's) pool ids: the dismemberment request takes those
    game::Pool pool{};
    if (!game::read_pool(pool)) return -1;
    if (g_peds.size() < pool.capacity) g_peds.resize(pool.capacity);
    uint32_t index = 0, id = game::invalid_ped, by = game::invalid_ped;
    for (uint32_t i = 0; i < pool.capacity && (id == game::invalid_ped || (attacker.valid() && by == game::invalid_ped)); ++i) {
        uint32_t pid = 0;
        if (!game::pool_id(pool, i, pid)) continue;
        vise::NativeHandle h{};
        if (!game::to_handle(reinterpret_cast<void*>(pool.storage + i * uintptr_t(pool.stride)), h)) continue;
        if (h.lo == ped.lo && h.hi == ped.hi) { index = i; id = pid; }
        if (attacker.valid() && h.lo == attacker.lo && h.hi == attacker.hi) by = pid;
    }
    if (id == game::invalid_ped) return 0;
    Tracked& t = g_peds[index];
    if (t.id != id) { // not seen by the scan yet
        t = Tracked{};
        t.id = id;
        t.max_health = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_MAX_HEALTH, ped);
        t.health = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, ped);
    }
    // in reach: the torso means the whole body; otherwise every listed part whose bone is close
    uint64_t limbs = 0;
    bool whole = false;
    const float r2 = radius * radius;
    for (const auto& b : kBones) {
        vise::Vec3 p{};
        if (!bone_position(ped, b.bone, p)) continue;
        const float dx = p.x - at.x, dy = p.y - at.y, dz = p.z - at.z;
        if (dx * dx + dy * dy + dz * dz > r2) continue;
        if (b.limb < 0) whole = true;
        else limbs |= 1ull << b.limb;
    }
    if (whole) limbs = game::burst_mask;
    else {
        // a whole arm or leg in reach takes its lower parts with it; a forearm or calf its hand or foot
        auto covers = [&](int upper, int a, int b) { if (limbs & (1ull << upper)) limbs &= ~((1ull << a) | (1ull << b)); };
        covers(game::LUpperArm, game::LHand, game::LForearm);
        covers(game::RUpperArm, game::RHand, game::RForearm);
        covers(game::LThigh, game::LFoot, game::LCalf);
        covers(game::RThigh, game::RFoot, game::RCalf);
        covers(game::LForearm, game::LHand, game::LHand);
        covers(game::RForearm, game::RHand, game::RHand);
        covers(game::LCalf, game::LFoot, game::LFoot);
        covers(game::RCalf, game::RFoot, game::RFoot);
    }
    limbs &= ~t.cut;
    t.hold_until = g_time + 1.5;
    if (!limbs) {
        if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: bite (%.2f m): nothing (more) in reach", radius);
        return 0;
    }
    const int32_t health = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, ped);
    const int result = game::submit(id, by, limbs, whole ? 6.f : 4.f, 2.f);
    if (g_cfg.log)
        logf(result >= 0 ? VISE_LOG_INFO : VISE_LOG_WARN, "overkill: bite (%.2f m): limbs 0x%llX%s: %s", radius,
             static_cast<unsigned long long>(limbs), whole ? " (whole body)" : "",
             result == 1 ? "accepted" : result == 0 ? "rejected" : result == -1 ? "unavailable" : "faulted (disabled)");
    if (result != 1) return result < 0 ? result : 0;
    t.cut |= limbs;
    ++g_bursts;
    const bool alive = health > 0;
    queue_aftermath(ped, limbs, whole, alive);
    if ((flags & OVERKILL_BITE_KILL) && alive) {
        // as fatal cuts do: a tick after the cut, once the dismemberment request has gone through
        if (!g_falls.empty() && g_falls.back().ped.lo == ped.lo && g_falls.back().ped.hi == ped.hi) g_falls.back().kill = true;
        else kill_now(ped);
    }
    return static_cast<int64_t>(limbs);
}
int64_t VISE_CALL bite_abi(const OverkillHandle* ped, const OverkillHandle* attacker, const OverkillVec3* at, float radius,
                           uint32_t flags)
{
    if (!ped || !at) return 0;
    return bite_here(vise::NativeHandle{ped->lo, ped->hi}, vise::NativeHandle{attacker ? attacker->lo : 0, attacker ? attacker->hi : 0},
                     vise::Vec3{at->x, at->y, at->z}, radius, flags);
}
const OverkillGoreV1 g_gore_table{sizeof(OverkillGoreV1), 1, &bite_abi};

} // namespace

#ifdef _WIN32
// plugins\overkill.ini beside the given module (the .asi that hosts Overkill)
inline void ini_beside(HMODULE module, char* out, size_t size)
{
    wchar_t wpath[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(module, wpath, MAX_PATH * 2);
    std::wstring p(wpath, n);
    p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"overkill.ini";
    WideCharToMultiByte(CP_ACP, 0, p.c_str(), -1, out, static_cast<int>(size), nullptr, nullptr);
}
#endif

// image_base 0: find the game's image. Returns false (and logs why) if Overkill cannot run.
// bundled: a plugin that builds this file in. host_owns_timer: that host lifts the engine's minimum slowed step
// itself, asking kill_cam_running(); otherwise the running copy does it.
inline bool start(const vise_host_api_v1* host, uintptr_t image_base, const char* ini_path, bool bundled,
                  bool host_owns_timer = true)
{
    g_host = vise::Host(host);
    g_inv.bind(host);
    g_bundled = bundled;
    std::snprintf(g_ini, sizeof g_ini, "%s", ini_path);
    read_config();
    if (!ini_stamp()) save_config();
    const ConfigText before_host = config_text();
    apply_host_settings();
    save_changed(before_host);
    g_ini_seen = ini_stamp();
    const char* who = bundled ? "overkill (bundled)" : "overkill";
    g_base = image_base ? image_base : game::find_image_base();
    if (!g_base) {
        logf(VISE_LOG_ERROR, "%s: game image not found; disabled", who);
        return false;
    }
    if (!game::verify()) {
        logf(VISE_LOG_ERROR, "%s: game code differs from 1.0.2.1 (dismemberment signatures); disabled", who);
        return false;
    }
    if (!bundled) mark_standalone(true);
    g_own_timer = !bundled || !host_owns_timer;
    if (!bundled) fine_time::install();
    g_started.store(true, std::memory_order_release);
    logf(VISE_LOG_INFO, "%s %s: dismemberment signatures verified; tuning=%s kill_cam=%d dying=%d",
         who, kVersion, kModeKeys[g_tune.mode], g_cfg.kill_cam, g_cfg.dying);
    return true;
}

inline void tick(double dt)
{
    if (!g_started) return;
    g_time += dt;
    if (g_bundled && g_time >= g_defer_check) {
        // one copy runs: the standalone plugin if loaded, else the first bundled copy to claim it
        g_defer_check = g_time + 1;
        const bool standalone = standalone_active();
        const bool defer = standalone || !claim_bundled();
        static bool reported = false;
        if (defer != g_deferring || !reported) {
            reported = true;
            if (defer != g_deferring) {
                g_deferring = defer;
                if (defer) { drop_menu(); fine_time::remove(); }
            }
            logf(VISE_LOG_INFO, !defer ? "overkill (bundled): running (no other copy of Overkill is)"
                 : standalone ? "overkill (bundled): standalone overkill.asi is loaded; the bundled copy stands down"
                              : "overkill (bundled): another plugin's copy of Overkill is running; this copy stands down");
        }
    }
    if (g_own_timer && !g_deferring && !fine_time::ready && g_time >= g_timer_retry) {
        g_timer_retry = g_time + 5; // another copy may still hold the sites for a moment
        fine_time::install();
    }
    {
        // The game's own gore switches follow Enabled (and stand down with the bundled copy), and FullLimbs and
        // PostMortem as they change. Only here, on the game thread, is the game's code changed.
        static bool on = false, limbs = false, late = false;
        static float chance = -1.f;
        const bool want = !g_deferring && g_cfg.enabled && g_cfg.dismemberment && game::available;
        if (want && (!on || chance != bullet_roll() || limbs != g_cfg.full_limbs || late != g_cfg.post_mortem)) {
            if (on) native_gore::disable();
            limbs = g_cfg.full_limbs;
            late = g_cfg.post_mortem;
            native_gore::enable(limbs, late, bullet_roll());
            chance = bullet_roll();
            on = true;
        } else if (!want && on) {
            native_gore::disable();
            on = false;
            chance = -1.f;
        }
    }
    if (g_deferring) return;
    {
        const int pending_preset = g_pending_realistic.exchange(-1, std::memory_order_acq_rel);
        if (pending_preset >= 0) {
            const bool want_realistic = pending_preset != 0;
            if (want_realistic != g_cfg.realistic_weapons &&
                apply_realistic_weapons(want_realistic, true) && g_on_host_preset_synced) {
                g_on_host_preset_synced(want_realistic);
            }
        }
    }
    menu::tick();
#ifdef _WIN32
    kero::sync();
    guide::tick();
#endif
    if (!g_cfg.enabled || !game::available) {
        slowmo::stop();
        fine_time::sync_idle();
        corpses::release_all();
        melee_scale::restore();
        if (g_training_applied) {
            g_inv.invoke_void(vise::natives::PED::RESET_AI_MELEE_WEAPON_DAMAGE_MODIFIER);
            g_training_applied = false;
        }
        return;
    }
    {
        static double next_training_refresh = 0;
        if (g_cfg.melee_training) {
            if (!g_training_applied || g_time >= next_training_refresh) {
                g_inv.invoke_void(vise::natives::PED::SET_AI_MELEE_WEAPON_DAMAGE_MODIFIER, 0.15f);
                g_training_applied = true;
                next_training_refresh = g_time + 2.0;
            }
        } else if (g_training_applied) {
            g_inv.invoke_void(vise::natives::PED::RESET_AI_MELEE_WEAPON_DAMAGE_MODIFIER);
            g_training_applied = false;
        }
    }
    slowmo::tick();
    corpses::tick();
    aftermath_tick();
    bleed_tick();
    scan();
}

#ifdef _WIN32
// Kerosene's addon table (kerosene_addon_init), or NULL when it goes (kerosene_addon_shutdown).
inline void kerosene_attach(const KeroseneApiV1* api) { kero::attach(api); }
#endif

// For a host that bundles Overkill and owns the engine's minimum slowed step: true while the kill cam runs,
// when that minimum should be made tiny so the slowed world moves every frame.
inline bool kill_cam_running() { return g_started && !g_deferring && slowmo::active; }

inline void stop()
{
    native_gore::disable();
    slowmo::stop();
    corpses::release_all();
    melee_scale::restore();
    if (g_training_applied) {
        g_inv.invoke_void(vise::natives::PED::RESET_AI_MELEE_WEAPON_DAMAGE_MODIFIER);
        g_training_applied = false;
    }
    fine_time::remove();
    drop_menu();
#ifdef _WIN32
    guide::is_open = false;
    guide::hook_keys(false);
    kero::reset();
#endif
    g_falls.clear();
    g_bleeders.clear();
    if (g_started.load(std::memory_order_acquire) && !g_bundled) mark_standalone(false);
    if (g_started.load(std::memory_order_acquire) && g_bundled) release_bundled();
    g_started.store(false, std::memory_order_release);
    g_pending_realistic.store(-1, std::memory_order_release);
}

// This copy's gore table if it is the one running, else NULL (see OVERKILL_EXPORT_GORE_API).
inline const OverkillGoreV1* gore_table() { return g_started && !g_deferring ? &g_gore_table : nullptr; }

// Bite through whichever copy of Overkill is running: this one, or another module's (standalone overkill.asi or
// another plugin that bundles it). Returns as OverkillGoreV1::bite; -1 if no copy is running. Game thread only.
inline int64_t bite(const vise::NativeHandle& ped, const vise::NativeHandle& attacker, const vise::Vec3& at, float radius,
                    uint32_t flags = 0)
{
    if (g_started && !g_deferring) return bite_here(ped, attacker, at, radius, flags);
#ifdef _WIN32
    const HMODULE self = own_module();
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return -1;
    const OverkillGoreV1* api = nullptr;
    MODULEENTRY32W me{};
    me.dwSize = sizeof me;
    for (BOOL ok = Module32FirstW(snap, &me); ok && !api; ok = Module32NextW(snap, &me)) {
        if (me.hModule == self) continue;
        const auto get = reinterpret_cast<OverkillGoreGetV1>(GetProcAddress(me.hModule, "overkill_gore_get_v1"));
        const OverkillGoreV1* t = get ? get() : nullptr;
        if (t && t->version >= 1 && t->size >= sizeof(OverkillGoreV1) && t->bite) api = t;
    }
    CloseHandle(snap);
    if (!api) return -1;
    const OverkillHandle p{ped.lo, ped.hi}, a{attacker.lo, attacker.hi};
    const OverkillVec3 w{at.x, at.y, at.z};
    return api->bite(&p, &a, &w, radius, flags);
#else
    return -1;
#endif
}

} // namespace overkill

// Put this once, at file scope, in the .cpp of every plugin that builds Overkill in, so other plugins can find
// the running copy's gore table.
#define OVERKILL_EXPORT_GORE_API()                                                                                    \
    extern "C" VISE_PLUGIN_EXPORT const OverkillGoreV1* VISE_CALL overkill_gore_get_v1() { return overkill::gore_table(); }
