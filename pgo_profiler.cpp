// PGO Profiler & Bench — Kerosene addon v7
// Locations menu teleports to the area; Save Start / Save End capture exact player position.
// Drive bench: teleport → spawn vehicle → AI drive → next section.
// ViceHook natives + spawnVehicle resolved at runtime via GetProcAddress.

#include <windows.h>
#include <shellapi.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>

#include "kerosene_addon.h"

// ── DLL module handle ───────────────────────────────────────────────────────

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

struct Vec3f { float x, y, z; };
#pragma pack(push, 1)
struct Entity  { uint64_t a = 0, b = 0; };
struct Vector3 { float x = 0, y = 0, z = 0; float _w = 0; };
#pragma pack(pop)

typedef BOOL(*SpawnVehicle_t)(uint64_t modelKey, Vec3f pos, float heading, Entity* out);
static SpawnVehicle_t g_spawnVehicle = nullptr;

static bool resolve_vicehook() {
    HMODULE vh = GetModuleHandleA("ViceHook.dll");
    if (!vh) return false;
    g_nativeInit   = (NativeInit_t)  GetProcAddress(vh, "nativeInit");
    g_nativePush64 = (NativePush64_t)GetProcAddress(vh, "nativePush64");
    g_nativeCall   = (NativeCall_t)  GetProcAddress(vh, "nativeCall");
    g_scriptWait   = (ScriptWait_t)  GetProcAddress(vh, "scriptWait");
    g_spawnVehicle = (SpawnVehicle_t)GetProcAddress(vh, "spawnVehicle");
    return g_nativeInit && g_nativePush64 && g_nativeCall && g_scriptWait;
}

// ── MurmurHash3_x64_128 (public domain, Austin Appleby) ────────────────────

