// PGO Profiler & Bench — Kerosene addon
// Modes: PGO profiling (teleport + wait), Bench (teleport + PresentMon), Drive Bench (sections).
// No ViceHook.lib needed: natives resolved at runtime via GetProcAddress.
// PresentMon launched as sidecar for accurate present-to-present frametime capture.

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>

#include "kerosene_addon.h"

// ── DLL module handle (for locating files next to .asi) ─────────────────────

static HMODULE g_dll_module = nullptr;

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        g_dll_module = hModule;
    return TRUE;
}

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

static bool is_ped_in_any_vehicle(Entity ped) {
    g_nativeInit(0xE2DA35F466854298ull);
    push_entity(ped);
    push_int(0); push_int(0); push_int(0);
    uint64_t* r = g_nativeCall();
    return r && (*r != 0);
}

static Entity get_vehicle_ped_is_using(Entity ped) {
    g_nativeInit(0xE5D157829F6B52FE);
    push_entity(ped);
    push_int(0);
    uint64_t* r = g_nativeCall();
    Entity e; memcpy(&e, r, 16); return e;
}

static void task_vehicle_drive_to_coord(Entity ped, Entity vehicle, float x, float y, float z, float speed) {
    g_nativeInit(0x9A6288581D5D55D0ull);
    push_entity(ped);
    push_entity(vehicle);
    Vector3 dest = { x, y, z, 0 };
    push_vec3(dest);
    push_float(speed);
    push_int(0);
    push_int(0);
    push_int(786603);    // drivingMode: normal
    push_float(5.0f);
    push_float(-1.0f);
    g_nativeCall();
}

static float distance_3d(Vector3 a, Vector3 b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return sqrtf(dx*dx + dy*dy + dz*dz);
}

// ── Weather & time natives ─────────────────────────────────────────────────

static const char* WEATHER_PRESETS[] = {
    "CLEAR", "EXTRASUNNY", "CLOUDS", "OVERCAST", "RAIN", "THUNDER", "FOGGY"
};
static const int NUM_WEATHER_PRESETS = 7;

static const char* LOC_CATEGORIES[] = {
    "Highway", "City", "Beach", "Suburb", "Industrial", "Rural"
};
static const int NUM_LOC_CATEGORIES = 6;

static uint32_t get_hash_key(const char* str) {
    g_nativeInit(0x36D40BF6D8EA1B16ull);
    g_nativePush64(reinterpret_cast<uint64_t>(str));
    uint64_t* r = g_nativeCall();
    return r ? static_cast<uint32_t>(*r) : 0;
}

static void set_weather_type(const char* weather) {
    uint32_t hash = get_hash_key(weather);
    g_nativeInit(0x01F6A4A5A6E8B0E5ull);
    g_nativePush64(hash);
    push_int(1); push_int(0); push_int(0);
    push_float(1.0f);
    push_int(0); push_int(0);
    g_nativeCall();
}

static void set_clock_time(int hour, int minute, int second) {
    g_nativeInit(0x04D21127C5AD3A60ull);
    push_int(hour);
    push_int(minute);
    push_int(second);
    push_int(1);
    g_nativeCall();
}

// ── PresentMon sidecar ──────────────────────────────────────────────────────

static HANDLE g_pm_process = nullptr;
static char   g_pm_exe[512] = {};
static char   g_pm_csv[512] = {};

static bool find_presentmon() {
    if (g_dll_module) {
        char dir[512];
        DWORD len = GetModuleFileNameA(g_dll_module, dir, sizeof(dir));
        if (len > 0) {
            char* slash = strrchr(dir, '\\');
            if (slash) {
                slash[1] = '\0';
                char bundled[512];
                snprintf(bundled, sizeof(bundled), "%sPresentMon.exe", dir);
                if (GetFileAttributesA(bundled) != INVALID_FILE_ATTRIBUTES) {
                    strncpy(g_pm_exe, bundled, sizeof(g_pm_exe) - 1);
                    return true;
                }
            }
        }
    }

    static const char* fallbacks[] = {
        "C:\\Program Files (x86)\\RivaTuner Statistics Server\\Plugins\\Client\\PresentMonDataProvider\\PresentMon-2.3.1-x64-DLSS4.exe",
        "C:\\Program Files (x86)\\RivaTuner Statistics Server\\Plugins\\Client\\PresentMonDataProvider\\PresentMon-2.3.1-x64.exe",
    };
    for (auto path : fallbacks) {
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
            strncpy(g_pm_exe, path, sizeof(g_pm_exe) - 1);
            return true;
        }
    }

    g_pm_exe[0] = '\0';
    return false;
}

