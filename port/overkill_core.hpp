// Modified by gw1337x, 2026-12-21: this is the Brutal Overkill fork of WinterMeat's Overkill 1.3.0 (GPL-3.0-only).
// Changes: pistol-whip and bare-fist detection, blunt/blade dismemberment switches, dismemberment chance and damage
// threshold scale, seamless kill slow motion, ambient corpse retention, and live host settings.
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
#include "cut_push.hpp"
#include "gore_life.hpp"
#include "mortal_hits.hpp"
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

inline constexpr const char* kVersion = "1.3.0 (Brutal Overkill)";

namespace {

// ------------------------------------------------------------------ state

vise::Host g_host{nullptr};
vise::game::NativeInvoker g_inv;
uintptr_t g_base = 0;
double g_time = 0;
double g_last_dt = 0.016;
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
    bool dismemberment = true;   // master switch for limb/explosion dismemberment (off = kill slow-mo/maiming only)
    bool block_vanilla_cuts = false; // when dismemberment is off: also block vanilla bullet cuts (keep off for Enhanced Gore)
    bool explosions = true;
    bool vehicles = true;
    bool gunshots = true;        // gunshots and any other cause
    float share = 0.5f;          // fraction of max health lost in one tick
    float explosion_radius = 8.f;
    float burst_radius = 3.f;     // explosion this close = direct hit, whole body goes
    bool fatal_cuts = true;     // head or burst: instant death; leg: drop and bleed out
    float bleed_seconds = 15.f; // how long someone who lost a leg takes to bleed out
    float burn_seconds = 8.f;   // burn death duration in seconds (0 = vanilla ~3-4 s, max 13 s engine cap)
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
    int weapon_preset = 1;                // 0 = Realistic, 1 = Balanced (default), 2 = Overkill
    bool realistic_weapons = false;       // legacy alias kept synced with weapon_preset == 0
    float dismember_chance = 100.f;       // global % chance for qualifying cuts (0..100)
    float damage_threshold_scale = 1.0f;  // multiplier on part damage thresholds (0.25..3.0)
    bool locational_trauma = true;        // DI2-inspired per-zone wounds, trauma accumulation, and multi-zone blasts
    bool accumulative_dismember = true;   // repeated hits to the same limb escalate from mangled to full sever
    bool partial_limb_damage = true;      // engine compound-fracture bits (15..22), Bit 1 head blasts, charred variants
    bool arterial_bleeding = true;        // bone-attached arterial wounds, directional splatters, and blood trails
    bool functional_maiming = true;       // arm disarms/aim ruin, leg crippling/knockdowns, head prop knockoff/flinch
    bool mortal_hits_only = true;         // only head and heart kill instantly; other lethal hits drop to bleed-out
    bool shot_disarms = false;
    bool near_miss_stumbles = false;
    bool armour_protection = true;
    bool kill_pulse = false;
    bool kill_audio = false;
    bool animal_dismember = true;         // animal attacks (gators, cougars, dogs) tear limbs on jaw release
    float gore_seconds = 120.f;           // seconds loose gore pieces (fingers/brain/skull/bones) remain on ground (0=vanilla)
    float bullet_impact_scale = 1.5f;     // multiplier on built-in bullet impact blood mist/spray (1.0..3.0)
    bool seamless_slowmo = true;          // smooth kill slow-mo without hijacking camera when KillCam is off
    bool keep_corpses = false;            // retain nearby ambient corpses before releasing to engine cleanup
    float corpse_seconds = 180.f;         // seconds to retain claimed ambient corpses (10..900)
    float max_corpses = 24.f;             // max simultaneously retained ambient corpses (1..32)
    bool log = false;
    int ini_changes = 0;        // when overkill.ini is edited by hand while the game runs: IniChanges order
} g_cfg;
constexpr const char* kPresetKeys[3] = {"Realistic", "Balanced", "Overkill"};
bool g_setup_done = false; // the setup guide was finished or closed once (SetupDone; kept out of presets)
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
// CDismembermentMgr limb bits (1.0.2.1 decomp verified: 0..23)
enum Limb : int {
    Head = 0,       // clean decapitation / standard headshot
    HeadBlast = 1,  // heavy / explosive head obliteration
    LHand = 3, LForearm = 4, LUpperArm = 5,
    RHand = 6, RForearm = 7, RUpperArm = 8,
    LFoot = 9, LCalf = 10, LThigh = 11,
    RFoot = 12, RCalf = 13, RThigh = 14,
    // Engine partial/compound-fracture limbs (45-60 deg MotionTree bend + mangled drawable, non-fatal)
    LUpperArmPartial = 15, LForearmPartial = 16,
    RUpperArmPartial = 17, RForearmPartial = 18,
    LThighPartial = 19, LCalfPartial = 20,
    RThighPartial = 21, RCalfPartial = 22,
    Torso = -1, // no limb: chest, pelvis, root
};
// whole-body burst: explosive head + both upper arms + both thighs
constexpr uint64_t burst_mask = (1ull << HeadBlast) | (1ull << LUpperArm) | (1ull << RUpperArm) | (1ull << LThigh) | (1ull << RThigh);
constexpr uint64_t burst_mask_clean = (1ull << Head) | (1ull << LUpperArm) | (1ull << RUpperArm) | (1ull << LThigh) | (1ull << RThigh);
constexpr uint32_t kEffectDefault = 0xE4DF46D5u; // "default"
constexpr uint32_t kEffectCharred = 0xF4276F17u; // burnt/charred override (auto-falls back to default if absent)

constexpr uint8_t ctor_sig[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xC4, 0xE2, 0x79, 0x18, 0x05};
constexpr uint8_t execute_sig[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53};
constexpr uint8_t mask_sig[] = {0xB8, 1, 0, 0, 0, 0xC4, 0xE2, 0xE9, 0xF7, 0xC0, 0xC1, 0xEA, 6, 0x48, 0x09, 0x44, 0xD1, 0x60, 0xC3};
constexpr uint8_t force_sig[] = {0x80, 0x7D, 0x6E, 0};

struct alignas(16) Request {
    uint32_t victim, attacker, other, weapon_or_proj;
    float impulse[4], spin[4];
    float hit_dir[4];       // +0x30: impact direction for 0x52-byte arterial/gore VFX records
    float hit_pos[4];       // +0x40: impact world pos for 0x52-byte gore VFX records
    uint64_t phys_handle;   // +0x50: packed physics part handle (0xFFFFFFFF00000000 when unset)
    uint32_t bone_hash;     // +0x58: bone/part hash for VFX placement fallback
    uint32_t pad5c;
    uint64_t limbs;         // +0x60
    uint32_t effect;        // +0x68: profile effect hash (0xE4DF46D5 default, 0xF4276F17 charred)
    uint8_t effects, defer, force, padding; // +0x6C..+0x6F (defer=0 runs inline; force=1 bypasses post-mortem timer)
    uint8_t tail[0x10];     // +0x70..+0x7F alignment tail
};
static_assert(sizeof(Request) == 0x80 && offsetof(Request, hit_dir) == 0x30 && offsetof(Request, hit_pos) == 0x40 &&
              offsetof(Request, bone_hash) == 0x58 && offsetof(Request, limbs) == 0x60 && offsetof(Request, force) == 0x6E);

// Verified 1.0.2.1 gore bone hashes from Object_TriggerOnceByIndexWithHashes (0x41371B0).
inline uint32_t bone_hash_for_limbs(uint64_t limbs)
{
    if (limbs & ((1ull << Head) | (1ull << HeadBlast))) return 0x34C53E77u;
    if (limbs & (1ull << LHand)) return 0xA49BBD43u;
    if (limbs & ((1ull << LForearm) | (1ull << LForearmPartial))) return 0x052EA8FAu;
    if (limbs & ((1ull << LUpperArm) | (1ull << LUpperArmPartial))) return 0x3363E579u;
    if (limbs & (1ull << RHand)) return 0xB35ABA83u;
    if (limbs & ((1ull << RForearm) | (1ull << RForearmPartial))) return 0xB409B89Du;
    if (limbs & ((1ull << RUpperArm) | (1ull << RUpperArmPartial))) return 0x0295D8F8u;
    if (limbs & (1ull << LFoot)) return 0x3EC3BB37u;
    if (limbs & ((1ull << LCalf) | (1ull << LCalfPartial))) return 0xAF6F89C0u;
    if (limbs & ((1ull << LThigh) | (1ull << LThighPartial))) return 0x3314F242u;
    if (limbs & (1ull << RFoot)) return 0xAFCE3373u;
    if (limbs & ((1ull << RCalf) | (1ull << RCalfPartial))) return 0x364E7F26u;
    return 0;
}

bool available = false;

template <size_t N>
bool matches(uintptr_t at, const uint8_t (&want)[N])
{
    uint8_t got[N]{};
    return os::safe_copy_original(got, at, N) && std::memcmp(got, want, N) == 0;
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

int submit(uint32_t victim, uint32_t attacker, uint64_t limbs, const cut_push::Push& push,
           const vise::Vec3* hit_pos = nullptr, const cut_push::Vec* hit_dir = nullptr,
           uint32_t effect_hash = kEffectDefault)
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
    r.impulse[0] = push.v.x; r.impulse[1] = push.v.y; r.impulse[2] = push.v.z; r.impulse[3] = 0.f;
    r.spin[0] = push.spin.x; r.spin[1] = push.spin.y; r.spin[2] = push.spin.z; r.spin[3] = 0.f;
    if (hit_dir && std::isfinite(hit_dir->x) && std::isfinite(hit_dir->y) && std::isfinite(hit_dir->z)) {
        const cut_push::Vec u = cut_push::unit(*hit_dir);
        if (cut_push::length(u) > 0.1f) {
            r.hit_dir[0] = u.x; r.hit_dir[1] = u.y; r.hit_dir[2] = u.z; r.hit_dir[3] = 0.f;
        }
    }
    if (hit_pos && std::isfinite(hit_pos->x) && std::isfinite(hit_pos->y) && std::isfinite(hit_pos->z) &&
        (hit_pos->x || hit_pos->y || hit_pos->z)) {
        r.hit_pos[0] = hit_pos->x; r.hit_pos[1] = hit_pos->y; r.hit_pos[2] = hit_pos->z; r.hit_pos[3] = 1.f;
    }
    r.bone_hash = bone_hash_for_limbs(limbs);
    r.limbs = limbs;
    r.effect = effect_hash ? effect_hash : kEffectDefault;
    r.effects = 1;
    r.defer = 0; // execute immediately on the script thread
    r.force = 1;
    if (!os::call_game(g_base + execute_rva, ret, manager, request)) {
        available = false;
        return -2;
    }
    return static_cast<uint8_t>(ret) ? 1 : 0;
}
} // namespace game


// ------------------------------------------------------------------ native gore switches (1.0.2.1)
// Four switches in the game's own dismemberment code (first three found by Ridz in GoreVI, fourth from Overkill 2.0):
//  - bullet chance: the call that rolls a gunshot's dismemberment probability returns a fixed chance instead;
//  - full limbs: the gunshot path stops masking the limbs it may remove (and rdx,[rcx+60h] -> mov rdx,[rcx+60h]);
//  - post-mortem: the "more than 10 s after death" refusal is skipped;
//  - block: when Dismemberment is off, skips the game's own forced-dismemberment flag as well.
namespace native_gore {
constexpr uintptr_t forced_site = 0x026D8950; // 4f 0c | f6 c1 01 | 74 0a (je) | c5
constexpr uint8_t forced_orig[8] = {0x4F, 0x0C, 0xF6, 0xC1, 0x01, 0x74, 0x0A, 0xC5};
constexpr uintptr_t no_cut_rva = 0x026D8B89;
constexpr uintptr_t chance_site = 0x026D8970; // ... c5 f8 28 d6 | e8 <rel32 -> 0x1ACEE60> | 48 8b
constexpr uint8_t chance_orig[8] = {0xD6, 0xE8, 0xEA, 0x64, 0x3F, 0xFF, 0x48, 0x8B};
constexpr uintptr_t limbs_site = 0x026D8BD8;  // 00 | 48 23 51 60 | e8 6e 5f
constexpr uint8_t limbs_orig[8] = {0x00, 0x48, 0x23, 0x51, 0x60, 0xE8, 0x6E, 0x5F};
constexpr uintptr_t death_site = 0x033AB0F8;  // 27 00 00 | 7f c7 (jg) | 48 89 f1
constexpr uint8_t death_orig[8] = {0x27, 0x00, 0x00, 0x7F, 0xC7, 0x48, 0x89, 0xF1};

struct Site { uintptr_t at = 0; uint64_t orig = 0; bool on = false; };
Site g_forced, g_chance, g_limbs, g_death;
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

void block()
{
    uint64_t v; std::memcpy(&v, chance_orig, 8);
    const int32_t rel = static_cast<int32_t>(no_cut_rva - (chance_site + 6));
    reinterpret_cast<uint8_t*>(&v)[1] = 0xE9; // call -> jmp
    std::memcpy(reinterpret_cast<uint8_t*>(&v) + 2, &rel, 4);
    const char* roll = apply(g_chance, chance_site, chance_orig, v);
    std::memcpy(&v, forced_orig, 8);
    reinterpret_cast<uint8_t*>(&v)[5] = 0xEB; // je -> jmp
    logf(VISE_LOG_INFO, "overkill: dismemberment off, game bullet cuts blocked: %s, %s",
         roll, apply(g_forced, forced_site, forced_orig, v));
}

void disable()
{
    undo(g_forced);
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

#include "kill_effects.hpp"

namespace slowmo {
// The game keeps a time scale per system (scripts, Focus and other slowdowns of its own) and runs at the slowest
// of them, written to its current time scale. SET_TIME_SCALE sets only the scripts' one, so the kill cam stacks
// with Focus (the slower wins) and the checks below read that one: Focus is not someone else taking the speed.
constexpr uintptr_t scale_rva = 0x06DD88F4;      // the scripts' time scale (float), set by SET_TIME_SCALE
constexpr uintptr_t scale_lock_rva = 0x098F8278; // SET_TIME_SCALE's lock byte (as Quicksilver clears it)
bool active = false;
bool riding = false; // another mod owns time scale; kill cam rides along without touching SET_TIME_SCALE
double fine_hold_until = 0;
double started = 0, next_allowed = 0, last_shot = -100;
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
              bool bleeding, bool head, bool recent_player_hit)
{
    const bool by_you = recent_player_hit || g_inv.call<bool>(HAS_DAMAGED_BY_ENTITY, victim, player, true, true);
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
void on_kill(const vise::NativeHandle& victim, const vise::NativeHandle& player, bool bleeding, bool head,
             bool recent_player_hit = false)
{
    if ((!g_cfg.kill_cam && !g_cfg.seamless_slowmo) || active || g_time < next_allowed || !player.valid()) return;
    float now = 0;
    if (!read_scale(now)) return;
    const bool other_slowmo = now < .99f || now > 1.01f;
    // Seamless slow-mo has no camera to ride along; Kill Cam can ride along without changing time scale.
    if (other_slowmo && !g_cfg.kill_cam) return;
    const auto a = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, victim, true);
    const auto b = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, player, true);
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    const int kind = kill_kind(victim, player, a, b, bleeding, head, recent_player_hit);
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
    if ((g_cfg.kill_audio || g_cfg.kill_pulse) && !g_inv.call<bool>(vise::natives::ANIMSCENE::_IS_CUTSCENE_PLAYING))
        kill_effects::start(head);
    active = true;
    riding = other_slowmo;
    started = g_time;
    cur_speed = g_cfg.slowmo_speed;
    cur_recover = g_cfg.slowmo_recover;
    cur_cooldown = g_cfg.slowmo_cooldown;
    frozen_for = 0;
    if (!riding) {
        fine_hold_until = g_time + 4.0;
        fine_time::set(true);
    }
    if (g_cfg.kill_cam) {
        hold = (std::max)(g_cfg.slowmo_seconds, g_cfg.cam_seconds[kind]);
        if (!riding && g_cfg.cam_adv[kind] && start_adv(victim, a, kind)) {
            set_scale(kFreezeScale);
        } else {
            if (!riding) set_scale(cur_speed);
            start_cam(victim, a, b, hold);
        }
    } else {
        // Seamless slow-mo: smooth combat slowdown without hijacking camera or player control.
        adv = false;
        hold = g_cfg.slowmo_seconds;
        set_scale(cur_speed);
    }
    if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: %s kill, %s (%.2fx)%s", kKillNames[kind],
                        g_cfg.kill_cam ? (adv ? "advanced kill cam" : riding ? "basic kill cam (riding slow-mo)" : "basic kill cam") : "seamless slow-mo",
                        riding ? now : cur_speed, cam ? "" : " without camera");
}
void end()
{
    release_cam();
    active = false;
    riding = false;
    fine_hold_until = g_time + 4.0;
    next_allowed = g_time + cur_cooldown;
}
void tick()
{
    if (kill_effects::sound_set >= 0 || kill_effects::modifier >= 0)
        kill_effects::update(!g_inv.call<bool>(vise::natives::ANIMSCENE::_IS_CUTSCENE_PLAYING) &&
                             !g_inv.call<bool>(vise::natives::CAMERA::IS_SCREEN_FADED_OUT));
    // With a writable near float, toggling is a 1-ns store with no Focus overlap; fallback keeps the 4 s hold.
    const bool need_fine = active && !riding;
    if (fine_time::rw_value) {
        fine_time::set(need_fine);
        if (!need_fine) fine_time::sync_idle();
    } else {
        fine_time::set(need_fine || g_time < fine_hold_until);
    }
    const auto player = vise::game::Player::local(g_inv).ped_handle();
    if (player.valid() && g_inv.call<bool>(vise::natives::PED::IS_PED_SHOOTING, player)) last_shot = g_time;
    if (!active) return;
    float now = 0;
    if (!riding && (!read_scale(now) || std::fabs(now - last_set) > .02f)) { end(); return; } // another mod took time scale
    move_cam();
    const double t = g_time - started - frozen_for;
    if (riding) {
        if (t >= hold) end();
    } else if (t < 0) {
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
    kill_effects::update(false);
    release_cam();
    if (active && !riding) set_scale(1.f);
    active = false;
    riding = false;
    fine_hold_until = 0;
    fine_time::set(false);
}
} // namespace slowmo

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

