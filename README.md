# Brutal Overkill (PengVIn)

Configurable combat overhaul fork of [WinterMeat's Overkill VI](https://github.com/WinterMeat/OverkillVI) (GPL-3.0) built for PengVIn — fixes pistol-whip head explosions and adds live dismemberment/damage tuning, seamless slow-motion, and **Brutal Fistfights**.

## What's New Over Overkill VI

- **No accidental pistol-whip head explosions:** melee strikes with a firearm are detected via melee combat state and treated as blunt melee instead of point-blank gunshots. Blunt/unarmed dismemberment is off by default (toggleable in PengVIn settings); switched on, only heavy blows take a piece off.
- **Live dismemberment & damage controls:** toggle **Enable dismemberment** on or off independently (so you can run **Brutal Fistfights** and slow-mo without dismemberment), and adjust **Dismemberment chance (%)** (`0–100%`) and **Damage threshold scale** (`0.25–3.0x`) directly in PengVIn's mod settings.
- **Seamless slow-motion:** smooth combat slowdown on kills *without* hijacking your camera when **Kill Cam** is off (default), with live sliders for chance (`0–100%`), speed, duration, ease-out recovery, and cooldown.
- **Brutal Fistfights:**
  - **Dynamic melee damage ramp:** punches start at configurable reduced damage (`0–100%`, default `25%`), ramp up per landed strike (`+5%`/hit up to a configurable cap), and reset after an inactivity pause (`3.5 s`). Strikes that kill in one hit are not refunded.
  - **Training / sparring mode:** live toggle that heavily reduces melee damage for both you and NPCs for practicing combos.
  - **Tunable melee hit-stop:** crisp impact slow-mo (`30 ms` at `25%` speed on strong hits by default) with live duration, speed, cooldown, and strong-hit-only filter.
  - **Progressive facial injuries & blood:** stacks bruising/blood damage packs on opponents' faces and spawns throttled blood pools as brawls escalate.
- **Ambient corpse persistence (optional):** off by default; retains nearby ambient corpses for a configurable time and count before releasing them to engine cleanup.
- **Full upstream VISE in-game config menu (optional, auto-detected when VISE is installed):** mounts **Brutal Overkill**, **Brutal Overkill: Kill cam**, **Brutal Overkill: Weapons and gore** (per-weapon-type and per-weapon thresholds across all 88 weapons, per-body-part damage, range falloff, limb drop chance), and **Brutal Overkill: Presets** (built-in Realistic/default tunings and 3 save/load slots covering all settings) under **VISE Menu → Extensions & Custom Menus**, synced live with PengVIn's native Mod Settings and persistent `overkill.ini` (stored in PengVIn's mod data directory so settings and presets survive updates). While VISE is active and `IniChanges=Ask`, manual edits to `overkill.ini` prompt for confirmation on the **Brutal Overkill** VISE menu page. VISE is not required.

> **Note:** Disable stock **Overkill VI** when using **Brutal Overkill** so the two don't run side by side.

## Install via PengVIn

In PengVIn, go to **Mods → Browse → Sources** and add this repository URL (requires `g++` for C++20 compilation).

## Credits & License

- Upstream base: **Overkill VI 1.3.0** by **WinterMeat** (https://github.com/WinterMeat/OverkillVI, GPL-3.0).
- See [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md).
