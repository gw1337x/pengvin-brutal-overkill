// g++ -std=c++20 -Iport -Iport/include tests/presets.cpp -ldl -o presets-test && ./presets-test
#include "overkill_pengvin.cpp"
#include <bit>
#include <cassert>

using namespace overkill;

// Send one real scan through the mod's decision logic with a simulated target.
// Capture the request at the host boundary, before any rendering or physics.
namespace {
uint32_t gun, bone, hp, ammo;
float distance_m;
uint64_t requested;
uint32_t cover = 0, second_cover = 0;

bool read_memory(uintptr_t address, uint8_t* out, size_t size)
{
    uint64_t value;
    switch (address) {
    case slowmo::scale_rva: value = std::bit_cast<uint32_t>(1.f); break;
    case 0x700110: value = 0x900100; break;
    case 0x900104: value = second_cover; break;
    case 0x700010: value = 0x900000; break;
    case 0x900004: value = cover; break;
    case game::pool_rva: value = 0x100000; break;
    case game::manager_rva: value = 0x500000; break;
    case 0x100000: value = 0x200000; break; // storage
    case 0x100008: value = 4096; break;     // stride
    case 0x10000c: value = 1; break;        // capacity
    case 0x100028: value = 0x300000; break; // flags
    case 0x100030: value = 0x80000000; break;
    case 0x300000: value = 0x80060000; break;
    case 0x20009c: value = 0x60000; break;
    default: return false;
    }
    assert(size <= sizeof(value));
    std::memcpy(out, &value, size);
    return true;
}

bool call_host(uintptr_t fn, const uint64_t* args, size_t, uint64_t* result, uint32_t*)
{
    *result = 1;
    if (fn == game::entity_to_handle_rva) *reinterpret_cast<vise::NativeHandle*>(args[1]) = {22, 0};
    else if (fn == game::execute_rva) requested = reinterpret_cast<game::Request*>(args[1])->limbs;
    else if (fn == 0x02B84B60) *result = 0x700000 + args[1] * 0x100;
    else if (fn != game::ctor_rva) return false;
    return true;
}

vise_status_t invoke(void*, uint64_t hash, vise_native_ctx_v1* c)
{
    using namespace vise::natives;
    const auto* a = c->args;
    c->return_count = 3;
    auto& r = c->returns[0];
    r = 0;
    switch (hash) {
    case PED::_GET_PED_ARMOUR_ON_BODY_PART: r = std::bit_cast<uint32_t>(((cover && !a[2]) || (second_cover && a[2] == 1)) ? 15.f : 0.f); break;
    case PLAYER::GET_PLAYER_PED: case ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER: r = 11; break;
    case slowmo::HAS_DAMAGED_BY_ENTITY:
    case ENTITY::IS_ENTITY_A_PED: case ENTITY::DOES_ENTITY_EXIST: case ENTITY::GET_ENTITY_CAN_BE_DAMAGED:
    case PED::IS_PED_HUMAN: case ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED: case PED::IS_PED_SHOOTING:
        r = 1; break;
    case ENTITY::GET_ENTITY_HEALTH: r = hp; break;
    case ENTITY::GET_ENTITY_MAX_HEALTH: r = 150; break;
    case ENTITY::GET_ENTITY_COORDS: r = std::bit_cast<uint32_t>(a[0] == 11 ? 1.f : 1.f + distance_m); break;
    case WEAPON::GET_CURRENT_PED_WEAPON: *reinterpret_cast<uint32_t*>(a[2]) = gun; r = 1; break;
    case WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON: r = ammo; break;
    case PED::GET_PED_LAST_DAMAGE_BONE:
        if (bone) { *reinterpret_cast<uint32_t*>(a[2]) = bone; r = 1; }
        break;
    }
    return VISE_OK;
}

uint64_t shot(uint32_t damage, float range = 1.f, bool sampled = true)
{
    g_peds.clear();
    g_bleeders.clear();
    g_falls.clear();
    g_time += 5;
    distance_m = range;
    hp = 150;
    requested = 0;
    scan();
    assert(g_peds.size() == 1 && !g_peds[0].skip && g_peds[0].health == 150);
    g_time += 4;
    hp -= damage;
    slowmo::last_shot = g_time;
    if (sampled) mortal::slots[0].ammo.store((uint64_t(os::tick_ms()) << 32) | ammo);
    scan();
    return requested;
}

void check_presets()
{
    struct Case { int type; float chance[3]; };
    for (const auto& test : {
        Case{TPistol, {.05f, .30f, .65f}}, Case{TRevolver, {.05f, .30f, .65f}},
        Case{TSmg, {.10f, .45f, .75f}}, Case{TCompactSmg, {.10f, .45f, .75f}},
        Case{TRifle, {.25f, .65f, .90f}}, Case{TShotgun, {.75f, .95f, 1.f}},
        Case{TSniper, {.80f, .95f, 1.f}}, Case{TRepeater, {.80f, .95f, 1.f}},
        Case{TMg, {.80f, .95f, 1.f}}, Case{TExplosion, {.90f, 1.f, 1.f}},
        Case{TLauncher, {.90f, 1.f, 1.f}}, Case{TThrown, {.90f, 1.f, 1.f}}
    }) {
        for (auto style : {Realistic, Balanced, Overkill}) {
            apply_style(style);
            assert(effective(test.type, -1).chance == test.chance[style]);
            for (int i = 0; i < kWeaponCount; ++i) {
                const auto& w = kWeapons[i];
                if (w.type != test.type) continue;
                const auto& t = effective(w.type, i);
                const float heavy[] = {.80f, .95f, 1.f};
                const float standard[] = {.25f, .65f, .90f};
                if (w.cls == PcNone) {
                    assert(!t.cut);
                    continue;
                }
                const float expected = w.cls == PcFull ? heavy[style] :
                    w.cls == PcIntermediate ? standard[style] : test.chance[style];
                assert(t.cut && t.chance == expected);
                Tune roundtrip;
                assert(parse_tune(tune_text(t, true).c_str(), roundtrip));
                assert(roundtrip.chance == t.chance && roundtrip.need[TpUpperArm] == t.need[TpUpperArm]);
            }
        }
    }
}
} // namespace