// Reserve room for other producers in the title's fixed 32-entry queue.
int pool_budget = 0;
inline bool reserve_pool()
{
    if (pool_budget <= 0) return false;
    --pool_budget;
    return true;
}

void spill(const vise::NativeHandle& ped, const vise::Vec3& at, bool whole, int parts)
{
    if (!g_cfg.blood_pools) return;
    if (reserve_pool()) g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOLS_FOR_PED, ped);
    // more pools, spread wider, for bigger messes
    const int pools = whole ? g_cfg.blood_amount : (std::max)(1, g_cfg.blood_amount * (1 + parts) / 4);
    const float spread = whole ? 1.4f : .8f;
    for (int i = 0; i < pools; ++i) {
        const float a = g_rng.next() * 6.2831853f, r = spread * std::sqrt(g_rng.next());
        const vise::Vec3 p{at.x + std::cos(a) * r, at.y + std::sin(a) * r, at.z};
        if (reserve_pool()) g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, p);
    }
}



constexpr uint64_t kHeadMask = (1ull << game::Head) | (1ull << game::HeadBlast); // head (decap or blast): instant death
constexpr uint64_t kLegMask = 0x3Full << 9;      // feet, calves, thighs (bits 9..14): bleed out
constexpr uint64_t kWholeLegMask = (1ull << game::LThigh) | (1ull << game::RThigh); // whole leg: never survives
constexpr uint64_t kSmallMask = (1ull << 3) | (1ull << 6) | (1ull << 9) | (1ull << 12); // hands and feet
constexpr uint64_t kPartialMask = 0xFFull << 15; // compound-fracture / mangled limb bits (15..22): non-fatal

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
constexpr uint64_t SET_PED_DIES_WHEN_INJURED = 0x3AF3ADE13DC2D490ull;   // (ped, bool)
constexpr uint64_t SET_PED_MIN_INJURY_LEVEL = 0xD4284D0DB6C62766ull;    // (ped, int 0..6)
constexpr uint64_t SET_PED_BLEEDOUT_TIME = 0xF7BC525D02CEA2CFull;       // (ped, float)
constexpr uint64_t FAKE_SET_PED_LOCO_INJURED = 0xA7167B7E74C34F7Eull;   // (ped, bool, float)
constexpr uint64_t IS_PED_DYING = 0x8056C6514B649B62ull;                // (ped) -> bool

// Maimed or badly hurt: down in the dying state, health drained to zero, screaming, blood keeps pooling/trailing.
struct Bleeder {
    vise::NativeHandle ped{};
    double start = 0, next_pool = 0, next_drop = 0, next_report = 0;
    int32_t from = 0;
    int reports = 0;
    bool survive = false; // lives on: down and writhing, never bled out
    bool hurt = false;    // survivor took another hit: held at reduced HP so follow-up shots can finish them
    double next_up = 0;   // hips_up check timer to keep amputees from hopping up
    int ups = 0;
    double next_scream = 0;
    int severity = 3;     // 1 hand/foot, 2 forearm/calf, 3 whole arm/leg, 4 multiple
    int cries = 0;
    double last_trail = -100.0;
    vise::Vec3 last_trail_pos{};
    bool has_trail_pos = false;
};

constexpr int32_t kScream = 7;
struct Cry { int32_t kind; float pain; double length; const char* name; };
constexpr double kSurvivorCries = 20.0;
constexpr Cry kYelp{kScream, 0.f, .83, "yelp"}, kFullScream{kScream, 10.f, 3.87, "scream"};
const Cry& cry_for(int severity, int nth) { return severity >= 3 || nth % (severity + 2) != severity + 1 ? kFullScream : kYelp; }
int severity_of(uint64_t limbs)
{
    int sum = 0;
    for (int hand_or_foot : {3, 6, 9, 12}) {
        const uint64_t m = (limbs >> hand_or_foot) & 7ull;
        sum += (m & 4) ? 3 : (m & 2) ? 2 : (m & 1) ? 1 : 0;
    }
    return (std::max)(1, (std::min)(sum, 4));
}
void scream(Bleeder& b)
{
    if (g_time < b.next_scream) return;
    const Cry& cry = cry_for(b.severity, b.cries++);
    if (g_cfg.log && b.cries <= 1) logf(VISE_LOG_INFO, "overkill: ped %s (severity %d)", cry.name, b.severity);
    b.next_scream = g_time + cry.length + .25 + .75 * g_rng.next();
    g_inv.invoke_void(vise::natives::AUDIO::PLAY_PAIN, b.ped, cry.kind, cry.pain, false);
}
float hips_up(const vise::NativeHandle& ped)
{
    using namespace vise::natives;
    if (g_inv.call<bool>(PED::IS_PED_RAGDOLL, ped) || g_inv.call<bool>(PED::IS_PED_IN_ANY_VEHICLE, ped, false) ||
        g_inv.call<bool>(ENTITY::IS_ENTITY_IN_WATER, ped))
        return -1.f;
    vise::Vec3 hips{};
    const float height = g_inv.call<float>(ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, ped);
    if (!(height < 1.6f) || !bone_position(ped, joaat32("SKEL_Pelvis"), hips)) return -1.f;
    return hips.z - (g_inv.call<vise::Vec3>(ENTITY::GET_ENTITY_COORDS, ped, true).z - height);
}
constexpr float kHipsUp = .55f;
void keep_them_down(Bleeder& b)
{
    if (g_time < b.next_up) return;
    b.next_up = g_time + .15;
    const float up = hips_up(b.ped);
    if (!(up > kHipsUp)) return;
    const bool fell = drop_limp(b.ped, 6000);
    b.next_up = g_time + .5;
    if (g_cfg.log && b.ups++ < 3)
        logf(VISE_LOG_INFO, "overkill: maimed ped tried to stand after %.1fs (hips %.2f m): %s",
             g_time - b.start, up, fell ? "dropped again" : "refused");
}
std::vector<Bleeder> g_bleeders;

// A real hit on a survivor counts so follow-up shots can finish them off.
void wounded(const vise::NativeHandle& ped, int32_t health)
{
    for (auto& b : g_bleeders)
        if (b.survive && b.ped.lo == ped.lo && b.ped.hi == ped.hi) {
            b.from = (std::max)(health, int32_t(1));
            b.hurt = true;
        }
}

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
    g_inv.invoke_void(SET_PED_BLEEDOUT_TIME, ped, survive ? 3600.f : g_cfg.bleed_seconds);
    g_inv.invoke_void(FAKE_SET_PED_LOCO_INJURED, ped, true, 1.0f);
}

void release_burn_for_ped(const vise::NativeHandle& ped);

void start_bleeding(const vise::NativeHandle& ped, const char* why, bool survive = false, int severity = 3)
{
    release_burn_for_ped(ped);
    for (auto& b : g_bleeders)
        if (b.ped.lo == ped.lo && b.ped.hi == ped.hi) {
            if (b.severity < 4) b.cries = 0;
            b.severity = (std::min)(b.severity + severity, 4);
            if (b.survive && !survive) {
                b.survive = false;
                b.start = g_time;
                b.from = (std::max)(g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, ped), int32_t(2));
                if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: %s on top, now bleeding out over %.0fs", why, g_cfg.bleed_seconds);
            }
            if (g_cfg.dying) enter_dying(ped, b.survive);
            else drop_limp(ped, 8000);
            b.next_drop = g_time + .05;
            return;
        }
    const int32_t hp = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, ped);
    if (g_cfg.dying) enter_dying(ped, survive);
    else drop_limp(ped, 8000);
    if (g_bleeders.size() >= 32) {
        size_t oldest = g_bleeders.size();
        for (size_t i = 0; i < g_bleeders.size(); ++i)
            if (g_bleeders[i].survive && (oldest == g_bleeders.size() || g_bleeders[i].start < g_bleeders[oldest].start)) oldest = i;
        if (oldest == g_bleeders.size()) { if (!survive) kill_now(ped); return; }
        g_bleeders[oldest] = g_bleeders.back();
        g_bleeders.pop_back();
    }
    Bleeder b{ped, g_time, g_time + 1.5, g_time + .05, g_time + 1.0, (std::max)(hp, int32_t(2)), 0};
    b.survive = survive;
    b.severity = severity;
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
        // Dying is the living injured state we requested: stop only on removal or zero health.
        bool done = !exists || g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped) <= 0;
        if (done && exists && b.survive && g_cfg.log)
            logf(VISE_LOG_INFO, "overkill: a survivor died after %.1fs (health %d)", g_time - b.start,
                 g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped));
        if (!done && b.survive) {
            const int32_t keep = b.hurt ? b.from : (std::max)(b.from, int32_t(60));
            if (g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped) < keep)
                g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, b.ped, keep, vise::NativeHandle{}, false, false);
        }
        if (!done && (!b.survive || g_time - b.start < kSurvivorCries)) scream(b);
        if (!done) {
            const double t = b.survive ? 0.0 : (g_time - b.start) / g_cfg.bleed_seconds;
            if (t >= 1.0) {
                kill_now(b.ped);
                if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: bled out");
                done = true;
            } else {
                if (g_cfg.dying) {
                    if (g_time >= b.next_drop) { enter_dying(b.ped, b.survive); b.next_drop = g_time + 1.0; }
                    keep_them_down(b);
                    if (g_cfg.log && b.reports < 4 && g_time >= b.next_report) {
                        ++b.reports;
                        b.next_report = g_time + 2.0;
                        logf(VISE_LOG_INFO, "overkill: dying ped after %.1fs: dying=%d ragdoll=%d health=%d",
                             g_time - b.start, g_inv.call<bool>(IS_PED_DYING, b.ped) ? 1 : 0,
                             g_inv.call<bool>(vise::natives::PED::IS_PED_RAGDOLL, b.ped) ? 1 : 0,
                             g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, b.ped));
                    }
                } else if (g_time >= b.next_drop && !g_inv.call<bool>(vise::natives::PED::IS_PED_RAGDOLL, b.ped)) {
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
                    if (reserve_pool()) g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, p);
                }
                // Engine-native blood drag trail as crawling/writhing peds move across the ground.
                if (g_cfg.blood_pools && g_cfg.arterial_bleeding && g_time - b.last_trail >= 0.4) {
                    const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, b.ped, true);
                    const float h = g_inv.call<float>(vise::natives::ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, b.ped);
                    if (std::isfinite(h) && h < 1.2f) {
                        const vise::Vec3 floor{at.x, at.y, at.z - (h > 0.f ? h : 0.f) + 0.02f};
                        if (b.has_trail_pos) {
                            const float dx = floor.x - b.last_trail_pos.x, dy = floor.y - b.last_trail_pos.y;
                            const float d2 = dx * dx + dy * dy;
                            if (d2 >= 0.08f * 0.08f && d2 <= 2.2f * 2.2f) {
                                g_inv.invoke_void(vise::natives::GRAPHICS::_START_BLOOD_DECALS, 0.30f);
                                g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_TRAIL_DECAL_INFO, b.last_trail_pos, 0.85f);
                                g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_TRAIL_DECAL_INFO, floor, 0.85f);
                                g_inv.invoke_void(vise::natives::GRAPHICS::END_PETROL_TRAIL_DECALS);
                                b.last_trail_pos = floor;
                            } else if (d2 > 2.2f * 2.2f) {
                                b.last_trail_pos = floor;
                            }
                        } else {
                            b.last_trail_pos = floor;
                            b.has_trail_pos = true;
                        }
                        b.last_trail = g_time;
                    }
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
    const uint64_t severed = limbs & ~kPartialMask;
    int parts = 0;
    for (uint64_t m = severed; m; m &= m - 1) ++parts;
    // Without a head or on a whole-body burst, always kill cleanly and silence any lingering scream.
    const bool kill = alive && g_cfg.fatal_cuts && (whole || (severed & kHeadMask));
    if (kill) {
        for (auto& b : g_bleeders) if (b.ped.lo == ped.lo && b.ped.hi == ped.hi) b.next_scream = 1e18;
        g_inv.invoke_void(vise::natives::AUDIO::STOP_CURRENT_PLAYING_AMBIENT_SPEECH, ped, int32_t(0));
    }
    if (alive && g_cfg.fatal_cuts && !kill && severed) {
        const bool hand_foot = (severed & ~kSmallMask) == 0;
        const bool lives = !(severed & kWholeLegMask) &&
                           g_rng.next() * 100.f < (hand_foot ? g_cfg.survive_small : g_cfg.survive_large);
        const char* why = hand_foot ? ((severed & kLegMask) ? "lost a foot" : "lost a hand")
                                    : ((severed & kLegMask) ? "lost a leg" : "lost an arm");
        start_bleeding(ped, why, lives, severity_of(severed));
    }
    if (severed) {
        if (g_falls.size() < 64) g_falls.push_back({ped, g_time, whole, parts, false, kill});
        else if (kill) kill_now(ped);
    }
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
            if (g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, f.ped) > 0) {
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
    float chance = 1.f;                             // 0..1 chance a qualifying cut takes the part off (composes with DismemberChance)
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
             TBlade, TBlunt, TExplosion, TVehicle, TAnimal, TOther, kTypes };
constexpr const char* kTypeKeys[kTypes] = {"Pistols", "Revolvers", "CompactSMGs", "SMGs", "Shotguns", "Rifles",
                                           "Repeaters", "SniperRifles", "MachineGuns", "Launchers", "Thrown",
                                           "Blades", "Blunt", "Explosions", "Vehicles", "Animals", "Other"};
constexpr const char* kTypeNames[kTypes] = {"Pistols", "Revolvers", "Compact SMGs", "SMGs", "Shotguns", "Rifles",
                                            "Repeaters", "Sniper rifles", "Machine guns", "Launchers", "Thrown",
                                            "Blades", "Blunt weapons", "Explosions (any source)", "Vehicles",
                                            "Animals", "Fists and other"};
// The game's weapon group hashes (GET_WEAPONTYPE_GROUP).
constexpr uint32_t kGroupMg = 0x451B04BC, kGroupPistol = 0x18D5FA97, kGroupRepeater = 0xDC8FB3E9,
                   kGroupRevolver = 0xBE5B8969, kGroupRifle = 0x39D5C192, kGroupShotgun = 0x33431399,
                   kGroupSmg = 0xC6E9A5C5, kGroupSniper = 0xB7BBD827, kGroupMelee = 0xD49321D4,
                   kGroupThrown = 0x5C4C5883, kGroupHeavy = 0xA27A4F9F, kGroupLauncher = 0x992827F7;

// How hard a weapon hits; each class has Realistic, Balanced (default), and Overkill presets.
enum PClass { PcNone, PcSmall, PcPistol, PcMagnum, PcIntermediate, PcFull, PcFifty, PcBuck, PcSawn, PcLongBuck,
              PcExplosive, PcHeavyBlade, PcKnife, PcHeavyBlunt, PcVehicle, PcAnimal };
enum Style { Realistic, Balanced, Overkill };

struct WeaponDef { uint32_t hash; const char* name; WType type; PClass cls; };
// Title 1.0.2.1 weapons (hashes as the title gives them) and the closest real-world equivalent's power.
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
// shot. Default weapon tuning follows these, and a hit on a corpse counts as this share of a person's 150 health.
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
                                       PcVehicle, PcAnimal, PcNone};

struct Level { float need[kTuneParts]; float chance; };
inline Level style_level(PClass c, Style s, int type)
{
    constexpr float N = kNever;
    constexpr Level none = {{N, N, N, N, N, N, N, .5f}, 1.f};
    // Balanced restores the 1.1.7 firearm thresholds. The per-hit roll still
    // distinguishes weapons, and range falloff stays specific to each class.
    auto balanced = [](float chance) { return Level{{.45f, .12f, .2f, .35f, .12f, .2f, .35f, .4f}, chance}; };
    auto overkill = [](float chance) { return Level{{.3f, .1f, .15f, .25f, .1f, .15f, .25f, .35f}, chance}; };
    auto pick = [&](const Level& realistic, const Level& balanced, const Level& overkill) {
        return s == Realistic ? realistic : s == Balanced ? balanced : overkill;
    };
    // Compact and full-size SMGs use handgun calibres. Keep their own
    // probabilities even for a listed weapon with a small-calibre override.
    if (type == TCompactSmg || type == TSmg)
        return pick({{N, .35f, .6f, N, .35f, .6f, N, .5f}, .10f}, balanced(.45f), overkill(.75f));
    if (type == TRifle && c == PcSmall)
        return pick({{N, .35f, .6f, N, .35f, .6f, N, .5f}, .25f}, balanced(.65f), overkill(.90f));
    switch (c) {
    case PcSmall: case PcPistol: case PcMagnum:
        return pick({{N, .4f, .7f, N, .4f, .7f, N, .5f}, .05f}, balanced(.30f), overkill(.65f));
    case PcIntermediate:
        return pick({{.9f, .3f, .5f, .8f, .3f, .5f, .8f, .45f}, .25f}, balanced(.65f), overkill(.90f));
    case PcFull:
        return pick({{.7f, .2f, .35f, .55f, .2f, .35f, .6f, .4f}, .80f}, balanced(.95f), overkill(1.f));
    case PcFifty:
        return pick({{.4f, .15f, .25f, .4f, .15f, .25f, .45f, .35f}, .80f},
                    {{.4f, .12f, .2f, .35f, .12f, .2f, .35f, .35f}, .95f},
                    {{.15f, .1f, .1f, .2f, .1f, .1f, .2f, .3f}, 1.f});
    case PcBuck: case PcLongBuck: case PcSawn:
        return pick({{.6f, .25f, .4f, .6f, .25f, .4f, .6f, .4f}, .75f}, balanced(.95f), overkill(1.f));
    case PcExplosive:
        return pick({{.5f, .25f, .3f, .5f, .25f, .3f, .5f, .35f}, .90f},
                    {{.3f, .15f, .2f, .35f, .15f, .2f, .35f, .3f}, 1.f},
                    {{.1f, .1f, .1f, .1f, .1f, .1f, .1f, .25f}, 1.f});
    case PcHeavyBlade: return pick({{N, .4f, .6f, N, N, N, N, .5f}, .3f}, {{.9f, .3f, .5f, .85f, .4f, .65f, N, .5f}, .5f}, {{.8f, .2f, .35f, .7f, .3f, .5f, N, .5f}, .9f});
    case PcKnife: return pick(none, {{N, .5f, N, N, N, N, N, .5f}, .35f}, {{N, .45f, .65f, N, N, N, N, .5f}, .6f});
    case PcHeavyBlunt: return pick(none, {{.9f, N, N, N, N, N, N, .5f}, .3f}, {{.7f, .35f, .5f, N, .35f, .5f, N, .5f}, .7f});
    case PcVehicle: return pick({{.95f, .7f, .7f, .85f, .7f, .7f, .85f, .6f}, .3f}, {{.9f, .5f, .55f, .7f, .5f, .55f, .7f, .5f}, .5f}, {{.5f, .35f, .35f, .45f, .35f, .35f, .45f, .4f}, .8f});
    case PcAnimal: return {{.6f, .25f, .25f, .45f, .25f, .25f, .45f, .35f}, 1.f};
    default: return none;
    }
}

