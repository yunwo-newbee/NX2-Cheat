// SFCheat kaiHEN plugin (kaiHEN 1.0.0, official libkaihen plugin runtime).
//
// Registers /switch/sfcheat/attach as a HEN game-module folder for as long as
// this plugin runs. While the HEN session is open, kaiHEN adds
// /switch/sfcheat/attach/core.nso to every 64-bit game at launch (in a free
// subsdk slot after kaiHEN's own attach module). Nothing is written into
// /kaihen/contents/<title>/exefs/, so there is no file to reclaim when a game
// closes: stopping this plugin (or a HEN reload / console restart) ends it for
// later launches.
#include <switch.h>
#include <kaihen.h>
#include <kaihen/plugin.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;
// svcSetHeapSize requires a multiple of 2 MiB. Anything else makes libnx's
// __libnx_initheap abort before main() runs (silent "plugin failed to start").
size_t __nx_heap_size = 0x200000;

void __appInit(void) {}
void __appExit(void) {}

static const char* const kRoot = "/switch/sfcheat";
static const char* const kLogPath = "/switch/sfcheat/logs/plugin.log";
static const char* const kFolder = "/switch/sfcheat/attach";
static const char* const kCorePath = "/switch/sfcheat/attach/core.nso";

static FsFileSystem g_sd;
static bool g_sd_ok;
static Service g_hen = {};

static void sdMkdir(const char* path) {
    fsFsCreateDirectory(&g_sd, path);
}

static bool initSd(void) {
    if (g_sd_ok)
        return true;
    Result rc = fsInitialize();
    if (R_FAILED(rc))
        return false;
    rc = fsOpenSdCardFileSystem(&g_sd);
    if (R_FAILED(rc)) {
        fsExit();
        return false;
    }
    sdMkdir(kRoot);
    sdMkdir("/switch/sfcheat/attach");
    sdMkdir("/switch/sfcheat/cheats");
    sdMkdir("/switch/sfcheat/state");
    sdMkdir("/switch/sfcheat/logs");
    g_sd_ok = true;
    return true;
}

static void sfLog(const char* fmt, ...) {
    if (!g_sd_ok)
        return;
    char line[384];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int)sizeof(line) - 2)
        n = (int)sizeof(line) - 2;
    line[n++] = '\n';
    FsFile f;
    if (R_FAILED(fsFsOpenFile(&g_sd, kLogPath, FsOpenMode_Write | FsOpenMode_Append, &f))) {
        fsFsCreateFile(&g_sd, kLogPath, 0, 0);
        if (R_FAILED(fsFsOpenFile(&g_sd, kLogPath, FsOpenMode_Write | FsOpenMode_Append, &f)))
            return;
    }
    s64 off = 0;
    fsFileGetSize(&f, &off);
    fsFileWrite(&f, (u64)off, line, (u64)n, FsWriteOption_None);
    fsFileClose(&f);
}

int main(void) {
    Handle ready = 0;
    Result rc = pluginRuntimeInitialize(&ready);
    if (R_FAILED(rc))
        return 1;
    // Tell HEN at once that we are up; all setup happens after this.
    if (ready)
        svcSignalEvent(ready);

    bool sd = initSd();
    sfLog("plugin start (runtime ok, sd=%d)", sd ? 1 : 0);
    if (sd) {
        FsFile f;
        Result frc = fsFsOpenFile(&g_sd, kCorePath, FsOpenMode_Read, &f);
        sfLog("attach core.nso open rc=0x%08x", frc);
        if (R_SUCCEEDED(frc))
            fsFileClose(&f);
    }

    Service ro = {};
    Result r_ro = MAKERESULT(0, 1);
    for (int i = 0; i < 20; i++) {
        r_ro = smGetService(&ro, "ldr:ro");
        if (R_SUCCEEDED(r_ro))
            break;
        svcSleepThread(500000000LL);
    }
    sfLog("smGetService(ldr:ro) rc=0x%08x", r_ro);

    if (R_SUCCEEDED(r_ro)) {
        Result r_att = MAKERESULT(0, 1);
        for (int i = 0; i < 20; i++) {
            r_att = kaihenAttachProcess(&ro);
            if (R_SUCCEEDED(r_att))
                break;
            svcSleepThread(500000000LL);
        }
        sfLog("kaihenAttachProcess rc=0x%08x", r_att);

        if (R_SUCCEEDED(r_att)) {
            Result r_hen = kaihenOpenHomebrewSession(&ro, &g_hen);
            sfLog("kaihenOpenHomebrewSession rc=0x%08x", r_hen);
            if (R_SUCCEEDED(r_hen)) {
                HenGameModuleFolder folder;
                memset(&folder, 0, sizeof(folder));
                strncpy(folder.path, kFolder, sizeof(folder.path) - 1);
                Result r_mod = henAddGameModules(&g_hen, &folder);
                sfLog("henAddGameModules(%s) rc=0x%08x", folder.path, r_mod);
            }
        }
    }

    // Keep the HEN session open: kaiHEN drops the game modules when it closes.
    for (;;)
        svcSleepThread(1000000000LL);
    return 0;
}
