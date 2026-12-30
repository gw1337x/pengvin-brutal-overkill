# Credits and source provenance

Overkill VI is written and maintained by WinterMeat. It is distributed under
**GPL-3.0-only** (see LICENSE).

## Fork

Brutal Overkill is a modified version of WinterMeat's
[Overkill](https://github.com/WinterMeat/OverkillVI) (1.3.0 base + selected 2.0.0 systems), by **gw1337x**, under the same
**GPL-3.0-only** license. Modified 2026-12-21 through 2026-12-30:

- `port/trauma_core.hpp`: locational trauma staging, layered per-zone damage packs, bone-tracked arterial bleeding, directional exit splatters, crawling blood trails, engine compound-fracture / head-blast / charred variants, and functional maiming.
- `port/cut_push.hpp`, `port/gore_life.hpp`, `port/mortal_hits.hpp`: cherry-picked and adapted from Overkill 2.0.0 (directional cut impulse & blast trilateration, data-only loose gore lifetime scaling, and head & heart only instant kills with Linux `ms_abi` and lock-free hit filtering).
- `port/overkill_core.hpp`: pistol-whip and bare-fist detection, blunt and blade dismemberment switches, dismemberment chance and damage threshold scale, 3 weapon presets (Realistic / Balanced / Overkill), animal attack dismemberment, NPC pain screams, survivor finishability, seamless kill slow motion, and ambient corpse retention.
- `port/overkill_pengvin.cpp` and `port/overkill_linux.hpp`: live PengVIn Mod Settings (including choice presets), 3-way INI sync, and PengVIn host memory/hook bridge.
- `src/lib.rs`, `overkill.ini`, `mod.toml`, `Cargo.toml` and the documentation: the fork's name, defaults and notes.

Please report problems with this fork here, not to WinterMeat. The sources below are those of Overkill VI.

## Sources

| Resource | Author / project | How it was used | License / notice |
| --- | --- | --- | --- |
| [BBC chainsaw native dismemberment integration](https://github.com/fxceless/bbc-mods/blob/7bd9aadd38333dccaf5fc6fa9d39ff86602fc47a/mods/chainsaw/src/rva.rs#L1911) | fxceless and bbc-mods contributors | Research reference for CDismembermentMgr, the request layout, the force flag, limb bits and CPed pool handles. The C++ code was written independently, and its signatures and layout were checked against the local executable. | GPL-3.0. Overkill is GPL-3.0-only and ships its complete source. The reference repository is not bundled. |
| WinterMeat's fork of QuicksilverVI (formerly released as Quicksilver World Controls) | WinterMeat (fork of [QuicksilverVI](https://github.com/ApolloVulpez/QuicksilverVI) by ApolloVulpez) | Source of the verified dismemberment request, ped-pool and entity-handle code (GTA VI 1.0.2.1 offsets and signatures), and of the limp-ragdoll request used for bleeding out. Quicksilver World Controls 0.3.0 to 0.4.1 bundled Overkill's core. | GPL-3.0-only. |
| [VISE](https://github.com/letilav0/VISE) | letilav0 and contributors | Required runtime, native invoker, plugin lifecycle, logging and custom-menu API. The SDK headers in include/ come from VISE. | MIT. The full notice is in LICENSES/VISE-MIT.txt. The runtime is installed separately. |
| [Kerosene](https://github.com/ACDevkit/Kerosene) | ACDevkit and the Kerosene contributors | Overkill's settings pages in Kerosene's menu use its addon ABI. `include/kerosene_abi.h` declares that ABI's layout anew for Overkill; nothing of Kerosene is bundled. | MIT. Kerosene is installed separately. |
| [ViceHook](https://github.com/0x000NULL/vicehook) | 0x000NULL and contributors | Runs Overkill when VISE is absent (script, natives, log), and draws the setup guide. Its exports are looked up at run time; nothing of ViceHook is bundled or linked. | MIT. ViceHook is installed separately. |

GTA VI and its assets belong to their respective owners. This repository contains
only the mod's source, SDK headers, build script and documentation. It does not
distribute game executables or any extracted game data.

## Native gore switches

The three switches Overkill turns on in the game's own dismemberment code (gunshot dismemberment chance, full limbs from gunshots, cuts long after death) were found by **Ridz** in **GoreVI**. Overkill writes them anew against the game's code; no GoreVI code is used.