static inline uint64_t mm3_rotl64(uint64_t x, int8_t r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t mm3_fmix64(uint64_t k) {
    k ^= k >> 33; k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33; return k;
}

static uint64_t murmur3_vehicle_key(const char* name) {
    char lower[128];
    int len = 0;
    for (; name[len] && len < 127; len++)
        lower[len] = (name[len] >= 'A' && name[len] <= 'Z') ? (char)(name[len] + 32) : name[len];
    lower[len] = '\0';

    const uint8_t* data = (const uint8_t*)lower;
    int nblocks = len / 16;
    uint64_t h1 = 0, h2 = 0; // seed = 0
    const uint64_t c1 = 0x87c37b91114253d5ULL, c2 = 0x4cf5ad432745937fULL;

    const uint64_t* blocks = (const uint64_t*)(data);
    for (int i = 0; i < nblocks; i++) {
        uint64_t k1, k2;
        memcpy(&k1, &blocks[i * 2 + 0], 8);
        memcpy(&k2, &blocks[i * 2 + 1], 8);
        k1 *= c1; k1 = mm3_rotl64(k1, 31); k1 *= c2; h1 ^= k1;
        h1 = mm3_rotl64(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729;
        k2 *= c2; k2 = mm3_rotl64(k2, 33); k2 *= c1; h2 ^= k2;
        h2 = mm3_rotl64(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5;
    }

    const uint8_t* tail = data + nblocks * 16;
    uint64_t k1 = 0, k2 = 0;
    switch (len & 15) {
        case 15: k2 ^= ((uint64_t)tail[14]) << 48; // fallthrough
        case 14: k2 ^= ((uint64_t)tail[13]) << 40;
        case 13: k2 ^= ((uint64_t)tail[12]) << 32;
        case 12: k2 ^= ((uint64_t)tail[11]) << 24;
        case 11: k2 ^= ((uint64_t)tail[10]) << 16;
        case 10: k2 ^= ((uint64_t)tail[ 9]) << 8;
        case  9: k2 ^= ((uint64_t)tail[ 8]);
                 k2 *= c2; k2 = mm3_rotl64(k2, 33); k2 *= c1; h2 ^= k2;
        case  8: k1 ^= ((uint64_t)tail[ 7]) << 56;
        case  7: k1 ^= ((uint64_t)tail[ 6]) << 48;
        case  6: k1 ^= ((uint64_t)tail[ 5]) << 40;
        case  5: k1 ^= ((uint64_t)tail[ 4]) << 32;
        case  4: k1 ^= ((uint64_t)tail[ 3]) << 24;
        case  3: k1 ^= ((uint64_t)tail[ 2]) << 16;
        case  2: k1 ^= ((uint64_t)tail[ 1]) << 8;
        case  1: k1 ^= ((uint64_t)tail[ 0]);
                 k1 *= c1; k1 = mm3_rotl64(k1, 31); k1 *= c2; h1 ^= k1;
    }

    h1 ^= len; h2 ^= len;
    h1 += h2; h2 += h1;
    h1 = mm3_fmix64(h1); h2 = mm3_fmix64(h2);
    h1 += h2;
    return h1;
}

// ── Native helpers ──────────────────────────────────────────────────────────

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

static void set_ped_into_vehicle(Entity ped, Entity vehicle, int seat) {
    g_nativeInit(0x61E3F9C208A4F29Dull);
    push_entity(ped);
    push_entity(vehicle);
    push_int(seat);
    g_nativeCall();
}

static void set_entity_as_no_longer_needed(Entity e) {
    g_nativeInit(0xE9D4698BB68E2D07ull);
    push_entity(e);
    g_nativeCall();
}

static void set_driver_ability(Entity ped, float ability) {
    g_nativeInit(0xFBD03A3C4E6A0057ull);
    push_entity(ped);
    push_float(ability);
    g_nativeCall();
}

static void set_driver_aggressiveness(Entity ped, float aggr) {
    g_nativeInit(0x35EFB1C358CE09F7ull);
    push_entity(ped);
    push_float(aggr);
    g_nativeCall();
}

static bool get_closest_vehicle_node(float x, float y, float z, float* ox, float* oy, float* oz) {
    alignas(16) float pos[8] = {0};
    alignas(16) float hdg[4] = {0};
    g_nativeInit(0x34DBCCABDC3002B3ull);
    Vector3 probe = { x, y, z, 0 };
    push_vec3(probe);
    g_nativePush64((uint64_t)(uintptr_t)pos);
    g_nativePush64((uint64_t)(uintptr_t)hdg);
    push_int(1);
    push_float(3.0f);
    push_int(0);
    uint64_t* r = g_nativeCall();
    bool ok = (r && r[0]);
    if (ok) {
        *ox = pos[0]; *oy = pos[1]; *oz = pos[2];
    }
    return ok;
}

static void task_vehicle_drive_to_coord(Entity ped, Entity vehicle, float x, float y, float z, float speed_ms, int style) {
    g_nativeInit(0x9A6288581D5D55D0ull);
    push_entity(ped);
    push_entity(vehicle);
    Vector3 dest = { x, y, z, 0 };
    push_vec3(dest);
    push_float(speed_ms);
    push_int(1);
    push_int(0);
    push_int(style);
    push_float(7.5f);
    push_float(-1.0f);
    g_nativeCall();
}

static void task_vehicle_drive_to_destination(Entity ped, Entity vehicle, float x, float y, float z, float speed_ms, int style) {
    g_nativeInit(0xEBCABA7C80DBE5F2ull);
    push_entity(ped);
    push_entity(vehicle);
    Vector3 dest = { x, y, z, 0 };
    push_vec3(dest);
    push_float(speed_ms);
    push_int(0);
    push_int(style);
    push_float(10.0f);
    push_float(-1.0f);
    push_int(0);
    push_int(0);
    g_nativeCall();
}

static void task_leave_any_vehicle(Entity ped) {
    g_nativeInit(0xC090DDB8AFB2AB20ull);
    push_entity(ped);
    push_int(0);
    push_int(0);
    g_nativeCall();
}

static void set_vehicle_forward_speed(Entity vehicle, float speed) {
    g_nativeInit(0x60ED09180606D50Bull);
    push_entity(vehicle);
    push_float(speed);
    push_int(0);
    g_nativeCall();
}

static void set_drive_task_driving_style(Entity ped, int style) {
    g_nativeInit(0x827750982531E41Cull);
    push_entity(ped);
    push_int(style);
    g_nativeCall();
}

static void set_drive_task_cruise_speed(Entity ped, float speed) {
    g_nativeInit(0x82CE26F7A3647B42ull);
    push_entity(ped);
    push_float(speed);
    g_nativeCall();
}

static float distance_3d(Vector3 a, Vector3 b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return sqrtf(dx*dx + dy*dy + dz*dz);
}

// ── God mode ──────────────────────────────────────────────────────────────

static void set_entity_invincible(Entity e, bool toggle) {
    g_nativeInit(0x3bd903475a3c78c9ull);
    push_entity(e);
    push_int(toggle ? 1 : 0);
    g_nativeCall();
}

static void set_entity_can_be_damaged(Entity e, bool toggle) {
    g_nativeInit(0x46f179e0f2f92addull);
    push_entity(e);
    push_int(toggle ? 1 : 0);
    g_nativeCall();
}

static void set_entity_proofs(Entity e, int flags, bool toggle) {
    g_nativeInit(0x9076f4470511f663ull);
    push_entity(e);
    push_int(flags);
    push_int(toggle ? 1 : 0);
    g_nativeCall();
}

static void set_entity_max_health(Entity e, int health) {
    g_nativeInit(0x7a68274ae9918309ull);
    push_entity(e);
    push_int(health);
    g_nativeCall();
}

static void set_entity_health(Entity e, int health) {
    g_nativeInit(0x742054ea53d89812ull);
    push_entity(e);
    push_int(health);
    g_nativeCall();
}

static void enable_god_mode(Entity ped) {
    set_entity_invincible(ped, true);
    set_entity_can_be_damaged(ped, false);
    set_entity_proofs(ped, 0xFF, true);
    set_entity_max_health(ped, 99999);
    set_entity_health(ped, 99999);
}

// ── Controller vibration suppression (in-memory hook) ─────────────────────
// Vodka uses SDL3's SDL_RumbleGamepad for vibration (XInput is only a fallback).
// We patch both functions to no-op (xor eax,eax; ret) during the bench.

struct VibHook {
    BYTE orig[8];
    BYTE* fn;
    bool hooked;
};
static VibHook g_vib_hooks[3] = {};

static void patch_fn(VibHook& h, BYTE* fn, bool ret_true = false) {
    h.fn = fn;
    DWORD old;
    if (VirtualProtect(fn, 8, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy(h.orig, fn, 8);
        if (ret_true) {
            fn[0] = 0xB8; fn[1] = 0x01; fn[2] = 0x00; fn[3] = 0x00; fn[4] = 0x00; // mov eax, 1
            fn[5] = 0xC3; // ret
        } else {
            fn[0] = 0x31; fn[1] = 0xC0; // xor eax, eax
            fn[2] = 0xC3; // ret
        }
        VirtualProtect(fn, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), fn, 8);
        h.hooked = true;
    }
}

static void unpatch_fn(VibHook& h) {
    if (!h.hooked || !h.fn) return;
    DWORD old;
    if (VirtualProtect(h.fn, 8, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy(h.fn, h.orig, 8);
        VirtualProtect(h.fn, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), h.fn, 8);
    }
    h.hooked = false;
}

static void hook_vibration() {
    if (g_vib_hooks[0].hooked || g_vib_hooks[1].hooked || g_vib_hooks[2].hooked) return;

    // hook SDL3's SDL_RumbleGamepad (primary vibration path in Vodka)
    HMODULE sdl = GetModuleHandleA("SDL3.dll");
    if (sdl) {
        BYTE* fn = (BYTE*)GetProcAddress(sdl, "SDL_RumbleGamepad");
        if (fn) patch_fn(g_vib_hooks[0], fn);
    }

    // hook XInput as fallback
    HMODULE xi = GetModuleHandleA("xinput1_4.dll");
    if (!xi) xi = GetModuleHandleA("xinput1_3.dll");
    if (xi) {
        BYTE* fn = (BYTE*)GetProcAddress(xi, "XInputSetState");
        if (fn) patch_fn(g_vib_hooks[1], fn);
    }

    // hook HidD_SetOutputReport for DualSense native HID rumble (playstation.rs path)
    HMODULE hid = GetModuleHandleA("hid.dll");
    if (!hid) hid = LoadLibraryA("hid.dll");
    if (hid) {
        BYTE* fn = (BYTE*)GetProcAddress(hid, "HidD_SetOutputReport");
        if (fn) patch_fn(g_vib_hooks[2], fn, true);
    }
}

static void unhook_vibration() {
    for (auto& h : g_vib_hooks) unpatch_fn(h);
}

static void disable_god_mode(Entity ped) {
    set_entity_invincible(ped, false);
    set_entity_can_be_damaged(ped, true);
    set_entity_proofs(ped, 0xFF, false);
    set_entity_max_health(ped, 200);
    set_entity_health(ped, 200);
}

// ── Police & density ──────────────────────────────────────────────────────

static void set_max_wanted_level(int level) {
    g_nativeInit(0x11dc91e6d75b42d3ull);
    push_int(level);
    g_nativeCall();
}

static void clear_player_wanted_level(Entity ped) {
    g_nativeInit(0x6d738559b1b46693ull);
    push_entity(ped);
    g_nativeCall();
}

static void set_police_ignore_player(Entity ped, bool toggle) {
    g_nativeInit(0x3cdc5451252f7504ull);
    push_entity(ped);
    push_int(toggle ? 1 : 0);
    g_nativeCall();
}


// ── Weather & time ─────────────────────────────────────────────────────────

static const char* WEATHER_PRESETS[] = {
    "CLEAR", "EXTRASUNNY", "CLOUDS", "OVERCAST", "RAIN", "THUNDER", "FOGGY"
};
static const int NUM_WEATHER_PRESETS = 7;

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
    push_int(hour); push_int(minute); push_int(second); push_int(1);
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

    DWORD pid = GetCurrentProcessId();
    char params[2048];
    snprintf(params, sizeof(params),
             "--stop_existing_session --terminate_on_proc_exit "
             "--process_id %lu --output_file \"%s\"",
             pid, csv_path);

    SHELLEXECUTEINFOA sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask  = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = "runas";
    sei.lpFile = g_pm_exe;
    sei.lpParameters = params;
    sei.nShow  = SW_HIDE;
    if (!ShellExecuteExA(&sei) || !sei.hProcess)
        return false;
    g_pm_process = sei.hProcess;

    Sleep(1500);
    DWORD exitCode = 0;
    if (GetExitCodeProcess(g_pm_process, &exitCode) && exitCode != STILL_ACTIVE) {
        CloseHandle(g_pm_process);
        g_pm_process = nullptr;
        return false;
    }
    return true;
}

static void stop_presentmon() {
    if (!g_pm_process) return;
    TerminateProcess(g_pm_process, 0);
    WaitForSingleObject(g_pm_process, 2000);
    CloseHandle(g_pm_process);
    g_pm_process = nullptr;
}

// ── Addon state ─────────────────────────────────────────────────────────────

static const char* ADDON_VERSION = "7.0.0";

static const KeroseneApiV1* g_api       = nullptr;
static void*                g_ctx       = nullptr;
static int32_t              g_duration  = 60;
static int32_t              g_settle    = 5;
static int32_t              g_drive_speed = 200;
static int32_t              g_drive_mode = 0;
static int32_t              g_arrive_radius = 20;
static bool                 g_running   = false;
static bool                 g_stop_req  = false;
static bool                 g_vh_ok     = false;
static char                 g_bench_tag[128] = "default";
static char                 g_data_dir[512] = {};
static char                 g_bench_dir[512] = {};

struct DriveMode { const char* name; int style; };
static const DriveMode DRIVE_MODES[] = {
    { "Rush",     1074528293 }, // fast, overtakes, runs red lights, avoids collisions
    { "Normal",   786603     }, // civil, respects traffic, stops at lights
    { "Reckless", 2883621    }, // aggressive, shortest path, off-road, wrong way
    { "Straight", 16777216   }, // ignores road network, beelines to destination
};
static const int NUM_DRIVE_MODES = sizeof(DRIVE_MODES) / sizeof(DRIVE_MODES[0]);
static int safe_drive_idx() { return (g_drive_mode >= 0 && g_drive_mode < NUM_DRIVE_MODES) ? g_drive_mode : 0; }
static int get_drive_style() { return DRIVE_MODES[safe_drive_idx()].style; }
static const char* get_drive_mode_name() { return DRIVE_MODES[safe_drive_idx()].name; }

static bool ensure_bench_dir() {
    snprintf(g_bench_dir, sizeof(g_bench_dir), "%sbenchs\\", g_data_dir);
    if (!CreateDirectoryA(g_bench_dir, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        if (g_api) g_api->notify(g_ctx, "Failed to create benchs directory");
        return false;
    }
    return true;
}

static void log_drive(const char* fmt, ...) {
    std::string path = std::string(g_bench_dir) + "drive_log.txt";
    FILE* f = fopen(path.c_str(), "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

// ── Version & settings helpers for reports ─────────────────────────────────

static std::string vodka_dir() {
    if (!g_dll_module) return "";
    char dir[512];
    DWORD len = GetModuleFileNameA(g_dll_module, dir, sizeof(dir));
    if (len == 0) return "";
    // DLL is in mods/ — go up twice to get vodka root
    char* s1 = strrchr(dir, '\\'); if (s1) *s1 = '\0';
    char* s2 = strrchr(dir, '\\'); if (s2) s2[1] = '\0';
    return std::string(dir);
}

static std::string read_first_line(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return "";
    char buf[256];
    if (!fgets(buf, sizeof(buf), f)) { fclose(f); return ""; }
    fclose(f);
    size_t len = strlen(buf);
    while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r')) buf[--len] = '\0';
    return std::string(buf);
}

static std::string get_vodka_version() {
    std::string vdir = vodka_dir();
    if (vdir.empty()) return "?";
    std::string cl = vdir + "CHANGELOG.md";
    FILE* f = fopen(cl.c_str(), "r");
    if (!f) return "?";
    char buf[256];
    while (fgets(buf, sizeof(buf), f)) {
        if (buf[0] == '#' && buf[1] == '#' && buf[2] == ' ') {
            fclose(f);
            char* p = buf + 3;
            while (*p == ' ') p++;
            size_t len = strlen(p);
            while (len > 0 && (p[len-1] == '\n' || p[len-1] == '\r' || p[len-1] == ' ')) p[--len] = '\0';
            // strip trailing " - description"
            char* dash = strstr(p, " - ");
            if (dash) *dash = '\0';
            return std::string(p);
        }
    }
    fclose(f);
    return "?";
}

static std::string get_kerosene_version() {
    std::string vdir = vodka_dir();
    if (vdir.empty()) return "?";
    return read_first_line(vdir + "mods\\Kerosene\\version.txt");
}

static std::string find_game_settings() {
    std::string vdir = vodka_dir();
    if (vdir.empty()) return "";
    std::string saves = vdir + "..\\Saves\\data\\";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((saves + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return "";
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.') {
            std::string ini = saves + fd.cFileName + "\\settings.ini";
            FILE* f = fopen(ini.c_str(), "r");
            if (f) { fclose(f); FindClose(h); return ini; }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return "";
}

struct GameSetting { std::string key, value; };

static std::vector<GameSetting> read_game_settings() {
    std::vector<GameSetting> out;
    std::string path = find_game_settings();
    if (path.empty()) return out;
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return out;
    char buf[256];
    while (fgets(buf, sizeof(buf), f)) {
        if (buf[0] == '[' || buf[0] == '\n' || buf[0] == '\r') continue;
        char* eq = strchr(buf, '=');
        if (!eq) continue;
        *eq = '\0';
        char* k = buf; while (*k == ' ') k++;
        char* v = eq + 1; while (*v == ' ') v++;
        size_t vlen = strlen(v);
        while (vlen > 0 && (v[vlen-1] == '\n' || v[vlen-1] == '\r' || v[vlen-1] == ' ')) v[--vlen] = '\0';
        size_t klen = strlen(k);
        while (klen > 0 && k[klen-1] == ' ') k[--klen] = '\0';
        out.push_back({std::string(k), std::string(v)});
    }
    fclose(f);
    return out;
}

// ── CSV report generator ───────────────────────────────────────────────────

static void generate_report(const char* csv_path) {
    FILE* f = fopen(csv_path, "r");
    if (!f) return;

    // find column indices from the header
    char hdr[4096];
    if (!fgets(hdr, sizeof(hdr), f)) { fclose(f); return; }
    // strip newline
    size_t hlen = strlen(hdr);
    while (hlen > 0 && (hdr[hlen - 1] == '\n' || hdr[hlen - 1] == '\r')) hdr[--hlen] = 0;

    // parse header columns
    std::vector<std::string> cols;
    { char* p = hdr; char* tok;
      while ((tok = strtok(p, ",")) != nullptr) { cols.push_back(tok); p = nullptr; } }

    int col_between_presents = -1, col_cpu_busy = -1, col_gpu_busy = -1;
    int col_gpu_wait = -1, col_cpu_wait = -1, col_present_mode = -1;
    int col_render_latency = -1, col_flip_delay = -1, col_input_latency = -1;
    int col_between_display = -1;
    for (int i = 0; i < (int)cols.size(); i++) {
        if (cols[i] == "MsBetweenPresents") col_between_presents = i;
        else if (cols[i] == "MsCPUBusy") col_cpu_busy = i;
        else if (cols[i] == "MsGPUBusy") col_gpu_busy = i;
        else if (cols[i] == "MsGPUWait") col_gpu_wait = i;
        else if (cols[i] == "MsCPUWait") col_cpu_wait = i;
        else if (cols[i] == "PresentMode") col_present_mode = i;
        else if (cols[i] == "MsRenderPresentLatency") col_render_latency = i;
        else if (cols[i] == "MsFlipDelay") col_flip_delay = i;
        else if (cols[i] == "MsAllInputToPhotonLatency") col_input_latency = i;
        else if (cols[i] == "MsBetweenDisplayChange") col_between_display = i;
    }

    if (col_between_presents < 0) { fclose(f); return; }

    // collect data
    std::vector<float> frametimes, cpu_busy, gpu_busy, gpu_wait, cpu_wait;
    std::vector<float> render_lat, flip_delay, input_lat, display_change;
    int present_mode_hw_flip = 0, present_mode_other = 0;

    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        size_t llen = strlen(line);
        while (llen > 0 && (line[llen - 1] == '\n' || line[llen - 1] == '\r')) line[--llen] = 0;
        if (llen == 0) continue;

        // parse CSV fields (preserving empty fields, unlike strtok)
        std::vector<const char*> fields;
        { char* p = line;
          for (;;) {
              fields.push_back(p);
              char* comma = strchr(p, ',');
              if (!comma) break;
              *comma = '\0';
              p = comma + 1;
          } }

        auto parse_field = [&](int col) -> float {
            if (col < 0 || col >= (int)fields.size()) return -1.0f;
            if (strcmp(fields[col], "NA") == 0 || fields[col][0] == 0) return -1.0f;
            return (float)atof(fields[col]);
        };

        float ft = parse_field(col_between_presents);
        if (ft > 0) frametimes.push_back(ft);

        float v;
        v = parse_field(col_cpu_busy); if (v >= 0) cpu_busy.push_back(v);
        v = parse_field(col_gpu_busy); if (v >= 0) gpu_busy.push_back(v);
        v = parse_field(col_gpu_wait); if (v >= 0) gpu_wait.push_back(v);
        v = parse_field(col_cpu_wait); if (v >= 0) cpu_wait.push_back(v);
        v = parse_field(col_render_latency); if (v >= 0) render_lat.push_back(v);
        v = parse_field(col_flip_delay); if (v >= 0) flip_delay.push_back(v);
        v = parse_field(col_input_latency); if (v >= 0) input_lat.push_back(v);
        v = parse_field(col_between_display); if (v >= 0) display_change.push_back(v);

        if (col_present_mode >= 0 && col_present_mode < (int)fields.size()) {
            if (strstr(fields[col_present_mode], "Independent Flip"))
                present_mode_hw_flip++;
            else
                present_mode_other++;
        }
    }
    fclose(f);

    if (frametimes.empty()) return;

    // helpers
    auto vec_avg = [](const std::vector<float>& v) -> float {
        if (v.empty()) return 0;
        double s = 0; for (auto x : v) s += x; return (float)(s / v.size());
    };
    auto vec_percentile = [](std::vector<float> v, float pct) -> float {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        size_t idx = (size_t)(pct / 100.0f * (v.size() - 1));
        if (idx >= v.size()) idx = v.size() - 1;
        return v[idx];
    };
    auto vec_max = [](const std::vector<float>& v) -> float {
        float m = 0; for (auto x : v) if (x > m) m = x; return m;
    };
    auto vec_stddev = [&](const std::vector<float>& v) -> float {
        if (v.size() < 2) return 0;
        float avg = vec_avg(v);
        double sum = 0; for (auto x : v) { double d = x - avg; sum += d * d; }
        return (float)sqrt(sum / v.size());
    };

    size_t n = frametimes.size();
    float ft_avg = vec_avg(frametimes);
    float fps_avg = ft_avg > 0 ? 1000.0f / ft_avg : 0;

    // FPS percentiles (low FPS = high frametime, so P1 FPS = 1000/P99 frametime)
    float ft_p99 = vec_percentile(frametimes, 99.0f);
    float ft_p999 = vec_percentile(frametimes, 99.9f);
    float ft_p50 = vec_percentile(frametimes, 50.0f);
    float ft_p95 = vec_percentile(frametimes, 95.0f);
    float ft_max = vec_max(frametimes);
    float fps_p1 = ft_p99 > 0 ? 1000.0f / ft_p99 : 0;
    float fps_p01 = ft_p999 > 0 ? 1000.0f / ft_p999 : 0;

    // stutters: frames > 2x average
    int stutters = 0;
    float stutter_thresh = ft_avg * 2.0f;
    for (auto ft : frametimes) if (ft > stutter_thresh) stutters++;

    // consistency: frames within +-10% of average
    int consistent = 0;
    for (auto ft : frametimes) if (ft >= ft_avg * 0.9f && ft <= ft_avg * 1.1f) consistent++;
    float consistency_pct = 100.0f * consistent / n;

    float ft_stddev = vec_stddev(frametimes);

    // duration
    float total_ms = 0; for (auto ft : frametimes) total_ms += ft;
    float duration_s = total_ms / 1000.0f;

    // GPU/CPU
    float gpu_busy_avg = vec_avg(gpu_busy);
    float gpu_busy_p95 = vec_percentile(gpu_busy, 95.0f);
    float gpu_busy_p99 = vec_percentile(gpu_busy, 99.0f);
    float cpu_busy_avg = vec_avg(cpu_busy);
    float cpu_busy_p95 = vec_percentile(cpu_busy, 95.0f);
    float cpu_busy_p99 = vec_percentile(cpu_busy, 99.0f);

    float gpu_util = ft_avg > 0 ? 100.0f * gpu_busy_avg / ft_avg : 0;
    float gpu_headroom = ft_avg - gpu_busy_avg;

    // CPU-bound frames
    int cpu_bound = 0;
    size_t min_sz = cpu_busy.size() < gpu_busy.size() ? cpu_busy.size() : gpu_busy.size();
    for (size_t i = 0; i < min_sz; i++)
        if (cpu_busy[i] > gpu_busy[i]) cpu_bound++;
    float cpu_bound_pct = min_sz > 0 ? 100.0f * cpu_bound / min_sz : 0;

    // latency
    float render_lat_avg = vec_avg(render_lat);
    float flip_delay_avg = vec_avg(flip_delay);
    float input_lat_avg = vec_avg(input_lat);

    // present mode
    int total_pm = present_mode_hw_flip + present_mode_other;

    // rolling FPS (10-second windows)
    struct RollingWindow { float time_start; float fps_avg; };
    std::vector<RollingWindow> rolling;
    {
        float window_ms = 10000.0f;
        float elapsed = 0;
        size_t win_start = 0;
        for (size_t i = 0; i < n; i++) {
            elapsed += frametimes[i];
            while (elapsed - frametimes[win_start] > window_ms && win_start < i) {
                elapsed -= frametimes[win_start];
                win_start++;
            }
            if (elapsed >= window_ms) {
                size_t count = i - win_start + 1;
                float avg_ft = elapsed / count;
                float t_start = 0;
                for (size_t j = 0; j < win_start; j++) t_start += frametimes[j];
                rolling.push_back({ t_start / 1000.0f, 1000.0f / avg_ft });
            }
        }
    }

    // thermal check: compare first vs last quarter rolling FPS
    float fps_first_q = 0, fps_last_q = 0;
    if (rolling.size() >= 4) {
        size_t q = rolling.size() / 4;
        for (size_t i = 0; i < q; i++) fps_first_q += rolling[i].fps_avg;
        fps_first_q /= q;
        for (size_t i = rolling.size() - q; i < rolling.size(); i++) fps_last_q += rolling[i].fps_avg;
        fps_last_q /= q;
    }

    // build report path: same as CSV but _report.txt
    std::string report_path(csv_path);
    size_t dot = report_path.rfind('.');
    if (dot != std::string::npos)
        report_path = report_path.substr(0, dot) + "_report.txt";
    else
        report_path += "_report.txt";

    FILE* rpt = fopen(report_path.c_str(), "w");
    if (!rpt) return;

    fprintf(rpt, "=== PGO Bench Report ===\n");
    fprintf(rpt, "CSV: %s\n", csv_path);
    fprintf(rpt, "Frames: %zu | Duration: %.1fs\n\n", n, duration_s);

    fprintf(rpt, "--- Versions ---\n");
    fprintf(rpt, "  Vodka:    %s\n", get_vodka_version().c_str());
    fprintf(rpt, "  Kerosene: %s\n", get_kerosene_version().c_str());
    fprintf(rpt, "  Addon:    %s\n", ADDON_VERSION);
    fprintf(rpt, "  Drive mode: %s (%d)\n\n", get_drive_mode_name(), get_drive_style());

    auto settings = read_game_settings();
    if (!settings.empty()) {
        fprintf(rpt, "--- Game Settings ---\n");
        for (auto& s : settings)
            fprintf(rpt, "  %s = %s\n", s.key.c_str(), s.value.c_str());
        fprintf(rpt, "\n");
    }

    fprintf(rpt, "--- FPS ---\n");
    fprintf(rpt, "  Avg:   %.1f\n", fps_avg);
    fprintf(rpt, "  P1:    %.1f\n", fps_p1);
    fprintf(rpt, "  P0.1:  %.1f\n\n", fps_p01);

    fprintf(rpt, "--- Frametime (ms) ---\n");
    fprintf(rpt, "  Avg:   %.2f\n", ft_avg);
    fprintf(rpt, "  P50:   %.2f\n", ft_p50);
    fprintf(rpt, "  P95:   %.2f\n", ft_p95);
    fprintf(rpt, "  P99:   %.2f\n", ft_p99);
    fprintf(rpt, "  P99.9: %.2f\n", ft_p999);
    fprintf(rpt, "  Max:   %.2f\n", ft_max);
    fprintf(rpt, "  StdDev: %.2f\n\n", ft_stddev);

    fprintf(rpt, "--- Stability ---\n");
    fprintf(rpt, "  Stutters (>2x avg): %d / %zu (%.2f%%)\n", stutters, n, 100.0f * stutters / n);
    fprintf(rpt, "  Consistency (+-10%%): %.1f%%\n\n", consistency_pct);

    fprintf(rpt, "--- GPU ---\n");
    fprintf(rpt, "  Busy avg:  %.2f ms\n", gpu_busy_avg);
    fprintf(rpt, "  Busy P95:  %.2f ms\n", gpu_busy_p95);
    fprintf(rpt, "  Busy P99:  %.2f ms\n", gpu_busy_p99);
    fprintf(rpt, "  Utilization: %.0f%%\n", gpu_util);
    fprintf(rpt, "  Headroom: %.2f ms\n", gpu_headroom);
    if (!gpu_wait.empty())
        fprintf(rpt, "  Wait avg:  %.2f ms\n", vec_avg(gpu_wait));
    fprintf(rpt, "\n");

    fprintf(rpt, "--- CPU ---\n");
    fprintf(rpt, "  Busy avg:  %.2f ms\n", cpu_busy_avg);
    fprintf(rpt, "  Busy P95:  %.2f ms\n", cpu_busy_p95);
    fprintf(rpt, "  Busy P99:  %.2f ms\n", cpu_busy_p99);
    if (!cpu_wait.empty())
        fprintf(rpt, "  Wait avg:  %.2f ms\n", vec_avg(cpu_wait));
    fprintf(rpt, "\n");

    fprintf(rpt, "--- Bottleneck ---\n");
    fprintf(rpt, "  CPU-bound frames: %.1f%%\n", cpu_bound_pct);
    if (cpu_bound_pct > 60)
        fprintf(rpt, "  >> CPU is the bottleneck\n");
    else if (cpu_bound_pct < 40)
        fprintf(rpt, "  >> GPU is the bottleneck\n");
    else
        fprintf(rpt, "  >> Mixed (CPU/GPU balanced)\n");
    fprintf(rpt, "\n");

    fprintf(rpt, "--- Latency ---\n");
    if (!render_lat.empty())
        fprintf(rpt, "  Render-to-present: %.2f ms\n", render_lat_avg);
    if (!flip_delay.empty())
        fprintf(rpt, "  Flip delay: %.2f ms\n", flip_delay_avg);
    if (!input_lat.empty())
        fprintf(rpt, "  Input-to-photon: %.2f ms\n", input_lat_avg);
    fprintf(rpt, "\n");

    fprintf(rpt, "--- Present Mode ---\n");
    if (total_pm > 0) {
        fprintf(rpt, "  HW Independent Flip: %d / %d (%.1f%%)\n",
                present_mode_hw_flip, total_pm, 100.0f * present_mode_hw_flip / total_pm);
        if (present_mode_other > 0)
            fprintf(rpt, "  Other modes: %d (%.1f%%)\n",
                    present_mode_other, 100.0f * present_mode_other / total_pm);
    }
    fprintf(rpt, "\n");

    // rolling FPS timeline
    if (rolling.size() >= 2) {
        fprintf(rpt, "--- Rolling FPS (10s windows) ---\n");
        for (size_t i = 0; i < rolling.size(); i += rolling.size() / 20 + 1)
            fprintf(rpt, "  %5.0fs: %.1f FPS\n", rolling[i].time_start, rolling[i].fps_avg);
        fprintf(rpt, "  %5.0fs: %.1f FPS\n", rolling.back().time_start, rolling.back().fps_avg);

        if (fps_first_q > 0 && fps_last_q > 0) {
            float delta_pct = 100.0f * (fps_last_q - fps_first_q) / fps_first_q;
            fprintf(rpt, "\n  First quarter avg: %.1f FPS\n", fps_first_q);
            fprintf(rpt, "  Last quarter avg:  %.1f FPS\n", fps_last_q);
            fprintf(rpt, "  Delta: %+.1f%%", delta_pct);
            if (delta_pct < -5.0f)
                fprintf(rpt, " >> possible thermal throttling");
            fprintf(rpt, "\n");
        }
    }

    fclose(rpt);
}

// ── Kerosene data: locations & vehicles ─────────────────────────────────────

struct KeroLoc {
    std::string name;
    float x, y, z;
    std::string region;
    std::string category;
};

struct KeroVeh {
    std::string category;
    std::string model;
    uint64_t    key;
};

static std::vector<KeroLoc>  g_kero_locs;
static std::vector<KeroVeh>  g_kero_vehs;

static std::string kerosene_dir() {
    if (!g_dll_module) return "";
    char dir[512];
    DWORD len = GetModuleFileNameA(g_dll_module, dir, sizeof(dir));
    if (len == 0) return "";
    char* slash = strrchr(dir, '\\');
    if (slash) slash[1] = '\0';
    return std::string(dir) + "Kerosene\\";
}

static std::string strip_quotes(const char* s) {
    std::string r(s);
    if (r.size() >= 2 && r.front() == '"' && r.back() == '"')
        r = r.substr(1, r.size() - 2);
    return r;
}

static void load_kerosene_locations() {
    std::string path = kerosene_dir() + "locations.txt";
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        // id|x|y|z|region|district|category|flags|name|area
        char id[64], region[128], district[128], category[128], flags[128], name[256], area[128];
        float x, y, z;
        char* tok = strtok(line, "|");   if (!tok) continue; // id
        tok = strtok(nullptr, "|");      if (!tok) continue; x = (float)atof(tok);
        tok = strtok(nullptr, "|");      if (!tok) continue; y = (float)atof(tok);
        tok = strtok(nullptr, "|");      if (!tok) continue; z = (float)atof(tok);
        tok = strtok(nullptr, "|");      if (!tok) continue; strncpy(region, tok, sizeof(region) - 1); region[127] = 0;
        tok = strtok(nullptr, "|");      if (!tok) continue; // district (skip)
        tok = strtok(nullptr, "|");      if (!tok) continue; strncpy(category, tok, sizeof(category) - 1); category[127] = 0;
        tok = strtok(nullptr, "|");      if (!tok) continue; // flags (skip)
        tok = strtok(nullptr, "|");      if (!tok) continue; strncpy(name, tok, sizeof(name) - 1); name[255] = 0;
        // trim trailing newline
        char* nl = strchr(name, '\n'); if (nl) *nl = '\0';
        nl = strchr(name, '\r'); if (nl) *nl = '\0';

        KeroLoc loc;
        loc.name = strip_quotes(name);
        loc.x = x; loc.y = y; loc.z = z;
        loc.region = region;
        loc.category = category;
        g_kero_locs.push_back(loc);
    }
    fclose(f);
}

static void load_kerosene_vehicles() {
    std::string path = kerosene_dir() + "vehicles.txt";
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        char* nl = strchr(line, '\n'); if (nl) *nl = '\0';
        nl = strchr(line, '\r'); if (nl) *nl = '\0';

        // category|model[|hash|extra]
        char* cat = strtok(line, "|");
        char* model = strtok(nullptr, "|");
        if (!cat || !model) continue;
        char* hashstr = strtok(nullptr, "|");

        KeroVeh v;
        v.category = cat;
        v.model = model;
        if (hashstr && hashstr[0] == '0' && hashstr[1] == 'x')
            v.key = strtoull(hashstr, nullptr, 16);
        else
            v.key = murmur3_vehicle_key(model);
        g_kero_vehs.push_back(v);
    }
    fclose(f);
}

// ── Section data ────────────────────────────────────────────────────────────

struct Section {
    char start_name[64];
    float start_x, start_y, start_z;
    char end_name[64];
    float end_x, end_y, end_z;
    int weather_idx;
    int hour;
    char vehicle[64]; // model name from vehicles.txt
};

static std::vector<Section> g_sections;

// section editing state
static int32_t g_sec_weather = 0;
static int32_t g_sec_hour    = 12;
static char    g_sec_vehicle[64] = "emerus";
static bool    g_has_start   = false;
static Section g_pending;
static KeroItem g_wth_item   = 0;
static KeroItem g_veh_item   = 0;

// sub-menus
static KeroMenu g_loc_menu         = 0;
static KeroMenu g_near_menu        = 0;
static KeroMenu g_vehicle_menu     = 0;
static std::vector<KeroMenu> g_loc_region_menus;
static char    g_selected_loc_name[64] = "";

// section navigation
static int32_t g_sec_nav_idx = 0;

// ── File I/O ────────────────────────────────────────────────────────────────

static std::string sections_path() {
    return std::string(g_data_dir) + "sections.txt";
}

static void save_sections() {
    FILE* f = fopen(sections_path().c_str(), "w");
    if (!f) return;
    for (auto& s : g_sections)
        fprintf(f, "%s|%.4f|%.4f|%.4f|%s|%.4f|%.4f|%.4f|%d|%d|%s\n",
                s.start_name, s.start_x, s.start_y, s.start_z,
                s.end_name, s.end_x, s.end_y, s.end_z,
                s.weather_idx, s.hour, s.vehicle);
    fclose(f);
}

static void load_sections() {
    g_sections.clear();
    FILE* f = fopen(sections_path().c_str(), "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char* nl = strchr(line, '\n'); if (nl) *nl = '\0';
        nl = strchr(line, '\r'); if (nl) *nl = '\0';
        if (line[0] == '\0') continue;
        Section s;
        memset(&s, 0, sizeof(s));
        char* tok = strtok(line, "|");  if (!tok) continue; strncpy(s.start_name, tok, 63);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.start_x = (float)atof(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.start_y = (float)atof(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.start_z = (float)atof(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; strncpy(s.end_name, tok, 63);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.end_x = (float)atof(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.end_y = (float)atof(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.end_z = (float)atof(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.weather_idx = atoi(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; s.hour = atoi(tok);
        tok = strtok(nullptr, "|");     if (!tok) continue; strncpy(s.vehicle, tok, 63);
        g_sections.push_back(s);
    }
    fclose(f);
}

static std::string make_csv_path(const char* prefix) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[512];
    snprintf(buf, sizeof(buf), "%s%s_%04d%02d%02d_%02d%02d%02d_%s.csv",
             g_bench_dir, prefix, st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, g_bench_tag);
    return std::string(buf);
}

// ── Teleport helper ─────────────────────────────────────────────────────────

static void teleport_godoff_job(void*) {
    g_scriptWait(5000);
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) return;
    disable_god_mode(ped);
}

static void teleport_to(float x, float y, float z) {
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) return;
    if (z < 1.0f) z = 30.0f;
    enable_god_mode(ped);
    Vector3 pos = { x, y, z, 0 };
    set_entity_coords(ped, pos);
    if (g_api) g_api->post_job(g_ctx, "tp_god", teleport_godoff_job, nullptr);
}

// ── Vehicle spawn helper ────────────────────────────────────────────────────

static Entity spawn_vehicle_at(const char* model_name, float x, float y, float z, float heading) {
    Entity out = {};
    if (!g_spawnVehicle) return out;
    uint64_t key = murmur3_vehicle_key(model_name);
    Vec3f pos = { x, y, z };
    g_spawnVehicle(key, pos, heading, &out);
    return out;
}

// ── Location picker + Save Start/End callbacks ─────────────────────────────

static void on_pick_location(void* user) {
    size_t idx = (size_t)(uintptr_t)user;
    if (idx >= g_kero_locs.size()) return;
    auto& loc = g_kero_locs[idx];

    teleport_to(loc.x, loc.y, loc.z);
    strncpy(g_selected_loc_name, loc.name.c_str(), sizeof(g_selected_loc_name) - 1);
    g_selected_loc_name[sizeof(g_selected_loc_name) - 1] = '\0';

    char msg[256];
    snprintf(msg, sizeof(msg), "%s — position yourself, then Save Start or Save End", loc.name.c_str());
    g_api->notify(g_ctx, msg);
}

static void on_save_start(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) return;
    Vector3 pos = get_entity_coords(ped);

    memset(&g_pending, 0, sizeof(g_pending));
    const char* name = g_selected_loc_name[0] ? g_selected_loc_name : "Custom";
    strncpy(g_pending.start_name, name, sizeof(g_pending.start_name) - 1);
    g_pending.start_x = pos.x;
    g_pending.start_y = pos.y;
    g_pending.start_z = pos.z;
    g_has_start = true;

    char msg[256];
    snprintf(msg, sizeof(msg), "Start saved: %s (%.1f, %.1f, %.1f)", name, pos.x, pos.y, pos.z);
    g_api->notify(g_ctx, msg);
}

static void on_save_end(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (!g_has_start) { g_api->notify(g_ctx, "Save a start first!"); return; }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) return;
    Vector3 pos = get_entity_coords(ped);

    const char* name = g_selected_loc_name[0] ? g_selected_loc_name : "Custom";
    strncpy(g_pending.end_name, name, sizeof(g_pending.end_name) - 1);
    g_pending.end_x = pos.x;
    g_pending.end_y = pos.y;
    g_pending.end_z = pos.z;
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
}

// ── Vehicle picker callback ─────────────────────────────────────────────────

static void on_pick_vehicle(void* user) {
    size_t idx = (size_t)(uintptr_t)user;
    if (idx >= g_kero_vehs.size()) return;
    auto& veh = g_kero_vehs[idx];
    strncpy(g_sec_vehicle, veh.model.c_str(), sizeof(g_sec_vehicle) - 1);
    g_sec_vehicle[sizeof(g_sec_vehicle) - 1] = '\0';

    if (g_veh_item != 0 && KEROSENE_API_HAS(g_api, item_set_text))
        g_api->item_set_text(g_ctx, g_veh_item, veh.model.c_str());

    char msg[128];
    snprintf(msg, sizeof(msg), "Vehicle: %s [%s]", veh.model.c_str(), veh.category.c_str());
    g_api->notify(g_ctx, msg);
}

// ── Build location sub-menus ────────────────────────────────────────────────

static void build_location_menus() {
    if (!g_api || !g_loc_menu) return;

    std::vector<std::string> regions;
    for (auto& loc : g_kero_locs) {
        bool found = false;
        for (auto& r : regions) if (r == loc.region) { found = true; break; }
        if (!found) regions.push_back(loc.region);
    }

    for (size_t ri = 0; ri < regions.size(); ri++) {
        KeroMenu rmenu = g_api->menu_create(g_ctx, regions[ri].c_str());
        g_loc_region_menus.push_back(rmenu);
        g_api->add_link(g_ctx, g_loc_menu, regions[ri].c_str(), "Browse locations", rmenu);

        std::vector<std::string> cats;
        for (auto& loc : g_kero_locs) {
            if (loc.region != regions[ri]) continue;
            bool found = false;
            for (auto& c : cats) if (c == loc.category) { found = true; break; }
            if (!found) cats.push_back(loc.category);
        }

        for (auto& cat : cats) {
            g_api->add_header(g_ctx, rmenu, cat.c_str());
            std::vector<std::string> seen;
            for (size_t i = 0; i < g_kero_locs.size(); i++) {
                auto& loc = g_kero_locs[i];
                if (loc.region != regions[ri] || loc.category != cat) continue;
                bool dup = false;
                for (auto& s : seen) if (s == loc.name) { dup = true; break; }
                if (dup) continue;
                seen.push_back(loc.name);
                char desc[128];
                snprintf(desc, sizeof(desc), "%.0f, %.0f", loc.x, loc.y);
                g_api->add_action(g_ctx, rmenu, loc.name.c_str(), desc,
                                  on_pick_location, (void*)(uintptr_t)i);
            }
        }
    }
}

static void rebuild_near_menu() {
    if (!g_api || !g_near_menu || !g_vh_ok) return;
    if (KEROSENE_API_HAS(g_api, menu_clear))
        g_api->menu_clear(g_ctx, g_near_menu);

    g_api->add_action(g_ctx, g_near_menu, "Refresh",
                      "Update list from current position", [](void*) { rebuild_near_menu(); }, nullptr);
    g_api->add_header(g_ctx, g_near_menu, "");

    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) {
        g_api->add_info(g_ctx, g_near_menu, "Error", "No player ped", nullptr, nullptr);
        return;
    }
    Vector3 pos = get_entity_coords(ped);

    struct NearLoc { size_t idx; float dist; };
    std::vector<NearLoc> nearby;
    for (size_t i = 0; i < g_kero_locs.size(); i++) {
        auto& loc = g_kero_locs[i];
        float dx = loc.x - pos.x, dy = loc.y - pos.y;
        float d = sqrtf(dx * dx + dy * dy);
        if (d <= 5000.0f)
            nearby.push_back({ i, d });
    }
    for (size_t i = 0; i < nearby.size(); i++)
        for (size_t j = i + 1; j < nearby.size(); j++)
            if (nearby[j].dist < nearby[i].dist)
                std::swap(nearby[i], nearby[j]);

    if (nearby.empty()) {
        g_api->add_info(g_ctx, g_near_menu, "None", "No locations within 5 km", nullptr, nullptr);
        return;
    }

    std::vector<std::string> seen;
    int count = 0;
    for (auto& nl : nearby) {
        if (count >= 50) break;
        auto& loc = g_kero_locs[nl.idx];
        bool dup = false;
        for (auto& s : seen) if (s == loc.name) { dup = true; break; }
        if (dup) continue;
        seen.push_back(loc.name);
        char desc[128];
        snprintf(desc, sizeof(desc), "%.0fm — %s", nl.dist, loc.category.c_str());
        g_api->add_action(g_ctx, g_near_menu, loc.name.c_str(), desc,
                          on_pick_location, (void*)(uintptr_t)nl.idx);
        count++;
    }

    char msg[64];
    snprintf(msg, sizeof(msg), "%d locations within 5 km", count);
    g_api->notify(g_ctx, msg);
}

static void build_vehicle_menu() {
    if (!g_api || !g_vehicle_menu) return;

    // collect unique categories, preserve order from file
    std::vector<std::string> cats;
    for (auto& v : g_kero_vehs) {
        bool found = false;
        for (auto& c : cats) if (c == v.category) { found = true; break; }
        if (!found) cats.push_back(v.category);
    }

    for (auto& cat : cats) {
        g_api->add_header(g_ctx, g_vehicle_menu, cat.c_str());
        for (size_t i = 0; i < g_kero_vehs.size(); i++) {
            if (g_kero_vehs[i].category != cat) continue;
            g_api->add_action(g_ctx, g_vehicle_menu, g_kero_vehs[i].model.c_str(),
                              cat.c_str(), on_pick_vehicle, (void*)(uintptr_t)i);
        }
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
    if (g_wth_item != 0 && KEROSENE_API_HAS(g_api, item_set_text))
        if (val >= 0 && val < NUM_WEATHER_PRESETS)
            g_api->item_set_text(g_ctx, g_wth_item, WEATHER_PRESETS[val]);
}
static void on_sec_hour_change(void*, int32_t val) { g_sec_hour = val; }
static void on_sec_count_text(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "%zu section(s)", g_sections.size());
}
static void on_loc_count_text(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "%zu locations, %zu vehicles", g_kero_locs.size(), g_kero_vehs.size());
}

// section navigation
static void on_sec_nav_change(void*, int32_t val) { g_sec_nav_idx = val; }
static void on_sec_nav_info_text(void*, char* out, uint32_t cap) {
    if (g_sections.empty()) { snprintf(out, cap, "no sections"); return; }
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) { snprintf(out, cap, "—"); return; }
    auto& s = g_sections[idx];
    snprintf(out, cap, "%s->%s %s %dh %s",
             s.start_name, s.end_name,
             (s.weather_idx >= 0 && s.weather_idx < NUM_WEATHER_PRESETS) ? WEATHER_PRESETS[s.weather_idx] : "?",
             s.hour, s.vehicle);
}
static void on_goto_start(void*) {
    if (!g_vh_ok || g_sections.empty()) return;
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) return;
    teleport_to(g_sections[idx].start_x, g_sections[idx].start_y, g_sections[idx].start_z);
    char msg[128]; snprintf(msg, sizeof(msg), "Teleported to start: %s", g_sections[idx].start_name);
    g_api->notify(g_ctx, msg);
}
static void on_goto_end(void*) {
    if (!g_vh_ok || g_sections.empty()) return;
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) return;
    teleport_to(g_sections[idx].end_x, g_sections[idx].end_y, g_sections[idx].end_z);
    char msg[128]; snprintf(msg, sizeof(msg), "Teleported to end: %s", g_sections[idx].end_name);
    g_api->notify(g_ctx, msg);
}
static void on_delete_section(void*) {
    if (g_sections.empty()) return;
    int idx = g_sec_nav_idx;
    if (idx < 0 || idx >= (int)g_sections.size()) return;
    char msg[128]; snprintf(msg, sizeof(msg), "Deleted #%d: %s->%s",
                            idx + 1, g_sections[idx].start_name, g_sections[idx].end_name);
    g_sections.erase(g_sections.begin() + idx);
    save_sections();
    if (g_sec_nav_idx >= (int)g_sections.size() && g_sec_nav_idx > 0) g_sec_nav_idx--;
    g_api->notify(g_ctx, msg);
}

// ── Drive bench (sections: teleport → spawn vehicle → drive) ──────────────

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

    // wait for the user to close the Kerosene overlay
    if (KEROSENE_API_HAS(g_api, get_state)) {
        uint32_t st = g_api->get_state(g_ctx);
        if (st & KEROSENE_STATE_MENU_OPEN) {
            g_api->notify(g_ctx, "Close the Kerosene menu to start the bench");
            for (int w = 0; w < 300 && !g_stop_req; w++) {
                g_scriptWait(100);
                st = g_api->get_state(g_ctx);
                if (!(st & KEROSENE_STATE_MENU_OPEN)) break;
            }
            if (st & KEROSENE_STATE_MENU_OPEN) {
                g_api->notify(g_ctx, "Menu still open — bench cancelled");
                g_running = false;
                return;
            }
            g_scriptWait(500);
        }
    }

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

    // god mode + disable police + kill vibration for the duration of the bench
    enable_god_mode(ped);
    set_max_wanted_level(0);
    clear_player_wanted_level(ped);
    set_police_ignore_player(ped, true);
    hook_vibration();
    if (!g_vib_hooks[0].hooked && !g_vib_hooks[1].hooked && !g_vib_hooks[2].hooked)
        g_api->notify(g_ctx, "Tip: set Vibration & Haptics Strength to 0 in game settings");

    snprintf(msg, sizeof(msg), "Drive bench: %zu sections, tag=%s", total, g_bench_tag);
    g_api->notify(g_ctx, msg);

    Entity spawned_vehicle = {};

    for (size_t i = 0; i < total && !g_stop_req; i++) {
        auto& sec = g_sections[i];

        // set weather & time
        if (sec.weather_idx >= 0 && sec.weather_idx < NUM_WEATHER_PRESETS)
            set_weather_type(WEATHER_PRESETS[sec.weather_idx]);
        set_clock_time(sec.hour, 0, 0);

        // teleport to start
        float sz = (sec.start_z < 1.0f) ? 30.0f : sec.start_z;
        Vector3 start_pos = { sec.start_x, sec.start_y, sz, 0 };
        set_entity_coords(ped, start_pos);

        const char* weather_name = (sec.weather_idx >= 0 && sec.weather_idx < NUM_WEATHER_PRESETS)
                                   ? WEATHER_PRESETS[sec.weather_idx] : "?";
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s->%s | %s %dh — spawning %s...",
                 i + 1, total, sec.start_name, sec.end_name,
                 weather_name, sec.hour, sec.vehicle);
        g_api->notify(g_ctx, msg);

        g_scriptWait(1000);

        // clean up previous spawned vehicle
        if (spawned_vehicle.a != 0 || spawned_vehicle.b != 0)
            set_entity_as_no_longer_needed(spawned_vehicle);

        // spawn the section's vehicle and put the player in it
        Entity vehicle = {};
        if (g_spawnVehicle && sec.vehicle[0] != '\0') {
            vehicle = spawn_vehicle_at(sec.vehicle, sec.start_x, sec.start_y, sz, 0.0f);
            if (vehicle.a != 0 || vehicle.b != 0) {
                g_scriptWait(500);
                set_ped_into_vehicle(ped, vehicle, -1);
                spawned_vehicle = vehicle;
                g_scriptWait(500);
            } else {
                snprintf(msg, sizeof(msg), "[%zu/%zu] Failed to spawn %s", i + 1, total, sec.vehicle);
                g_api->notify(g_ctx, msg);
            }
        }

        // settle
        snprintf(msg, sizeof(msg), "[%zu/%zu] Settling %ds...", i + 1, total, g_settle);
        g_api->notify(g_ctx, msg);
        g_scriptWait(static_cast<DWORD>(g_settle * 1000));

        // drive to end
        if (vehicle.a == 0 && vehicle.b == 0) {
            snprintf(msg, sizeof(msg), "[%zu/%zu] No vehicle, skipping drive", i + 1, total);
            g_api->notify(g_ctx, msg);
            continue;
        }

        float ez = (sec.end_z < 1.0f) ? 30.0f : sec.end_z;

        Vector3 cur_pos = get_entity_coords(ped);
        log_drive("=== DRIVE START [%zu/%zu] ===", i + 1, total);
        log_drive("player pos: %.2f, %.2f, %.2f", cur_pos.x, cur_pos.y, cur_pos.z);
        log_drive("dest: %.2f, %.2f, %.2f", sec.end_x, sec.end_y, ez);

        int drive_style = get_drive_style();
        float speed_ms = speed / 3.6f;
        log_drive("speed=%.0fkm/h (%.1fm/s) style=%d (%s)", speed, speed_ms, drive_style, get_drive_mode_name());

        set_driver_ability(ped, 1.0f);
        set_driver_aggressiveness(ped, 1.0f);
        set_vehicle_forward_speed(vehicle, 5.0f);
        task_vehicle_drive_to_coord(ped, vehicle, sec.end_x, sec.end_y, ez, speed_ms, drive_style);
        set_drive_task_driving_style(ped, drive_style);
        set_drive_task_cruise_speed(ped, speed_ms);

        snprintf(msg, sizeof(msg), "[%zu/%zu] Driving to %s...", i + 1, total, sec.end_name);
        g_api->notify(g_ctx, msg);

        int timeout_ms = 600 * 1000;
        int elapsed = 0;
        float min_dist = 999999.0f;
        int diverge_ticks = 0;
        int reroute_count = 0;
        bool arrived = false;
        bool moving = false;
        while (elapsed < timeout_ms && !g_stop_req) {
            g_scriptWait(1000);
            elapsed += 1000;
            Vector3 pos = get_entity_coords(ped);
            float ddx = pos.x - sec.end_x, ddy = pos.y - sec.end_y;
            float dist2d = sqrtf(ddx * ddx + ddy * ddy);
            if (dist2d < min_dist) {
                min_dist = dist2d;
                diverge_ticks = 0;
            } else {
                diverge_ticks++;
            }
            if (!moving && dist2d < min_dist - 5.0f) moving = true;
            log_drive("t=%ds pos=%.1f,%.1f,%.1f dist=%.0fm min=%.0fm div=%d", elapsed / 1000, pos.x, pos.y, pos.z, dist2d, min_dist, diverge_ticks);
            if (dist2d < radius) {
                log_drive("ARRIVED exact dist=%.1fm", dist2d);
                snprintf(msg, sizeof(msg), "[%zu/%zu] Arrived (%.0fm)", i + 1, total, dist2d);
                g_api->notify(g_ctx, msg);
                arrived = true;
                break;
            }

            if (moving && diverge_ticks >= 8) {
                log_drive("ARRIVED closest-approach min=%.0fm now=%.0fm", min_dist, dist2d);
                snprintf(msg, sizeof(msg), "[%zu/%zu] Closest approach (%.0fm)", i + 1, total, min_dist);
                g_api->notify(g_ctx, msg);
                arrived = true;
                break;
            }

            if (diverge_ticks >= 15 && reroute_count < 2) {
                reroute_count++;
                log_drive("REROUTE #%d dist=%.0fm (min was %.0fm)", reroute_count, dist2d, min_dist);
                task_vehicle_drive_to_coord(ped, vehicle, sec.end_x, sec.end_y, ez, speed_ms, drive_style);
                set_drive_task_driving_style(ped, drive_style);
                set_drive_task_cruise_speed(ped, speed_ms);
                diverge_ticks = 0;
                min_dist = dist2d;
            }

            if (reroute_count >= 2 && diverge_ticks >= 10) {
                log_drive("GAVE UP min=%.0fm now=%.0fm", min_dist, dist2d);
                snprintf(msg, sizeof(msg), "[%zu/%zu] Gave up (closest %.0fm)", i + 1, total, min_dist);
                g_api->notify(g_ctx, msg);
                break;
            }


        }
        if (!arrived && elapsed >= timeout_ms) {
            Vector3 pos = get_entity_coords(ped);
            float ddx = pos.x - sec.end_x, ddy = pos.y - sec.end_y;
            float dist2d = sqrtf(ddx * ddx + ddy * ddy);
            log_drive("TIMEOUT dist=%.0fm min=%.0fm pos=%.1f,%.1f,%.1f", dist2d, min_dist, pos.x, pos.y, pos.z);
            snprintf(msg, sizeof(msg), "[%zu/%zu] Timeout (%.0fm away)", i + 1, total, dist2d);
            g_api->notify(g_ctx, msg);
        }
    }

    // save results first (safe, no game natives)
    stop_presentmon();
    generate_report(pm_csv.c_str());
    unhook_vibration();

    // exit vehicle
    g_scriptWait(500);
    task_leave_any_vehicle(ped);

    snprintf(msg, sizeof(msg), g_stop_req ? "Drive bench stopped — CSV: %s" : "Drive bench done — CSV: %s", pm_csv.c_str());
    g_api->notify(g_ctx, msg);
    g_running = false;
}

