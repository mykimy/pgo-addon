// PGO Profiler & Bench — Kerosene addon
// Two modes: PGO profiling (teleport + wait) and Bench (teleport + PresentMon frametime).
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
    g_nativeInit(0xE2DA35F466854298ull); // IS_PED_IN_ANY_VEHICLE
    push_entity(ped);
    push_int(0); push_int(0); push_int(0);
    uint64_t* r = g_nativeCall();
    return r && (*r != 0);
}

static Entity get_vehicle_ped_is_using(Entity ped) {
    g_nativeInit(0xE5D157829F6B52FE); // GET_VEHICLE_PED_IS_USING
    push_entity(ped);
    push_int(0);
    uint64_t* r = g_nativeCall();
    Entity e; memcpy(&e, r, 16); return e;
}

static void task_vehicle_drive_to_coord(Entity ped, Entity vehicle, float x, float y, float z, float speed) {
    g_nativeInit(0x9A6288581D5D55D0ull); // TASK_VEHICLE_DRIVE_TO_COORD
    push_entity(ped);
    push_entity(vehicle);
    Vector3 dest = { x, y, z, 0 };
    push_vec3(dest);        // coords as packed Vector3 (2 pushes, not 3)
    push_float(speed);
    push_int(0);            // p6
    push_int(0);            // vehicleModel
    push_int(786603);       // drivingMode: normal (avoids vehicles & peds)
    push_float(5.0f);       // stopRange
    push_float(-1.0f);      // straightLineDistance (-1 = use roads)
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

static uint32_t get_hash_key(const char* str) {
    g_nativeInit(0x36D40BF6D8EA1B16ull); // GET_HASH_KEY
    g_nativePush64(reinterpret_cast<uint64_t>(str));
    uint64_t* r = g_nativeCall();
    return r ? static_cast<uint32_t>(*r) : 0;
}

static void set_weather_type(const char* weather) {
    uint32_t hash = get_hash_key(weather);
    g_nativeInit(0x01F6A4A5A6E8B0E5ull); // SET_WEATHER_TYPE
    g_nativePush64(hash);
    push_int(1); push_int(0); push_int(0);
    push_float(1.0f);
    push_int(0); push_int(0);
    g_nativeCall();
}

static void set_clock_time(int hour, int minute, int second) {
    g_nativeInit(0x04D21127C5AD3A60ull); // SET_CLOCK_TIME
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
    // 1. next to the .asi (bundled)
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

    // 2. fallback: RTSS bundled PresentMon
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

// ── Addon state ─────────────────────────────────────────────────────────────

struct Location {
    char name[64];
    float x, y, z;
};

struct Section {
    char start_name[64];
    float start_x, start_y, start_z;
    char end_name[64];
    float end_x, end_y, end_z;
    int weather_idx;    // index into WEATHER_PRESETS
    int hour;           // 0-23
    char vehicle[64];   // label for CSV
};

static const KeroseneApiV1* g_api       = nullptr;
static void*                g_ctx       = nullptr;
static int32_t              g_duration  = 60;  // seconds per location
static int32_t              g_settle    = 5;   // seconds to wait before measuring
static int32_t              g_drive_speed = 150; // drive mode speed
static int32_t              g_arrive_radius = 20; // meters to consider "arrived"
static bool                 g_running   = false;
static bool                 g_vh_ok     = false;
static char                 g_bench_tag[128] = "default";

static std::vector<Location> g_locations;
static std::vector<Section>  g_sections;
static char g_data_dir[512] = {};

// section editing state
static int32_t g_sec_weather = 0;     // weather preset index
static int32_t g_sec_hour    = 12;    // hour of day
static char    g_sec_vehicle[64] = "default";
static bool    g_has_start   = false; // start position saved?
static Section g_pending;             // section being built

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

// ── Sections I/O ───────────────────────────────────────────────────────────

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

// ── Bench run (teleport + PresentMon capture) ──────────────────────────────

static void bench_run_job(void*) {
    if (g_locations.empty()) {
        g_api->notify(g_ctx, "No locations saved");
        g_running = false;
        return;
    }
    if (!g_pm_exe[0]) {
        g_api->notify(g_ctx, "PresentMon not found — place PresentMon.exe next to PGOProfiler.asi");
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

        g_scriptWait(static_cast<DWORD>(g_settle * 1000));

        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — recording %ds...", i + 1, total, loc.name, g_duration);
        g_api->notify(g_ctx, msg);

        g_scriptWait(static_cast<DWORD>(g_duration * 1000));
    }

    stop_presentmon();

    snprintf(msg, sizeof(msg), "Bench done: %zu spots, CSV: %s", total, pm_csv.c_str());
    g_api->notify(g_ctx, msg);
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

// ── Section callbacks ──────────────────────────────────────────────────────

static void on_save_start(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); return; }

    Vector3 pos = get_entity_coords(ped);
    memset(&g_pending, 0, sizeof(g_pending));
    snprintf(g_pending.start_name, sizeof(g_pending.start_name), "s%zu_a", g_sections.size() + 1);
    g_pending.start_x = pos.x; g_pending.start_y = pos.y; g_pending.start_z = pos.z;
    g_has_start = true;

    char msg[128];
    snprintf(msg, sizeof(msg), "Start saved: %.1f, %.1f, %.1f — now go to end and press Save End",
             pos.x, pos.y, pos.z);
    g_api->notify(g_ctx, msg);
}

static void on_save_end(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (!g_has_start) { g_api->notify(g_ctx, "Save a start position first!"); return; }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); return; }

    Vector3 pos = get_entity_coords(ped);
    snprintf(g_pending.end_name, sizeof(g_pending.end_name), "s%zu_b", g_sections.size() + 1);
    g_pending.end_x = pos.x; g_pending.end_y = pos.y; g_pending.end_z = pos.z;
    g_pending.weather_idx = g_sec_weather;
    g_pending.hour = g_sec_hour;
    strncpy(g_pending.vehicle, g_sec_vehicle, sizeof(g_pending.vehicle) - 1);
    g_sections.push_back(g_pending);
    save_sections();
    g_has_start = false;

    char msg[256];
    snprintf(msg, sizeof(msg), "Section #%zu saved: %s→%s, %s, %dh, %s",
             g_sections.size(), g_pending.start_name, g_pending.end_name,
             WEATHER_PRESETS[g_pending.weather_idx], g_pending.hour, g_pending.vehicle);
    g_api->notify(g_ctx, msg);
    g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);
}

