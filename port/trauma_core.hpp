// Dead Island 2-inspired locational trauma, blood VFX, functional maiming, and blood-trail system
// for Brutal Overkill 1.2.0 (GPL-3.0-only). Included inside namespace overkill.
//
// Zero overlap with standalone Brutal Combat:
//   - Never touches SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE(MELEE), melee ADF_* flags, or melee hit-stop.
//   - Unarmed and blunt melee hits skip arterial bleed-out, bone bleeding, and trauma escalation
//     unless MeleeDismember is enabled.
#pragma once

namespace trauma {

enum Zone : int { ZHead, ZTorso, ZLArm, ZRArm, ZLLeg, ZRLeg, kZones };

// Verified 1.0.2.1 vfxbloodinfo damage pack hashes (APPLY_PED_DAMAGE_PACK).
constexpr uint32_t kPackHeadNeck = 0xCE0CA3B7u;
constexpr uint32_t kPackLeftChest = 0xDF2265B3u;
constexpr uint32_t kPackRightChest = 0xFCAB007Bu;
constexpr uint32_t kPackLeftArm = 0xB07D2348u;
constexpr uint32_t kPackRightArm = 0xCF08606Eu;
constexpr uint32_t kPackLeftLeg = 0x670BF1B6u;
constexpr uint32_t kPackRightLeg = 0xF54F8E33u;

// Verified 1.0.2.1 bone tag IDs for _SET_BLEEDING_WOUND_EFFECT_ON_PED (Skeleton_TryFindBoneIndex).
constexpr uint32_t kBoneTagHead = 0x796Eu;       // SKEL_Head
constexpr uint32_t kBoneTagSpine3 = 0x60F2u;     // SKEL_Spine3
constexpr uint32_t kBoneTagLUpperArm = 0xB1C5u;  // SKEL_L_UpperArm
constexpr uint32_t kBoneTagRUpperArm = 0x9D4Du;  // SKEL_R_UpperArm
constexpr uint32_t kBoneTagLThigh = 0xE39Fu;     // SKEL_L_Thigh
constexpr uint32_t kBoneTagRThigh = 0xCA72u;     // SKEL_R_Thigh

struct PedTrauma {
    float dmg[kZones]{};         // accumulated trauma per zone (0..2+)
    uint8_t stage[kZones]{};     // 0 intact, 1 wounded, 2 mangled/maimed, 3 severed
    uint8_t pack_hits[kZones]{}; // damage pack applications per zone (capped to avoid decal spam)
    uint8_t torso_blasts = 0;    // point-blank heavy torso blasts for adjacent limb/corpse spillover
    double last_pack[kZones]{};
    float bleed_intensity = 0.f; // active _SET_BLEEDING_WOUND_EFFECT_ON_PED intensity (0..1)
    bool bleeding_set = false;
    bool disarmed = false;
    bool crippled = false;
    bool prop_knocked = false;
    bool scorched = false;       // ped was on fire / charred: keep using charred gore variants
    double last_splat = -100.0;
    double last_corpse_pool = -100.0;
    double last_flinch = -100.0;
    double last_trail = -100.0;
    vise::Vec3 last_trail_pos{};
    bool has_trail_pos = false;
};

inline Zone zone_of_limb(int limb)
{
    if (limb == game::Head || limb == game::HeadBlast) return ZHead;
    if (limb >= game::LHand && limb <= game::LUpperArm) return ZLArm;
    if (limb >= game::RHand && limb <= game::RUpperArm) return ZRArm;
    if (limb >= game::LFoot && limb <= game::LThigh) return ZLLeg;
    if (limb >= game::RFoot && limb <= game::RThigh) return ZRLeg;
    if (limb == game::LUpperArmPartial || limb == game::LForearmPartial) return ZLArm;
    if (limb == game::RUpperArmPartial || limb == game::RForearmPartial) return ZRArm;
    if (limb == game::LThighPartial || limb == game::LCalfPartial) return ZLLeg;
    if (limb == game::RThighPartial || limb == game::RCalfPartial) return ZRLeg;
    return ZTorso;
}


// Slot order is outfit-dependent. Match each installed definition's bone to the
// trauma zones rather than treating the zone enum as engine armour indices.
inline int armour_zone(uint32_t bone)
{
    if (const auto* part = part_of(bone)) return zone_of_limb(part->limb);
    switch (bone) {
    case kBoneTagHead: return ZHead;
    case kBoneTagSpine3: return ZTorso;
    case kBoneTagLUpperArm: return ZLArm;
    case kBoneTagRUpperArm: return ZRArm;
    case kBoneTagLThigh: return ZLLeg;
    case kBoneTagRThigh: return ZRLeg;
    default: return -1;
    }
}

inline uint32_t protected_zones(const vise::NativeHandle& h, uintptr_t entity)
{
    uint32_t mask = 0;
#ifndef _WIN32
    if (!g_cfg.armour_protection || !pengvin::host || pengvin::host->title_timestamp != 1794606036u) return 0;
    uint32_t id = 0;
    if (!rd(entity + 0x9c, id) || (id & 0x3e0000u) != 0x60000u) return 0;
    for (int i = 0; i < 6; ++i) {
        const float hp = g_inv.call<float>(vise::natives::PED::_GET_PED_ARMOUR_ON_BODY_PART, h, i);
        if (!std::isfinite(hp) || hp <= 0.f) continue;
        uint64_t slot = 0;
        uintptr_t definition = 0;
        uint32_t bone = 0;
        if (os::call_game(g_base + 0x02B84B60, slot, id, i) && slot > 0x10000 &&
            rd(slot + 0x10, definition) && definition > 0x10000 &&
            rd(definition + 4, bone)) {
            const int zone = armour_zone(bone);
            if (zone >= 0) mask |= 1u << zone;
        }
    }
#endif
    return mask;
}

inline uint64_t filter_cuts(uint64_t cuts, uint32_t protected_mask)
{
    if (protected_mask && cuts) {
        for (int i = game::Head; i <= game::RCalfPartial; ++i)
            if (protected_mask & (1u << zone_of_limb(i))) cuts &= ~(1ull << i);
    }
    return cuts;
}

inline uint32_t pack_for_zone(Zone z, float roll)
{
    switch (z) {
    case ZHead: return kPackHeadNeck;
    case ZLArm: return kPackLeftArm;
    case ZRArm: return kPackRightArm;
    case ZLLeg: return kPackLeftLeg;
    case ZRLeg: return kPackRightLeg;
    default: return roll < .5f ? kPackLeftChest : kPackRightChest;
    }
}

inline uint32_t bleed_bone_tag(Zone z)
{
    switch (z) {
    case ZHead: return kBoneTagHead;
    case ZLArm: return kBoneTagLUpperArm;
    case ZRArm: return kBoneTagRUpperArm;
    case ZLLeg: return kBoneTagLThigh;
    case ZRLeg: return kBoneTagRThigh;
    default: return kBoneTagSpine3;
    }
}

// Engine partial/compound-fracture bit (15..22) for a full limb bit (3..14), or -1 for head/torso.
inline int partial_bit_for(int limb)
{
    switch (limb) {
    case game::LHand: case game::LForearm: return game::LForearmPartial;
    case game::LUpperArm: return game::LUpperArmPartial;
    case game::RHand: case game::RForearm: return game::RForearmPartial;
    case game::RUpperArm: return game::RUpperArmPartial;
    case game::LFoot: case game::LCalf: return game::LCalfPartial;
    case game::LThigh: return game::LThighPartial;
    case game::RFoot: case game::RCalf: return game::RCalfPartial;
    case game::RThigh: return game::RThighPartial;
    default: return -1;
    }
}

// Weapon-class trauma buildup multiplier (blades & shotguns shred faster; pistols build cleanly over 2-3 hits).
inline float buildup_scale(int wtype, int weapon_idx)
{
    switch (wtype) {
    case TBlade: return (weapon_idx >= 0 && kWeapons[weapon_idx].cls == PcHeavyBlade) ? 1.65f : 1.35f;
    case TShotgun: return 1.60f;
    case TSniper: case TMg: return 1.40f;
    case TRifle: case TRepeater: case TRevolver: return 1.20f;
    case TPistol: case TCompactSmg: case TSmg: return 0.95f;
    case TExplosion: case TLauncher: case TThrown: return 1.80f;
    case TVehicle: return 1.30f;
    default: return 0.85f;
    }
}

// Head destruction bit selector: Bit 0 = clean decap / standard headshot, Bit 1 = heavy obliteration / head blast.
inline int head_bit_for(int wtype, int weapon_idx, bool blast)
{
    if (!g_cfg.partial_limb_damage) return game::Head;
    if (blast || wtype == TExplosion || wtype == TLauncher || wtype == TThrown || wtype == TShotgun ||
        wtype == TBlunt || wtype == TVehicle)
        return game::HeadBlast;
    if (weapon_idx >= 0) {
        const PClass c = kWeapons[weapon_idx].cls;
        if (c == PcFifty || c == PcFull || c == PcBuck || c == PcSawn || c == PcLongBuck || c == PcHeavyBlunt)
            return game::HeadBlast;
    }
    return game::Head;
}

// Fixed-size static floor blood splatter (growRate = 0.0f so it does not consume an active growing pool slot).
inline void static_splat(const vise::Vec3& floor_pos, float size)
{
    if (!reserve_pool()) return;
    const float s = std::clamp(size, 0.08f, 0.42f);
    // 1.0.2.1 ABI: 2 skipped padding slots between growRate (slot 4) and bool p5 (slot 7).
    g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS_WITH_PARAMS,
                      floor_pos, s, s, 0.f, int32_t(0), int32_t(0), false);
}