static void on_stop_run(void*) {
    if (!g_running) { g_api->notify(g_ctx, "Nothing running"); return; }
    g_stop_req = true;
    g_api->notify(g_ctx, "Stopping...");
}

static void on_start_drive_bench(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_running) { g_api->notify(g_ctx, "Run already in progress"); return; }
    g_running = true;
    g_stop_req = false;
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

static KeroItem g_drive_mode_item = 0;

static void on_drive_mode_change(void*, int32_t val) {
    if (val < 0 || val >= NUM_DRIVE_MODES) val = 0;
    g_drive_mode = val;
    if (KEROSENE_API_HAS(g_api, item_set_text) && g_drive_mode_item)
        g_api->item_set_text(g_ctx, g_drive_mode_item, DRIVE_MODES[val].name);
}

static void on_tag_change(void*, const char* val) {
    strncpy(g_bench_tag, val, sizeof(g_bench_tag) - 1);
    g_bench_tag[sizeof(g_bench_tag) - 1] = '\0';
}

// ── PGO run (teleport + wait, no measurement) — uses locations ─────────────

static void pgo_run_job(void*) {
    if (g_kero_locs.empty()) {
        g_api->notify(g_ctx, "No locations loaded");
        g_running = false;
        return;
    }
    Entity ped = player_ped_id();
    if (ped.a == 0 && ped.b == 0) { g_api->notify(g_ctx, "No player ped"); g_running = false; return; }

    char msg[128];
    size_t total = g_kero_locs.size();
    g_api->notify(g_ctx, "PGO run starting...");
    for (size_t i = 0; i < total && !g_stop_req; i++) {
        auto& loc = g_kero_locs[i];
        Vector3 target = { loc.x, loc.y, loc.z, 0 };
        set_entity_coords(ped, target);
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — waiting %ds", i + 1, total, loc.name.c_str(), g_duration);
        g_api->notify(g_ctx, msg);
        g_scriptWait(static_cast<DWORD>(g_duration * 1000));
    }
    g_api->notify(g_ctx, g_stop_req ? "PGO run stopped" : "PGO run complete!");
    g_running = false;
}

