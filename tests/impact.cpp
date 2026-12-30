// Run with g++ -std=c++20 -Iport -Iport/include tests/impact.cpp -ldl -o impact-test && ./impact-test
#include "overkill_pengvin.cpp"
#include <bit>
#include <cassert>

using namespace overkill;
static bool flags[163]{};
static float values[85]{};
static bool armed = true;
static int sound_refs = 0, set_refs = 0;
static uint32_t cue = 0;
static int32_t modifier = -1;
static float plates[] = {12, 0, -1, 44, NAN, 22};
static uint32_t plate_bones[] = {trauma::kBoneTagSpine3, trauma::kBoneTagHead, 0, trauma::kBoneTagLThigh, 0, 0};

static bool read_test_memory(uintptr_t addr, uint8_t* out, size_t size)
{
    const auto read = [=](auto value) {
        assert(size == sizeof(value));
        std::memcpy(out, &value, size);
        return true;
    };
    if (addr == 0x10009c) return read(0x60011u);
    if (addr == g_base + 0xAB4BB0C) return read(-1);
    if (addr == g_base + 0xAB4BB18) return read(uint8_t(0));
    for (uintptr_t i = 0; i < 6; ++i) {
        if (addr == 0x200010 + i * 0x18) return read(0x300000 + i * 16);
        if (addr == 0x300004 + i * 16) return read(plate_bones[i]);
    }
    return false;
}

static vise_status_t invoke(void*, uint64_t hash, vise_native_ctx_v1* call)
{
    using namespace vise::natives;
    auto* a = call->args;
    auto& ret = call->returns[0];
    call->return_count = 1;
    switch (hash) {
    case PED::_GET_PED_ARMOUR_ON_BODY_PART:
        assert(a[2] < 6);
        ret = std::bit_cast<uint32_t>(plates[a[2]]);
        break;
    case GRAPHICS::GET_TIMECYCLE_MODIFIER_INDEX: ret = modifier; break;
    case GRAPHICS::_SET_TIMECYCLE_MODIFIER_BY_HASH: assert(a[0] == 0x7B0BEC77u); modifier = 42; break;
    case GRAPHICS::SET_TIMECYCLE_MODIFIER_STRENGTH:
        assert(modifier == 42 && std::bit_cast<float>(uint32_t(a[0])) <= .22f);
        break;
    case GRAPHICS::CLEAR_TIMECYCLE_MODIFIER: assert(modifier == 42); modifier = -1; break;
    case PED::IS_PED_IN_COMBAT: ret = 1; break;
    case PED::IS_PED_IN_MELEE_COMBAT: ret = 0; break;
    case WEAPON::GET_CURRENT_PED_WEAPON:
        *reinterpret_cast<uint32_t*>(a[2]) = armed ? 0x63701876u : 0;
        ret = 1;
        break;
    case PED::_GET_PED_COMBAT_ATTRIBUTE: ret = flags[a[2]]; break;
    case PED::SET_PED_COMBAT_ATTRIBUTES: flags[a[2]] = a[3] != 0; break;
    case PED::GET_COMBAT_FLOAT: ret = std::bit_cast<uint32_t>(values[a[2]]); break;
    case PED::SET_COMBAT_FLOAT: values[a[2]] = std::bit_cast<float>(uint32_t(a[3])); break;
    case AUDIO::_AUDIO_SOUND_SET_CREATE: assert(a[0] == 0x25C4B95Du); ret = 0; ++set_refs; break;
    case AUDIO::_AUDIO_SOUND_SET_SOUND_CREATE: cue = a[1]; ret = 1; ++sound_refs; break;
    case AUDIO::_AUDIO_SOUND_SET_SOUND_PLAY_FRONTEND: assert(a[0] == 1); break;
    case AUDIO::_AUDIO_SOUND_SET_SOUND_CLEANUP: --sound_refs; break;
    case AUDIO::_AUDIO_SOUND_SET_CLEANUP: --set_refs; break;
    default: assert(false);
    }
    return VISE_OK;
}