// Directional exit/impact ground splatter burst behind the hit along `dir`.
// When `heavy_scatter` is true (shotguns, blades, heavy calibers, blasts, or corpse mutilation), fans out
// 6-9 fine crimson micro-droplets (0.07-0.14 m) across a wider cone on top of the core exit splatters.
inline void impact_splatters(const vise::NativeHandle& ped, const vise::Vec3& body_pos, const cut_push::Vec& dir,
                             int count, float base_size, bool heavy_scatter = false)
{
    if (!g_cfg.blood_pools || !g_cfg.arterial_bleeding || count <= 0) return;
    const float h = g_inv.call<float>(vise::natives::ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, ped);
    const float floor_z = body_pos.z - (std::isfinite(h) && h > 0.f && h < 4.f ? h : 0.f) + 0.02f;
    cut_push::Vec d = cut_push::unit({dir.x, dir.y, 0.f});
    if (cut_push::length(d) < 0.1f) {
        const float a = g_rng.next() * 6.2831853f;
        d = {std::cos(a), std::sin(a), 0.f};
    }
    const cut_push::Vec side{-d.y, d.x, 0.f};
    for (int i = 0; i < count; ++i) {
        const float fwd = 0.25f + (0.45f + 0.65f * g_rng.next()) * float(i + 1) / float(count);
        const float lat = (g_rng.next() - 0.5f) * 0.70f;
        const vise::Vec3 p{body_pos.x + d.x * fwd + side.x * lat, body_pos.y + d.y * fwd + side.y * lat, floor_z};
        static_splat(p, base_size * (0.7f + 0.6f * g_rng.next()));
    }
    if (heavy_scatter) {
        const int drops = 6 + int(g_rng.next() * 4.f); // 6..9 crisp micro-droplets
        for (int i = 0; i < drops; ++i) {
            const float fwd = (g_rng.next() - 0.15f) * 1.85f;
            const float lat = (g_rng.next() - 0.5f) * 1.60f;
            const vise::Vec3 p{body_pos.x + d.x * fwd + side.x * lat, body_pos.y + d.y * fwd + side.y * lat, floor_z};
            static_splat(p, 0.07f + 0.07f * g_rng.next());
        }
    }
}

