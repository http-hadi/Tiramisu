# Launch Composition — How Tiramisu Mounts a Game

Per-game records are the exception layer. The core is **general
composition at launch**: read the game's own import table and engine
fingerprint, compose the wrap from general engine profiles + module
knowledge + synthesized shims, and mount the game on it. This document
describes that circuit end to end. Code: `src/trt/engine_synthesizer.{h,cpp}`,
`src/trt/module_table.cpp`, `src/trt/dynamic_api.cpp`, `src/trt/trt.h`.

## Step 1 — Classify (the synthesizer)

`trt_engine_synthesize()` reads the chosen exe's real PE import and
delay-import tables and classifies the engine: Unity IL2CPP, Unity Mono,
Unreal, Godot, GameMaker, FNA/XNA, Source, Custom Native, Managed .NET,
Universal, Adobe AIR. It also picks graphics/audio selection and probes
import dependencies (bundled / runtime_resolution / invalid_image /
wrong_architecture). Output: a profile written to
`<game>/.tiramisu/profile.json` plus `shims.txt`.

## Step 2 — Engine profile (step 9b head)

`data/engine-needs.json` is the general engine knowledge: 11 records
keyed by engine name. The generator (`tools/gen_game_needs.py`) emits
`k_engine_needs[]` into `src/trt/gen_game_needs.inc`. Each record maps
an engine to the runtimes it always needs:

| Engine | Runtimes |
|---|---|
| unity_mono, unity_il2cpp | vcrun2022 |
| unreal | vcrun2022 + d3dcompiler_47 |
| fna_xna | xna |
| managed_dotnet | dotnet48 |
| godot, gamemaker, source, custom_native, universal, adobe_air | none (self-contained or import-driven) |

The synthesizer applies the engine profile FIRST. A nameless "Some Unity
Game" gets vcrun2022 from the engine profile alone — no per-game record
needed.

## Step 3 — Per-game record (exception layer, step 9b tail)

`data/game-needs.json` is the source of truth for exceptions: 43 records
(mined from protonfixes / Lutris / PCGamingWiki, merged with telemetry).
The generator emits the lookup table; `trt_game_needs_lookup()` matches
by normalized game name (lowercase alnum) with an exe-stem fallback.
A record merges ON TOP of the engine profile with dedup: runtimes union,
servicing shims appended, engine detail recorded. A record can also flag
anti-cheat — preflight blocks on database-known anti-cheat.

The schema already carries `dll_overrides` and `env_flags` fields; the
generator grows those columns when a record first carries one. The
mined sources so far contain none for these titles (protonfixes for
indie titles mostly declares nothing). The codebase's separate
native-DLL override mechanism (a game-shipped DLL shadows a bridge for
API modules only; core system modules are never shadowed) is unrelated
and already exists.

## Step 4 — Mount composition (step 9c)

The synthesizer walks `imported_modules`. A module is left alone if:

- `trt_module_serviceable(name)` says so — the loader's own resolve
  discipline: `dll_alias_lookup(name)` (desktop DLL → console `_app` /
  system name table, e.g. msvcp140.dll → msvcp140_app.dll) OR the static
  catalog route is BUILTIN/SYSTEM. (Do NOT use `trt_apiset_target` for
  this — it maps APISET CONTRACT names only; a plain DLL name returns
  null.)
- or its basename appears in the install's file inventory (`all_files`)
  — bundled DLLs load as guest code.

Otherwise the module gets `add_shim(module, "synth_stub")` plus a
`profile.synthesized_modules` entry (written to profile.json). The loader
side already existed: `shims.txt` → `load_shims_if_needed()` registers
unknown modules as TRT_ROUTE_STUB (never overriding a real bridge) →
resolve calls `trt_dynamic_synthesize_api()` (dynamic_api.cpp) to
generate the thunk. Shims are fail-visible stubs, not real
implementations — preflight says so on screen.

## Step 5 — Unmet-needs preflight

New blocker `TRT_PRE_UNMET_NEEDS` ("unmet_needs"). For each runtime in
the composed profile:

- xna / dotnet* are met iff `caps.mono_host`.
- Module runtimes are unmet iff NO module is serviceable, via
  `trt_module_serviceable` (the generator also emits `k_runtime_modules[]`:
  runtime → module names from the RUNTIME_SHIMS map in
  `tools/gen_game_needs.py`). The CRT family is serviced via
  `dll_alias_lookup` → `_app` DLLs.

Unmet → the launch stops with a blocker naming the runtime + the missing
modules. profile.json and the on-screen preflight status surface it;
main.cpp logs a "Needs-db: …" line at launch after the preflight block.

## The full circuit

```
game exe
  -> PE imports + engine fingerprint
  -> engine profile (general, always)
  -> per-game record (exceptions only)
  -> imported modules: serviceable | bundled | synthesized shim
  -> unmet-needs preflight (block with the reason named)
  -> profile.json + shims.txt
  -> loader: shims register as STUB, resolve synthesizes thunks
```

## Regenerating the data

1. Mine new records (same corrected brief pattern as the 2026-12-06
   mining round: ignore the seed, require http source_urls, output a
   separate JSON file).
2. Merge into `data/game-needs.json` (mined wins on engine/scripting/
   anticheat, runtimes = union, source_urls unioned).
3. `python3 tools/gen_game_needs.py` → regenerates
   `src/trt/gen_game_needs.inc`.
4. Full gate, then ship with any release.

## Tests

`tests/test_engine_synthesizer.cpp` sections 21 (lookup/merge/anticheat),
22 (enforcement: Hades carries d3dcompiler_47; "Rivals of Aether 2"
digit alias finds the "II" record; Terraria xna unmet with mono_host=0,
met with mono_host=1; Muck vcrun2022 met), 23 (composition: a nameless
Unity game gets vcrun2022 from the engine profile; an unknown game
importing zlib99.dll gets it in synthesized_modules + the shim list;
d3d11.dll is NOT shimmed).
