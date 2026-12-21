# Brutal Overkill (PengVIn)

Configurable combat overhaul fork of [WinterMeat's Overkill VI](https://github.com/WinterMeat/OverkillVI) (GPL-3.0) built for PengVIn — fixes pistol-whip head explosions and adds live dismemberment/damage tuning, seamless slow-motion, and **Brutal Fistfights**.

## What's New Over Overkill VI

- **No accidental pistol-whip head explosions:** melee strikes with a firearm are detected via melee combat state and treated as blunt melee instead of point-blank gunshots. Blunt/unarmed dismemberment is off by default (toggleable in PengVIn settings); switched on, only heavy blows take a piece off.
- **Live dismemberment & damage controls:** adjust **Dismemberment chance (%)** (`0–100%`) and **Damage threshold scale** (`0.25–3.0x`) directly in PengVIn's mod settings.
- **Seamless slow-motion:** smooth combat slowdown on kills *without* hijacking your camera when **Kill Cam** is off, which is the default.
- **Brutal Fistfights:**
  - **Dynamic melee damage scaling:** punches start at configurable reduced damage (default `45%`) and ramp up with each landed strike so fistfights last longer and feel heavier. A strike that kills in one hit is not refunded: the damage is only scaled when the target survives it.
  - **Melee hit-stop:** brief crisp impact slow-mo (`~55 ms`) on landed melee strikes.
  - **Escalating blood:** heavy melee exchanges leave progressive blood splatters (at most one a second per person).

> **Note:** Disable stock **Overkill VI** when using **Brutal Overkill** so the two don't run side by side.

## Install via PengVIn

In PengVIn, go to **Mods → Browse → Sources** and add this repository URL (requires `g++` for C++20 compilation).

## Credits & License

- Upstream base: **Overkill VI 1.3.0** by **WinterMeat** (https://github.com/WinterMeat/OverkillVI, GPL-3.0).
- See [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md).
