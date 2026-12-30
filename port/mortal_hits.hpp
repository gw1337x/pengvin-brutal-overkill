// Head & heart only instant kills (cherry-picked from WinterMeat's Overkill VI 2.0.0, GPL-3.0-only;
// Linux ms_abi & lock-free thread-safety fixes for PengVIn).
//
// A hit that would kill, but not in the head or the heart, leaves its victim alive for a moment so they drop
// screaming into the dying/bleed-out state. The game evaluates health minus damage at 0x026D3470 on worker threads;
// a small near trampoline invokes our ms_abi callback `on_hit` and returns the effective damage.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace mortal {

constexpr uint32_t kHoldMs = 5000;  // from the first spared hit, only head/heart kills for this long
constexpr float kLeft = 40.f;       // health left to bleed out from (less if they had less)
constexpr uint32_t kSlots = 2048;   // peds the game can hold at once

struct Slot {
    // Latest damage request's timestamp and ammo hash, published as one value.
    std::atomic<uint64_t> ammo{0};
    std::atomic<uint32_t> may{0};     // may be spared
    std::atomic<uint32_t> first{0};   // when they first were (ms, never 0), or 0
    std::atomic<uint32_t> pending{0}; // spared since the scan last looked
    std::atomic<uint32_t> bone{0}, weapon{0}, judged{0};
};
inline Slot slots[kSlots];

constexpr bool rubber(uint32_t ammo)
{
    // The damage request uses per-weapon definitions. Inventory natives can instead
    // return the shared pistol, rifle, sniper and beanbag item IDs.
    switch (ammo) {
    case 0xC2A7045Au: case 0x30240037u: case 0x8328416Bu: case 0x3DF292D0u:
    case 0x3EE9E34Bu: case 0x35D5873Du: case 0x89F1C0E4u:
    case 0xBE7C7409u: case 0xC06E6970u: case 0xCEB9DB02u: return true;
    default: return false;
    }
}

inline uint32_t take_ammo(uint32_t slot, uint32_t ms)
{
    if (slot >= kSlots) return 0;
    const uint64_t sample = slots[slot].ammo.exchange(0, std::memory_order_acq_rel);
    return ms - uint32_t(sample >> 32) <= 250 ? uint32_t(sample) : 0;
}

inline bool kills(float health, float damage) { return health > 0.f && !(health - damage >= .0001f); }

inline float weigh(Slot& s, uint32_t ms, bool vital, float health, float damage, uint32_t bone = 0, uint32_t weapon = 0)
{
    if (!s.may.load(std::memory_order_acquire)) return damage;
    s.bone.store(bone, std::memory_order_relaxed);
    s.weapon.store(weapon, std::memory_order_relaxed);
    s.judged.store(1, std::memory_order_relaxed);
    if (vital) return damage;
    uint32_t first = s.first.load(std::memory_order_acquire);
    if (!first && s.first.compare_exchange_strong(first, ms ? ms : 1)) first = ms ? ms : 1;
    if (int32_t(ms - first) > int32_t(kHoldMs)) return damage;
    s.pending.store(1, std::memory_order_release);
    return health - (std::min)(kLeft, (std::max)(health - 1.f, health * .5f));
}

inline void forget(uint32_t slot)
{
    if (slot >= kSlots) return;
    Slot& s = slots[slot];
    s.may.store(0, std::memory_order_release);
    s.ammo.store(0, std::memory_order_relaxed);
    s.first.store(0, std::memory_order_relaxed);
    s.pending.store(0, std::memory_order_relaxed);
    s.judged.store(0, std::memory_order_relaxed);
}

inline void forbid(uint32_t slot)
{
    if (slot < kSlots) slots[slot].may.store(0, std::memory_order_release);
}

inline void allow(uint32_t slot, bool may, bool bleeding, uint32_t ms)
{
    if (slot >= kSlots) return;
    Slot& s = slots[slot];
    if (const uint32_t first = s.first.load(std::memory_order_acquire);
        first && !bleeding && int32_t(ms - first) > int32_t(kHoldMs))
        s.first.store(0, std::memory_order_relaxed);
    s.may.store(may ? 1u : 0u, std::memory_order_release);
}

inline bool take(uint32_t slot)
{
    return slot < kSlots && slots[slot].pending.exchange(0, std::memory_order_acq_rel) != 0;
}

// At 0x026D3470: rbp=ped, r13=result, r15=hit, xmm6=health, [rsp+4Ch]=damage.
// Calls `hook` using Windows x64 ABI (on Linux, `hook` MUST be declared with __attribute__((ms_abi)) so
// rcx/rdx/xmm2/xmm3/[rsp+28h] and non-volatiles rdi/rsi/xmm6..xmm15 match cleanly!).
constexpr size_t kStubSize = 80;
inline void build(uint8_t (&code)[kStubSize], uint64_t hook, uint64_t back)
{
    constexpr uint8_t body[] = {
        0x48, 0x89, 0xE9,                   // mov rcx, rbp
        0x4C, 0x89, 0xEA,                   // mov rdx, r13
        0xC5, 0xF8, 0x28, 0xD6,             // vmovaps xmm2, xmm6
        0xC5, 0xFA, 0x10, 0x5C, 0x24, 0x4C, // vmovss xmm3, [rsp+4Ch]
        0x48, 0x83, 0xEC, 0x30,             // sub rsp, 30h
        0x4C, 0x89, 0x7C, 0x24, 0x20,       // mov [rsp+20h], r15
        0xFF, 0x15, 0x1D, 0, 0, 0,          // call [rip+0x1D] -> +60 (&hook)
        0x48, 0x83, 0xC4, 0x30,             // add rsp, 30h
        0xC5, 0xFA, 0x11, 0x44, 0x24, 0x4C, // vmovss [rsp+4Ch], xmm0
        0xC5, 0x7A, 0x10, 0x4C, 0x24, 0x4C, // vmovss xmm9, [rsp+4Ch]
        0xFF, 0x25, 0x0F, 0, 0, 0,          // jmp [rip+0x0F] -> +68 (&back)
    };
    static_assert(sizeof body == 53);
    std::memset(code, 0xCC, sizeof code);
    std::memcpy(code, body, sizeof body);
    std::memcpy(code + 60, &hook, 8);
    std::memcpy(code + 68, &back, 8);
}

} // namespace mortal