// Spawn a real spreading blood pool under a mutilated downed body (rate-limited to avoid pool churn).
inline void corpse_blood_lake(const vise::NativeHandle& ped, PedTrauma& tr, const vise::Vec3& body_pos)
{
    if (!g_cfg.blood_pools || !g_cfg.arterial_bleeding) return;
    if (g_time - tr.last_corpse_pool < 0.60) return;
    tr.last_corpse_pool = g_time;
    const float h = g_inv.call<float>(vise::natives::ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, ped);
    const float floor_z = body_pos.z - (std::isfinite(h) && h > 0.f && h < 4.f ? h : 0.f) + 0.02f;
    const float a = g_rng.next() * 6.2831853f;
    const float r = 0.25f * g_rng.next();
    const vise::Vec3 p{body_pos.x + std::cos(a) * r, body_pos.y + std::sin(a) * r, floor_z};
    if (reserve_pool()) g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, p);
}

// Attach or intensify the engine's live bone-tracked arterial bleeding wound on `ped`.
inline void add_arterial_bleed(const vise::NativeHandle& ped, PedTrauma& tr, Zone z, float delta)
{
    if (!g_cfg.arterial_bleeding) return;
    const float next = std::clamp(tr.bleed_intensity + delta, 0.f, 1.f);
    if (next <= tr.bleed_intensity + 0.01f && tr.bleeding_set) return;
    if (!tr.bleeding_set) {
        const uint32_t tag = bleed_bone_tag(z);
        const vise::Vec3 lpos{0.f, 0.04f, 0.f};
        const vise::Vec3 laxis{0.f, 1.f, 0.f};
        g_inv.invoke_void(vise::natives::PED::_SET_BLEEDING_WOUND_EFFECT_ON_PED, ped, int32_t(0), tag, lpos, laxis, next);
        tr.bleeding_set = true;
    } else {
        g_inv.invoke_void(vise::natives::PED::_UPDATE_BLEEDING_WOUND_EFFECT_ON_PED, ped, next);
    }
    tr.bleed_intensity = next;
}

