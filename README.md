# Brutal Overkill (PengVIn)

Configurable gore and dismemberment overhaul fork of [WinterMeat's Overkill VI](https://github.com/WinterMeat/OverkillVI) (GPL-3.0) built for PengVIn — fixes pistol-whip head explosions and adds live dismemberment/damage tuning, realistic caliber presets, and seamless kill slow-motion.

## What's New Over Overkill VI

- **No accidental pistol-whip or Molotov head explosions:** melee strikes with a firearm are treated as blunt melee, Molotov shatters are excluded from explosive dismemberment, and blunt/unarmed dismemberment is off by default. Unarmed/blunt fistfights also never trigger lethal arterial bleed-out trails.
- **Live dismemberment & damage controls:** toggle **Enable dismemberment** on or off independently, switch between the default weapon tuning and **Realistic caliber preset** live, adjust **Dismemberment chance (%)** (`0–100%`) and **Damage threshold scale** (`0.25–3.0x`), and sever limbs cleanly on heavy vehicle impacts/crushes.
- **Seamless slow-motion:** smooth combat slowdown on kills *without* hijacking your camera when **Kill Cam** is off (default), with live sliders for chance (`0–100%`), speed, duration, ease-out recovery, and cooldown.
- **Ambient corpse persistence (optional):** off by default; retains nearby ambient corpses for a configurable time and count before releasing them to engine cleanup.
- **Full upstream VISE in-game config menu (optional, auto-detected when VISE is installed):** mounts **Brutal Overkill**, **Brutal Overkill: Kill cam**, **Brutal Overkill: Weapons and gore** (per-weapon-type and per-weapon thresholds across all 88 weapons, per-body-part damage, range falloff, limb drop chance), and **Brutal Overkill: Presets** (built-in Realistic/default tunings and 3 save/load slots covering all settings) under **VISE Menu → Extensions & Custom Menus**, synced live with PengVIn's native Mod Settings and persistent `overkill.ini` (stored in PengVIn's mod data directory so settings and presets survive updates). While VISE is active and `IniChanges=Ask`, manual edits to `overkill.ini` prompt for confirmation on the **Brutal Overkill** VISE menu page. VISE is not required.

> **Compatibility:**
> - Disable stock **Overkill VI** when using **Brutal Overkill** so the two don't run side by side.
> - Pairs cleanly with standalone **Brutal Combat** for extended fistfights, melee hit-stop, ground-stabs, and continuing ground-and-pound (Brutal Overkill does not touch melee damage modifiers or melee disable flags).

## Install via PengVIn

In PengVIn, go to **Mods → Browse → Sources** and add this repository URL (requires `g++` for C++20 compilation).

## Credits & License

- Upstream base: **Overkill VI 1.3.0** by **WinterMeat** (https://github.com/WinterMeat/OverkillVI, GPL-3.0).
- See [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md).