static void on_start_pgo(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_running) { g_api->notify(g_ctx, "Run already in progress"); return; }
    g_running = true;
    g_stop_req = false;
    if (g_api->post_job(g_ctx, "PGO profiling run", pgo_run_job, nullptr) != KEROSENE_OK) {
        g_api->notify(g_ctx, "Failed to start job");
        g_running = false;
    }
}

// ── Bench run (teleport + PresentMon) — uses locations ─────────────────────

static void bench_run_job(void*) {
    if (g_kero_locs.empty()) {
        g_api->notify(g_ctx, "No locations loaded");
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
    size_t total = g_kero_locs.size();
    std::string pm_csv = make_csv_path("bench");
    if (!start_presentmon(pm_csv.c_str())) {
        g_api->notify(g_ctx, "Failed to start PresentMon");
        g_running = false;
        return;
    }
    hook_vibration();
    if (!g_vib_hooks[0].hooked && !g_vib_hooks[1].hooked && !g_vib_hooks[2].hooked)
        g_api->notify(g_ctx, "Tip: set Vibration & Haptics Strength to 0 in game settings");
    for (size_t i = 0; i < total && !g_stop_req; i++) {
        auto& loc = g_kero_locs[i];
        Vector3 target = { loc.x, loc.y, loc.z, 0 };
        set_entity_coords(ped, target);
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — settling %ds...", i + 1, total, loc.name.c_str(), g_settle);
        g_api->notify(g_ctx, msg);
        g_scriptWait(static_cast<DWORD>(g_settle * 1000));
        if (g_stop_req) break;
        snprintf(msg, sizeof(msg), "[%zu/%zu] %s — recording %ds...", i + 1, total, loc.name.c_str(), g_duration);
        g_api->notify(g_ctx, msg);
        g_scriptWait(static_cast<DWORD>(g_duration * 1000));
    }
    stop_presentmon();
    generate_report(pm_csv.c_str());
    unhook_vibration();
    snprintf(msg, sizeof(msg), g_stop_req ? "Bench stopped — CSV: %s" : "Bench done — CSV: %s", pm_csv.c_str());
    g_api->notify(g_ctx, msg);
    g_running = false;
}

static void on_start_bench(void*) {
    if (!g_vh_ok) { g_api->notify(g_ctx, "ViceHook not available"); return; }
    if (g_running) { g_api->notify(g_ctx, "Run already in progress"); return; }
    g_running = true;
    g_stop_req = false;
    if (g_api->post_job(g_ctx, "Bench run", bench_run_job, nullptr) != KEROSENE_OK) {
        g_api->notify(g_ctx, "Failed to start job");
        g_running = false;
    }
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
    strncpy(out->version, ADDON_VERSION,                    sizeof(out->version) - 1);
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
    ensure_bench_dir();
    load_kerosene_locations();
    load_kerosene_vehicles();
    load_sections();
    {
        char init_msg[256];
        snprintf(init_msg, sizeof(init_msg), "PGO: %zu sections loaded, %zu locations, %zu vehicles",
                 g_sections.size(), g_kero_locs.size(), g_kero_vehs.size());
        api->notify(g_ctx, init_msg);
    }

    // ── Main page (MUST be first menu_create) ──
    KeroMenu menu = api->menu_create(g_ctx, "PGO & Bench");
    if (!menu) return KEROSENE_ERROR;

    // ── Sub-menus (created after main page) ──
    g_loc_menu     = api->menu_create(g_ctx, "Locations");
    g_near_menu    = api->menu_create(g_ctx, "Near");
    g_vehicle_menu = api->menu_create(g_ctx, "Vehicle");

    // Near link at top of Locations menu (before regions)
    api->add_link(g_ctx, g_loc_menu, "Near >>",
                  "Locations within 5 km", g_near_menu);
    api->add_header(g_ctx, g_loc_menu, "");

    build_location_menus();
    build_vehicle_menu();

    // initial Near menu: just the Refresh button
    api->add_action(g_ctx, g_near_menu, "Refresh",
                    "Update list from current position", [](void*) { rebuild_near_menu(); }, nullptr);

    // ── Data info ──
    api->add_header(g_ctx, menu, "Data");
    api->add_info(g_ctx, menu, "Loaded", "Kerosene locations & vehicles", on_loc_count_text, nullptr);

    // ── Settings ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Settings");

    KeroItem dur = api->add_int(g_ctx, menu, "Duration per spot",
                                "Seconds at each location (PGO: wait, Bench: sample)",
                                60, 15, 180, 15, "%ds", on_duration_change, nullptr);
    api->item_set_saved(g_ctx, dur, 1);

    KeroItem stl = api->add_int(g_ctx, menu, "Settle time",
                                "Seconds to wait after teleport before measurement",
                                5, 2, 30, 1, "%ds", on_settle_change, nullptr);
    api->item_set_saved(g_ctx, stl, 1);

    if (KEROSENE_API_HAS(api, add_text_input)) {
        KeroItem tag = api->add_text_input(g_ctx, menu, "Bench tag",
                                           "Label for the CSV filename",
                                           "Tag name", "default", on_tag_change, nullptr);
        api->item_set_saved(g_ctx, tag, 1);
    }

    // ── Sections (Drive Bench) ──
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

    // Vehicle picker link
    g_veh_item = api->add_action(g_ctx, menu, "Vehicle: emerus",
                                 "Pick vehicle model for next section",
                                 nullptr, nullptr);
    api->add_link(g_ctx, menu, "Vehicle >>",
                  "Pick vehicle from Kerosene's vehicle list", g_vehicle_menu);

    // Locations + Save Start / Save End
    api->add_link(g_ctx, menu, "Locations >>",
                  "Teleport to an area, then position yourself", g_loc_menu);
    api->add_action(g_ctx, menu, "Save Start",
                    "Save current position as section start", on_save_start, nullptr);
    api->add_action(g_ctx, menu, "Save End",
                    "Save current position as section end", on_save_end, nullptr);

    api->add_action(g_ctx, menu, "Clear Sections",
                    "Remove all saved sections", on_clear_sections, nullptr);

    // ── Navigate Sections ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Navigate Sections");

    api->add_int(g_ctx, menu, "Section #",
                 "Browse saved sections",
                 0, 0, 99, 1, "#%d", on_sec_nav_change, nullptr);

    api->add_info(g_ctx, menu, "Details", "Current section details", on_sec_nav_info_text, nullptr);

    api->add_action(g_ctx, menu, "Go to Start",
                    "Teleport to current section's start", on_goto_start, nullptr);
    api->add_action(g_ctx, menu, "Go to End",
                    "Teleport to current section's end", on_goto_end, nullptr);
    api->add_action(g_ctx, menu, "Delete Section",
                    "Remove the currently selected section", on_delete_section, nullptr);

    // drive settings
    KeroItem spd = api->add_int(g_ctx, menu, "Drive speed",
                                "AI driving speed",
                                200, 20, 300, 10, "%d km/h", on_drive_speed_change, nullptr);
    api->item_set_saved(g_ctx, spd, 1);

    g_drive_mode_item = api->add_int(g_ctx, menu, "Drive mode",
                                "Rush / Normal / Reckless / Straight",
                                0, 0, NUM_DRIVE_MODES - 1, 1, "%d", on_drive_mode_change, nullptr);
    if (KEROSENE_API_HAS(api, item_set_text))
        api->item_set_text(g_ctx, g_drive_mode_item, DRIVE_MODES[0].name);
    api->item_set_saved(g_ctx, g_drive_mode_item, 1);

    KeroItem rad = api->add_int(g_ctx, menu, "Arrival radius",
                                "Distance to consider arrived",
                                20, 5, 50, 5, "%dm", on_arrive_radius_change, nullptr);
    api->item_set_saved(g_ctx, rad, 1);

    // ── Run ──
    api->add_header(g_ctx, menu, "");
    api->add_header(g_ctx, menu, "Run");

    api->add_action(g_ctx, menu, "Start PGO Run",
                    "Teleport through Kerosene locations (no measurement)",
                    on_start_pgo, nullptr);
    api->add_action(g_ctx, menu, "Start Bench Run",
                    "Teleport + measure frametime at each location",
                    on_start_bench, nullptr);
    api->add_action(g_ctx, menu, "Start Drive Bench",
                    "Spawn vehicle, drive sections (weather+time per section)",
                    on_start_drive_bench, nullptr);
    api->add_action(g_ctx, menu, "Stop",
                    "Stop the current PGO / Bench / Drive run",
                    on_stop_run, nullptr);

    // ── Log status ──
    char log_msg[512];
    snprintf(log_msg, sizeof(log_msg), "Loaded %zu locations, %zu vehicles from Kerosene data",
             g_kero_locs.size(), g_kero_vehs.size());
    api->log(g_ctx, KEROSENE_LOG_INFO, log_msg);

    if (!g_vh_ok) api->log(g_ctx, KEROSENE_LOG_WARNING, "ViceHook.dll not found");
    if (g_spawnVehicle)
        api->log(g_ctx, KEROSENE_LOG_INFO, "spawnVehicle resolved from ViceHook");
    else
        api->log(g_ctx, KEROSENE_LOG_WARNING, "spawnVehicle not found — drive bench will skip vehicle spawn");

    if (g_pm_exe[0]) {
        snprintf(log_msg, sizeof(log_msg), "PresentMon: %s", g_pm_exe);
        api->log(g_ctx, KEROSENE_LOG_INFO, log_msg);
    } else {
        api->log(g_ctx, KEROSENE_LOG_WARNING, "PresentMon not found");
    }

    api->log(g_ctx, KEROSENE_LOG_INFO, "PGO Profiler & Bench v7 ready");
    return KEROSENE_OK;
}

extern "C" KEROSENE_EXPORT void KEROSENE_CALL
kerosene_addon_shutdown(void) {
    stop_presentmon();
    unhook_vibration();
    g_running = false;
    g_kero_locs.clear();
    g_kero_vehs.clear();
    g_sections.clear();
    g_loc_region_menus.clear();
    g_selected_loc_name[0] = '\0';
}