static bool start_presentmon(const char* csv_path) {
    if (!g_pm_exe[0]) return false;
    strncpy(g_pm_csv, csv_path, sizeof(g_pm_csv) - 1);

    char cmdline[2048];
    snprintf(cmdline, sizeof(cmdline),
             "\"%s\" --stop_existing_session --terminate_on_proc_exit "
             "--process_name vodka.exe --output_file \"%s\"",
             g_pm_exe, csv_path);

    STARTUPINFOA si = {}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessA(nullptr, cmdline, nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;

    CloseHandle(pi.hThread);
    g_pm_process = pi.hProcess;
    return true;
}

static void stop_presentmon() {
    if (!g_pm_process) return;
    TerminateProcess(g_pm_process, 0);
    WaitForSingleObject(g_pm_process, 3000);
    CloseHandle(g_pm_process);
    g_pm_process = nullptr;
}

// ── Data structures ─────────────────────────────────────────────────────────

struct Location {
    char name[64];
    int  category_idx;   // index into LOC_CATEGORIES
    char region[32];
    float x, y, z;
};

struct Section {
    char start_name[64];
    float start_x, start_y, start_z;
    char end_name[64];
    float end_x, end_y, end_z;
    int weather_idx;
    int hour;
    char vehicle[64];
};

// ── Addon state ─────────────────────────────────────────────────────────────

static const KeroseneApiV1* g_api       = nullptr;
static void*                g_ctx       = nullptr;
static int32_t              g_duration  = 60;
static int32_t              g_settle    = 5;
static int32_t              g_drive_speed = 150;
static int32_t              g_arrive_radius = 20;
static bool                 g_running   = false;
static bool                 g_vh_ok     = false;
static char                 g_bench_tag[128] = "default";

static std::vector<Location> g_locations;
static std::vector<Section>  g_sections;
static char g_data_dir[512] = {};

// location editing state
static int32_t g_loc_category = 0;
static char    g_loc_region[32] = "default";
static KeroItem g_loc_cat_item = 0;

// section editing state
static int32_t g_sec_weather = 0;
static int32_t g_sec_hour    = 12;
static char    g_sec_vehicle[64] = "default";
static bool    g_has_start   = false;
static Section g_pending;
static KeroItem g_wth_item   = 0;

// sub-menus for location picker
static KeroMenu g_start_menu = 0;
static KeroMenu g_end_menu   = 0;

// section navigation
static int32_t g_sec_nav_idx  = 0;
static KeroItem g_sec_nav_info = 0;

// ── File I/O ────────────────────────────────────────────────────────────────

static std::string locations_path() {
    return std::string(g_data_dir) + "locations.txt";
}

static void save_locations() {
    FILE* f = fopen(locations_path().c_str(), "w");
    if (!f) return;
    for (auto& loc : g_locations)
        fprintf(f, "%s %d %s %.2f %.2f %.2f\n",
                loc.name, loc.category_idx, loc.region, loc.x, loc.y, loc.z);
    fclose(f);
}

static void load_locations() {
    g_locations.clear();
    FILE* f = fopen(locations_path().c_str(), "r");
    if (!f) return;
    Location loc;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        int parsed = sscanf(line, "%63s %d %31s %f %f %f",
                            loc.name, &loc.category_idx, loc.region, &loc.x, &loc.y, &loc.z);
        if (parsed == 6) {
            if (loc.category_idx < 0 || loc.category_idx >= NUM_LOC_CATEGORIES)
                loc.category_idx = 1;
            g_locations.push_back(loc);
        } else if (parsed >= 4) {
            // backward compat: old format "name x y z"
            float fx, fy, fz;
            if (sscanf(line, "%63s %f %f %f", loc.name, &fx, &fy, &fz) == 4) {
                loc.category_idx = 1; // City
                strncpy(loc.region, "default", sizeof(loc.region));
                loc.x = fx; loc.y = fy; loc.z = fz;
                g_locations.push_back(loc);
            }
        }
    }
    fclose(f);
}