// Frozen 1.2.3 firearm and blast rows, only for recognizing automatically saved presets.
inline Level legacy_level(PClass c, Style s, int type)
{
    constexpr float N = kNever;
    constexpr Level none = {{N, N, N, N, N, N, N, .5f}, 1.f};
    auto gun = [](float chance) { return Level{{.45f, .12f, .2f, .35f, .12f, .2f, .35f, .4f}, chance}; };
    auto pick = [&](const Level& realistic, const Level& balanced, const Level& overkill) {
        return s == Realistic ? realistic : s == Balanced ? balanced : overkill;
    };
    switch (c) {
    case PcSmall: return pick(none, {{N, .35f, N, N, .35f, N, N, .5f}, .15f}, gun(.5f));
    case PcPistol: return pick(none, {{N, .3f, .55f, N, .3f, .6f, N, .5f}, .2f}, gun(.6f));
    case PcMagnum: return pick({{N, .6f, N, N, N, N, N, .5f}, .1f}, {{.9f, .25f, .4f, .65f, .25f, .45f, .65f, .45f}, .35f}, gun(.8f));
    case PcIntermediate:
        return pick({{N, .5f, N, N, .6f, N, N, .45f}, .1f}, {{.9f, .2f, .35f, .65f, .2f, .4f, .65f, .4f}, .25f}, gun(.6f));
    case PcFull: return pick({{.9f, .4f, .7f, N, .4f, .8f, N, .4f}, .25f}, {{.7f, .2f, .3f, .55f, .2f, .35f, .6f, .4f}, .4f}, gun(.8f));
    case PcFifty: return pick({{.4f, .15f, .25f, .4f, .15f, .25f, .45f, .35f}, .7f}, {{.4f, .15f, .2f, .35f, .15f, .2f, .4f, .35f}, .85f}, {{.15f, .1f, .1f, .2f, .1f, .1f, .2f, .3f}, .95f});
    case PcBuck: case PcLongBuck: return pick({{.7f, .3f, .5f, N, .3f, .6f, N, .4f}, .35f}, {{.65f, .25f, .35f, .6f, .25f, .4f, .65f, .4f}, .6f}, gun(.85f));
    case PcSawn: return pick({{.7f, .3f, .5f, N, .3f, .6f, N, .4f}, .4f}, {{.65f, .25f, .35f, .6f, .25f, .4f, .65f, .4f}, .7f}, gun(.9f));
    case PcExplosive:
        return pick({{.5f, .25f, .3f, .5f, .25f, .3f, .5f, .35f}, .8f}, {{.3f, .15f, .2f, .4f, .15f, .2f, .4f, .3f}, .9f}, {{.1f, .1f, .1f, .1f, .1f, .1f, .1f, .25f}, 1.f});
    default: return style_level(c, s, type);
    }
}

Tune class_tune(PClass c, Style s, int type = TOther, bool legacy = false)
{
    const Level l = legacy ? legacy_level(c, s, type) : style_level(c, s, type);
    Tune t;
    t.own = true;
    t.chance = l.chance;
    t.cut = false;
    for (int i = 0; i < kTuneParts; ++i) {
        t.need[i] = l.need[i];
        t.cut |= i != TpTorso && l.need[i] < kNever;
    }
    auto fall = [&](float a, float b, float m) { t.fall_from = a; t.fall_to = b; t.fall_min = m; };
    const bool real = s == Realistic;
    switch (c) {
    case PcSmall: case PcPistol: real ? fall(15, 60, .5f) : fall(20, 80, .7f); break;
    case PcMagnum: real ? fall(20, 75, .55f) : fall(25, 100, .75f); break;
    case PcIntermediate: real ? fall(50, 300, .7f) : fall(75, 400, .85f); break;
    case PcFull: real ? fall(75, 400, .75f) : fall(100, 500, .85f); break;
    case PcFifty: if (real) fall(200, 1000, .9f); break;
    case PcBuck: real ? fall(3, 12, 0) : fall(5, 15, 0); break;
    case PcSawn: real ? fall(2, 8, 0) : fall(3, 10, 0); break;
    case PcLongBuck: real ? fall(5, 18, 0) : fall(7, 20, 0); break;
    default: break;
    }
    return t;
}

struct Throw { float speed, lift; };
inline Throw cause_throw(int type, int weapon)
{
    switch (weapon >= 0 ? kWeapons[weapon].cls : kTypeClass[type]) {
    case PcSmall: return {1.2f, .15f};
    case PcPistol: return {1.8f, .15f};
    case PcMagnum: return {2.8f, .15f};
    case PcIntermediate: return {2.6f, .15f};
    case PcFull: return {3.4f, .15f};
    case PcFifty: return {5.f, .2f};
    case PcBuck: case PcSawn: case PcLongBuck: return {4.f, .2f};
    case PcExplosive: return {9.f, .4f};
    case PcHeavyBlade: return {.6f, 0.f};
    case PcKnife: return {.3f, 0.f};
    case PcHeavyBlunt: return {3.f, .2f};
    case PcVehicle: return {6.f, .35f};
    case PcAnimal: return {1.f, .1f};
    default: return {.8f, .1f};
    }
}

struct Tuning {
    int mode = ModeWeapon;
    Tune simple{};
    Tune types[kTypes]{};
    Tune weapons[kWeaponCount]{};
} g_tune;

void apply_style(Style style)
{
    for (int t = 0; t < kTypes; ++t) g_tune.types[t] = class_tune(kTypeClass[t], style, t);
    for (int w = 0; w < kWeaponCount; ++w) {
        g_tune.weapons[w] = class_tune(kWeapons[w].cls, style, kWeapons[w].type);
        g_tune.weapons[w].own = kWeapons[w].cls != kTypeClass[kWeapons[w].type];
    }
    g_tune.mode = ModeWeapon;
}

// The weapon's type as the game groups it (cached per hash once valid); TOther for anything it does not group.
std::unordered_map<uint32_t, int> g_type_of;
int weapon_type(uint32_t hash)
{
    if (!hash) return TOther;
    if (auto it = g_type_of.find(hash); it != g_type_of.end()) return it->second;
    for (const auto& w : kWeapons) if (w.hash == hash) return g_type_of[hash] = w.type;
    int t = TOther;
    if (!g_inv.call<bool>(vise::natives::WEAPON::IS_WEAPON_VALID, hash)) return t; // do not cache unloaded weapon hashes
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
    g_type_of[hash] = t;
    return t;
}
int weapon_index(uint32_t hash)
{
    for (int i = 0; i < kWeaponCount; ++i) if (kWeapons[i].hash == hash) return i;
    return -1;
}
int listed_type(int w) { return g_type_of.count(kWeapons[w].hash) ? g_type_of[kWeapons[w].hash] : kWeapons[w].type; }

const Tune& animal_tune()
{
    static Tune t = class_tune(PcAnimal, Balanced);
    t.cut = g_cfg.animal_dismember && g_cfg.dismemberment && g_cfg.enabled;
    return t;
}

const Tune& effective(int type, int w)
{
    if (type == TAnimal) return animal_tune();
    if (g_tune.mode == ModeSimple) return g_tune.simple;
    if (g_tune.mode == ModeWeapon && w >= 0 && g_tune.weapons[w].own) return g_tune.weapons[w];
    if (type >= 0 && type < kTypes && g_tune.types[type].own) return g_tune.types[type];
    return g_tune.simple;
}
const Tune& inherited(int type, int w)
{
    if (w >= 0 && type >= 0 && g_tune.types[type].own) return g_tune.types[type];
    return g_tune.simple;
}

// ini text of a tune: "inherit", or "cut head=0.30 ... torso=0.50 falloff=15-60:0.50 chance=1.00"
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
    std::snprintf(b, sizeof b, " chance=%.2f", t.chance);
    return s + b;
}
// Reads what tune_text wrote; silently accepts legacy drop= from 1.1.x overkill.ini.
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
        if (os::same_text(k.c_str(), "chance")) t.chance = num(v, 0.f, 1.f, t.chance);
        else if (os::same_text(k.c_str(), "drop")) continue; // legacy 1.1.x key ignored cleanly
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

#include "trauma_core.hpp"

// ------------------------------------------------------------------ detection

constexpr int kHolds = 16;
struct Hold { float last = -1, slip = 0, dist = 0; vise::Vec3 off{}; int n = 0; };
struct Grip {
    vise::NativeHandle by{};
    double until = 0, sampled = 0, grabbed = 0, seen = 0, since = 0, moved = 0, loose = 0, pulled = 0, part_pulled = 0;
    double phase_at = 0, phase_pulled = 0, owed_at = 0, bitten_at = 0;
    const BonePart* part = nullptr;
    const BonePart* shaken = nullptr;
    const BonePart* owed = nullptr;
    const BonePart* bitten = nullptr;
    float dist = 0;
    vise::Vec3 jaws{}, at{}, way{};
    int swings = 0, trace = 0, traced = 0;
    bool shook = false, acting = false, slipped = false, owed_guess = false, owed_hurt = false;
    Hold holds[kHolds]{};
};

inline bool is_firearm_type(int t);
#include "shot_reactions.hpp"

struct Tracked {
    reactions::Tuning tuning{};
    uint32_t id = 0;        // pool id incl. generation; 0 = slot unused
    vise::NativeHandle handle{};
    int32_t health = 0;
    int32_t max_health = 0;
    bool skip = false;      // player or non-human
    bool animal = false;    // non-human ped (alligator, cougar, dog, ...)
    uint64_t cut = 0;       // limbs already severed (bits 0, 1, 3..14)
    uint64_t mangled = 0;   // partial/compound-fracture limbs already applied (bits 15..22)
    double hold_until = 0;  // cut through the gore API (a bite): the scan leaves it alone until then
    double seen_at = 0;     // when the scan first saw it (just spawned: health still being set up)
    double dead_at = 0;     // when it died (0: alive)
    double by_player = -100; // last time the player hit them (survives CLEAR_ENTITY_LAST_DAMAGE_ENTITY for killcam/slow-mo)
    bool corpse_ready = false; // damage from before the death has been cleared: later hits are hits on the corpse
    double last_veh_at = -100;   // rolling window for vehicle crush accumulation
    double last_veh_cut_at = -100; // cooldown between vehicle crush cuts on the same ped/corpse
    double next_strike = 0;      // cooldown between bumper strike cuts
    double next_blast = 0;       // cooldown between multi-limb blast cuts
    double next_maul = 0;        // cooldown between animal maul cuts
    double bitten = -100;
    double called_off = -100;
    float maul_share = 0.f;
    bool left_alone = false;
    float veh_dmg = 0.f;
    struct Burn {
        bool active = false;
        bool finished = false;
        double start = 0.0;
        double next_reignite = 0.0;
        int32_t orig_max = 0;
        int32_t real_hp = 0;
    } burn{};
    Grip grip{};
    trauma::PedTrauma tr{};
};
std::vector<Tracked> g_peds;

void restore_reactions()
{
    for (auto& t : g_peds) {
        if (!t.tuning.active()) continue;
        if (t.handle.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, t.handle))
            t.tuning.restore(t.handle);
        else t.tuning = {};
    }
}
int g_bursts = 0;
uint32_t g_player_id = game::invalid_ped; // attacker credited for bursts
double g_settle_until = 0;                // health changes are not damage until then (loading, reload after death)

constexpr int32_t kBurnBuffer = 500;
constexpr float kBurnMaxSeconds = 13.f; // 1.0.2.1 fire task enforces a hard 13.00 s kill timer

void release_burn(Tracked& t, const vise::NativeHandle& h, bool restore_hp = true)
{
    if (!t.burn.active) return;
    t.burn.active = false;
    if (!h.valid() || !g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, h)) return;
    const int32_t orig_max = (std::max)(t.burn.orig_max, int32_t(1));
    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_MAX_HEALTH, h, orig_max);
    if (restore_hp) {
        const int32_t cur = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, h);
        if (cur > 0) {
            const int32_t restored = std::clamp(t.burn.real_hp, int32_t(1), orig_max);
            g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, h, restored, vise::NativeHandle{}, false, false);
            t.health = restored;
        }
    }
}

void release_burn_for_ped(const vise::NativeHandle& ped)
{
    if (!ped.valid()) return;
    for (auto& t : g_peds) {
        if (t.burn.active && t.handle.lo == ped.lo && t.handle.hi == ped.hi) {
            release_burn(t, ped, true);
            t.burn.finished = true;
            return;
        }
    }
}

void release_burn_all()
{
    for (auto& t : g_peds) {
        if (t.burn.active) {
            release_burn(t, t.handle, true);
            t.burn.finished = false;
        }
    }
}

enum class BurnStep { Normal, JustIgnited, Killed };

BurnStep burn_tick_ped(Tracked& t, const vise::NativeHandle& h, int32_t now, int32_t drop, bool settling, bool is_spared_now)
{
    if (now <= 0) {
        if (t.burn.active) {
            t.burn.active = false;
            t.burn.finished = true;
        }
        return BurnStep::Normal;
    }
    const float target_secs = std::clamp(g_cfg.burn_seconds, 0.f, kBurnMaxSeconds);
    if (t.burn.active) {
        if (target_secs <= 0.f || is_spared_now || is_bleeding(h)) {
            release_burn(t, h, true);
            t.burn.finished = target_secs > 0.f;
            return BurnStep::Normal;
        }
        if (g_inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_IN_WATER, h)) {
            release_burn(t, h, true);
            t.burn.finished = false;
            return BurnStep::Normal;
        }
        const double elapsed = g_time - t.burn.start;
        if (elapsed >= double(target_secs)) {
            release_burn(t, h, false);
            t.burn.finished = true;
            if (g_cfg.partial_limb_damage)
                g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_RENDER_SCORCHED, h, true);
            kill_now(h);
            if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: burn duration elapsed (%.1fs) -> killed", elapsed);
            return BurnStep::Killed;
        }
        t.tr.scorched = true;
        const bool on_fire = g_inv.call<bool>(vise::natives::FIRE::IS_ENTITY_ON_FIRE, h);
        if (!on_fire && g_time >= t.burn.next_reignite) {
            g_inv.invoke_void(vise::natives::FIRE::START_ENTITY_FIRE, h, 0.f, int32_t(0), int32_t(0));
            t.burn.next_reignite = g_time + 0.5;
        }
        const int32_t target_hp = (std::max)(t.burn.real_hp, int32_t(1)) + kBurnBuffer;
        const int32_t fire_tick_cap = (std::max)(int32_t(12), int32_t(70.0 * g_last_dt));
        if ((drop < fire_tick_cap && now < target_hp - 50) || now < kBurnBuffer / 2) {
            g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, h, target_hp, vise::NativeHandle{}, false, false);
            t.health = target_hp;
        }
        return BurnStep::Normal;
    }
    if (target_secs <= 0.f || t.burn.finished || settling || g_time - t.seen_at < 3.0 || is_spared_now || is_bleeding(h))
        return BurnStep::Normal;
    const bool on_fire = g_inv.call<bool>(vise::natives::FIRE::IS_ENTITY_ON_FIRE, h);
    const bool fire_dmg = !on_fire && drop > 0 &&
                          g_inv.call<bool>(vise::natives::FIRE::_IS_ENTITY_BEING_DAMAGED_BY_FIRE, h);
    if (!on_fire && !fire_dmg) return BurnStep::Normal;
    if (g_inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_IN_WATER, h)) return BurnStep::Normal;
    const int32_t orig_max = (std::max)(t.max_health > 0 ? t.max_health : int32_t(100), now);
    if (orig_max > 100000) return BurnStep::Normal;
    t.max_health = orig_max;
    t.burn.active = true;
    t.burn.start = g_time;
    t.burn.next_reignite = g_time + 0.5;
    t.burn.orig_max = orig_max;
    t.burn.real_hp = (std::max)(now, int32_t(1));
    const int32_t buf_max = orig_max + kBurnBuffer;
    const int32_t buf_hp = t.burn.real_hp + kBurnBuffer;
    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_MAX_HEALTH, h, buf_max);
    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_HEALTH, h, buf_hp, vise::NativeHandle{}, false, false);
    t.health = buf_hp;
    t.tr.scorched = true;
    if (g_cfg.log)
        logf(VISE_LOG_INFO, "overkill: burn duration started (%.1fs, hp=%d/%d, buffered=%d)",
             target_secs, t.burn.real_hp, orig_max, buf_hp);
    return BurnStep::JustIgnited;
}