// Apply a single zone damage pack (rate-limited per zone to avoid redundant queues).
inline void apply_zone_wound(const vise::NativeHandle& ped, PedTrauma& tr, Zone z, float mult)
{
    const uint8_t cap = (z == ZTorso) ? 8 : 5;
    if (tr.pack_hits[z] >= cap || g_time - tr.last_pack[z] < 0.20) return;
    tr.last_pack[z] = g_time;
    const uint8_t hit_no = tr.pack_hits[z]++;
    const uint32_t pack = pack_for_zone(z, (hit_no & 1) ? 0.8f : 0.2f);
    g_inv.invoke_void(vise::natives::PED::APPLY_PED_DAMAGE_PACK, ped, pack, 0.f, std::clamp(mult, 0.3f, 1.6f));
}

// Saturate both sides of the torso (and bleed into adjacent shoulders/neck under heavy trauma).
inline void apply_torso_saturation(const vise::NativeHandle& ped, PedTrauma& tr, float mult)
{
    if (tr.pack_hits[ZTorso] < 8 && g_time - tr.last_pack[ZTorso] >= 0.20) {
        tr.last_pack[ZTorso] = g_time;
        const float m = std::clamp(mult, 0.4f, 1.6f);
        g_inv.invoke_void(vise::natives::PED::APPLY_PED_DAMAGE_PACK, ped, kPackLeftChest, 0.f, m);
        g_inv.invoke_void(vise::natives::PED::APPLY_PED_DAMAGE_PACK, ped, kPackRightChest, 0.f, m);
        tr.pack_hits[ZTorso] = static_cast<uint8_t>((std::min)(int(tr.pack_hits[ZTorso]) + 2, 8));
    }
    if (tr.dmg[ZTorso] >= 0.70f) {
        const Zone adj[3] = {ZLArm, ZRArm, ZHead};
        apply_zone_wound(ped, tr, adj[int(g_rng.next() * 3.f) % 3], mult * 0.9f);
    }
}

// Apply multi-zone wounds across the ped (used on explosions and heavy vehicle impacts).
inline void apply_multi_zone_wounds(const vise::NativeHandle& ped, PedTrauma& tr, int count, float mult)
{
    const int start = int(g_rng.next() * float(kZones)) % kZones;
    for (int i = 0; i < count && i < kZones; ++i) {
        apply_zone_wound(ped, tr, static_cast<Zone>((start + i) % kZones), mult);
    }
}

// Paint a short engine-native blood trail segment as a bleeding/crawling ped drags along the ground.
inline void trail_step(const vise::NativeHandle& ped, PedTrauma& tr, float intensity)
{
    if (!g_cfg.blood_pools || !g_cfg.arterial_bleeding) return;
    if (g_time - tr.last_trail < 0.35) return;
    const auto at = g_inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);
    const float h = g_inv.call<float>(vise::natives::ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND, ped);
    if (!std::isfinite(h) || h > 1.3f) return;
    const vise::Vec3 floor{at.x, at.y, at.z - (h > 0.f ? h : 0.f) + 0.02f};
    if (!tr.has_trail_pos) {
        tr.last_trail_pos = floor;
        tr.has_trail_pos = true;
        tr.last_trail = g_time;
        return;
    }
    const float dx = floor.x - tr.last_trail_pos.x, dy = floor.y - tr.last_trail_pos.y;
    const float dist2 = dx * dx + dy * dy;
    if (dist2 < 0.06f * 0.06f || dist2 > 2.5f * 2.5f) {
        tr.last_trail_pos = floor;
        tr.last_trail = g_time;
        return;
    }
    tr.last_trail = g_time;
    const float alpha = std::clamp(0.45f + 0.45f * intensity, 0.3f, 0.95f);
    g_inv.invoke_void(vise::natives::GRAPHICS::_START_BLOOD_DECALS, 0.32f);
    g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_TRAIL_DECAL_INFO, tr.last_trail_pos, alpha);
    g_inv.invoke_void(vise::natives::GRAPHICS::_ADD_TRAIL_DECAL_INFO, floor, alpha);
    g_inv.invoke_void(vise::natives::GRAPHICS::END_PETROL_TRAIL_DECALS);
    tr.last_trail_pos = floor;
}