static void on_clear_sections(void*) {
    g_sections.clear();
    save_sections();
    g_has_start = false;
    g_api->notify(g_ctx, "All sections cleared");
}

static KeroItem g_wth_item = nullptr;

static void on_sec_weather_change(void*, int32_t val) {
    g_sec_weather = val;
    if (g_wth_item && g_api && KEROSENE_API_HAS(g_api, item_set_text))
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

// ── Drive bench (sections: teleport to start → drive to end) ──────────────

static void drive_bench_job(void*) {
    if (g_sections.empty()) {
        g_api->notify(g_ctx, "No sections — save start/end pairs first");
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

        // set weather & time
        if (sec.weather_idx >= 0 && sec.weather_idx < NUM_WEATHER_PRESETS)
            set_weather_type(WEATHER_PRESETS[sec.weather_idx]);
        set_clock_time(sec.hour, 0, 0);

        // teleport to start
        Vector3 start = { sec.start_x, sec.start_y, sec.start_z, 0 };
        set_entity_coords(ped, start);

        snprintf(msg, sizeof(msg), "[%zu/%zu] %s→%s | %s %dh %s — settling %ds...",
                 i + 1, total, sec.start_name, sec.end_name,
                 WEATHER_PRESETS[sec.weather_idx], sec.hour, sec.vehicle, g_settle);
        g_api->notify(g_ctx, msg);
        g_api->log(g_ctx, KEROSENE_LOG_INFO, msg);

        g_scriptWait(static_cast<DWORD>(g_settle * 1000));

        // drive to end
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
                snprintf(msg, sizeof(msg), "[%zu/%zu] Arrived at %s",
                         i + 1, total, sec.end_name);
                g_api->notify(g_ctx, msg);
                break;
            }
        }
        if (elapsed >= timeout_ms) {
            snprintf(msg, sizeof(msg), "[%zu/%zu] Timeout reaching %s",
                     i + 1, total, sec.end_name);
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
    strncpy(out->version, "4.0.0",                         sizeof(out->version) - 1);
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

    // ── Sections (drive bench) ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Sections (Drive Bench)");

    api->add_info(g_ctx, menu, "Sections", "Number of drive sections", on_sec_count_text, nullptr);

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

    api->add_action(g_ctx, menu, "Save Start",
                    "Record current position as section start", on_save_start, nullptr);
    api->add_action(g_ctx, menu, "Save End",
                    "Record current position as section end (creates section with current settings)",
                    on_save_end, nullptr);
    api->add_action(g_ctx, menu, "Clear Sections",
                    "Remove all saved sections", on_clear_sections, nullptr);

    // ── Drive settings ──
    KeroItem spd = api->add_int(g_ctx, menu, "Drive speed",
                                "AI driving speed",
                                150, 20, 300, 10, "%d", on_drive_speed_change, nullptr);
    api->item_set_saved(g_ctx, spd, 1);

    KeroItem rad = api->add_int(g_ctx, menu, "Arrival radius",
                                "Distance to consider arrived",
                                20, 5, 50, 5, "%dm", on_arrive_radius_change, nullptr);
    api->item_set_saved(g_ctx, rad, 1);

    // ── Actions ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Run");

    api->add_action(g_ctx, menu, "Start PGO Run",
                    "Teleport through locations with pauses (no measurement)",
                    on_start_pgo, nullptr);

    api->add_action(g_ctx, menu, "Start Bench Run",
                    "Teleport + measure frametime at each location, export CSV",
                    on_start_bench, nullptr);

    api->add_action(g_ctx, menu, "Start Drive Bench",
                    "Drive through sections (weather+time+vehicle per section)",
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
        api->log(g_ctx, KEROSENE_LOG_INFO, "PGO Profiler & Bench ready");

    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT void KEROSENE_CALL
kerosene_addon_shutdown(void) {
    stop_presentmon();
    g_running = false;
    g_locations.clear();
    g_sections.clear();
}
