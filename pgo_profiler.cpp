// PGO Profiler & Bench — Kerosene addon
// Two modes: PGO profiling (teleport + wait) and Bench (teleport + frametime measurement).
// No ViceHook.lib needed: natives resolved at runtime via GetProcAddress.

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>

#include "kerosene_addon.h"

// ── ViceHook runtime resolution ─────────────────────────────────────────────

typedef void(__cdecl* NativeInit_t)(uint64_t);
typedef void(__cdecl* NativePush64_t)(uint64_t);
typedef uint64_t*(__cdecl* NativeCall_t)();
typedef void(__cdecl* ScriptWait_t)(DWORD);

static NativeInit_t   g_nativeInit   = nullptr;
static NativePush64_t g_nativePush64 = nullptr;
static NativeCall_t   g_nativeCall   = nullptr;
static ScriptWait_t   g_scriptWait   = nullptr;

static bool resolve_vicehook() {
    HMODULE vh = GetModuleHandleA("ViceHook.dll");
    if (!vh) return false;
    g_nativeInit   = (NativeInit_t)  GetProcAddress(vh, "nativeInit");
    g_nativePush64 = (NativePush64_t)GetProcAddress(vh, "nativePush64");
    g_nativeCall   = (NativeCall_t)  GetProcAddress(vh, "nativeCall");
    g_scriptWait   = (ScriptWait_t)  GetProcAddress(vh, "scriptWait");
    return g_nativeInit && g_nativePush64 && g_nativeCall && g_scriptWait;
}

// ── Native helpers ──────────────────────────────────────────────────────────

#pragma pack(push, 1)
struct Entity  { uint64_t a = 0, b = 0; };
struct Vector3 { float x = 0, y = 0, z = 0; float _w = 0; };
#pragma pack(pop)

static void push_int(int v)     { g_nativePush64(static_cast<uint64_t>(v)); }
static void push_float(float v) { uint64_t c = 0; memcpy(&c, &v, 4); g_nativePush64(c); }
static void push_entity(Entity e) { g_nativePush64(e.a); g_nativePush64(e.b); }
static void push_vec3(Vector3 v) {
    uint64_t c1 = 0, c2 = 0;
    memcpy(&c1, &v, 8);
    memcpy(&c2, reinterpret_cast<char*>(&v) + 8, 8);
    g_nativePush64(c1);
    g_nativePush64(c2);
}

static Entity player_ped_id() {
    g_nativeInit(0x6471F11FF69D8A77ull);
    uint64_t* r = g_nativeCall();
    Entity e; memcpy(&e, r, 16); return e;
}

static Vector3 get_entity_coords(Entity ped) {
    g_nativeInit(0x6C660BB25792A0F9ull);
    push_entity(ped);
    push_int(0);
    uint64_t* r = g_nativeCall();
    Vector3 v; memcpy(&v, r, 16); return v;
}

static void set_entity_coords(Entity ped, Vector3 pos) {
    g_nativeInit(0xF9F5FD94F97BC258ull);
    push_entity(ped);
    push_vec3(pos);
    push_int(0); push_int(0); push_int(0); push_int(0);
    push_float(0.0f);
    g_nativeCall();
}

// ── Frametime measurement ───────────────────────────────────────────────────

static LARGE_INTEGER g_qpc_freq;

static double qpc_ms() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * 1000.0 / static_cast<double>(g_qpc_freq.QuadPart);
}

struct BenchStats {
    char name[64];
    size_t samples;
    double min_ms, max_ms, avg_ms;
    double p1_ms, p5_ms, p50_ms, p95_ms, p99_ms;
    double stdev_ms;
};

