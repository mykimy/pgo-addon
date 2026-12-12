# PGO Profiler — Kerosene Addon

Automated PGO (Profile-Guided Optimization) profiling for Vodka/Larp.
Saves player locations and replays them with pauses, so the LLVM instrumented
build captures diverse code paths.

## Usage

1. Copy `PGOProfiler.asi` to `mods/Kerosene/addons/`
2. Launch the game with an instrumented Vodka build (PGO feature enabled)
3. Open Kerosene menu → Addons → PGO Profiler
4. Travel to interesting locations and press **Save Current Location** at each
5. Once you have 5–10 spots, press **Start PGO Run**
6. The addon teleports through every saved location, waiting at each one
7. When done, exit with Ctrl+F10 (clean exit hotkey)

## Build

Requires MSVC (Visual Studio or Build Tools):

```
build.bat
```

Or push to GitHub and download the artifact from Actions.

## How it works

- Resolves ViceHook native functions at runtime (no .lib linking)
- Uses Kerosene's `post_job` API for the teleport loop (fiber with WAIT)
- Calls `PLAYER_PED_ID` + `SET_ENTITY_COORDS` natives
- Locations saved to `mods/Kerosene/addons/io.github.mykimy.pgo-profiler/locations.txt`
- Duration per spot is configurable (15–180s, default 60s)
