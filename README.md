# PGO Profiler & Bench — Kerosene Addon

Automated PGO profiling and benchmarking for Vodka/Larp.

## Two modes

### PGO Run
Teleports through saved locations with pauses. For use with an LLVM-instrumented
Vodka build — the periodic profile flush captures diverse code paths.

### Bench Run
Teleports through saved locations, waits for streaming to settle, then measures
frametime per frame via `QueryPerformanceCounter`. Exports a CSV with per-location
stats: min, avg, P1, P5, P50, P95, P99, max, stdev.

Use it to compare builds (PGO vs normal, v0.6.3 vs v0.6.4) on the same route.

## Usage

1. Copy `PGOProfiler.asi` to `mods/Kerosene/addons/`
2. Launch the game
3. Open Kerosene menu → Addons → **PGO & Bench**
4. Travel to interesting locations and press **Save Current Location** at each
5. Press **Start PGO Run** or **Start Bench Run**

### Settings
- **Duration per spot** — PGO: wait time; Bench: sample duration (15–180s)
- **Settle time** — seconds after teleport before bench measurement starts (2–30s)
- **Bench tag** — label for the CSV filename (e.g. `pgo`, `normal`, `v063`)

### CSV output
Bench results are saved to `mods/Kerosene/addons/io.github.mykimy.pgo-profiler/`:
```
bench_20261212_143025_pgo.csv
bench_20261212_144512_normal.csv
```

## Build

Requires MSVC (Visual Studio or Build Tools):
```
build.bat
```

Or push to GitHub and download the artifact from Actions.
