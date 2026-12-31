// g++ -std=c++20 -Iport -Iport/include tests/upgrade.cpp -ldl -o upgrade-test && ./upgrade-test
#include "overkill_pengvin.cpp"
#include <cassert>
#include <unistd.h>

using namespace overkill;

int main()
{
    char dir[] = "/tmp/brutal-overkill-test-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    std::snprintf(g_ini, sizeof g_ini, "%s/test.ini", dir);
    for (auto style : {Realistic, Balanced, Overkill}) {
        g_cfg.weapon_preset = style;
        apply_style(style);
        const auto current = config_text();
        for (int t = 0; t < kTypes; ++t) g_tune.types[t] = class_tune(kTypeClass[t], style, t, true);
        for (int i = 0; i < kWeaponCount; ++i) {
            const auto& w = kWeapons[i];
            g_tune.weapons[i] = class_tune(w.cls, style, w.type, true);
            g_tune.weapons[i].own = w.cls != kTypeClass[w.type];
        }
        const auto old = config_text();
        assert(old != current);
        save_config();
        // A single hand-edited entry must prevent replacing the table.
        const auto stock = tune_text(g_tune.types[TSmg], true);
        os::ini_write(g_section, "Type.SMGs", "cut upperarm=0.81 chance=0.22", g_ini);
        read_config();
        const auto edited = config_text();
        upgrade_stock_tuning();
        assert(config_text() == edited && effective(TSmg, -1).chance == .22f);
        os::ini_write(g_section, "Type.SMGs", stock.c_str(), g_ini);
        read_config();
        assert(config_text() == old);
        upgrade_stock_tuning();
        assert(config_text() == current);
        save_changed(old);
        read_config();
        assert(config_text() == current);
    }
    os::ini_write(g_section, "Type.SMGs", "cut upperarm=0.81 chance=0.22", g_ini);
    read_config();
    upgrade_stock_tuning();
    assert(effective(TSmg, -1).chance == .22f && effective(TSmg, -1).need[TpUpperArm] == .81f);
    assert(apply_weapon_preset(Balanced, true));
    read_config();
    assert(effective(TSmg, -1).chance == .45f && effective(TSmg, -1).need[TpUpperArm] == .35f);
    std::filesystem::remove(g_ini);
    std::filesystem::remove(dir);
    std::puts("Upgrade tests passed");
}
