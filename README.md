# Brutal Overkill (PengVIn)

Configurable combat overhaul fork of [WinterMeat's Overkill VI](https://github.com/WinterMeat/OverkillVI) (GPL-3.0) built for PengVIn — fixes pistol-whip head explosions and adds live dismemberment/damage tuning, seamless slow-motion, and **Brutal Fistfights**.

## What's New Over Overkill VI

- **No accidental pistol-whip or Molotov head explosions:** melee strikes with a firearm are treated as blunt melee, Molotov shatters are excluded from explosive dismemberment, and blunt/unarmed dismemberment is off by default.
- **Live dismemberment & damage controls:** toggle **Enable dismemberment** on or off independently (so you can run **Brutal Fistfights** and slow-mo without dismemberment), switch between the default weapon tuning and **Realistic caliber preset** live, adjust **Dismemberment chance (%)** (`0–100%`) and **Damage threshold scale** (`0.25–3.0x`), and sever limbs cleanly on heavy vehicle impacts/crushes.
- **Seamless slow-motion:** smooth combat slowdown on kills *without* hijacking your camera when **Kill Cam** is off (default), with live sliders for chance (`0–100%`), speed, duration, ease-out recovery, and cooldown.
- **Brutal Fistfights:**
  - **Native engine melee damage ramp:** scales player unarmed/blunt melee damage directly in the engine (`DamageType::MELEE`) per target combo (`25%` start, `+5%`/hit up to cap, resets after `3.5 s`) instead of refunding health after impact, preventing health-bar yoyo and premature injured/flee/knockout triggers. Heavy fistfight moves also no longer trigger lethal bleed-out loops.
  - **Training / sparring mode:** live toggle that scales both player and AI melee damage natively in the engine for practicing combos.
  - **Tunable melee hit-stop:** crisp impact slow-mo (`30 ms` at `25%` speed on strong hits by default) with live duration, speed, cooldown, and strong-hit-only filter.
  - **Progressive facial injuries & optional ground splats:** applies verified 1.0.2.1 head/neck wound packs during fistfights, keeps **Blood pools** strictly for dismemberment/bleed-outs, and offers a separate off-by-default **Fistfight ground blood splats** toggle (small, non-growing splats).
- **Ambient corpse persistence (optional):** off by default; retains nearby ambient corpses for a configurable time and count before releasing them to engine cleanup.
- **Full upstream VISE in-game config menu (optional, auto-detected when VISE is installed):** mounts **Brutal Overkill**, **Brutal Overkill: Kill cam**, **Brutal Overkill: Weapons and gore** (per-weapon-type and per-weapon thresholds across all 88 weapons, per-body-part damage, range falloff, limb drop chance), and **Brutal Overkill: Presets** (built-in Realistic/default tunings and 3 save/load slots covering all settings) under **VISE Menu → Extensions & Custom Menus**, synced live with PengVIn's native Mod Settings and persistent `overkill.ini` (stored in PengVIn's mod data directory so settings and presets survive updates). While VISE is active and `IniChanges=Ask`, manual edits to `overkill.ini` prompt for confirmation on the **Brutal Overkill** VISE menu page. VISE is not required.

> **Note:** Disable stock **Overkill VI** when using **Brutal Overkill** so the two don't run side by side.

## Install via PengVIn

In PengVIn, go to **Mods → Browse → Sources** and add this repository URL (requires `g++` for C++20 compilation).

## Credits & License

- Upstream base: **Overkill VI 1.3.0** by **WinterMeat** (https://github.com/WinterMeat/OverkillVI, GPL-3.0).
- See [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md).