static std::string sections_path() {
    return std::string(g_data_dir) + "sections.txt";
}

static void save_sections() {
    FILE* f = fopen(sections_path().c_str(), "w");
    if (!f) return;
    for (auto& s : g_sections)
        fprintf(f, "%s %.2f %.2f %.2f %s %.2f %.2f %.2f %d %d %s\n",
                s.start_name, s.start_x, s.start_y, s.start_z,
                s.end_name, s.end_x, s.end_y, s.end_z,
                s.weather_idx, s.hour, s.vehicle);
    fclose(f);
}

static void load_sections() {
    g_sections.clear();
    FILE* f = fopen(sections_path().c_str(), "r");
    if (!f) return;
    Section s;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%63s %f %f %f %63s %f %f %f %d %d %63s",
                   s.start_name, &s.start_x, &s.start_y, &s.start_z,
                   s.end_name, &s.end_x, &s.end_y, &s.end_z,
                   &s.weather_idx, &s.hour, s.vehicle) == 11)
            g_sections.push_back(s);
    }
    fclose(f);
}

static std::string make_csv_path(const char* prefix) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[512];
    snprintf(buf, sizeof(buf), "%s%s_%04d%02d%02d_%02d%02d%02d_%s.csv",
             g_data_dir, prefix, st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, g_bench_tag);
    return std::string(buf);
}

// ── Teleport helper ─────────────────────────────────────────────────────────

static void teleport_to(float x, float y, float z) {
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) return;
    Vector3 pos = { x, y, z, 0 };
    set_entity_coords(ped, pos);
}

// ── Location picker sub-menus ───────────────────────────────────────────────

// callbacks need to know which location was picked and whether it's for start or end
static void on_pick_start_loc(void* user) {
    size_t idx = (size_t)(uintptr_t)user;
    if (idx >= g_locations.size()) return;
    auto& loc = g_locations[idx];

    teleport_to(loc.x, loc.y, loc.z);

    memset(&g_pending, 0, sizeof(g_pending));
    strncpy(g_pending.start_name, loc.name, sizeof(g_pending.start_name) - 1);
    g_pending.start_x = loc.x; g_pending.start_y = loc.y; g_pending.start_z = loc.z;
    g_has_start = true;

    char msg[128];
    snprintf(msg, sizeof(msg), "Start: %s [%s] — now pick an end", loc.name, LOC_CATEGORIES[loc.category_idx]);
    g_api->notify(g_ctx, msg);
}

static void on_pick_end_loc(void* user) {
    size_t idx = (size_t)(uintptr_t)user;
    if (idx >= g_locations.size()) return;
    if (!g_has_start) { g_api->notify(g_ctx, "Pick a start location first!"); return; }
    auto& loc = g_locations[idx];

    teleport_to(loc.x, loc.y, loc.z);

    strncpy(g_pending.end_name, loc.name, sizeof(g_pending.end_name) - 1);
    g_pending.end_x = loc.x; g_pending.end_y = loc.y; g_pending.end_z = loc.z;
    g_pending.weather_idx = g_sec_weather;
    g_pending.hour = g_sec_hour;
    strncpy(g_pending.vehicle, g_sec_vehicle, sizeof(g_pending.vehicle) - 1);
    g_sections.push_back(g_pending);
    save_sections();
    g_has_start = false;

    char msg[256];
    snprintf(msg, sizeof(msg), "Section #%zu: %s -> %s, %s, %dh, %s",
             g_sections.size(), g_pending.start_name, g_pending.end_name,
             WEATHER_PRESETS[g_pending.weather_idx], g_pending.hour, g_pending.vehicle);
    g_api->notify(g_ctx, msg);
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);
}