int main()
{
    static_assert(mortal::rubber(0x3EE9E34Bu) && mortal::rubber(0xC2A7045Au));
    static_assert(!mortal::rubber(0xC19BA56Cu) && !mortal::rubber(0x743D4F54u));
    auto& sample = mortal::slots[1].ammo;
    sample = (uint64_t(0xfffffff0) << 32) | 0x3EE9E34Bu;
    assert(mortal::rubber(mortal::take_ammo(1, 50)));
    assert(!mortal::take_ammo(1, 51));
    sample = (uint64_t(50) << 32) | 123;
    assert(!mortal::take_ammo(1, 301));
    sample = 123;
    mortal::forget(1);
    assert(!mortal::take_ammo(1, 1));

    using namespace trauma;
    for (int i = 0; i < kZones; ++i) {
        assert(armour_zone(bleed_bone_tag(Zone(i))) == i);
        for (int limb = 0; limb <= game::RCalfPartial; ++limb) {
            const auto cut = 1ull << limb;
            assert((filter_cuts(cut, 1u << i) == 0) == (zone_of_limb(limb) == i));
        }
    }
    assert(armour_zone(joaat32("SKEL_Spine2")) == ZTorso && armour_zone(0) == -1);
    pool_budget = 20;
    for (int i = 0; i < 40; ++i) assert(reserve_pool() == (i < 20));

    vise_host_api_v1 api{};
    api.query_capability = query_capability;
    api.invoke_native = invoke;
    g_inv.bind(&api);
    reactions::Tuning t;
    const vise::NativeHandle ped{1, 2}, player{3, 4};
    pengvin::Host host{};
    pengvin::host = &host;
    host.memory.read = read_test_memory;
    host.memory.call_win64 = [](uintptr_t fn, const uint64_t* args, size_t, uint64_t* result, uint32_t*) {
        assert(fn == g_base + 0x02B84B60 && args[0] == 0x60011 && args[1] < 6);
        *result = 0x200000 + args[1] * 0x18;
        return true;
    };
    assert(!protected_zones(ped, 0x100000)); // unknown build
    host.title_timestamp = 1794606036u;
    assert(protected_zones(ped, 0x100000) == ((1u << ZTorso) | (1u << ZLLeg)));
    plates[0] = 0;
    plates[1] = 5;
    assert(protected_zones(ped, 0x100000) == ((1u << ZHead) | (1u << ZLLeg)));
    g_cfg.armour_protection = false;
    assert(!protected_zones(ped, 0x100000));
    g_cfg.kill_pulse = true;
    kill_effects::start(true);
    assert(modifier == 42);
    modifier = 7; // another mod takes over
    kill_effects::update(false);
    kill_effects::start(false);
    assert(modifier == 7 && kill_effects::modifier == -1);
    modifier = -1;
    kill_effects::start(true);
    kill_effects::started_ms -= 300;
    kill_effects::update(true);
    assert(modifier == -1);
    g_cfg.kill_pulse = false;

    flags[55] = flags[56] = true;
    values[12] = .30f;
    g_cfg.shot_disarms = g_cfg.near_miss_stumbles = true;
    t.sync(ped, player, false);
    assert(!t.active());
    t.sync(ped, player, true);
    assert(flags[3] && !flags[55] && !flags[56] && values[12] == .8f && values[69] == .5f);
    values[69] = .75f; // another writer
    g_cfg.shot_disarms = false;
    t.sync(ped, player, true);
    assert(!flags[3] && flags[55] && flags[56] && values[12] == .30f && values[69] == .75f);
    armed = false;
    g_time += 1;
    t.sync(ped, player, true);
    assert(!t.active() && values[69] == .75f);

    g_cfg.kill_audio = true;
    kill_effects::start(true);
    assert(cue == 0x84533F51u);
    kill_effects::start(false);
    assert(cue == 0x8C255AA8u && sound_refs == 1 && set_refs == 1);
    kill_effects::update(false);
    assert(!sound_refs && !set_refs);
    std::puts("Impact tests passed");
}