// Story characters: the game's persistent characters (its named cast), and living undamageable peds.
// (Dead peds are often marked undamageable by the engine; do not block post-mortem cuts on them.)
bool is_story(const vise::NativeHandle& h, bool alive = true)
{
    if (alive && !g_inv.call<bool>(vise::natives::ENTITY::GET_ENTITY_CAN_BE_DAMAGED, h)) return true;
    return g_inv.call<vise::NativeHandle>(vise::natives::PERSCHAR::_GET_PERSCHAR_INDEX_FROM_PED_INDEX, h).valid();
}
// Left alone like the player: your partner and your group (SpareCompanions), story characters (SpareStoryCharacters).
bool spared(const vise::NativeHandle& h, vise::NativeHandle partner = {}, vise::NativeHandle group = {}, bool alive = true)
{
    if (g_cfg.spare_story && is_story(h, alive)) return true;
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

// What hurt a ped: the weapon's type and listed weapon (or vehicle, explosion, animal), and how far away it was.
struct Source {
    int type = TOther;
    int weapon = -1;
    uint32_t hash = 0;
    float dist = 0;
    vise::NativeHandle by{};
    bool is_melee = false;
    bool by_player = false;
    bool unarmed = false;
};
constexpr uint32_t kUnarmed = 0x5595784Fu;
std::unordered_map<uint32_t, float> g_share;
constexpr float kTypeShare[kTypes] = {.35f, .65f, .3f, .35f, 1.f, .5f, .6f, 1.f, .5f, 1.f, 1.f, .5f, .4f, 1.f, .6f, .5f, .2f};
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
constexpr float kSmallestHit = .05f;
Source hit_source(const vise::NativeHandle& ped, const vise::NativeHandle& player, const vise::Vec3& at, bool blast, bool by_vehicle, bool dead)
{
    Source s;
    const auto who = g_inv.call<vise::NativeHandle>(vise::natives::ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER, ped);
    bool who_ped = false, who_vehicle = false, who_animal = false, who_melee = false;
    if (who.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, who)) {
        s.by = who;
        who_ped = g_inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, who);
        who_vehicle = g_inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, who);
        who_animal = who_ped && !g_inv.call<bool>(vise::natives::PED::IS_PED_HUMAN, who);
        if (who_ped && player.valid() && who.lo == player.lo && who.hi == player.hi) s.by_player = true;
        if (who_vehicle && player.valid()) {
            const auto car = g_inv.call<vise::NativeHandle>(vise::natives::PED::GET_VEHICLE_PED_IS_USING, player, false);
            if (car.valid() && car.lo == who.lo && car.hi == who.hi) s.by_player = true;
        }
        if (who_ped && !who_animal) {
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
    if (dead) s.hash = g_inv.call<uint32_t>(vise::natives::PED::GET_PED_CAUSE_OF_DEATH, ped);
    if ((!s.hash || weapon_type(s.hash) == TOther) && who_ped && !who_animal)
        if (auto w = vise::game::Weapon(g_inv).current_weapon(who)) s.hash = *w;
    s.type = weapon_type(s.hash);
    s.weapon = weapon_index(s.hash);
    if ((who_vehicle || (by_vehicle && s.type == TOther)) && !blast) { s.type = TVehicle; s.weapon = -1; }
    else if (who_ped && !who_animal && !blast && s.type == TOther && g_inv.call<bool>(vise::natives::PED::IS_PED_IN_ANY_VEHICLE, who, false)) {
        s.type = TVehicle; s.weapon = -1; s.hash = 0;
    }
    else if (who_animal && !blast) { s.type = TAnimal; s.weapon = -1; s.hash = 0; }
    else if (blast && s.type != TLauncher && s.type != TThrown) { s.type = TExplosion; s.weapon = -1; }
    else if (who_melee && is_firearm_type(s.type) && s.dist < 3.5f &&
             (!s.by_player || g_time - slowmo::last_shot > .15)) {
        s.type = TBlunt;
        s.weapon = -1;
        s.is_melee = true;
    } else if (s.type == TBlunt) {
        s.is_melee = s.dist < 3.5f && (who_melee || !g_inv.call<bool>(vise::natives::FIRE::IS_ENTITY_ON_FIRE, ped));
    } else if (s.type == TBlade || (s.type == TOther && who_melee)) {
        s.is_melee = true;
    }
    s.unarmed = who_ped && !who_animal && s.type == TOther && (s.hash == 0 || s.hash == kUnarmed);
    return s;
}

// Used on the script thread when no damage-request sample is available.
bool rubber_in_use(const Source& src)
{
    using namespace vise::natives;
    if (!src.by.valid() || !src.hash || !is_firearm_type(src.type) || src.is_melee ||
        !g_inv.call<bool>(ENTITY::IS_ENTITY_A_PED, src.by)) return false;
    if (vise::game::Weapon(g_inv).current_weapon(src.by) == src.hash) {
        const auto object = g_inv.call<vise::NativeHandle>(WEAPON::GET_CURRENT_PED_WEAPON_ENTITY_INDEX, src.by, 0);
        if (object.valid()) {
            const auto ammo = g_inv.call<uint32_t>(WEAPON::_GET_CURRENT_AMMO_TYPE_OF_PED_WEAPON_OBJECT, src.by, object);
            if (ammo) return mortal::rubber(ammo);
        }
    }
    return mortal::rubber(g_inv.call<uint32_t>(WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON, src.by, src.hash));
}

inline int limb_group(int limb)
{
    return (limb == game::Head || limb == game::HeadBlast) ? 0 : limb <= game::RUpperArm ? 1 : 2;
}
inline bool limb_gone(uint64_t cut, int limb)
{
    auto has = [&](int l) { return (cut >> l & 1ull) != 0; };
    switch (limb) {
    case game::Head: case game::HeadBlast: return has(game::Head) || has(game::HeadBlast);
    case game::LHand: return has(game::LHand) || has(game::LForearm) || has(game::LUpperArm);
    case game::RHand: return has(game::RHand) || has(game::RForearm) || has(game::RUpperArm);
    case game::LForearm: return has(game::LForearm) || has(game::LUpperArm);
    case game::RForearm: return has(game::RForearm) || has(game::RUpperArm);
    case game::LFoot: return has(game::LFoot) || has(game::LCalf) || has(game::LThigh);
    case game::RFoot: return has(game::RFoot) || has(game::RCalf) || has(game::RThigh);
    case game::LCalf: return has(game::LCalf) || has(game::LThigh);
    case game::RCalf: return has(game::RCalf) || has(game::RThigh);
    default: return has(limb);
    }
}
inline const BonePart* part_of_limb(int limb)
{
    for (uint32_t ref : kNearest) if (const BonePart* p = part_of(ref); p && p->limb == limb) return p;
    return nullptr;
}
inline cut_push::Vec flat3(const vise::Vec3& v) { return {v.x, v.y, v.z}; }

// Nearest intact limb to `target` whose threshold `hit` clears (never Head).
const BonePart* nearest_limb(const vise::NativeHandle& ped, const vise::Vec3& target, uint64_t cut, float hit, const Tune& tune)
{
    const float scale = std::clamp(g_cfg.damage_threshold_scale, 0.25f, 3.0f);
    const BonePart* best = nullptr;
    float best_d = 1e9f;
    for (uint32_t ref : kNearest) {
        const BonePart* p = part_of(ref);
        if (!p || p->limb < 0 || p->limb == game::Head || limb_gone(cut, p->limb)) continue;
        const int pk = part_kind(p->limb);
        if (pk < 0 || tune.need[pk] >= kNever || hit < (std::min)(tune.need[pk] * scale, 1.f)) continue;
        vise::Vec3 at{};
        if (!bone_position(ped, ref, at)) continue;
        const float dx = at.x - target.x, dy = at.y - target.y, dz = at.z - target.z, d = dx * dx + dy * dy + dz * dz;
        if (d < best_d) { best_d = d; best = p; }
    }
    return best;
}
const BonePart* mauled_part(const vise::NativeHandle& ped, const vise::NativeHandle& animal, uint64_t cut, float hit, const Tune& tune)
{
    if (!animal.valid()) return nullptr;
    vise::Vec3 jaws{};
    if (!bone_position(animal, joaat32("SKEL_Head"), jaws))
        jaws = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, animal, true);
    return nearest_limb(ped, jaws, cut, hit, tune);
}
// Hard car strikes report on pelvis: pick the limb nearest the bumper on the side the car came from.
constexpr double kStrikeGap = 1.0;
const BonePart* struck_part(const vise::NativeHandle& ped, const vise::Vec3& body, const vise::NativeHandle& by, uint64_t cut, float hit, const Tune& tune)
{
    using namespace vise::natives;
    if (!by.valid() || !g_inv.call<bool>(ENTITY::DOES_ENTITY_EXIST, by)) return nullptr;
    const auto v = g_inv.call<vise::Vec3>(ENTITY::GET_ENTITY_VELOCITY, by);
    cut_push::Vec to{-v.x, -v.y, 0.f};
    if (!(cut_push::length(to) > 1.f)) {
        const auto c = g_inv.call<vise::Vec3>(ENTITY::GET_ENTITY_COORDS, by, true);
        to = {c.x - body.x, c.y - body.y, 0.f};
    }
    to = cut_push::unit(to);
    return nearest_limb(ped, {body.x + to.x, body.y + to.y, body.z - .4f}, cut, hit, tune);
}

// ------------------------------------------------------------------ animal attacks (Overkill 2.0 cherry-pick)
constexpr double kMaulGap = .5, kGrabGap = 1.5, kLetGo = .3, kStill = .5, kHeldLong = 1.2, kPulled = .4,
                 kActing = 4.0, kPlainHold = 2.0, kShortGrab = .8, kLongestGrab = 20.0;
constexpr float kGripReach = 1.6f, kGripSlack = .3f, kSwingSpeed = 1.f, kDragSpeed = .5f, kBigAnimal = .75f;
constexpr int kSwings = 3;

const BonePart* gripped_part(const vise::NativeHandle& ped, const vise::Vec3& jaws, uint64_t cut, float& dist)
{
    const BonePart* best = nullptr;
    float best_d = kGripReach, best_real = 0.f;
    for (uint32_t ref : kNearest) {
        const BonePart* p = part_of(ref);
        vise::Vec3 at{};
        if (!p || (p->limb >= 0 && limb_gone(cut, p->limb)) || !bone_position(ped, ref, at)) continue;
        const float dx = at.x - jaws.x, dy = at.y - jaws.y, dz = at.z - jaws.z;
        const float real = std::sqrt(dx * dx + dy * dy + dz * dz), d = real - (p->limb == game::Head ? .2f : 0.f);
        if (real <= kGripReach && d < best_d) { best_d = d; best_real = real; best = p; }
    }
    dist = best_real;
    return best;
}
void note_animal(Tracked& t, const vise::NativeHandle& ped, const vise::NativeHandle& animal)
{
    if (t.grip.by.lo != animal.lo || t.grip.by.hi != animal.hi) {
        if (t.grip.owed) return;
        t.grip = Grip{};
    }
    t.handle = ped;
    t.bitten = g_time;
    t.grip.by = animal;
    t.grip.until = g_time + 20.0;
}
void watch_holds(Grip& g, const vise::NativeHandle& ped, const vise::Vec3& jaws, uint64_t cut, bool moving, double dt)
{
    int i = 0;
    for (uint32_t ref : kNearest) {
        if (i >= kHolds) break;
        Hold& h = g.holds[i++];
        const BonePart* p = part_of(ref);
        vise::Vec3 at{};
        if (!p || p->limb < 0 || limb_gone(cut, p->limb) || !bone_position(ped, ref, at)) { h.last = -1; continue; }
        const float dx = at.x - jaws.x, dy = at.y - jaws.y, dz = at.z - jaws.z, d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (moving && h.last >= 0) {
            const float ox = dx - h.off.x, oy = dy - h.off.y, oz = dz - h.off.z;
            h.slip += (std::fabs(d - h.last) + .5f * std::sqrt(ox * ox + oy * oy + oz * oz)) / float(dt);
            h.dist += d;
            ++h.n;
        }
        h.last = d;
        h.off = {dx, dy, dz};
    }
}
const BonePart* held_part(const Grip& g, float& score, float& next)
{
    const BonePart* best = nullptr;
    score = next = 1e9f;
    int i = 0;
    for (uint32_t ref : kNearest) {
        if (i >= kHolds) break;
        const Hold& h = g.holds[i++];
        const BonePart* p = part_of(ref);
        if (!p || p->limb < 0 || h.n < 6 || (p->limb != game::Head && (p->limb - game::LHand) % 3 == 2)) continue;
        const float each = (h.slip + .5f * h.dist) / float(h.n);
        if (h.dist / float(h.n) > kGripReach + .4f) continue;
        const bool same = best && best->limb != game::Head && p->limb != game::Head && (best->limb - game::LHand) / 3 == (p->limb - game::LHand) / 3;
        if (each < score) { if (!same) next = score; score = each; best = p; }
        else if (!same && each < next) next = each;
    }
    return best;
}
const BonePart* grab_takes(const Tracked& t, const vise::NativeHandle& animal, const vise::Vec3& skull,
                           const BonePart* had, const BonePart* bitten, const Tune& tune)
{
    const auto middle = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, animal, true);
    const float dx = skull.x - middle.x, dy = skull.y - middle.y, dz = skull.z - middle.z;
    const bool strong = std::sqrt(dx * dx + dy * dy + dz * dz) >= kBigAnimal || t.maul_share >= tune.need[TpThigh];
    if (!had || (had->limb < 0 && bitten && bitten->limb >= 0)) had = bitten;
    if (!had) return nullptr;
    if (had->limb < 0) return strong ? mauled_part(t.handle, animal, t.cut, 1.f, tune) : nullptr;
    if (had->limb == game::Head) return nullptr;
    const int group = (had->limb - game::LHand) / 3;
    int level = (had->limb - game::LHand) % 3;
    if (bitten && bitten->limb >= game::LHand && (bitten->limb - game::LHand) / 6 == group / 2)
        level = (std::max)(level, (bitten->limb - game::LHand) % 3);
    if (strong) level = (std::max)(level, 1);
    else level = (std::min)(level, 1);
    for (; level >= 0; --level)
        if (const int limb = game::LHand + group * 3 + level; !limb_gone(t.cut, limb)) return part_of_limb(limb);
    return nullptr;
}
uint32_t pool_id_of(const vise::NativeHandle& h)
{
    if (!h.valid()) return game::invalid_ped;
    for (const Tracked& t : g_peds)
        if (t.id && t.handle.lo == h.lo && t.handle.hi == h.hi) return t.id;
    return game::invalid_ped;
}
cut_push::Push bite_push(const vise::NativeHandle& ped, const Grip& was, uint32_t bone, cut_push::Vec& out_dir)
{
    const Throw kind = cause_throw(TAnimal, -1);
    vise::Vec3 at{};
    cut_push::Vec way{};
    if (was.shook) way = {was.way.x, was.way.y, was.way.z};
    else if (was.by.valid() && bone_position(ped, bone, at) && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, was.by)) {
        const auto from = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, was.by, true);
        way = {from.x - at.x, from.y - at.y, from.z - at.z};
    }
    out_dir = way;
    return cut_push::make(way, was.shook ? kind.speed * 2.f : kind.speed * .6f, kind.lift);
}
void grip_tick()
{
    if (!g_cfg.animal_dismember || !g_cfg.dismemberment) return;
    for (Tracked& t : g_peds) {
        Grip& g = t.grip;
        if (!t.id || t.skip || !g.by.valid() || g_time - g.sampled < .05) continue;
        const double dt = g_time - g.sampled;
        const bool first = g.sampled <= 0 || dt > .25;
        g.sampled = g_time;
        if (!g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, t.handle)) { g = Grip{}; continue; }
        const bool busy = g.owed || g.grabbed > 0 || g.shook;
        if (g_time > g.until && !busy) { g = Grip{}; continue; }
        if (!g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, g.by) ||
            g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, g.by) <= 0) {
            const bool hurt = g.owed_hurt;
            g = Grip{};
            if (hurt && g_cfg.fatal_cuts && g_cfg.dying && g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, t.handle) > 0)
                start_bleeding(t.handle, "badly hurt");
            continue;
        }
        const bool victim = g_inv.call<bool>(vise::natives::PED::GET_PED_IS_BEING_GRAPPLED, t.handle);
        bool holder = false;
        if (!victim && g_inv.call<bool>(vise::natives::PED::GET_PED_IS_GRAPPLING, g.by)) {
            const auto who = g_inv.call<vise::NativeHandle>(vise::natives::PED::_GET_PED_GRAPPLER, g.by);
            holder = who.lo == t.handle.lo && who.hi == t.handle.hi;
        }
        g.acting = g_inv.call<bool>(vise::natives::PED::IS_PED_PERFORMING_MELEE_ACTION, g.by, int32_t(-1), int32_t(0));
        if (victim || holder) {
            if (g.grabbed <= 0) g.grabbed = g_time;
            g.seen = g_time;
        }
        vise::Vec3 jaws{};
        const bool head = bone_position(g.by, joaat32("SKEL_Head"), jaws);
        if (head) {
            const vise::Vec3 v{float((jaws.x - g.jaws.x) / dt), float((jaws.y - g.jaws.y) / dt), float((jaws.z - g.jaws.z) / dt)};
            g.jaws = jaws;
            if (first) { g.swings = 0; g.way = {}; g.moved = g_time; }
            bool held = false;
            float dragged = 0.f;
            if (g.part) {
                vise::Vec3 at{};
                if (bone_position(t.handle, g.part->bone, at)) {
                    const float dx = at.x - jaws.x, dy = at.y - jaws.y, dz = at.z - jaws.z;
                    held = std::fabs(std::sqrt(dx * dx + dy * dy + dz * dz) - g.dist) <= kGripSlack;
                    const float mx = at.x - g.at.x, my = at.y - g.at.y, mz = at.z - g.at.z;
                    if (!first) dragged = std::sqrt(mx * mx + my * my + mz * mz) / float(dt);
                    g.at = at;
                }
            }
            if (g.grabbed > 0 ? g.seen == g_time : held)
                watch_holds(g, t.handle, jaws, t.cut, !first && std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) >= kSwingSpeed, dt);
            if (held) {
                g.loose = 0;
                const float speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
                if (!first && speed >= kSwingSpeed && dragged >= kDragSpeed) {
                    g.moved = g_time;
                    g.pulled += dt;
                    g.part_pulled += dt;
                    g.until = (std::max)(g.until, g_time + 10.0);
                    const float w = std::sqrt(g.way.x * g.way.x + g.way.y * g.way.y + g.way.z * g.way.z);
                    if (w <= 0) g.way = v;
                    else if ((v.x * g.way.x + v.y * g.way.y + v.z * g.way.z) < -.3f * speed * w) {
                        g.way = v;
                        if (++g.swings >= kSwings && !g.shook) { g.shook = true; g.shaken = g.part; }
                    }
                }
            } else {
                g.swings = 0;
                g.way = {};
                if (g.part && g.loose <= 0) g.loose = g_time;
            }
        } else if (!g.owed && g.grabbed <= 0) {
            g = Grip{};
            continue;
        }
        const double hold = g.grabbed > 0 ? g.grabbed : g.owed ? g.owed_at : g.since;
        bool over = false;
        if (g.grabbed > 0) over = g_time - g.seen >= kLetGo;
        else if (g.part) {
            over = g.loose > 0 && g_time - g.loose >= kLetGo;
            if (over && !g.slipped && head && (g.owed || g.shook || g.pulled >= kPulled)) {
                float dist = 0;
                if (const BonePart* now = gripped_part(t.handle, jaws, t.cut, dist)) {
                    g.part = now; g.dist = dist; g.since = g.moved = g_time; g.part_pulled = 0; g.loose = 0; g.slipped = true;
                    bone_position(t.handle, now->bone, g.at);
                    over = false;
                }
            } else if (g.slipped && g.moved > g.since) g.slipped = false;
            if (!over && g.loose <= 0 && g_time - (std::max)(g.moved, (std::max)(g.since, g.owed_at)) >= (g.acting && g_time - hold < kActing ? kActing : kStill))
                over = true;
        } else over = g.owed && g_time - g.owed_at >= kLetGo;
        const bool moved_on = !over && g.owed && !g.owed_guess && g.grabbed > 0 && g.part && g.part->limb >= 0 &&
                              limb_group(g.part->limb) != limb_group(g.owed->limb) && g.part_pulled >= kPulled;
        if (moved_on) over = true;
        if (!over && (g.part || g.owed || g.grabbed > 0) && g_time - hold >= kLongestGrab) over = true;
        if (!over) {
            if (head && (!g.part || (g.grabbed > 0 && g.loose > 0 && g_time - g.loose >= kLetGo))) {
                float dist = 0;
                if (const BonePart* now = gripped_part(t.handle, jaws, t.cut, dist)) {
                    if (!g.part || g.part->limb < 0 || now->limb < 0 || limb_group(g.part->limb) != limb_group(now->limb)) {
                        const double from = (std::max)(g.phase_at, g.grabbed);
                        const double had_for = (g.loose > 0 ? g.loose : g_time) - from, dragged_for = g.pulled - g.phase_pulled;
                        if (g.part && g.part->limb >= 0 && g.grabbed > 0 && (!g.owed || g.owed_guess) &&
                            ((had_for >= kShortGrab && dragged_for >= kPulled) || had_for >= kPlainHold)) {
                            float score = 0, next = 0;
                            const BonePart* had = held_part(g, score, next);
                            if (!had || next < score * 1.15f || limb_group(had->limb) != limb_group(g.part->limb)) had = g.part;
                            if (const BonePart* takes = grab_takes(t, g.by, jaws, had, g.bitten, effective(TAnimal, -1))) {
                                g.owed = takes; g.owed_at = g_time; g.owed_guess = false;
                            }
                        }
                        g.phase_at = g_time; g.phase_pulled = g.pulled;
                        for (Hold& h : g.holds) h = Hold{};
                    }
                    g.part = now; g.dist = dist; g.since = g.moved = g_time; g.part_pulled = 0; g.loose = 0;
                    bone_position(t.handle, now->bone, g.at);
                }
            }
            continue;
        }
        const Grip was = g;
        g = Grip{};
        g.by = was.by; g.sampled = was.sampled; g.jaws = was.jaws;
        g.until = (std::max)(was.until, g_time + 10.0);
        const bool dragged_off = was.grabbed <= 0 && g_time - hold >= kHeldLong && was.pulled >= kPulled;
        const bool grapple = was.grabbed > 0 && was.seen - was.grabbed >= kShortGrab;
        if (!was.owed && !was.shook && !grapple && !dragged_off) {
            g.until = was.until;
            if (g_time - was.bitten_at < 2.0) { g.bitten = was.bitten; g.bitten_at = was.bitten_at; }
            continue;
        }
        const Tune& tune = effective(TAnimal, -1);
        const BonePart* off = nullptr;
        const BonePart* had = nullptr;
        float score = 0, next = 0;
        if (grapple || was.shook || dragged_off) had = held_part(was, score, next);
        if (had && next < score * 1.15f && was.part && was.part->limb >= 0) had = was.part;
        if (!had) had = was.shaken ? was.shaken : was.part;
        if (was.shook || grapple || dragged_off) off = grab_takes(t, was.by, jaws, had, was.bitten, tune);
        if (moved_on && off && limb_group(off->limb) != limb_group(was.owed->limb)) off = nullptr;
        const bool by_head = (was.shook || grapple || dragged_off) && had && had->limb == game::Head;
        if (!off && was.owed && !(by_head && was.owed_guess) && !limb_gone(t.cut, was.owed->limb)) off = was.owed;
        const BonePart* also = off && was.owed && !was.owed_guess && limb_group(off->limb) != limb_group(was.owed->limb) &&
                               !limb_gone(t.cut, was.owed->limb) ? was.owed : nullptr;
        const bool alive = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, t.handle) > 0;
        if (off && tune.cut && g_time >= t.hold_until && g_time >= g_settle_until && !spared(t.handle, {}, {}, alive) &&
            (was.owed || g_time >= t.next_maul)) {
            const uint64_t limbs = (1ull << off->limb) | (also ? 1ull << also->limb : 0ull);
            cut_push::Vec dir{};
            const cut_push::Push push = bite_push(t.handle, was, off->bone, dir);
            vise::Vec3 bpos{};
            const bool have_bpos = bone_position(t.handle, off->bone, bpos);
            const uint32_t attacker_id = pool_id_of(was.by);
            const int result = game::submit(t.id, attacker_id != game::invalid_ped ? attacker_id : g_player_id,
                                            limbs, push, have_bpos ? &bpos : nullptr, &dir);
            if (result == 1) {
                t.cut |= limbs;
                t.next_maul = g_time + (grapple ? kGrabGap : kMaulGap);
                ++g_bursts;
                queue_aftermath(t.handle, limbs, false, alive);
                if (g_cfg.arterial_bleeding) {
                    const trauma::Zone z = trauma::zone_of_limb(off->limb);
                    trauma::add_arterial_bleed(t.handle, t.tr, z, 0.75f);
                }
            }
        }
        if (was.owed_hurt && alive && g_cfg.fatal_cuts && g_cfg.dying && !spared(t.handle, {}, {}, alive))
            start_bleeding(t.handle, "badly hurt");
    }
}
constexpr float kLeaveRange = 40.f;
double g_leave_next = 0;
void leave_downed_tick()
{
    if (!g_cfg.animal_dismember) return;
    if (g_time < g_leave_next && g_leave_next - g_time < 1.0) return;
    g_leave_next = g_time + .25;
    const auto player = vise::game::Player::local(g_inv).ped_handle();
    for (Tracked& d : g_peds) {
        if (!d.id || d.animal || !d.cut || !is_bleeding(d.handle)) continue;
        if (!g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, d.handle) ||
            g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, d.handle) <= 0 ||
            g_inv.call<bool>(vise::natives::PED::GET_PED_IS_BEING_GRAPPLED, d.handle))
            continue;
        const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, d.handle, true);
        for (Tracked& a : g_peds) {
            if (!a.id || !a.animal || (a.handle.lo == player.lo && a.handle.hi == player.hi)) continue;
            if (!g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, a.handle)) continue;
            const auto p = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, a.handle, true);
            const float x = p.x - at.x, y = p.y - at.y, z = p.z - at.z;
            if (x * x + y * y + z * z > kLeaveRange * kLeaveRange) continue;
            const bool biter = d.grip.by.lo == a.handle.lo && d.grip.by.hi == a.handle.hi;
            if (biter && (d.grip.owed || d.grip.grabbed > 0 || d.grip.shook)) continue;
            g_inv.invoke_void(vise::natives::PED::_REMOVE_TARGET, a.handle, d.handle);
            const bool fighting = g_inv.call<bool>(vise::natives::PED::IS_PED_IN_COMBAT, a.handle, d.handle);
            if (!(fighting || (biter && g_time - d.bitten < 1.0)) || g_time - a.called_off < 1.0) continue;
            a.called_off = g_time;
            g_inv.invoke_void(vise::natives::TASK::CLEAR_PED_TASKS, a.handle, false, false);
            d.left_alone = true;
        }
    }
}

