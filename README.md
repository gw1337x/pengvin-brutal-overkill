# Brutal Overkill (PengVIn)

Locational trauma, gore, and dismemberment overhaul fork of [WinterMeat's Overkill](https://github.com/WinterMeat/OverkillVI) (GPL-3.0) built for PengVIn — combines staged per-zone wounds, compound limb fractures, arterial bleeding, functional maiming, head & heart only instant kills, directional limb physics, and seamless kill slow-motion with live PengVIn Mod Settings.

## Changes in 1.3.0

- **Armour Protection** is on by default. Firearm hits on a covered zone add one fifth of normal trauma, capped below the fracture threshold while armour remains. Uncovered zones and broken plates use normal damage. The title controls armour health. This does not suppress other mods’ cuts.
- **Rubber rounds** skip this mod’s trauma, severing and arterial bleed-out. With the head/heart damage hook active, the mod reads the most recent hit’s ammo. Otherwise it checks the shooter’s weapon, which can be less accurate after a weapon swap. The title still controls base damage and penetration.
- **Shot Disarms** and **Near Miss Stumbles** are optional. They raise the native chances to at least 80% and 50% respectively for armed enemies fighting the player. The title still checks the hit and animation. The mod restores its changes when combat ends.
- **Kill Audio** and **Kill Pulse** add an optional head/body sound and a 260 ms crimson flash to Kill Cam or seamless slow-mo. The flash yields to other script effects. Blood effects share a limit of 20 submissions per tick.

Use PengVIn Mod Settings, the optional VISE menu, or `overkill.ini`. The new AI and camera effects default to off.

### Weapon presets

Balanced brings back the 1.1.7 limb thresholds for ordinary firearms. Within 3 m a shotgun blast to the torso can take a shoulder on the first hit if it clears the upper-arm threshold. With default settings, from 3 m to under 4.5 m the first chest hit can fracture a shoulder but cannot take it off. Against a fresh 150 HP target, a 22-damage SMG round can qualify on a hand or foot. A full upper-arm cut takes four such hits to the same arm with default trauma buildup. Distance, armour and ammunition still matter.

| Chance on a qualifying hit | Realistic | Balanced | Overkill |
| --- | ---: | ---: | ---: |
| Pistols and revolvers | 5% | 30% | 65% |
| SMGs and compact SMGs | 10% | 45% | 75% |
| Standard rifles | 25% | 65% | 90% |
| Shotguns | 75% | 95% | 100% |
| Full-power and .50 rifles | 80% | 95% | 100% |
| Explosives | 90% | 100% | 100% |

The global dismemberment chance scales these rolls. Complete, untouched 1.2.3 preset tables update automatically. Partial or customised tables in `overkill.ini` keep their overrides. To replace old tuning, back up custom settings first. After entering the world, switch to another preset in Mod Settings, let it apply, then switch back.

## What's New in 1.2.x

- **Staged locational trauma & corpse shredding (`LocationalTrauma`, `AccumulativeDismember`):** Tracks cumulative damage across 6 body zones (head, torso, left/right arms, left/right legs). Hits progress from layered per-zone damage packs (with dual-side torso wound saturation) and two-layer micro-droplet exit blood splatters → mangled compound fractures and functional maiming → full limb severing from repeated hits, including point-blank shotgun/heavy torso-to-limb spillover and spreading under-body blood lakes on corpse mutilation.
- **Engine compound fractures, head obliteration & charred gore (`PartialLimbDamage`):** Activates the engine's non-fatal compound-fracture / mangled limb states (exposed flesh + bone-break bend), distinguishes clean decapitation from heavy/explosive head obliteration on shotguns, `.50`/full-power rifles, and blasts, and triggers charred/scorched variants on fire and explosive kills.
- **Arterial bleeding, directional splatters & blood drag trails (`ArterialBleeding`, `BulletImpactScale`):** Attaches live bone-tracked arterial wound effects, paints directional ground exit splatters behind impacts, draws continuous blood trails as crawling/writhing victims drag across the floor, and scales bullet-impact blood mist (`1.0x–3.0x`).
- **Functional maiming (`FunctionalMaiming`):** Heavy arm trauma forces weapon drops (right arm drops any weapon; left arm drops two-handed weapons) and ruins aim/fire rate; leg trauma cripples movement speed and extends knockdowns; head impacts knock hats/glasses off and trigger localized flinches.
- **Head & heart only instant kills (`MortalHitsOnly`):** Cherry-picked from Overkill 2.0 (with lock-free thread-safe hit filtering and blunt/fistfight guard): only head and heart hits kill instantly, while other lethal shots drop victims alive to scream and bleed out (with follow-up shots finishing writhing survivors cleanly).
- **Directional limb physics, loose gore retention & animal mauling (`GoreSeconds`, `AnimalDismember`):** Cherry-picked from Overkill 2.0 — severed limbs launch along the real attack/blast vector with blast trilateration, loose gore chunks (fingers, bones, skull, brain, eyes) remain on the ground up to 600 s, predators tear off grabbed limbs on jaw release, and three weapon presets (**Realistic**, **Balanced**, **Overkill**) switch live.
- **No accidental pistol-whip or Molotov head explosions:** Firearm melee strikes count as blunt melee, Molotov shatters are excluded from explosive dismemberment, blunt/unarmed dismemberment is off by default, and unarmed/blunt fistfights never trigger lethal arterial bleed-outs.
- **Configurable burn death duration (`BurnSeconds`, 0–13 s):** Extends fire/Molotov deaths up to the engine's 13 s fire-task limit (`0` = vanilla ~3–4 s) using a temporary HP buffer and automatic re-ignition that preserves normal fire-panic/flailing AI while still letting gunshots, vehicles, and blasts finish burning NPCs naturally.
- **Seamless kill slow-motion & optional Kill Cam:** Smooth combat slowdown on kills *without* hijacking your camera when **Kill Cam** is off (default), plus full upstream basic/advanced Kill Cam and optional ambient corpse retention.
- **Full VISE in-game config menu (optional, auto-detected when VISE is installed):** Mounts **Brutal Overkill**, **Brutal Overkill: Kill cam**, **Brutal Overkill: Weapons and gore**, and **Brutal Overkill: Presets** under **VISE Menu → Extensions & Custom Menus**, synced live with PengVIn's native Mod Settings and persistent `overkill.ini`.

> **Compatibility:**
> - Disable stock **Overkill** when using **Brutal Overkill** so the two don't run side by side.
> - **Enhanced Gore coexistence (`1.2.1+`):** Reads original title bytes through PengVIn's `detours_more.original_bytes` so **Enhanced Gore**'s dismemberment detour never trips Brutal Overkill's signature check. Turn off **Enable dismemberment** (and keep **Block vanilla bullet cuts when off** disabled) in Brutal Overkill to let Enhanced Gore handle dents, guts, gibs, and dismemberment while keeping Brutal Overkill's seamless slow-mo, Kill Cam, functional maiming, arterial bleed/trails, and head & heart bleed-out.
> - Pairs cleanly with standalone **Brutal Combat** for extended fistfights, melee hit-stop, ground-stabs, and continuing ground-and-pound (Brutal Overkill does not touch melee damage modifiers or melee disable flags).

## Install via PengVIn

In PengVIn, go to **Mods → Browse → Sources** and add this repository URL (requires `g++` for C++20 compilation).

## Credits & License

- Upstream base & 2.0.0 cherry-picks: **Overkill** (`1.3.0` base + selected `2.0.0` systems) by **WinterMeat** (https://github.com/WinterMeat/OverkillVI, GPL-3.0).
- See [LICENSE](LICENSE) and [CREDITS.md](CREDITS.md).