static BenchStats compute_stats(const char* name, std::vector<double>& frames) {
    BenchStats s = {};
    strncpy(s.name, name, sizeof(s.name) - 1);
    s.samples = frames.size();
    if (frames.empty()) return s;

    std::sort(frames.begin(), frames.end());
    size_t n = frames.size();

    s.min_ms = frames.front();
    s.max_ms = frames.back();

    double sum = 0;
    for (auto v : frames) sum += v;
    s.avg_ms = sum / n;

    double var = 0;
    for (auto v : frames) var += (v - s.avg_ms) * (v - s.avg_ms);
    s.stdev_ms = sqrt(var / n);

    auto pct = [&](double p) -> double {
        double idx = p * (n - 1);
        size_t lo = static_cast<size_t>(idx);
        double frac = idx - lo;
        if (lo + 1 >= n) return frames.back();
        return frames[lo] * (1.0 - frac) + frames[lo + 1] * frac;
    };
    s.p1_ms  = pct(0.01);
    s.p5_ms  = pct(0.05);
    s.p50_ms = pct(0.50);
    s.p95_ms = pct(0.95);
    s.p99_ms = pct(0.99);

    return s;
}

// ── Addon state ─────────────────────────────────────────────────────────────

struct Location {
    char name[64];
    float x, y, z;
};

static const KeroseneApiV1* g_api       = nullptr;
static void*                g_ctx       = nullptr;
static int32_t              g_duration  = 60;  // seconds per location
static int32_t              g_settle    = 5;   // seconds to wait before measuring
static bool                 g_running   = false;
static bool                 g_vh_ok     = false;
static char                 g_bench_tag[128] = "default";

static std::vector<Location> g_locations;
static char g_data_dir[512] = {};

// ── File I/O ────────────────────────────────────────────────────────────────

static std::string locations_path() {
    return std::string(g_data_dir) + "locations.txt";
}

static void save_locations() {
    FILE* f = fopen(locations_path().c_str(), "w");
    if (!f) return;
    for (auto& loc : g_locations)
        fprintf(f, "%s %.2f %.2f %.2f\n", loc.name, loc.x, loc.y, loc.z);
    fclose(f);
}

static void load_locations() {
    g_locations.clear();
    FILE* f = fopen(locations_path().c_str(), "r");
    if (!f) return;
    Location loc;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%63s %f %f %f", loc.name, &loc.x, &loc.y, &loc.z) == 4)
            g_locations.push_back(loc);
    }
    fclose(f);
}

static std::string bench_csv_path() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[512];
    snprintf(buf, sizeof(buf), "%sbench_%04d%02d%02d_%02d%02d%02d_%s.csv",
             g_data_dir, st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, g_bench_tag);
    return std::string(buf);
}

static void write_bench_csv(const std::vector<BenchStats>& results, const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "location,samples,min_ms,avg_ms,p1_ms,p5_ms,p50_ms,p95_ms,p99_ms,max_ms,stdev_ms\n");
    for (auto& r : results) {
        fprintf(f, "%s,%zu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n",
                r.name, r.samples,
                r.min_ms, r.avg_ms, r.p1_ms, r.p5_ms, r.p50_ms,
                r.p95_ms, r.p99_ms, r.max_ms, r.stdev_ms);
    }
    fclose(f);
}

// ── Callbacks ───────────────────────────────────────────────────────────────

static void on_save_location(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); return; }

    Vector3 pos = get_entity_coords(ped);
    Location loc;
    snprintf(loc.name, sizeof(loc.name), "spot_%zu", g_locations.size() + 1);
    loc.x = pos.x; loc.y = pos.y; loc.z = pos.z;
    g_locations.push_back(loc);
    save_locations();

    char msg[128];
    snprintf(msg, sizeof(msg), "Saved #%zu: %.1f, %.1f, %.1f", g_locations.size(), pos.x, pos.y, pos.z);
    g_api->notify(g_ctx, msg);
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);
}

static void on_clear_locations(void*) {
    g_locations.clear();
    save_locations();
    g_api->notify(g_ctx, "All locations cleared");
}

// ── PGO run (teleport + wait, no measurement) ──────────────────────────────