// ------------------------------------------------------------------ loose gore piece retention (Overkill 2.0 cherry-pick)
namespace loose_gore {
gore_life::State g_state;
bool g_checked = false, g_ok = false;
double g_next = 0;

void tick()
{
    if (!g_checked) {
        g_checked = true;
        g_ok = gore_life::verify(g_base);
        logf(g_ok ? VISE_LOG_INFO : VISE_LOG_WARN, "overkill: loose gore retention: %s", g_ok ? "ready" : "signature mismatch");
    }
    if (!g_ok) return;
    if (g_time < g_next) return;
    g_next = g_time + 1.0;
    const uintptr_t file = gore_life::find_file(g_base);
    g_state.look(file);
    g_state.set((g_cfg.enabled && g_cfg.gore_seconds > 0.f) ? std::clamp(g_cfg.gore_seconds, 0.f, 600.f) : 0.f);
}
void stop()
{
    if (g_ok) g_state.set(0.f);
    g_state = gore_life::State{};
    g_next = 0;
}
} // namespace loose_gore

// ------------------------------------------------------------------ head & heart only instant kills (Overkill 2.0 cherry-pick)
// Ported for Linux PengVIn with __attribute__((ms_abi)) and a lock-free constexpr vital() check (zero script-thread races).
namespace mortal_hook {
using namespace mortal;
constexpr uintptr_t site = 0x026D3470; // vmovss xmm9,[rsp+4Ch] | first 2 bytes of next instruction
constexpr uint8_t orig[8] = {0xC5, 0x7A, 0x10, 0x4C, 0x24, 0x4C, 0xC4, 0x41};
constexpr uintptr_t bone_name_rva = 0x00302820; // (u32* out, u64 bone_handle) -> bone JOAAT hash
native_gore::Site g_site;
void* g_stub = nullptr;
std::atomic<uintptr_t> g_storage{0};
std::atomic<uint32_t> g_stride{0};
std::atomic<int> g_inside{0};

// Pure lock-free lookup on constexpr kWeapons[] — safe on arbitrary game worker threads!
inline bool is_explosive_weapon_lockfree(uint32_t weapon)
{
    for (const auto& w : kWeapons) {
        if (w.hash == weapon) return w.type == TLauncher || w.type == TThrown || w.cls == PcExplosive;
    }
    return false;
}
// Unarmed & blunt fistfight hits bypass lethal sparing so Brutal Overkill never turns fistfights into arterial bleed-outs.
inline bool is_blunt_or_unarmed_lockfree(uint32_t weapon)
{
    if (weapon == 0 || weapon == kUnarmed || weapon == 0xA2719263u) return true;
    for (const auto& w : kWeapons) {
        if (w.hash == weapon) return w.type == TBlunt;
    }
    return false;
}

inline bool vital(uint32_t bone, uint32_t weapon)
{
    if (!bone) return true;
    if (is_blunt_or_unarmed_lockfree(weapon)) return true; // never force arterial bleed-out on blunt/fistfight KOs
    if (const BonePart* p = part_of(bone); p && (p->limb == game::Head || p->limb == game::HeadBlast)) return true;
    if (bone != joaat32("SKEL_Spine3")) return false;
    return !is_explosive_weapon_lockfree(weapon);
}

#ifndef _WIN32
#define OVERKILL_MS_ABI __attribute__((ms_abi))
#else
#define OVERKILL_MS_ABI
#endif

OVERKILL_MS_ABI float on_hit(uintptr_t ped, uintptr_t result, float health, float damage, uintptr_t hit)
{
    if (!(damage > 0.f)) return damage;
    float counts = damage;
    g_inside.fetch_add(1, std::memory_order_acq_rel);
    const uintptr_t storage = g_storage.load(std::memory_order_acquire);
    const uint32_t stride = g_stride.load(std::memory_order_acquire);
    const uint64_t slot = storage && stride && ped >= storage ? (ped - storage) / stride : kSlots;
    uint32_t ammo = 0;
    if (slot < kSlots && rd(hit + 0x78, ammo)) {
        slots[slot].ammo.store((uint64_t(os::tick_ms()) << 32) | ammo, std::memory_order_release);
    }
    if (kills(health, damage) && !rubber(ammo) && slot < kSlots && slots[slot].may.load(std::memory_order_acquire)) {
        uint64_t handle = 0;
        uint32_t weapon = 0;
        uint32_t bone = 0;
        if (rd(result + 0x48, handle) && rd(hit + 0x7C, weapon)) {
            uint64_t dummy_ret = 0;
            if (os::call_game(g_base + bone_name_rva, dummy_ret, reinterpret_cast<uintptr_t>(&bone), handle)) {
                counts = weigh(slots[slot], os::tick_ms(), vital(bone, weapon), health, damage, bone, weapon);
            }
        }
    }
    g_inside.fetch_sub(1, std::memory_order_acq_rel);
    return counts;
}

void enable()
{
    game::Pool pool{};
    if (!game::read_pool(pool)) return;
    g_stride.store(pool.stride, std::memory_order_release);
    g_storage.store(pool.storage, std::memory_order_release);
    static bool tried = false;
    if (g_site.on || tried) return;
    const uintptr_t at = g_base + site;
    if (!g_stub) {
        uint8_t code[kStubSize];
        build(code, reinterpret_cast<uint64_t>(&on_hit), at + 6);
        g_stub = os::place_near(at, code, sizeof code);
    }
    if (!g_stub) {
        tried = true;
        logf(VISE_LOG_WARN, "overkill: head/heart-only kills: no memory near the game");
        return;
    }
    const intptr_t diff = reinterpret_cast<intptr_t>(g_stub) - static_cast<intptr_t>(at + 5);
    if (diff < INT32_MIN || diff > INT32_MAX) {
        tried = true;
        logf(VISE_LOG_WARN, "overkill: head/heart-only kills: near stub out of rel32 range");
        return;
    }
    uint64_t v;
    std::memcpy(&v, orig, 8);
    const int32_t rel = static_cast<int32_t>(diff);
    reinterpret_cast<uint8_t*>(&v)[0] = 0xE9;
    std::memcpy(reinterpret_cast<uint8_t*>(&v) + 1, &rel, 4);
    reinterpret_cast<uint8_t*>(&v)[5] = 0x90;
    logf(VISE_LOG_INFO, "overkill: head/heart-only instant kills: %s", native_gore::apply(g_site, site, orig, v));
    tried = !g_site.on;
}
void disable()
{
    if (!g_site.on) return;
    for (Slot& s : slots) {
        s.may.store(0, std::memory_order_release);
        s.ammo.store(0, std::memory_order_relaxed);
    }
    native_gore::undo(g_site);
    os::sleep_ms(1);
    for (int i = 0; i < 100 && g_inside.load(std::memory_order_acquire) > 0; ++i) os::sleep_ms(1);
}
} // namespace mortal_hook

// ------------------------------------------------------------------ directional impulse & blast trilateration
// Molotov-safe blast trilateration (reused by both blown_off and push_for so we never run it twice).
bool find_blast(const cut_push::Vec& at, cut_push::Vec& centre)
{
    const auto fire_api = vise::game::Fire(g_inv);
    const float reach = g_cfg.explosion_radius + 2.f;
    auto inside = [&](cut_push::Vec p, float r) {
        bool mol = false;
        return has_explosive_blast(fire_api, vise::Vec3{p.x, p.y, p.z}, r, mol);
    };
    auto gap_to = [&](cut_push::Vec p) {
        float in = 0.f, out = reach;
        if (!inside(p, out)) return -1.f;
        for (int n = 0; n < 9; ++n) {
            const float mid = (in + out) * .5f;
            (inside(p, mid) ? out : in) = mid;
        }
        return (in + out) * .5f;
    };
    return cut_push::blast_centre(at, gap_to, centre);
}

cut_push::Push push_for(const vise::NativeHandle& ped, const Source& src, const vise::Vec3& body, const BonePart* part,
                        bool blast, const cut_push::Vec* blast_origin, bool whole, float force, cut_push::Vec& out_dir)
{
    vise::Vec3 bone = body;
    if (part && !whole) bone_position(ped, part->bone, bone);
    const cut_push::Vec at = flat3(bone);
    const cut_push::Vec outward = cut_push::minus(at, flat3(body));
    const Throw kind = cause_throw(src.type, src.weapon);
    const bool there = src.by.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, src.by);
    cut_push::Vec way = outward;
    float speed = cut_push::speed(kind.speed, force);
    if (blast) {
        if (blast_origin) way = cut_push::minus(at, *blast_origin);
        else {
            cut_push::Vec centre{};
            if (find_blast(at, centre)) way = cut_push::minus(at, centre);
        }
        if (whole) way.z = (std::max)(way.z, cut_push::length(way));
    } else if (src.type == TVehicle) {
        cut_push::Vec moving{};
        if (there) moving = flat3(g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_VELOCITY, src.by));
        if (cut_push::length(moving) > 1.f) {
            way = moving;
            speed = cut_push::from_motion(cut_push::length(moving));
        } else {
            speed = (std::min)(speed, cut_push::speed(kind.speed, 0.f));
        }
    } else if (there) {
        way = cut_push::minus(at, flat3(g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, src.by, true)));
    }
    out_dir = way;
    return cut_push::make(way, speed * (.9f + .2f * g_rng.next()), kind.lift);
}