static void on_pick_nearest_end(void*) {
    if (!g_has_start) { g_api->notify(g_ctx, "Pick a start location first!"); return; }
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_locations.empty()) { g_api->notify(g_ctx, "No locations saved"); return; }

    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); return; }
    Vector3 pos = get_entity_coords(ped);

    float best_dist = 999999.0f;
    size_t best_idx = 0;
    for (size_t i = 0; i < g_locations.size(); i++) {
        Vector3 lp = { g_locations[i].x, g_locations[i].y, g_locations[i].z, 0 };
        float d = distance_3d(pos, lp);
        if (d < best_dist) { best_dist = d; best_idx = i; }
    }

    on_pick_end_loc((void*)(uintptr_t)best_idx);
}

static void rebuild_location_menus() {
    if (!g_api || !g_start_menu || !g_end_menu) return;
    if (!KEROSENE_API_HAS(g_api, menu_clear)) return;

    g_api->menu_clear(g_ctx, g_start_menu);
    g_api->menu_clear(g_ctx, g_end_menu);

    // End menu: Nearest at the top
    g_api->add_action(g_ctx, g_end_menu, ">> Nearest location <<",
                      "Closest saved location to your current position",
                      on_pick_nearest_end, nullptr);
    g_api->add_header(g_ctx, g_end_menu, "");

    // group locations by category
    for (int cat = 0; cat < NUM_LOC_CATEGORIES; cat++) {
        bool has_any = false;
        for (auto& loc : g_locations)
            if (loc.category_idx == cat) { has_any = true; break; }
        if (!has_any) continue;

        g_api->add_header(g_ctx, g_start_menu, LOC_CATEGORIES[cat]);
        g_api->add_header(g_ctx, g_end_menu, LOC_CATEGORIES[cat]);

        for (size_t i = 0; i < g_locations.size(); i++) {
            if (g_locations[i].category_idx != cat) continue;
            auto& loc = g_locations[i];
            char desc[128];
            snprintf(desc, sizeof(desc), "%s — %.0f, %.0f, %.0f", loc.region, loc.x, loc.y, loc.z);
            g_api->add_action(g_ctx, g_start_menu, loc.name, desc,
                              on_pick_start_loc, (void*)(uintptr_t)i);
            g_api->add_action(g_ctx, g_end_menu, loc.name, desc,
                              on_pick_end_loc, (void*)(uintptr_t)i);
        }
    }
}

// ── Location callbacks ─────────────────────────────────────────────────────

static void on_save_location(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); return; }

    Vector3 pos = get_entity_coords(ped);
    Location loc;
    snprintf(loc.name, sizeof(loc.name), "spot_%zu", g_locations.size() + 1);
    loc.category_idx = g_loc_category;
    strncpy(loc.region, g_loc_region, sizeof(loc.region) - 1);
    loc.x = pos.x; loc.y = pos.y; loc.z = pos.z;
    g_locations.push_back(loc);
    save_locations();
    rebuild_location_menus();

    // register in Kerosene's global Teleport > Locations
    if (KEROSENE_API_HAS(g_api, add_location))
        g_api->add_location(g_ctx, loc.name, loc.x, loc.y, loc.z,
                            loc.region, nullptr, LOC_CATEGORIES[loc.category_idx]);

    char msg[128];
    snprintf(msg, sizeof(msg), "Saved #%zu [%s/%s]: %.1f, %.1f, %.1f",
             g_locations.size(), LOC_CATEGORIES[loc.category_idx], loc.region,
             pos.x, pos.y, pos.z);
    g_api->notify(g_ctx, msg);
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);
}

