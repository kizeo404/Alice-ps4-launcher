/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Native entry for running Wine's own Unix side inside the title.
 *
 * The title runs one game per process (src/pw_wine_launch.h). Started with
 * no game it shows the launcher, without loading Wine; choosing a game
 * restarts the title with sceSystemServiceLoadExec and the game's
 * arguments. Holding Options+Create for 3 s in a game sends it Alt+F4;
 * when Wine exits, or the game does not close in time, the title restarts
 * into the launcher.
 *
 * The launcher and a game request the /data mount, where the library is.
 * A game then loads ntdll.prx, prepares Wine's
 * environment and enters __wine_main on a dedicated thread
 * (src/pw_wine_start.c). Wine's stderr reaches ps5log/1 through the sink
 * ntdll exports (Wine patch 0560), so its debug channels become telemetry;
 * the main thread shows the frames Wine's user driver presents (patch 0400)
 * on VideoOut, turns DualSense buttons into Wine key events, and reports
 * Wine's address-space counters until Wine exits the process or the run
 * deadline passes. Wine's audio driver plays its mix on the console's main
 * audio port through the title's audio sink.
 *
 * A single-program title (tools/build_native.sh, PW_FIXED_PROFILE) has no
 * launcher: started with no game it starts its one profile, and where the
 * title would go back to the launcher it closes, to the console's home.
 */
#include "ps5log/ps5log.h"
#include "pw_diagnostics.h"
#undef PS5LOG_LOG
#define PS5LOG_LOG(...) pw_diagnostics_log(__VA_ARGS__)
#ifndef PW_BUILD_ID
#define PW_BUILD_ID "unknown"
#endif
#include "../src/pw_wine_start.h"
#include "../src/pw_launcher_render.h"
#include "../src/pw_script_input.h"
#include "../src/pw_wine_launch.h"
#include "../src/pw_game_menu.h"
#include "pw_data_mount.h"
#include "pw_audio_ps5.h"
#include "pw_pad_ps5.h"
#include "pw_hid_ps5.h"
#include "pw_osk_ps5.h"
#include "pw_videoout_ps5.h"
#include "pw_wine_library.h"
#include "pw_wine_prefix.h"
#include "native245_seed.h"
#include "../src/pw_present.h"
#include "../src/pw_spinner.h"
#include "../src/pw_tsc_calibrate.h"
#include "pw_wine_display.h"
#include "../include/prospero_win.h"

#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <orbis/_types/kernel.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "pw_remote_control.h"
#include "native279-username.h"
#include "native279-username-env.h"
#include "native280-username-ui.h"

#ifndef PW_TITLE_ID
#define PW_TITLE_ID "ALICE0001"
#endif
#define PW_APP_NAME "alice-wine64"

/* ⚠ The system suspend path waits for the GNM driver's per-frame submission
 * completion notification, including frames submitted through Vulkan/AGC.
 * Without it Shell suspend times out with
 * CPU_FAULT_SUBMITDONE_TIMEOUT_IN_SUSPEND_ASYNC even while idle, which the
 * user sees as a crash when closing the game. Restored from
 * src/prospero-win-patches-ps4/0026-wine64-report-gnm-submit-done.patch,
 * dropped by the 2026-10-28 upstream merge. */
extern int32_t sceGnmSubmitDone(void);
#ifdef PW_RELOCATABLE_WINE
/* Present only in the relocatable PRX build. Keep the eboot image mapped
 * through Sony display/input setup, then release its low range immediately
 * before Wine starts the selected Windows process.
 *
 * Restored 2026-10-28: the upstream sync dropped this, so the eboot stayed
 * mapped at 0x400000-0x49c000 and sceKernelReserveVirtualRange returned
 * ENOMEM for every fixed low reservation -- measured by vmprobe/1045 as
 * `query ... name=executable hole=0`. FalloutNV.exe then relocated to
 * 0x530000 (it had loaded at 0x400000 on 19 consecutive pre-sync runs) and
 * Oblivion, which cannot relocate, died at STATUS_CONFLICTING_ADDRESSES. */
/* Strong, not weak (archive 0204): the relocatable build always links
 * app_entry.c, which defines it, and a missing definition must fail the link
 * rather than produce a package that silently keeps 0x400000 mapped. */
extern int pw_relocated_wine_release_eboot(void);
#endif
#ifndef PW_FIXED_PROFILE
/* The id of the one profile a single-program title runs; "" for the launcher. */
#define PW_FIXED_PROFILE ""
#endif
static const char fixed_profile[] = PW_FIXED_PROFILE;
static int direct_maintenance; /* fixed once after the data grant */
/* N276_POLICY_BEGIN */
static const char direct_profile_text[] =
    "[application]\n"
    "id = alice-direct\n"
    "name = Alice Madness Returns\n"
    "executable = Z:\\data\\Alice\\Game\\Alice2\\Binaries\\Win32\\AliceMadnessReturns.exe\n"
    "working_directory = Z:\\data\\Alice\\Game\\Alice2\\Binaries\\Win32\n"
    /* -log: the engine's own log, the only place its device and map
     * failures are named. Startup movies are on; alice-nomovies disables them. */
    "arguments = -log\n"
    "dll_overrides = d3d9=n,dinput8=n,b\n"
    "prefix = alice-native\n"
    "runtime = wine-wow64\n"
    "architecture = pe32\n"
    "graphics = dxvk\n"
    "[display]\n"
    "desktop = 1920x1080\n"
    "scaling = fit\n"
    "menu = false\n"
    "show_fps = true\n"
    "[input]\n"
    "mode = xinput\n"
    "options = escape\n"
    "[runtime]\n"
    "cpu = native\n"
    "fast_clock = true\n"
    "thread_scheduling = false\n"
    "[debug]\n"
    "env = SDL_GAMECONTROLLERTYPE=0x045e/0x028e=PS4\n"
    "env = DXVK_LOG_LEVEL=info\n"
    "env = DXVK_LOG_PATH=/data/prospero-win/logs\n"
    "env = DXVK_STATE_CACHE=1\n"
    "env = DXVK_STATE_CACHE_PATH=/data/prospero-win/dxvk-cache\n"
    "env = DXVK_PS4_FPS_LOG=1\n"
    "env = PW_NATIVE_ALERT_UMTX=1\n"
    "env = PW_SERVER_PRIO=699\n"
    "env = DXVK_PS4_RACE_LOCK=0\n"
    "env = WINE_PS5_SYNC_SHARED=0\n"
    "env = PW_SEVENTH_CORE=1\n"
    "env = PW_PS4_FORCE_EXEC=0\n"
    "env = DXVK_PS4_NATIVE=menu\n"
    "env = DXVK_PS4_NATIVE_ONLY=1\n"
    "env = DXVK_PS4_NATIVE_ENC_WORKER=1\n"
    "env = DXVK_PS4_NATIVE_FX_WORKER=1\n"
    "env = DXVK_PS4_NATIVE_PRESENT_ASYNC=1\n"
    "env = DXVK_PS4_NATIVE_ENC_SPLIT=2\n"
    "env = DXVK_PS4_NATIVE_FX_DEDUPE=1\n"
    "env = DXVK_PS4_NATIVE_FX_BATCH=1\n"
    "env = DXVK_PS4_NATIVE_PIN_STAMP=1\n"
    "env = DXVK_PS4_NATIVE_FX_LITE=1\n"
    "env = DXVK_PS4_NATIVE_FX_BRACKET_LITE=1\n"
    "env = SDL_LOGGING=input=debug\n"
    "winedebug = err+all,+loaddll\n"; /* reh24: log guest module bases to resolve scan eips */
static PwGameProfile direct_profile;
static PwWineApp direct_app;
static int direct_single(int maintenance, int fixed) { return !maintenance || fixed; }
static int direct_init(PwWineLaunch *out)
{
    char *args[] = { "profile=alice-direct", NULL };
    if (pw_game_profile_parse((const uint8_t *)direct_profile_text,
                              sizeof(direct_profile_text) - 1, &direct_profile) != PW_OK)
        return -1;
    direct_app = (PwWineApp){ direct_profile.app.id, direct_profile.app.name,
                              "", direct_profile.app.executable };
    if (pw_wine_launch_parse(1, args, &direct_app, 1, out) != 0 ||
        out->mode != PW_WINE_LAUNCH_GAME || out->app != &direct_app)
        return -1;
    return 0;
}
/* N276_POLICY_END */
static int single_program(void) { return direct_single(direct_maintenance, fixed_profile[0] != '\0'); }

/* Where the title's Wine runtime can be seen: /app0 inside the sandbox;
 * once /data is granted the process sees the real root, where /app0 does
 * not exist (measured), and the sandbox's view of app0 is used instead. */
#define PW_WINE64_RUNTIME "/win/wine/lib/wine/x86_64-unix"
/* Its 64-bit PE modules, among them the WoW64 CPU backends. */
#define PW_WINE64_PE_RUNTIME "/win/wine/lib/wine/x86_64-windows"
#define PW_SANDBOX_APP0 "/mnt/sandbox/" PW_TITLE_ID "_000/app0"
static const char *const runtime_roots[] = { "/app0", PW_SANDBOX_APP0 };
/* The title's data: profiles/, input/, prefix/ and prefixes/<name>. */
#ifndef PW_WINE64_ROOT_DATA
#define PW_WINE64_ROOT_DATA "/data/prospero-win"            /* when /data is granted */
#endif
#ifndef PW_WINE64_ROOT_SANDBOX
#define PW_WINE64_ROOT_SANDBOX "/download0/prospero-win"    /* sandbox fallback */
#endif
#ifndef PW_WINE64_DEBUG
/* No +seh: WoW64 callback returns unwind with 80000026 many times a second
 * and would flood the sink. */
#define PW_WINE64_DEBUG "err+all,+loaddll,+process"
#endif
#ifndef PW_WINE64_SECONDS
/* A game closes itself this long after it started; 0 lets it run until it
 * is closed. Pinball presents its first frame about 31 s in (run 13). */
#define PW_WINE64_SECONDS 0
#endif
#ifndef PW_WINE64_WAIT_WATCHDOG
/* 1 turns on Wine's wait watchdog (patch 0680): a snapshot of what every
 * thread waits on every two seconds, for stalls that logging hides.
 * On while the freezes in the middle of a level are still unexplained. */
#define PW_WINE64_WAIT_WATCHDOG 1
#endif
#ifndef PW_WINE64_HEAP_FLEXIBLE
/* A/B control: keep Wine's Unix heap on its existing anonymous mmap backing
 * instead of PS4 direct memory. Restored 2026-10-28 -- the upstream sync left
 * build-relocatable-wine-ps4.sh validating and passing -D for this and for
 * PW_WINE64_SERVER_DIRECT_OFF while no source read either, so both switches
 * looked wired and did nothing. */
#define PW_WINE64_HEAP_FLEXIBLE 0
#endif
#ifndef PW_WINE64_SERVER_DIRECT_OFF
/* A/B control: route Wine server requests through the ordinary server thread
 * rather than the direct path, leaving the CPU backend and game data alone. */
#define PW_WINE64_SERVER_DIRECT_OFF 0
#endif
#ifndef PW_WINE64_SCRIPT
/* 1 drives the launcher unattended for validation: it opens
 * PW_WINE64_SCRIPT_CYCLES games, one per cycle in the library's order
 * (starting again after the last), each closed by the deadline above. */
#define PW_WINE64_SCRIPT 0
#endif
#ifndef PW_WINE64_SCRIPT_CYCLES
#define PW_WINE64_SCRIPT_CYCLES 2
#endif

#if PW_WINE64_SCRIPT
/* Unattended runs may also press keys in the game, from <root>/pw_script_keys:
 * one "<milliseconds after the game starts> <virtual-key code>" per line, for
 * instance "45000 0x0d" for ENTER. Each is posted as a press and release. */
#define PW_WINE64_SCRIPT_KEYS_MAX 64
static struct { uint64_t at_ns; uint32_t vk; } script_keys[PW_WINE64_SCRIPT_KEYS_MAX];
static size_t script_key_count, script_key_next;

static void script_keys_load(const char *root)
{
    char path[512];
    FILE *file;
    unsigned long ms, vk;

    script_key_count = script_key_next = 0;
    snprintf(path, sizeof(path), "%s/pw_script_keys", root);
    if (!(file = fopen(path, "r"))) return;
    while (script_key_count < PW_WINE64_SCRIPT_KEYS_MAX && fscanf(file, "%lu %li", &ms, (long *)&vk) == 2) {
        script_keys[script_key_count].at_ns = (uint64_t)ms * 1000000u;
        script_keys[script_key_count].vk = (uint32_t)vk;
        script_key_count++;
    }
    fclose(file);
    PS5LOG_LOG("PW_WINE64 script keys=%u", (unsigned)script_key_count);
}

/* A recorded macro (src/pw_script_input.h) from <root>/pw_script_input,
 * replayed through the path a USB keyboard and mouse take. */
static PwScriptInput script_input;
static size_t script_input_next;
/* What its pad and stick events hold: the game's XInput controller 0 adds
 * it to the DualSense's state every frame (xinput mode only). */
static PwScriptPad script_pad;
static uint64_t script_input_start_ns; /* 0 until its sync text appeared */
static PwScriptInputSync script_input_sync;
static long script_input_sync_offset;
static char script_input_sync_file[768];

static void script_input_load(const char *root)
{
    char path[512];
    FILE *file;
    long length = -1;
    char *text = MAP_FAILED;
    size_t bad = 0, capacity = 0, text_bytes = 0, storage_bytes = 0;
    PwScriptInputEvent *storage = MAP_FAILED;
    int status = PW_ERR_TRUNCATED; /* read short */

    memset(&script_input, 0, sizeof(script_input));
    memset(&script_pad, 0, sizeof(script_pad));
    script_input_next = 0;
    script_input_start_ns = 0;
    snprintf(path, sizeof(path), "%s/pw_script_input", root);
    if (!(file = fopen(path, "rb"))) return;
    /* The title's heap is small: the text and the events get pages of their own. */
    if (!fseek(file, 0, SEEK_END) && (length = ftell(file)) > 0 && !fseek(file, 0, SEEK_SET)) {
        text_bytes = (size_t)length;
        text = mmap(NULL, text_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (text != MAP_FAILED && fread(text, 1, text_bytes, file) == text_bytes) {
            capacity = pw_script_input_lines(text, text_bytes);
            storage_bytes = capacity * sizeof(*storage);
            storage = mmap(NULL, storage_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            status = storage == MAP_FAILED ? PW_ERR_VM :
                     pw_script_input_parse(text, text_bytes, storage, capacity, &script_input, &bad);
        }
    }
    fclose(file);
    if (text != MAP_FAILED) munmap(text, text_bytes);
    if (status != PW_OK && storage != MAP_FAILED) {
        munmap(storage, storage_bytes);
        memset(&script_input, 0, sizeof(script_input));
    }
    if (script_input.sync_path[0]) {
        snprintf(script_input_sync_file, sizeof(script_input_sync_file), "%s/%s", root, script_input.sync_path);
        script_input_sync = (PwScriptInputSync){ script_input.sync_text, 0 };
        /* Only what the file gains from now on: a game's log may keep
         * earlier sessions (Source's -condebug appends). */
        script_input_sync_offset = 0;
        if ((file = fopen(script_input_sync_file, "rb"))) {
            if (!fseek(file, 0, SEEK_END)) script_input_sync_offset = ftell(file);
            if (script_input_sync_offset < 0) script_input_sync_offset = 0;
            fclose(file);
        }
    }
    PS5LOG_LOG("PW_WINE64 script input status=%s events=%u bad_line=%u sync=%s pad_events=%u",
               pw_result_name(status), (unsigned)script_input.count, (unsigned)bad,
               script_input.sync_path[0] ? script_input.sync_path : "-", (unsigned)script_input.pad_events);
}

/* With a sync line, reads what the file gained since the last look; the
 * replay's clock starts once the text appeared. */
static void script_input_poll_sync(uint64_t now)
{
    char chunk[4096];
    size_t got;
    FILE *file;

    if (script_input_start_ns || !script_input.count) return;
    if (!script_input.sync_path[0]) {
        script_input_start_ns = now;
        return;
    }
    if (!(file = fopen(script_input_sync_file, "rb"))) return;
    if (!fseek(file, script_input_sync_offset, SEEK_SET)) {
        while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0) {
            script_input_sync_offset += (long)got;
            if (pw_script_input_sync_feed(&script_input_sync, chunk, got)) {
                script_input_start_ns = now;
                PS5LOG_LOG("PW_WINE64 script input synced at offset=%ld", script_input_sync_offset);
                break;
            }
        }
    }
    fclose(file);
}
#endif

/* The games, from <root>/profiles (native/pw_wine_library.h); nothing is
 * built in. catalog holds the valid ones for pw_wine_launch. */
static PwWineLibrary library;
static PwWineApp catalog[PW_WINE_LIBRARY_MAX];
static char catalog_detail[PW_WINE_LIBRARY_MAX][64];
static size_t catalog_count;
static const char *library_root = PW_WINE64_ROOT_SANDBOX;

/* The largest desktop shown: Wine's PS5 driver defaults to 800x600
 * (WINE_PS5_DESKTOP overrides, 1920x1080 for Warcraft III); bigger frames
 * are counted and dropped. */
enum { PW_WINE64_MAX_FRAME = 1920 * 1200 * 4, PW_WINE64_TICK_US = 16000,
       PW_WINE64_TICKS_PER_S = 60, PW_WINE64_CLOSE_WAIT_S = 5, PW_WINE64_LEAVE_WAIT_S = 5,
       /* Options+Create are also Start+Select, which games use together:
        * closing takes a hold no game asks for. */
       PW_WINE64_CLOSE_HOLD_S = 3 };

enum { PAD_CREATE = 0x1u, PAD_OPTIONS = 0x8u, PAD_UP = 0x10u, PAD_RIGHT = 0x20u,
       PAD_DOWN = 0x40u, PAD_LEFT = 0x80u, PAD_CIRCLE = 0x2000u, PAD_L1 = 0x400u, PAD_R1 = 0x800u,
       PAD_CROSS = 0x4000u, PAD_SQUARE = 0x8000u, PAD_CLOSE = PAD_OPTIONS | PAD_CREATE };
/* The pad core needs a key map to open; the title reads raw edges and maps
 * them with the game's bindings (pw_game_profile). */
static const PwPadKeyMap pad_open_map[] = { { PAD_CROSS, 0x20, 0, 0, "cross" } };


int sceSystemServiceLoadExec(const char *path, char *const argv[]);
int32_t sceSystemServiceGetAppIdOfBigApp(void);
int32_t sceKernelGetAppInfo(pid_t pid, OrbisAppInfo *info);
int32_t sceSystemServiceKillApp(uint32_t app_id, int32_t opt, int32_t method, int32_t reason);
int32_t sceKernelLoadStartModule(const char *path, size_t argc, const void *argv,
                                 uint32_t flags, const void *option, int *result);
int sceKernelGetModuleInfo(int32_t handle, void *info);
int sceKernelAvailableFlexibleMemorySize(size_t *bytes);

/* libkernel's description of one mapping of the title's own address space
 * (the layout every PS4 and PS5 SDK documents). */
typedef struct {
    uintptr_t start, end;
    int64_t offset;
    int32_t protection, memory_type;
    uint8_t flags;     /* bit 0 flexible, 1 direct, 2 stack, 3 pooled, 4 committed */
    char name[32];
} PwVirtualQueryInfo;
int sceKernelVirtualQuery(const void *address, int flags, void *info, size_t size);

/* diag4: ¿apunta este valor a un rango legible confirmado por VirtualQuery?
 * Solo para validar punteros de un candidato a TEB antes de leerlos. */
static int pw_diag4_ptr_readable(uintptr_t a)
{
    PwVirtualQueryInfo qi;
    memset(&qi, 0, sizeof(qi));
    if (sceKernelVirtualQuery((const void *)a, 1, &qi, sizeof(qi))) return 0;
    return a >= qi.start && a < qi.end && (qi.protection & 1);
}

/* Who holds the flexible memory: the title's mappings of it, summed by name
 * and protection, largest first. Logged once when less than 64 MiB is left
 * and once below 4 MiB, the levels at which a browser's views and then a
 * new thread's translator state were refused. */
static void log_flexible_holders(size_t available)
{
    enum { BUCKETS = 64, TOP = 16 };
    struct { char name[33]; int32_t protection; uint64_t bytes; uint32_t count; } bucket[BUCKETS];
    unsigned used = 0, other = 0;
    uint64_t total = 0, unnamed = 0;
    uintptr_t address = 0;
    PwVirtualQueryInfo info;

    memset(bucket, 0, sizeof(bucket));
    for (unsigned steps = 0; steps < 200000; steps++) {
        uint64_t bytes;
        unsigned i;

        memset(&info, 0, sizeof(info));
        if (sceKernelVirtualQuery((const void *)address, 1, &info, sizeof(info)) || info.end <= address) break;
        address = info.end;
        if (!(info.flags & 1)) continue;
        bytes = info.end - info.start;
        total += bytes;
        info.name[sizeof(info.name) - 1] = 0;
        if (!info.name[0]) unnamed += bytes;
        for (i = 0; i < used; i++)
            if (bucket[i].protection == info.protection && !strcmp(bucket[i].name, info.name)) break;
        if (i == used) {
            if (used == BUCKETS) { other++; continue; }
            used++;
            memcpy(bucket[i].name, info.name, sizeof(info.name));
            bucket[i].protection = info.protection;
        }
        bucket[i].bytes += bytes;
        bucket[i].count++;
    }
    PS5LOG_LOG("PW_WINE64 flexible_holders available=%zuK mapped=%lluK unnamed=%lluK buckets=%u overflow=%u",
               available >> 10, (unsigned long long)(total >> 10), (unsigned long long)(unnamed >> 10), used,
               other);
    for (unsigned rank = 0; rank < TOP && rank < used; rank++) {
        unsigned best = rank;
        for (unsigned i = rank + 1; i < used; i++)
            if (bucket[i].bytes > bucket[best].bytes) best = i;
        if (best != rank) {
            __typeof__(bucket[0]) swap = bucket[rank];
            bucket[rank] = bucket[best];
            bucket[best] = swap;
        }
        PS5LOG_LOG("PW_WINE64 flexible_holder rank=%u bytes=%lluK count=%u prot=%#x name=%s", rank + 1,
                   (unsigned long long)(bucket[rank].bytes >> 10), bucket[rank].count,
                   (unsigned)bucket[rank].protection, bucket[rank].name[0] ? bucket[rank].name : "-");
    }
}

static uint64_t now_ns(void)
{
    struct timespec value;

    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) return 0u;
    return (uint64_t)value.tv_sec * 1000000000u + (uint64_t)value.tv_nsec;
}

/* [runtime] fast_clock: the readers pw_tsc_measure takes. */
static uint64_t calibration_clock(void *context) { (void)context; return now_ns(); }
static uint64_t calibration_tsc(void *context) { (void)context; return __builtin_ia32_rdtsc(); }

/* ---- Wine stderr -> ps5log, one line per text line -------------------- */

static char sink_line[1024];
static size_t sink_used;
static pthread_mutex_t sink_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile unsigned long sink_calls;
/* Guest activity heartbeat. The title keeps presenting while the guest is
 * stuck, so record the guest CPU rate and the last change of the DXVK client
 * log; five quiet seconds in a row becomes an explicit stall line. */
static unsigned long long hb_prev_cpu_ms;
/* Diagnostico definitivo de congelamiento (solo lectura, sin tocar prios):
 * volcado de la vista del kernel en cada PW_GAME_STALL begin. */
extern int ps4_kstate_init(const char *own_name);
extern void ps4_kstate_report(int fd, const char *title, int interval_ms);
extern int ps4_kstate_recsize(void);
extern const unsigned char *ps4_kstate_buf(void);
extern size_t ps4_kstate_bufsize(void);
extern int ps4_kstate_off_tid(void);
extern int ps4_kstate_off_pid(void);
extern int ps4_kstate_off_tdname(void);
extern int ps4_kstate_off_stat(void);
extern int ps4_kstate_off_runtime(void);
static unsigned long long hb_d3d9_size;
static unsigned long long hb_d3d9_change_tick;
static unsigned int hb_stall_ticks;
static unsigned int hb_stall_reported;
/* The last "wine startup:" step, so a heartbeat or a later record says where
 * startup got to without replaying the log. */
static char wine_startup_step[96];
static volatile uint64_t wine_startup_step_at;

static void wine_output_sink(const char *str, size_t len)
{
    sink_calls++;
    pthread_mutex_lock(&sink_lock);
    for (size_t i = 0; i < len; i++) {
        if (str[i] == '\n' || sink_used == sizeof(sink_line) - 1) {
            sink_line[sink_used] = 0;
            /* Deep log first, without any lock of its own: the line reaches
             * the file before the buffered path can be lost to a crash. */
            pw_diagnostics_deep_raw("WINE ", sink_line, sink_used);
            if (!strncmp(sink_line, "wine startup: ", 14)) {
                snprintf(wine_startup_step, sizeof(wine_startup_step), "%s", sink_line + 14);
                wine_startup_step_at = now_ns();
            }
            PS5LOG_LOG("WINE %s", sink_line);
            sink_used = 0;
            if (str[i] == '\n') continue;
        }
        sink_line[sink_used++] = str[i];
    }
    pthread_mutex_unlock(&sink_lock);
}

/* ---- frames and input -------------------------------------------------- */

/* Wine presents on its own threads: keep a copy for the main thread. The
 * two frame buffers are mapped, not static: the title image must stay clear
 * of the low range PE32 executables occupy, and libc's heap is too small. */
static PwWineFrameBox frames;
static uint8_t *frame_shown;

static int wine_present(void *context, const void *bgra, uint32_t width, uint32_t height,
                        uint32_t stride)
{
    (void)context;
    return pw_wine_frame_box_put(&frames, bgra, width, height, stride);
}

/* ---- performance sampler ------------------------------------------------
 * One line a second with the frames the title actually showed, their mean
 * and worst gap, and the number of stalls (>50 ms). Both the session log
 * and deep.log get the same line, so a slow run can be correlated with the
 * Wine and DXVK records around it. The sampler only counts presents; it
 * never takes a lock or waits for the writer. */
typedef struct PwPerfSample {
    uint64_t window_ns, last_present_ns;
    uint64_t frames, gap_sum_ns, gap_max_ns, stalls;
} PwPerfSample;
static PwPerfSample perf;

