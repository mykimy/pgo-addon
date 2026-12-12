// PGO Profiler — Kerosene addon for automated PGO profiling runs
// Saves player locations, then replays them with pauses for LLVM profile capture.
// No ViceHook.lib needed: natives resolved at runtime via GetProcAddress.

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>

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
    push_int(0); // alive = FALSE
    uint64_t* r = g_nativeCall();
    Vector3 v; memcpy(&v, r, 16); return v;
}

static void set_entity_coords(Entity ped, Vector3 pos) {
    g_nativeInit(0xF9F5FD94F97BC258ull);
    push_entity(ped);
    push_vec3(pos);
    push_int(0); push_int(0); push_int(0); push_int(0); // axis flags
    push_float(0.0f); // heading
    g_nativeCall();
}

// ── Addon state ─────────────────────────────────────────────────────────────

struct Location {
    char name[64];
    float x, y, z;
};

static const KeroseneApiV1* g_api   = nullptr;
static void*                g_ctx   = nullptr;
static int32_t              g_duration   = 60; // seconds per location
static bool                 g_running    = false;
static bool                 g_vh_ok      = false;

static std::vector<Location> g_locations;
static char g_data_dir[512] = {};

// ── File I/O ────────────────────────────────────────────────────────────────

static std::string locations_path() {
    return std::string(g_data_dir) + "\\locations.txt";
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

// ── Callbacks ───────────────────────────────────────────────────────────────

static void on_save_location(void*) {
    if (!g_vh_ok) {
        g_api->notify(g_ctx, "ViceHook not available");
        return;
    }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) {
        g_api->notify(g_ctx, "No player ped found");
        return;
    }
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

static void pgo_run_job(void*) {
    if (g_locations.empty()) {
        g_api->notify(g_ctx, "No locations saved — save some first");
        g_running = false;
        return;
    }

    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) {
        g_api->notify(g_ctx, "No player ped");
        g_running = false;
        return;
    }

    char msg[128];
    size_t total = g_locations.size();
    int wait_ms = g_duration * 1000;

    g_api->notify(g_ctx, "PGO run starting...");
    g_api->log(g_ctx, KEROSENE_LOG_INFO, "PGO profiling run started");

    for (size_t i = 0; i < total; i++) {
        auto& loc = g_locations[i];
        Vector3 target;
        target.x = loc.x; target.y = loc.y; target.z = loc.z; target._w = 0;

        set_entity_coords(ped, target);

        snprintf(msg, sizeof(msg), "[%zu/%zu] %s (%.0f, %.0f, %.0f) — waiting %ds",
                 i + 1, total, loc.name, loc.x, loc.y, loc.z, g_duration);
        g_api->notify(g_ctx, msg);
        g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);

        g_scriptWait(static_cast<DWORD>(wait_ms));
    }

    g_api->notify(g_ctx, "PGO run complete!");
    g_api->log(g_ctx, KEROSENE_LOG_INFO, "PGO profiling run complete");
    g_running = false;
}

static void on_start_run(void*) {
    if (!g_vh_ok) {
        g_api->notify(g_ctx, "ViceHook not available");
        return;
    }
    if (g_running) {
        g_api->notify(g_ctx, "Run already in progress");
        return;
    }
    g_running = true;
    int32_t r = g_api->post_job(g_ctx, "PGO profiling run", pgo_run_job, nullptr);
    if (r != KEROSENE_OK) {
        g_api->notify(g_ctx, "Failed to start job (queue full?)");
        g_running = false;
    }
}

static void on_duration_change(void*, int32_t val) {
    g_duration = val;
}

static void on_count_text(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "%zu location(s)", g_locations.size());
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
    strncpy(out->name,    "PGO Profiler",                  sizeof(out->name) - 1);
    strncpy(out->version, "1.0.0",                         sizeof(out->version) - 1);
    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT int32_t KEROSENE_CALL
kerosene_addon_init(const KeroseneApiV1* api) {
    if (api->abi_major != KEROSENE_ADDON_ABI_MAJOR)
        return KEROSENE_UNSUPPORTED_ABI;

    g_api = api;
    g_ctx = api->context;
    g_vh_ok = resolve_vicehook();

    api->get_data_dir(g_ctx, g_data_dir, sizeof(g_data_dir));
    load_locations();

    KeroMenu menu = api->menu_create(g_ctx, "PGO Profiler");
    if (!menu) return KEROSENE_ERROR;

    api->add_header(g_ctx, menu, "Locations");

    api->add_info(g_ctx, menu, "Saved", "Number of recorded spots", on_count_text, nullptr);

    api->add_action(g_ctx, menu, "Save Current Location",
                    "Record the player's current position for the PGO run",
                    on_save_location, nullptr);

    api->add_action(g_ctx, menu, "Clear All Locations",
                    "Remove all saved locations",
                    on_clear_locations, nullptr);

    api->add_header(g_ctx, menu, "");

    api->add_header(g_ctx, menu, "Profiling Run");

    KeroItem dur = api->add_int(g_ctx, menu, "Duration per spot",
                                "Seconds to stay at each location",
                                60, 15, 180, 15, "%ds",
                                on_duration_change, nullptr);
    api->item_set_saved(g_ctx, dur, 1);

    api->add_action(g_ctx, menu, "Start PGO Run",
                    "Teleport through all saved locations with pauses",
                    on_start_run, nullptr);

    if (!g_vh_ok)
        api->log(g_ctx, KEROSENE_LOG_WARNING,
                 "ViceHook.dll not found — natives unavailable");
    else
        api->log(g_ctx, KEROSENE_LOG_INFO,
                 "PGO Profiler ready (ViceHook OK)");

    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT void KEROSENE_CALL
kerosene_addon_shutdown(void) {
    g_running = false;
    g_locations.clear();
}