// Multi-limb blast cuts for non-direct explosions (3..8 m): severs 1..3 limbs nearest to blast center.
constexpr float kBurstHit = .75f;
struct Blown { uint64_t limbs = 0; int count = 0; const BonePart* first = nullptr; };
Blown blown_off(const vise::NativeHandle& ped, uint64_t cut, float hit, const Tune& tune,
                bool has_centre, const cut_push::Vec& centre)
{
    const float scale = std::clamp(g_cfg.damage_threshold_scale, 0.25f, 3.0f);
    struct LimbDist { int hand_or_foot; float gap; } order[4];
    for (int i = 0; i < 4; ++i) {
        order[i] = {game::LHand + i * 3, g_rng.next()};
        const BonePart* middle = part_of_limb(order[i].hand_or_foot + 1);
        vise::Vec3 at{};
        if (has_centre && middle && bone_position(ped, middle->bone, at))
            order[i].gap = cut_push::length(cut_push::minus(flat3(at), centre));
    }
    std::sort(order, order + 4, [](const LimbDist& a, const LimbDist& b) { return a.gap < b.gap; });
    Blown b;
    const int most = hit < .35f ? 1 : hit < .6f ? 2 : 3;
    for (const LimbDist& l : order) {
        if (b.count >= most) break;
        const float force = hit * (1.f - .25f * float(b.count)) * (.8f + .4f * g_rng.next());
        int limb = -1;
        for (int level = force >= .6f ? 2 : force >= .3f ? 1 : 0; level >= 0 && limb < 0; --level) {
            const int n = l.hand_or_foot + level;
            const int pk = part_kind(n);
            if (pk >= 0 && !limb_gone(cut, n) && tune.need[pk] < kNever && hit >= (std::min)(tune.need[pk] * scale, 1.f))
                limb = n;
        }
        if (limb < 0) continue;
        b.limbs |= 1ull << limb;
        if (!b.count++) b.first = part_of_limb(limb);
    }
    return b;
}