// Functional maiming reactions triggered when a zone enters Stage 2 (mangled/crippled) while alive.
inline void apply_functional_maiming(const vise::NativeHandle& ped, PedTrauma& tr, Zone z, const vise::Vec3& hit_pos,
                                     bool blunt_hit)
{
    if (!g_cfg.functional_maiming) return;
    using namespace vise::natives;
    if (z == ZLArm || z == ZRArm) {
        // Right arm disarms any weapon; left arm disarms two-handed rifles/shotguns/SMGs.
        if (!tr.disarmed) {
            bool drop_it = (z == ZRArm);
            if (!drop_it) {
                if (auto w = vise::game::Weapon(g_inv).current_weapon(ped); w && *w) {
                    drop_it = g_inv.call<bool>(WEAPON::_IS_WEAPON_TWO_HANDED, *w);
                }
            }
            if (drop_it) {
                g_inv.invoke_void(WEAPON::MAKE_PED_DROP_WEAPON, ped, true, int32_t(0));
                tr.disarmed = true;
            }
        }
        g_inv.invoke_void(PED::_SET_PED_TEMPORARY_ACCURACY, ped, 0.08f, int32_t(6000));
        g_inv.invoke_void(PED::_SET_PED_TEMPORARY_SHOOT_RATE, ped, int32_t(20), int32_t(6000));
        g_inv.invoke_void(AUDIO::PLAY_PAIN, ped, int32_t(7), 0.f, false);
    } else if (z == ZLLeg || z == ZRLeg) {
        if (!tr.crippled) {
            g_inv.invoke_void(PED::_FAKE_SET_PED_LOCO_INJURED, ped, true, 1.0f);
            g_inv.invoke_void(PED::SET_PED_MOVE_RATE_OVERRIDE, ped, 0.62f);
            tr.crippled = true;
        }
        if (g_inv.call<bool>(PED::IS_PED_RAGDOLL, ped)) {
            g_inv.invoke_void(PED::_BLOCK_PED_GETUP_FOR_TIME, ped, int32_t(blunt_hit ? 3000 : 2200));
        }
        g_inv.invoke_void(AUDIO::PLAY_PAIN, ped, int32_t(7), 10.f, false);
    } else if (z == ZHead) {
        if (!tr.prop_knocked) {
            // 1.0.2.1 ABI: slot 2 is unread pad 0 before (hat, glasses, helmet).
            g_inv.invoke_void(PED::KNOCK_OFF_PED_PROP, ped, uint64_t(0), true, true, false);
            tr.prop_knocked = true;
        }
        if (g_time - tr.last_flinch >= 0.4) {
            tr.last_flinch = g_time;
            g_inv.invoke_void(PED::_TRIGGER_PED_FLINCH_AT_COORD, ped, hit_pos, int32_t(0));
        }
        if (blunt_hit && g_inv.call<bool>(PED::IS_PED_RAGDOLL, ped)) {
            g_inv.invoke_void(PED::_BLOCK_PED_GETUP_FOR_TIME, ped, int32_t(2800));
        }
    } else if (z == ZTorso) {
        if (g_time - tr.last_flinch >= 0.5) {
            tr.last_flinch = g_time;
            g_inv.invoke_void(PED::_TRIGGER_PED_FLINCH_AT_COORD, ped, hit_pos, int32_t(0));
        }
        g_inv.invoke_void(AUDIO::PLAY_PAIN, ped, int32_t(7), 0.f, false);
    }
}

// Keep built-in bullet impact PTFX scale synced with g_cfg.bullet_impact_scale (restored to 1.0 on disable/stop).
inline float g_applied_impact_scale = 1.f;
inline void sync_impact_scale(bool active)
{
    const float want = active ? std::clamp(g_cfg.bullet_impact_scale, 1.f, 3.f) : 1.f;
    if (std::fabs(want - g_applied_impact_scale) > 0.01f) {
        g_inv.invoke_void(vise::natives::GRAPHICS::SET_PARTICLE_FX_BULLET_IMPACT_SCALE, want);
        g_applied_impact_scale = want;
    }
}

} // namespace trauma