static void on_clear_locations(void*) {
    g_locations.clear();
    save_locations();
    rebuild_location_menus();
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

    for (size_t i = 0; i < total; i++) {
        auto& loc = g_locations[i];
        Vector3 target = { loc.x, loc.y, loc.z, 0 };
        set_entity_coords(ped, target);
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — waiting %ds", i + 1, total, loc.name, g_duration);
        g_api->notify(g_ctx, msg);
        g_scriptWait(static_cast<DWORD>(g_duration * 1000));
    }

    g_api->notify(g_ctx, "PGO run complete!");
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

// ── Bench run (teleport + PresentMon capture) ──────────────────────────────

static void bench_run_job(void*) {
    if (g_locations.empty()) {
        g_api->notify(g_ctx, "No locations saved");
        g_running = false;
        return;
    }
    if (!g_pm_exe[0]) {
        g_api->notify(g_ctx, "PresentMon not found");
        g_running = false;
        return;
    }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); g_running = false; return; }

    char msg[512];
    size_t total = g_locations.size();
    std::string pm_csv = make_csv_path("bench");
    if (!start_presentmon(pm_csv.c_str())) {
        g_api->notify(g_ctx, "Failed to start PresentMon");
        g_running = false;
        return;
    }

    for (size_t i = 0; i < total; i++) {
        auto& loc = g_locations[i];
        Vector3 target = { loc.x, loc.y, loc.z, 0 };
        set_entity_coords(ped, target);
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — settling %ds...", i + 1, total, loc.name, g_settle);
        g_api->notify(g_ctx, msg);
        g_scriptWait(static_cast<DWORD>(g_settle * 1000));
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — recording %ds...", i + 1, total, loc.name, g_duration);
        g_api->notify(g_ctx, msg);
        g_scriptWait(static_cast<DWORD>(g_duration * 1000));
    }

    stop_presentmon();
    snprintf(msg, sizeof(msg), "Bench done: %zu spots, CSV: %s", total, pm_csv.c_str());
    g_api->notify(g_ctx, msg);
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

// ── Section callbacks ──────────────────────────────────────────────────────

static void on_clear_sections(void*) {
    g_sections.clear();
    save_sections();
    g_has_start = false;
    g_sec_nav_idx = 0;
    g_api->notify(g_ctx, "All sections cleared");
}

static void on_sec_weather_change(void*, int32_t val) {
    g_sec_weather = val;
    if (g_wth_item != 0 && g_api && KEROSENE_API_HAS(g_api, item_set_text))
        if (val >= 0 && val < NUM_WEATHER_PRESETS)
            g_api->item_set_text(g_ctx, g_wth_item, WEATHER_PRESETS[val]);
}
static void on_sec_hour_change(void*, int32_t val)    { g_sec_hour = val; }
static void on_sec_vehicle_change(void*, const char* val) {
    strncpy(g_sec_vehicle, val, sizeof(g_sec_vehicle) - 1);
    g_sec_vehicle[sizeof(g_sec_vehicle) - 1] = '\0';
}
static void on_sec_count_text(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "%zu section(s)", g_sections.size());
}
static void on_loc_count_text(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "%zu location(s)", g_locations.size());
}
static void on_loc_category_change(void*, int32_t val) {
    g_loc_category = val;
    if (g_loc_cat_item != 0 && g_api && KEROSENE_API_HAS(g_api, item_set_text))
        if (val >= 0 && val < NUM_LOC_CATEGORIES)
            g_api->item_set_text(g_ctx, g_loc_cat_item, LOC_CATEGORIES[val]);
}
static void on_loc_region_change(void*, const char* val) {
    strncpy(g_loc_region, val, sizeof(g_loc_region) - 1);
    g_loc_region[sizeof(g_loc_region) - 1] = '\0';
}

