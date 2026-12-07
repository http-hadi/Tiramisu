#!/usr/bin/env python3
"""Generate src/trt/gen_game_needs.inc from data/game-needs.json.

The game-needs database is the synthesizer's knowledge layer: per-game
records (engine detail, required runtimes, extra shims, known anti-cheat)
mined from public compatibility sources (protonfixes, Lutris,
PCGamingWiki, vendor SDKs) and from Tiramisu's own telemetry. The
generator flattens each record into a static table the synthesizer links
directly — no JSON parser in the app.

Shims per runtime family (module:bridge pairs) are derived here so the
C++ side stays a dumb lookup:
  vcrun2015/2017/2019/2022 -> the msvcp140/vcruntime140/concrt140 family
  d3dcompiler_47           -> d3dcompiler_47.dll
  xna                      -> the XNA framework surface (FNA path)
  openal                   -> openal32.dll
  physx                    -> physxloader.dll
"""
import json
import re
import sys

RUNTIME_SHIMS = {
    "vcrun2015": "msvcp140.dll:bridge_msvcrt,vcruntime140.dll:bridge_msvcrt,concrt140.dll:bridge_msvcrt",
    "vcrun2017": "msvcp140.dll:bridge_msvcrt,vcruntime140.dll:bridge_msvcrt,concrt140.dll:bridge_msvcrt",
    "vcrun2019": "msvcp140.dll:bridge_msvcrt,vcruntime140.dll:bridge_msvcrt,concrt140.dll:bridge_msvcrt",
    "vcrun2022": "msvcp140.dll:bridge_msvcrt,vcruntime140.dll:bridge_msvcrt,concrt140.dll:bridge_msvcrt",
    "vcrun2013": "msvcp120.dll:bridge_msvcrt,msvcr120.dll:bridge_msvcrt",
    "vcrun2012": "msvcp110.dll:bridge_msvcrt,msvcr110.dll:bridge_msvcrt",
    "vcrun2010": "msvcp100.dll:bridge_msvcrt,msvcr100.dll:bridge_msvcrt",
    "d3dcompiler_47": "d3dcompiler_47.dll:bridge_d3dcompiler",
    "d3dcompiler_43": "d3dcompiler_43.dll:bridge_d3dcompiler",
    "xna": "microsoft.xna.framework.dll:bridge_fna",
    "openal": "openal32.dll:bridge_openal",
    "physx": "physxloader.dll:bridge_physx",
    "xact": "xactengine3_7.dll:bridge_audio",
    "xaudio": "xaudio2_7.dll:bridge_audio",
}


def norm_key(name: str) -> str:
    return re.sub(r"[^a-z0-9]", "", name.lower())


def cstr(s) -> str:
    if s is None:
        return "nullptr"
    return json.dumps(str(s), ensure_ascii=False)


ENGINE_TYPES = {
    "unknown": 0,
    "unity_il2cpp": 1,
    "unity_mono": 2,
    "unreal": 3,
    "godot": 4,
    "gamemaker": 5,
    "fna_xna": 6,
    "source": 7,
    "custom_native": 8,
    "managed_dotnet": 9,
    "universal": 10,
    "adobe_air": 11,
}