int main()
{
    vise_host_api_v1 api{};
    api.query_capability = query_capability;
    api.invoke_native = invoke;
    g_inv.bind(&api);
    pengvin::Host host{};
    pengvin::host = &host;
    host.memory.read = read_memory;
    host.memory.write = [](uintptr_t, const uint8_t*, size_t) { return true; };
    host.memory.call_win64 = call_host;
    host.title_timestamp = 1794606036;
    game::available = true;
    check_presets();
    apply_style(Balanced);
    bone = joaat32("SKEL_L_UpperArm");
    const uint64_t arm = 1ull << game::LUpperArm;
    for (auto weapon : {0x73C0E6BDu, 0x9B877501u}) {
        gun = weapon;
        const bool shotgun = weapon == 0x73C0E6BDu;
        ammo = shotgun ? 0x892b58a7 : 0x0adbddfa;
        int count = 0;
        for (int i = 0; i < 1000; ++i) count += (shot(60) == arm);
        std::printf("Balanced %s upper arm: %d full cuts / 1000\n", shotgun ? "shotgun" : "SMG", count);
        assert(std::abs(count - (shotgun ? 950 : 450)) < 70);
    }
    gun = 0x73C0E6BDu;
    ammo = 0x35d5873du;
    assert(shot(120) == 0); // rubber
    ammo = 0x892b58a7;
    assert(shot(120, 16.f) == 0); // beyond falloff
    g_cfg.dismember_chance = 0;
    assert(shot(120) == 0); // no fallback fracture at zero chance
    g_cfg.dismember_chance = 100;
    bone = joaat32("SKEL_Spine2");
    const uint64_t shoulders = arm | (1ull << game::RUpperArm);
    apply_style(Overkill);
    assert(shot(60) & shoulders);
    assert(!(shot(120, 4.f) & shoulders));
    apply_style(Balanced);
    int count = 0;
    for (int i = 0; i < 1000; ++i) count += (shot(60) & shoulders) != 0;
    std::printf("Balanced shotgun chest: %d full cuts / 1000\n", count);
    assert(count > 880);
    apply_style(Overkill);
    // A protected chest stops spillover. Either shoulder can be covered independently.
    cover = trauma::kBoneTagSpine3;
    assert(!shot(120));
    bone = 0; // No hit bone reported. The torso fallback must respect the vest too.
    assert(!shot(60));
    assert(g_peds[0].tr.torso_blasts == 0 && g_peds[0].tr.stage[trauma::ZTorso] == 0);
    cover = 0;
    assert(shot(60) & shoulders);
    bone = joaat32("SKEL_Spine2");
    cover = trauma::kBoneTagLUpperArm;
    for (int i = 0; i < 100; ++i) assert(shot(60) == (1ull << game::RUpperArm));
    second_cover = trauma::kBoneTagRUpperArm;
    assert(!shot(60));
    cover = 0;
    for (int i = 0; i < 100; ++i) assert(shot(60) == arm);
    second_cover = 0;
    cover = trauma::kBoneTagLUpperArm;
    bone = joaat32("SKEL_L_UpperArm");
    assert(!shot(120));
    cover = 0;
    assert(shot(120) == arm);
    // At normal SMG damage the qualifying hit is part of a burst.
    apply_style(Balanced);
    struct Burst { uint32_t weapon, damage, hits; };
    for (auto b : {Burst{0x3B209582u, 16, 5}, Burst{0x9B877501u, 22, 4}, Burst{0x78F78BADu, 26, 3}}) {
        gun = b.weapon;
        ammo = 0x0adbddfa;
        int cuts = 0;
        for (int trial = 0; trial < 1000; ++trial) {
            assert(!shot(b.damage));
            for (uint32_t i = 2; i <= b.hits; ++i) {
                hp -= b.damage;
                g_time += 0.08;
                scan();
                if (i < b.hits) assert(!requested);
            }
            cuts += requested == arm;
        }
        std::printf("Balanced SMG %u damage x %u: %d full cuts / 1000\n", b.damage, b.hits, cuts);
        assert(std::abs(cuts - 450) < 70);
    }
    gun = 0x73C0E6BDu;
    bone = joaat32("SKEL_Spine2");
    apply_style(Overkill);
    assert(shot(60, 2.99f) & shoulders);
    assert(!shot(60, 3.f));
    assert(shot(120, 3.2f) & ((1ull << game::LUpperArmPartial) | (1ull << game::RUpperArmPartial)));
    bone = joaat32("SKEL_L_UpperArm");
    apply_style(Balanced);
    g_cfg.dismember_chance = 50;
    int scaled = 0;
    for (int i = 0; i < 1000; ++i) scaled += shot(60) == arm;
    assert(std::abs(scaled - 475) < 70);
    g_cfg.dismember_chance = 100;
    g_cfg.mortal_hits_only = false;
    g_cfg.seamless_slowmo_chance = 100;
    ammo = 0x35d5873du;
    assert(!shot(150, 1.f, false) && !slowmo::active);
    ammo = 0x892b58a7;
    shot(150, 1.f, false);
    assert(slowmo::active);
    std::puts("Preset tests passed");
}