// section navigation
static void on_sec_nav_change(void*, int32_t val) {
    g_sec_nav_idx = val;
}
static void on_sec_nav_info_text(void*, char* out, uint32_t cap) {
    if (g_sections.empty()) {
        snprintf(out, cap, "no sections");
        return;
    }
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) {
        snprintf(out, cap, "—");
        return;
    }
    auto& s = g_sections[idx];
    snprintf(out, cap, "%s->%s %s %dh %s",
             s.start_name, s.end_name,
             (s.weather_idx >= 0 && s.weather_idx < NUM_WEATHER_PRESETS) ? WEATHER_PRESETS[s.weather_idx] : "?",
             s.hour, s.vehicle);
}
static void on_goto_start(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_sections.empty()) { g_api->notify(g_ctx, "No sections"); return; }
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) return;
    auto& s = g_sections[idx];
    teleport_to(s.start_x, s.start_y, s.start_z);

    char msg[128];
    snprintf(msg, sizeof(msg), "Teleported to start: %s", s.start_name);
    g_api->notify(g_ctx, msg);
}
static void on_goto_end(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_sections.empty()) { g_api->notify(g_ctx, "No sections"); return; }
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) return;
    auto& s = g_sections[idx];
    teleport_to(s.end_x, s.end_y, s.end_z);

    char msg[128];
    snprintf(msg, sizeof(msg), "Teleported to end: %s", s.end_name);
    g_api->notify(g_ctx, msg);
}
static void on_delete_section(void*) {
    if (g_sections.empty()) { g_api->notify(g_ctx, "No sections"); return; }
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) return;

    char msg[128];
    snprintf(msg, sizeof(msg), "Deleted section #%d: %s->%s",
             idx + 1, g_sections[idx].start_name, g_sections[idx].end_name);
    g_sections.erase(g_sections.begin() + idx);
    save_sections();
    if (g_sec_nav_idx >= (int)g_sections.size() && g_sec_nav_idx > 0)
        g_sec_nav_idx--;
    g_api->notify(g_ctx, msg);
}

// ── Drive bench (sections: teleport to start → drive to end) ──────────────

static void drive_bench_job(void*) {
    if (g_sections.empty()) {
        g_api->notify(g_ctx, "No sections — pick start/end pairs first");
        g_running = false;
        return;
    }
    if (!g_pm_exe[0]) {
        g_api->notify(g_ctx, "PresentMon not found");
        g_running = false;
        return;
    }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); g_running = false; return; }
    if (!is_ped_in_any_vehicle(ped)) {
        g_api->notify(g_ctx, "Get in a vehicle first!");
        g_running = false;
        return;
    }

    Entity vehicle = get_vehicle_ped_is_using(ped);
    char msg[512];
    size_t total = g_sections.size();
    float speed = static_cast<float>(g_drive_speed);
    float radius = static_cast<float>(g_arrive_radius);

    std::string pm_csv = make_csv_path("drive");
    if (!start_presentmon(pm_csv.c_str())) {
        g_api->notify(g_ctx, "Failed to start PresentMon");
        g_running = false;
        return;
    }

    snprintf(msg, sizeof(msg), "Drive bench: %zu sections, tag=%s", total, g_bench_tag);
    g_api->notify(g_ctx, msg);
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);

    for (size_t i = 0; i < total; i++) {
        auto& sec = g_sections[i];

        if (sec.weather_idx >= 0 && sec.weather_idx < NUM_WEATHER_PRESETS)
            set_weather_type(WEATHER_PRESETS[sec.weather_idx]);
        set_clock_time(sec.hour, 0, 0);

        Vector3 start = { sec.start_x, sec.start_y, sec.start_z, 0 };
        set_entity_coords(ped, start);

        snprintf(msg, sizeof(msg), "[%zu/%zu] %s->%s | %s %dh %s — settling %ds...",
                 i + 1, total, sec.start_name, sec.end_name,
                 WEATHER_PRESETS[sec.weather_idx], sec.hour, sec.vehicle, g_settle);
        g_api->notify(g_ctx, msg);
        g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);

        g_scriptWait(static_cast<DWORD>(g_settle * 1000));

        Vector3 target = { sec.end_x, sec.end_y, sec.end_z, 0 };
        task_vehicle_drive_to_coord(ped, vehicle, sec.end_x, sec.end_y, sec.end_z, speed);

        snprintf(msg, sizeof(msg), "[%zu/%zu] Driving to %s...", i + 1, total, sec.end_name);
        g_api->notify(g_ctx, msg);

        int timeout_ms = 300 * 1000;
        int elapsed = 0;
        while (elapsed < timeout_ms) {
            g_scriptWait(1000);
            elapsed += 1000;
            Vector3 pos = get_entity_coords(ped);
            float dist = distance_3d(pos, target);
            if (dist < radius) {
                snprintf(msg, sizeof(msg), "[%zu/%zu] Arrived at %s", i + 1, total, sec.end_name);
                g_api->notify(g_ctx, msg);
                break;
            }
        }
        if (elapsed >= timeout_ms) {
            snprintf(msg, sizeof(msg), "[%zu/%zu] Timeout reaching %s", i + 1, total, sec.end_name);
            g_api->notify(g_ctx, msg);
            g_api->log(g_ctx, KEROSENE_LOG_WARNING, msg);
        }
    }

    stop_presentmon();
    snprintf(msg, sizeof(msg), "Drive bench done: %zu sections, CSV: %s", total, pm_csv.c_str());
    g_api->notify(g_ctx, msg);
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);
    g_running = false;
}