static void pgo_run_job(void*) {
    if (g_locations.empty()) {
        g_api->notify(g_ctx, "No locations saved");
        g_running = false;
        return;
    }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); g_running = false; return; }

    char msg[128];
    size_t total = g_locations.size();

    g_api->notify(g_ctx, "PGO run starting...");
    g_api->log(g_ctx, KEROSENE_LOG_INFO, "PGO profiling run started");

    for (size_t i = 0; i < total; i++) {
        auto& loc = g_locations[i];
        Vector3 target = { loc.x, loc.y, loc.z, 0 };
        set_entity_coords(ped, target);

        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — waiting %ds", i + 1, total, loc.name, g_duration);
        g_api->notify(g_ctx, msg);
        g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);

        g_scriptWait(static_cast<DWORD>(g_duration * 1000));
    }

    g_api->notify(g_ctx, "PGO run complete!");
    g_api->log(g_ctx, KEROSENE_LOG_INFO, "PGO profiling run complete");
    g_running = false;
}

static void on_start_pgo(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_running) { g_api->notify(g_ctx, "Run already in progress"); return; }
    g_running = true;
    if (g_api->post_job(g_ctx, "PGO profiling run", pgo_run_job, nullptr) != KEROSENE_OK) {
        g_api->notify(g_ctx, "Failed to start job");
        g_running = false;
    }
}

// ── Bench run (teleport + frametime measurement + CSV) ──────────────────────

static void bench_run_job(void*) {
    if (g_locations.empty()) {
        g_api->notify(g_ctx, "No locations saved");
        g_running = false;
        return;
    }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); g_running = false; return; }

    char msg[256];
    size_t total = g_locations.size();
    std::vector<BenchStats> results;

    snprintf(msg, sizeof(msg), "Bench starting: %zu locations, %ds settle, %ds sample, tag=%s",
             total, g_settle, g_duration, g_bench_tag);
    g_api->notify(g_ctx, msg);
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);

    for (size_t i = 0; i < total; i++) {
        auto& loc = g_locations[i];
        Vector3 target = { loc.x, loc.y, loc.z, 0 };
        set_entity_coords(ped, target);

        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — settling %ds...", i + 1, total, loc.name, g_settle);
        g_api->notify(g_ctx, msg);

        // settle: let streaming/LOD load
        g_scriptWait(static_cast<DWORD>(g_settle * 1000));

        // sample frametimes
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — sampling %ds...", i + 1, total, loc.name, g_duration);
        g_api->notify(g_ctx, msg);

        std::vector<double> frames;
        frames.reserve(g_duration * 60); // rough estimate

        double bench_start = qpc_ms();
        double deadline = bench_start + g_duration * 1000.0;

        double t0 = qpc_ms();
        while (true) {
            g_scriptWait(0); // yield one frame
            double t1 = qpc_ms();
            double ft = t1 - t0;
            if (ft > 0.1 && ft < 500.0) // ignore outliers (pauses, alt-tabs)
                frames.push_back(ft);
            t0 = t1;
            if (t1 >= deadline) break;
        }

        BenchStats stats = compute_stats(loc.name, frames);
        results.push_back(stats);

        snprintf(msg, sizeof(msg), "[%zu/%zu] %s: avg=%.1fms p95=%.1fms p99=%.1fms (%zu samples)",
                 i + 1, total, loc.name, stats.avg_ms, stats.p95_ms, stats.p99_ms, stats.samples);
        g_api->notify(g_ctx, msg);
        g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);
    }

    // overall stats
    std::vector<double> all_avgs;
    for (auto& r : results) all_avgs.push_back(r.avg_ms);
    if (!all_avgs.empty()) {
        double sum = 0, worst_p99 = 0;
        for (auto& r : results) {
            sum += r.avg_ms;
            if (r.p99_ms > worst_p99) worst_p99 = r.p99_ms;
        }
        double overall_avg = sum / results.size();
        snprintf(msg, sizeof(msg), "Bench done: avg=%.1fms worst_p99=%.1fms across %zu spots",
                 overall_avg, worst_p99, results.size());
        g_api->notify(g_ctx, msg);
        g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);
    }

    // write CSV
    std::string csv = bench_csv_path();
    write_bench_csv(results, csv.c_str());
    snprintf(msg, sizeof(msg), "CSV: %s", csv.c_str());
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);

    g_running = false;
}

static void on_start_bench(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_running) { g_api->notify(g_ctx, "Run already in progress"); return; }
    g_running = true;
    if (g_api->post_job(g_ctx, "Bench run", bench_run_job, nullptr) != KEROSENE_OK) {
        g_api->notify(g_ctx, "Failed to start job");
        g_running = false;
    }
}