static void perf_frame(uint64_t now)
{
    if (perf.last_present_ns) {
        uint64_t gap = now - perf.last_present_ns;
        perf.gap_sum_ns += gap;
        if (gap > perf.gap_max_ns) perf.gap_max_ns = gap;
        if (gap > 50000000ull) perf.stalls++;
    }
    perf.last_present_ns = now;
    perf.frames++;
}

static void perf_report(uint64_t now)
{
    uint64_t dt, fps, avg, worst;
    if (!perf.window_ns) { perf.window_ns = now; return; }
    dt = now - perf.window_ns;
    if (dt < 1000000000ull) return;
    fps = (perf.frames * 1000000000ull + dt / 2) / dt;
    avg = perf.frames ? perf.gap_sum_ns / perf.frames : 0;
    worst = perf.gap_max_ns;
    PS5LOG_LOG("PW_PERF window_ms=%llu frames=%llu fps=%llu avg_frame_ms=%llu "
               "worst_frame_ms=%llu stalls=%llu",
               (unsigned long long)(dt / 1000000ull), (unsigned long long)perf.frames,
               (unsigned long long)fps, (unsigned long long)(avg / 1000000ull),
               (unsigned long long)(worst / 1000000ull), (unsigned long long)perf.stalls);
    pw_diagnostics_deep_log("PW_PERF window_ms=%llu frames=%llu fps=%llu avg_frame_ms=%llu "
                            "worst_frame_ms=%llu stalls=%llu",
                            (unsigned long long)(dt / 1000000ull), (unsigned long long)perf.frames,
                            (unsigned long long)fps, (unsigned long long)(avg / 1000000ull),
                            (unsigned long long)(worst / 1000000ull), (unsigned long long)perf.stalls);
    perf.window_ns = now;
    perf.frames = perf.gap_sum_ns = perf.gap_max_ns = perf.stalls = 0;
}

/* A game presenting with Vulkan scans out through the GPU driver's own video
 * output (patch 0460), which the title must close first. The main thread
 * owns the title's, so the driver's request waits for it to be closed. */
static int display_request, display_closed;
enum { PW_WINE64_QUIESCE_MS = 500 };

/* Wine's dlsym, for the exports of the modules it loaded (libvulkan.prx). */
static void *(*wine_dlsym_fn)(void *, const char *);

/* The console's on-screen keyboard (native/pw_osk_ps5.h): a dialog still up
 * when the title leaves the game is ended with it. */
static PwOskPs5 osk_ps5;

/* Once the display is Vulkan's, the game's last flips are still on their
 * way when Wine exits: RADV's own flip thread submits them after the game's
 * threads are gone. A process replaced with such a flip queued stayed at
 * the system's "Closing" screen (Project Eagle, 2026-10-12). libvulkan.prx
 * drains them (pw_videoout_quiesce); an older driver has no such export. */
static void display_quiesce(const char *reason)
{
    int (*quiesce)(unsigned, unsigned *, int *);
    unsigned waited = 0;
    int pending = 0, status;

    pw_osk_ps5_close(&osk_ps5);
    if (!__atomic_load_n(&display_closed, __ATOMIC_ACQUIRE) || !wine_dlsym_fn) return;
    quiesce = (int (*)(unsigned, unsigned *, int *))(uintptr_t)wine_dlsym_fn(NULL, "pw_videoout_quiesce");
    if (!quiesce) {
        PS5LOG_LOG("PW_WINE64 display quiesce reason=%s status=unavailable", reason);
        return;
    }
    status = quiesce(PW_WINE64_QUIESCE_MS, &waited, &pending);
    PS5LOG_LOG("PW_WINE64 display quiesce reason=%s status=%d waited_ms=%u pending=%d", reason, status,
               waited, pending);
}

static int wine_release_display(void *context)
{
    (void)context;
    __atomic_store_n(&display_request, 1, __ATOMIC_RELEASE);
    for (int waited = 0; waited < 5000; waited++) {
        if (__atomic_load_n(&display_closed, __ATOMIC_ACQUIRE)) return 0;
        usleep(1000);
    }
    return -1;
}

/* ---- sound -------------------------------------------------------------- */

/* Wine's audio driver (wine/wineps5) mixes every stream a game plays into
 * one grain at a time and hands it to this sink, which plays it on the
 * console's main port. sceAudioOutOutput returns once the port has taken
 * the grain, so the port clocks the driver. */
_Static_assert(PW_WINE_AUDIO_GRAIN == PW_AUDIO_PS5_GRAIN && PW_WINE_AUDIO_RATE == PW_AUDIO_PS5_RATE,
               "Wine's audio grain is the port's");
static PwAudioPs5Ops audio_ops;
static int audio_port = -1;
/* Grains played, and those with any sound in them. */
static volatile unsigned long audio_grains, audio_audible;

static int wine_audio(void *context, const int16_t *frames)
{
    int rc;
    (void)context;
    audio_grains++;
    for (size_t i = 0; i < 2u * PW_WINE_AUDIO_GRAIN; i++)
        if (frames[i]) { audio_audible++; break; }
    rc = audio_ops.output(audio_port, frames) < 0 ? -1 : 0;
    /* reh28: pace grains to wall time. sceAudioOutOutput returns as soon as
     * the port queue takes the grain; when the game stops consuming audio
     * (reinit at a checkpoint) it returns instantly and the driver's mixer
     * signals the WASAPI event at full speed, spinning the client audio
     * thread at 100% (the ~2 min freeze). The port is supposed to be the
     * clock; enforce the grain period here with a monotonic busy-wait that
     * does not depend on NtDelayExecution (whose timed waits degrade to
     * immediate returns on this platform). Single caller thread (mixer). */
    {
        static unsigned long long next_ns;
        struct timespec ts;
        unsigned long long now_ns, target_ns;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        now_ns = (unsigned long long)ts.tv_sec * 1000000000ULL + (unsigned long long)ts.tv_nsec;
        target_ns = (unsigned long long)PW_WINE_AUDIO_GRAIN * 1000000000ULL / (unsigned long long)PW_WINE_AUDIO_RATE;
        if (!next_ns || now_ns > next_ns + 100000000ULL) next_ns = now_ns;
        next_ns += target_ns;
        while (now_ns < next_ns)
        {
            /* reh33: yield the core while pacing (host usleep actually sleeps;
             * the reh28 pause-spin burned a full core and could hitch render
             * on the 6 title cores). */
            if (next_ns - now_ns > 2000000ULL) usleep(1000);
            else __asm__ volatile("pause" ::: "memory");
            clock_gettime(CLOCK_MONOTONIC, &ts);
            now_ns = (unsigned long long)ts.tv_sec * 1000000000ULL + (unsigned long long)ts.tv_nsec;
        }
    }
    return rc;
}

/* Scale a frame onto the whole screen as the profile asks (fit keeps the
 * aspect ratio: 800x600 becomes 1440x1080), straight into the scanout, and
 * flip it. */
/*
 * Once a game's Vulkan swapchain owns the video output, its GDI frames (a
 * DirectShow movie drawn outside Direct3D) are shown through RADV's VideoOut
 * WSI while no swapchain presents: libvulkan.prx's pw_videoout_idle and
 * pw_videoout_show_tiled, found with Wine's dlsym among the modules it has
 * loaded (a NULL handle), which never loads a second driver. The frame is
 * drawn as the title's own presenter draws it.
 */
typedef struct VulkanFrames {
    int resolved;
    int (*idle)(void);
    int (*show_tiled)(const void *, uint64_t, uint32_t, uint32_t);
    uint32_t *tiled;
    uint64_t shown, busy, failed;
} VulkanFrames;

static void vulkan_frames_resolve(VulkanFrames *vf, const PwPrxDescriptor *ntdll)
{
    void *(*wine_dlsym)(void *, const char *) = (void *(*)(void *, const char *))
        (uintptr_t)pw_prx_lookup(ntdll, "dlsym");

    vf->resolved = 1;
    if (wine_dlsym) {
        vf->idle = (int (*)(void))(uintptr_t)wine_dlsym(NULL, "pw_videoout_idle");
        vf->show_tiled = (int (*)(const void *, uint64_t, uint32_t, uint32_t))
            (uintptr_t)wine_dlsym(NULL, "pw_videoout_show_tiled");
    }
    if (vf->idle && vf->show_tiled) {
        void *tiled = mmap(NULL, PW_VIDEOOUT_PS5_FRAME_BYTES, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANON, -1, 0);
        vf->tiled = tiled == MAP_FAILED ? NULL : tiled;
    }
    PS5LOG_LOG("PW_WINE64 vulkan frames idle=%d show=%d buffer=%d", vf->idle != NULL,
               vf->show_tiled != NULL, vf->tiled != NULL);
}

/*
 * While a game loads, Wine and the game show nothing for seconds: the
 * title shows a spinner (src/pw_spinner.h) until the game's first frame
 * with content, or until it has presented with Vulkan for a second on end.
 * One present is not enough: a Direct3D game presents once when it creates
 * its device, then loads for seconds (Warcraft III: 25 s, measured). Blank
 * frames until then are not shown. Half a second passes first, so a game
 * that is quick to show something never flashes it.
 */
enum { PW_WINE64_SPINNER_DELAY_MS = 500, PW_WINE64_SPINNER_STEP_MS = 83,
       PW_WINE64_PRESENTING_MS = 1000 };
static int no_spinner;   /* /data/prospero-win/alice-no-spinner disables it */
typedef struct Loading {
    int content;               /* the game has shown something */
    uint32_t *pixels;          /* PW_SPINNER_WIDTH x PW_SPINNER_HEIGHT */
    uint32_t step;
    uint64_t next_ns;
    uint64_t presenting_since;  /* the Vulkan driver busy without a pause, or 0 */
} Loading;

static volatile int alice_guest_ready;

/* The game has shown something: no more spinner. */
static void loading_done(Loading *loading, const char *by)
{
    if (loading->content) return;
    loading->content = 1;
    if (!strcmp(by, "frame") || !strcmp(by, "vulkan")) alice_guest_ready = 1;
    PS5LOG_LOG("PW_WINE64 loading done by=%s spinner_steps=%u", by, loading->step);
}

/* reh6: hash-loop guards for inner+bed0+c000 finds. Budget stubs in a
 * reserved guest-VA page (separate counter shards per site): on budget
 * exhaustion the walk exits not-found. Patched only after the
 * first real frame + 20 s, original bytes verified, counters prefilled so a
 * find already in flight cannot false-exit. Entry @0x4e98e9, back-edge
 * @0x4e9930, loop head @0x4e98f1, not-found @0x4e9935. */
static uint8_t *alice_hp_p;
static void alice_hp8(uint8_t v) { *alice_hp_p++ = v; }
static void alice_hp32(uint32_t v) { memcpy(alice_hp_p, &v, 4); alice_hp_p += 4; }
static void alice_hp_bytes(const uint8_t *b, size_t n) { memcpy(alice_hp_p, b, n); alice_hp_p += n; }
static void alice_hp_rel32(uintptr_t target)
{
    int32_t r = (int32_t)(target - ((uintptr_t)alice_hp_p + 4));
    alice_hp32((uint32_t)r);
}

static void alice_build_site_stubs(uint8_t *entry_stub, uint8_t *back_stub,
                                   uintptr_t counters_va, uintptr_t resume_va,
                                   uintptr_t loophead_va, uintptr_t notfound_va)
{
    /* entry stub: mov edi,[edx+ecx*4]; shard = fs:[0x20]&0x3fc;
     * [shard+4] = ecx (bucket); [shard] = max([ebx+4],1) (budget);
     * cmp edi,-1; jmp resume (JZ not-found follows there). */
    alice_hp_p = entry_stub;
    alice_hp_bytes((const uint8_t *)"\x8b\x3c\x8a", 3);              /* mov edi,[edx+ecx*4] */
    alice_hp_bytes((const uint8_t *)"\x64\xa1\x24\x00\x00\x00", 6);  /* mov eax,fs:[0x24] (TEB32 UniqueThread) */
    alice_hp_bytes((const uint8_t *)"\x25\xfc\x03\x00\x00", 5);      /* and eax,0x3fc */
    alice_hp8(0x05); alice_hp32((uint32_t)counters_va);              /* add eax,counters */
    alice_hp_bytes((const uint8_t *)"\x89\x48\x04", 3);              /* mov [eax+4],ecx */
    alice_hp_bytes((const uint8_t *)"\x8b\x4b\x04", 3);              /* mov ecx,[ebx+4] */
    alice_hp_bytes((const uint8_t *)"\x85\xc9\x75\x01\x41\x89\x08", 7); /* test/jnz/inc/mov [eax],ecx */
    alice_hp_bytes((const uint8_t *)"\x83\xff\xff", 3);              /* cmp edi,-1 */
    alice_hp8(0xe9); alice_hp_rel32(resume_va);                     /* jmp resume */
    /* back-edge stub: dec budget; exhausted -> not-found; else
     * cmp edi,-1 / jne loop head / jmp not-found. */
    alice_hp_p = back_stub;
    alice_hp_bytes((const uint8_t *)"\x64\xa1\x24\x00\x00\x00", 6);
    alice_hp_bytes((const uint8_t *)"\x25\xfc\x03\x00\x00", 5);
    alice_hp8(0x05); alice_hp32((uint32_t)counters_va);
    alice_hp_bytes((const uint8_t *)"\xff\x08", 2);                  /* dec dword [eax] */
    alice_hp_bytes((const uint8_t *)"\x79\x05", 2);                  /* jns check */
    alice_hp8(0xe9); alice_hp_rel32(notfound_va);                   /* exhausted -> not-found */
    alice_hp_bytes((const uint8_t *)"\x83\xff\xff", 3);              /* check: cmp edi,-1 */
    alice_hp8(0x0f); alice_hp8(0x85); alice_hp_rel32(loophead_va);   /* jne loop head */
    alice_hp8(0xe9); alice_hp_rel32(notfound_va);                   /* jmp not-found */
}


typedef struct {
    const char *name;
    uintptr_t entry, back;
    uintptr_t resume, loophead, notfound;
    uint8_t *entry_stub, *back_stub;
    uint32_t *counters;
    int done, mismatches;
} AliceHashSite;

static const uint8_t alice_want_entry[8] = { 0x8b, 0x3c, 0x8a, 0x83, 0xff, 0xff, 0x74, 0x44 };
static const uint8_t alice_want_back[5] = { 0x83, 0xff, 0xff, 0x75, 0xbc };

static void *alice_hashpatch_inner_thread(void *arg)
{
    (void)arg;
    uint8_t *page = mmap((void *)(uintptr_t)0x16000000, 0x4000,
                         PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANON, -1, 0);
    if (page == MAP_FAILED) {
#ifdef MAP_32BIT
        page = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE | PROT_EXEC,
                    MAP_PRIVATE | MAP_ANON | MAP_32BIT, -1, 0);
#endif
    }
    if (page == MAP_FAILED || (uintptr_t)page >= 0x80000000) {
        PS5LOG_LOG("hashpatch: stub page failed=%p", (void *)page);
        return NULL;
    }
    AliceHashSite sites[3] = {
        { "inner", 0x4e98e9, 0x4e9930, 0x4e98ef, 0x4e98f1, 0x4e9935,
          page + 0x000, page + 0x040, (uint32_t *)(page + 0x1000), 0, 0 },
        { "bed0", 0x47bf19, 0x47bf60, 0x47bf1f, 0x47bf21, 0x47bf65,
          page + 0x100, page + 0x140, (uint32_t *)(page + 0x1800), 0, 0 },
        { "c000", 0x47c049, 0x47c090, 0x47c04f, 0x47c051, 0x47c095,
          page + 0x200, page + 0x240, (uint32_t *)(page + 0x2000), 0, 0 },
    };
    for (int s = 0; s < 3; s++) {
        alice_build_site_stubs(sites[s].entry_stub, sites[s].back_stub,
                               (uintptr_t)sites[s].counters, sites[s].resume,
                               sites[s].loophead, sites[s].notfound);
        for (int i = 0; i < 256; i++) {
            sites[s].counters[i * 2] = 0x100000;
            sites[s].counters[i * 2 + 1] = 0;
        }
    }
    PS5LOG_LOG("hashpatch: stub page=%p (inner@%p bed0@%p c000@%p) counters prefilled 0x100000",
               (void *)page, (void *)sites[0].entry_stub, (void *)sites[1].entry_stub,
               (void *)sites[2].entry_stub);
    while (!alice_guest_ready) usleep(200000);
    for (int i = 0; i < 20; i++) usleep(1000000);
    for (int poll = 0; poll < 6000; poll++) {
        int alldone = 1;
        for (int s = 0; s < 3; s++) {
            AliceHashSite *site = &sites[s];
            if (site->done) continue;
            alldone = 0;
            PwVirtualQueryInfo qi;
            memset(&qi, 0, sizeof(qi));
            if (sceKernelVirtualQuery((const void *)site->entry, 1, &qi, sizeof(qi)) ||
                site->entry < qi.start || site->entry >= qi.end || !(qi.protection & 1))
                continue;
            const uint8_t *pe = (const uint8_t *)site->entry;
            const uint8_t *pb = (const uint8_t *)site->back;
            if (memcmp(pe, alice_want_entry, 8) == 0 && memcmp(pb, alice_want_back, 5) == 0) {
                const uintptr_t pg_e = site->entry & ~(uintptr_t)0x3fff;
                const uintptr_t pg_b = site->back & ~(uintptr_t)0x3fff;
                if (mprotect((void *)pg_e, 0x4000, PROT_READ | PROT_WRITE | PROT_EXEC) != 0 ||
                    (pg_b != pg_e && mprotect((void *)pg_b, 0x4000, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)) {
                    PS5LOG_LOG("hashpatch-%s: mprotect RWX failed errno=%d", site->name, errno);
                    site->done = 1;
                    continue;
                }
                uint8_t *we = (uint8_t *)site->entry, *wb = (uint8_t *)site->back;
                int32_t r1 = (int32_t)((uintptr_t)site->entry_stub - (site->entry + 5));
                int32_t r2 = (int32_t)((uintptr_t)site->back_stub - (site->back + 5));
                we[0] = 0xe9; memcpy(we + 1, &r1, 4); we[5] = 0x90;
                wb[0] = 0xe9; memcpy(wb + 1, &r2, 4);
                __builtin___clear_cache((char *)site->entry, (char *)site->entry + 6);
                __builtin___clear_cache((char *)site->back, (char *)site->back + 5);
                if (mprotect((void *)pg_e, 0x4000, PROT_READ | PROT_EXEC) != 0 ||
                    (pg_b != pg_e && mprotect((void *)pg_b, 0x4000, PROT_READ | PROT_EXEC) != 0))
                    PS5LOG_LOG("hashpatch-%s: restore RX failed errno=%d", site->name, errno);
                PS5LOG_LOG("hashpatch-%s: patched entry@0x%lx back@0x%lx bytes_e=%02x%02x%02x%02x%02x%02x bytes_b=%02x%02x%02x%02x%02x",
                           site->name, (unsigned long)site->entry, (unsigned long)site->back,
                           we[0], we[1], we[2], we[3], we[4], we[5], wb[0], wb[1], wb[2], wb[3], wb[4]);
                site->done = 1;
            } else if (s == 2 && pe[0] == 0xe9) {
                PS5LOG_LOG("hashpatch-c000: already patched (MP active?) bytes=%02x%02x%02x%02x%02x%02x - skipped",
                           pe[0], pe[1], pe[2], pe[3], pe[4], pe[5]);
                site->done = 1;
            } else if (++site->mismatches >= 200) {
                PS5LOG_LOG("hashpatch-%s: site bytes mismatch e=%02x%02x%02x%02x b=%02x%02x%02x - skipped",
                           site->name, pe[0], pe[1], pe[2], pe[3], pb[0], pb[1], pb[2]);
                site->done = 1;
            }
        }
        if (alldone) break;
        usleep(100000);
    }
    PS5LOG_LOG("hashpatch: done inner=%d bed0=%d c000=%d",
               sites[0].done, sites[1].done, sites[2].done);
    return NULL;
}


static void start_alice_hashpatch_inner(void)
{
    pthread_t thread;
    pthread_attr_t attributes;
    /* reh19: under the translator the stub page faults at load (wowprospero
     * fault pc=0x16000000) and the patcher mprotects game pages the
     * translator has already cached. Marker file turns the patcher off. */
    if (access("/data/prospero-win/alice-no-hashpatch", 0) == 0) {
        PS5LOG_LOG("hashpatch: disabled by marker alice-no-hashpatch");
        return;
    }
    if (pthread_attr_init(&attributes) != 0) return;
    (void)pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    (void)pthread_create(&thread, &attributes, alice_hashpatch_inner_thread, NULL);
    pthread_attr_destroy(&attributes);
}

/* The spinner's next image, or NULL when none is due. */
/* The panel's 0..99 estimate: Wine is up near 6 s, DXVK is up near 12 s,
 * the engine presents near 65 s. Kept below 100 until real content shows. */
static unsigned loading_percent(uint64_t elapsed_ns)
{
    unsigned long long s = elapsed_ns / 1000000000ull;
    unsigned p;
    if (s < 6) p = (unsigned)(s * 3);
    else if (s < 12) p = 15 + (unsigned)((s - 6) * 3);
    else if (s < 60) p = 33 + (unsigned)((s - 12) * 62 / 48);
    else if (s < 64) p = 95 + (unsigned)(s - 60);
    else p = 99;
    return p < 99 ? p : 99;
}