static void on_start_drive_bench(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_running) { g_api->notify(g_ctx, "Run already in progress"); return; }
    g_running = true;
    if (g_api->post_job(g_ctx, "Drive bench", drive_bench_job, nullptr) != KEROSENE_OK) {
        g_api->notify(g_ctx, "Failed to start job");
        g_running = false;
    }
}

// ── Menu callbacks ──────────────────────────────────────────────────────────

static void on_duration_change(void*, int32_t val)      { g_duration = val; }
static void on_settle_change(void*, int32_t val)        { g_settle = val; }
static void on_drive_speed_change(void*, int32_t val)   { g_drive_speed = val; }
static void on_arrive_radius_change(void*, int32_t val) { g_arrive_radius = val; }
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
    strncpy(out->version, "5.0.0",                         sizeof(out->version) - 1);
    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT int32_t KEROSENE_CALL
kerosene_addon_init(const KeroseneApiV1* api) {
    if (api->abi_major != KEROSENE_ADDON_ABI_MAJOR)
        return KEROSENE_UNSUPPORTED_ABI;

    g_api   = api;
    g_ctx   = api->context;
    g_vh_ok = resolve_vicehook();
    find_presentmon();

    api->get_data_dir(g_ctx, g_data_dir, sizeof(g_data_dir));
    load_locations();
    load_sections();

    // register loaded locations in Kerosene's Teleport > Locations
    if (KEROSENE_API_HAS(api, add_location)) {
        for (auto& loc : g_locations)
            api->add_location(g_ctx, loc.name, loc.x, loc.y, loc.z,
                              loc.region, nullptr, LOC_CATEGORIES[loc.category_idx]);
    }

    // main page MUST be the first menu_create (it becomes the addon entry)
    KeroMenu menu = api->menu_create(g_ctx, "PGO & Bench");
    if (!menu) return KEROSENE_ERROR;

    // sub-menus for location picker (created after main page)
    g_start_menu = api->menu_create(g_ctx, "Set Start");
    g_end_menu   = api->menu_create(g_ctx, "Set End");
    rebuild_location_menus();

    // ── Locations ──
    api->add_header(g_ctx, menu, "Locations");
    api->add_info(g_ctx, menu, "Saved", "Number of recorded locations", on_loc_count_text, nullptr);

    KeroItem catsl = api->add_int(g_ctx, menu, "Category",
                                  "Category for the next saved location",
                                  0, 0, NUM_LOC_CATEGORIES - 1, 1, "%d", on_loc_category_change, nullptr);
    g_loc_cat_item = catsl;
    if (KEROSENE_API_HAS(api, item_set_text))
        api->item_set_text(g_ctx, catsl, LOC_CATEGORIES[0]);
    api->item_set_saved(g_ctx, catsl, 1);

    if (KEROSENE_API_HAS(api, add_text_input)) {
        KeroItem reg = api->add_text_input(g_ctx, menu, "Region",
                                           "Region tag for the next saved location",
                                           "Region", "default", on_loc_region_change, nullptr);
        api->item_set_saved(g_ctx, reg, 1);
    }

    api->add_action(g_ctx, menu, "Save Current Location",
                    "Record position with selected category/region", on_save_location, nullptr);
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
                                           "Label for the CSV filename",
                                           "Tag name", "default", on_tag_change, nullptr);
        api->item_set_saved(g_ctx, tag, 1);
    }

    // ── Sections ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Sections (Drive Bench)");

    api->add_info(g_ctx, menu, "Sections", "Number of drive bench sections", on_sec_count_text, nullptr);

    KeroItem wth = api->add_int(g_ctx, menu, "Weather",
                                "Weather preset for next section",
                                0, 0, NUM_WEATHER_PRESETS - 1, 1, "%d", on_sec_weather_change, nullptr);
    g_wth_item = wth;
    if (KEROSENE_API_HAS(api, item_set_text))
        api->item_set_text(g_ctx, wth, WEATHER_PRESETS[0]);
    api->item_set_saved(g_ctx, wth, 1);

    KeroItem hr = api->add_int(g_ctx, menu, "Hour",
                               "Time of day for next section (0-23)",
                               12, 0, 23, 1, "%dh", on_sec_hour_change, nullptr);
    api->item_set_saved(g_ctx, hr, 1);

    if (KEROSENE_API_HAS(api, add_text_input)) {
        KeroItem veh = api->add_text_input(g_ctx, menu, "Vehicle",
                                           "Vehicle label for CSV (e.g. sultan, adder)",
                                           "Vehicle", "default", on_sec_vehicle_change, nullptr);
        api->item_set_saved(g_ctx, veh, 1);
    }

    // Set Start / Set End → sub-menus
    api->add_link(g_ctx, menu, "Set Start >>",
                  "Pick a start location by category/region", g_start_menu);
    api->add_link(g_ctx, menu, "Set End >>",
                  "Pick an end location (or Nearest)", g_end_menu);

    api->add_action(g_ctx, menu, "Clear Sections",
                    "Remove all saved sections", on_clear_sections, nullptr);

    // section navigation
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Navigate Sections");

    KeroItem nav = api->add_int(g_ctx, menu, "Section #",
                                "Browse saved sections",
                                0, 0, 99, 1, "#%d", on_sec_nav_change, nullptr);

    api->add_info(g_ctx, menu, "Details", "Current section details", on_sec_nav_info_text, nullptr);

    api->add_action(g_ctx, menu, "Go to Start",
                    "Teleport to current section's start position", on_goto_start, nullptr);
    api->add_action(g_ctx, menu, "Go to End",
                    "Teleport to current section's end position", on_goto_end, nullptr);
    api->add_action(g_ctx, menu, "Delete Section",
                    "Remove the currently selected section", on_delete_section, nullptr);

    // drive settings
    KeroItem spd = api->add_int(g_ctx, menu, "Drive speed",
                                "AI driving speed",
                                150, 20, 300, 10, "%d", on_drive_speed_change, nullptr);
    api->item_set_saved(g_ctx, spd, 1);

    KeroItem rad = api->add_int(g_ctx, menu, "Arrival radius",
                                "Distance to consider arrived",
                                20, 5, 50, 5, "%dm", on_arrive_radius_change, nullptr);
    api->item_set_saved(g_ctx, rad, 1);

    // ── Run ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Run");

    api->add_action(g_ctx, menu, "Start PGO Run",
                    "Teleport through locations with pauses (no measurement)",
                    on_start_pgo, nullptr);
    api->add_action(g_ctx, menu, "Start Bench Run",
                    "Teleport + measure frametime at each location",
                    on_start_bench, nullptr);
    api->add_action(g_ctx, menu, "Start Drive Bench",
                    "Drive through sections (weather+time per section)",
                    on_start_drive_bench, nullptr);

    if (!g_vh_ok)
        api->log(g_ctx, KEROSENE_LOG_WARNING, "ViceHook.dll not found");

    if (g_pm_exe[0]) {
        char pm_msg[600];
        snprintf(pm_msg, sizeof(pm_msg), "PresentMon: %s", g_pm_exe);
        api->log(g_ctx, KEROSENE_LOG_INFO, pm_msg);
    } else {
        api->log(g_ctx, KEROSENE_LOG_WARNING, "PresentMon not found — bench/drive modes unavailable");
    }

    if (g_vh_ok)
        api->log(g_ctx, KEROSENE_LOG_INFO, "PGO Profiler & Bench v5 ready");

    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT void KEROSENE_CALL
kerosene_addon_shutdown(void) {
    stop_presentmon();
    g_running = false;
    g_locations.clear();
    g_sections.clear();
}