void scan()
{
    game::Pool pool{};
    if (!game::read_pool(pool)) { restore_reactions(); return; }
    if (g_peds.size() > pool.capacity) {
        restore_reactions();
        g_peds.resize(pool.capacity);
    }
    if (g_peds.size() < pool.capacity) g_peds.resize(pool.capacity);

    const auto player = vise::game::Player::local(g_inv).ped_handle();
    if (g_inv.call<bool>(vise::natives::DLC::GET_IS_LOADING_SCREEN_ACTIVE) ||
        g_inv.call<bool>(vise::natives::CAMERA::IS_SCREEN_FADED_OUT) ||
        (player.valid() && g_inv.call<bool>(vise::natives::PED::IS_PED_DEAD_OR_DYING, player, true)))
        g_settle_until = g_time + 3.0;
    const bool settling = g_time < g_settle_until;
    const bool reactions_enabled = (g_cfg.shot_disarms || g_cfg.near_miss_stumbles) && !settling &&
        player.valid() && !g_inv.call<bool>(vise::natives::ANIMSCENE::_IS_CUTSCENE_PLAYING);
    static bool had_reactions = false;
    if (had_reactions && !reactions_enabled) restore_reactions();
    had_reactions = reactions_enabled;
    const uint32_t now_ms = os::tick_ms();
    vise::NativeHandle partner{};
    vise::NativeHandle your_group{};
    if (g_cfg.spare_companions) {
        partner = vise::game::Protagonist(g_inv).get_partner_ped();
        if (player.valid()) your_group = vise::game::Ped(g_inv, player).get_ped_group_index();
    }
    for (uint32_t i = 0; i < pool.capacity; ++i) {
        uint32_t id = 0;
        Tracked& t = g_peds[i];
        if (!game::pool_id(pool, i, id)) { t.id = 0; t.handle = {}; t.burn = {}; t.tuning = {}; mortal::forbid(i); continue; }
        void* ent = reinterpret_cast<void*>(pool.storage + i * uintptr_t(pool.stride));
        vise::NativeHandle h{};
        if (t.id != id) {
            mortal::forget(i);
            t = Tracked{};
            t.id = id;
            t.seen_at = g_time;
            if (!game::to_handle(ent, h)) { t.skip = true; continue; }
            t.handle = h;
            const bool is_player = player.valid() && h.lo == player.lo && h.hi == player.hi;
            if (is_player) g_player_id = id;
            t.animal = !is_player && !g_inv.call<bool>(vise::natives::PED::IS_PED_HUMAN, h);
            t.skip = is_player || t.animal;
            t.max_health = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_MAX_HEALTH, h);
            t.health = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, h);
            if (t.health <= 0) t.dead_at = g_time;
            continue;
        }
        if (t.skip) { mortal::forbid(i); continue; }
        const bool all_gone = ((t.cut & game::burst_mask_clean) == game::burst_mask_clean) ||
                              ((t.cut & game::burst_mask) == game::burst_mask);
        if (all_gone && t.dead_at > 0) {
            if (t.tuning.active() && t.handle.valid()) t.tuning.restore(t.handle);
            mortal::forbid(i);
            continue;
        }
        if (!game::to_handle(ent, h)) continue;
        t.handle = h;
        if (player.valid() && h.lo == player.lo && h.hi == player.hi) { g_player_id = id; t.tuning.restore(h); t.skip = true; mortal::forbid(i); continue; }

        const int32_t now = g_inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_HEALTH, h);
        const int32_t was_hp = t.health;
        int32_t drop = was_hp - now;
        // Do not consume a worker sample until health reflects the hit. Corpse
        // hits and spared hits without a health drop are matched below.
        uint32_t hit_ammo = drop > 0 ? mortal::take_ammo(i, os::tick_ms()) : 0;
        const bool just_died = was_hp > 0 && now <= 0;
        const bool is_spared_now = spared(h, partner, your_group, now > 0);
        if (reactions_enabled)
            t.tuning.sync(h, player, now > 0 && !is_spared_now && !all_gone);
        if (just_died) {
            if (t.burn.active) {
                t.burn.active = false;
                t.burn.finished = true;
            }
            uint32_t kb = 0;
            const BonePart* kp = hit_part(h, kb);
            const bool headshot = (t.cut & kHeadMask) != 0 || (kp && (kp->limb == game::Head || kp->limb == game::HeadBlast));
            if (!settling && !mortal::rubber(hit_ammo) && (g_cfg.kill_cam || g_cfg.seamless_slowmo)) {
                // Match the trauma path when the damage hook is off or has no sample.
                bool rubber = false;
                if (!hit_ammo && !g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE, h)) {
                    const auto pos = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, h, true);
                    bool molotov = false;
                    if (!has_explosive_blast(vise::game::Fire(g_inv), pos, g_cfg.explosion_radius, molotov))
                        rubber = rubber_in_use(hit_source(h, player, pos, false, false, true));
                }
                if (!rubber) slowmo::on_kill(h, player, is_bleeding(h), headshot, g_time - t.by_player < 1.2);
            }
            t.dead_at = g_time;
            t.corpse_ready = false;
            if (g_cfg.keep_corpses && !settling && g_time - t.seen_at >= 3.0 && !is_spared_now)
                corpses::claim(h);
        }
        if (now > 0) t.dead_at = 0;
        t.health = now;
        if (t.max_health <= 0) t.max_health = (std::max)(now, 1);

        const BurnStep burn_step = burn_tick_ped(t, h, now, drop, settling, is_spared_now);
        // Tell mortal_hook whether this ped may be spared from non-head/non-heart instant death.
        const bool may_spare = g_cfg.mortal_hits_only && g_cfg.fatal_cuts && g_cfg.dying && !t.burn.active &&
                               !settling && g_time - t.seen_at >= 3.0 && now > 0 && !is_spared_now;
        mortal::allow(i, may_spare, is_bleeding(h), now_ms);
        const bool spared_mortal = mortal::take(i);
        if (burn_step == BurnStep::Killed) continue;

        if (all_gone) continue;

        bool corpse = false;
        if (drop <= 0 && !spared_mortal) {
            if (!g_cfg.dismemberment) continue;
            if (now > 0 || t.dead_at <= 0 || g_time - t.dead_at < .5) continue;
            if (!t.corpse_ready) {
                g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
                t.corpse_ready = true;
                continue;
            }
            if (!g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED, h) &&
                !g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE, h))
                continue;
            corpse = true;
        }
        if (drop <= 0) hit_ammo = mortal::take_ammo(i, os::tick_ms());
        const bool small_hit = !corpse && !spared_mortal && drop < kSmallestHit * t.max_health;
        const bool by_vehicle = g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE, h);
        const bool by_ped = g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED, h);
        const bool allow_small_veh = g_cfg.dismemberment && by_vehicle;
        if (small_hit && !allow_small_veh) {
            g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
            continue;
        }
        if (g_time < t.hold_until) continue;
        if (settling || g_time - t.seen_at < 3.0) continue;
        if (is_spared_now) {
            g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
            continue;
        }

        const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, h, true);
        const auto fire_api = vise::game::Fire(g_inv);
        bool molotov_near = false;
        const bool blast = has_explosive_blast(fire_api, at, g_cfg.explosion_radius, molotov_near);
        const bool by_object = g_inv.call<bool>(vise::natives::ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_OBJECT, h);
        const Source src = hit_source(h, player, at, blast, by_vehicle, now <= 0 && !corpse);
        g_inv.invoke_void(vise::natives::ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, h);
        // Prefer the actual hit over the shooter's loadout (which may have changed).
        // Without the mortal hook, ask the inventory for this weapon's selected ammo.
        if (mortal::rubber(hit_ammo) || (!hit_ammo && !blast && !by_vehicle && rubber_in_use(src))) continue;
        if (src.by_player) t.by_player = g_time;
        if (now > 0 && drop > 0) wounded(h, now); // follow-up hits can finish off writhing survivors

        if (corpse) {
            drop = int32_t(corpse_share(src) * float(t.max_health) + .5f);
        } else if (!small_hit && src.hash && !src.is_melee && (by_ped || by_vehicle) && now > 0) {
            // Only learn weapon damage share from non-lethal hits (killing blows are clamped by remaining HP).
            g_share[src.hash] = float(drop) / float(t.max_health);
        }
        if (!blast && !molotov_near && !by_vehicle && !by_ped && !by_object && !spared_mortal) continue;

        uint32_t raw_bone = 0;
        const BonePart* part = hit_part(h, raw_bone);
        const int tp = part && part->limb >= 0 ? part_kind(part->limb) : TpTorso;
        const bool blunt = src.type == TBlunt || src.unarmed;

        // Low-HP killing blow or mortal-spared hit counts at least the weapon's typical share.
        float raw_share = float((std::max)(drop, int32_t(0))) / float(t.max_health);
        if (!corpse && (now <= 0 || spared_mortal)) raw_share = (std::max)(raw_share, corpse_share(src));

        const Tune& base = effective(src.type, src.weapon);
        Tune tune = base;
        if (blunt && g_cfg.melee_dismember && !base.cut && &base == &g_tune.types[src.type]) {
            tune = class_tune(PcHeavyBlunt, Overkill);
            tune.need[TpTorso] = base.need[TpTorso];
        }
        const float strength = tune.strength(src.dist);
        const float hit = raw_share * strength;
        const float thresh_scale = std::clamp(g_cfg.damage_threshold_scale, 0.25f, 3.0f);
        const auto bar = [&](int p) { return tune.need[p] < kNever ? (std::min)(tune.need[p] * thresh_scale, 1.f) : kNever; };

        // Accumulate slow wheel-crush vehicle damage across small ticks.
        float veh_hit = 0.f;
        if (g_cfg.dismemberment && tune.cut && src.type == TVehicle && tp == TpTorso) {
            if (g_time - t.last_veh_at > 1.5) t.veh_dmg = 0.f;
            t.veh_dmg += hit;
            t.last_veh_at = g_time;
            veh_hit = (std::max)(hit, t.veh_dmg);
        }
        const bool veh_crush_ready = src.type == TVehicle && tp == TpTorso && tune.cut &&
                                     tune.need[TpTorso] < kNever && veh_hit >= bar(TpTorso) &&
                                     g_time - t.last_veh_cut_at >= 0.5;
        if (!corpse && !spared_mortal && drop < kSmallestHit * t.max_health && !veh_crush_ready) continue;

        const bool is_molotov = src.hash == 0x517AB3F0u ||
            (molotov_near && !blast && (src.type == TExplosion || src.type == TThrown || src.type == TOther));
        const bool explosive = !is_molotov && (src.type == TExplosion || src.type == TLauncher || src.type == TThrown);
        bool direct_molotov = false;
        const bool direct_blast = blast && explosive &&
            has_explosive_blast(fire_api, at, g_cfg.burst_radius, direct_molotov);
        const bool on_fire = g_inv.call<bool>(vise::natives::FIRE::IS_ENTITY_ON_FIRE, h);
        if (on_fire) t.tr.scorched = true;

        // Ignore small ongoing fire ticks while burning so switching weapons after throwing a Molotov
        // never triggers bogus gunshot trauma or dismemberment.
        const int32_t fire_tick_cap = (std::max)(int32_t(12), int32_t(70.0 * g_last_dt));
        if ((t.burn.active || on_fire) && now > 0 && !corpse && !blast && !by_vehicle && drop < fire_tick_cap &&
            g_inv.call<bool>(vise::natives::FIRE::_IS_ENTITY_BEING_DAMAGED_BY_FIRE, h)) {
            continue;
        }

        // Track real non-fire damage against burn-buffered peds so shooting/running over/exploding them still kills naturally.
        bool burn_killed = false;
        if (t.burn.active && burn_step != BurnStep::JustIgnited && now > 0 && !corpse && !is_molotov) {
            const bool real_hit = drop >= fire_tick_cap &&
                                  (blast || by_vehicle || explosive ||
                                   (by_ped && !molotov_near &&
                                    (is_firearm_type(src.type) || src.type == TBlade || src.type == TBlunt || src.unarmed)));
            if (real_hit) {
                t.burn.real_hp -= drop;
                if (t.burn.real_hp <= 0) {
                    release_burn(t, h, false);
                    t.burn.finished = true;
                    burn_killed = true;
                    if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: burning ped finished by non-fire hit (%d dmg)", drop);
                }
            }
        }

        // Animal attack hits: defer limb cuts until the animal lets go in grip_tick().
        if (src.type == TAnimal && g_cfg.animal_dismember && src.by.valid()) {
            note_animal(t, h, src.by);
            t.maul_share = (std::max)(t.maul_share, hit);
            if (part && part->limb >= 0) {
                t.grip.bitten = part;
                t.grip.bitten_at = g_time;
            }
            if (g_cfg.locational_trauma && !corpse) {
                const trauma::Zone az = part ? trauma::zone_of_limb(part->limb) : trauma::ZTorso;
                trauma::apply_zone_wound(h, t.tr, az, 1.0f);
                trauma::add_arterial_bleed(h, t.tr, az, 0.35f);
            }
            const bool clears_animal = tune.cut && part && part->limb >= 0 && part->limb != game::Head &&
                                       tune.need[tp] < kNever && hit >= bar(tp);
            if (clears_animal && !t.grip.owed) {
                t.grip.owed = part;
                t.grip.owed_at = g_time;
                t.grip.owed_guess = false;
            } else if (tp == TpTorso && hit >= tune.need[TpTorso]) {
                t.grip.owed_hurt = true;
            }
            continue;
        }

        // Compute impact direction & hit bone position (used by both DI2 trauma splatters and Request +0x30/+0x40 VFX).
        vise::Vec3 bpos = at;
        if (part) bone_position(h, part->bone, bpos);
        cut_push::Vec hit_dir{};
        if (src.by.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, src.by)) {
            const auto from = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, src.by, true);
            hit_dir = cut_push::minus(flat3(bpos), flat3(from));
        }

        // ---- Dead Island 2-inspired Locational Trauma Staging (Stage 1 -> Stage 2 -> Stage 3) ----
        // Unarmed/blunt fistfights skip arterial blood & trauma buildup unless MeleeDismember is enabled.
        // Post-mortem shots (when PostMortem=true) also layer wound decals, exit splatters, blood lakes, and limb trauma.
        const trauma::Zone zone = part ? trauma::zone_of_limb(part->limb) : trauma::ZTorso;
        const uint32_t armour = is_firearm_type(src.type) && !explosive && !src.is_melee
            ? trauma::protected_zones(h, reinterpret_cast<uintptr_t>(ent)) : 0;
        // A missing hit bone falls back to torso for both trauma and spillover.
        // Apply the same fallback when checking whether a plate covers the hit.
        if (armour & (1u << zone)) {
            if (g_cfg.locational_trauma && (!corpse || g_cfg.post_mortem)) {
                const float bruise = hit * trauma::buildup_scale(src.type, src.weapon) * .20f;
                t.tr.dmg[zone] = (std::max)(t.tr.dmg[zone], (std::min)(.44f, t.tr.dmg[zone] + bruise));
            }
            if (burn_killed && now > 0) kill_now(h);
            continue;
        }
        const bool allow_trauma = g_cfg.locational_trauma && !is_molotov && (!blunt || g_cfg.melee_dismember);
        const bool heavy_weapon = src.type == TShotgun || src.type == TBlade || explosive ||
                                  (src.weapon >= 0 && (kWeapons[src.weapon].cls == PcFifty || kWeapons[src.weapon].cls == PcFull ||
                                                       kWeapons[src.weapon].cls == PcHeavyBlade));
        bool accum_ready = false;
        if (allow_trauma && (!corpse || g_cfg.post_mortem)) {
            const float build = hit * trauma::buildup_scale(src.type, src.weapon);
            t.tr.dmg[zone] = (std::min)(t.tr.dmg[zone] + build, 2.5f);

            // Stage 1: per-zone damage pack decals + directional static impact splatters (+ micro-droplet scatter).
            if (t.tr.dmg[zone] >= 0.14f || explosive || src.type == TBlade || src.type == TShotgun || corpse) {
                if (t.tr.stage[zone] < 1) t.tr.stage[zone] = 1;
                if (explosive || src.type == TVehicle) {
                    trauma::apply_multi_zone_wounds(h, t.tr, explosive ? 4 : 2, 1.15f);
                } else if (zone == trauma::ZTorso) {
                    const float pmult = src.type == TBlade || src.type == TShotgun ? 1.35f : 1.05f;
                    trauma::apply_torso_saturation(h, t.tr, pmult);
                } else {
                    const float pmult = src.type == TBlade || src.type == TShotgun ? 1.25f : 0.95f;
                    trauma::apply_zone_wound(h, t.tr, zone, pmult);
                }
                if (g_time - t.tr.last_splat >= 0.20) {
                    t.tr.last_splat = g_time;
                    const int scount = src.type == TShotgun ? 3 : (src.type == TBlade || explosive || corpse) ? 2 : 1;
                    const float ssize = src.type == TShotgun ? 0.26f : src.type == TBlade ? 0.22f : 0.18f;
                    trauma::impact_splatters(h, at, hit_dir, scount, ssize, heavy_weapon || corpse);
                }
                if (corpse) trauma::corpse_blood_lake(h, t.tr, at);
            }

            // Stage 2: bone-attached arterial bleeding + engine compound-fracture/mangled limb (15..22) + functional maiming.
            if (t.tr.dmg[zone] >= 0.45f) {
                if (t.tr.stage[zone] < 2) t.tr.stage[zone] = 2;
                if (!corpse) {
                    const float bdelta = src.type == TBlade ? 0.45f : src.type == TShotgun ? 0.40f : 0.28f;
                    trauma::add_arterial_bleed(h, t.tr, zone, bdelta);
                    if (now > 0) trauma::apply_functional_maiming(h, t.tr, zone, bpos, blunt);
                }
            }

            // Stage 3 trigger: accumulated hits on the same limb can sever it even if no single hit cleared the 1-shot bar.
            if (g_cfg.accumulative_dismember && part && part->limb >= 0 && tune.need[tp] < kNever) {
                accum_ready = t.tr.dmg[zone] >= bar(tp) * 1.15f && t.tr.stage[zone] >= 2;
            }
        } else if (g_cfg.locational_trauma && blunt && !g_cfg.melee_dismember && !corpse && now > 0) {
            // Blunt trauma without arterial blood: still allow head prop knockoff and blunt leg/head knockdown extension
            // only on non-fist heavy blunt hits (respects Brutal Combat fistfight separation).
            if (src.type == TBlunt && hit >= 0.30f && (zone == trauma::ZHead || zone == trauma::ZLLeg || zone == trauma::ZRLeg)) {
                trauma::apply_functional_maiming(h, t.tr, zone, bpos, true);
            }
        }

        // ---- Decide dismemberment mask (full sever vs engine partial compound-fracture 15..22) ----
        const auto clears = [&](int p) { return tune.need[p] < kNever && hit >= bar(p); };
        const bool melee_blocked = (blunt && !g_cfg.melee_dismember) ||
                                   (src.type == TBlade && !g_cfg.blade_dismember);
        uint64_t limbs = 0;
        const char* what = "nothing";
        const BonePart* cut_part = part;
        bool has_blast_centre = false;
        cut_push::Vec blast_centre{};
        if (blast && explosive) has_blast_centre = find_blast(flat3(at), blast_centre);

        bool is_partial_cut = false;
        if (g_cfg.dismemberment && !is_molotov && !melee_blocked && tune.cut) {
            if (direct_blast && (clears(TpTorso) || hit >= kBurstHit)) {
                limbs = g_cfg.partial_limb_damage ? game::burst_mask : game::burst_mask_clean;
                what = "whole body (direct blast)";
            } else if (blast && explosive && g_time >= t.next_blast && hit >= 0.2f) {
                // Non-direct blast (3..8 m): sever 1..3 limbs nearest to blast origin.
                const Blown b = blown_off(h, t.cut, hit, tune, has_blast_centre, blast_centre);
                if (b.limbs) {
                    limbs = b.limbs;
                    cut_part = b.first ? b.first : part;
                    what = b.count > 1 ? "multiple limbs (blast)" : (b.first ? b.first->name : "limb (blast)");
                    t.next_blast = g_time + 0.5;
                }
            } else if (part && part->limb >= 0 && (clears(tp) || accum_ready)) {
                const int target_limb = part->limb == game::Head
                                            ? trauma::head_bit_for(src.type, src.weapon, explosive)
                                            : part->limb;
                limbs = 1ull << target_limb;
                what = target_limb == game::HeadBlast ? "head (obliterated)" : part->name;
            } else if (tp == TpTorso && allow_trauma && g_cfg.accumulative_dismember && heavy_weapon && src.dist < 4.5f &&
                       (!corpse || g_cfg.post_mortem)) {
                // Point-blank shotgun / heavy-rifle / heavy-blade torso blasts spill over into adjacent shoulders/arms/head
                // so repeated chest/back blasts physically shred a body instead of leaving all 4 limbs intact.
                // A close shotgun hit that clears the shoulder threshold can
                // sever on the first blast. Weaker impacts still stage a fracture.
                const bool close_shotgun = src.type == TShotgun && src.dist < 3.f && clears(TpUpperArm);
                if (t.tr.torso_blasts < 255) ++t.tr.torso_blasts;
                if (corpse && src.type == TShotgun && t.tr.torso_blasts >= 3) {
                    limbs = g_cfg.partial_limb_damage ? game::burst_mask : game::burst_mask_clean;
                    what = "whole body (point-blank shred)";
                } else if (close_shotgun || t.tr.dmg[trauma::ZTorso] >= 0.70f || (corpse && t.tr.torso_blasts >= 2) ||
                           (src.type == TShotgun && src.dist < 3.0f && hit >= 0.55f)) {
                    const int hbit = trauma::head_bit_for(src.type, src.weapon, false);
                    const int cands[5] = {game::LUpperArm, game::RUpperArm, game::LThigh, game::RThigh, hbit};
                    const int limit = (corpse || now <= 0) ? 5 : 2; // living spillover takes shoulders/arms first so victim bleeds out
                    const int start = int(g_rng.next() * float(limit)) % limit;
                    for (int k = 0; k < limit; ++k) {
                        const int lb = cands[(start + k) % limit];
                        if (limb_gone(t.cut, lb) || (armour & (1u << trauma::zone_of_limb(lb)))) continue;
                        const int pbit = trauma::partial_bit_for(lb);
                        if (g_cfg.partial_limb_damage && pbit >= 15 && !(t.mangled & (1ull << pbit)) &&
                            t.tr.torso_blasts == 1 && !corpse && !close_shotgun) {
                            limbs = 1ull << pbit;
                            is_partial_cut = true;
                            cut_part = part_of_limb(lb);
                            what = "mangled shoulder (torso blast spillover)";
                        } else {
                            limbs = 1ull << lb;
                            cut_part = part_of_limb(lb == game::HeadBlast ? game::Head : lb);
                            what = (lb == game::Head || lb == game::HeadBlast) ? "head (torso blast spillover)" : limb_name(lb);
                        }
                        break;
                    }
                }
            } else if (src.type == TVehicle && tp == TpTorso && g_time >= t.next_strike) {
                // Fast bumper strike: take the limb nearest the bumper; fallback to slow wheel-crush accumulator.
                if (const BonePart* sp = struck_part(h, at, src.by, t.cut, hit, tune)) {
                    limbs = 1ull << sp->limb;
                    cut_part = sp;
                    what = sp->name;
                    t.next_strike = g_time + kStrikeGap;
                } else if (veh_crush_ready) {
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
                                cut_part = part_of_limb(lb);
                                what = limb_name(lb);
                                break;
                            }
                        }
                    }
                }
            }
        }

        // A torso spillover may target a different, protected zone.
        limbs = trauma::filter_cuts(limbs, armour);
        if (!limbs) is_partial_cut = false;
        // Compose per-weapon Tune::chance with global DismemberChance (0..100%).
        const float combined_chance = tune.chance * std::clamp(g_cfg.dismember_chance, 0.f, 100.f);
        const bool rolled_off = limbs && combined_chance < 99.9f && g_rng.next() * 100.f >= combined_chance;
        if (rolled_off) { limbs = 0; is_partial_cut = false; }

        const bool whole = (limbs == game::burst_mask || limbs == game::burst_mask_clean);
        const uint64_t wanted = limbs;
        // Filter out already-severed limbs (treating Bit 0 and Bit 1 as mutually exclusive head cuts).
        if (limbs & kHeadMask && (t.cut & kHeadMask)) limbs &= ~kHeadMask;
        limbs &= ~t.cut;

        // If full sever did not fire, try Stage 2 engine compound-fracture / partial mangled limb (bits 15..22)!
        if (!limbs && combined_chance > 0.f && g_cfg.dismemberment && g_cfg.partial_limb_damage && allow_trauma && !melee_blocked &&
            tune.cut && part && part->limb >= game::LHand && t.tr.stage[zone] >= 2 && !limb_gone(t.cut, part->limb)) {
            const int pbit = trauma::partial_bit_for(part->limb);
            if (pbit >= 15 && !(t.mangled & (1ull << pbit))) {
                limbs = 1ull << pbit;
                is_partial_cut = true;
                what = "mangled/fractured limb";
            }
        }

        char by[96];
        if (src.weapon >= 0) std::snprintf(by, sizeof by, "%s (%s, %.0f m%s)", kWeapons[src.weapon].name, kTypeNames[src.type], src.dist, corpse ? ", corpse" : "");
        else std::snprintf(by, sizeof by, "%s (%.0f m%s)", kTypeNames[src.type], src.dist, corpse ? ", corpse" : "");

        if (!limbs) {
            const bool hurt = !blunt && !is_molotov && ((tp == TpTorso && hit >= tune.need[TpTorso]) || spared_mortal);
            if (g_cfg.log) {
                const float need = tp == TpTorso && !direct_blast ? tune.need[tp] : bar(tp);
                char needs[24];
                if (need >= kNever || (!tune.cut && tp != TpTorso)) std::snprintf(needs, sizeof needs, "never");
                else std::snprintf(needs, sizeof needs, "%.0f%%", need * 100.f);
                logf(VISE_LOG_INFO, "overkill: %s took %d of %d health on %s (%.0f%% counted, zone %.0f%%, needs %s) -> %s",
                     by, drop, t.max_health, part ? part->name : "unknown part", hit * 100.f, t.tr.dmg[zone] * 100.f, needs,
                     rolled_off ? "rolled off" : wanted ? "already gone" : spared_mortal ? "mortal hit -> bleed-out" : hurt ? "badly hurt" : "left intact");
            }
            if (hurt && now > 0 && g_cfg.fatal_cuts && g_cfg.dying && !burn_killed) {
                start_bleeding(h, spared_mortal ? "mortal hit" : "badly hurt", false, spared_mortal ? 3 : 2);
                if (g_cfg.arterial_bleeding) trauma::add_arterial_bleed(h, t.tr, zone, 0.55f);
            } else if (burn_killed && now > 0) {
                kill_now(h);
            }
            continue;
        }

        // Compute directional cut impulse + VFX vector, charred override for fire/blast, and submit!
        cut_push::Vec vfx_dir = hit_dir;
        const cut_push::Push push = is_partial_cut
                                        ? cut_push::Push{}
                                        : push_for(h, src, at, cut_part, blast && explosive,
                                                   has_blast_centre ? &blast_centre : nullptr, whole, hit, vfx_dir);
        vise::Vec3 vfx_pos = bpos;
        if (cut_part && cut_part != part) bone_position(h, cut_part->bone, vfx_pos);
        const bool charred = on_fire || t.tr.scorched || explosive;
        const uint32_t effect_hash = (g_cfg.partial_limb_damage && charred)
                                         ? game::kEffectCharred
                                         : game::kEffectDefault;
        const int result = game::submit(id, g_player_id, limbs, push, &vfx_pos, &vfx_dir, effect_hash);
        if (result == 1) {
            if (is_partial_cut) {
                t.mangled |= limbs;
                if (g_cfg.arterial_bleeding && !corpse) trauma::add_arterial_bleed(h, t.tr, zone, 0.65f);
                if (g_cfg.blood_pools) trauma::impact_splatters(h, at, vfx_dir, 2, 0.24f, true);
                if (g_cfg.partial_limb_damage && (on_fire || t.tr.scorched))
                    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_RENDER_SCORCHED, h, true);
            } else {
                t.cut |= limbs;
                t.tr.stage[zone] = 3;
                ++g_bursts;
                queue_aftermath(h, limbs, whole, now > 0 && !burn_killed);
                if (g_cfg.arterial_bleeding && !corpse && !whole && !(limbs & kHeadMask))
                    trauma::add_arterial_bleed(h, t.tr, zone, 0.85f);
                if (g_cfg.blood_pools) {
                    trauma::impact_splatters(h, at, vfx_dir, whole ? 4 : 2, whole ? 0.34f : 0.26f, true);
                    if (corpse) trauma::corpse_blood_lake(h, t.tr, at);
                }
                if (g_cfg.partial_limb_damage && (on_fire || t.tr.scorched || (explosive && whole)))
                    g_inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_RENDER_SCORCHED, h, true);
            }
        }
        if (burn_killed && now > 0) kill_now(h);
        if (g_cfg.log)
            logf(result >= 0 ? VISE_LOG_INFO : VISE_LOG_WARN, "overkill: %s took %d of %d health (%.0f%% counted, bone 0x%08X) -> %s %s: %s",
                 by, drop, t.max_health, hit * 100.f, raw_bone, what,
                 is_partial_cut ? "(partial fracture)" : whole ? "" : cut_push::drops(push) ? "drops" : "launched",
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
void upgrade_stock_tuning()
{
    // Earlier versions could persist the entire preset as overrides. Require
    // every row to match the old generated text before replacing anything.
    if (g_tune.mode != ModeWeapon) return;
    const auto style = static_cast<Style>(std::clamp(g_cfg.weapon_preset, 0, 2));
    auto matches = [](const std::string& key, const Tune& expected) {
        char saved[512];
        os::ini_read(g_section, key.c_str(), "", saved, sizeof saved, g_ini);
        return tune_text(expected, true) == saved;
    };
    for (int t = 0; t < kTypes; ++t)
        if (!matches(type_key(t), class_tune(kTypeClass[t], style, t, true))) return;
    for (int w = 0; w < kWeaponCount; ++w) {
        const auto& weapon = kWeapons[w];
        auto expected = class_tune(weapon.cls, style, weapon.type, true);
        expected.own = weapon.cls != kTypeClass[weapon.type];
        if (!matches(weapon_key(w), expected)) return;
    }
    apply_style(style);
}

// The tuning: Tuning, Simple, Type.<type>, Weapon.<weapon>. Missing keys get the selected base style
// (default weapon tuning when RealisticWeapons=false, Realistic Weapons when true); a missing Simple is made from
// 1.0's per-part keys (Cut<Part>, PartThresholds, HealthShare).
void read_tuning()
{
    char v[512];
    apply_style(static_cast<Style>(std::clamp(g_cfg.weapon_preset, 0, 2)));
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
    g_cfg.block_vanilla_cuts = read_bool("BlockVanillaCuts", d.block_vanilla_cuts);
    g_cfg.melee_dismember = read_bool("MeleeDismember", d.melee_dismember);
    g_cfg.blade_dismember = read_bool("BladeDismember", d.blade_dismember);
    {
        char pv[32];
        os::ini_read(g_section, "WeaponPreset", "", pv, sizeof pv, g_ini);
        int preset = -1;
        for (int i = 0; i < 3; ++i)
            if (pv[0] && os::same_text(pv, kPresetKeys[i])) preset = i;
        if (preset < 0 && pv[0] && os::same_text(pv, "Rockstar")) preset = 1; // legacy upstream preset name alias
        if (preset < 0) {
            // Backward compatibility with 1.1.x overkill.ini (RealisticWeapons=true -> Realistic, false -> Balanced).
            preset = read_bool("RealisticWeapons", d.realistic_weapons) ? 0 : d.weapon_preset;
        }
        g_cfg.weapon_preset = std::clamp(preset, 0, 2);
        g_cfg.realistic_weapons = (g_cfg.weapon_preset == 0);
    }
    g_cfg.dismember_chance = read_float("DismemberChance", d.dismember_chance, 0.f, 100.f);
    g_cfg.damage_threshold_scale = read_float("DamageThresholdScale", d.damage_threshold_scale, 0.25f, 3.f);
    g_cfg.locational_trauma = read_bool("LocationalTrauma", d.locational_trauma);
    g_cfg.accumulative_dismember = read_bool("AccumulativeDismember", d.accumulative_dismember);
    g_cfg.partial_limb_damage = read_bool("PartialLimbDamage", d.partial_limb_damage);
    g_cfg.arterial_bleeding = read_bool("ArterialBleeding", d.arterial_bleeding);
    g_cfg.functional_maiming = read_bool("FunctionalMaiming", d.functional_maiming);
    g_cfg.mortal_hits_only = read_bool("MortalHitsOnly", d.mortal_hits_only);
    g_cfg.shot_disarms = read_bool("ShotDisarms", d.shot_disarms);
    g_cfg.near_miss_stumbles = read_bool("NearMissStumbles", d.near_miss_stumbles);
    g_cfg.armour_protection = read_bool("ArmourProtection", d.armour_protection);
    g_cfg.kill_pulse = read_bool("KillPulse", d.kill_pulse);
    g_cfg.kill_audio = read_bool("KillAudio", d.kill_audio);
    g_cfg.animal_dismember = read_bool("AnimalDismember", d.animal_dismember);
    g_cfg.gore_seconds = read_float("GoreSeconds", d.gore_seconds, 0.f, 600.f);
    g_cfg.bullet_impact_scale = read_float("BulletImpactScale", d.bullet_impact_scale, 1.f, 3.f);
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
    g_cfg.burn_seconds = read_float("BurnSeconds", d.burn_seconds, 0.f, kBurnMaxSeconds);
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
void (*g_on_host_preset_synced)(int) = nullptr;
std::atomic<int> g_pending_preset{-1}; // -1: none, 0: Realistic, 1: Balanced, 2: Overkill (applied on game thread)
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
    w("BlockVanillaCuts", g_cfg.block_vanilla_cuts ? "true" : "false");
    w("MeleeDismember", g_cfg.melee_dismember ? "true" : "false");
    w("BladeDismember", g_cfg.blade_dismember ? "true" : "false");
    w("WeaponPreset", kPresetKeys[std::clamp(g_cfg.weapon_preset, 0, 2)]);
    w("RealisticWeapons", g_cfg.weapon_preset == 0 ? "true" : "false");
    f("DismemberChance", g_cfg.dismember_chance);
    f("DamageThresholdScale", g_cfg.damage_threshold_scale);
    w("LocationalTrauma", g_cfg.locational_trauma ? "true" : "false");
    w("AccumulativeDismember", g_cfg.accumulative_dismember ? "true" : "false");
    w("PartialLimbDamage", g_cfg.partial_limb_damage ? "true" : "false");
    w("ArterialBleeding", g_cfg.arterial_bleeding ? "true" : "false");
    w("FunctionalMaiming", g_cfg.functional_maiming ? "true" : "false");
    w("MortalHitsOnly", g_cfg.mortal_hits_only ? "true" : "false");
    w("ShotDisarms", g_cfg.shot_disarms ? "true" : "false");
    w("NearMissStumbles", g_cfg.near_miss_stumbles ? "true" : "false");
    w("ArmourProtection", g_cfg.armour_protection ? "true" : "false");
    w("KillPulse", g_cfg.kill_pulse ? "true" : "false");
    w("KillAudio", g_cfg.kill_audio ? "true" : "false");
    w("AnimalDismember", g_cfg.animal_dismember ? "true" : "false");
    f("GoreSeconds", g_cfg.gore_seconds);
    f("BulletImpactScale", g_cfg.bullet_impact_scale);
    w("SeamlessSlowMo", g_cfg.seamless_slowmo ? "true" : "false");
    f("SeamlessSlowMoChance", g_cfg.seamless_slowmo_chance);
    w("KeepCorpses", g_cfg.keep_corpses ? "true" : "false");
    f("CorpseSeconds", g_cfg.corpse_seconds);
    f("MaxCorpses", g_cfg.max_corpses);
    f("ExplosionRadius", g_cfg.explosion_radius);
    f("DirectBlastRadius", g_cfg.burst_radius);
    w("FatalCuts", g_cfg.fatal_cuts ? "true" : "false");
    f("BleedOutSeconds", g_cfg.bleed_seconds);
    f("BurnSeconds", g_cfg.burn_seconds);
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
// Switches between Realistic (0), Balanced (1), and Overkill (2) weapon presets live; returns true when persisted.
inline bool apply_weapon_preset(int preset, bool persist)
{
    preset = std::clamp(preset, 0, 2);
    const ConfigText before = persist ? config_text() : ConfigText{};
    g_cfg.weapon_preset = preset;
    g_cfg.realistic_weapons = (preset == 0);
    apply_style(static_cast<Style>(preset));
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
    if (g_cfg.weapon_preset != before.weapon_preset) {
        // Changing WeaponPreset by hand resets the saved Type.*/Weapon.* keys to the chosen preset.
        apply_weapon_preset(g_cfg.weapon_preset, true);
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
        char sec[24], v[8];
        std::snprintf(sec, sizeof sec, "preset%d", slot + 1);
        os::ini_read(sec, "Saved", "", v, sizeof v, g_ini);
        g_preset_known[slot] = v[0] != 0;
    }
    return g_preset_known[slot] == 1;
}
void save_preset(int slot)
{
    char sec[24];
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
    char sec[24];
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
           DismemberChance, ThresholdScale, LocationalTrauma, AccumulativeDismember, PartialLimbDamage,
           ArterialBleeding, FunctionalMaiming, MortalHitsOnly, ShotDisarms, NearMissStumbles, ArmourProtection, KillPulse, KillAudio,
           AnimalDismember, GoreSeconds, BulletImpactScale,
           BurnSeconds, SeamlessSlowMo, SurviveSmall, SurviveLarge, Dying,
           Spare, SpareStory, Blood, Logging, IniMode,
           KillCam, CamRange, SlowSpeed, Cooldown, CamKind, CamFirst, CamLast = CamFirst + 5 * 5 - 1, CamMore, AdvLongFrom, AdvHold, AdvFreeze, AdvFly,
           TMode, TType, TWeapon, TOwn, TCut, TPartFirst, TPartLast = TPartFirst + kTuneParts - 1, TFallTo, TFallFrom, TFallMin,
           TChance, TuneRealism, TuneBalanced, TuneOverkill, PresetSlot, PresetFirst, PresetLast = PresetFirst + 2 * kPresets - 1, Count };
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
    return row >= KillCam && row <= AdvFly ? cam_page_id : row >= TMode && row <= TChance ? tune_page_id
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
    case LocationalTrauma: return &g_cfg.locational_trauma;
    case AccumulativeDismember: return &g_cfg.accumulative_dismember;
    case PartialLimbDamage: return &g_cfg.partial_limb_damage;
    case ArterialBleeding: return &g_cfg.arterial_bleeding;
    case FunctionalMaiming: return &g_cfg.functional_maiming;
    case MortalHitsOnly: return &g_cfg.mortal_hits_only;
    case ShotDisarms: return &g_cfg.shot_disarms;
    case NearMissStumbles: return &g_cfg.near_miss_stumbles;
    case ArmourProtection: return &g_cfg.armour_protection;
    case KillPulse: return &g_cfg.kill_pulse;
    case KillAudio: return &g_cfg.kill_audio;
    case AnimalDismember: return &g_cfg.animal_dismember;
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
    l[LocationalTrauma] = "Locational trauma staging (per-zone wounds)";
    if (g_cfg.locational_trauma) {
        l[AccumulativeDismember] = "   Accumulative limb severing (repeated hits)";
        l[PartialLimbDamage] = "   Compound fractures, head blasts & charred limbs";
        l[ArterialBleeding] = "   Arterial bleeding, splatters & blood trails";
        l[FunctionalMaiming] = "   Functional maiming (disarms, crippling & flinches)";
    }
    l[MortalHitsOnly] = "Head & heart only instant kills";
    l[ShotDisarms] = "Animated hand-shot disarms";
    l[NearMissStumbles] = "Near-miss stumbles";
    l[ArmourProtection] = "Armour absorbs trauma";
    l[KillPulse] = "Crimson kill pulse";
    l[KillAudio] = "Kill Cam impact audio";
    l[AnimalDismember] = "Animal attack dismemberment";
    if (g_cfg.gore_seconds > 0.f) std::snprintf(b, sizeof b, "Loose gore lifetime: %.0f s (press to change)", g_cfg.gore_seconds);
    else std::snprintf(b, sizeof b, "Loose gore lifetime: vanilla (press to change)");
    l[GoreSeconds] = b;
    std::snprintf(b, sizeof b, "Bullet impact blood scale: %.2gx (press to change)", g_cfg.bullet_impact_scale);
    l[BulletImpactScale] = b;
    if (g_cfg.burn_seconds > 0.f) std::snprintf(b, sizeof b, "Burn death duration: %.0f s (press to change)", g_cfg.burn_seconds);
    else std::snprintf(b, sizeof b, "Burn death duration: vanilla (press to change)");
    l[BurnSeconds] = b;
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
        std::snprintf(b, sizeof b, "   Cut chance on qualifying hit: %.0f%% (press to change)", t.chance * 100);
        l[TChance] = b;
    }
    l[TuneRealism] = "Load Realistic preset (strict calibers)";
    l[TuneBalanced] = "Load Balanced preset (default)";
    l[TuneOverkill] = "Load Overkill preset (maximum carnage)";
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
    case Enabled: return "Master switch for Brutal Overkill dismemberment, bleed-out, and kill slow motion.";
    case Dismemberment: return "Turn off to disable limb and explosion dismemberment while keeping kill slow motion.";
    case MeleeDismember: return "Off stops pistol-whips and punches from blowing off heads.";
    case BladeDismember: return "Allow knives and bladed weapons to sever limbs.";
    case DismemberChance: return "Global chance for qualifying hits to sever a limb. Each press steps through 0, 10, 25, 50, 75, 90 and 100%.";
    case ThresholdScale: return "Multiplier on all body-part damage thresholds: higher requires heavier hits. Each press steps through x0.25 to x3.";
    case LocationalTrauma: return "Track per-zone damage across head, torso, arms and legs: layered wound decals, directional blood splatters, and trauma escalation.";
    case AccumulativeDismember: return "Repeated hits to the same limb build trauma until it fractures and finally severs, even when no single shot clears the threshold.";
    case PartialLimbDamage: return "Enable engine compound-fracture mangled limbs (non-fatal bone breaks), explosive head obliteration, and charred fire/blast gore.";
    case ArterialBleeding: return "Attach bone-tracked arterial bleed wounds, directional exit blood splatters, and crawling blood drag trails.";
    case FunctionalMaiming: return "Heavy arm trauma disarms enemies and ruins aim; leg trauma cripples movement and extends knockdowns; head hits knock props off.";
    case MortalHitsOnly: return "Only head and heart shots kill instantly; other lethal shots drop victims alive to scream and bleed out.";
    case ShotDisarms: return "Let armed enemies lose one-handed or last weapons when shot. Raises the disarm chance to at least 80%.";
    case NearMissStumbles: return "Raise the chance of armed enemies stumbling when shot at to at least 50%. The title controls the cooldown.";
    case ArmourProtection: return "Intact armour reduces firearm trauma on the covered zone and blocks fractures and severing there.";
    case KillPulse: return "Brief red lens effect on Kill Cam and seamless slow-mo. Yields to existing grading.";
    case KillAudio: return "Play the built-in head or body cue when Kill Cam or seamless slow-mo starts.";
    case AnimalDismember: return "Predators (alligators, cougars, dogs) tear off grabbed limbs when they shake or release.";
    case GoreSeconds: return "How long loose gore pieces (fingers, bones, skull, brain, eyes) remain on the ground before fading (0 = vanilla, up to 600 s).";
    case BulletImpactScale: return "Multiplier on the engine's bullet impact blood mist and spray scale (1.0x to 3.0x).";
    case BurnSeconds: return "Seconds burning NPCs stay alive before dying while preserving fire panic AI (0 = vanilla ~3-4 s, max 13 s engine cap).";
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
    case TChance: return "Chance that a hit meeting this weapon's damage threshold severs the limb (composes with Dismemberment chance). Steps 0% to 100%.";
    case TuneRealism: return "Realistic preset: strict per-caliber physics (handguns/SMGs rarely sever; heavy rifles, close shotguns, and blasts do).";
    case TuneBalanced: return "Balanced preset (default): punchy, balanced dismemberment tuned to the title's weapons.";
    case TuneOverkill: return "Overkill preset: aggressive limb tearing across almost all calibers and heavy melee.";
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
        if (now->submenu(page_id, "Brutal Overkill", "Configurable dismemberment, realistic weapon presets, and seamless kill slow-mo.", &page) == VISE_OK &&
            now->submenu(cam_page_id, "Brutal Overkill: Kill cam", "Slow motion and a camera on your kills: which kills, basic or advanced, how often and how long.", &cam_page) == VISE_OK &&
            now->submenu(tune_page_id, "Brutal Overkill: Weapons and gore", "What it takes to cut, per weapon type and per weapon: each body part, range falloff, and whether limbs drop or fly.", &tune_page) == VISE_OK &&
            now->submenu(presets_page_id, "Brutal Overkill: Presets", "Load the built-in Realistic Weapons or default weapon tuning, or save all your Overkill settings to a preset slot and load them back.", &presets_page) == VISE_OK) {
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
        else if (row == TChance) {
            Tune& t = edit_target();
            if (t.chance >= .99f) t.chance = 0;
            else cycle(t.chance, {0.f, .1f, .2f, .3f, .4f, .5f, .6f, .7f, .8f, .9f, 1.f});
        }
        else if (row == TuneRealism || row == TuneBalanced || row == TuneOverkill) {
            const int preset = row == TuneRealism ? 0 : row == TuneBalanced ? 1 : 2;
            g_cfg.weapon_preset = preset;
            g_cfg.realistic_weapons = (preset == 0);
            apply_style(static_cast<Style>(preset));
            if (g_cfg.log) logf(VISE_LOG_INFO, "overkill: loaded the %s weapon preset", kPresetKeys[preset]);
        }
        else if (row == GoreSeconds) {
            if (g_cfg.gore_seconds >= 599.f) g_cfg.gore_seconds = 0.f;
            else cycle(g_cfg.gore_seconds, {0.f, 30.f, 60.f, 120.f, 240.f, 420.f, 600.f});
        }
        else if (row == BulletImpactScale) {
            cycle(g_cfg.bullet_impact_scale, {1.f, 1.25f, 1.5f, 1.75f, 2.f, 2.5f, 3.f});
        }
        else if (row == BurnSeconds) {
            if (g_cfg.burn_seconds >= 12.9f) g_cfg.burn_seconds = 0.f;
            else cycle(g_cfg.burn_seconds, {0.f, 4.f, 6.f, 8.f, 10.f, 12.f, 13.f});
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
    api->add_link(c, root, "Overkill: Presets", "Load the built-in Realistic Weapons or default weapon tuning, or save all your Overkill settings to a preset slot and load them back.", presets);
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
             "Every weapon has its own damage needed to take off each body part. Start from one of the three built-in presets. "
             "You can fine-tune single weapons later on the Overkill: Weapons and gore page.",
             {TuneBalanced, TuneRealism, TuneOverkill, TMode}},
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
    if (r == TuneBalanced || r == TuneRealism || r == TuneOverkill) {
        flash = r == TuneRealism ? "Realistic preset loaded" : r == TuneBalanced ? "Balanced preset loaded" : "Overkill preset loaded";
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
    cut_push::Vec bdir{};
    if (attacker.valid() && g_inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, attacker)) {
        const auto from = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, attacker, true);
        bdir = cut_push::minus(flat3(at), flat3(from));
    }
    const cut_push::Push bpush = cut_push::make(bdir, whole ? 6.f : 4.f, .2f);
    const int result = game::submit(id, by, limbs, bpush, &at, &bdir);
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
    upgrade_stock_tuning();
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
    logf(VISE_LOG_INFO, "%s %s: dismemberment signatures verified; preset=%s tuning=%s trauma=%d mortal=%d kill_cam=%d dying=%d",
         who, kVersion, kPresetKeys[std::clamp(g_cfg.weapon_preset, 0, 2)], kModeKeys[g_tune.mode],
         g_cfg.locational_trauma, g_cfg.mortal_hits_only, g_cfg.kill_cam, g_cfg.dying);
    return true;
}