static const PwPresentFrame *loading_frame(Loading *loading, uint64_t now, uint64_t started,
                                           PwPresentFrame *frame)
{
    static uint8_t *full;
    static size_t full_bytes;
    if (loading->content || now - started < PW_WINE64_SPINNER_DELAY_MS * 1000000ull ||
        now < loading->next_ns)
        return NULL;
    if (no_spinner) {
        const size_t bytes = (size_t)PW_LAUNCHER_RENDER_WIDTH * PW_LAUNCHER_RENDER_HEIGHT * 4u;
        if (!full) full = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (!full || full == MAP_FAILED) { full = NULL; loading_done(loading, "no-memory"); return NULL; }
        full_bytes = bytes;
        char info[512];
        snprintf(info, sizeof(info), "Elapsed: %llu s\n%d/100",
                 (unsigned long long)((now - started) / 1000000000ull),
                 (int)loading_percent(now - started));
        const PwPresentTarget target = { full, PW_LAUNCHER_RENDER_WIDTH, PW_LAUNCHER_RENDER_HEIGHT,
                                         PW_LAUNCHER_RENDER_WIDTH * 4u, full_bytes };
        if (pw_alice_loading_render(&target, info, (int)loading_percent(now - started)) == PW_OK) {
            loading->next_ns = now + 250000000ull;   /* 4 updates a second */
            *frame = (PwPresentFrame){ full, target.width, target.height, target.stride,
                                       PW_PRESENT_BGRX8 };
            return frame;
        }
        loading_done(loading, "render-failed");
        return NULL;
    }
    if (!loading->pixels) {
        void *pixels = mmap(NULL, (size_t)PW_SPINNER_WIDTH * PW_SPINNER_HEIGHT * 4,
                            PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (pixels == MAP_FAILED) {
            loading_done(loading, "no-memory");
            return NULL;
        }
        loading->pixels = pixels;
    }
    pw_spinner_draw(loading->pixels, PW_SPINNER_WIDTH, PW_SPINNER_HEIGHT, PW_SPINNER_WIDTH,
                    loading->step++);
    loading->next_ns = now + PW_WINE64_SPINNER_STEP_MS * 1000000ull;
    *frame = (PwPresentFrame){ (const uint8_t *)loading->pixels, PW_SPINNER_WIDTH, PW_SPINNER_HEIGHT,
                               PW_SPINNER_WIDTH * 4, PW_PRESENT_BGRX8 };
    return frame;
}

/* Whether a frame the game drew is shown: always once it has shown content. */
static int loading_admits(Loading *loading, const PwPresentView *view)
{
    if (!loading->content &&
        !pw_spinner_frame_blank(view->pixels, view->width, view->height, view->stride))
        loading_done(loading, "frame");
    return loading->content;
}

/* Draws frame for the Vulkan driver and shows it: 1 when shown. */
static int vulkan_frames_flip(VulkanFrames *vf, const PwPresentFrame *frame, int scaling)
{
    if (pw_videoout_ps5_draw_scaled(frame, scaling, 0x000000u, vf->tiled) != PW_OK) {
        vf->failed++;
        return 0;
    }
    int status = vf->show_tiled(vf->tiled, PW_VIDEOOUT_PS5_FRAME_BYTES, PW_VIDEOOUT_PS5_WIDTH,
                                PW_VIDEOOUT_PS5_HEIGHT);
    if (status == 0) vf->shown++;
    else if (status == 1) vf->busy++;
    else if (!vf->failed++) PS5LOG_LOG("PW_WINE64 vulkan frames show failed=%d", status);
    return status == 0;
}

/* 1 when the newest GDI frame, or the spinner while the game loads, was
 * shown through the Vulkan driver. A game presenting has shown content. */
static int vulkan_frames_show(VulkanFrames *vf, uint64_t *sequence, int scaling, Loading *loading,
                              uint64_t now, uint64_t started)
{
    PwPresentView view;
    PwPresentFrame spinner;
    const PwPresentFrame *next;

    if (!vf->tiled) return 0;
    if (!vf->idle()) {
        if (!loading->presenting_since) loading->presenting_since = now;
        else if (now - loading->presenting_since >= PW_WINE64_PRESENTING_MS * 1000000ull)
            loading_done(loading, "vulkan");
        return 0;
    }
    loading->presenting_since = 0;
    if (pw_wine_frame_box_take(&frames, sequence, frame_shown, PW_WINE64_MAX_FRAME, &view) == 1 &&
        loading_admits(loading, &view)) {
        const PwPresentFrame frame = { view.pixels, view.width, view.height, view.stride,
                                       PW_PRESENT_BGRX8 };
        return vulkan_frames_flip(vf, &frame, scaling);
    }
    if ((next = loading_frame(loading, now, started, &spinner)))
        return vulkan_frames_flip(vf, next, PW_PRESENT_SCALE_FIT);
    return 0;
}

static int show_scaled(PwVideoOutPs5 *video, const PwPresentView *view, int scaling)
{
    const PwPresentFrame frame = { view->pixels, view->width, view->height, view->stride,
                                   PW_PRESENT_BGRX8 };

    return pw_videoout_ps5_present_scaled(video, &frame, scaling, 0x000000u);
}

/* ---- fd 1 and fd 2 -> ps5log ------------------------------------------- */

/* The in-process wineserver writes its errors with fprintf(stderr), and a
 * console program's output reaches Wine's standard output handle, fd 1,
 * neither of which a title shows: each becomes one end of a socket pair
 * (pipe() is not available and dup2 onto fd 2 is refused, measured) whose
 * lines a thread forwards as "WINESERVER ..." and "STDOUT ..." records. */
typedef struct PwFdForward { int reader; const char *tag; } PwFdForward;

static void *forward_fd(void *arg)
{
    const PwFdForward *forward = arg;
    char buffer[1024];
    size_t used = 0;

    for (;;) {
        ssize_t got = read(forward->reader, buffer + used, sizeof(buffer) - 1 - used);
        if (got <= 0) break;
        used += (size_t)got;
        for (;;) {
            char *newline = memchr(buffer, '\n', used);
            if (!newline && used < sizeof(buffer) - 1) break;
            size_t line = newline ? (size_t)(newline - buffer) : used;
            buffer[line] = 0;
            if (line && buffer[line - 1] == '\r') buffer[line - 1] = 0;
            PS5LOG_LOG("%s %s", forward->tag, buffer);
            line += newline ? 1u : 0u;
            memmove(buffer, buffer + line, used - line);
            used -= line;
        }
    }
    return NULL;
}

/* Close fd first: descriptors are allocated lowest first, so one end of the
 * new pair takes its number. Both ends of a socket pair are alike, so that
 * end is the writer and the other the reader, with no dup2. */
static int capture_fd(int fd, PwFdForward *forward)
{
    int pair[2];
    pthread_t thread;

    close(fd);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return -1;
    if (pair[0] == fd || pair[1] == fd) {
        forward->reader = pair[0] == fd ? pair[1] : pair[0];
    } else {
        /* lower numbers were free too: move the writer onto fd */
        forward->reader = pair[0];
        if (dup2(pair[1], fd) != fd) return -3;
    }
    return pthread_create(&thread, NULL, forward_fd, forward) ? -4 : 0;
}

/* ---- one game per process -------------------------------------------- */

static PwWineLaunch launch;

/* End a single-program title for the console's home. A process that ends
 * by itself, by exit() or _exit(0) alike, is reported by the console as
 * "Something went wrong with this game or app"; one the system closes is
 * not. So the title asks the system to close it, as the PS button's Close
 * does (sceSystemServiceKillApp, as homebrew_ps5-optional-shsrv's
 * bigapp-control closes a title), after its last flips are drained; if the
 * system refuses, or has not closed it in PW_WINE64_LEAVE_WAIT_S, it ends
 * itself. Does not return. */
static void leave_to_home(const char *reason)
{
    OrbisAppInfo own;
    int32_t app_id, info_rc, rc = -1;

    display_quiesce(reason);
    memset(&own, 0, sizeof(own));
    info_rc = sceKernelGetAppInfo(getpid(), &own);
    app_id = sceSystemServiceGetAppIdOfBigApp();
    PS5LOG_LOG("PW_WINE64 leave close own_rc=0x%x own_app=0x%x big_app=0x%x",
               (unsigned)info_rc, (unsigned)own.AppId, (unsigned)app_id);
    pw_diagnostics_close(reason);
    if (info_rc == 0 && app_id > 0 && own.AppId == app_id &&
        (rc = sceSystemServiceKillApp((uint32_t)app_id, -1, 0, 0)) == 0)
        for (unsigned i = 0; i < PW_WINE64_LEAVE_WAIT_S * 10u; i++) usleep(100000);
    pw_diagnostics_resume();
    PS5LOG_LOG("PW_WINE64 leave close rc=0x%08x: ending the process", (unsigned)rc);
    pw_diagnostics_close(reason);
    _exit(0);
}

/* Replace this process with the title again: app's game, or the launcher
 * when app is NULL. /app0 is not visible once /data is granted, so the
 * sandbox's view of the same eboot is tried next. Returns only on failure.
 * A single-program title has no launcher to go to: it closes itself for the
 * console's home instead (leave_to_home). */
static void restart_title(const PwWineApp *app, uint32_t cycle, const char *reason)
{
    static const char *const eboots[] = { "/app0/eboot.bin", PW_SANDBOX_APP0 "/eboot.bin" };
    static char storage[2 * PW_WINE_LAUNCH_PATH_MAX + 64];
    char *next[PW_WINE_LAUNCH_ARGS];

    if (!app && single_program()) {
        PS5LOG_LOG("PW_WINE64 leave to=home cycle=%u reason=%s", (unsigned)cycle, reason);
        leave_to_home(reason);
    }

    if (!pw_wine_launch_argv(app, cycle, storage, sizeof(storage), next, PW_WINE_LAUNCH_ARGS)) {
        PS5LOG_LOG("PW_WINE64 restart refused: arguments do not fit");
        return;
    }
    display_quiesce(reason);
    for (size_t i = 0; i < sizeof(eboots) / sizeof(eboots[0]); i++) {
        PS5LOG_LOG("PW_WINE64 restart to=%s cycle=%u reason=%s eboot=%s", app ? app->id : "launcher",
                   (unsigned)cycle, reason, eboots[i]);
        pw_diagnostics_close(reason);
        int rc = sceSystemServiceLoadExec(eboots[i], next);
        pw_diagnostics_resume();
        PS5LOG_LOG("PW_WINE64 restart failed rc=0x%08x", (unsigned)rc);
    }
}

/* Wine ends the process with exit() when its last program ends: go back to
 * the launcher. */
static void on_exit_report(void)
{
    PS5LOG_LOG("PW_WINE64 exit sink_calls=%lu", sink_calls);
    restart_title(NULL, launch.cycle + 1u, "wine-exit");
    pw_diagnostics_close("wine64-exit");
}

/* A game that cannot be set up must go back to the launcher, never strand the
 * console: on PS4 main() returns into the relocated app PRX's entry, which
 * parks forever (src/reloc-wine-app/app_entry.c), so a plain `return 1` is a
 * permanent black screen (Half-Life without Mesa Zink, 2026-11-05). Log why
 * and restart into the launcher; returns 1 only if that restart failed. */
static int game_setup_failed(const char *reason)
{
    PS5LOG_LOG("PW_WINE64 game setup failed reason=%s", reason);
    restart_title(NULL, launch.cycle + 1u, reason);
    return 1;
}

/* ---- library ------------------------------------------------------------ */

/* Complete the one-shot helper exchange before loading profiles or starting
 * Wine. A failed or incomplete request closes this process to Home. */
static int open_library(void)
{
    PwDataMountResult mount;
    int status;

    status = pw_data_mount_request(&mount);
    if (status == 0) library_root = PW_WINE64_ROOT_DATA;
    if (status == 0) {
        /* The seed import below is the first thing that can leave the prefix
         * half-built; open the deep log now, after the grant, so its records
         * survive a crash before main() reaches its own log open. */
        (void)pw_diagnostics_deep_open(library_root, PW_BUILD_ID,
                                       launch.app ? launch.app->id : "launcher", launch.cycle);
        pw_diagnostics_deep_log("PW_WINE64 deep log opened after data grant root=%s", library_root);
    }
#ifdef __PS4__
    /* ⚠ THE LOG SWITCH FOR PACKAGES WITHOUT /app0/dev.conf. ps5log reads its
     * destination at the top of main(), before this grant, when only the
     * package's own dev.conf is readable. A release package ships none, so it
     * logs nowhere -- unless a dev.conf has been put on the console: copy one
     * to /data/prospero-win/dev.conf to turn the app log on, delete it to turn
     * it off. Only the lines before this point are missed (2026-11-06). */
    if (status == 0 && !ps5log_enabled()) {
        static const char *const late_paths[] = {
            "/data/prospero-win/dev.conf",
            "/data/homebrew/dev.conf",
        };
        ps5log_config late_config;
        const char *used = NULL;

        ps5log_config_defaults(&late_config);
        if (ps5log_load_config(late_paths, sizeof(late_paths) / sizeof(late_paths[0]),
                               &late_config, &used) == 0 &&
            ps5log_init(&late_config, PW_TITLE_ID, PW_APP_NAME, now_ns()) == 0)
            PS5LOG_LOG("PW_WINE64 log enabled by %s after the /data grant", used ? used : "?");
    }
#endif
    PS5LOG_LOG("PW_WINE64 data_mount data_before=%d elevated_before=%d helper_completed=%d "
               "helper_errno=%d data_after=%d elevated_after=%d waited_ms=%d settled_ms=%d root=%s",
               mount.data_before, mount.elevated_before, mount.helper_completed,
               mount.helper_errno, mount.data_after, mount.elevated_after, mount.waited_ms,
               mount.settled_ms, status == 0 ? library_root : "unavailable");
    if (status != 0) return -1;
    {   /* Task 245: import the package's hash-pinned Blur seed into the library
         * root before profiles are read (native245_seed.h). Every outcome is
         * logged; none stops the launcher, and a refusal leaves /data untouched. */
        N245Result seed;
        uint64_t seed_started = now_ns();
        N245Status seed_status = n245_seed_import(runtime_roots, sizeof(runtime_roots) / sizeof(runtime_roots[0]),
                                                  library_root, n245_seed_pinned_end(), &seed);
        PS5LOG_LOG("PW_WINE64 seed245 status=%s files=%u copied=%u kept=%u bytes=%llu ms=%llu "
                   "seed_root=%s detail=%s", n245_status_name(seed_status), seed.files_total, seed.copied,
                   seed.kept, seed.bytes_copied, (unsigned long long)((now_ns() - seed_started) / 1000000u),
                   seed.seed_root[0] ? seed.seed_root : "-", seed.detail[0] ? seed.detail : "-");
    }
    status = pw_wine_library_load(&library, library_root);
    catalog_count = 0;
    for (uint32_t i = 0; i < library.count; i++) {
        const PwWineLibraryEntry *entry = &library.entries[i];
        if (entry->status != PW_OK) {
            PS5LOG_LOG("PW_WINE64 profile refused file=%s status=%s", entry->file,
                       pw_result_name(entry->status));
            continue;
        }
        const PwGameProfile *game = &entry->profile;
        if (game->display.width)
            snprintf(catalog_detail[catalog_count], sizeof(catalog_detail[0]), "%s  %s  %ux%u",
                     game->app.architecture == PW_APP_ARCH_PE64 ? "pe64" : "pe32",
                     game->app.graphics == PW_APP_GRAPHICS_DXVK ? "dxvk" :
                     game->app.graphics == PW_APP_GRAPHICS_ZINK ? "opengl" : "gdi",
                     (unsigned)game->display.width, (unsigned)game->display.height);
        else
            snprintf(catalog_detail[catalog_count], sizeof(catalog_detail[0]), "%s  %s",
                     game->app.architecture == PW_APP_ARCH_PE64 ? "pe64" : "pe32",
                     game->app.graphics == PW_APP_GRAPHICS_DXVK ? "dxvk" :
                     game->app.graphics == PW_APP_GRAPHICS_ZINK ? "opengl" : "gdi");
        catalog[catalog_count] = (PwWineApp){ game->app.id, game->app.name,
                                              catalog_detail[catalog_count], game->app.executable };
        catalog_count++;
    }
    PS5LOG_LOG("PW_WINE64 library status=%s listed_by=%d scan_errno=%d entries=%u games=%u "
                   "root=%s", pw_result_name(status), library.listed_by, library.scan_error,
               (unsigned)library.count, (unsigned)catalog_count, library_root);
    return 0;
}

/* The USB keyboard and mouse's log lines. */
static void hid_log(const char *line)
{
    PS5LOG_LOG("PW_WINE64 hid %s", line);
}

/* The console's on-screen keyboard's. */
static void osk_log(const char *line)
{
    PS5LOG_LOG("PW_WINE64 osk %s", line);
}

/* The process's CPU time, user and system, in milliseconds: a stall that
 * waits shows no growth, one that spins grows by a core a second. */
static unsigned long long cpu_ms(void)
{
    struct rusage usage;

    if (getrusage(RUSAGE_SELF, &usage)) return 0;
    return (unsigned long long)(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000u +
           (unsigned long long)(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1000u;
}

/* While Wine starts, put the process CPU time and the last startup step in
 * the deep log every 500 ms. A crash or a hang then leaves the last beat and
 * the step it names, even when the buffered session log loses its tail. */
static void *startup_heartbeat(void *unused)
{
    (void)unused;
    for (;;) {
        pw_diagnostics_deep_log("PW_WINE64 alive cpu_ms=%llu step=%s",
                                cpu_ms(), wine_startup_step[0] ? wine_startup_step : "-");
        usleep(500000);
    }
    return NULL;
}

static void start_startup_heartbeat(void)
{
    pthread_t thread;
    pthread_attr_t attributes;

    if (pthread_attr_init(&attributes) != 0) return;
    (void)pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    (void)pthread_create(&thread, &attributes, startup_heartbeat, NULL);
    pthread_attr_destroy(&attributes);
}

/* ---- launcher ----------------------------------------------------------- */

/* Shown until a game is chosen; Wine is not loaded. Does not return. */
static void run_launcher(void)
{
    PwRemoteControl remote;
    pw_rc_init(&remote, library_root, "launcher", "", now_ns());
    static PwVideoOutPs5 video;
    static PwPadPs5 pad;
    PwPadPs5Ops pad_ops;
    PwLauncherItem items[PW_WINE_LIBRARY_MAX];
    const size_t frame_bytes = (size_t)PW_LAUNCHER_RENDER_WIDTH * PW_LAUNCHER_RENDER_HEIGHT * 4u;
    uint8_t *frame = mmap(NULL, frame_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    PwLauncherScene scene = { items, 0, PW_LAUNCHER_RENDER_NONE,
        launch.refused ? "THAT GAME IS NOT IN THE LIBRARY" :
        !catalog_count ? "ADD PROFILES TO THE PROFILES FOLDER" :
        launch.cycle ? "WELCOME BACK" : "CHOOSE A GAME" };
    static PwHidPs5 hid;
    int video_status = pw_videoout_ps5_open(&video), pad_status = pw_pad_ps5_platform_ops(&pad_ops);
    int hid_status, dirty = 1, chosen = -1;

    if (pad_status == PW_OK)
        pad_status = pw_pad_ps5_open(&pad, &pad_ops, pad_open_map,
                                     sizeof(pad_open_map) / sizeof(pad_open_map[0]));
    /* A USB keyboard works the launcher too, the pad's user's or else the
     * foreground user's, as in a game. */
    {
        int32_t user = pad_status == PW_OK ? pad.user_id : -1;
        if (user < 0 && pw_pad_ps5_platform_ops(&pad_ops) == PW_OK) {
            (void)pad_ops.user_initialize(NULL);
            (void)pad_ops.foreground_user(&user);
        }
        hid_status = pw_hid_ps5_open(&hid, pw_hid_ps5_system_ops(hid_log), user);
    }
    /* The games, then the refused profiles, listed by file as not available. */
    for (size_t i = 0; i < catalog_count; i++)
        items[scene.count++] = (PwLauncherItem){ catalog[i].name, catalog[i].detail, 1 };
    for (uint32_t i = 0; i < library.count; i++)
        if (library.entries[i].status != PW_OK)
            items[scene.count++] = (PwLauncherItem){ library.entries[i].file, "profile refused", 0 };
    if (scene.count) scene.selected = 0;
    PS5LOG_LOG("PW_WINE64 launcher video=%s pad=%s hid=%s frame=%d apps=%u cycle=%u refused=%u script=%d",
               pw_result_name(video_status), pw_result_name(pad_status), pw_result_name(hid_status),
               frame != MAP_FAILED,
               (unsigned)catalog_count, (unsigned)launch.cycle, launch.refused, PW_WINE64_SCRIPT);
    char log_status[80], report_path[96];
    snprintf(report_path, sizeof(report_path), "GET LOGS OVER FTP: %s/LOGS", library_root);
    int report_help = 0;
    pw_diagnostics_status(log_status, sizeof(log_status));
    scene.status = log_status;
    for (uint64_t tick = 1; chosen < 0; tick++) {
        pw_diagnostics_tick(now_ns());
        int remote_action = pw_rc_poll(&remote, now_ns());
        if (remote_action == PW_RC_LAUNCH) {
            int found = -1;
            for (size_t i = 0; i < catalog_count; i++)
                if (!strcmp(catalog[i].id, remote.target)) { found = (int)i; break; }
            if (pw_rc_ack(&remote, found >= 0 ? "accepted" : "unknown_profile") && found >= 0) {
                chosen = found;
                PS5LOG_LOG("PW_CONTROL session=%s seq=%u launch=%s accepted=1", remote.session, remote.seq, remote.target);
                break;
            }
        } else if (remote_action == PW_RC_RELEASE) (void)pw_rc_ack(&remote, "accepted");
        if (tick % PW_WINE64_TICKS_PER_S == 0 && !report_help) {
            pw_diagnostics_status(log_status, sizeof(log_status)); dirty = 1;
        }
        uint32_t before = scene.selected;
        if (pad_status == PW_OK && pw_pad_ps5_read(&pad) == PW_OK) {
            static const struct { uint32_t button; PwLauncherAction action; } pad_actions[] = {
                { PAD_RIGHT, PW_LAUNCHER_ACTION_RIGHT }, { PAD_LEFT, PW_LAUNCHER_ACTION_LEFT },
                { PAD_DOWN, PW_LAUNCHER_ACTION_DOWN }, { PAD_UP, PW_LAUNCHER_ACTION_UP },
                { PAD_CROSS, PW_LAUNCHER_ACTION_CHOOSE },
            };
            if (pad.core.pressed_edges & PAD_OPTIONS) {
                report_help = !report_help;
                scene.status = report_help ? report_path : log_status;
                dirty = 1;
            }
            for (size_t i = 0; i < sizeof(pad_actions) / sizeof(pad_actions[0]); i++)
                if ((pad.core.pressed_edges & pad_actions[i].button) &&
                    pw_launcher_navigate(&scene, pad_actions[i].action, (uint32_t)catalog_count))
                    chosen = (int)scene.selected;
        }
        /* Key presses; a keyboard plugged in later is found every few seconds. */
        if (hid.ops.load_module) {
            PwHidPs5Poll poll;

            if (hid_status != PW_OK && tick % (5 * PW_WINE64_TICKS_PER_S) == 0)
                hid_status = pw_hid_ps5_retry(&hid);
            pw_hid_ps5_poll(&hid, &poll);
            for (size_t i = 0; i < poll.count && chosen < 0; i++)
                if (poll.events[i].kind == PW_HID_EVENT_KEY && poll.events[i].down &&
                    pw_launcher_navigate(&scene, pw_launcher_key_action(poll.events[i].code),
                                         (uint32_t)catalog_count))
                    chosen = (int)scene.selected;
        }
        dirty |= scene.selected != before;
        if (PW_WINE64_SCRIPT && tick == 3 * PW_WINE64_TICKS_PER_S) {
            if (launch.cycle >= PW_WINE64_SCRIPT_CYCLES) {
                PS5LOG_LOG("PW_WINE64 launcher script done cycles=%u", (unsigned)launch.cycle);
                pw_diagnostics_close("wine64-script-done");
                _exit(0);
            }
            /* One game per cycle, in the library's order. */
            if (catalog_count) chosen = (int)(launch.cycle % catalog_count);
        }
        if (dirty && video_status == PW_OK && frame != MAP_FAILED) {
            const PwPresentTarget target = { frame, PW_LAUNCHER_RENDER_WIDTH, PW_LAUNCHER_RENDER_HEIGHT,
                                             PW_LAUNCHER_RENDER_WIDTH * 4u, frame_bytes };
            const PwPresentView view = { frame, target.width, target.height, target.stride,
                                           (uint32_t)frame_bytes };
            int status = pw_launcher_render(&scene, &target);
            if (status == PW_OK) status = pw_videoout_ps5_present(&video, &view);
            if (status != PW_OK) PS5LOG_LOG("PW_WINE64 launcher present=%s", pw_result_name(status));
            dirty = 0;
        } else {
            usleep(PW_WINE64_TICK_US);
        }
    }
    PS5LOG_LOG("PW_WINE64 launcher chose=%s", catalog[chosen].id);
    if (pad_status == PW_OK) (void)pw_pad_ps5_close(&pad);
    if (video_status == PW_OK) (void)pw_videoout_ps5_close(&video);
    restart_title(&catalog[chosen], launch.cycle, "launcher");
    pw_diagnostics_close("wine64-launch-failed");
    _exit(1);
}

/* N276_FILECHECK_BEGIN */
/* Read a bounded DOS and PE32 header from an open regular file. The fixed
 * offset ceiling avoids unbounded seeks on damaged files. No game bytes are
 * modified and no full-file hashing occurs during startup. */
static int direct_read_exact(int fd, uint8_t *dst, size_t size)
{
    while (size) {
        ssize_t got = read(fd, dst, size);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return 0;
        dst += (size_t)got;
        size -= (size_t)got;
    }
    return 1;
}
static int direct_game_file_ok(const char *path)
{
    enum { DOS_SIZE = 64, PE_SIZE = 26, MAX_PE_OFFSET = 1024 * 1024 };
    uint8_t dos[DOS_SIZE], pe[PE_SIZE];
    struct stat st;
    uint32_t off;
    int ok = 0, fd;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return 0;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < DOS_SIZE + PE_SIZE ||
        !direct_read_exact(fd, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') goto done;
    off = (uint32_t)dos[60] | (uint32_t)dos[61] << 8 |
          (uint32_t)dos[62] << 16 | (uint32_t)dos[63] << 24;
    if (off < DOS_SIZE || off > MAX_PE_OFFSET || (uint64_t)off + PE_SIZE > (uint64_t)st.st_size ||
        lseek(fd, (off_t)off, SEEK_SET) != (off_t)off || !direct_read_exact(fd, pe, sizeof(pe))) goto done;
    /* PE signature, i386 machine, PE32 optional-header magic. */
    ok = pe[0] == 'P' && pe[1] == 'E' && pe[2] == 0 && pe[3] == 0 &&
         pe[4] == 0x4c && pe[5] == 0x01 && ((uint32_t)pe[20] | (uint32_t)pe[21] << 8) >= 2 && pe[24] == 0x0b && pe[25] == 0x01 &&
         (uint64_t)off + 24u + ((uint32_t)pe[20] | (uint32_t)pe[21] << 8) <= (uint64_t)st.st_size;
done:
    close(fd);
    return ok;
}
/* N276_FILECHECK_END */

/* The project's own files in the game folder, shipped in the package. Any Blur
 * version may be used, but these must match the package exactly. */
static const char *const direct_required[] = {
    "d3d9.dll", "d3d9_blur_dxvk.dll", "d3d9.c988.dll", "dxvk.conf"
};
static int direct_file_equal(const char *a, const char *b)
{
    static uint8_t left[65536], right[65536];
    struct stat sa, sb;
    int same = 0, fa = open(a, O_RDONLY), fb = open(b, O_RDONLY);
    if (fa >= 0 && fb >= 0 && fstat(fa, &sa) == 0 && fstat(fb, &sb) == 0 && sa.st_size == sb.st_size) {
        same = 1;
        for (off_t remain = sa.st_size; remain > 0 && same;) {
            size_t n = remain < (off_t)sizeof(left) ? (size_t)remain : sizeof(left);
            if (!direct_read_exact(fa, left, n) || !direct_read_exact(fb, right, n) || memcmp(left, right, n)) same = 0;
            remain -= (off_t)n;
        }
    }
    if (fa >= 0) close(fa);
    if (fb >= 0) close(fb);
    return same;
}
static int direct_file_copy(const char *src, const char *dst)
{
    static uint8_t chunk[65536];
    char temp[280];
    int ok = 0, in = open(src, O_RDONLY), out;
    snprintf(temp, sizeof(temp), "%s.install", dst);
    out = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (in >= 0 && out >= 0) {
        ssize_t got;
        ok = 1;
        while (ok && (got = read(in, chunk, sizeof(chunk))) > 0)
            for (ssize_t done = 0; ok && done < got;) {
                ssize_t put = write(out, chunk + done, (size_t)(got - done));
                if (put <= 0) ok = 0; else done += put;
            }
        if (got < 0) ok = 0;
    }
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    if (ok && rename(temp, dst) != 0) ok = 0;
    if (!ok) unlink(temp);
    return ok;
}
/* ---- shareable settings -------------------------------------------------
 * UE3 keeps its video/audio/input settings in the Config folder under My
 * Documents. Copy them into /data/prospero-win/alice-settings/Config so the
 * player's choices survive a prefix rebuild and can be shared with the
 * project; restore them before Wine starts. */
#define ALICE_SETTINGS_DIR "/data/prospero-win/alice-settings"
#define ALICE_GAME_ROOT "/data/Alice/Game/Alice2"
static void alice_settings_copy_dir(const char *src, const char *dst)
{
    DIR *dir = opendir(src);
    struct dirent *entry;
    if (!dir) return;
    while ((entry = readdir(dir)) != NULL) {
        char from[600], to[600];
        struct stat a, b;
        if (entry->d_name[0] == '.') continue;
        snprintf(from, sizeof(from), "%s/%s", src, entry->d_name);
        snprintf(to, sizeof(to), "%s/%s", dst, entry->d_name);
        if (stat(from, &a) || !S_ISREG(a.st_mode)) continue;
        if (stat(to, &b) || a.st_mtime > b.st_mtime || a.st_size != b.st_size)
            (void)direct_file_copy(from, to);
    }
    closedir(dir);
}
/* Copia incondicional de un archivo: el INI del motor queda con mtime
 * posterior al del store tras cada arranque, y la condicion
 * mtime/tamano de alice_settings_copy_dir dejaba el prefijo con los
 * valores del menu (sombras on) aunque el store llevara el tier. */
static void alice_copy_forced(const char *src_dir, const char *dst_dir, const char *name)
{
    char from[600], to[600];
    snprintf(from, sizeof(from), "%s/%s", src_dir, name);
    snprintf(to, sizeof(to), "%s/%s", dst_dir, name);
    (void)direct_file_copy(from, to);
}
/* UE3 rewrites AliceEngine.ini with its last resolution on exit. Force the
 * stable 1080p/no-movies values every start, after the shareable copy is
 * restored, so the first swapchain is created at 1920x1080. */
static size_t alice_replace_bytes(uint8_t *dst, const uint8_t *src, size_t n,
                                  const char *from, const char *to)
{
    const size_t fl = strlen(from), tl = strlen(to);
    size_t i = 0, o = 0;
    while (i < n) {
        if (i + fl <= n && !memcmp(src + i, from, fl)) {
            memcpy(dst + o, to, tl); o += tl; i += fl;
        } else { dst[o++] = src[i++]; }
    }
    return o;
}
/* Rewrite every occurrence of key=... as key=value, keeping CRLF. The old
 * byte-pattern replacement only caught the four sample counts we knew about;
 * the in-game AA menu can write any of them, so pin the key itself. */
static size_t alice_force_key(uint8_t *dst, const uint8_t *src, size_t n,
                              const char *key, const char *value)
{
    const size_t kl = strlen(key), vl = strlen(value);
    size_t i = 0, o = 0;
    while (i < n) {
        size_t start = i, len, body;
        while (i < n && src[i] != '\n') i++;
        if (i < n) i++;
        len = i - start;
        body = len;
        while (body && (src[start + body - 1] == '\n' || src[start + body - 1] == '\r')) body--;
        {
            size_t eq = kl;
            while (eq < body && (src[start + eq] == ' ' || src[start + eq] == '\t')) eq++;
            if (eq < body && src[start + eq] == '=' && !memcmp(src + start, key, kl)) {
                memcpy(dst + o, key, kl); o += kl;
                dst[o++] = '=';
                memcpy(dst + o, value, vl); o += vl;
                dst[o++] = '\r';
                dst[o++] = '\n';
                continue;
            }
        }
        {
            memcpy(dst + o, src + start, len); o += len;
        }
    }
    return o;
}

static void alice_force_video_ex(const char *dir, int force_res)
{
    char path[700];
    static uint8_t a[262144], b[262144];
    FILE *f;
    size_t n;
    snprintf(path, sizeof(path), "%s/AliceEngine.ini", dir);
    f = fopen(path, "rb");
    if (!f) return;
    n = fread(a, 1, sizeof(a), f);
    fclose(f);
    if (!n || n >= sizeof(a)) return;
    if (force_res) {
        /* perf24: 720p SOLO como valor inicial (primera siembra/restauracion).
         * Los guardados periodicos llaman con force_res=0: si el usuario
         * cambia la resolucion en el menu, se respeta. AA sigue OFF siempre. */
        n = alice_force_key(b, a, n, "ResX", "1280");
        n = alice_force_key(a, b, n, "ResY", "720");
    }
    /* cine1212: cutscenes ON (test build; was forced TRUE) */
    n = alice_force_key(b, a, n, "bForceNoMovies", "FALSE");
    /* MSAA is what makes the shrink render target go black at 1080p. */
    n = alice_force_key(a, b, n, "MaxMultisamples", "1");
    f = fopen(path, "wb");
    if (!f) return;
    (void)fwrite(a, 1, n, f);
    fclose(f);
}
static void alice_force_video(const char *dir) { alice_force_video_ex(dir, 0); }


/* The native D3D9 client has a binary patch that makes MSAA impossible, and
 * forceSwapchainMSAA = 0 pins the swapchain too. Rewrite the file at boot so
 * a user edit cannot bring either back. */
/* Receta ganadora (perf-threads6/native-run, medida): cliente JkPro
 * 08cab072 + dxvknative enc17 86e62a08, 6 hilos de compilacion,
 * maxFrameRate=60. Sin maxAvailableMemory (desalojo prematuro en
 * memoria unificada) y con forceSwapchainMSAA=0 (blindaje AA). */
static const char alice_dxvk_conf[] =
    "d3d9.maxFrameLatency = 1\r\n"
    "d3d9.presentInterval = 1\r\n"
    "d3d9.memoryTrackTest = True\r\n"
    "dxvk.numCompilerThreads = 4\r\n"
    "d3d9.forceSwapchainMSAA = 0\r\n";

/* The native client resolves the arm file from its log directory when
 * DXVK_LOG_PATH is set. JkPro writes "oneshot" into the game folder; on this
 * title the client looks in /data/prospero-win/logs instead. Arm both paths,
 * every boot, because the file is consumed once. */
static void alice_force_native_arm(void)
{
    static const char *paths[] = {
        "/data/prospero-win/logs/dxn_arm.txt",
        "/data/Alice/Game/Alice2/Binaries/Win32/dxn_arm.txt",
    };
    (void)mkdir("/data/prospero-win", 0777);
    (void)mkdir("/data/prospero-win/logs", 0777);
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *f = fopen(paths[i], "wb");
        if (!f) continue;
        (void)fwrite("oneshot", 1, 7, f);
        fclose(f);
    }
}

/* PC guides for Alice report large gains from these UE3 settings. UE3 rewrites
 * its config on exit, so pin them on every start like the video settings. */
static void alice_force_ue3_tweaks(const char *dir)
{
    /* reh34: reactivado (estaba off por el test de cinematicas cine1212). */
    static const char *names[] = { "AliceEngine.ini", "AliceGame.ini" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char path[700];
        static uint8_t a[262144], b[262144];
        FILE *f;
        size_t n, o;
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        f = fopen(path, "rb");
        if (!f) continue;
        n = fread(a, 1, sizeof(a), f);
        fclose(f);
        if (!n || n >= sizeof(a)) continue;

        o = alice_force_key(b, a, n, "bUseBackgroundLevelStreaming", "False");
        o = alice_force_key(a, b, o, "PoolSize", "512");
        o = alice_force_key(b, a, o, "MinTimeToGuaranteeMinMipCount", "2");
        o = alice_force_key(a, b, o, "MaxTimeToGuaranteeMinMipCount", "12");
        o = alice_force_key(b, a, o, "MaxPhysicsSubsteps", "3");
        o = alice_force_key(a, b, o, "MaxActiveDecals", "50");
        o = alice_force_key(b, a, o, "ApexDestructionMaxChunkIslandCount", "50");
        o = alice_force_key(a, b, o, "ApexDestructionMaxChunkIslandCountHigh", "150");
        o = alice_force_key(b, a, o, "DebrisLifetime", "30.0");
        /* perf tier (OptiUE equilibrado): sombras dinamicas fuera y
         * detalle/LOD un escalon abajo. El motor reescribe el INI con
         * sus valores de menu, asi que hay que fijarlos en cada boot
         * igual que PoolSize. En AliceGame.ini estas claves no existen. */
        o = alice_force_key(a, b, o, "DynamicShadows", "False");
        o = alice_force_key(b, a, o, "bAllowWholeSceneDominantShadows", "False");
        o = alice_force_key(a, b, o, "MaxShadowResolution", "256");
        o = alice_force_key(b, a, o, "MaxWholeSceneDominantShadowResolution", "1024");
        o = alice_force_key(a, b, o, "ShadowTexelsPerPixel", "1.000000");
        o = alice_force_key(b, a, o, "UnbatchedDecals", "False");
        o = alice_force_key(a, b, o, "DecalCullDistanceScale", "0.600000");
        o = alice_force_key(b, a, o, "SkeletalMeshLODBias", "2");
        o = alice_force_key(a, b, o, "ParticleLODBias", "2");
        o = alice_force_key(b, a, o, "DetailMode", "1");
        o = alice_force_key(a, b, o, "UseHighQualityBloom", "False");
        o = alice_force_key(b, a, o, "MaxAnisotropy", "8");
        /* tier 2: decals fuera y sombras de entorno fuera; el resto del
         * postproceso (AO/MotionBlur/DoF) queda para medir por separado. */
        o = alice_force_key(b, a, o, "DynamicDecals", "False");
        o = alice_force_key(a, b, o, "StaticDecals", "False");
        o = alice_force_key(b, a, o, "LightEnvironmentShadows", "False");
        o = alice_force_key(a, b, o, "bUseBackgroundLevelStreaming", "False");
        /* cierre de paridad: fwrite escribe a[], y con el tier2 el total
         * de pasadas es impar y el resultado quedaba en b[] (se perdia
         * MaxAnisotropy). Esta pasada deja el resultado en a[]. */
        o = alice_force_key(b, a, o, "bUseBackgroundLevelStreaming", "False");
        /* texturas (perf16): sesgo de streaming +1 en los grupos
         * TEXTUREGROUP_* (LODBias=0 -> 1). Menos trabajo de subida y
         * de streaming; se nota solo en nitidez lejana. */
        o = alice_replace_bytes(b, a, o, "LODBias=0", "LODBias=1");
        o = alice_force_key(a, b, o, "bUseBackgroundLevelStreaming", "False");
        /* reh34 (OptiUE-style tier): post pesado fuera + cierre de paridad
         * (3 pasadas mas: el resultado vuelve a a[] para el fwrite). */
        o = alice_force_key(b, a, o, "DepthOfField", "False");
        o = alice_force_key(a, b, o, "MotionBlur", "False");
        o = alice_force_key(b, a, o, "bUseBackgroundLevelStreaming", "False");

        f = fopen(path, "wb");
        if (!f) continue;
        (void)fwrite(a, 1, o, f);
        fclose(f);
    }
}

/* Escribe el intervalo elegido (FPS 60 -> 1, FPS 30 -> 2) en el
 * dxvk.conf del juego. Corre en cada arranque despues de
 * alice_force_dxvk_conf(), que ya dejo el archivo con la receta. */
static void alice_apply_fps_limit(int limit)
{
    static const char path[] = "/data/Alice/Game/Alice2/Binaries/Win32/dxvk.conf";
    static uint8_t a[4096], b[4096];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) return;
    n = fread(a, 1, sizeof(a), f);
    fclose(f);
    if (!n || n >= sizeof(a)) return;
    n = alice_force_key(b, a, n, "d3d9.presentInterval", limit == 30 ? "2" : "1");
    f = fopen(path, "wb");
    if (!f) return;
    (void)fwrite(b, 1, n, f);
    fclose(f);
    PS5LOG_LOG("PW_WINE64 Alice fps_limit=%d presentInterval=%d (dxvk.conf)", limit, limit == 30 ? 2 : 1);
}

static void alice_force_dxvk_conf(void)
{
    static const char path[] = "/data/Alice/Game/Alice2/Binaries/Win32/dxvk.conf";
    char buf[1024];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (f) {
        n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;
        if (strstr(buf, "d3d9.forceSwapchainMSAA = 0") &&
            !strstr(buf, "deferSurfaceCreation")) return;
    }
    f = fopen(path, "wb");
    if (!f) return;
    (void)fwrite(alice_dxvk_conf, 1, sizeof(alice_dxvk_conf) - 1, f);
    fclose(f);
    PS5LOG_LOG("PW_WINE64 Alice dxvk.conf forced forceSwapchainMSAA=0");
}

/* perf18: limpieza unica de saves .old dejados por el renombre FTP de
 * la fase SavedData. El FTP de GoldHEN acepta RNFR/RNTO en CheckPoint
 * pero devuelve 550 en DELE/STOR sobre saves reales; local (unlink)
 * si funciona. Se ejecuta SOLO en restore (arranque), una pasada, y
 * deja linea en el log. No toca ningun save valido (solo sufijo .old). */
static void alice_purge_old_saves(const char *prefix)
{
    char dirpath[700];
    DIR *dir;
    struct dirent *entry;
    int removed = 0;
    snprintf(dirpath, sizeof(dirpath),
             "%s/drive_c/users/Alice/Documents/My Games/Alice Madness Returns/AliceGame/CheckPoint", prefix);
    dir = opendir(dirpath);
    if (!dir) return;
    while ((entry = readdir(dir)) != NULL) {
        size_t len = strlen(entry->d_name);
        if (len > 4 && !strcmp(entry->d_name + len - 4, ".old")) {
            char full[800];
            snprintf(full, sizeof(full), "%s/%s", dirpath, entry->d_name);
            if (unlink(full) == 0) removed++;
        }
    }
    closedir(dir);
    if (removed) PS5LOG_LOG("PW_WINE64 saves purged=%d (.old en CheckPoint)", removed);
}

/* perf19: borrado recursivo de /data/Alice (juego+saves), para que el
 * usuario pueda desinstalar de verdad desde Options. PS4 no borra lo
 * que vive fuera del sandbox desde el menu del sistema. Doble toque:
 * la primera X entra en confirmacion; la segunda borra; CIRCLE sale. */
static int alice_delete_pct;
static int alice_delete_total, alice_delete_done;
static void alice_delete_count(const char *path, int *total)
{
    DIR *dir = opendir(path);
    if (!dir) { (*total)++; return; }
    {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            char sub[900];
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
            snprintf(sub, sizeof(sub), "%s/%s", path, entry->d_name);
            alice_delete_count(sub, total);
        }
    }
    closedir(dir);
    (*total)++;
}
static int alice_remove_tree(const char *path)
{
    DIR *dir = opendir(path);
    int removed = 0;
    if (!dir) {
        int ok = unlink(path) == 0;
        if (ok && alice_delete_total > 0) {
            alice_delete_done++;
            alice_delete_pct = alice_delete_done * 100 / alice_delete_total;
        }
        return ok;
    }
    {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            char sub[900];
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
            snprintf(sub, sizeof(sub), "%s/%s", path, entry->d_name);
            removed += alice_remove_tree(sub);
        }
    }
    closedir(dir);
    return rmdir(path) == 0 || removed > 0;
}
static void alice_delete_folder_confirm(void)
{
    static const char *const root = "/data/Alice";
    int gone;
    alice_delete_total = 0; alice_delete_done = 0; alice_delete_pct = 0;
    alice_delete_count(root, &alice_delete_total);
    gone = alice_remove_tree(root);
    alice_delete_pct = gone ? 100 : alice_delete_pct;
    PS5LOG_LOG("PW_WINE64 Alice folder delete %s (%s)", gone ? "done" : "partial", root);
}

static void alice_settings(const char *prefix, int save)
{
    char game_cfg[600], store[256];
    char game_saves[700], savedata_dir[700];
    snprintf(game_cfg, sizeof(game_cfg),
             "%s/drive_c/users/Alice/Documents/My Games/Alice Madness Returns/AliceGame/Config", prefix);
    snprintf(store, sizeof(store), "%s/Config", ALICE_SETTINGS_DIR);
    /* perf17: saves fuera del prefijo, en /data/Alice/Game/Alice2/SavedData.
     * Copia en cada guardado y restauracion al arrancar SOLO si SavedData
     * ya tiene contenido. Si esta vacio no se siembra nada: los perfiles
     * del usuario (ALICE/a/g/gff) se conservan tal cual, sin recrear
     * Alice1/2/3 ni perder partidas. */
    snprintf(game_saves, sizeof(game_saves),
             "%s/drive_c/users/Alice/Documents/My Games/Alice Madness Returns/AliceGame/CheckPoint", prefix);
    snprintf(savedata_dir, sizeof(savedata_dir), "%s/SavedData", ALICE_GAME_ROOT);
    if (save) {
        (void)mkdir(ALICE_SETTINGS_DIR, 0777);
        (void)mkdir(store, 0777);
        alice_settings_copy_dir(game_cfg, store);
        /* perf15: SIN copia incondicional en save. El store es la
         * fuente de verdad pinada; copiar el prefijo (que el motor
         * reescribe con valores de menu) pisaba el tier. */
        /* UE3 rewrites its own config on exit (720p, AA back on, movies on).
         * Saving that copy would poison the store the next boot restores, so
         * keep the shared copy pinned to this title's values. */
        alice_force_video(store);
        alice_force_ue3_tweaks(store);
        alice_force_video(game_cfg);
        alice_force_ue3_tweaks(game_cfg);
        (void)mkdir(savedata_dir, 0777);
        alice_settings_copy_dir(game_saves, savedata_dir);
        /* perf13: el prefijo NO se repina en caliente: escribir el INI
         * bajo el motor cada 5 s correlaciona con los parones cortos
         * encadenados de freeze-perf12. El tier entra al arrancar
         * (restore) y el store queda pinado para la siguiente sesion. */
    } else {
        alice_settings_copy_dir(store, game_cfg);
        alice_copy_forced(store, game_cfg, "AliceEngine.ini");
        /* perf17: restaurar saves solo si SavedData tiene contenido.
         * dirIsEmpty: SavedData vacio (o inexistente) = no tocar nada;
         * los perfiles viven donde el motor los dejo. */
        {
            DIR *sd = opendir(savedata_dir);
            int have_saves = 0;
            if (sd) {
                struct dirent *e;
                while ((e = readdir(sd)) != NULL) {
                    if (e->d_name[0] != '.') { have_saves = 1; break; }
                }
                closedir(sd);
            }
            if (have_saves) alice_settings_copy_dir(savedata_dir, game_saves);
        }
        {
            /* perf25: 720p por defecto UNA sola vez (marcador en el store).
             * Tras aplicarlo se crea el marcador y nunca mas se pisa la
             * resolucion que elija el usuario en el menu. En consolas ya
             * sembradas (tu sesion) el primer arranque con perf25 lo
             * aplica una vez y deja el marcador. */
            static const char *res_marker = "/data/prospero-win/alice-settings/alice-res-default.txt";
            struct stat marker_st;
            int first_seed = stat(res_marker, &marker_st) != 0;
            alice_force_video_ex(game_cfg, first_seed ? 1 : 0);
            if (first_seed) {
                FILE *mf = fopen(res_marker, "w");
                if (mf) { fputs("720\n", mf); fclose(mf); }
                PS5LOG_LOG("PW_WINE64 Alice Res por defecto 1280x720 (una sola vez; cambiable en opciones)");
            }
        }
        alice_force_ue3_tweaks(game_cfg);
        alice_force_native_arm();
        alice_force_dxvk_conf();
    }
}

/* The one supported AliceMadnessReturns.exe (ElAmigos PC copy, Theta/Reloaded). */
static const uint8_t direct_game_sha256[32] = { 0x3c, 0x9a, 0xb5, 0x17, 0xf6, 0xa4, 0xfd, 0x13, 0x45, 0x54, 0x5c, 0x26, 0xe7, 0x66, 0xf3, 0xff, 0x55, 0x96, 0xdd, 0x38, 0x48, 0x50, 0x6d, 0xba, 0x08, 0x5f, 0xfe, 0x46, 0xb3, 0x64, 0x89, 0xf8 }; /* reh3: ConditionalRehash 4096 buckets x84 sitios */ /* reh2: ConditionalRehash 4096 buckets x15 sitios config */ /* reh1212: exe con parche ConditionalRehash 4096 buckets */

static uint32_t sha_rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha_block(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i*4] << 24 | (uint32_t)p[i*4+1] << 16 | (uint32_t)p[i*4+2] << 8 | p[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sha_rotr(w[i-15],7) ^ sha_rotr(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = sha_rotr(w[i-2],17) ^ sha_rotr(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    memcpy(v, h, sizeof(v));
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (sha_rotr(v[4],6) ^ sha_rotr(v[4],11) ^ sha_rotr(v[4],25)) +
                      ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
        uint32_t t2 = (sha_rotr(v[0],2) ^ sha_rotr(v[0],13) ^ sha_rotr(v[0],22)) +
                      ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1;
        v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
}
/* SHA-256 of a whole file; returns 1 on success. */
static int direct_file_sha256(const char *path, uint8_t out[32])
{
    static uint8_t chunk[65536];
    uint32_t h[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    uint8_t tail[128];
    uint64_t total = 0;
    size_t used = 0;
    ssize_t got;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    while ((got = read(fd, chunk + used, sizeof(chunk) - used)) > 0) {
        size_t have = used + (size_t)got, off = 0;
        total += (uint64_t)got;
        for (; have - off >= 64; off += 64) sha_block(h, chunk + off);
        used = have - off;
        memmove(chunk, chunk + off, used);
    }
    close(fd);
    if (got < 0) return 0;
    memset(tail, 0, sizeof(tail));
    memcpy(tail, chunk, used);
    tail[used] = 0x80;
    size_t pad = used < 56 ? 64 : 128;
    for (int i = 0; i < 8; i++) tail[pad - 1 - (size_t)i] = (uint8_t)((total * 8) >> (8 * i));
    sha_block(h, tail);
    if (pad == 128) sha_block(h, tail + 64);
    for (int i = 0; i < 8; i++) {
        out[i*4] = (uint8_t)(h[i] >> 24); out[i*4+1] = (uint8_t)(h[i] >> 16);
        out[i*4+2] = (uint8_t)(h[i] >> 8); out[i*4+3] = (uint8_t)h[i];
    }
    return 1;
}
enum { DIRECT_GAME_MISSING = 0, DIRECT_GAME_OK = 1, DIRECT_INSTALL_FAILED = 2, DIRECT_GAME_WRONG = 3 };
/* Hashes again only when the file changes, so the page's polling stays cheap
 * and a copy still in progress settles by itself. */
static int direct_game_state(void)
{
    static off_t last_size = -1;
    static time_t last_time;
    static int last_state = DIRECT_GAME_MISSING;
    static const char path[] = "/data/Alice/Game/Alice2/Binaries/Win32/AliceMadnessReturns.exe";
    struct stat st;
    uint8_t digest[32];
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) { last_size = -1; return DIRECT_GAME_MISSING; }
    if (st.st_size == last_size && st.st_mtime == last_time) return last_state;
    last_size = st.st_size;
    last_time = st.st_mtime;
    last_state = direct_game_file_ok(path) && direct_file_sha256(path, digest) &&
                 !memcmp(digest, direct_game_sha256, sizeof(digest)) ? DIRECT_GAME_OK : DIRECT_GAME_WRONG;
    PS5LOG_LOG("PW_WINE64 Alice game check size=%lld state=%d", (long long)st.st_size, last_state);
    return last_state;
}

/* Returns 1 when every required file matches the package afterwards. */
static int direct_install_required(void)
{
    /* Alice: no package-side install. ALICE_PKG_GAME=0 ships no game files —
     * the user copies the PC game to /data/Alice once, DXVK d3d9.dll and
     * MadnessPatch.ini included. The Blur stage below stays as reference. */
    return 1;
    char root[200] = "", src[280], dst[280];
    int failed = 0;
    for (size_t i = 0; i < sizeof(runtime_roots) / sizeof(runtime_roots[0]) && !root[0]; i++) {
        snprintf(src, sizeof(src), "%s/blur-files/%s", runtime_roots[i], direct_required[0]);
        if (access(src, R_OK) == 0) snprintf(root, sizeof(root), "%s/blur-files", runtime_roots[i]);
    }
    /* The app sets up its own folders, before the user has copied anything. */
    (void)mkdir("/data/Pc", 0777);
    (void)mkdir("/data/Pc/Blur", 0777);
    if (!root[0]) {
        PS5LOG_LOG("PW_WINE64 Blur files status=package-folder-missing");
        return 0;
    }
    for (size_t i = 0; i < sizeof(direct_required) / sizeof(direct_required[0]); i++) {
        snprintf(src, sizeof(src), "%s/%s", root, direct_required[i]);
        snprintf(dst, sizeof(dst), "/data/Pc/Blur/%s", direct_required[i]);
        int copied = 0;
        if (!direct_file_equal(src, dst)) {
            copied = direct_file_copy(src, dst);
            if (!copied || !direct_file_equal(src, dst)) {
                PS5LOG_LOG("PW_WINE64 Blur files status=failed file=%s errno=%d", direct_required[i], errno);
                failed = 1;
                continue;
            }
        }
        PS5LOG_LOG("PW_WINE64 Blur files file=%s %s", direct_required[i], copied ? "installed" : "ok");
    }
    return !failed;
}

/* Normal-mode start page: a found game waits for Cross, a missing one explains
 * where to put it. The file is checked again while the page is up, so a copy
 * finished over FTP is picked up without restarting. */
int pw_blur_start_render(const PwPresentTarget *target, int state);
static void direct_start_screen(void)
{
    static PwVideoOutPs5 video;
    static PwPadPs5 pad;
    PwPadPs5Ops pad_ops;
    const size_t size = (size_t)PW_LAUNCHER_RENDER_WIDTH * PW_LAUNCHER_RENDER_HEIGHT * 4u;
    uint8_t *frame = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int video_status = pw_videoout_ps5_open(&video);
    int pad_status = pw_pad_ps5_platform_ops(&pad_ops);
    int found = -1, ready = 0, ops_ok = pad_status == PW_OK;
    const int installed = direct_install_required();

    if (ops_ok)
        pad_status = pw_pad_ps5_open(&pad, &pad_ops, pad_open_map,
                                     sizeof(pad_open_map) / sizeof(pad_open_map[0]));
    if (video_status != PW_OK || frame == MAP_FAILED) {
        PS5LOG_LOG("PW_WINE64 Blur start page video=%s frame=%d", pw_result_name(video_status), frame != MAP_FAILED);
        if (pad_status == PW_OK) (void)pw_pad_ps5_close(&pad);
        if (installed && direct_game_state() == DIRECT_GAME_OK) return;
        for (;;) usleep(250000);
    }
    const PwPresentTarget target = { frame, PW_LAUNCHER_RENDER_WIDTH, PW_LAUNCHER_RENDER_HEIGHT,
                                     PW_LAUNCHER_RENDER_WIDTH * 4u, size };
    const PwPresentView view = { frame, target.width, target.height, target.stride, (uint32_t)size };
    for (uint64_t tick = 0;; tick++) {
        if (tick % (2 * PW_WINE64_TICKS_PER_S) == 0) {
            int now_found = installed ? direct_game_state() : DIRECT_INSTALL_FAILED;
            if (now_found != found) {
                found = now_found;
                ready = found == DIRECT_GAME_OK;
                int rc = pw_blur_start_render(&target, found);
                if (rc == PW_OK) rc = pw_videoout_ps5_present(&video, &view);
                PS5LOG_LOG("PW_WINE64 Blur start page found=%d ready=%d present=%s", found, ready, pw_result_name(rc));
            }
            /* No controller signed in yet: keep trying while the page is up. */
            if (pad_status != PW_OK && ops_ok && tick)
                pad_status = pw_pad_ps5_open(&pad, &pad_ops, pad_open_map,
                                             sizeof(pad_open_map) / sizeof(pad_open_map[0]));
        }
        if (ready && pad_status == PW_OK && pw_pad_ps5_read(&pad) == PW_OK &&
            (pad.core.pressed_edges & PAD_CROSS))
            break;
        usleep(PW_WINE64_TICK_US);
    }
    PS5LOG_LOG("PW_WINE64 Blur start page chose=start");
    (void)pw_pad_ps5_close(&pad);
    (void)pw_videoout_ps5_close(&video);
    munmap(frame, size);
}

/* Runs only before Wine's environment/thread. Existing PS4 IME handles and
 * local UserService selection are reused; no account/home/save is renamed. */
int pw_blur_name_setup_render(const PwPresentTarget *target,const char *message,int stopped);
int pw_alice_loading_render(const PwPresentTarget *target,const char *info,int percent);
int pw_alice_language_render(const PwPresentTarget *target,int selected,int chosen,int fps_on,int fps_limit,int delete_confirm,int alice_delete_pct);
static void direct_player_name_setup(PwBlurName *name,PwOskPs5 *osk,PwVideoOutPs5 *video,
                                      int video_status,int force_edit)
{
    PwBlurNameSetup setup;PwBlurNameFile file;
    PwBlurNameSetupOps ops={&file,pw_blur_name_file_load,pw_blur_name_file_save,NULL};
    /* First-entry IME is a native setup dialog, independent of Wine's guest
     * keyboard sink. Module preload already happened before the /data grant. */
    if((force_edit || !pw_blur_name_portable(name)) && name->user_id>=0 && !osk->ready)
        (void)pw_osk_ps5_open(osk,pw_osk_ps5_system_ops(osk_log),name->user_id);
    if(pw_blur_name_file_init(&file,library_root,name->user_id)){ops.load=NULL;ops.save=NULL;}
    int state=pw_blur_name_setup_begin(&setup,name,osk,&ops,force_edit);
    if(state==PW_BLUR_SETUP_READY){*name=setup.selected;return;}
    const size_t bytes=(size_t)PW_LAUNCHER_RENDER_WIDTH*PW_LAUNCHER_RENDER_HEIGHT*4u;
    uint8_t *frame=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
    if(video_status!=PW_OK || frame==MAP_FAILED) {
        pw_blur_name_setup_close(&setup);
        PS5LOG_LOG("PW_WINE64 display_name setup=failed reason=display-unavailable");
        leave_to_home("blur-name-setup-display-unavailable");
    }
    const PwPresentTarget target={frame,PW_LAUNCHER_RENDER_WIDTH,PW_LAUNCHER_RENDER_HEIGHT,
                                  PW_LAUNCHER_RENDER_WIDTH*4u,bytes};
    const PwPresentView view={frame,target.width,target.height,target.stride,(uint32_t)bytes};
    for(;;) {
        if(state==PW_BLUR_SETUP_READY) {
            *name=setup.selected;pw_blur_name_setup_close(&setup);munmap(frame,bytes);
            PS5LOG_LOG("PW_WINE64 display_name setup=ready source=%s bytes=%u",
                       setup.source==PW_BLUR_SETUP_ENTERED?"entered":"saved-fallback",(unsigned)name->bytes);
            return;
        }
        int stopped=state!=PW_BLUR_SETUP_WAIT;
        int rc=pw_blur_name_setup_render(&target,setup.message,stopped);
        if(rc==PW_OK)rc=pw_videoout_ps5_present(video,&view);
        (void)sceGnmSubmitDone();
        if(rc!=PW_OK) {
            pw_blur_name_setup_close(&setup);
            PS5LOG_LOG("PW_WINE64 display_name setup=failed reason=present status=%d",rc);
            leave_to_home("blur-name-setup-present-failed");
        }
        if(stopped) {
            PS5LOG_LOG("PW_WINE64 display_name setup=%s error=%d no_game_launch=1",
                       state==PW_BLUR_SETUP_CANCELLED?"cancelled":"failed",setup.error);
            for(;;)usleep(250000); /* explicit page; no restart/relaunch loop */
        }
        usleep(PW_WINE64_TICK_US);
        state=pw_blur_name_setup_poll(&setup);
    }
}

/* ---- Alice language picker ------------------------------------------- */
/* The six localisations actually shipped with Alice: INT, JPN, DEU, ESN,
 * FRA and ITA. The choice is persisted next to the other title settings and
 * passed to the engine as -LANGUAGE=<code> before Wine starts. */
static const char *const alice_languages[] = { "INT", "JPN", "DEU", "ESN", "FRA", "ITA" };
#define ALICE_LANGUAGE_FILE "/data/prospero-win/alice-language.txt"
#define ALICE_LANGUAGE_COUNT ((int)(sizeof(alice_languages)/sizeof(alice_languages[0])))
#define ALICE_FPS_FILE "/data/prospero-win/alice-fps.txt"
#define ALICE_FPS_LIMIT_FILE "/data/prospero-win/alice-fps-limit.txt"
static int alice_fps_on;
static int alice_fps_limit; /* 0=sin limite, 30, 60 (solo limita; no genera frames) */
static int alice_delete_confirm; /* 0=idle, 1=pregunta "Confirm?", 2=borrando */
/* MadnessPatch hides the game's profile screen with ShowProfileCreation = 0.
 * Rewrite that one key before Wine starts so the launcher toggle is real. */
/* ---- Alice profile manager -------------------------------------------- */
/* PC_ProfileList.sav: 8-byte header (version 0, count) followed by 21-byte
 * entries: 4-byte id, 8 reserved bytes, 4-byte name length, ASCII name.
 * The id of the seeded 0% profile is 0x3b867f7e; new profiles use id 0. */
/* reh37: 1 si aun no hay ningun perfil guardado (PC_ProfileList.sav de
 * 8 bytes o sin fichero): el juego esta en la pantalla "Crear perfil
 * nuevo". Solo bajo esta condicion el launcher intercepta TRIANGULO para
 * abrir el teclado del sistema; en el resto del juego el boton pasa al
 * juego intacto. */
static int alice_profile_screen_active(void)
{
    static const char path[] =
        "/data/prospero-win/prefixes/alice-native/drive_c/users/Alice/Documents/"
        "My Games/Alice Madness Returns/AliceGame/CheckPoint/PC_ProfileList.sav";
    struct stat st;
    if (stat(path, &st) != 0) return 1;
    return st.st_size <= 8;
}
static void alice_apply_profile_screen(int show)
{
    static const char path[] = "/data/Alice/Game/Alice2/Binaries/Win32/MadnessPatch.ini";
    static uint8_t a[262144], b[262144];
    FILE *f = fopen(path, "rb");
    size_t n, o;
    if (!f) return;
    n = fread(a, 1, sizeof(a), f);
    fclose(f);
    if (!n || n >= sizeof(a)) return;
    o = alice_force_key(b, a, n, "ShowProfileCreation", show ? "1" : "0");
    f = fopen(path, "wb");
    if (!f) return;
    (void)fwrite(b, 1, o, f);
    fclose(f);
}
static int alice_fps_saved(void)
{
    char line[16] = { 0 };
    FILE *f = fopen(ALICE_FPS_FILE, "r");
    if (!f) return 0;
    if (fgets(line, sizeof(line), f) && !strncmp(line, "on", 2)) { fclose(f); return 1; }
    fclose(f); return 0;
}
static void alice_fps_save(int on)
{
    FILE *f = fopen(ALICE_FPS_FILE, "w");
    if (!f) return;
    fputs(on ? "on\n" : "off\n", f);
    fclose(f);
}
static int alice_fps_limit_saved(void)
{
    char line[16] = { 0 };
    FILE *f = fopen(ALICE_FPS_LIMIT_FILE, "r");
    if (!f) return 30; /* reh34: 30 fijo por defecto (a 60 la slim no llega y va erratico) */
    if (fgets(line, sizeof(line), f)) {
        fclose(f);
        if (!strncmp(line, "30", 2)) return 30;
        if (!strncmp(line, "60", 2)) return 60;
        return 60; /* sin archivo o valor viejo: 60 por defecto (nunca OFF) */
    } else fclose(f);
    return 0;
}
static void alice_fps_limit_save(int limit)
{
    FILE *f = fopen(ALICE_FPS_LIMIT_FILE, "w");
    if (!f) return;
    fprintf(f, "%d\n", limit);
    fclose(f);
}

static int alice_language_saved(void)
{
    char line[16] = { 0 };
    FILE *f = fopen(ALICE_LANGUAGE_FILE, "r");
    if (!f) return 0;
    if (fgets(line, sizeof(line), f)) {
        for (int i = 0; i < ALICE_LANGUAGE_COUNT; i++) {
            size_t n = strlen(alice_languages[i]);
            if (!strncmp(line, alice_languages[i], n) &&
                (line[n] == '\n' || line[n] == '\r' || line[n] == 0)) {
                fclose(f);
                return i;
            }
        }
    }
    fclose(f);
    return 0;
}

static int alice_language_has_saved(void)
{
    FILE *f = fopen(ALICE_LANGUAGE_FILE, "r");
    if (!f) return 0;
    fclose(f); return 1;
}
static void alice_language_save(int index)
{
    FILE *f = fopen(ALICE_LANGUAGE_FILE, "w");
    if (!f) return;
    fprintf(f, "%s\n", alice_languages[index]);
    fclose(f);
}

static int direct_language_screen(void)
{
    static PwVideoOutPs5 video;
    static PwPadPs5 pad;
    PwPadPs5Ops pad_ops;
    const size_t size = (size_t)PW_LAUNCHER_RENDER_WIDTH * PW_LAUNCHER_RENDER_HEIGHT * 4u;
    uint8_t *frame = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int video_status = pw_videoout_ps5_open(&video);
    int pad_status = pw_pad_ps5_platform_ops(&pad_ops);
    int chosen = alice_language_has_saved() ? alice_language_saved() : -1;
    int selected = chosen >= 0 ? chosen : 0;
    alice_fps_on = alice_fps_saved();
    alice_fps_limit = alice_fps_limit_saved();
    int ops_ok = pad_status == PW_OK;

    if (ops_ok)
        pad_status = pw_pad_ps5_open(&pad, &pad_ops, pad_open_map,
                                     sizeof(pad_open_map) / sizeof(pad_open_map[0]));
    if (video_status != PW_OK || frame == MAP_FAILED || pad_status != PW_OK) {
        PS5LOG_LOG("PW_WINE64 Alice language page unavailable video=%s pad=%s frame=%d",
                   pw_result_name(video_status), pw_result_name(pad_status), frame != MAP_FAILED);
        if (pad_status == PW_OK) (void)pw_pad_ps5_close(&pad);
        if (video_status == PW_OK) (void)pw_videoout_ps5_close(&video);
        if (frame != MAP_FAILED) munmap(frame, size);
        return selected;
    }
    const PwPresentTarget target = { frame, PW_LAUNCHER_RENDER_WIDTH, PW_LAUNCHER_RENDER_HEIGHT,
                                     PW_LAUNCHER_RENDER_WIDTH * 4u, size };
    const PwPresentView view = { frame, target.width, target.height, target.stride, (uint32_t)size };
    for (;;) {
        int rc = pw_alice_language_render(&target, selected, chosen, alice_fps_on, alice_fps_limit, alice_delete_confirm, alice_delete_pct);
        if (rc == PW_OK) rc = pw_videoout_ps5_present(&video, &view);
        (void)sceGnmSubmitDone();
        if (rc != PW_OK) {
            PS5LOG_LOG("PW_WINE64 Alice language page present failed status=%d", rc);
            break;
        }
        if (pw_pad_ps5_read(&pad) == PW_OK) {
            if (alice_delete_confirm == 1 && (pad.core.pressed_edges & PAD_CIRCLE)) {
                alice_delete_confirm = 0;
                PS5LOG_LOG("PW_WINE64 Alice folder delete cancelled");
            }
            else if (pad.core.pressed_edges & PAD_RIGHT) selected = ALICE_LANGUAGE_COUNT + 1;
            if (pad.core.pressed_edges & PAD_LEFT) selected = chosen >= 0 ? chosen : 0;
            if (pad.core.pressed_edges & PAD_UP) {
                if (selected == ALICE_LANGUAGE_COUNT + 1) selected = chosen >= 0 ? chosen : 0;
                else if (selected == ALICE_LANGUAGE_COUNT + 2) selected = ALICE_LANGUAGE_COUNT + 1;
                else if (selected == ALICE_LANGUAGE_COUNT + 3) selected = ALICE_LANGUAGE_COUNT + 2;
                else if (selected > 0) selected--;
                else selected = ALICE_LANGUAGE_COUNT + 1;
            }
            if (pad.core.pressed_edges & PAD_DOWN) {
                if (selected < ALICE_LANGUAGE_COUNT) selected++;
                else if (selected == ALICE_LANGUAGE_COUNT) selected = ALICE_LANGUAGE_COUNT + 1;
                else if (selected == ALICE_LANGUAGE_COUNT + 1) selected = ALICE_LANGUAGE_COUNT + 2;
                else if (selected == ALICE_LANGUAGE_COUNT + 2) selected = ALICE_LANGUAGE_COUNT + 3;
                else selected = 0;
            }
            if (pad.core.pressed_edges & PAD_CROSS) {
                if (selected < ALICE_LANGUAGE_COUNT) { chosen = selected; alice_language_save(chosen); }
                else if (selected == ALICE_LANGUAGE_COUNT + 1) {
                    alice_fps_on = !alice_fps_on;
                    alice_fps_save(alice_fps_on);
                } else if (selected == ALICE_LANGUAGE_COUNT + 2) {
                    alice_fps_limit = alice_fps_limit == 30 ? 60 : 30;
                    alice_fps_limit_save(alice_fps_limit);
                } else if (selected == ALICE_LANGUAGE_COUNT + 3) {
                    if (!alice_delete_confirm) {
                        alice_delete_confirm = 1; /* primera X: "Seguro?" */
                        PS5LOG_LOG("PW_WINE64 Alice folder delete requested (confirm)");
                    } else {
                        alice_delete_confirm = 2;
                        alice_delete_folder_confirm();
                    }
                } else break;
            }
        }
        usleep(PW_WINE64_TICK_US);
    }
    int launched = (chosen >= 0 && chosen < ALICE_LANGUAGE_COUNT) ? chosen :
                   (selected < ALICE_LANGUAGE_COUNT ? selected : 0);
    alice_language_save(launched);
    direct_profile.display.show_fps = alice_fps_on;
    PS5LOG_LOG("PW_WINE64 Alice language chose=%s fps=%s fps_limit=%d", alice_languages[launched],
               alice_fps_on ? "on" : "off", alice_fps_limit);
    (void)pw_pad_ps5_close(&pad);
    (void)pw_videoout_ps5_close(&video);
    munmap(frame, size);
    return selected;
}

/* ---- early fault report ------------------------------------------------ */

/* Until Wine installs its own handlers, a fault inside ntdll would end the
 * process silently; report where it happened relative to ntdll's segments.
 * RIP is read at the measured ucontext offset (224); the whole 512-byte
 * ucontext also goes to the deep log, so registers missing a stable offset
 * can be decoded later instead of guessed here. */
static PwWineStart *fault_start;

static void early_fault(int sig, siginfo_t *info, void *opaque)
{
    uint64_t rip = 0, offset = 0;
    int segment = -1;

    if (opaque) {
        memcpy(&rip, (const uint8_t *)opaque + 224, sizeof(rip));
        pw_diagnostics_deep_hexdump("UC", opaque, 512);
    }
    for (uint32_t i = 0; fault_start && i < fault_start->segment_count; i++) {
        uint64_t base = (uint64_t)(uintptr_t)fault_start->segments[i].address;
        if (rip >= base && rip < base + fault_start->segments[i].size) {
            segment = (int)i;
            offset = rip - base;
            break;
        }
    }
    pw_diagnostics_emergency(sig, info ? info->si_code : 0,
                             (uintptr_t)(info ? info->si_addr : NULL), rip, segment, offset);
    _exit(3);
}

static void install_early_fault_report(PwWineStart *start)
{
    struct sigaction action;
    static void *fault_stack;
    stack_t alternate;

    fault_start = start;
    if (!fault_stack)
        fault_stack = mmap(NULL, 256u * 1024u, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANON, -1, 0);
    if (fault_stack != MAP_FAILED) {
        memset(&alternate, 0, sizeof(alternate));
        alternate.ss_sp = fault_stack;
        alternate.ss_size = 256u * 1024u;
        (void)sigaltstack(&alternate, NULL);
        pw_diagnostics_deep_log("PW_WINE64 fault_handler altstack=%p bytes=%u",
                                fault_stack, 256u * 1024u);
    } else {
        pw_diagnostics_deep_log("PW_WINE64 fault_handler altstack=failed");
    }
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = early_fault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    sigaction(SIGILL, &action, NULL);
    sigaction(SIGFPE, &action, NULL);
    sigaction(SIGABRT, &action, NULL);
}

/* ---- PS5 bindings for the start sequence ------------------------------ */

static int set_env(const char *name, const char *value)
{
    return setenv(name, value, 1);
}

struct thread_start { void (*entry)(void *); void *arg; };

static void *thread_trampoline(void *opaque)
{
    struct thread_start start = *(struct thread_start *)opaque;
    uintptr_t rsp;

    free(opaque);
    __asm__ volatile("movq %%rsp,%0" : "=r"(rsp));
    /* The stack __wine_main gets, recorded before Wine touches anything:
     * a fault whose RSP sits outside this range did not happen on this
     * thread, and a range that is not where the kernel put the stack
     * names the stack request as the first suspect. */
    pw_diagnostics_deep_log("PW_WINE64 thread entered rsp=%p pthread=%p",
                            (void *)rsp, (void *)(uintptr_t)pthread_self());
    PS5LOG_LOG("PW_WINE64 thread entered, calling __wine_main");
    start.entry(start.arg);
    PS5LOG_LOG("PW_WINE64 __wine_main returned");
    return NULL;
}

/* Blur: the PS4's seventh core, asked for by `env = PW_SEVENTH_CORE=1` in the
 * game profile. A thread inherits its creator's affinity, so setting it here,
 * before Wine starts, covers every later thread. */
extern void *scePthreadSelf(void);
extern int scePthreadSetaffinity(void *thread, uint64_t mask);
extern int scePthreadGetaffinity(void *thread, uint64_t *mask);
static void pw_blur_seventh_core(int wanted)
{
    void *self = scePthreadSelf();
    uint64_t had = 0, got = 0;
    int get_rc = scePthreadGetaffinity(self, &had);
    if (!wanted) {
        PS5LOG_LOG("PW_WINE64 cores mask=%#llx seventh=off get_rc=%d", (unsigned long long)had, get_rc);
        return;
    }
    int probe_rc = scePthreadSetaffinity(self, 0x40);
    int check_rc = scePthreadGetaffinity(self, &got);
    if (probe_rc == 0 && check_rc == 0 && got == 0x40) {
        int set_rc = scePthreadSetaffinity(self, 0x7f);
        scePthreadGetaffinity(self, &got);
        PS5LOG_LOG("PW_WINE64 cores seventh=granted mask=%#llx was=%#llx set_rc=%d", (unsigned long long)got,
                   (unsigned long long)had, set_rc);
    } else {
        int restore_rc = scePthreadSetaffinity(self, had);
        PS5LOG_LOG("PW_WINE64 cores seventh=refused probe_rc=%#x check_rc=%#x got=%#llx restored=%#llx restore_rc=%d",
                   probe_rc, check_rc, (unsigned long long)got, (unsigned long long)had, restore_rc);
    }
}

static int start_thread(void (*entry)(void *), void *arg, size_t stack_bytes)
{
    pthread_attr_t attr;
    pthread_t thread;
    struct thread_start *start = malloc(sizeof(*start));
    int status;

    if (!start) return -1;
    start->entry = entry;
    start->arg = arg;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_bytes);
    status = pthread_create(&thread, &attr, thread_trampoline, start);
    pthread_attr_destroy(&attr);
    if (status) free(start);
    return status;
}

int main(int argc, char **argv)
{
    static char prefix[PW_WINE_LIBRARY_PATH + PW_APP_ID_CAPACITY], desktop[24], view[8] = "window";
    static char radv_cache[PW_WINE_LIBRARY_PATH + 16];
    static PwBlurName blur_display_name; /* lifetime extends through Wine startup */
    enum { WINE64_FIXED_ENV_COUNT = 8,
           /* desktop, overrides, SDL_JOYSTICK_RAWINPUT and the PS4
            * mprotect marker, plus the three launcher A/B switches and the
            * PS4 NetCtl snapshot. (The synced 3 + ... undercounted the PS4
            * mprotect marker by one.) */
           WINE64_PROFILE_ENV_CAPACITY = 8 + PW_GAME_GRAPHICS_ENV_MAX + PW_GAME_RUNTIME_ENV_MAX + PW_GAME_CPU_ENV_MAX +
                                         PW_GAME_CLOCK_ENV_MAX + PW_GAME_DEBUG_ENV_MAX };
    static PwWineStartEnv extra[WINE64_FIXED_ENV_COUNT + WINE64_PROFILE_ENV_CAPACITY] = {
        { "WINEDEBUG", PW_WINE64_DEBUG },
        /* the i386 exe runs in this process through WoW64; otherwise Wine
         * starts it from start.exe in a new process, which a title cannot */
        { "WINEARCH", "wow64" },
        { "HOME", prefix },
        { "USER", "Alice" },
        /* Alice's profile screen pre-fills the Windows user name; with the
         * OSK as fallback the player only has to accept "Create". */
        { "USERNAME", "Alice" },
        { "WINE_PS5_TRACE_STARTUP", "1" },  /* patch 0560: name startup steps */
        { "WINE_PS5_VIEW", view },          /* patch 0430: the game's windows, or the desktop */
        /* RADV's shader cache. The driver's PS5 layer would put it under
         * /app0, which this title cannot write, and then run without one:
         * every launch compiled every pipeline again (2 s of compiles in
         * the first 100 s of GTA San Andreas, in 25-50 ms frames). The
         * driver keeps the first value, so this must be set before it
         * starts; a profile's [debug] env line still overrides it. */
        { "MESA_SHADER_CACHE_DIR", radv_cache },
        { NULL, NULL }, { NULL, NULL }, { NULL, NULL }, { NULL, NULL }, /* profile-specific environment */
    };
    _Static_assert(sizeof(extra) / sizeof(extra[0]) ==
                   WINE64_FIXED_ENV_COUNT + WINE64_PROFILE_ENV_CAPACITY,
                   "profile environment capacity changed");
    _Static_assert(WINE64_FIXED_ENV_COUNT + WINE64_PROFILE_ENV_CAPACITY <= PW_WINE_START_MAX_ENV,
                   "more environment than pw_wine_start sets");
    /* wine, the executable, the profile's argument words, NULL */
    static const char *wine_argv[2 + PW_WINE_LAUNCH_WORDS + 1] = { "wine" };
    static char argument_words[PW_APP_ARGUMENTS_CAPACITY];
    static char effective_dll_overrides[PW_APP_DLL_OVERRIDES_CAPACITY + sizeof(";opengl32=n")];
    static char ntdll_dir[256], ntdll_path[288];
    static const PwWineStartOps ops = {
        sceKernelLoadStartModule, sceKernelGetModuleInfo, set_env, start_thread };
    static PwWineStartConfig config = {
        .ntdll_path = ntdll_path,
        .ntdll_dir = ntdll_dir,
        .prefix = prefix,
        .extra_env = extra, .extra_env_count = WINE64_FIXED_ENV_COUNT,
        .argc = 2, .argv = wine_argv, .stack_bytes = 16u << 20,
    };
    static PwWineStart start;
    static PwVideoOutPs5 video;
    static PwPadPs5 pad;
    static PwHidPs5 hid;
    static PwGameInput game_input;
    /* [input] player2: a second signed-in user's DualSense as more keys. */
    static PwPadPs5 pad2;
    static PwGameInput game_input2;
    int player2 = 0, pad2_status = PW_ERR_NOT_FOUND;
    uint64_t pad2_seen = 0;   /* the tick pad 2 last reported a controller */
    const PwGameProfile *game = NULL;
    int scaling = PW_PRESENT_SCALE_FIT;
    PwWinePointer pointer = { 0 };
    PwWineKeyboardStick keyboard_stick_state = { 0 };
    int (*post_input)(const PwWineInput *) = NULL;
    void (*set_pad)(const PwWinePad *) = NULL;
    int (*rumble)(uint32_t *, uint32_t *) = NULL;
    /* xinput mode without a player2 preset: the other signed-in users'
     * DualSenses are XInput controllers 1..3 (patch 0471), once the game
     * has asked xinput for one of them. players_fed[i] is set while slot
     * i feeds controller i+1. */
    static PwPadPlayers players;
    static uint8_t players_fed[PW_PAD_PLAYERS];
    void (*set_pad_at)(uint32_t, const PwWinePad *) = NULL;
    int (*rumble_at)(uint32_t, uint32_t *, uint32_t *) = NULL;
    uint32_t (*pads_wanted)(void) = NULL;
    uint64_t players_from = 0;   /* the tick a game first asked for controllers 1..3 */
    int players_open = 0;
    /* [display] menu: L3+R3 opens the menu, DXVK's HUD draws it (patch 0973). */
    void (*set_menu)(const struct pw_title_menu *) = NULL;
    static PwGameMenu game_menu;
    static PwPadPs5 game_pad;   /* the pad as the game sees it while the menu has it */
    /* A two-finger touchpad click opens the console's own keyboard over
     * the game, and the menu's "Keyboard input" does too; the accepted
     * line is typed into the game (src/pw_osk.h). */
    static PwOsk osk;
    int osk_status = PW_ERR_STATE;
    uint64_t vibrations = 0;
    uint64_t shown_sequence = 0, shown = 0, posted = 0, refused = 0;
    VulkanFrames vulkan_frames = { 0 };
    Loading loading = { 0 };
    ps5log_config log_config;
    PwPadPs5Ops pad_ops;
    int status, video_status = PW_ERR_STATE, pad_status = PW_ERR_STATE, hid_status = PW_ERR_STATE;
    uint64_t close_requested = 0, combo_ticks = 0, started = now_ns(), loading_started = now_ns();
    /* Alice's first-run profile screen needs a typed name. When the flag
     * file is present the title types "Alice" through the OSK key sink a few
     * seconds into the game, so the player only has to press Crear. */
    int auto_name = 0;      /* read after the /data grant, below */
    int auto_name_done = 0;
    PwRemoteControl remote;
    int remote_fed = 0;

    ps5log_config_defaults(&log_config);
    if (ps5log_load_config(ps5log_default_conf_paths, ps5log_default_conf_path_count,
                           &log_config, NULL) == 0)
        ps5log_init(&log_config, PW_TITLE_ID, PW_APP_NAME, now_ns());
    pw_hid_ps5_preload(hid_log);   /* before the /data grant changes the title's credentials */
    pw_osk_ps5_preload(osk_log);   /* the dialog's module is a system module too */
    if (open_library() != 0) {
        PS5LOG_LOG("PW_WINE64 startup blocked reason=data-helper-incomplete");
        ps5log_close("data-helper-incomplete");
        /* A returned main parks in the relocated entry. Close this title
         * through the existing guarded Home path instead of hanging. */
        leave_to_home("data-helper-incomplete");
    }
    /* Maintenance is sampled once per process, after the data grant. */
    direct_maintenance = access("/data/prospero-win/alice-maintenance", F_OK) == 0;
    auto_name = access("/data/prospero-win/alice-autoname", F_OK) == 0;
    /* reh34: friend-complete defaults -- create the two marker files on
     * first run so a bare install (launcher PKG + /data/Alice) matches the
     * reference setup (elapsed panel, no EA intro) with no extra steps. */
    { int mfd = open("/data/prospero-win/alice-no-spinner", O_WRONLY | O_CREAT, 0644); if (mfd >= 0) close(mfd); }
    { int mfd = open("/data/prospero-win/alice-nomovies", O_WRONLY | O_CREAT, 0644); if (mfd >= 0) close(mfd); }
    no_spinner = access("/data/prospero-win/alice-no-spinner", F_OK) == 0;
    (void)mkdir("/data/prospero-win/dxvk-cache", 0777);
    if (!direct_maintenance) {
        /* Alice: no start page — the game is expected pre-copied under
         * /data/Alice; log its state and boot straight into the profile. */
        PS5LOG_LOG("PW_WINE64 Alice game check state=%d", direct_game_state());
        if (direct_init(&launch) != 0) leave_to_home("alice-direct-profile-invalid");
        {
            (void)direct_language_screen();
            /* The game's profile screen is always shown: force the INI and
             * never auto-type a name over it. */
            alice_apply_profile_screen(1);
            auto_name = 0;
            loading_started = now_ns();   /* the wait starts after the menu, not at app launch */
            int skip_movies = access("/data/prospero-win/alice-nomovies", F_OK) == 0;
            snprintf(direct_profile.app.arguments, sizeof(direct_profile.app.arguments),
                     "-log%s -LANGUAGE=%s", skip_movies ? " -nostartupmovies" : "",
                     alice_languages[alice_language_saved()]);
            PS5LOG_LOG("PW_WINE64 Alice arguments=%s", direct_profile.app.arguments);
        }
    } else {
        (void)pw_wine_launch_parse(argc, argv, catalog, catalog_count, &launch);
    }
    (void)pw_diagnostics_open(library_root, PW_BUILD_ID,
                              launch.app ? launch.app->id : "launcher", launch.cycle);
    (void)pw_diagnostics_deep_open(library_root, PW_BUILD_ID,
                                   launch.app ? launch.app->id : "launcher", launch.cycle);
    pw_diagnostics_deep_log("PW_WINE64 deep log root=%s", library_root);
    /* The package's own identity (title, APP_VER, commit), defined by
     * scripts/build-app-ps4.sh, so every run is attributable from its log. */
    PS5LOG_LOG("PW_WINE64 build_marker=%s", PW_BUILD_ID);
    PS5LOG_LOG("PW_WINE64 args argc=%d mode=%s profile=%s cycle=%u refused=%u", argc,
               launch.mode == PW_WINE_LAUNCH_GAME ? "game" : "launcher",
               launch.app ? launch.app->id : "-", (unsigned)launch.cycle, launch.refused);
    if (launch.mode != PW_WINE_LAUNCH_GAME && single_program()) {
        /* A single-program title starts its profile as the launcher would. */
        for (uint32_t i = 0; i < catalog_count; i++)
            if (!strcmp(catalog[i].id, fixed_profile)) restart_title(&catalog[i], launch.cycle, "fixed-profile");
        PS5LOG_LOG("PW_WINE64 startup blocked reason=no-fixed-profile profile=%s", fixed_profile);
        ps5log_close("no-fixed-profile");
        return 1;
    }
    if (launch.mode != PW_WINE_LAUNCH_GAME) run_launcher();
    wine_argv[1] = launch.executable;
    /* The game's profile: its prefix, desktop, scaling and input. A bare
     * path= runs in the default prefix with nothing bound. */
    pw_game_input_init(&game_input);
    game = !direct_maintenance ? &direct_profile :
           (launch.app ? pw_wine_library_find(&library, launch.app->id) : NULL);
    pw_rc_init(&remote, library_root, "game", game ? game->app.id : "", started);
    if (game && strcmp(game->app.prefix, "default"))
        snprintf(prefix, sizeof(prefix), "%s/prefixes/%s", library_root, game->app.prefix);
    else
        snprintf(prefix, sizeof(prefix), "%s/prefix", library_root);
    snprintf(radv_cache, sizeof(radv_cache), "%s/alice-settings/radv-cache", library_root);
    {
        struct stat seed_st;
        if (stat("/app0/radv-cache", &seed_st) == 0 && S_ISDIR(seed_st.st_mode)) {
            (void)mkdir(ALICE_SETTINGS_DIR, 0777);
            (void)mkdir(radv_cache, 0777);
            alice_settings_copy_dir("/app0/radv-cache", radv_cache);
        }
    }
    alice_settings(prefix, 0);   /* restore the player's saved video/input settings */
    alice_purge_old_saves(prefix);
    /* perf16: refuerzo justo antes de cargar Wine: el motor reescribe el
     * INI del prefijo al arrancar con valores de menu (PoolSize=140,
     * sombras on). Repinar aqui garantiza que el primer swapchain y el
     * primer streaming salgan con NUESTRA configuracion, toque lo que
     * toque el usuario en el menu de video. */
    {
        char cfg16[600];
        snprintf(cfg16, sizeof(cfg16), "%s/drive_c/users/Alice/Documents/My Games/Alice Madness Returns/AliceGame/Config", prefix);
        alice_force_video(cfg16);
        alice_force_ue3_tweaks(cfg16);
        alice_force_native_arm();
    }
    /* The prefix is the first thing Wine needs and the last thing the
     * buffered log would show before a startup crash: write its state
     * synchronously, before Wine is even loaded. */
    {
        char path[768];
        struct stat st, link_st;
        int exists = stat(prefix, &st) == 0 && S_ISDIR(st.st_mode);
        int user_reg = 0, system_reg = 0, dosdevices = 0, z_drive = 0, temp_dir = 0, wineserver = 0;

        snprintf(path, sizeof(path), "%s/user.reg", prefix);
        user_reg = stat(path, &st) == 0;
        snprintf(path, sizeof(path), "%s/system.reg", prefix);
        system_reg = stat(path, &st) == 0;
        snprintf(path, sizeof(path), "%s/dosdevices", prefix);
        dosdevices = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        snprintf(path, sizeof(path), "%s/dosdevices/z:", prefix);
        z_drive = lstat(path, &link_st) == 0;
        snprintf(path, sizeof(path), "%s/drive_c/windows/temp", prefix);
        temp_dir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        snprintf(path, sizeof(path), "%s/.wineserver", prefix);
        wineserver = stat(path, &st) == 0;
        pw_diagnostics_deep_log("PW_WINE64 prefix_state path=%s exists=%d user_reg=%d system_reg=%d "
                                "dosdevices=%d z=%d windows_temp=%d wineserver=%d",
                                prefix, exists, user_reg, system_reg, dosdevices, z_drive,
                                temp_dir, wineserver);
    }
    pw_diagnostics_deep_log("PW_WINE64 env WINEPREFIX=%s WINEARCH=wow64 WINEDEBUG=%s TRACE_STARTUP=1",
                            prefix, game && game->winedebug[0] ? game->winedebug : PW_WINE64_DEBUG);
    if (game) {
        int input_status = pw_wine_library_input(game, library_root, &game_input);
        int input2_status = pw_wine_library_player2_input(game, library_root, &game_input2);
        /* [input] 1049: the 1048 stick diagnostic was gated on deflection, so
         * "setting is off" and "axes frozen at centre" both came out silent.
         * This line is unconditional and settles the first of the two. */
        PS5LOG_LOG("PW_WINE64 input status=%s keyboard_stick=%d stick_deadzone=%u "
                   "stick_keys=%#x,%#x,%#x,%#x keys_set=%#x mouse=%d mode=%d set=%#x",
                   pw_result_name(input_status), (int)game_input.keyboard_stick,
                   (unsigned)game_input.stick_deadzone, game_input.stick_keys[0],
                   game_input.stick_keys[1], game_input.stick_keys[2], game_input.stick_keys[3],
                   (unsigned)game_input.stick_keys_set, (int)game_input.mouse,
                   (int)game_input.mode, (unsigned)game_input.set);
        player2 = input2_status == PW_OK;
        if (input2_status != PW_ERR_NOT_FOUND)
            PS5LOG_LOG("PW_WINE64 player2 preset=%s input=%s", game->input.player2,
                       pw_result_name(input2_status));
        scaling = (int)game->display.scaling;
        if (game->display.view == PW_GAME_VIEW_DESKTOP) snprintf(view, sizeof(view), "desktop");
        if (game->display.width) {
            snprintf(desktop, sizeof(desktop), "%ux%u", (unsigned)game->display.width,
                     (unsigned)game->display.height);
            extra[config.extra_env_count++] = (PwWineStartEnv){ "WINE_PS5_DESKTOP", desktop };
        }
        /* OpenGL selects the native Zink provider; preserve other per-game
         * overrides such as DXVK when composing it. */
        int overrides_status = pw_app_profile_effective_dll_overrides(
            &game->app, effective_dll_overrides, sizeof(effective_dll_overrides));
        if (overrides_status == PW_OK && effective_dll_overrides[0])
            extra[config.extra_env_count++] = (PwWineStartEnv){ "WINEDLLOVERRIDES", effective_dll_overrides };
        else if (overrides_status != PW_OK) {
            PS5LOG_LOG("PW_WINE64 DLL overrides refused: %s", game->app.id);
            return game_setup_failed("dll-overrides-refused");
        }
        {
            PwGameEnv graphics_env[PW_GAME_GRAPHICS_ENV_MAX];
            size_t graphics_count = pw_game_graphics_env(game, graphics_env);
            for (size_t i = 0; i < graphics_count; i++)
                extra[config.extra_env_count++] = (PwWineStartEnv){ graphics_env[i].name, graphics_env[i].value };
        }
        /* This title's DXVK draws its own fps counter only when the player
         * left Show FPS on; pw_game_graphics_env already handles DXVK_HUD. */
        if (game->display.show_fps)
            extra[config.extra_env_count++] = (PwWineStartEnv){ "DXVK_PS4_FPS_HUD", "fps" };
        /* HudFpsItem cuenta PRESENTS: a intervalo 2 un frame lento se
         * presenta dos veces y el overlay marca 30 aunque haya 20
         * frames nuevos (el HUD271 de frames/huecos queda para el log
         * con DXVK_PS4_FPS_LOG; ver doc 35 addenda 8). */
        PS5LOG_LOG("PW_WINE64 fps hud mode=%s (cuenta presents)", game->display.show_fps ? "on" : "off");
        /* Limite de fps elegido en opciones (solo 30/60). Lo aplica
         * alice_apply_fps_limit() escribiendo d3d9.presentInterval en el
         * dxvk.conf del juego (1=60fps vsync, 2=30fps vsync) antes de
         * arrancar Wine. Nada de DXVK_FRAME_RATE: ese limitador por
         * software dejaba el contador del juego clavado en 27/28
         * (el motor va a X-3 cuando el tope es X). Sin framegen. */
        if (alice_fps_limit != 30) alice_fps_limit = 60;
        alice_apply_fps_limit(alice_fps_limit);
        if (game->app.graphics == PW_APP_GRAPHICS_ZINK) {
            int provider_status = PW_ERR_NOT_FOUND;
            unsigned copied = 0;
            for (size_t i = 0; i < sizeof(runtime_roots) / sizeof(runtime_roots[0]); i++) {
                char provider[512];
                int length = snprintf(provider, sizeof(provider), "%s/win/mesa-zink/%s", runtime_roots[i],
                    game->app.architecture == PW_APP_ARCH_PE32 ? "i386-windows" : "x86_64-windows");
                if (length < 0 || (size_t)length >= sizeof(provider)) { provider_status = PW_ERR_LIMIT; break; }
                provider_status = pw_wine_prefix_zink_install(prefix, provider, game->app.architecture, &copied);
                if (provider_status != PW_ERR_NOT_FOUND) break;
            }
            PS5LOG_LOG("PW_WINE64 zink provider=%s copied=%u architecture=%s", pw_result_name(provider_status),
                       copied, game->app.architecture == PW_APP_ARCH_PE32 ? "pe32" : "pe64");
            if (provider_status != PW_OK) return game_setup_failed("zink-provider-missing");
        }
        /* xinput mode: SDL2 games (Half-Life) look for controllers through
         * raw input first, which Wine on the PS5 has none of, and then skip
         * XInput; this hint makes them read controller 0 through XInput. */
        if (game_input.mode == PW_GAME_INPUT_XINPUT)
            extra[config.extra_env_count++] = (PwWineStartEnv){ "SDL_JOYSTICK_RAWINPUT", "0" };
        /* [runtime]: opt-in runtime settings for this game. */
        {
            if (access("/data/prospero-win/mprotect-nocache", F_OK) == 0) {
                extra[config.extra_env_count++] =
                    (PwWineStartEnv){ "PW_PS4_MPROTECT_TRUST_CACHE", "0" };
                PS5LOG_LOG("PW_WINE64 mprotect_trust_cache=0 (marker file)");
            } else {
                PS5LOG_LOG("PW_WINE64 mprotect_trust_cache=1 (default)");
            }

            PwGameEnv runtime_env[PW_GAME_RUNTIME_ENV_MAX];
            size_t runtime_count = pw_game_runtime_env(&game->runtime, runtime_env);

            for (size_t i = 0; i < runtime_count; i++)
                extra[config.extra_env_count++] = (PwWineStartEnv){ runtime_env[i].name, runtime_env[i].value };
            PS5LOG_LOG("PW_WINE64 runtime thread_scheduling=%d shared_input=%d", game->runtime.thread_scheduling,
                       game->runtime.shared_input);
        }
        /* [runtime] fast_clock: patch 0900 answers QueryPerformanceCounter
         * from the TSC only when told its frequency; measure it now, and
         * leave the game on Wine's normal counter if the two measurements
         * disagree or look wrong (src/pw_tsc_calibrate.h). */
        if (game->runtime.fast_clock) {
            static char tsc_hz_text[24];
            uint64_t hz = 0;
            PwTscStatus clock_status = pw_tsc_measure(calibration_clock, calibration_tsc, NULL, &hz);

            if (clock_status == PW_TSC_OK) {
                snprintf(tsc_hz_text, sizeof(tsc_hz_text), "%llu", (unsigned long long)hz);
                extra[config.extra_env_count++] = (PwWineStartEnv){ "PW_QPC_TSC_VALIDATED", "1" };
                extra[config.extra_env_count++] = (PwWineStartEnv){ "PW_QPC_TSC_HZ", tsc_hz_text };
            }
            PS5LOG_LOG("PW_WINE64 fast_clock=%s tsc_hz=%llu calibration=%s",
                       clock_status == PW_TSC_OK ? "on" : "off", (unsigned long long)hz,
                       pw_tsc_status_name(clock_status));
        }
        /* [runtime] cpu: a 32-bit game runs on the native WoW64 CPU unless it
         * asks for the translator. The native CPU always brings the Vulkan
         * batching (src/pw_game_profile.h). */
        {
            PwGameEnv cpu_env[PW_GAME_CPU_ENV_MAX];
            size_t cpu_count = pw_game_cpu_env(game, cpu_env);
            const char *cpu_dll = cpu_count ? cpu_env[0].value : NULL;
            const char *cpu_mode = game->app.architecture == PW_APP_ARCH_PE32 ?
                                   (pw_game_cpu_native(game) ? "native" : "translator") : "n/a";
            int installed = -2;

            for (size_t i = 0; i < cpu_count; i++)
                extra[config.extra_env_count++] = (PwWineStartEnv){ cpu_env[i].name, cpu_env[i].value };
            /* WoW64 loads the selected CPU from the prefix's system32. Keep
             * that copy paired with the override, so an older prefix that
             * registered another CPU (or only wow64cpu.dll) still works; when
             * the copy fails, patch 0611 falls back to the prefix's own CPU. */
            for (size_t i = 0; cpu_dll && installed < 0 &&
                               i < sizeof(runtime_roots) / sizeof(runtime_roots[0]); i++) {
                char source[256];
                snprintf(source, sizeof(source), "%s" PW_WINE64_PE_RUNTIME "/%s",
                         runtime_roots[i], cpu_dll);
                installed = pw_wine_prefix_cpu_install(prefix, source, cpu_dll);
            }
            PS5LOG_LOG("PW_WINE64 cpu=%s backend=%s prefix_cpu=%d", cpu_mode,
                       cpu_dll ? cpu_dll : "prefix", installed);
        }
        /* [debug] winedebug: this game's channels in place of the title's. */
        if (game->winedebug[0]) {
            extra[0].value = game->winedebug;
            PS5LOG_LOG("PW_WINE64 winedebug=%s", game->winedebug);
        }
        /* [debug] env: diagnostics variables; the parser refuses any the
         * title sets itself, so these only add (src/pw_game_profile.h). */
        {
            PwGameEnv debug_env[PW_GAME_DEBUG_ENV_MAX];
            size_t debug_count = pw_game_debug_env(game, debug_env);
            char names[PW_GAME_DEBUG_ENV_MAX * PW_GAME_DEBUG_ENV_NAME] = "";

            for (size_t i = 0; i < debug_count; i++) {
                extra[config.extra_env_count++] = (PwWineStartEnv){ debug_env[i].name, debug_env[i].value };
                if (i) strcat(names, ",");
                strcat(names, debug_env[i].name);
            }
            if (debug_count) PS5LOG_LOG("PW_WINE64 debug_env=%s", names);
            {
                int seventh = 0;
                for (size_t i = 0; i < debug_count; i++)
                    if (!strcmp(debug_env[i].name, "PW_SEVENTH_CORE") && !strcmp(debug_env[i].value, "1")) seventh = 1;
                pw_blur_seventh_core(seventh);
                /* Sin starvation guard (perf13): con guard llegaron los
                 * parones encadenados (freeze-perf12: 123 s en stalls);
                 * sin guard, perf2 aguanto 1470 s limpio. Se retira. */
            }
        }
        /* refresh and opengl_thread set the PS5 OpenGL SDK's output rate and
         * glthread; Zink, which replaced it, has neither, so they are ignored. */
        if (game->display.refresh != 60 || game->display.opengl_thread)
            PS5LOG_LOG("PW_WINE64 ignored display refresh=%u opengl_thread=%d (no longer supported)",
                       (unsigned)game->display.refresh, game->display.opengl_thread);
        PS5LOG_LOG("PW_WINE64 profile id=%s prefix=%s desktop=%s scaling=%d view=%s show_fps=%d framegen=%u "
                   "input=%s preset=%s mode=%s mouse=%d rumble=%u dll_overrides=%s", game->app.id, prefix,
                   desktop[0] ? desktop : "default",
                   scaling, view, game->display.show_fps, game->display.framegen,
                   pw_result_name(input_status),
                   game->input.preset[0] ? game->input.preset : "-",
                   game_input.mode == PW_GAME_INPUT_XINPUT ? "xinput" : "keyboard", (int)game_input.mouse,
                   (unsigned)game_input.rumble, effective_dll_overrides[0] ? effective_dll_overrides : "-");
        /* What Wine gives the game as NumberOfProcessors. */
        PS5LOG_LOG("PW_WINE64 cpus online=%ld", sysconf(_SC_NPROCESSORS_ONLN));
        {
            /* The temp folders the prefix names, which a prefix made on the
             * PC may lack on the console (src/pw_prefix_temp.h). */
            static PwPrefixTemp temp;
            int folders = pw_wine_prefix_temp_create(prefix, &temp);
            PS5LOG_LOG("PW_WINE64 prefix temp folders=%d last=%s", folders,
                       temp.count ? temp.folders[temp.count - 1] : "-");
        }
        /* ⚠ Not setenv(): the title and ntdll.prx each have a private
         * environ on the PS4, so only extra[] (pw_ps4_setenv) reaches Wine
         * (archive 0039/0070/0073). */
        if (PW_WINE64_WAIT_WATCHDOG)
            extra[config.extra_env_count++] = (PwWineStartEnv){ "WINE_PS5_WAIT_WATCHDOG", "1" };
        if (PW_WINE64_HEAP_FLEXIBLE) {
            extra[config.extra_env_count++] = (PwWineStartEnv){ "WINE_PS5_HEAP_FLEXIBLE", "1" };
            PS5LOG_LOG("PW_WINE64 heap_direct=0 (anonymous mmap control)");
        }
        if (PW_WINE64_SERVER_DIRECT_OFF) {
            extra[config.extra_env_count++] = (PwWineStartEnv){ "WINE_PS5_SERVER_DIRECT", "0" };
            PS5LOG_LOG("PW_WINE64 server_direct=0 (regular server thread)");
        }
#ifdef __PS4__
        {
            /* Wine's NSI device does not exist here, so iphlpapi (series
             * 1064, archive 0989) builds its Ethernet adapter from this
             * snapshot of the console's IPv4 configuration:
             * address,netmask,gateway,dns1,dns2,mtu. Without it iphlpapi
             * falls back to loopback only (archive 0979). */
            extern int pw_ps4_netctl_config(char *buffer, size_t size);
            static char netcfg[160];
            int net = pw_ps4_netctl_config(netcfg, sizeof(netcfg));
            if (net == 0)
                extra[config.extra_env_count++] = (PwWineStartEnv){ "WINE_PS4_NETCFG", netcfg };
            PS5LOG_LOG("PW_WINE64 netcfg status=%d config=%s", net, net == 0 ? netcfg : "-");
        }
#endif
        /* [application] arguments follow the executable in Wine's argv. */
        int words = pw_wine_launch_split(game->app.arguments, argument_words,
                                         sizeof(argument_words), wine_argv + 2,
                                         PW_WINE_LAUNCH_WORDS);
        if (words > 0) config.argc = 2 + words;
        if (words < 0) PS5LOG_LOG("PW_WINE64 arguments refused: %s", game->app.arguments);
        else if (words) PS5LOG_LOG("PW_WINE64 arguments words=%d line=%s", words, game->app.arguments);
    }

    for (size_t i = 0; i < sizeof(runtime_roots) / sizeof(runtime_roots[0]); i++) {
        struct stat st;
        snprintf(ntdll_dir, sizeof(ntdll_dir), "%s" PW_WINE64_RUNTIME, runtime_roots[i]);
        snprintf(ntdll_path, sizeof(ntdll_path), "%s/ntdll.prx", ntdll_dir);
        if (stat(ntdll_path, &st) == 0) break;
        PS5LOG_LOG("PW_WINE64 runtime not at %s", ntdll_dir);
    }
    PS5LOG_LOG("PW_WINE64 ntdll=%s prefix=%s exe=%s", config.ntdll_path, config.prefix,
               launch.executable);
#ifdef __PS4__
    /* ⚠ NOT ON PS4 (archive 0005). capture_fd() closes the descriptor first,
     * and on this kernel the socket pair does not land on it and dup2 onto
     * fd 1 or 2 is EPERM: every console run logs fd2_capture=failed and
     * fd1_capture=failed status=-3 and is left with fds 1 and 2 CLOSED, so a
     * later open() can take those numbers and receive stray stdio writes.
     * Wine's output reaches the log through __wine_ps5_set_output_sink. */
    PS5LOG_LOG("PW_WINE64 fd_capture=skipped reason=dup2-onto-1-or-2-is-EPERM");
#else
    {
        static PwFdForward forward_stderr = { -1, "WINESERVER" }, forward_stdout = { -1, "STDOUT" };
        status = capture_fd(2, &forward_stderr);
        if (status != 0) PS5LOG_LOG("PW_WINE64 fd2_capture=failed status=%d", status);
        status = capture_fd(1, &forward_stdout);
        if (status != 0) PS5LOG_LOG("PW_WINE64 fd1_capture=failed status=%d", status);
    }
#endif

    status = pw_wine_start_load(&start, &config, &ops);
    PS5LOG_LOG("PW_WINE64 load status=%d stage=%d module=0x%x segments=%u module_start=%d "
               "adopted=%d stats=%d", status, start.stage, (unsigned)start.module,
               start.segment_count, start.module_start_result, start.adopted != NULL,
               start.virtual_stats != NULL);
    /* The segment table is what every later record is measured against:
     * deep-log it once, here, so a fault's ntdll offset survives in the
     * same file as the table that decodes it. */
    for (uint32_t i = 0; i < start.segment_count; i++)
        pw_diagnostics_deep_log("PW_WINE64 ntdll_segment[%u] base=%p size=0x%x protection=0x%x",
                                i, start.segments[i].address, start.segments[i].size,
                                start.segments[i].protection);
    pw_diagnostics_deep_log("PW_WINE64 load status=%d stage=%d descriptor=%p wine_main=%p "
                            "module_start=%d",
                            status, start.stage, (const void *)start.descriptor,
                            (const void *)start.wine_main, start.module_start_result);
    install_early_fault_report(&start);
    start_startup_heartbeat();
    start_alice_hashpatch_inner();
    if (status == PW_OK)
        wine_dlsym_fn = (void *(*)(void *, const char *))(uintptr_t)pw_prx_lookup(start.descriptor, "dlsym");
    atexit(on_exit_report);
    if (status == PW_OK) {
        void (*set_sink)(void (*)(const char *, size_t)) = (void (*)(void (*)(const char *, size_t)))
            (uintptr_t)pw_prx_lookup(start.descriptor, "__wine_ps5_set_output_sink");
        PS5LOG_LOG("PW_WINE64 output_sink=%d", set_sink != NULL);
        if (set_sink) set_sink(wine_output_sink);
        void (*set_present)(PwWinePresentSink, void *) = (void (*)(PwWinePresentSink, void *))
            (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_set_present_sink");
        post_input = (int (*)(const PwWineInput *))
            (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_post_input");
        /* xinput mode: the DualSense is also the game's XInput controller
         * 0, read by Wine's xinput (patch 0470); bindings still apply. */
        if (game_input.mode == PW_GAME_INPUT_XINPUT) {
            set_pad = (void (*)(const PwWinePad *))
                (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_set_pad");
            rumble = (int (*)(uint32_t *, uint32_t *))
                (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_rumble");
            /* A player2 preset gives the second user keys instead (#427),
             * so its pad never drives a controller as well. */
            if (!player2) {
                set_pad_at = (void (*)(uint32_t, const PwWinePad *))
                    (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_set_pad_at");
                rumble_at = (int (*)(uint32_t, uint32_t *, uint32_t *))
                    (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_rumble_at");
                pads_wanted = (uint32_t (*)(void))
                    (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_pads_wanted");
                /* Without the controllers the game asked for, no players. */
                if (!pads_wanted) set_pad_at = NULL;
            }
        }
        if (game && game->display.menu) {
            set_menu = (void (*)(const struct pw_title_menu *))
                (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_set_menu");
            PS5LOG_LOG("PW_WINE64 menu=%s", set_menu ? "l3+r3" : "unavailable");
        }
        video_status = pw_videoout_ps5_open(&video);
        pad_status = pw_pad_ps5_platform_ops(&pad_ops);
        if (pad_status == PW_OK)
            pad_status = pw_pad_ps5_open(&pad, &pad_ops, pad_open_map,
                                         sizeof(pad_open_map) / sizeof(pad_open_map[0]));
        pw_pad_players_init(&players);
        if (player2 && pad_status == PW_OK)
            pad2_status = pw_pad_ps5_open_other(&pad2, &pad, -1, pad_open_map,
                                                sizeof(pad_open_map) / sizeof(pad_open_map[0]));
        /* A USB keyboard and mouse, the foreground user's, as the pad's. */
        if (post_input) {
            int32_t user = pad_status == PW_OK ? pad.user_id : -1;
            if (user < 0 && pw_pad_ps5_platform_ops(&pad_ops) == PW_OK) {
                (void)pad_ops.user_initialize(NULL);
                (void)pad_ops.foreground_user(&user);
            }
            hid_status = pw_hid_ps5_open(&hid, pw_hid_ps5_system_ops(hid_log), user);
            /* The same user's on-screen keyboard: the system shows its
             * dialog over the game and the title types what comes back. */
            osk_status = pw_osk_ps5_open(&osk_ps5, pw_osk_ps5_system_ops(osk_log), user);
            game_menu.keyboard = osk_status == PW_OK;
        }
        {
            uint8_t *storage = mmap(NULL, 2u * PW_WINE64_MAX_FRAME, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANON, -1, 0);
            if (storage != MAP_FAILED &&
                pw_wine_frame_box_init(&frames, storage, PW_WINE64_MAX_FRAME) == 0) {
                frame_shown = storage + PW_WINE64_MAX_FRAME;
                if (set_present) set_present(wine_present, NULL);
            }
        }
        {
            void (*set_release)(PwWineDisplayRelease, void *) = (void (*)(PwWineDisplayRelease, void *))
                (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_set_display_release");
            if (set_release) set_release(wine_release_display, NULL);
        }
        PS5LOG_LOG("PW_WINE64 display present_sink=%d frames=%d post_input=%d xinput=%d video=%s "
                   "pad=%s hid=%s osk=%s", set_present != NULL, frame_shown != NULL, post_input != NULL,
                   set_pad != NULL,
                   pw_result_name(video_status),
                   pw_result_name(pad_status), pw_result_name(hid_status),
                   pw_result_name(osk_status));
        if (player2)
            PS5LOG_LOG("PW_WINE64 pad2 status=%s user=%d", pw_result_name(pad2_status),
                       (int)pad2.user_id);
        {
            void (*set_audio)(PwWineAudioSink, void *) = (void (*)(PwWineAudioSink, void *))
                (uintptr_t)pw_prx_lookup(start.descriptor, "pw_wine_set_audio_sink");
            int audio_status = set_audio ? pw_audio_ps5_platform_ops(&audio_ops) : PW_ERR_NOT_FOUND;
            if (audio_status == PW_OK) audio_status = pw_audio_ps5_open_port(&audio_ops, &audio_port);
            if (audio_status == PW_OK) set_audio(wine_audio, NULL);
            PS5LOG_LOG("PW_WINE64 audio sink=%d port=%d status=%s", set_audio != NULL, audio_port,
                       pw_result_name(audio_status));
        }
        /* The game starts in its profile's working directory. A title
         * cannot chdir, so ntdll keeps a logical one (wine/ps5/pw_wine_cwd.h),
         * which Wine reads as the process's current directory. */
        if (game && game->app.working_directory[0]) {
            int (*set_cwd)(const char *) = (int (*)(const char *))
                (uintptr_t)pw_prx_lookup(start.descriptor, "pw_cwd_set");
            char host_dir[PW_WINE_LIBRARY_PATH + PW_APP_ID_CAPACITY + PW_APP_PATH_CAPACITY];
            int mapped = pw_wine_launch_host_dir(prefix, game->app.working_directory, host_dir,
                                                 sizeof(host_dir));
            int cwd_status = set_cwd && mapped == 0 ? set_cwd(host_dir) : -1;
            PS5LOG_LOG("PW_WINE64 cwd=%s host=%s status=%d", game->app.working_directory,
                       mapped == 0 ? host_dir : "-", cwd_status);
        }
        /* N280_NAME_BEGIN: every game phase obtains a compatible local or
         * persisted/entered per-user name, or stays on an explicit setup page.
         * Never start Wine with a silent empty game-mode override. */
        memset(&blur_display_name, 0, sizeof(blur_display_name));
        blur_display_name.user_id=-1;
        /* This is already the game phase. Maintenance only holds the
         * pre-launch chooser; every launched profile uses the same name. */
        (void)pw_blur_name_from_orbis(NULL,0,&blur_display_name);
        direct_player_name_setup(&blur_display_name,&osk_ps5,&video,video_status,0);
        if (pw_blur_name_export(extra,&config.extra_env_count,
                                sizeof(extra)/sizeof(extra[0]),blur_display_name.utf8))
            status=PW_ERR_PRECONDITION;
        else {
            /* The PS4 DXVK enables frame generation by default; the artefacts
             * in cutscenes and camera moves come from it. The profile parser
             * rejects a manual DXVK_HUD, so these go straight into the env. */
            if (0) {
                extra[config.extra_env_count++] = (PwWineStartEnv){ "DXVK_PS4_FRAMEGEN", "2" };
                extra[config.extra_env_count++] = (PwWineStartEnv){ "DXVK_PS4_FPS_HUD", "1" };
                extra[config.extra_env_count++] = (PwWineStartEnv){ "DXVK_HUD", "fps,frametimes,memory,devinfo" };
                extra[config.extra_env_count++] = (PwWineStartEnv){ "DXVK_PS4_FPS_LOG", "1" };
                extra[config.extra_env_count++] = (PwWineStartEnv){ "DXVK_FRAME_RATE", "0" };
            }
            /* reh17: find the fd field of the stderr FILE object by comparing
             * it with a control fopen'd FILE (freopen fails EPERM on the
             * reserved fd 2, reh16), and if exactly one u32 word is 2 in
             * stderr and fileno(control) in the control, poke it: from then
             * every fprintf(stderr) in the process (the in-process server's
             * watchdog snapshots included) lands in the watchdog log. */
            {
                FILE *ctl = fopen("/data/prospero-win/logs/wine-watchdog.log", "w");
                int ctlfd = ctl ? fileno(ctl) : -1;
                PS5LOG_LOG("PW_WINE64 reh17 ctl=%p fileno=%d stderr_fileno=%d", (void *)ctl, ctlfd, fileno(stderr));
                if (ctl) {
                    const unsigned int *a = (const unsigned int *)stderr, *b = (const unsigned int *)ctl;
                    unsigned int w; int cand = -1, ncand = 0;
                    for (w = 0; w < 32; w++) {
                        if (a[w] == 2 && b[w] == (unsigned int)ctlfd) { cand = (int)w * 4; ncand++; }
                        if (a[w] == 2 || b[w] == (unsigned int)ctlfd)
                            PS5LOG_LOG("PW_WINE64 reh17 word[%u] off=%u stderr=%08x ctl=%08x", w, w * 4, a[w], b[w]);
                    }
                    PS5LOG_LOG("PW_WINE64 reh17 candidates=%d off=%d", ncand, cand);
                    if (ncand == 1) {
                        *(unsigned int *)((char *)stderr + cand) = (unsigned int)ctlfd;
                        setvbuf(stderr, NULL, _IOLBF, 0);
                        {
                            int fw = fprintf(stderr, "reh17 poke marker off=%d ctlfd=%d\n", cand, ctlfd);
                            int ff = fflush(stderr);
                            PS5LOG_LOG("PW_WINE64 reh17 poked off=%d fprintf=%d fflush=%d fileno=%d", cand, fw, ff, fileno(stderr));
                        }
                    }
                }
            }
            setenv("WINE_PS5_WAIT_WATCHDOG", "1", 1); /* reh13/14 watchdog on */
            status=pw_wine_start_environment(&start,&config,&ops);
        }
        PS5LOG_LOG("PW_WINE64 display_name source=%s bytes=%u default_only=1",
                   blur_display_name.source==PW_BLUR_NAME_LOCAL?"local-ps4":"saved-or-entered",
                   (unsigned)blur_display_name.bytes);
        /* N280_NAME_END */
        PS5LOG_LOG("PW_WINE64 environment status=%d", status);
    }
#ifdef PW_RELOCATABLE_WINE
    if (status == PW_OK) {
        if (game) {
            int release_status = pw_relocated_wine_release_eboot();
            PS5LOG_LOG("PW_WINE64 relocatable eboot release status=%d", release_status);
            if (release_status) status = PW_ERR_STATE;
        }
    }
#endif
    if (status == PW_OK) {
        /* __wine_main runs on its own thread and never returns; if the
         * process dies before this line's pair is written, the deep log
         * says the death came from inside Wine's Unix start, not setup. */
        pw_diagnostics_deep_log("PW_WINE64 run begin env=%u argc=%d argv0=%s argv1=%s",
                                config.extra_env_count, config.argc,
                                config.argv && config.argv[0] ? config.argv[0] : "-",
                                config.argv && config.argv[1] ? config.argv[1] : "-");
        status = pw_wine_start_run(&start, &config, &ops);
        pw_diagnostics_deep_log("PW_WINE64 run returned status=%d stage=%d", status, start.stage);
        PS5LOG_LOG("PW_WINE64 run status=%d", status);
    } else {
        pw_diagnostics_deep_log("PW_WINE64 run skipped status=%d stage=%d", status, start.stage);
    }
#if PW_WINE64_SCRIPT
    const uint64_t script_start_ns = now_ns();
    script_keys_load(library_root);
    script_input_load(library_root);
    if (script_input.pad_events && !set_pad)
        PS5LOG_LOG("PW_WINE64 script pad events ignored: the profile's [input] mode is not xinput");
#endif
    for (uint64_t tick = 1; status == PW_OK; tick++) {
        uint64_t now = now_ns();
        pw_diagnostics_tick(now);
        perf_report(now);
        if (tick % (5u * PW_WINE64_TICKS_PER_S) == 0) alice_settings(prefix, 1);
        PwPresentView view;
        /* +4 stick transitions (keyboard_stick) and +1 pointer move. */
        PwWineInput events[2 * PW_GAME_BUTTON_COUNT + 5];
        int presented = 0;

        /* The USB keyboard and mouse; one plugged in later is found by a
         * retry every few seconds. */
        if (post_input && hid.ops.load_module) {
            PwHidPs5Poll poll;
            PwWineInput input;
            /* While the console's keyboard is up the USB keyboard writes
             * into it: its keys and the mouse's motion and clicks are not
             * the game's then, or the line would reach the game twice.
             * Releases still are, so nothing stays held. */
            int dialog = osk_ps5.showing;

            if (hid_status != PW_OK && tick % (5 * PW_WINE64_TICKS_PER_S) == 0)
                hid_status = pw_hid_ps5_retry(&hid);
            pw_hid_ps5_poll(&hid, &poll);
            /* Wine keeps the pointer's position; the title sends motion. */
            if ((poll.dx || poll.dy) && !dialog) {
                input = (PwWineInput){ PW_WINE_INPUT_MOUSE_MOVE, 0, poll.dx, poll.dy, 0 };
                if (post_input(&input) == 0) posted++;
                else refused++;
            }
            if (poll.wheel) {
                input = (PwWineInput){ PW_WINE_INPUT_MOUSE_WHEEL, 0, poll.wheel, 0, 0 };
                if (post_input(&input) == 0) posted++;
                else refused++;
            }
            for (size_t i = 0; i < poll.count; i++) {
                if (dialog && poll.events[i].down) continue;
                input = (PwWineInput){ poll.events[i].kind == PW_HID_EVENT_KEY ? PW_WINE_INPUT_KEY :
                                       PW_WINE_INPUT_MOUSE_BUTTON, poll.events[i].code, 0, 0,
                                       poll.events[i].down };
                if (post_input(&input) == 0) posted++;
                else refused++;
            }
        }
#if PW_WINE64_SCRIPT
        while (post_input && script_key_next < script_key_count &&
               now - script_start_ns >= script_keys[script_key_next].at_ns) {
            PwWineInput press = { PW_WINE_INPUT_KEY, script_keys[script_key_next].vk, 0, 0, 1 };
            PwWineInput release = press;
            release.down = 0;
            int pressed = post_input(&press), released = post_input(&release);
            PS5LOG_LOG("PW_WINE64 script key=%#x status=%d/%d", (unsigned)press.code, pressed, released);
            script_key_next++;
        }
        if (post_input && script_input_next < script_input.count) {
            uint16_t pad_changed = 0; /* a button changes at most once a frame */

            if (!script_input_start_ns && tick % (PW_WINE64_TICKS_PER_S / 2) == 0) script_input_poll_sync(now);
            while (script_input_start_ns && script_input_next < script_input.count &&
                   now - script_input_start_ns >= (uint64_t)script_input.events[script_input_next].at_ms * 1000000u) {
                const PwScriptInputEvent *event = &script_input.events[script_input_next];
                uint16_t held = script_pad.buttons;
                int pad_event = pw_script_pad_apply(&script_pad, event, &pad_changed);

                if (pad_event < 0) break; /* next frame, after the game saw this one */
                script_input_next++;
                if (pad_event) {
                    if (held != script_pad.buttons)
                        PS5LOG_LOG("PW_WINE64 script pad buttons=%#x at_ms=%u", (unsigned)script_pad.buttons,
                                   (unsigned)event->at_ms);
                } else {
                    PwWineInput input = { event->kind == PW_SCRIPT_INPUT_KEY ? PW_WINE_INPUT_KEY :
                                          event->kind == PW_SCRIPT_INPUT_BUTTON ? PW_WINE_INPUT_MOUSE_BUTTON :
                                          PW_WINE_INPUT_MOUSE_MOVE, event->code, event->dx, event->dy, event->down };
                    if (post_input(&input) == 0) posted++;
                    else refused++;
                }
                if (script_input_next == script_input.count || script_input_next % 2000 == 0)
                    PS5LOG_LOG("PW_WINE64 script input replayed=%u of %u", (unsigned)script_input_next,
                               (unsigned)script_input.count);
            }
        }
#endif
        int pad_read = pad_status == PW_OK && post_input && pw_pad_ps5_read(&pad) == PW_OK;
        if (pad_read) {
            static int pad_state = -1;
            int state = pad.intercepted ? 2 : pad.core.connected ? 1 : 0;
            if (state != pad_state) {
                PS5LOG_LOG("PW_WINE64 pad state=%s", state == 2 ? "system" : state ? "connected" : "disconnected");
                pad_state = state;
            }
        }
        /* The menu and the on-screen keyboard take the pad in turn while
         * they are open: the game then sees it idle, and the buttons that
         * closed them stay theirs until they are let go. Closing the game
         * below still reads the real pad. */
        const PwPadPs5 *seen = &pad;
        int menu_open = 0;
        if (pad_read && (set_menu || osk_status == PW_OK)) {
            uint32_t held = pad.core.previous_buttons, pressed = pad.core.pressed_edges,
                     released = pad.core.released_edges;
            int neutral = 0;

            if (set_menu) {
                struct pw_title_menu shown;
                PwGameMenuView view;

                pw_game_menu_tick(&game_menu, held, pressed, released, &shown, &view);
                set_menu(&shown);
                menu_open = shown.open != 0;
                held = view.held;
                pressed = view.pressed;
                released = view.released;
                neutral = view.neutral;
                if (view.action == PW_GAME_MENU_ACTION_KEYBOARD && osk_status == PW_OK)
                    pw_osk_open(&osk);
            }
            if (osk_status == PW_OK) {
                PwOskView view;

                /* reh37: triangulo = teclado del sistema SOLO en la
                 * pantalla de crear perfil (sin perfiles guardados).
                 * Se abre el dialogo y el bit se quita de la vista del
                 * juego este tick; fuera de esa pantalla no se toca. */
                if ((pressed & 0x1000u) && alice_profile_screen_active()) {
                    pw_osk_open(&osk);
                    held &= ~0x1000u;
                    pressed &= ~0x1000u;
                    PS5LOG_LOG("PW_WINE64 osk triangulo abre teclado (pantalla de perfil)");
                }
                neutral |= pw_osk_tick(&osk, held, pressed, released, pad.touch_fingers >= 2, &view);
                held = view.held;
                pressed = view.pressed;
                released = view.released;
            }
            game_pad = pad;
            game_pad.core.previous_buttons = held;
            game_pad.core.pressed_edges = pressed;
            game_pad.core.released_edges = released;
            if (neutral) {
                game_pad.left_stick.x = game_pad.left_stick.y = 0x80;
                game_pad.right_stick.x = game_pad.right_stick.y = 0x80;
                game_pad.l2 = game_pad.r2 = 0;
            }
            seen = &game_pad;
        }
        /* XInput controller 0: the DualSense, and in a script build the
         * macro's controller added to it, every frame, so a scripted press
         * stays down until its release. */
        int remote_action = pw_rc_poll(&remote, now);
        int remote_blocked = menu_open || (pad_read && pad.intercepted) || osk_ps5.showing;
        if (remote_action == PW_RC_PAD && (!set_pad || remote_blocked)) {
            pw_rc_release(&remote);
            (void)pw_rc_ack(&remote, !set_pad ? "no_xinput_sink" : "intercepted");
        } else if (remote_action == PW_RC_CLOSE && !post_input) {
            (void)pw_rc_ack(&remote, "no_input_sink");
            remote_action = PW_RC_NONE;
        }
        if (remote_blocked) pw_rc_release(&remote);
        if (set_pad) {
            PwWinePad state;
            int connected = pw_wine_game_pad(pad_read ? seen : NULL, &state), scripted = 0;
#if PW_WINE64_SCRIPT
            scripted = script_input.pad_events != 0;
            connected = pw_wine_script_pad(&state, connected, &script_pad, scripted);
#endif
            int remote_held = remote.expires != 0;
            if (remote_held) {
                if (!connected) memset(&state, 0, sizeof(state));
                state.connected = 1; connected = 1;
                state.buttons |= (uint16_t)remote.buttons;
                if (remote.lt > state.left_trigger) state.left_trigger = (uint8_t)remote.lt;
                if (remote.rt > state.right_trigger) state.right_trigger = (uint8_t)remote.rt;
                if (remote.lx || remote.ly) { state.thumb_lx=(int16_t)remote.lx; state.thumb_ly=(int16_t)remote.ly; }
                if (remote.rx || remote.ry) { state.thumb_rx=(int16_t)remote.rx; state.thumb_ry=(int16_t)remote.ry; }
            }
            if (pad_read || scripted || remote_held || remote_fed) set_pad(connected ? &state : NULL);
            remote_fed = remote_held;
        }
        if ((remote_action == PW_RC_PAD && set_pad && !remote_blocked) || remote_action == PW_RC_RELEASE) {
            /* This receipt follows the void native sink call, not merely parsing. */
            if (!pw_rc_ack(&remote, "accepted")) {
                pw_rc_release(&remote);
                if (set_pad) {
                    PwWinePad physical;
                    int connected = pw_wine_game_pad(pad_read ? seen : NULL, &physical);
#if PW_WINE64_SCRIPT
                    connected = pw_wine_script_pad(&physical, connected, &script_pad, script_input.pad_events != 0);
#endif
                    set_pad(connected ? &physical : NULL);
                }
                remote_fed = 0;
            } else PS5LOG_LOG("PW_CONTROL session=%s seq=%u action=%d submitted=1", remote.session, remote.seq, remote_action);
        }
        /* XInput controllers 1..3: the other signed-in users' DualSenses,
         * each with its own rumble, once the game has asked xinput for one
         * of them; the sink is asked once a second until then. A user who
         * signs in during the game is found within two seconds. Only an
         * open slot is fed; one that closes reads as disconnected once.
         * While the menu is open they read idle, as controller 0 does. */
        if (set_pad_at && pad_status == PW_OK && !players_from && tick % PW_WINE64_TICKS_PER_S == 0) {
            uint32_t wanted = pads_wanted();
            if (wanted & 0xeu) {
                PS5LOG_LOG("PW_WINE64 players wanted=%#x", (unsigned)wanted);
                players_from = tick;
            }
        }
        if (players_from) {
            if (tick == players_from || tick % (2 * PW_WINE64_TICKS_PER_S) == 0) {
                int open = pw_pad_players_scan(&players, &pad);
                if (open != players_open || tick == players_from) PS5LOG_LOG("PW_WINE64 players=%d", open);
                /* sceUserServiceGetLoginUserIdList ran on this, the frame thread. */
                if (players.login_ns > 1000000u)
                    PS5LOG_LOG("PW_WINE64 players login_users_us=%u", (unsigned)(players.login_ns / 1000u));
                players_open = open;
            }
            for (uint32_t i = 0; i < PW_PAD_PLAYERS; i++) {
                PwPadPs5 *player = &players.slot[i];
                PwPadPs5 idle;
                PwWinePad state;
                uint32_t left, right;
                if (!player->opened) {
                    if (players_fed[i]) set_pad_at(i + 1, NULL);
                    players_fed[i] = 0;
                    continue;
                }
                const PwPadPs5 *read = pw_pad_ps5_read(player) == PW_OK ? player : NULL;
                if (read && menu_open) {
                    idle = *player;
                    idle.core.previous_buttons = idle.core.pressed_edges = idle.core.released_edges = 0;
                    idle.left_stick.x = idle.left_stick.y = 0x80;
                    idle.right_stick.x = idle.right_stick.y = 0x80;
                    idle.l2 = idle.r2 = 0;
                    read = &idle;
                }
                set_pad_at(i + 1, pw_wine_game_pad(read, &state) ? &state : NULL);
                players_fed[i] = 1;
                if (rumble_at && rumble_at(i + 1, &left, &right) == 1)
                    (void)pw_pad_ps5_vibrate(player, (uint8_t)((left >> 8) * game_input.rumble / PW_GAME_RUMBLE_MAX),
                                             (uint8_t)((right >> 8) * game_input.rumble / PW_GAME_RUMBLE_MAX));
            }
        }
        if (pad_read) {
            size_t count = pw_wine_game_inputs(&game_input, seen->core.pressed_edges,
                                               seen->core.released_edges, events,
                                               sizeof(events) / sizeof(events[0]) - 5);
            /* [input] keyboard_stick: one stick drives the four direction
             * keys (WASD by default), for games that cannot use a stick axis. */
            const PwPadPs5Stick *key_stick = NULL;
            if (game_input.keyboard_stick != PW_GAME_STICK_NONE)
                key_stick = game_input.keyboard_stick == PW_GAME_STICK_LEFT ?
                            &seen->left_stick : &seen->right_stick;
            size_t before_stick = count;
            count += pw_wine_keyboard_stick_step(&game_input,
                                                 key_stick ? key_stick->x : 0x80,
                                                 key_stick ? key_stick->y : 0x80,
                                                 key_stick != NULL, &keyboard_stick_state,
                                                 &events[count],
                                                 sizeof(events) / sizeof(events[0]) - count - 1);
            /* Bounded: the first 40 deflections or emitted transitions. Says
             * whether the setting is live, whether stick values arrive, and
             * whether the step turned them into keys. */
            {
                static unsigned stick_logs, stick_frames;
                int deflected = key_stick && (key_stick->x < 0x60 || key_stick->x > 0xa0 ||
                                              key_stick->y < 0x60 || key_stick->y > 0xa0);
                /* 1049: also sample unconditionally -- the first 10 frames and
                 * every 120th after -- so a silent run still says whether the
                 * setting is live and what the axes actually read. */
                int sampled = stick_frames < 10 || stick_frames % 120 == 0;
                stick_frames++;
                if ((deflected || count != before_stick || sampled) && stick_logs < 60) {
                    stick_logs++;
                    PS5LOG_LOG("PW_WINE64 stick n=%u setting=%d x=%#x y=%#x dead=%u held=%#x events=%u",
                               stick_logs, (int)game_input.keyboard_stick,
                               key_stick ? key_stick->x : 0x80, key_stick ? key_stick->y : 0x80,
                               (unsigned)game_input.stick_deadzone,
                               (unsigned)keyboard_stick_state.held,
                               (unsigned)(count - before_stick));
                }
            }
            if (game_input.mouse == PW_GAME_STICK_TOUCHPAD) {
                count += (size_t)pw_wine_touch_pointer_step(&pointer, pad.finger_down != 0,
                                                            pad.finger_x, pad.finger_y,
                                                            game_input.mouse_speed, &events[count]);
            } else if (game_input.mouse != PW_GAME_STICK_NONE) {
                const PwPadPs5Stick *stick = game_input.mouse == PW_GAME_STICK_LEFT ?
                                             &seen->left_stick : &seen->right_stick;
                count += (size_t)pw_wine_pointer_step(&pointer, stick->x, stick->y,
                                                      game_input.mouse_speed,
                                                      PW_WINE64_TICK_US, &events[count]);
            }
            for (size_t i = 0; i < count; i++) {
                if (post_input(&events[i]) == 0) posted++;
                else refused++;
            }
            /* The rumble the game asked for: XInput's left motor is the
             * DualSense's large one, speeds 0..65535 become 0..255, scaled
             * by the profile's [input] rumble (the triggers follow them). */
            uint32_t left, right;
            if (rumble && rumble(&left, &right) == 1) {
                int vibrate = pw_pad_ps5_vibrate(&pad, (uint8_t)((left >> 8) * game_input.rumble / PW_GAME_RUMBLE_MAX),
                                                 (uint8_t)((right >> 8) * game_input.rumble / PW_GAME_RUMBLE_MAX));
                if (!vibrations++ || vibrate != PW_OK)
                    PS5LOG_LOG("PW_WINE64 rumble left=%u right=%u scale=%u status=%s rc=%d trigger_rc=%d",
                               (unsigned)left, (unsigned)right, (unsigned)game_input.rumble,
                               pw_result_name(vibrate), pad.vibration_rc, pad.trigger_rc);
            }
        } else if (keyboard_stick_state.held && post_input) {
            /* The pad stopped reporting with directions held: release them
             * so the game is not left walking into a wall. */
            size_t count = pw_wine_keyboard_stick_step(&game_input, 0x80, 0x80, 0,
                                                       &keyboard_stick_state, events,
                                                       sizeof(events) / sizeof(events[0]));
            for (size_t j = 0; j < count; j++) {
                if (post_input(&events[j]) == 0) posted++;
                else refused++;
            }
        } else if (keyboard_stick_state.held && post_input) {
            /* The pad stopped reporting with directions held: release them
             * so the game is not left walking into a wall. */
            size_t count = pw_wine_keyboard_stick_step(&game_input, 0x80, 0x80, 0,
                                                       &keyboard_stick_state, events,
                                                       sizeof(events) / sizeof(events[0]));
            for (size_t j = 0; j < count; j++) {
                if (post_input(&events[j]) == 0) posted++;
                else refused++;
            }
        }
        /* Automatic first-run name: no dialog is shown, the accepted line
         * goes straight into the OSK key queue and is typed with Enter. */
        if (auto_name && !auto_name_done && post_input && osk_status == PW_OK &&
            tick >= 8u * PW_WINE64_TICKS_PER_S) {
            pw_osk_open(&osk);
            pw_osk_opened(&osk, 1);
            pw_osk_finished(&osk, "Alice");
            auto_name_done = 1;
            PS5LOG_LOG("PW_WINE64 auto name typed=Alice tick=%llu", (unsigned long long)tick);
            pw_diagnostics_deep_log("PW_WINE64 auto name typed=Alice tick=%llu",
                                    (unsigned long long)tick);
        }
        /* The console's own keyboard: the two-finger click or the menu's
         * entry asks the system for its dialog, which it draws over the
         * game and drives itself; the accepted line is then typed into the
         * game, each key held for a tick, with Enter after it. */
        if (osk_status == PW_OK && post_input) {
            char typed[PW_OSK_TEXT];
            PwOskKey osk_keys[PW_OSK_KEYS_PER_TICK];
            size_t count;

            if (pw_osk_request(&osk))
                pw_osk_opened(&osk, pw_osk_ps5_show(&osk_ps5,
                                                    game ? game->app.name : NULL) == PW_OK);
            if (osk_ps5.showing) {
                int ended = pw_osk_ps5_poll(&osk_ps5, typed, sizeof(typed));
                if (ended) pw_osk_finished(&osk, ended == 1 ? typed : NULL);
            }
            count = pw_osk_keys(&osk, osk_keys, sizeof(osk_keys) / sizeof(osk_keys[0]));
            for (size_t i = 0; i < count; i++) {
                PwWineInput input = { PW_WINE_INPUT_KEY, osk_keys[i].vk, 0, 0, osk_keys[i].down };
                if (post_input(&input) == 0) posted++;
                else refused++;
            }
        }
        /* The second player's pad: keys only, through its own preset, read
         * whether or not the first pad's read worked. A user who signs in
         * later is found by a retry every few seconds; a pick that shows no
         * controller for that long, or loses it, is closed and the next
         * signed-in user tried. Closing the game and rumble stay the first
         * pad's. */
        if (player2 && post_input) {
            const uint64_t retry = 3 * PW_WINE64_TICKS_PER_S;
            if (pad2_status == PW_OK && pw_pad_ps5_read(&pad2) == PW_OK) {
                if (pad2.core.connected) pad2_seen = tick;
                size_t count2 = pw_wine_game_inputs(&game_input2, pad2.core.pressed_edges,
                                                    pad2.core.released_edges, events,
                                                    sizeof(events) / sizeof(events[0]) - 1);
                for (size_t i = 0; i < count2; i++) {
                    if (post_input(&events[i]) == 0) posted++;
                    else refused++;
                }
            }
            int32_t after = -1;
            if (pad2_status == PW_OK && !pad2.core.connected && tick - pad2_seen >= retry) {
                after = pad2.user_id;
                (void)pw_pad_ps5_close(&pad2);
                pad2_status = PW_ERR_NOT_FOUND;
            }
            if (pad2_status != PW_OK && pad2_status != PW_ERR_UNSUPPORTED &&
                (after >= 0 || tick % retry == 0)) {
                pad2_status = pw_pad_ps5_open_other(&pad2, &pad, after, pad_open_map,
                                                    sizeof(pad_open_map) / sizeof(pad_open_map[0]));
                pad2_seen = tick;
                if (pad2_status == PW_OK && pad2.user_id != after)
                    PS5LOG_LOG("PW_WINE64 pad2 status=%s user=%d", pw_result_name(pad2_status),
                               (int)pad2.user_id);
            }
        }
        if (__atomic_load_n(&display_request, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&display_closed, __ATOMIC_RELAXED)) {
            int closed = video_status == PW_OK ? pw_videoout_ps5_close(&video) : PW_OK;
            video_status = PW_ERR_STATE;
            __atomic_store_n(&display_closed, 1, __ATOMIC_RELEASE);
            PS5LOG_LOG("PW_WINE64 display released to vulkan close=%s shown=%llu",
                       pw_result_name(closed), (unsigned long long)shown);
        }
        if (video_status == PW_OK && frame_shown) {
            PwPresentFrame spinner;
            const PwPresentFrame *next;

            if (pw_wine_frame_box_take(&frames, &shown_sequence, frame_shown, PW_WINE64_MAX_FRAME,
                                       &view) == 1 && loading_admits(&loading, &view)) {
                if (show_scaled(&video, &view, scaling) == PW_OK) {
                    shown++;          /* present waits for the vblank */
                    perf_frame(now);
                    presented = 1;
                }
            } else if ((next = loading_frame(&loading, now, loading_started, &spinner)) &&
                       pw_videoout_ps5_present_scaled(&video, next, PW_PRESENT_SCALE_FIT, 0) == PW_OK) {
                presented = 1;
            }
        } else if (frame_shown && __atomic_load_n(&display_closed, __ATOMIC_ACQUIRE)) {
            if (!vulkan_frames.resolved) vulkan_frames_resolve(&vulkan_frames, start.descriptor);
            if (vulkan_frames_show(&vulkan_frames, &shown_sequence, scaling, &loading, now, loading_started))
                perf_frame(now);
        }
        if (!presented) usleep(PW_WINE64_TICK_US);

        /* A game's own Quit / Exit to Desktop: the in-process wineserver
         * flags when its last guest process has exited (Wine series 1053).
         * Return to the launcher instead of leaving Wine's empty desktop up
         * until the player closes the app from the PS button. The server is
         * loaded after the game starts, so resolve it lazily, about once a
         * second, through ntdll's module registry. */
        {
            static int (*guest_exit_pending)(void);
            static void *(*dl_sym)(void *, const char *);
            if (!guest_exit_pending && tick % PW_WINE64_TICKS_PER_S == 0) {
                if (!dl_sym) dl_sym = (void *(*)(void *, const char *))(uintptr_t)
                                      pw_prx_lookup(start.descriptor, "pw_wine_dl_sym");
                if (dl_sym) guest_exit_pending = (int (*)(void))(uintptr_t)
                                      dl_sym(NULL, "pw_wineserver_guest_exit_pending");
            }
            if (guest_exit_pending && guest_exit_pending()) {
                PS5LOG_LOG("PW_WINE64 guest processes ended: returning to launcher");
                restart_title(NULL, launch.cycle + 1u, "guest-exit");
            }
        }

        /* Closing: Options+Create held for PW_WINE64_CLOSE_HOLD_S, or the
         * deadline, asks the game to close with Alt+F4; Wine's exit then
         * restarts the title (on_exit_report). A game that does not close
         * is left. */
        if (pad_status == PW_OK && (pad.core.pressed_edges & PAD_CREATE) &&
            !(pad.core.previous_buttons & PAD_OPTIONS))
            PS5LOG_LOG("PW_WINE64 marker by=player tick=%llu", (unsigned long long)tick);
        if (pad_status == PW_OK && (pad.core.pressed_edges & PW_PAD_PS5_TOUCHPAD))
            PS5LOG_LOG("PW_WINE64 touchpad x=%u y=%u fingers=%u from=%s half=%s", (unsigned)pad.touch_x,
                       (unsigned)pad.touch_y, pad.touch_fingers,
                       pad.touch_from == PW_PAD_PS5_TOUCH_FROM_CLICK ? "click" :
                       pad.touch_from == PW_PAD_PS5_TOUCH_FROM_EARLIER ? "earlier" : "none",
                       pad.touch_left ? "left" : "right");
        combo_ticks = pad_status == PW_OK && (pad.core.previous_buttons & PAD_CLOSE) == PAD_CLOSE ?
                      combo_ticks + 1 : 0;
        if (remote_action == PW_RC_CLOSE && close_requested)
            (void)pw_rc_ack(&remote, "already_closing");
        if (!close_requested &&
            (remote_action == PW_RC_CLOSE || combo_ticks >= PW_WINE64_CLOSE_HOLD_S * PW_WINE64_TICKS_PER_S ||
             (PW_WINE64_SECONDS && now - started >= (uint64_t)PW_WINE64_SECONDS * 1000000000u))) {
            static const PwWineInput alt_f4[] = {
                { PW_WINE_INPUT_KEY, 0x12, 0, 0, 1 }, { PW_WINE_INPUT_KEY, 0x73, 0, 0, 1 },
                { PW_WINE_INPUT_KEY, 0x73, 0, 0, 0 }, { PW_WINE_INPUT_KEY, 0x12, 0, 0, 0 },
            };
            close_requested = now;
            if (rumble && pad_status == PW_OK) (void)pw_pad_ps5_vibrate(&pad, 0, 0);
            for (uint32_t i = 0; set_pad_at && i < PW_PAD_PLAYERS; i++)
                if (players.slot[i].opened) (void)pw_pad_ps5_vibrate(&players.slot[i], 0, 0);
            int close_post_failed = 0;
            for (size_t i = 0; post_input && i < sizeof(alt_f4) / sizeof(alt_f4[0]); i++)
                close_post_failed |= post_input(&alt_f4[i]) != 0;
            if (remote_action == PW_RC_CLOSE)
                (void)pw_rc_ack(&remote, close_post_failed ? "close_post_failed" : "accepted");
            PS5LOG_LOG("PW_WINE64 close requested by=%s", remote_action == PW_RC_CLOSE ? "remote" : combo_ticks ? "combo" : "deadline");
        }
        if (close_requested && now - close_requested >= (uint64_t)PW_WINE64_CLOSE_WAIT_S * 1000000000u) {
            PS5LOG_LOG("PW_WINE64 close timeout: leaving the game");
            pw_pad_players_close(&players);
            restart_title(NULL, launch.cycle + 1u, "close-timeout");
            break;
        }
        {
            /* Tell the system driver that this frame's command buffers have
             * all been submitted. */
            static int logged_submit_done;
            int submit_done = sceGnmSubmitDone();
            perf_frame(now);   /* one GNM submit per presented frame */
            if (!logged_submit_done || submit_done)
                PS5LOG_LOG("PW_WINE64 gnm submit_done rc=%d", submit_done);
            logged_submit_done = 1;
        }
        if (tick % 60 == 0) {
            uint64_t v[16] = { 0 };
            unsigned long long cpu_now = cpu_ms();
            unsigned long long cpu_d = hb_prev_cpu_ms ? cpu_now - hb_prev_cpu_ms : 0;
            struct stat d3st;
            unsigned long long d3size = 0, d3age;
            unsigned int stall = 0;
            hb_prev_cpu_ms = cpu_now;
            if (stat("/data/prospero-win/logs/AliceMadnessReturns_d3d9.log", &d3st) == 0) {
                d3size = (unsigned long long)d3st.st_size;
                if (d3size != hb_d3d9_size) {
                    hb_d3d9_size = d3size;
                    hb_d3d9_change_tick = tick;
                }
            }
            d3age = tick >= hb_d3d9_change_tick ? (tick - hb_d3d9_change_tick) / 60 : 0;
            if (cpu_d && cpu_d < 1900u) {
                if (++hb_stall_ticks >= 5u) stall = 1;
            } else {
                hb_stall_ticks = 0;
            }

            PS5LOG_LOG("PW_WINE64 alive tick=%llu sink_calls=%lu frames_put=%llu shown=%llu "
                       "rejected=%llu last=%ux%u inputs=%llu refused=%llu vk_shown=%llu vk_busy=%llu "
                       "cpu_ms=%llu cpu_d=%llu d3d9=%llu d3d9_age=%llu stall=%u "
                       "audio=%lu audible=%lu",
                       (unsigned long long)tick, sink_calls, (unsigned long long)frames.sequence,
                       (unsigned long long)shown, (unsigned long long)frames.rejected,
                       frames.width, frames.height, (unsigned long long)posted,
                       (unsigned long long)refused, (unsigned long long)vulkan_frames.shown,
                       (unsigned long long)vulkan_frames.busy, cpu_now, cpu_d,
                       d3size, d3age, stall, audio_grains, audio_audible);
            if (stall && !hb_stall_reported) {
                PS5LOG_LOG("PW_GAME_STALL begin tick=%llu cpu_d=%llu d3d9=%llu d3d9_age=%llu",
                           (unsigned long long)tick, cpu_d, d3size, d3age);
                /* Diagnostico: estado real de cada hilo (kernel view) dos
                 * veces, 500 ms aparte. Report-only: no sube prioridades
                 * (eso era el guard retirado en perf13). */
                if (ps4_kstate_init("alice diag") == 0) {
                    ps4_kstate_report(-1, "stall", 500);
                    /* diag6: TEB64 en mapeos host. diag5 escaneo solo la
                     * region baja del invitado (~480MB: la enumeracion se
                     * cortaba en el primer hueco) y dio c4=0: los TEB reales
                     * viven en VA alta host. Ahora: enumeracion que continua
                     * tras huecos hasta 0x10000000000, firma fuerte NtTib.Self
                     * (+0x30 == direccion del candidato) y ClientId exacto
                     * (UniqueProcess == getpid()), stack/TLS validados despues.
                     * Slots TLS 0..15 en TEB+0x1480. Cap 400M offsets. */
                    {
                        static uint64_t diag6_last_tick;
                        { /* reh20: guestteb scan re-enabled (was off since cine1212) */
                            const unsigned char *kbuf = ps4_kstate_buf();
                            int recsz = ps4_kstate_recsize();
                            int hot_tid[4] = {0,0,0,0};
                            unsigned found = 0, nmiss = 0, nmap_r = 0;
                            unsigned long long scanned = 0, cself = 0, cpid = 0, cstack = 0, ctls = 0;
                            unsigned long long pass_scanned = 0; /* reh22: per-pass budget */
                            uintptr_t addr = 0, hiaddr = 0;
                            unsigned steps = 0;
                            PwVirtualQueryInfo qi;
                            int mypid = getpid();
                            diag6_last_tick = tick;
                            if (kbuf && recsz > 0) {
                                int ot = ps4_kstate_off_tid(), op = ps4_kstate_off_pid(), os = ps4_kstate_off_stat();
                                int nrec = (int)(ps4_kstate_bufsize() / (size_t)recsz);
                                int nh = 0;
                                for (int i = 0; i < nrec && nh < 4; i++) {
                                    const unsigned char *e = kbuf + (size_t)i * recsz;
                                    int tpid = 0, ttid = 0;
                                    memcpy(&tpid, e + op, 4); memcpy(&ttid, e + ot, 4);
                                    if (tpid == mypid && (unsigned char)e[os] == 2) hot_tid[nh++] = ttid;
                                }
                            }
                            for (int pass = 0; pass < 2; pass++) { addr = 0; steps = 0; pass_scanned = 0; /* reh22: pass0 region baja primero (TEB64 ~0x7ffd8000), presupuesto por pasada */
                            while (addr < (uintptr_t)0x10000000000ULL && steps++ < 1000000 && found < 64 && pass_scanned < 300000000ull) {
                                uintptr_t base;
                                size_t span, off;
                                memset(&qi, 0, sizeof(qi));
                                if (sceKernelVirtualQuery((const void *)addr, 1, &qi, sizeof(qi)) || qi.end <= addr) {
                                    addr += 0x1000000; /* hueco: seguir, no cortar */
                                    continue;
                                }
                                addr = qi.end;
                                if (addr > hiaddr) hiaddr = addr;
                                if (!(qi.protection & 1)) continue;
                                nmap_r++;
                                base = qi.start;
                                span = (size_t)(qi.end - qi.start);
                                if (span < 0x1600) continue;
                                if (pass == 0 && base >= (uintptr_t)0x800000000ULL) continue;
                                if (pass == 1 && base < (uintptr_t)0x800000000ULL) continue;
                                for (off = 0; off + 0x1600 <= span && found < 64 && pass_scanned < 300000000ull; off += 8) {
                                    volatile unsigned char *q = (volatile unsigned char *)(base + off);
                                    uint64_t selfp = 0, cproc = 0, ctid = 0, sbase = 0, slim = 0, cpuptr = 0;
                                    int isself, ispid, slot = -1;
                                    unsigned int eip = 0, esp = 0, ebp = 0, stk[24] = {0}; /* reh30: deeper stack for main-thread wait chain */
                                    unsigned si;
                                    scanned++; pass_scanned++;
                                    memcpy(&selfp, (const void *)(q + 0x30), 8);
                                    isself = (selfp == (uint64_t)(base + off));
                                    if (isself) cself++;
                                    /* reh20: ClientId is two u32s (UniqueProcess
                                     * +0x40, UniqueThread +0x44); the u64 read
                                     * mixed them and real TEB64 never matched. */
                                    {
                                        uint32_t pid32 = 0, tid32 = 0;
                                        memcpy(&pid32, (const void *)(q + 0x40), 4);
                                        memcpy(&tid32, (const void *)(q + 0x44), 4);
                                        cproc = pid32; ctid = tid32;
                                    }
                                    ispid = ((uint32_t)cproc == (uint32_t)mypid);
                                    if (ispid) cpid++;
                                    /* reh23: gate on the Self signature only. Wine may
                                     * leave TEB64 ClientId unfilled (pid/tid zero),
                                     * which filtered every real TEB64 out silently. */
                                    if (!isself) continue;
                                    /* diag7: TLS primero. En diag6 el filtro de
                                     * stack (NtTib StackBase/Limit) mataba a los
                                     * candidatos antes de mirar los slots: Wine
                                     * puede no rellenar esos campos en la TEB64
                                     * (los pone en la TEB32 del wow64). */
                                    /* ctid already holds UniqueThread (reh20 fix above) */
                                    memcpy(&sbase, (const void *)(q + 0x08), 8);
                                    memcpy(&slim, (const void *)(q + 0x10), 8);
                                    for (si = 0; si < 16 && slot < 0; si++) {
                                        uint64_t cand = 0;
                                        uint32_t cpsz = 0;
                                        unsigned short mach = 0;
                                        memcpy(&cand, (const void *)(q + 0x1480 + 8 * si), 8);
                                        if (!cand || !pw_diag4_ptr_readable((uintptr_t)(cand + 2))) continue;
                                        memcpy(&cpsz, (const void *)(uintptr_t)cand, 4);
                                        memcpy(&mach, (const void *)(uintptr_t)(cand + 2), 2);
                                        if (mach == 0x14c) { slot = (int)si; cpuptr = cand; } /* reh20: watchdog checks machine only */
                                    }
                                    if (slot < 0) {
                                        if (nmiss < 8) {
                                            uint64_t tlsv[4] = {0,0,0,0};
                                            uint64_t exc2 = 0;
                                            memcpy(&exc2, (const void *)q, 8);
                                            for (si = 0; si < 4; si++) memcpy(&tlsv[si], (const void *)(q + 0x1480 + 8 * si), 8);
                                            PS5LOG_LOG("PW_WINE64 guestteb7 nearmiss-tls teb=%#llx self=%d pid=%d exc=%#llx sbase=%#llx slim=%#llx cproc=%llu ctid=%llu tls=%#llx %#llx %#llx %#llx",
                                                       (unsigned long long)(base + off), isself, ispid, (unsigned long long)exc2,
                                                       (unsigned long long)sbase, (unsigned long long)slim, (unsigned long long)cproc,
                                                       (unsigned long long)ctid, (unsigned long long)tlsv[0], (unsigned long long)tlsv[1],
                                                       (unsigned long long)tlsv[2], (unsigned long long)tlsv[3]);
                                            nmiss++;
                                        }
                                        continue;
                                    }
                                    ctls++;
                                    if (slim < sbase && !(slim & 0xfff) && sbase - slim >= 0x10000 && sbase - slim <= 0x10000000) cstack++;
                                    if (!pw_diag4_ptr_readable((uintptr_t)(cpuptr + 0xc8))) continue;
                                    memcpy(&eip, (const void *)(uintptr_t)(cpuptr + 4 + 0xb8), 4);
                                    memcpy(&ebp, (const void *)(uintptr_t)(cpuptr + 4 + 0xb4), 4);
                                    memcpy(&esp, (const void *)(uintptr_t)(cpuptr + 4 + 0xc4), 4);
                                    if (eip < 0x400000u || eip >= 0x80000000u) {
                                        if (nmiss < 8) {
                                            PS5LOG_LOG("PW_WINE64 guestteb7 nearmiss-eip teb=%#llx self=%d pid=%d slot=%d cpu=%#llx eip=%08x esp=%08x ebp=%08x ctid=%llu",
                                                       (unsigned long long)(base + off), isself, ispid, slot, (unsigned long long)cpuptr,
                                                       eip, esp, ebp, (unsigned long long)ctid);
                                            nmiss++;
                                        }
                                        continue;
                                    }
                                    if (esp && pw_diag4_ptr_readable((uintptr_t)(esp + 92)))
                                        for (si = 0; si < 24; si++)
                                            memcpy(&stk[si], (const void *)(uintptr_t)(esp + 4 * si), 4);
                                    found++;
                                    PS5LOG_LOG("PW_WINE64 guestteb7 #%u teb=%#llx self=%d pid=%d ctid=%llu slot=%d cpu=%#llx eip=%08x esp=%08x ebp=%08x stk=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x hot=%d,%d,%d,%d",
                                               found, (unsigned long long)(base + off), isself, ispid, (unsigned long long)ctid,
                                               slot, (unsigned long long)cpuptr, eip, esp, ebp,
                                               stk[0], stk[1], stk[2], stk[3], stk[4], stk[5], stk[6], stk[7],
                                               stk[8], stk[9], stk[10], stk[11], stk[12], stk[13], stk[14], stk[15],
                                               stk[16], stk[17], stk[18], stk[19], stk[20], stk[21], stk[22], stk[23],
                                               hot_tid[0], hot_tid[1], hot_tid[2], hot_tid[3]);
                                }
                            }
                            }
                            PS5LOG_LOG("PW_WINE64 guestteb7 scan found=%u scanned=%llu maps_r=%u hiaddr=%#llx cself=%llu cpid=%llu cstack=%llu ctls=%llu hot_tids=%d,%d,%d,%d",
                                       found, scanned, nmap_r, (unsigned long long)hiaddr, cself, cpid, cstack, ctls,
                                       hot_tid[0], hot_tid[1], hot_tid[2], hot_tid[3]);
                        }
                    }
                }
                hb_stall_reported = 1;
            } else if (!stall && hb_stall_reported) {
                PS5LOG_LOG("PW_GAME_STALL end tick=%llu cpu_d=%llu",
                           (unsigned long long)tick, cpu_d);
                hb_stall_reported = 0;
            } else if (stall && tick % 600 == 0) {
                PS5LOG_LOG("PW_GAME_STALL ongoing tick=%llu cpu_d=%llu d3d9=%llu d3d9_age=%llu",
                           (unsigned long long)tick, cpu_d, d3size, d3age);
            }
            if (start.virtual_stats && tick % 300 == 0) {
                static uint64_t faults_logged;

                start.virtual_stats(v, 16);
                PS5LOG_LOG("PW_WINE64 mmap=%llu munmap=%llu mprotect=%llu skipped=%llu "
                           "faults=%llu images=%llu",
                           (unsigned long long)v[0], (unsigned long long)v[1], (unsigned long long)v[2],
                           (unsigned long long)v[4], (unsigned long long)v[5], (unsigned long long)v[6]);
                /* Where the faults are, when there were more since the last
                 * line: the pages counted most (Wine patch 0545). kind 0
                 * read, 1 write, 8 execute; result 1 resolved, 2 access
                 * violation, 3 other. */
                if (start.fault_top && v[5] > faults_logged) {
                    uint64_t top[4 * 4];
                    unsigned n = start.fault_top(top, 4 * 4);

                    for (unsigned i = 0; i < n; i++)
                        PS5LOG_LOG("PW_WINE64 fault_top rank=%u count=%llu page=%#llx pc=%#llx kind=%u "
                                   "vprot=%#x host_vprot=%#x result=%u",
                                   i + 1, (unsigned long long)top[i * 4], (unsigned long long)top[i * 4 + 1],
                                   (unsigned long long)top[i * 4 + 2], (unsigned)(top[i * 4 + 3] >> 24),
                                   (unsigned)(top[i * 4 + 3] >> 16) & 0xffu,
                                   (unsigned)(top[i * 4 + 3] >> 8) & 0xffu, (unsigned)top[i * 4 + 3] & 0xffu);
                    faults_logged = v[5];
                }
            }
            if (tick % 30 == 0) {
                static int holders_logged;
                size_t flexible = 0;

                (void)sceKernelAvailableFlexibleMemorySize(&flexible);
                if ((holders_logged == 0 && flexible < ((size_t)64 << 20)) ||
                    (holders_logged == 1 && flexible < ((size_t)4 << 20))) {
                    log_flexible_holders(flexible);
                    holders_logged = flexible < ((size_t)4 << 20) ? 2 : 1;
                }
            }
            if (tick % 300 == 0) {
                uint64_t m[10] = { 0 };
                size_t flexible = 0;

                if (start.memory_stats) start.memory_stats(m, 10);
                (void)sceKernelAvailableFlexibleMemorySize(&flexible);
                /* dmem_low: the part below 4 GiB, where an i386 guest's own
                 * memory lives (2 GiB, or 4 GiB when large-address-aware). */
                PS5LOG_LOG("PW_WINE64 memory flexible_free=%zuK dmem=%lluK dmem_peak=%lluK runs=%llu "
                           "dmem_failures=%llu heap=%lluK heap_peak=%lluK dmem_low=%lluK dmem_low_peak=%lluK "
                           "heap_dmem=%lluK heap_spill=%lluK",
                           flexible >> 10, (unsigned long long)(m[0] >> 10),
                           (unsigned long long)(m[1] >> 10), (unsigned long long)m[2],
                           (unsigned long long)m[3], (unsigned long long)(m[4] >> 10),
                           (unsigned long long)(m[5] >> 10), (unsigned long long)(m[6] >> 10),
                           (unsigned long long)(m[7] >> 10), (unsigned long long)(m[8] >> 10),
                           (unsigned long long)(m[9] >> 10));
            }
        }
    }
    PS5LOG_LOG("PW_WINE64 done status=%d stage=%d", status, start.stage);
    if (status != PW_OK) restart_title(NULL, launch.cycle + 1u, "start-failed");
    pw_diagnostics_close(status == PW_OK ? "wine64-restart-failed" : "wine64-start-failed");
    _exit(1);
}