// ── Menu callbacks ──────────────────────────────────────────────────────────

static void on_duration_change(void*, int32_t val) { g_duration = val; }
static void on_settle_change(void*, int32_t val)   { g_settle = val; }
static void on_count_text(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "%zu location(s)", g_locations.size());
}
static void on_tag_change(void*, const char* val) {
    strncpy(g_bench_tag, val, sizeof(g_bench_tag) - 1);
    g_bench_tag[sizeof(g_bench_tag) - 1] = '\0';
}

// ── Addon entry points ─────────────────────────────────────────────────────

extern "C" KEROSENE_EXPORT int32_t KEROSENE_CALL
kerosene_addon_info(KeroseneAddonInfoV1* out) {
    memset(out, 0, sizeof(*out));
    out->size      = sizeof(*out);
    out->abi_major = KEROSENE_ADDON_ABI_MAJOR;
    out->abi_minor = KEROSENE_ADDON_ABI_MINOR;
    out->flags     = 0;
    strncpy(out->id,      "io.github.mykimy.pgo-profiler", sizeof(out->id) - 1);
    strncpy(out->name,    "PGO Profiler & Bench",          sizeof(out->name) - 1);
    strncpy(out->version, "2.0.0",                         sizeof(out->version) - 1);
    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT int32_t KEROSENE_CALL
kerosene_addon_init(const KeroseneApiV1* api) {
    if (api->abi_major != KEROSENE_ADDON_ABI_MAJOR)
        return KEROSENE_UNSUPPORTED_ABI;

    QueryPerformanceFrequency(&g_qpc_freq);

    g_api   = api;
    g_ctx   = api->context;
    g_vh_ok = resolve_vicehook();

    api->get_data_dir(g_ctx, g_data_dir, sizeof(g_data_dir));
    load_locations();

    KeroMenu menu = api->menu_create(g_ctx, "PGO & Bench");
    if (!menu) return KEROSENE_ERROR;

    // ── Locations ──
    api->add_header(g_ctx, menu, "Locations");
    api->add_info(g_ctx, menu, "Saved", "Number of recorded spots", on_count_text, nullptr);
    api->add_action(g_ctx, menu, "Save Current Location",
                    "Record the player's current position", on_save_location, nullptr);
    api->add_action(g_ctx, menu, "Clear All Locations",
                    "Remove all saved locations", on_clear_locations, nullptr);

    // ── Settings ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Settings");

    KeroItem dur = api->add_int(g_ctx, menu, "Duration per spot",
                                "Seconds at each location (PGO: wait, Bench: sample)",
                                60, 15, 180, 15, "%ds", on_duration_change, nullptr);
    api->item_set_saved(g_ctx, dur, 1);

    KeroItem stl = api->add_int(g_ctx, menu, "Settle time",
                                "Seconds to wait after teleport before bench measurement",
                                5, 2, 30, 1, "%ds", on_settle_change, nullptr);
    api->item_set_saved(g_ctx, stl, 1);

    if (KEROSENE_API_HAS(api, add_text_input)) {
        KeroItem tag = api->add_text_input(g_ctx, menu, "Bench tag",
                                           "Label for the CSV filename (e.g. pgo, normal, v063)",
                                           "Tag name", "default", on_tag_change, nullptr);
        api->item_set_saved(g_ctx, tag, 1);
    }

    // ── Actions ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Run");

    api->add_action(g_ctx, menu, "Start PGO Run",
                    "Teleport through locations with pauses (no measurement)",
                    on_start_pgo, nullptr);

    api->add_action(g_ctx, menu, "Start Bench Run",
                    "Teleport + measure frametime at each location, export CSV",
                    on_start_bench, nullptr);

    if (!g_vh_ok)
        api->log(g_ctx, KEROSENE_LOG_WARNING, "ViceHook.dll not found");
    else
        api->log(g_ctx, KEROSENE_LOG_INFO, "PGO Profiler & Bench ready");

    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT void KEROSENE_CALL
kerosene_addon_shutdown(void) {
    g_running = false;
    g_locations.clear();
}