def main() -> int:
    src_path = sys.argv[1] if len(sys.argv) > 1 else "data/game-needs.json"
    out_path = sys.argv[2] if len(sys.argv) > 2 else "src/trt/gen_game_needs.inc"
    engine_path = sys.argv[3] if len(sys.argv) > 3 else "data/engine-needs.json"
    records = json.load(open(src_path))
    rows = []
    feed = []  # live-feed records (same data, JSON form, shims derived)
    seen = set()
    appids = set()
    for r in records:
        key = norm_key(r["game"])
        aliases = list(dict.fromkeys(norm_key(x) for x in r.get("aliases", [])))
        aliases = [alias for alias in aliases if alias and alias != key]
        keys = {key, *aliases}
        if not key or seen.intersection(keys):
            raise ValueError(f"Missing or duplicate title key for {r['game']}")
        seen.update(keys)
        appid = r.get("steam_appid") or 0
        if type(appid) is not int or not 0 <= appid <= 0xffffffff:
            raise ValueError(f"Invalid AppID for {r['game']}")
        if appid and appid in appids:
            raise ValueError(f"Duplicate AppID {appid}")
        appids.add(appid)
        runtimes = [str(x).lower() for x in r.get("runtimes", [])]
        shims = []
        for rt in runtimes:
            for pair in RUNTIME_SHIMS.get(rt, "").split(","):
                if pair and pair not in shims:
                    shims.append(pair)
        ac = r.get("anticheat") or "none"
        tfx_upscale = r.get("tfx_upscale", False)
        if type(tfx_upscale) is not bool:
            raise ValueError(f"tfx_upscale for {r['game']} must be boolean")
        tfx_mode = str(r.get("tfx_mode") or "auto").lower()
        if tfx_mode not in ("auto", "fsr1", "integer", "rcas"):
            raise ValueError(f"tfx_mode {tfx_mode!r} for {r['game']} is invalid")
        tfx_w = r.get("tfx_internal_width", 0) or 0
        tfx_h = r.get("tfx_internal_height", 0) or 0
        if (type(tfx_w) is not int or tfx_w < 0 or tfx_w > 3840 or
                type(tfx_h) is not int or tfx_h < 0 or tfx_h > 2160):
            raise ValueError(f"tfx internal dimensions for {r['game']} are invalid")
        tfx_fg_enabled = r.get("tfx_fg_enabled", False)
        if type(tfx_fg_enabled) is not bool:
            raise ValueError(f"tfx_fg_enabled for {r['game']} must be boolean")
        tfx_fg_depth = str(r.get("tfx_fg_depth") or "flow-only").lower()
        if tfx_fg_depth not in ("depth", "flow-only", "unknown"):
            raise ValueError(f"tfx_fg_depth {tfx_fg_depth!r} for {r['game']} is invalid")
        tfx_fg_reason = str(r.get("tfx_fg_reason") or "")
        feed.append(
            {
                "game": r["game"],
                "aliases": aliases,
                "steam_appid": appid,
                "engine_detail": r.get("engine_detail") or "",
                "scripting": r.get("scripting") or "",
                "anticheat": ac,
                "runtimes": runtimes,
                "shims": shims,
                "notes": r.get("notes") or "",
                "sources": list(r.get("source_urls", [])),
                "dll_overrides": [str(x) for x in r.get("dll_overrides", [])],
                "env_flags": [str(x) for x in r.get("env_flags", [])],
                "tfx_upscale": tfx_upscale,
                "tfx_mode": tfx_mode,
                "tfx_internal_width": tfx_w,
                "tfx_internal_height": tfx_h,
                "tfx_fg_enabled": tfx_fg_enabled,
                "tfx_fg_depth": tfx_fg_depth,
                "tfx_fg_reason": tfx_fg_reason,
            }
        )
        overrides = [str(x) for x in r.get("dll_overrides", [])]
        for o in overrides:
            if ":" not in o:
                raise ValueError(f"dll_overrides entry {o!r} for {r['game']} must be 'module:bridge'")
        envflags = [str(x) for x in r.get("env_flags", [])]
        for e in envflags:
            if "=" not in e:
                raise ValueError(f"env_flags entry {e!r} for {r['game']} must be 'KEY=VALUE'")
        rows.append(
            "  {%s, %s, %s, %s, %d, %s, %s, %s, %u, %s, %s, %s, %s, %d, %s, %u, %u, %d, %s, %s},"
            % (
                cstr(key),
                cstr(r.get("engine_detail") or ""),
                cstr(r.get("scripting") or ""),
                cstr(r["game"]),
                0 if ac.lower() == "none" else 1,
                cstr(",".join(runtimes)),
                cstr(",".join(shims)),
                cstr(r.get("notes") or ""),
                appid,
                cstr(",".join(r.get("source_urls", []))),
                cstr(",".join(aliases)),
                cstr(",".join(overrides)),
                cstr(",".join(envflags)),
                1 if tfx_upscale else 0,
                cstr(tfx_mode),
                tfx_w,
                tfx_h,
                1 if tfx_fg_enabled else 0,
                cstr(tfx_fg_depth),
                cstr(tfx_fg_reason),
            )
        )
    with open(out_path, "w") as f:
        f.write("// GENERATED by tools/gen_game_needs.py from data/game-needs.json.\n")
        f.write("// Do not edit by hand — edit the JSON and regenerate.\n")
        f.write("// Fields: key, engine_detail, scripting, name, anticheat,\n")
        f.write("//         runtimes, shims, notes, appid, sources, normalized aliases,\n")
        f.write("//         dll_overrides ('module:bridge' csv), env_flags ('KEY=VALUE' csv),\n")
        f.write("//         tfx_upscale, tfx_mode, tfx_internal_width, tfx_internal_height,\n")
        f.write("//         tfx_fg_enabled, tfx_fg_depth, tfx_fg_reason.\n")
        f.write("static const trt_needs_row k_game_needs[] = {\n")
        f.write("\n".join(rows))
        f.write("\n};\n")
        f.write("static const int k_game_needs_count =\n")
        f.write("    (int)(sizeof(k_game_needs) / sizeof(k_game_needs[0]));\n")
        f.write("\n// Runtime id -> the bridge-serviced modules that satisfy it\n")
        f.write("// (module names only; routes are checked live against the\n")
        f.write("// module catalog by the launch preflight).\n")
        f.write("static const trt_runtime_row k_runtime_modules[] = {\n")
        for rt in sorted(RUNTIME_SHIMS):
            mods = sorted({p.split(":")[0] for p in RUNTIME_SHIMS[rt].split(",") if p})
            f.write("  {%s, %s},\n" % (cstr(rt), cstr(",".join(mods))))
        f.write("};\n")
        f.write("static const int k_runtime_modules_count =\n")
        f.write("    (int)(sizeof(k_runtime_modules) / sizeof(k_runtime_modules[0]));\n")
        # General engine profiles: what an engine's runtime always needs,
        # independent of the title. This is the composition layer — the
        # per-game table above is only an exception list on top of it.
        engine_records = json.load(open(engine_path))
        f.write("\n// General engine requirement profiles, keyed by\n")
        f.write("// trt_engine_type. Fields: engine_type, runtimes (csv),\n")
        f.write("// shims (csv of module:bridge), notes, tfx_fg_enabled, tfx_fg_depth, tfx_fg_reason.\n")
        f.write("static const trt_engine_needs_row k_engine_needs[] = {\n")
        for r in engine_records:
            et = ENGINE_TYPES[r["engine"]]
            shims = list(r.get("shims", []))
            for rt in r.get("runtimes", []):
                for pair in RUNTIME_SHIMS.get(rt, "").split(","):
                    if pair and pair not in shims:
                        shims.append(pair)
            eng_fg = bool(r.get("tfx_fg_enabled", False))
            eng_depth = str(r.get("tfx_fg_depth") or "flow-only").lower()
            if eng_depth not in ("depth", "flow-only", "unknown"):
                raise ValueError(f"tfx_fg_depth {eng_depth!r} for engine {r['engine']} is invalid")
            f.write(
                "  {%d, %s, %s, %s, %d, %s, %s},\n"
                % (
                    et,
                    cstr(",".join(r.get("runtimes", []))),
                    cstr(",".join(shims)),
                    cstr(r.get("notes") or ""),
                    1 if eng_fg else 0,
                    cstr(eng_depth),
                    cstr(r.get("tfx_fg_reason") or ""),
                )
            )
        f.write("};\n")
        f.write("static const int k_engine_needs_count =\n")
        f.write("    (int)(sizeof(k_engine_needs) / sizeof(k_engine_needs[0]));\n")
    # Test fixtures never ship in the published feed.
    feed = [rec for rec in feed
            if not str(rec.get("notes") or "").startswith("TEST FIXTURE")]
    if len(sys.argv) > 4:
        # Live feed for the console: the same records as JSON, with the
        # derived shims included, so the app can fetch new knowledge
        # without a rebuild (see src/trt/needs_live.cpp).
        with open(sys.argv[4], "w") as f:
            json.dump(feed, f, indent=1, ensure_ascii=False)
            f.write("\n")
        print(f"wrote {sys.argv[4]}: {len(feed)} live-feed records")
    print(f"wrote {out_path}: {len(rows)} game-needs records")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