enum NativeGoreMode { NgOff, NgEnable, NgBlock };
NativeGoreMode g_ng_mode = NgOff;
bool g_ng_limbs = false, g_ng_late = false;
float g_ng_chance = -1.f;

inline void tick(double dt)
{
    if (!g_started) return;
    g_time += dt;
    if (std::isfinite(dt) && dt > 0.0) g_last_dt = std::clamp(dt, 0.001, 0.5);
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
        // The game's own gore switches follow Enabled/Dismemberment on the game thread:
        //  - Enabled && Dismemberment: unlock FullLimbs / PostMortem and hold gunshot roll at near-zero so our tuning rules.
        //  - Enabled && !Dismemberment && BlockVanillaCuts: block the game's own bullet & forced cuts too.
        //  - Enabled && !Dismemberment && !BlockVanillaCuts (or !Enabled / deferring): restore stock bytes so external
        //    gore mods (e.g. Enhanced Gore) run completely unhindered.
        const NativeGoreMode want = (!g_deferring && g_cfg.enabled && game::available)
                                        ? (g_cfg.dismemberment ? NgEnable : (g_cfg.block_vanilla_cuts ? NgBlock : NgOff))
                                        : NgOff;
        const bool changed = want != g_ng_mode ||
                             (want == NgEnable && (g_ng_chance != bullet_roll() || g_ng_limbs != g_cfg.full_limbs || g_ng_late != g_cfg.post_mortem));
        if (changed) {
            if (g_ng_mode != NgOff) native_gore::disable();
            g_ng_mode = want;
            if (want == NgEnable) {
                g_ng_limbs = g_cfg.full_limbs;
                g_ng_late = g_cfg.post_mortem;
                g_ng_chance = bullet_roll();
                native_gore::enable(g_ng_limbs, g_ng_late, g_ng_chance);
            } else if (want == NgBlock) {
                g_ng_chance = -1.f;
                native_gore::block();
            } else {
                g_ng_chance = -1.f;
            }
        }
    }
    if (g_deferring) { restore_reactions(); kill_effects::update(false); return; }
    {
        const int pending_preset = g_pending_preset.exchange(-1, std::memory_order_acq_rel);
        if (pending_preset >= 0 && pending_preset <= 2) {
            if (pending_preset != g_cfg.weapon_preset &&
                apply_weapon_preset(pending_preset, true) && g_on_host_preset_synced) {
                g_on_host_preset_synced(pending_preset);
            }
        }
    }
    menu::tick();
#ifdef _WIN32
    kero::sync();
    guide::tick();
#endif
    if (!g_cfg.enabled || !game::available) {
        restore_reactions();
        release_burn_all();
        mortal_hook::disable();
        loose_gore::stop();
        trauma::sync_impact_scale(false);
        slowmo::stop();
        fine_time::sync_idle();
        corpses::release_all();
        return;
    }
    if (g_cfg.mortal_hits_only && g_cfg.fatal_cuts && g_cfg.dying) mortal_hook::enable();
    else mortal_hook::disable();
    loose_gore::tick();
    trauma::sync_impact_scale(true);
    slowmo::tick();
    corpses::tick();
    pool_budget = 20;
    aftermath_tick();
    scan();
    grip_tick();
    leave_downed_tick();
    bleed_tick(); // runs after scan() so wounded survivors aren't healed back before scan reads their HP drop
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
    restore_reactions();
    release_burn_all();
    mortal_hook::disable();
    loose_gore::stop();
    trauma::sync_impact_scale(false);
    native_gore::disable();
    g_ng_mode = NgOff;
    g_ng_chance = -1.f;
    slowmo::stop();
    kill_effects::modifier = -1; // No more retries after shutdown.
    corpses::release_all();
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
    g_pending_preset.store(-1, std::memory_order_release);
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
