// SeedFusion in-game cheat engine (kaiHEN 1.0.0 loose subsdk module).
//
// Runs inside the game process: it can reach the game's heap directly, which
// ro:dmnt cannot map. Code patches (read-only / executable segments) go
// through RO's KaihenRoCommand_WriteCode on the session this module attached
// with kaihenAttachProcess.
//
// The standalone sf-cheat overlay only uploads the cheat text, flips the
// enable mask and reads per-entry status; the tick loop lives here so cheats
// keep applying while the overlay is closed.
#include <switch/types.h>
#include <switch/result.h>
#include <switch/kernel/svc.h>
#include <switch/arm/counter.h>
#include <switch/sf/service.h>
#include <switch/services/sm.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define SF_MAGIC 0x3154414548434653ULL /* "SFCHEAT1" little-endian */
#define SF_VERSION 2u
#define SF_BUILD_TAG 17u /* logged by the overlay through SfOp_Diag(0xFFFE) */
#define SF_DATA_MAX 1024u
#define SF_TEXT_MAX 24576
#define SF_MAX_ENTRIES 96
#define SF_MAX_WORDS 4096
#define SF_MAX_ROOTS 96
#define SF_MAX_RECS 256
#define SF_MAX_CODE_BASES 128
/* v9/v10: region lookups use svcQueryMemory directly and the scan/watch
 * tables are kept compact (no fixed region table). */
#define SF_QUERY_GUARD 65536
#define SF_MAX_SCAN 4096
#define SF_MAX_WATCH 32

enum SfOp {
    SfOp_None = 0,
    SfOp_Info = 1,
    SfOp_Query = 2,
    SfOp_Read = 3,
    SfOp_Write = 4,
    SfOp_LoadBegin = 5,
    SfOp_LoadChunk = 6,
    SfOp_Commit = 7,
    SfOp_SetMask = 8,
    SfOp_Status = 9,
    SfOp_Name = 10,
    SfOp_Tick = 11,
    SfOp_CodeQueue = 12,
    SfOp_Diag = 13,
    /* v8: Cheat Engine (scan / watch / lock) */
    SfOp_ScanFirst = 14,
    SfOp_ScanNext = 15,
    SfOp_ScanGet = 16,
    SfOp_MemRead = 17,
    SfOp_MemWrite = 18,
    SfOp_WatchList = 19,
    SfOp_WatchAdd = 20,
    SfOp_WatchSet = 21,
    SfOp_WatchDel = 22,
    SfOp_WatchClear = 23,
    SfOp_ScanClear = 24,
    /* v12: pointer scan + pointer watches + full scan types */
    SfOp_PtrStart = 25,
    SfOp_PtrStep = 26,
    SfOp_PtrStop = 27,
    SfOp_PtrChain = 28,
    SfOp_PtrStatus = 31,
    SfOp_WatchAddChain = 29,
    SfOp_WatchChain = 30,
};

typedef struct SfLink {
    u64 magic;
    u32 version;
    u32 beat;
    u32 thread_error;
    u32 attach_result;
    u32 op;
    u32 command_id;
    u32 done_id;
    u32 error;
    u32 reserved;
    u64 args[8];
    u64 rets[8];
    u8 data[SF_DATA_MAX];
} SfLink;

__attribute__((used, aligned(64))) static volatile SfLink g_Link = {
    .magic = SF_MAGIC,
    .version = SF_VERSION,
};

__attribute__((visibility("hidden"), aligned(16))) u8 kaihenModuleObject[0x400];

extern Result nnSmInitialize(void) __asm__("_ZN2nn2sm10InitializeEv") __attribute__((weak));
extern void nnSmFinalize(void) __asm__("_ZN2nn2sm8FinalizeEv") __attribute__((weak));
extern Result nnSmGetServiceHandle(Handle* out, const char* name, size_t length)
    __asm__("_ZN2nn2sm16GetServiceHandleEPNS_3svc6HandleEPKcm") __attribute__((weak));

/* ------------------------------------------------------------------ */
/* RO session (kept open: bound to the game process by AttachProcess)  */
/* ------------------------------------------------------------------ */

static Service g_Ro;
static bool g_RoOpen = false;

static Result openRo(Handle* out_session) {
    if (!nnSmInitialize || !nnSmFinalize || !nnSmGetServiceHandle)
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    Result rc = nnSmInitialize();
    if (R_FAILED(rc))
        return rc;
    static const char Name[] = "ldr:ro";
    rc = nnSmGetServiceHandle(out_session, Name, sizeof(Name) - 1);
    nnSmFinalize();
    return rc;
}

static u32 attachSelf(void) {
    Handle session = INVALID_HANDLE;
    Result rc = openRo(&session);
    if (R_FAILED(rc))
        return (u32)rc;
    serviceCreate(&g_Ro, session);
    g_RoOpen = true; /* keep it open: bound to this process */
    const u64 pid_placeholder = 0;
    rc = serviceDispatchIn(&g_Ro, 65019 /* KaihenRoCommand_AttachProcess */, pid_placeholder,
        .in_send_pid = true,
        .in_num_handles = 1,
        .in_handles = {CUR_PROCESS_HANDLE});
    return (u32)rc;
}

/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */

static bool queryMem(u64 addr, MemoryInfo* out) {
    u32 page = 0;
    if (R_FAILED(svcQueryMemory(out, &page, addr)))
        return false;
    if (out->size == 0)
        return false;
    return addr >= out->addr && addr < out->addr + out->size;
}

static bool rangeFits(u64 addr, u32 n, MemoryInfo* out) {
    if (!queryMem(addr, out))
        return false;
    return addr + n <= out->addr + out->size;
}

static bool memReadable(u64 addr, u32 n) {
    if (addr < 0x10000ull)
        return false;
    MemoryInfo mi;
    if (!rangeFits(addr, n, &mi))
        return false;
    /* Executable pages may refuse reads (prevent_code_reads): do not try. */
    if ((mi.perm & Perm_X) && !(mi.perm & Perm_W))
        return false;
    return (mi.perm & Perm_R) || (mi.perm & Perm_W);
}

static bool memRead(u64 addr, u64* out, u32 bw) {
    if (!out || (bw != 1 && bw != 2 && bw != 4 && bw != 8))
        return false;
    if (!memReadable(addr, bw))
        return false;
    const u8* p = (const u8*)addr;
    u64 v = 0;
    for (u32 i = 0; i < bw; i++)
        v |= (u64)p[i] << (i * 8);
    *out = v;
    return true;
}

typedef struct {
    u64 addr;
    u64 val;
    u32 width;
} CodeQueueItem;

static CodeQueueItem g_queue[48];
static int g_queue_n;

/* Dry-run counters: when set, memWriteRaw only classifies the target instead
 * of writing. Used to pick the real main-module base for pointer chains. */
static bool g_dry_run;
static u32 g_dry_good;
static u32 g_dry_code;
static u32 g_dry_bad;

/* Write through this process's own mapping. A target that is not writable here
 * (a read-only or executable segment) is queued for the overlay: ro:dmnt is
 * the documented path for publishing writes to executable memory. */
static bool memWriteRaw(u64 addr, u64 val, u32 bw, bool* used_code) {
    if (bw != 1 && bw != 2 && bw != 4 && bw != 8)
        return false;
    if (addr < 0x10000ull)
        return false; /* never write into the null/low guard area */
    MemoryInfo mi;
    if (!rangeFits(addr, bw, &mi))
        return false;
    if (mi.type == MemType_Unmapped || mi.perm == 0)
        return false;
    if (g_dry_run) {
        if (mi.perm & Perm_W)
            g_dry_good++;
        else if (mi.perm & (Perm_X))
            g_dry_code++;
        else
            g_dry_bad++;
        return true;
    }
    if (mi.perm & Perm_W) {
        u8* d = (u8*)addr;
        for (u32 i = 0; i < bw; i++)
            d[i] = (u8)(val >> (i * 8));
        return true;
    }
    /* Only executable (read-only code) targets go to the overlay for a
     * ro:dmnt code write; anything else is simply a failed write. */
    if (!(mi.perm & Perm_X))
        return false;
    if (g_queue_n < 48) {
        g_queue[g_queue_n].addr = addr;
        g_queue[g_queue_n].val = val;
        g_queue[g_queue_n].width = bw;
        g_queue_n++;
        if (used_code)
            *used_code = true;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Regions / module bases                                              */
/* ------------------------------------------------------------------ */

static int g_region_n = 0;       /* diagnostic: mapped regions seen */
static u64 g_code_bases[SF_MAX_CODE_BASES];
static int g_code_base_n = 0;
static u32 g_region_blocks = 0;  /* every svcQueryMemory answer, gaps included */
static u32 g_region_truncated = 0;

/* One svcQueryMemory block cache used by fastRead / fastWritable. */
static u64 g_qc_base = 0, g_qc_end = 0;
static u32 g_qc_perm = 0, g_qc_type = 0;

static void resetQueryCache(void) {
    g_qc_base = g_qc_end = 0;
    g_qc_perm = g_qc_type = 0;
}

static bool fastCheck(u64 addr, u64 len, u32* perm, u32* type) {
    if (!addr || addr + len < addr)
        return false;
    if (addr < g_qc_base || addr + len > g_qc_end) {
        MemoryInfo mi;
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&mi, &page, addr)) || mi.size == 0)
            return false;
        g_qc_base = mi.addr;
        g_qc_end = mi.addr + mi.size;
        g_qc_perm = mi.perm;
        g_qc_type = mi.type;
        if (addr < g_qc_base || addr + len > g_qc_end)
            return false;
    }
    if (perm) *perm = g_qc_perm;
    if (type) *type = g_qc_type;
    return true;
}

static void scanRegions(void) {
    g_region_n = 0;
    g_code_base_n = 0;
    g_region_blocks = 0;
    g_region_truncated = 0;
    u64 addr = 0x1000;
    for (int guard = 0; guard < SF_QUERY_GUARD; guard++) {
        MemoryInfo mi;
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&mi, &page, addr)))
            break;
        g_region_blocks++;
        const u64 end = mi.addr + mi.size;
        if (mi.size && mi.type != MemType_Unmapped) {
            g_region_n++;
            /* 3 = code static, 8 = module code static */
            if (mi.type == MemType_CodeStatic || mi.type == MemType_ModuleCodeStatic) {
                if (g_code_base_n < SF_MAX_CODE_BASES)
                    g_code_bases[g_code_base_n++] = mi.addr;
                else
                    g_region_truncated = 1;
            }
        }
        if (mi.size == 0) {
            addr = (addr + 0x1000) & ~0xFFFull;
            if (addr <= 0x1000)
                break;
            continue;
        }
        if (end <= addr)
            break;
        addr = end;
        if (addr >= 0x0001000000000000ull)
            break;
    }
}

static bool regionReadable(u64 a) {
    MemoryInfo mi;
    if (!queryMem(a, &mi) || mi.type == MemType_Unmapped)
        return false;
    return (mi.perm & Perm_R) || (mi.perm & Perm_W);
}

static bool regionExecutable(u64 a) {
    MemoryInfo mi;
    if (!queryMem(a, &mi) || mi.type == MemType_Unmapped)
        return false;
    return (mi.type == MemType_CodeStatic) || (mi.perm & Perm_X);
}

static u64 regionBaseOfType(u32 type) {
    u64 addr = 0x1000;
    for (int guard = 0; guard < SF_QUERY_GUARD; guard++) {
        MemoryInfo mi;
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&mi, &page, addr)))
            break;
        if (mi.size && mi.type == type)
            return mi.addr;
        if (mi.size == 0) {
            addr = (addr + 0x1000) & ~0xFFFull;
            if (addr <= 0x1000)
                break;
            continue;
        }
        const u64 end = mi.addr + mi.size;
        if (end <= addr || end >= 0x0001000000000000ull)
            break;
        addr = end;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Cheat text parsing (Atmosphere native txt)                          */
/* ------------------------------------------------------------------ */

typedef struct {
    u32 start;
    u32 count;
    u8 supported;
    u8 enabled;
    u8 code_done;
    u8 last_ok;
    u8 kind;      /* 0 = native VM text, 1 = SFCE records */
    u8 kind_set;
    u16 rec_start;
    u16 rec_n;
    u32 ok;
    u32 fail;
    u64 last_addr;
    u64 last_val;
} SfEntry;

/* Parsed SFCE record (one "W|..." line). */
typedef struct {
    u32 on, ptr, type, lock, noffs;
    int mod;
    u64 value;
    u64 anchor_off, anchor_abs, addr;
    u64 off[5];
    /* v8: lazy anchor rebind state (not part of the file format) */
    u8 rb_state; /* 0 = not started, 1 = scanning, 2 = finished */
    u8 rb_pad[3];
    u32 rb_region;
    u64 rb_cursor;
    u64 rb_slot;
    u32 rb_cand_cnt;
    u32 rb_hits;
    u64 rb_cand_slot;
} SfSfceRec;

static SfSfceRec g_recs[SF_MAX_RECS];
static int g_rec_n;

static char g_text[SF_TEXT_MAX + 1];
static u32 g_text_len;
static u32 g_words[SF_MAX_WORDS];
static int g_word_n;
static SfEntry g_entries[SF_MAX_ENTRIES];
static int g_entry_n;
static char g_names[SF_MAX_ENTRIES][64];
static u64 g_main_base;
static u64 g_heap_base;
static bool g_committed;
static u32 g_mask_lo, g_mask_hi;
static u32 g_interval_ms = 200;
static u32 g_text_crc;
static u32 g_supported_n;

static int hexVal(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parseHexWord(const char* s, int n, u32* out) {
    u64 v = 0;
    int digits = 0;
    for (int i = 0; i < n; i++) {
        const int c = s[i];
        const int d = hexVal(c);
        if (d < 0)
            return false;
        v = (v << 4) | (u64)d;
        if (++digits > 8)
            return false;
    }
    if (!digits)
        return false;
    *out = (u32)v;
    return true;
}

static bool parseHex64(const char* s, int n, u64* out) {
    u64 v = 0;
    int digits = 0;
    for (int i = 0; i < n; i++) {
        const int d = hexVal(s[i]);
        if (d < 0)
            return false;
        v = (v << 4) | (u64)d;
        if (++digits > 16)
            return false;
    }
    if (!digits)
        return false;
    *out = v;
    return true;
}

static bool parseDec64(const char* s, int n, u64* out, bool* negative) {
    bool neg = false;
    int i = 0;
    if (i < n && (s[i] == '-' || s[i] == '+')) {
        neg = s[i] == '-';
        i++;
    }
    u64 v = 0;
    int digits = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return false;
        v = v * 10 + (u64)(s[i] - '0');
        digits++;
    }
    if (!digits)
        return false;
    *out = v;
    if (negative)
        *negative = neg;
    return true;
}

static SfEntry* newEntry(const char* name, int nl) {
    if (g_entry_n >= SF_MAX_ENTRIES)
        return NULL;
    SfEntry* e = &g_entries[g_entry_n];
    memset(e, 0, sizeof(*e));
    e->start = (u32)g_word_n;
    e->rec_start = (u16)g_rec_n;
    e->supported = 1;
    char* dst = g_names[g_entry_n];
    dst[0] = 0;
    int k = 0;
    for (int i = 0; i < nl && k < 63; i++) {
        const char c = name[i];
        dst[k++] = c;
    }
    dst[k] = 0;
    g_entry_n++;
    return e;
}

/* Accepts both formats in one buffer:
 *   Atmosphere native txt   -> "[name]" + hex code words
 *   SeedFusion SFCE1        -> "SFCE1" + "[name]" + "W|on|ptr|type|..."
 * A group's kind is decided by its first content line. */
static void parseText(u32 len) {
    if (len > SF_TEXT_MAX)
        len = SF_TEXT_MAX;
    g_text[len] = 0;
    g_text_len = len;
    g_word_n = 0;
    g_entry_n = 0;
    g_rec_n = 0;
    int cur = -1; /* current entry index */
    u32 i = 0;
    while (i < len && g_entry_n < SF_MAX_ENTRIES) {
        while (i < len && (g_text[i] == ' ' || g_text[i] == '\t' || g_text[i] == '\r' || g_text[i] == '\n'))
            i++;
        if (i >= len)
            break;
        if (g_text[i] == ';' || g_text[i] == '#' ||
            (g_text[i] == '/' && i + 1 < len && g_text[i + 1] == '/') ||
            (g_text[i] == 'S' && i + 4 < len && !memcmp(g_text + i, "SFCE1", 5))) {
            while (i < len && g_text[i] != '\n')
                i++;
            continue;
        }
        if (g_text[i] == '[') {
            int nl = 0;
            const char* nm = g_text + i + 1;
            i++;
            while (i < len && g_text[i] != ']' && g_text[i] != '\n') {
                if (g_text[i] != '\r' && nl < 63)
                    nl++;
                i++;
            }
            while (i < len && g_text[i] != ']' && g_text[i] != '\n')
                i++;
            if (i < len && g_text[i] == ']')
                i++;
            const int idx = g_entry_n;
            if (!newEntry(nm, nl))
                break;
            cur = idx;
            continue;
        }
        if (g_text[i] == 'W' && i + 1 < len && g_text[i + 1] == '|') {
            /* --- SFCE record line --- */
            u32 ls = i;
            while (i < len && g_text[i] != '\n')
                i++;
            u32 le = i;
            while (le > ls && (g_text[le - 1] == '\r' || g_text[le - 1] == ' ' || g_text[le - 1] == '\t'))
                le--;
            const char* p = g_text + ls;
            const char* end = g_text + le;
            struct { const char* s; int n; } f[17];
            int nf = 0;
            const char* q = p;
            while (q <= end && nf < 17) {
                const char* r = q;
                while (r < end && *r != '|')
                    r++;
                f[nf].s = q;
                f[nf].n = (int)(r - q);
                nf++;
                if (r >= end)
                    break;
                q = r + 1;
            }
            if (nf < 9)
                continue;
            SfSfceRec rec;
            memset(&rec, 0, sizeof(rec));
            rec.on = (f[1].n > 0 && f[1].s[0] == '1') ? 1 : 0;
            rec.ptr = (f[2].n > 0 && f[2].s[0] == '1') ? 1 : 0;
            u64 tmp = 0;
            if (!parseDec64(f[3].s, f[3].n, &tmp, NULL))
                tmp = 0;
            rec.type = (u32)tmp;
            if (!parseDec64(f[4].s, f[4].n, &rec.value, NULL))
                rec.value = 0;
            bool neg = false;
            if (parseDec64(f[5].s, f[5].n, &tmp, &neg))
                rec.mod = neg ? -1 : (int)tmp;
            else
                rec.mod = -1;
            if (!parseHex64(f[6].s, f[6].n, &rec.anchor_off))
                rec.anchor_off = 0;
            if (!parseHex64(f[7].s, f[7].n, &rec.anchor_abs))
                rec.anchor_abs = 0;
            if (!parseDec64(f[8].s, f[8].n, &tmp, NULL))
                tmp = 0;
            rec.noffs = (u32)tmp;
            if (rec.noffs > 5)
                rec.noffs = 5;
            static const int offField[5] = {9, 10, 11, 12, 13};
            for (int k = 0; k < 5; k++) {
                if (offField[k] < nf) {
                    if (!parseHex64(f[offField[k]].s, f[offField[k]].n, &rec.off[k]))
                        rec.off[k] = 0;
                }
            }
            if (14 < nf) {
                if (!parseHex64(f[14].s, f[14].n, &rec.addr))
                    rec.addr = 0;
            }
            const int lockField = (nf >= 17) ? 16 : (nf >= 15 ? 14 : 13);
            if (lockField < nf && f[lockField].n == 1 && f[lockField].s[0] == '1')
                rec.lock = 1;
            int idx = cur;
            if (idx < 0) {
                const int named = (nf >= 16) ? 15 : ((nf >= 14) ? 13 : 0);
                if (!newEntry(named ? f[named].s : "unnamed", named ? f[named].n : 7))
                    break;
                idx = g_entry_n - 1;
                cur = idx;
            }
            SfEntry* e = &g_entries[idx];
            if (g_rec_n < SF_MAX_RECS) {
                g_recs[g_rec_n++] = rec;
                e->rec_n++;
                e->kind = 1;
                e->kind_set = 1;
                e->count = e->rec_n;
                if (!rec.on)
                    e->supported = 0; /* group with an off record is not auto-applied */
            }
            continue;
        }
        /* --- native hex code word (up to 8 digits) --- */
        int wl = 0;
        while (i < len && hexVal(g_text[i]) >= 0 && wl < 9) {
            i++;
            wl++;
        }
        if (wl > 0 && wl <= 8) {
            if (cur < 0) {
                if (!newEntry("unnamed", 7))
                    break;
                cur = g_entry_n - 1;
            }
            u32 v = 0;
            if (parseHexWord(g_text + i - wl, wl, &v)) {
                if (g_word_n < SF_MAX_WORDS) {
                    g_words[g_word_n++] = v;
                    g_entries[cur].count++;
                    if (!g_entries[cur].kind_set) {
                        g_entries[cur].kind = 0;
                        g_entries[cur].kind_set = 1;
                    }
                }
            }
            /* more hex words follow on this same line (e.g. "04000000 0270A180 7904FAA9"):
             * loop back so each one becomes its own VM word */
            continue;
        }
        while (i < len && g_text[i] != '\n')
            i++;
    }
    for (int k = 0; k < g_entry_n; k++) {
        if (g_entries[k].kind == 1)
            g_entries[k].supported = 1;
    }
}

/* ------------------------------------------------------------------ */
/* Opcode decoding (Atmosphere cheat VM subset)                        */
/* ------------------------------------------------------------------ */

enum {
    kNvStoreStatic = 0,
    kNvBeginCond = 1,
    kNvEndCond = 2,
    kNvControlLoop = 3,
    kNvLoadRegStatic = 4,
    kNvLoadRegMem = 5,
    kNvStoreStaticAddr = 6,
    kNvMathStatic = 7,
    kNvKeypressCond = 8,
    kNvMathReg = 9,
    kNvStoreRegAddr = 10,
    kNvBeginRegCond = 0xC0,
    kNvSaveRestoreReg = 0xC1,
    kNvSaveRestoreMask = 0xC2,
    kNvReadWriteStaticReg = 0xC3,
    kNvExtendedKeypress = 0xC4,
    kNvPauseProcess = 0xFF0,
    kNvResumeProcess = 0xFF1,
    kNvDebugLog = 0xFFF,
};

typedef struct {
    u32 type;
    bool begin_cond;
    u32 bitw, memtype, condtype, reg, otherreg, ofsreg, addrreg, strreg;
    u32 addroffs, mode, ofstype, comptype, imm, math;
    bool flag1, flag2, is_else, start_loop, has_imm;
    u32 mask16;
    u64 rel, val, keymask;
} NvOp;

static bool nvDecode(const u32* w, u32 n, u32* ip, NvOp* o) {
    if (!w || !ip || !o)
        return false;
    __builtin_memset(o, 0, sizeof(*o));
    u32 p = *ip;
    if (p >= n)
        return false;
    u32 first = w[p++];
    u32 type = (first >> 28) & 0xFu;
    if (type >= 0xCu)
        type = (type << 4) | ((first >> 24) & 0xFu);
    if (type >= 0xF0u)
        type = (type << 4) | ((first >> 20) & 0xFu);
    o->type = type;
    o->begin_cond = (type == kNvBeginCond || type == kNvKeypressCond ||
                     type == kNvExtendedKeypress || type == kNvBeginRegCond);
#define GD(dst)                        \
    do {                               \
        if (p >= n) return false;      \
        (dst) = w[p++];                \
    } while (0)
    /* immediate of o->bitw bytes */
    bool ok = true;
    u32 d = 0;
    switch (type) {
    case kNvStoreStatic: {
        /* Atmosphere: 0TMR00AA AAAAAAAA YYYYYYYY (YYYYYYYY)
         *   AAAAAAAA = rel_address low dword
         *   YYYY..   = value, read by GetNextVmInt(bit_width):
         *              1 dword for widths 1/2/4, two dwords (hi, lo) for 8. */
        GD(d);
        o->bitw = (first >> 24) & 0xFu;
        o->memtype = (first >> 20) & 0xFu;
        o->reg = (first >> 16) & 0xFu;
        o->rel = ((u64)(first & 0xFFu) << 32) | d;
        u32 v1 = 0;
        GD(v1);
        if (o->bitw == 8) {
            u32 v2 = 0;
            GD(v2);
            o->val = ((u64)v1 << 32) | v2;
        } else {
            o->val = v1; /* masked to bitw at use */
        }
        break;
    }
    case kNvBeginCond: {
        /* Atmosphere: 1TMC00AA AAAAAAAA YYYYYYYY (YYYYYYYY) — same layout as
         * StoreStatic: rel word first, then the compare value via
         * GetNextVmInt(bit_width). */
        GD(d);
        o->bitw = (first >> 24) & 0xFu;
        o->memtype = (first >> 20) & 0xFu;
        o->condtype = (first >> 16) & 0xFu;
        o->flag1 = ((first >> 12) & 0xFu) != 0;
        o->ofsreg = (first >> 8) & 0xFu;
        o->rel = ((u64)(first & 0xFFu) << 32) | d;
        u32 v1 = 0;
        GD(v1);
        if (o->bitw == 8) {
            u32 v2 = 0;
            GD(v2);
            o->val = ((u64)v1 << 32) | v2;
        } else {
            o->val = v1; /* masked to bitw at use */
        }
        break;
    }
    case kNvEndCond:
        o->is_else = ((first >> 24) & 0xFu) == 1;
        break;
    case kNvControlLoop:
        o->start_loop = ((first >> 24) & 0xFu) == 0;
        o->reg = (first >> 16) & 0xFu;
        if (o->start_loop)
            GD(o->imm);
        break;
    case kNvLoadRegStatic: {
        u32 hi = 0, lo = 0;
        GD(hi);
        GD(lo);
        o->reg = (first >> 16) & 0xFu;
        o->val = ((u64)hi << 32) | lo;
        break;
    }
    case kNvLoadRegMem:
        GD(d);
        o->bitw = (first >> 24) & 0xFu;
        o->memtype = (first >> 20) & 0xFu;
        o->reg = (first >> 16) & 0xFu;
        o->mode = (first >> 12) & 0xFu;
        o->ofsreg = (first >> 8) & 0xFu;
        o->rel = ((u64)(first & 0xFFu) << 32) | d;
        break;
    case kNvStoreStaticAddr: {
        u32 hi = 0, lo = 0;
        GD(hi);
        GD(lo);
        o->bitw = (first >> 24) & 0xFu;
        o->reg = (first >> 16) & 0xFu;
        o->flag2 = ((first >> 12) & 0xFu) != 0;
        o->flag1 = ((first >> 8) & 0xFu) != 0;
        o->addroffs = (first >> 4) & 0xFu;
        o->val = ((u64)hi << 32) | lo;
        break;
    }
    case kNvMathStatic:
        o->bitw = (first >> 24) & 0xFu;
        o->reg = (first >> 16) & 0xFu;
        o->math = (first >> 12) & 0xFu;
        GD(o->imm);
        break;
    case kNvKeypressCond:
        o->keymask = first & 0x0FFFFFFFu;
        break;
    case kNvExtendedKeypress: {
        u32 hi = 0, lo = 0;
        GD(hi);
        GD(lo);
        o->keymask = ((u64)hi << 32) | lo;
        break;
    }
    case kNvMathReg:
        o->bitw = (first >> 24) & 0xFu;
        o->math = (first >> 20) & 0xFu;
        o->reg = (first >> 16) & 0xFu;
        o->otherreg = (first >> 12) & 0xFu;
        o->has_imm = ((first >> 8) & 0xFu) != 0;
        if (o->has_imm) {
            u32 d2 = 0;
            GD(d2);
            o->val = d2;
            if (o->bitw == 8) {
                u32 d3 = 0;
                GD(d3);
                o->val = ((u64)d2 << 32) | d3;
            }
        } else {
            o->addrreg = (first >> 4) & 0xFu;
        }
        break;
    case kNvStoreRegAddr:
        o->bitw = (first >> 24) & 0xFu;
        o->strreg = (first >> 20) & 0xFu;
        o->addrreg = (first >> 16) & 0xFu;
        o->flag1 = ((first >> 12) & 0xFu) != 0;
        o->ofstype = (first >> 8) & 0xFu;
        o->ofsreg = (first >> 4) & 0xFu;
        if (o->ofstype == 2 || o->ofstype == 4 || o->ofstype == 5) {
            GD(d);
            o->rel = ((u64)(first & 0xFu) << 32) | d;
            if (o->ofstype == 4 || o->ofstype == 5)
                o->memtype = (first >> 4) & 0xFu;
        } else if (o->ofstype == 3) {
            o->memtype = (first >> 4) & 0xFu;
        } else if (o->ofstype > 5) {
            o->ofstype = 0;
        }
        break;
    case kNvBeginRegCond:
        o->bitw = (first >> 20) & 0xFu;
        o->condtype = (first >> 16) & 0xFu;
        o->reg = (first >> 12) & 0xFu;
        o->comptype = (first >> 8) & 0xFu;
        if (o->comptype == 4) {
            u32 d2 = 0;
            GD(d2);
            o->val = d2;
            if (o->bitw == 8) {
                u32 d3 = 0;
                GD(d3);
                o->val = ((u64)d2 << 32) | d3;
            }
        } else if (o->comptype == 5) {
            o->otherreg = (first >> 4) & 0xFu;
        } else if (o->comptype == 0 || o->comptype == 2) {
            GD(d);
            if (o->comptype == 0)
                o->memtype = (first >> 4) & 0xFu;
            else
                o->addrreg = (first >> 4) & 0xFu;
            o->rel = ((u64)(first & 0xFu) << 32) | d;
        } else if (o->comptype == 1) {
            o->memtype = (first >> 4) & 0xFu;
            o->ofsreg = first & 0xFu;
        } else if (o->comptype == 3) {
            o->addrreg = (first >> 4) & 0xFu;
            o->ofsreg = first & 0xFu;
        }
        break;
    case kNvSaveRestoreReg:
        o->reg = (first >> 16) & 0xFu;
        o->otherreg = (first >> 8) & 0xFu;
        o->mode = (first >> 4) & 0xFu;
        break;
    case kNvSaveRestoreMask:
        o->mode = (first >> 20) & 0xFu;
        o->mask16 = (u32)(first & 0xFFFFu);
        break;
    case kNvReadWriteStaticReg:
        o->imm = (first >> 4) & 0xFFu;
        o->reg = first & 0xFu;
        break;
    case kNvPauseProcess:
    case kNvResumeProcess:
        break;
    case kNvDebugLog:
        o->bitw = (first >> 16) & 0xFu;
        o->imm = (first >> 8) & 0xFu;
        if (o->bitw >= 8) {
            u32 d2 = 0;
            GD(d2);
            o->val = d2;
        } else if (o->imm == 0 || o->imm == 2) {
            GD(d);
            o->rel = d;
        }
        break;
    default:
        ok = false;
        break;
    }
#undef GD
    if (!ok)
        return false;
    *ip = p;
    return true;
}

static bool nvValidWidth(u32 bw) { return bw == 1 || bw == 2 || bw == 4 || bw == 8; }

static u64 nvMaskWidth(u64 v, u32 bw) {
    if (bw == 1) return v & 0xFFull;
    if (bw == 2) return v & 0xFFFFull;
    if (bw == 4) return v & 0xFFFFFFFFull;
    return v;
}

static u64 nvBaseFor(u32 memtype) {
    switch (memtype) {
    case 1: return g_heap_base;
    case 2: return g_main_base; /* alias of main: best effort */
    case 3: return 0;
    case 4: return 0;
    default: return g_main_base;
    }
}

static u64 nvAddr(u32 memtype, u64 rel) {
    if (memtype == 4)
        return rel;
    return nvBaseFor(memtype) + rel;
}

static bool nvCond(u32 cond, u64 a, u64 b) {
    switch (cond) {
    case 1: return a > b;
    case 2: return a >= b;
    case 3: return a < b;
    case 4: return a <= b;
    case 5: return a == b;
    case 6: return a != b;
    default: return false;
    }
}

static void nvSkipCond(const u32* w, u32 n, u32* ip, int* depth, bool is_if) {
    if (*depth <= 0)
        return;
    const int desired = *depth - 1;
    while (*depth > desired && *ip < n) {
        NvOp sop;
        if (!nvDecode(w, n, ip, &sop)) {
            *ip = n;
            return;
        }
        if (sop.begin_cond) {
            (*depth)++;
        } else if (sop.type == kNvEndCond) {
            if (!sop.is_else) {
                (*depth)--;
            } else if (is_if && *depth - 1 == desired) {
                break;
            }
        }
    }
}

/* Run one entry. Returns false when the entry cannot be evaluated at all. */
static void execEntry(SfEntry* ent, bool* wrote_code) {
    u64 regs[16] = {0};
    u32 loops[16] = {0};
    const u32* w = g_words + ent->start;
    const u32 n = ent->count;
    u32 ip = 0;
    int depth = 0;
    int steps = 0;
    NvOp op;
    while (ip < n && steps++ < 8192) {
        if (!nvDecode(w, n, &ip, &op))
            break;
        if (op.begin_cond)
            depth++;
        switch (op.type) {
        case kNvStoreStatic: {
            const u64 addr = nvAddr(op.memtype, op.rel + regs[op.reg & 15]);
            const u64 val = nvMaskWidth(op.val, op.bitw);
            if (memWriteRaw(addr, val, op.bitw, wrote_code)) {
                ent->ok++;
                ent->last_addr = addr;
                ent->last_val = val;
            } else {
                ent->fail++;
                ent->last_addr = addr;
            }
            break;
        }
        case kNvBeginCond: {
            const u64 rel = op.rel + (op.flag1 ? regs[op.ofsreg & 15] : 0);
            const u64 addr = nvAddr(op.memtype, rel);
            u64 src = 0;
            memRead(addr, &src, op.bitw);
            src = nvMaskWidth(src, op.bitw);
            const u64 cv = nvMaskWidth(op.val, op.bitw);
            if (!nvCond(op.condtype, src, cv))
                nvSkipCond(w, n, &ip, &depth, true);
            break;
        }
        case kNvEndCond:
            if (op.is_else)
                nvSkipCond(w, n, &ip, &depth, false);
            else if (depth > 0)
                depth--;
            break;
        case kNvControlLoop:
            if (op.start_loop) {
                regs[op.reg & 15] = op.imm;
                loops[op.reg & 15] = ip;
            } else {
                regs[op.reg & 15]--;
                if (regs[op.reg & 15] != 0)
                    ip = loops[op.reg & 15];
            }
            break;
        case kNvLoadRegStatic:
            regs[op.reg & 15] = op.val;
            break;
        case kNvLoadRegMem: {
            u64 addr = 0;
            if (op.mode == 1)
                addr = regs[op.reg & 15] + op.rel;
            else if (op.mode == 2)
                addr = regs[op.ofsreg & 15] + op.rel;
            else if (op.mode == 3)
                addr = nvAddr(op.memtype, regs[op.ofsreg & 15] + op.rel);
            else
                addr = nvAddr(op.memtype, op.rel);
            u64 v = 0;
            if (memRead(addr, &v, op.bitw))
                regs[op.reg & 15] = nvMaskWidth(v, op.bitw);
            else
                regs[op.reg & 15] = 0;
            break;
        }
        case kNvStoreStaticAddr: {
            u64 addr = regs[op.reg & 15];
            if (op.flag1)
                addr += regs[op.addroffs & 15];
            if (memWriteRaw(addr, nvMaskWidth(op.val, op.bitw), op.bitw, wrote_code)) {
                ent->ok++;
                ent->last_addr = addr;
                ent->last_val = nvMaskWidth(op.val, op.bitw);
            } else {
                ent->fail++;
                ent->last_addr = addr;
            }
            if (op.flag2)
                regs[op.reg & 15] += op.bitw;
            break;
        }
        case kNvMathStatic: {
            u64 r = regs[op.reg & 15];
            const u64 v = op.imm;
            switch (op.math) {
            case 0: r += v; break;
            case 1: r -= v; break;
            case 2: r *= v; break;
            case 3: r <<= (v & 63u); break;
            case 4: r >>= (v & 63u); break;
            default: break;
            }
            regs[op.reg & 15] = nvMaskWidth(r, op.bitw);
            break;
        }
        case kNvMathReg: {
            const u64 a = regs[op.otherreg & 15];
            const u64 b = op.has_imm ? nvMaskWidth(op.val, op.bitw) : regs[op.addrreg & 15];
            u64 res = 0;
            switch (op.math) {
            case 0: res = a + b; break;
            case 1: res = a - b; break;
            case 2: res = a * b; break;
            case 3: res = a << (b & 63u); break;
            case 4: res = a >> (b & 63u); break;
            case 5: res = a & b; break;
            case 6: res = a | b; break;
            case 7: res = ~a; break;
            case 8: res = a ^ b; break;
            default: res = a; break;
            }
            regs[op.reg & 15] = nvMaskWidth(res, op.bitw);
            break;
        }
        case kNvStoreRegAddr: {
            const u64 v = regs[op.strreg & 15];
            u64 addr = regs[op.addrreg & 15];
            if (op.ofstype == 1)
                addr += regs[op.ofsreg & 15];
            else if (op.ofstype == 2)
                addr += op.rel;
            else if (op.ofstype == 3)
                addr = nvAddr(op.memtype, regs[op.addrreg & 15]);
            else if (op.ofstype == 4)
                addr = nvAddr(op.memtype, op.rel);
            else if (op.ofstype == 5)
                addr = nvAddr(op.memtype, regs[op.addrreg & 15] + op.rel);
            if (memWriteRaw(addr, nvMaskWidth(v, op.bitw), op.bitw, wrote_code)) {
                ent->ok++;
                ent->last_addr = addr;
                ent->last_val = nvMaskWidth(v, op.bitw);
            } else {
                ent->fail++;
                ent->last_addr = addr;
            }
            if (op.flag1)
                regs[op.addrreg & 15] += op.bitw;
            break;
        }
        case kNvBeginRegCond: {
            const u64 src = nvMaskWidth(regs[op.reg & 15], op.bitw);
            u64 cv = 0;
            if (op.comptype == 4) {
                cv = nvMaskWidth(op.val, op.bitw);
            } else if (op.comptype == 5) {
                cv = nvMaskWidth(regs[op.otherreg & 15], op.bitw);
            } else {
                u64 addr = 0;
                if (op.comptype == 0)
                    addr = nvAddr(op.memtype, op.rel);
                else if (op.comptype == 1)
                    addr = nvAddr(op.memtype, regs[op.ofsreg & 15]);
                else if (op.comptype == 2)
                    addr = regs[op.addrreg & 15] + op.rel;
                else if (op.comptype == 3)
                    addr = regs[op.addrreg & 15] + regs[op.ofsreg & 15];
                u64 tmp = 0;
                memRead(addr, &tmp, op.bitw);
                cv = nvMaskWidth(tmp, op.bitw);
            }
            if (!nvCond(op.condtype, src, cv))
                nvSkipCond(w, n, &ip, &depth, true);
            break;
        }
        default:
            /* Unsupported opcode slipped in: stop this entry. */
            ip = n;
            break;
        }
    }
    ent->last_ok = ent->fail == 0 && ent->ok > 0;
}

/* ------------------------------------------------------------------ */
/* Main (module) base selection                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    u64 rel;
    u32 bitw;
    u8 is_load;
} NvRoot;

static NvRoot g_roots[SF_MAX_ROOTS];
static int g_root_n;

static bool opMainRel(const NvOp* op, u64* out) {
    if (op->memtype != 0)
        return false;
    switch (op->type) {
    case kNvStoreStatic:
    case kNvBeginCond:
        *out = op->rel;
        return true;
    case kNvLoadRegMem:
        if (op->mode == 0 || op->mode == 3) {
            *out = op->rel;
            return true;
        }
        return false;
    case kNvStoreRegAddr:
        if (op->ofstype == 4 || op->ofstype == 5) {
            *out = op->rel;
            return true;
        }
        return false;
    default:
        return false;
    }
}

static void collectRoots(void) {
    g_root_n = 0;
    for (int e = 0; e < g_entry_n; e++) {
        const SfEntry* en = &g_entries[e];
        u32 ip = 0;
        int guard = 0;
        while (ip < en->count && guard++ < SF_MAX_WORDS) {
            NvOp op;
            if (!nvDecode(g_words + en->start, en->count, &ip, &op))
                break;
            u64 rel = 0;
            if (!opMainRel(&op, &rel))
                continue;
            bool exists = false;
            for (int j = 0; j < g_root_n; j++) {
                if (g_roots[j].rel == rel) {
                    exists = true;
                    break;
                }
            }
            if (exists || g_root_n >= SF_MAX_ROOTS)
                continue;
            g_roots[g_root_n].rel = rel;
            g_roots[g_root_n].bitw = nvValidWidth(op.bitw) ? op.bitw : 4;
            g_roots[g_root_n].is_load = (op.type == kNvLoadRegMem);
            g_root_n++;
        }
    }
}

static bool looksLikePointer(u64 v) {
    if (v < 0x1000ull || v > 0x0001000000000000ull)
        return false;
    if (v & 3ull)
        return false;
    return regionReadable(v);
}

__attribute__((unused)) static int scoreBase(u64 base, int* out_code_hits) {
    int pv = 0, rd = 0, cx = 0;
    for (int i = 0; i < g_root_n; i++) {
        const u64 addr = base + g_roots[i].rel;
        if (g_roots[i].is_load) {
            u64 v = 0;
            if (!memRead(addr, &v, g_roots[i].bitw))
                continue;
            rd++;
            if (looksLikePointer(v))
                pv++;
        } else {
            if (regionExecutable(addr))
                cx++;
        }
    }
    if (out_code_hits)
        *out_code_hits = cx;
    return pv * 4 + cx * 2 + rd;
}

static u32 regionTypeAt(u64 a) {
    MemoryInfo mi;
    if (!queryMem(a, &mi))
        return MemType_Unmapped;
    return mi.type;
}

/* Behavioural score of one candidate base: evaluate every supported native
 * entry in dry-run mode and count where its writes would land. The correct
 * main-module base is the one whose cheats write into writable data instead of
 * unmapped space or somebody else's code. This keeps the engine game-agnostic
 * (no per-title offsets or hard-coded bases). */
static int dryScoreBase(u64 base) {
    g_main_base = base;
    g_dry_run = true;
    g_dry_good = g_dry_code = g_dry_bad = 0;
    for (int i = 0; i < g_entry_n; i++) {
        SfEntry* e = &g_entries[i];
        if (!e->supported || e->kind == 1)
            continue;
        bool wc = false;
        execEntry(e, &wc);
    }
    g_dry_run = false;
    return (int)g_dry_good * 6 + (int)g_dry_code - (int)g_dry_bad * 3;
}

/* Recorded per-candidate results, for the overlay's diagnostic log. */
static u64 g_cand_base[SF_MAX_CODE_BASES];
static int g_cand_score[SF_MAX_CODE_BASES];
static int g_cand_n;

static void selectMainBase(void) {
    const u64 self = (u64)(uintptr_t)&kaihenModuleObject;
    u64 self_base = 0;
    {
        MemoryInfo smi;
        u32 page = 0;
        if (R_SUCCEEDED(svcQueryMemory(&smi, &page, self)) && smi.size &&
            self >= smi.addr && self < smi.addr + smi.size)
            self_base = smi.addr;
    }
    g_heap_base = regionBaseOfType(MemType_Heap);

    u64 best = 0;
    int best_score = -1000000;
    g_cand_n = 0;
    for (int i = 0; i < g_code_base_n && i < SF_MAX_CODE_BASES; i++) {
        const u64 base = g_code_bases[i];
        if (self_base && base == self_base)
            continue; /* our own module is never the game's main */
        int score = dryScoreBase(base);
        /* the game's own .text is mapped as MemType_CodeStatic */
        if (regionTypeAt(base) == MemType_CodeStatic)
            score += 4;
        if (g_cand_n < SF_MAX_CODE_BASES) {
            g_cand_base[g_cand_n] = base;
            g_cand_score[g_cand_n] = score;
            g_cand_n++;
        }
        if (score > best_score || (score == best_score && (!best || base < best))) {
            best_score = score;
            best = base;
        }
    }
    /* keep the candidates ordered by score, highest first (insertion sort) */
    for (int i = 1; i < g_cand_n; i++) {
        const u64 b = g_cand_base[i];
        const int s = g_cand_score[i];
        int j = i - 1;
        while (j >= 0 && g_cand_score[j] < s) {
            g_cand_base[j + 1] = g_cand_base[j];
            g_cand_score[j + 1] = g_cand_score[j];
            j--;
        }
        g_cand_base[j + 1] = b;
        g_cand_score[j + 1] = s;
    }
    if (!best)
        best = regionBaseOfType(MemType_CodeStatic);
    g_main_base = best;

    for (int i = 0; i < g_entry_n; i++) {
        SfEntry* e = &g_entries[i];
        e->ok = 0;
        e->fail = 0;
        e->last_ok = 0;
        e->last_addr = 0;
        e->last_val = 0;
    }
}

static bool entrySupported(const SfEntry* en) {
    if (en->kind == 1)
        return en->rec_n > 0; /* SFCE group: resolved per record at runtime */
    u32 ip = 0;
    int guard = 0;
    while (ip < en->count && guard++ < SF_MAX_WORDS) {
        NvOp op;
        if (!nvDecode(g_words + en->start, en->count, &ip, &op))
            return false;
        switch (op.type) {
        case kNvStoreStatic:
        case kNvBeginCond:
        case kNvEndCond:
        case kNvControlLoop:
        case kNvLoadRegStatic:
        case kNvLoadRegMem:
        case kNvStoreStaticAddr:
        case kNvMathStatic:
        case kNvMathReg:
        case kNvStoreRegAddr:
        case kNvBeginRegCond:
        case kNvDebugLog:
            if (!nvValidWidth(op.bitw) && op.type != kNvEndCond &&
                op.type != kNvControlLoop && op.type != kNvLoadRegStatic &&
                op.type != kNvMathStatic)
                return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Tick loop                                                           */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* SFCE record execution (value / pointer-chain writes)                */
/* ------------------------------------------------------------------ */

static u32 sfceWidth(u32 type) {
    switch (type) {
    case 2: case 7: return 1;           /* u8  / s8  */
    case 1: case 8: return 2;           /* u16 / s16 */
    case 3: case 0: case 6: return 4;   /* f32 / u32 / s32 */
    case 4: case 5: case 9: return 8;   /* f64 / u64 / s64 */
    default: return 0;
    }
}

/* Fast direct memory access (validated with a one-block svcQueryMemory cache). */
static bool fastReadU64(u64 addr, u64* out) {
    if (!out)
        return false;
    u32 perm = 0, type = 0;
    if (!fastCheck(addr, 8, &perm, &type))
        return false;
    if (type == MemType_Unmapped)
        return false;
    if (!(perm & Perm_R) && !(perm & Perm_W))
        return false;
    if ((perm & Perm_X) && !(perm & Perm_W))
        return false; /* executable pages may refuse reads */
    __builtin_memcpy(out, (const void*)(uintptr_t)addr, 8);
    return true;
}

static bool fastReadVal(u64 addr, u32 bw, u64* out) {
    if (!out || (bw != 1 && bw != 2 && bw != 4 && bw != 8))
        return false;
    u32 perm = 0, type = 0;
    if (!fastCheck(addr, bw, &perm, &type))
        return false;
    if (type == MemType_Unmapped)
        return false;
    if (!(perm & Perm_R) && !(perm & Perm_W))
        return false;
    if ((perm & Perm_X) && !(perm & Perm_W))
        return false;
    const volatile u8* p = (const volatile u8*)(uintptr_t)addr;
    u64 v = 0;
    for (u32 i = 0; i < bw; i++)
        v |= (u64)p[i] << (i * 8);
    *out = v;
    return true;
}

static bool fastWritable(u64 addr, u32 bw) {
    u32 perm = 0, type = 0;
    if (!fastCheck(addr, bw, &perm, &type))
        return false;
    if (type == MemType_Unmapped || (perm & Perm_X))
        return false;
    return (perm & Perm_W) != 0;
}

static u64 widthMask(u32 bw) {
    if (bw == 1) return 0xFFull;
    if (bw == 2) return 0xFFFFull;
    if (bw == 4) return 0xFFFFFFFFull;
    return ~0ull;
}

/* Walk a saved pointer chain starting from one anchor slot. */
static bool chainFrom(const SfSfceRec* r, u64 anchor, u64* out) {
    if (!anchor || r->noffs < 1 || r->noffs > 5)
        return false;
    u64 cur = 0;
    if (!fastReadU64(anchor, &cur) || !cur)
        return false;
    for (u32 k = 0; k < r->noffs; k++) {
        if (k + 1 < r->noffs) {
            u64 nv = 0;
            const u64 slot = cur + r->off[k];
            if (slot < cur || !fastReadU64(slot, &nv) || !nv)
                return false;
            cur = nv;
        } else {
            cur += r->off[k];
        }
    }
    if (cur < 0x10000ull)
        return false;
    const u32 bw = sfceWidth(r->type);
    if (!bw || !fastWritable(cur, bw))
        return false;
    *out = cur;
    return true;
}

/* v8: a saved pointer row keeps the module index + offset of the session that
 * saved it. Module layout/order changes between launches, so try every module
 * base with the saved offset, then a lazily rescanned slot (below), before
 * giving up. This is fully game-agnostic. */
static bool sfceTarget(const SfSfceRec* r, u64* out) {
    if (!r->ptr) {
        u64 t = r->addr;
        if (!t && r->anchor_off && g_main_base)
            t = g_main_base + r->anchor_off;
        if (!t)
            return false;
        *out = t;
        return true;
    }
    u64 t = 0;
    if (r->rb_state == 2 && r->rb_slot && chainFrom(r, r->rb_slot, &t)) {
        *out = t;
        return true;
    }
    if (r->anchor_off && g_main_base && chainFrom(r, g_main_base + r->anchor_off, &t)) {
        *out = t;
        return true;
    }
    if (r->anchor_off) {
        for (int i = 0; i < g_code_base_n; i++) {
            const u64 b = g_code_bases[i];
            if (!b || b == g_main_base)
                continue;
            if (chainFrom(r, b + r->anchor_off, &t)) {
                *out = t;
                return true;
            }
        }
    }
    if (r->anchor_abs && chainFrom(r, r->anchor_abs, &t)) {
        *out = t;
        return true;
    }
    return false;
}

/* Structural check used by the rebind scan: the slot's pointer chain must walk
 * through readable memory and end in a writable data cell of the record width. */
static bool rebindChainVal(const SfSfceRec* r, u64 slot, u64* out_val) {
    u64 cur = 0;
    if (!fastReadU64(slot, &cur) || !cur || (cur & 3ull))
        return false;
    for (u32 k = 0; k < r->noffs; k++) {
        if (k + 1 < r->noffs) {
            u64 nv = 0;
            const u64 next = cur + r->off[k];
            if (next < cur || !fastReadU64(next, &nv) || !nv || (nv & 3ull))
                return false;
            cur = nv;
        } else {
            cur += r->off[k];
        }
    }
    if (cur < 0x10000ull)
        return false;
    const u32 bw = sfceWidth(r->type);
    if (!bw || !fastWritable(cur, bw))
        return false;
    u64 v = 0;
    if (!fastReadVal(cur, bw, &v))
        return false;
    if (out_val)
        *out_val = v;
    return true;
}

#define SF_REBIND_BUDGET (16u * 1024u * 1024u)

static void rebindStep(SfSfceRec* r) {
    if (r->rb_state == 2)
        return;
    if (!r->ptr || r->noffs < 1 || r->noffs > 5) {
        r->rb_state = 2;
        return;
    }
    if (r->rb_state == 0) {
        r->rb_state = 1;
        r->rb_region = 0;
        r->rb_cursor = 0x1000;
        r->rb_slot = 0;
        r->rb_cand_slot = 0;
        r->rb_cand_cnt = 0;
        r->rb_hits = 0;
    }
    const u64 self = (u64)(uintptr_t)&kaihenModuleObject;
    const u32 bw = sfceWidth(r->type);
    const u64 want = r->value & widthMask(bw);
    u64 budget = SF_REBIND_BUDGET;
    while (budget >= 8) {
        if (r->rb_cursor < 0x1000 || r->rb_cursor >= 0x0001000000000000ull)
            break;
        MemoryInfo mi;
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&mi, &page, r->rb_cursor))) {
            r->rb_cursor = 0; /* terminal: query failed */
            break;
        }
        if (mi.size == 0) {
            const u64 next = (r->rb_cursor + 0x1000) & ~0xFFFull;
            if (next <= r->rb_cursor) {
                r->rb_cursor = 0;
                break;
            }
            r->rb_cursor = next;
            continue;
        }
        const u64 rbase = mi.addr;
        const u64 rend = mi.addr + mi.size;
        if (r->rb_cursor < rbase)
            r->rb_cursor = rbase;
        if (r->rb_cursor >= rend || (mi.perm & Perm_R) == 0 || (mi.perm & Perm_W) == 0 ||
            (mi.perm & Perm_X) || (self >= rbase && self < rend)) {
            r->rb_cursor = rend;
            continue;
        }
        u64 cur = (r->rb_cursor + 7) & ~7ull;
        while (cur + 8 <= rend && budget >= 8) {
            const u64 v = *(const volatile u64*)(uintptr_t)cur;
            if (v && !(v & 3ull) && v < 0x0001000000000000ull) {
                u64 val = 0;
                if (rebindChainVal(r, cur, &val)) {
                    if (r->value != 0 && (val & widthMask(bw)) == want) {
                        r->rb_hits++;
                        r->rb_slot = cur;
                        r->rb_state = 2;
                        return;
                    }
                    r->rb_cand_cnt++;
                    if (r->rb_cand_cnt == 1)
                        r->rb_cand_slot = cur;
                }
            }
            cur += 8;
            budget -= 8;
        }
        r->rb_cursor = (cur + 8 <= rend) ? cur : rend;
        if (budget < 8)
            return; /* continue next tick */
    }
    /* finished: exact-value hit wins, else a unique structural chain */
    if (!r->rb_slot && r->rb_cand_cnt == 1)
        r->rb_slot = r->rb_cand_slot;
    r->rb_state = 2;
}

static void execSfceEntry(SfEntry* ent) {
    u64 first_addr = 0, first_val = 0;
    u32 ok = 0, fail = 0;
    const int last = (int)ent->rec_start + (int)ent->rec_n;
    for (int i = (int)ent->rec_start; i < last && i < g_rec_n; i++) {
        SfSfceRec* r = &g_recs[i];
        const u32 bw = sfceWidth(r->type);
        u64 target = 0;
        bool chain_ok = bw && sfceTarget(r, &target);
        if (bw && !chain_ok) {
            if (r->rb_state != 2) {
                rebindStep(r);
                if (r->rb_state == 2)
                    chain_ok = sfceTarget(r, &target);
            }
        } else if (chain_ok && r->rb_state == 1) {
            r->rb_state = 2; /* resolved directly: stop any pending scan */
        }
        if (!chain_ok) {
            fail++;
            continue;
        }
        if (!first_addr)
            first_addr = target;
        if (r->lock) {
            if (memWriteRaw(target, r->value, bw, NULL)) {
                ok++;
                first_val = r->value;
            } else {
                fail++;
            }
        } else {
            u64 v = 0;
            if (memRead(target, &v, bw)) {
                ok++;
                first_val = v;
            } else {
                fail++;
            }
        }
    }
    ent->ok = ok;
    ent->fail = fail;
    ent->last_ok = ok > 0 ? 1 : 0;
    ent->last_addr = first_addr;
    ent->last_val = first_val;
    /* Locked records have to be rewritten by every tick; only a group without
     * any lock record counts as finished. */
    bool any_lock = false;
    for (int i = (int)ent->rec_start; i < last && i < g_rec_n; i++) {
        if (g_recs[i].lock)
            any_lock = true;
    }
    ent->code_done = (ok > 0 && !any_lock) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* v8 Cheat Engine: memory scan + watch/lock table                     */
/* ------------------------------------------------------------------ */

typedef struct {
    u64 addr;
    u64 val; /* value seen when the hit was recorded (for changed/unchanged) */
} SfScanHit;

typedef struct {
    u8 used, width, is_float, lock, on;
    u8 type;      /* 0 u32,1 u16,2 u8,3 f32,4 f64,5 u64,6 s32,7 s8,8 s16,9 s64 */
    u8 ptr;       /* 1 = pointer chain watch */
    u8 noffs;     /* pointer chain depth (1..5) */
    u32 off[5];   /* per-level offsets */
    u64 anchor_off; /* anchor slot offset from g_main_base */
    u64 addr, value;
    char name[48];
} SfWatch;

static SfScanHit g_scan[SF_MAX_SCAN];
static int g_scan_n;
static u32 g_scan_width;
static u8 g_scan_is_float;
static u32 g_scan_type;
static u64 g_scan_first_value;
static u64 g_scan_bytes;      /* diagnostics of the last scan (v17) */
static u32 g_scan_regions;
static u32 g_scan_ms;
static u8 g_scan_trunc;
static u8 g_scan_query_err;   /* svcQueryMemory failed during the walk */
static SfWatch g_watch[SF_MAX_WATCH];

/* ---- v12 type helpers (type ids match the overlay / old SeedFusion CE) ---- */
static u32 sfTypeWidth(u32 t) {
    switch (t) {
    case 1: case 8: return 2; /* u16 / s16 */
    case 2: case 7: return 1; /* u8 / s8 */
    case 3: case 0: case 6: return 4; /* f32 / u32 / s32 */
    case 4: case 5: case 9: return 8; /* f64 / u64 / s64 */
    default: return 0;
    }
}
static u8 sfTypeIsFloat(u32 t) { return (t == 3 || t == 4) ? 1 : 0; }
static u32 sfTypeForWidth(u32 width, u8 is_float) {
    if (is_float) return width == 8 ? 4 : 3;
    if (width == 8) return 5;
    if (width == 4) return 0;
    if (width == 2) return 1;
    if (width == 1) return 2;
    return 0xFFFFFFFFu;
}

static float f32FromBits(u64 v) {
    union { u32 u; float f; } x;
    x.u = (u32)v;
    return x.f;
}

static double f64FromBits(u64 v) {
    union { u64 u; double d; } x;
    x.u = v;
    return x.d;
}

static int scanCmpT(u32 type, u64 a, u64 b) {
    const u32 width = sfTypeWidth(type);
    if (type == 3) {
        const float fa = f32FromBits(a), fb = f32FromBits(b);
        return fa < fb ? -1 : (fa > fb ? 1 : 0);
    }
    if (type == 4) {
        const double da = f64FromBits(a), db = f64FromBits(b);
        return da < db ? -1 : (da > db ? 1 : 0);
    }
    const u64 m = widthMask(width);
    a &= m;
    b &= m;
    if (type == 6) { /* s32 */
        const s64 sa = (s64)(s32)(u32)a, sb = (s64)(s32)(u32)b;
        return sa < sb ? -1 : (sa > sb ? 1 : 0);
    }
    if (type == 7) { /* s8 */
        const s64 sa = (s64)(s8)(u8)a, sb = (s64)(s8)(u8)b;
        return sa < sb ? -1 : (sa > sb ? 1 : 0);
    }
    if (type == 8) { /* s16 */
        const s64 sa = (s64)(s16)(u16)a, sb = (s64)(s16)(u16)b;
        return sa < sb ? -1 : (sa > sb ? 1 : 0);
    }
    if (type == 9) { /* s64 */
        const s64 sa = (s64)a, sb = (s64)b;
        return sa < sb ? -1 : (sa > sb ? 1 : 0);
    }
    return a < b ? -1 : (a > b ? 1 : 0);
}

/* cmp: 0 ==, 1 !=, 2 >, 3 <, 4 >=, 5 <=, 6 changed, 7 increased, 8 decreased, 9 unchanged */
static bool scanMatchT(u32 type, u32 cmp, u64 oldv, u64 newv, u64 want) {
    const int c = scanCmpT(type, newv, want);
    switch (cmp) {
    case 0: return c == 0;
    case 1: return c != 0;
    case 2: return c > 0;
    case 3: return c < 0;
    case 4: return c >= 0;
    case 5: return c <= 0;
    case 6: return newv != oldv;
    case 7: return c > 0;
    case 8: return c < 0;
    case 9: return newv == oldv;
    default: return false;
    }
}

/* v17: one aligned 64-bit load feeds two u32 (or four u16 / eight u8)
 * candidates, and the scan records how long/how much it examined so the
 * overlay can tell "no match" from "timed out". */
static inline void scanHitAdd(u32 type, u64 addr, u64 v, u64 want) {
    if (g_scan_n >= SF_MAX_SCAN)
        return;
    if (scanMatchT(type, 0, v, v, want)) {
        g_scan[g_scan_n].addr = addr;
        g_scan[g_scan_n].val = v;
        g_scan_n++;
    }
}

/* a0 = type id (0..9), a1 = query value */
static u32 doScanFirst(u32 type, u64 value) {
    g_scan_n = 0;
    g_scan_width = sfTypeWidth(type);
    g_scan_type = type;
    g_scan_is_float = sfTypeIsFloat(type);
    g_scan_first_value = 0;
    g_scan_bytes = 0;
    g_scan_regions = 0;
    g_scan_ms = 0;
    g_scan_trunc = 0;
    g_scan_query_err = 0;
    const u32 width = g_scan_width;
    if (!width || type >= 10)
        return 0;
    g_scan_first_value = value;
    const u64 self = (u64)(uintptr_t)&g_Link;
    const u64 start_tick = armGetSystemTick();
    u64 addr = 0x1000;
    for (int guard = 0; guard < SF_QUERY_GUARD && g_scan_n < SF_MAX_SCAN; guard++) {
        MemoryInfo mi;
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&mi, &page, addr))) {
            g_scan_query_err = 1;
            break;
        }
        if (mi.size == 0) {
            addr = (addr + 0x1000) & ~0xFFFull;
            if (addr <= 0x1000)
                break;
            continue;
        }
        const u64 rbase = mi.addr;
        const u64 rend = mi.addr + mi.size;
        if (rend <= addr)
            break;
        if (mi.type != MemType_Unmapped && (mi.perm & Perm_W) && (mi.perm & Perm_R) &&
            !(mi.perm & Perm_X) && !(self >= rbase && self < rend)) {
            g_scan_regions++;
            u64 cur = rbase;
            for (; cur + 8 <= rend && g_scan_n < SF_MAX_SCAN; cur += 8) {
                const u64 w = *(const volatile u64*)(uintptr_t)cur;
                if (width == 4) {
                    scanHitAdd(type, cur, (u64)(u32)w, value);
                    if (g_scan_n < SF_MAX_SCAN)
                        scanHitAdd(type, cur + 4, (u64)(u32)(w >> 32), value);
                } else if (width == 8) {
                    scanHitAdd(type, cur, w, value);
                } else if (width == 2) {
                    for (int k = 0; k < 8 && g_scan_n < SF_MAX_SCAN; k += 2)
                        scanHitAdd(type, cur + (u64)k, (w >> (k * 8)) & 0xFFFFull, value);
                } else {
                    for (int k = 0; k < 8 && g_scan_n < SF_MAX_SCAN; k++)
                        scanHitAdd(type, cur + (u64)k, (w >> (k * 8)) & 0xFFull, value);
                }
            }
            g_scan_bytes += cur - rbase;
            for (; cur + width <= rend && g_scan_n < SF_MAX_SCAN; cur += width) {
                const volatile u8* p = (const volatile u8*)(uintptr_t)cur;
                u64 v = 0;
                for (u32 b = 0; b < width; b++)
                    v |= (u64)p[b] << (b * 8);
                scanHitAdd(type, cur, v, value);
            }
        }
        addr = rend;
        if (addr >= 0x0001000000000000ull)
            break;
    }
    if (g_scan_n >= SF_MAX_SCAN)
        g_scan_trunc = 1;
    const u64 freq = armGetSystemTickFreq();
    const u64 dt = armGetSystemTick() - start_tick;
    g_scan_ms = freq ? (u32)((dt * 1000ull) / freq) : 0;
    return (u32)g_scan_n;
}

static u32 doScanNext(u32 type, u64 value, u32 cmp) {
    if (type != g_scan_type)
        return (u32)g_scan_n; /* type changed without a fresh scan: keep list */
    const u32 width = g_scan_width;
    int out = 0;
    for (int i = 0; i < g_scan_n; i++) {
        u64 nv = 0;
        if (!fastReadVal(g_scan[i].addr, width, &nv))
            continue;
        if (scanMatchT(type, cmp, g_scan[i].val, nv, value)) {
            g_scan[out].addr = g_scan[i].addr;
            g_scan[out].val = nv;
            out++;
        }
    }
    g_scan_n = out;
    return (u32)g_scan_n;
}

/* ---- v12 pointer scan (bounded incremental BFS) ------------------------- */
#define SF_PTR_MAX_DEPTH 5
#define SF_PTR_MAX_CHAINS 64
#define SF_PTR_MAX_NODES 32768
#define SF_PTR_HASH_SIZE (1u << 16)
#define SF_PTR_STEP_BYTES (16ull * 1024ull * 1024ull)
#define SF_PTR_MODULE_SPAN 0x4000000ull
#define SF_PTR_MAX_ADDR 0x0001000000000000ull

typedef struct {
    u64 addr;
    u32 offs[SF_PTR_MAX_DEPTH];
    u8 n;
    u8 pad[3];
} SfPtrNode;

typedef struct {
    u64 anchor_off;
    u64 anchor_abs;
    u32 offs[SF_PTR_MAX_DEPTH];
    u8 n;
} SfPtrChain;

static SfPtrNode g_ptr_buf_a[SF_PTR_MAX_NODES];
static SfPtrNode g_ptr_buf_b[SF_PTR_MAX_NODES];
static SfPtrNode* g_ptr_frontier = g_ptr_buf_a;
static SfPtrNode* g_ptr_next = g_ptr_buf_b;
static u64 g_ptr_seen[SF_PTR_HASH_SIZE];
static SfPtrChain g_ptr_chains[SF_PTR_MAX_CHAINS];
static int g_ptr_front_n, g_ptr_next_n, g_ptr_chain_n;
static u8 g_ptr_running, g_ptr_done, g_ptr_ok, g_ptr_phase, g_ptr_max_depth;
static u32 g_ptr_level, g_ptr_max_off;
static u64 g_ptr_target, g_ptr_cur;
static u64 g_ptr_scanned;   /* bytes actually examined, for diagnostics */
static u32 g_ptr_regions;   /* regions that passed the filters */
static u32 g_ptr_hits;      /* slots whose value landed inside the offset window */
static char g_ptr_status[128] = "未开始";

static void ensureMainBase(void) {
    if (!g_main_base) {
        scanRegions();
        selectMainBase();
    }
}

static int ptrNodeCmp(const void* a, const void* b) {
    const SfPtrNode* na = (const SfPtrNode*)a;
    const SfPtrNode* nb = (const SfPtrNode*)b;
    return na->addr < nb->addr ? -1 : (na->addr > nb->addr ? 1 : 0);
}

static void ptrSetStatus(const char* msg) {
    int n = 0;
    while (msg && msg[n] && n < (int)sizeof(g_ptr_status) - 1) {
        g_ptr_status[n] = msg[n];
        n++;
    }
    g_ptr_status[n] = 0;
}

static void ptrSeenClear(void) {
    memset(g_ptr_seen, 0, sizeof(g_ptr_seen));
}

static void ptrFinish(u8 ok, const char* msg) {
    g_ptr_running = 0;
    g_ptr_done = 1;
    g_ptr_ok = ok;
    ptrSetStatus(msg);
}

static void ptrProcessValue(u64 slot, u64 v, u8 anchor) {
    if (g_ptr_front_n <= 0)
        return;
    const u64 lo_addr = g_ptr_frontier[0].addr;
    const u64 hi_front = g_ptr_frontier[g_ptr_front_n - 1].addr;
    const u64 hi = v + (u64)g_ptr_max_off;
    if (hi < v || v > hi_front || hi < lo_addr)
        return;
    int lo = 0, hi_i = g_ptr_front_n;
    while (lo < hi_i) {
        const int mid = lo + ((hi_i - lo) >> 1);
        if (g_ptr_frontier[mid].addr < v)
            lo = mid + 1;
        else
            hi_i = mid;
    }
    for (int idx = lo; idx < g_ptr_front_n; idx++) {
        const SfPtrNode* nd = &g_ptr_frontier[idx];
        if (nd->addr > hi)
            break;
        const u64 d = nd->addr - v;
        if (d > (u64)g_ptr_max_off)
            break;
        g_ptr_hits++;
        if ((int)nd->n + 1 > (int)g_ptr_max_depth)
            continue;
        if (anchor) {
            /* Caller already restricted this region to static module memory. */
            int same = 0;
            for (int c = 0; c < g_ptr_chain_n; c++) {
                if (g_ptr_chains[c].anchor_abs == slot)
                    same++;
            }
            if (same >= 2)
                continue;
            if (g_ptr_chain_n >= SF_PTR_MAX_CHAINS)
                return;
            SfPtrChain* c = &g_ptr_chains[g_ptr_chain_n++];
            memset(c, 0, sizeof(*c));
            c->anchor_abs = slot;
            c->anchor_off = slot - g_main_base;
            c->offs[0] = (u32)d;
            c->n = 1;
            for (int k = 0; k < (int)nd->n && c->n < SF_PTR_MAX_DEPTH; k++)
                c->offs[c->n++] = nd->offs[k];
        } else {
            if (g_ptr_level >= (u32)g_ptr_max_depth)
                continue;
            if (g_ptr_next_n >= SF_PTR_MAX_NODES)
                continue;
            u64 h = (slot >> 3) * 11400714819323198485ull;
            u32 hi_hash = (u32)(h >> 48);
            bool dup = false;
            for (int probe = 0; probe < 32; probe++) {
                const u32 idx = (hi_hash + (u32)probe) & (SF_PTR_HASH_SIZE - 1);
                if (g_ptr_seen[idx] == 0) {
                    g_ptr_seen[idx] = slot ? slot : 1;
                    break;
                }
                if (g_ptr_seen[idx] == slot) {
                    dup = true;
                    break;
                }
                if (probe == 31)
                    dup = true;
            }
            if (dup)
                continue;
            SfPtrNode* nn = &g_ptr_next[g_ptr_next_n++];
            memset(nn, 0, sizeof(*nn));
            nn->addr = slot;
            nn->offs[0] = (u32)d;
            nn->n = 1;
            for (int k = 0; k < (int)nd->n && nn->n < SF_PTR_MAX_DEPTH; k++)
                nn->offs[nn->n++] = nd->offs[k];
        }
    }
}

static void ptrEndLevel(void) {
    if (g_ptr_chain_n >= SF_PTR_MAX_CHAINS) {
        char msg[128];
        snprintf(msg, sizeof(msg), "指针扫描完成：已达 %d 条指针链上限", g_ptr_chain_n);
        ptrFinish(1, msg);
        return;
    }
    if (g_ptr_level < (u32)g_ptr_max_depth && g_ptr_next_n > 0) {
        SfPtrNode* tmp = g_ptr_frontier;
        g_ptr_frontier = g_ptr_next;
        g_ptr_next = tmp;
        g_ptr_front_n = g_ptr_next_n;
        g_ptr_next_n = 0;
        ptrSeenClear();
        qsort(g_ptr_frontier, (size_t)g_ptr_front_n, sizeof(SfPtrNode), ptrNodeCmp);
        g_ptr_level++;
        g_ptr_phase = 0;
        g_ptr_cur = 0x1000;
        char msg[128];
        snprintf(msg, sizeof(msg), "深度 %u/%u · 候选 %d · 链 %d", g_ptr_level,
                 (unsigned)g_ptr_max_depth, g_ptr_front_n, g_ptr_chain_n);
        ptrSetStatus(msg);
        return;
    }
    if (g_ptr_chain_n > 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "扫描完成：共 %d 条指针链（最大深度 %u 层）", g_ptr_chain_n,
                 (unsigned)g_ptr_level);
        ptrFinish(1, msg);
    } else {
        char msg[128];
        snprintf(msg, sizeof(msg), "扫描完成：未找到可用指针链（区 %u/%lluMB/命中%u）", g_ptr_regions,
                 (unsigned long long)(g_ptr_scanned >> 20), g_ptr_hits);
        ptrFinish(0, msg);
    }
}

static void ptrSelfSpan(u64* lo, u64* hi) {
    const u64 addrs[] = {
        (u64)(uintptr_t)&g_Link,
        (u64)(uintptr_t)&g_scan[0],
        (u64)(uintptr_t)&g_scan[SF_MAX_SCAN - 1],
        (u64)(uintptr_t)&g_watch[0],
        (u64)(uintptr_t)&g_watch[SF_MAX_WATCH - 1],
        (u64)(uintptr_t)&g_ptr_buf_a[0],
        (u64)(uintptr_t)&g_ptr_buf_a[SF_PTR_MAX_NODES - 1],
        (u64)(uintptr_t)&g_ptr_buf_b[0],
        (u64)(uintptr_t)&g_ptr_buf_b[SF_PTR_MAX_NODES - 1],
        (u64)(uintptr_t)&g_ptr_seen[0],
        (u64)(uintptr_t)&g_ptr_seen[SF_PTR_HASH_SIZE - 1],
        (u64)(uintptr_t)&g_ptr_chains[0],
        (u64)(uintptr_t)&g_ptr_chains[SF_PTR_MAX_CHAINS - 1],
        (u64)(uintptr_t)&kaihenModuleObject,
    };
    u64 l = ~0ull, r = 0;
    for (size_t i = 0; i < sizeof(addrs) / sizeof(addrs[0]); i++) {
        if (addrs[i] < l) l = addrs[i];
        if (addrs[i] > r) r = addrs[i];
    }
    *lo = l & ~0xFFFull;
    *hi = (r + 0x100) & ~0xFFFull;
}

static bool ptrRegionUsable(u64 rbase, u64 rend, const MemoryInfo* mi, u8 anchor, u64 stack_addr) {
    if (mi->type == MemType_Unmapped || mi->size == 0)
        return false;
    if (!(mi->perm & Perm_R))
        return false;
    if (mi->perm & Perm_X)
        return false;
    if (!anchor && !(mi->perm & Perm_W))
        return false;
    u64 self_lo = 0, self_hi = 0;
    ptrSelfSpan(&self_lo, &self_hi);
    if (rbase < self_hi && rend > self_lo)
        return false;
    if (stack_addr >= rbase && stack_addr < rend)
        return false;
    if (rbase >= SF_PTR_MAX_ADDR)
        return false;
    return true;
}

static bool ptrStaticRegion(const MemoryInfo* mi) {
    switch (mi->type) {
    case MemType_CodeStatic:
    case MemType_CodeMutable:
    case MemType_ModuleCodeStatic:
    case MemType_ModuleCodeMutable:
    case MemType_CodeReadOnly:
    case MemType_CodeWritable:
        return true;
    default:
        return false;
    }
}

static u32 ptrStep(void) {
    if (!g_ptr_running) {
        return 0;
    }
    u64 budget = SF_PTR_STEP_BYTES;
    u64 stack_probe = 0;
    const u64 stack_addr = (u64)(uintptr_t)&stack_probe;
    int guard = 0;
    while (budget >= 8 && g_ptr_running && guard++ < SF_QUERY_GUARD) {
        if (g_ptr_phase == 0) {
            /* Anchor pass: static module memory anywhere in the process, not a
             * fixed window around main_base (big games put .data/.bss far past
             * 64 MB, and helper modules live in their own mappings). */
            if (g_ptr_cur >= SF_PTR_MAX_ADDR) {
                g_ptr_phase = 1;
                g_ptr_cur = 0x1000;
                continue;
            }
            MemoryInfo mi;
            u32 page = 0;
            if (R_FAILED(svcQueryMemory(&mi, &page, g_ptr_cur)) || mi.size == 0) {
                /* v16: svcQueryMemory only fails outside the valid VA space;
                 * crawling +0x1000 here walked the 256TB hole at 256MB per
                 * poll and made pointer scans time out. Treat it as the end. */
                g_ptr_phase = 1;
                g_ptr_cur = 0x1000;
                continue;
            }
            const u64 rbase = mi.addr;
            const u64 rend = mi.addr + mi.size;
            if (rend <= g_ptr_cur) {
                g_ptr_phase = 1;
                g_ptr_cur = 0x1000;
                continue;
            }
            u64 scan_hi = rend;
            if (!ptrRegionUsable(rbase, rend, &mi, 1, stack_addr) || !ptrStaticRegion(&mi)) {
                g_ptr_cur = scan_hi;
                continue;
            }
            g_ptr_regions++;
            u64 cur = g_ptr_cur > rbase ? g_ptr_cur : rbase;
            if (cur & 7)
                cur = (cur + 7) & ~7ull;
            while (cur + 8 <= scan_hi && budget >= 8) {
                u64 v = 0;
                __builtin_memcpy(&v, (const void*)(uintptr_t)cur, 8);
                ptrProcessValue(cur, v, 1);
                cur += 8;
                budget -= 8;
                g_ptr_scanned += 8;
                if (g_ptr_chain_n >= SF_PTR_MAX_CHAINS)
                    break;
            }
            g_ptr_cur = cur >= scan_hi ? scan_hi : cur;
            if (g_ptr_chain_n >= SF_PTR_MAX_CHAINS) {
                char msg[128];
                snprintf(msg, sizeof(msg), "指针扫描完成：已达 %d 条指针链上限", g_ptr_chain_n);
                ptrFinish(1, msg);
                break;
            }
        } else {
            if (g_ptr_cur >= SF_PTR_MAX_ADDR) {
                ptrEndLevel();
                continue;
            }
            MemoryInfo mi;
            u32 page = 0;
            if (R_FAILED(svcQueryMemory(&mi, &page, g_ptr_cur)) || mi.size == 0) {
                /* End of valid VA space, not a gap to crawl page by page. */
                ptrEndLevel();
                continue;
            }
            const u64 rbase = mi.addr;
            const u64 rend = mi.addr + mi.size;
            if (rend <= g_ptr_cur) {
                ptrEndLevel();
                continue;
            }
            u64 scan_lo = g_ptr_cur > rbase ? g_ptr_cur : rbase;
            u64 scan_hi = rend;
            if (!ptrRegionUsable(rbase, rend, &mi, 0, stack_addr) || ptrStaticRegion(&mi)) {
                /* static module data is handled by the anchor phase */
                g_ptr_cur = rend;
                continue;
            }
            g_ptr_regions++;
            u64 cur = scan_lo;
            if (cur & 7)
                cur = (cur + 7) & ~7ull;
            while (cur + 8 <= scan_hi && budget >= 8) {
                u64 v = 0;
                __builtin_memcpy(&v, (const void*)(uintptr_t)cur, 8);
                ptrProcessValue(cur, v, 0);
                cur += 8;
                budget -= 8;
                g_ptr_scanned += 8;
            }
            g_ptr_cur = cur >= scan_hi ? scan_hi : cur;
        }
    }
    if (g_ptr_running) {
        char msg[128];
        snprintf(msg, sizeof(msg), "深度 %u/%u · 候选 %d · 链 %d · 游标 %llx", g_ptr_level,
                 (unsigned)g_ptr_max_depth, g_ptr_front_n, g_ptr_chain_n,
                 (unsigned long long)g_ptr_cur);
        ptrSetStatus(msg);
    }
    return g_ptr_running ? 1 : 0;
}

static void ptrFillStatus(void) {
    g_Link.rets[0] = g_ptr_running ? 1 : 0;
    g_Link.rets[1] = g_ptr_done ? 1 : 0;
    g_Link.rets[2] = g_ptr_ok ? 1 : 0;
    g_Link.rets[3] = (u64)g_ptr_level;
    g_Link.rets[4] = (u64)g_ptr_chain_n;
    g_Link.rets[5] = (u64)g_ptr_front_n;
    g_Link.rets[6] = (u64)g_ptr_next_n;
    g_Link.rets[7] = g_ptr_cur;
    int n = 0;
    while (g_ptr_status[n] && n < (int)SF_DATA_MAX - 1) {
        g_Link.data[n] = (u8)g_ptr_status[n];
        n++;
    }
    g_Link.data[n] = 0;
}

static bool ptrResolveChain(const SfPtrChain* c, u64* out) {
    if (!c || c->n < 1 || c->n > SF_PTR_MAX_DEPTH || !g_main_base || !out)
        return false;
    u64 cur = g_main_base + c->anchor_off;
    for (int i = 0; i < (int)c->n; i++) {
        u64 v = 0;
        if (!fastReadU64(cur, &v))
            return false;
        if (v < 0x10000ull || v > SF_PTR_MAX_ADDR)
            return false;
        cur = v + (u64)c->offs[i];
    }
    *out = cur;
    return true;
}

static bool watchResolve(const SfWatch* w, u64* out) {
    if (!w || !out)
        return false;
    if (!w->ptr) {
        *out = w->addr;
        return true;
    }
    if (!g_main_base || w->noffs < 1 || w->noffs > SF_PTR_MAX_DEPTH)
        return false;
    u64 cur = g_main_base + w->anchor_off;
    for (int i = 0; i < (int)w->noffs; i++) {
        u64 v = 0;
        if (!fastReadU64(cur, &v))
            return false;
        if (v < 0x10000ull || v > SF_PTR_MAX_ADDR)
            return false;
        cur = v + (u64)w->off[i];
    }
    *out = cur;
    return true;
}

static int sfWatchAlloc(void) {
    for (int i = 0; i < SF_MAX_WATCH; i++) {
        if (!g_watch[i].used)
            return i;
    }
    return -1;
}

static void tickWatches(void) {
    for (int i = 0; i < SF_MAX_WATCH; i++) {
        SfWatch* w = &g_watch[i];
        if (!w->used || !w->on || !w->lock)
            continue;
        u64 target = 0;
        if (!watchResolve(w, &target))
            continue;
        memWriteRaw(target, w->value, w->width, NULL);
    }
}

/* ------------------------------------------------------------------ */
/* Tick loop                                                           */
/* ------------------------------------------------------------------ */

static void tickOnce(void) {
    if (!g_committed)
        return;
    for (int i = 0; i < g_entry_n; i++) {
        SfEntry* e = &g_entries[i];
        if (!e->enabled || !e->supported || e->code_done)
            continue;
        if (e->kind == 1) {
            execSfceEntry(e);
            continue;
        }
        bool wrote_code = false;
        execEntry(e, &wrote_code);
        if (wrote_code)
            e->code_done = 1;
    }
}

static void commitText(u32 len) {
    scanRegions();
    parseText(len);
    g_text_crc = 2166136261u;
    for (u32 i = 0; i < len; i++) {
        g_text_crc ^= (u8)g_text[i];
        g_text_crc *= 16777619u;
    }
    g_supported_n = 0;
    for (int i = 0; i < g_entry_n; i++) {
        g_entries[i].supported = entrySupported(&g_entries[i]) ? 1 : 0;
        if (g_entries[i].supported)
            g_supported_n++;
    }
    collectRoots();
    selectMainBase();
    g_committed = g_entry_n > 0;
    for (int i = 0; i < g_entry_n; i++)
        g_entries[i].enabled = 0; /* every launch starts OFF */
    g_mask_lo = g_mask_hi = 0;
}

/* ------------------------------------------------------------------ */
/* Command dispatch                                                    */
/* ------------------------------------------------------------------ */

static void runOp(void) {
    const u32 op = g_Link.op;
    const u64 a0 = g_Link.args[0], a1 = g_Link.args[1], a2 = g_Link.args[2];
    const u64 a3 = g_Link.args[3];
    u32 err = 0;
    resetQueryCache();
    g_Link.rets[0] = g_Link.rets[1] = g_Link.rets[2] = 0;
    g_Link.rets[3] = g_Link.rets[4] = 0;
    g_Link.rets[5] = g_Link.rets[6] = g_Link.rets[7] = 0;
    switch (op) {
    case SfOp_Info:
        ensureMainBase();
        g_Link.rets[0] = SF_VERSION;
        g_Link.rets[1] = (u64)g_entry_n;
        g_Link.rets[2] = (u64)g_text_crc;
        g_Link.rets[3] = g_main_base;
        g_Link.rets[4] = g_heap_base;
        /* per-launch session token: ASLR moves our data, so the overlay can
         * tell "same game session" from "game was restarted" */
        g_Link.rets[5] = (u64)(uintptr_t)&g_entries;
        g_Link.rets[6] = (u64)g_supported_n;
        g_Link.rets[7] = (u64)g_committed;
        break;
    case SfOp_Query: {
        MemoryInfo mi;
        u32 page = 0;
        err = (u32)svcQueryMemory(&mi, &page, a0);
        g_Link.rets[0] = mi.addr;
        g_Link.rets[1] = mi.size;
        g_Link.rets[2] = mi.type;
        g_Link.rets[3] = mi.perm;
        break;
    }
    case SfOp_Read:
        if (a1 > SF_DATA_MAX) {
            err = 0xE0000001u;
        } else {
            volatile u8* d = (volatile u8*)g_Link.data;
            const volatile u8* s = (const volatile u8*)(uintptr_t)a0;
            for (u64 i = 0; i < a1; i++)
                d[i] = s[i];
            g_Link.rets[0] = a1;
        }
        break;
    case SfOp_Write:
        if (a1 > SF_DATA_MAX) {
            err = 0xE0000001u;
        } else {
            volatile u8* d = (volatile u8*)(uintptr_t)a0;
            for (u64 i = 0; i < a1; i++)
                d[i] = g_Link.data[i];
            g_Link.rets[0] = a1;
        }
        break;
    case SfOp_LoadBegin:
        __builtin_memset(g_text, 0, sizeof(g_text));
        g_text_len = 0;
        g_committed = false;
        g_entry_n = 0;
        g_word_n = 0;
        break;
    case SfOp_LoadChunk: {
        const u64 off = a0;
        u64 len = a1;
        if (len > SF_DATA_MAX) len = SF_DATA_MAX;
        if (off > SF_TEXT_MAX) {
            err = 0xE0000002u;
            break;
        }
        if (off + len > SF_TEXT_MAX) len = SF_TEXT_MAX - off;
        for (u64 i = 0; i < len; i++)
            g_text[off + i] = (char)g_Link.data[i];
        if (off + len > g_text_len)
            g_text_len = (u32)(off + len);
        g_Link.rets[0] = g_text_len;
        break;
    }
    case SfOp_Commit:
        commitText(a0 ? (u32)a0 : g_text_len);
        g_Link.rets[0] = (u64)g_entry_n;
        g_Link.rets[1] = (u64)g_root_n;
        g_Link.rets[2] = g_main_base;
        g_Link.rets[3] = g_heap_base;
        {
            u64 sup = 0;
            for (int i = 0; i < g_entry_n; i++)
                if (g_entries[i].supported)
                    sup++;
            g_Link.rets[4] = sup;
        }
        break;
    case SfOp_SetMask:
        g_mask_lo = (u32)a0;
        g_mask_hi = (u32)a1;
        if (a2)
            g_interval_ms = (u32)a2;
        g_queue_n = 0;
        for (int i = 0; i < g_entry_n; i++) {
            const bool on = i < 32 ? ((g_mask_lo >> i) & 1u) : ((g_mask_hi >> (i - 32)) & 1u);
            g_entries[i].enabled = on ? 1 : 0;
            if (on) {
                g_entries[i].code_done = 0;
                g_entries[i].ok = 0;
                g_entries[i].fail = 0;
            }
        }
        g_Link.rets[0] = 1;
        break;
    case SfOp_CodeQueue: {
        const u64 idx = a0;
        g_Link.rets[0] = (u64)g_queue_n;
        if (idx < (u64)g_queue_n) {
            g_Link.rets[1] = g_queue[idx].addr;
            g_Link.rets[2] = g_queue[idx].val;
            g_Link.rets[3] = g_queue[idx].width;
        }
        break;
    }
    case SfOp_Status: {
        const u64 idx = a0;
        if (idx >= (u64)g_entry_n) {
            err = 0xE0000003u;
            break;
        }
        const SfEntry* e = &g_entries[idx];
        u64 flags = 0;
        if (e->enabled) flags |= 1;
        if (e->supported) flags |= 2;
        if (e->last_ok) flags |= 4;
        if (e->code_done) flags |= 8;
        g_Link.rets[0] = flags;
        g_Link.rets[1] = e->ok;
        g_Link.rets[2] = e->fail;
        g_Link.rets[3] = e->last_addr;
        g_Link.rets[4] = e->last_val;
        g_Link.rets[5] = e->count;
        break;
    }
    case SfOp_Name: {
        const u64 idx = a0;
        if (idx >= (u64)g_entry_n) {
            err = 0xE0000003u;
            break;
        }
        int n = 0;
        while (g_names[idx][n] && n < (int)SF_DATA_MAX - 1) {
            g_Link.data[n] = (u8)g_names[idx][n];
            n++;
        }
        g_Link.data[n] = 0;
        g_Link.rets[0] = (u64)n;
        break;
    }
    case SfOp_Diag: {
        const u64 idx = a0;
        if (idx == 0xFFFEull) {
            g_Link.rets[0] = (u64)SF_BUILD_TAG;
            break;
        }
        if (idx == 0xFFFFull) {
            g_Link.rets[0] = (u64)g_cand_n;
            g_Link.rets[1] = (u64)g_root_n;
            g_Link.rets[2] = (u64)g_region_n;
            g_Link.rets[3] = (u64)g_code_base_n;
            g_Link.rets[4] = (u64)g_region_blocks;
            g_Link.rets[5] = (u64)g_region_truncated;
            g_Link.rets[6] = g_main_base;
            g_Link.rets[7] = g_heap_base;
            break;
        }
        if (idx >= (u64)g_cand_n) {
            err = 0xE0000003u;
            break;
        }
        g_Link.rets[0] = g_cand_base[idx];
        g_Link.rets[1] = (u64)(s64)g_cand_score[idx];
        g_Link.rets[2] = (u64)regionTypeAt(g_cand_base[idx]);
        g_Link.rets[3] = regionBaseOfType(MemType_Heap);
        break;
    }
    case SfOp_Tick:
        tickOnce();
        tickWatches();
        g_Link.rets[0] = 1;
        break;
    /* ---- v8 Cheat Engine ops ---- */
    case SfOp_ScanFirst:
        g_Link.rets[0] = doScanFirst((u32)a0, a1);
        g_Link.rets[1] = (u64)g_scan_n;
        g_Link.rets[2] = (u64)g_scan_ms;
        g_Link.rets[3] = g_scan_bytes;
        g_Link.rets[4] = (u64)g_scan_regions;
        g_Link.rets[5] = (u64)g_scan_trunc | ((u64)g_scan_query_err << 1);
        break;
    case SfOp_ScanNext:
        g_Link.rets[0] = doScanNext((u32)a0, a1, (u32)a3);
        g_Link.rets[1] = (u64)g_scan_n;
        break;
    case SfOp_ScanGet: {
        const u64 idx = a0;
        if (idx == 0xFFFFFFFFull) {
            /* Scan summary for UI restore: count, type id, is_float, count, first query value. */
            g_Link.rets[0] = (u64)g_scan_n;
            g_Link.rets[1] = (u64)g_scan_type;
            g_Link.rets[2] = (u64)g_scan_is_float;
            g_Link.rets[3] = (u64)g_scan_n;
            g_Link.rets[4] = g_scan_first_value;
            break;
        }
        if (idx >= (u64)g_scan_n) {
            err = 0xE0000003u;
            break;
        }
        u64 cur = 0;
        if (!fastReadVal(g_scan[idx].addr, g_scan_width, &cur))
            cur = g_scan[idx].val;
        g_Link.rets[0] = g_scan[idx].addr;
        g_Link.rets[1] = cur;
        g_Link.rets[2] = g_scan[idx].val;
        g_Link.rets[3] = (u64)g_scan_n;
        break;
    }
    case SfOp_MemRead: {
        u64 v = 0;
        if (!fastReadVal(a0, (u32)a1, &v)) {
            err = 0xE0000020u;
            break;
        }
        g_Link.rets[0] = v;
        break;
    }
    case SfOp_MemWrite: {
        const bool ok = memWriteRaw(a0, a2, (u32)a1, NULL);
        g_Link.rets[0] = ok ? 1 : 0;
        break;
    }
    case SfOp_WatchList: {
        const u64 idx = a0;
        if (idx >= (u64)SF_MAX_WATCH) {
            err = 0xE0000003u;
            break;
        }
        const SfWatch* w = &g_watch[idx];
        u64 flags = 0;
        if (w->used) flags |= 1;
        if (w->on) flags |= 2;
        if (w->lock) flags |= 4;
        if (w->is_float) flags |= 8;
        flags |= ((u64)(w->type & 0x0Fu)) << 8;
        if (w->ptr) flags |= 0x10000ull;
        u64 target = w->addr;
        bool resolved = true;
        if (w->used && w->ptr)
            resolved = watchResolve(w, &target);
        if (!w->used || !resolved)
            target = 0;
        u64 cur = 0;
        if (w->used && resolved && target && !fastReadVal(target, w->width, &cur))
            cur = 0;
        g_Link.rets[0] = w->used ? target : w->addr;
        g_Link.rets[1] = w->width;
        g_Link.rets[2] = w->value;
        g_Link.rets[3] = flags;
        g_Link.rets[4] = cur;
        g_Link.rets[5] = (u64)SF_MAX_WATCH;
        int n = 0;
        while (w->name[n] && n < (int)SF_DATA_MAX - 1) {
            g_Link.data[n] = (u8)w->name[n];
            n++;
        }
        g_Link.data[n] = 0;
        break;
    }
    case SfOp_WatchAdd: {
        const u64 addr = a0;
        const u32 width_in = (u32)a1;
        const u64 value = a2;
        const u32 flags = (u32)a3;
        if ((width_in != 1 && width_in != 2 && width_in != 4 && width_in != 8) || addr < 0x10000ull) {
            err = 0xE0000021u;
            break;
        }
        u32 type = (flags >> 8) & 0xFFu;
        if (type >= 10)
            type = sfTypeForWidth(width_in, (flags & 8) ? 1 : 0);
        if (type >= 10)
            type = 0;
        const u32 width = sfTypeWidth(type);
        int slot = sfWatchAlloc();
        if (slot < 0) {
            err = 0xE0000022u;
            break;
        }
        SfWatch* w = &g_watch[slot];
        memset(w, 0, sizeof(*w));
        w->used = 1;
        w->addr = addr;
        w->width = (u8)width;
        w->type = (u8)type;
        w->value = value;
        w->is_float = sfTypeIsFloat(type);
        w->lock = (flags & 4) ? 1 : 0;
        w->on = (flags & 2) ? 1 : 0;
        int n = 0;
        while (n < 47 && g_Link.data[n]) {
            w->name[n] = (char)g_Link.data[n];
            n++;
        }
        w->name[n] = 0;
        g_Link.rets[0] = (u64)slot;
        break;
    }
    case SfOp_WatchAddChain: {
        /* a0=value, a1=type id, a2=flags(on/lock); payload = u64 anchor_off,
         * u32 noffs, u32 offs[5], name string at byte 32 */
        ensureMainBase();
        if (!g_main_base) {
            err = 0xE0000025u;
            break;
        }
        const u64 value = a0;
        u32 type = (u32)a1;
        const u32 flags = (u32)a2;
        if (type >= 10)
            type = 0;
        u64 anchor_off = 0;
        u32 noffs = 0, offs[5] = {0, 0, 0, 0, 0};
        __builtin_memcpy(&anchor_off, g_Link.data, 8);
        __builtin_memcpy(&noffs, g_Link.data + 8, 4);
        __builtin_memcpy(offs, g_Link.data + 12, 20);
        if (noffs < 1 || noffs > SF_PTR_MAX_DEPTH) {
            err = 0xE0000023u;
            break;
        }
        int slot = sfWatchAlloc();
        if (slot < 0) {
            err = 0xE0000022u;
            break;
        }
        SfWatch* w = &g_watch[slot];
        memset(w, 0, sizeof(*w));
        w->used = 1;
        w->ptr = 1;
        w->type = (u8)type;
        w->width = (u8)sfTypeWidth(type);
        w->is_float = sfTypeIsFloat(type);
        w->value = value;
        w->lock = (flags & 4) ? 1 : 0;
        w->on = (flags & 2) ? 1 : 0;
        w->anchor_off = anchor_off;
        w->noffs = (u8)noffs;
        for (int i = 0; i < (int)noffs; i++)
            w->off[i] = offs[i];
        u64 target = 0;
        if (watchResolve(w, &target))
            w->addr = target;
        int n = 0;
        while (n < 47 && g_Link.data[32 + n]) {
            w->name[n] = (char)g_Link.data[32 + n];
            n++;
        }
        w->name[n] = 0;
        g_Link.rets[0] = (u64)slot;
        break;
    }
    case SfOp_WatchChain: {
        const u64 idx = a0;
        if (idx >= (u64)SF_MAX_WATCH || !g_watch[idx].used || !g_watch[idx].ptr) {
            err = 0xE0000024u;
            break;
        }
        const SfWatch* w = &g_watch[idx];
        for (int i = 0; i < SF_PTR_MAX_DEPTH; i++)
            g_Link.rets[i] = i < (int)w->noffs ? (u64)w->off[i] : 0;
        g_Link.rets[5] = (u64)w->noffs;
        g_Link.rets[6] = w->anchor_off;
        u64 target = 0;
        g_Link.rets[7] = watchResolve(w, &target) ? target : 0;
        break;
    }
    case SfOp_WatchSet: {
        const u64 idx = a0;
        if (idx >= (u64)SF_MAX_WATCH || !g_watch[idx].used) {
            err = 0xE0000003u;
            break;
        }
        SfWatch* w = &g_watch[idx];
        w->value = a1;
        const u32 flags = (u32)a2;
        w->lock = (flags & 4) ? 1 : 0;
        w->on = (flags & 2) ? 1 : 0;
        g_Link.rets[0] = 1;
        break;
    }
    case SfOp_WatchDel: {
        const u64 idx = a0;
        if (idx >= (u64)SF_MAX_WATCH) {
            err = 0xE0000003u;
            break;
        }
        memset(&g_watch[idx], 0, sizeof(g_watch[idx]));
        g_Link.rets[0] = 1;
        break;
    }
    case SfOp_WatchClear:
        memset(g_watch, 0, sizeof(g_watch));
        g_Link.rets[0] = 1;
        break;
    case SfOp_ScanClear:
        g_scan_n = 0;
        g_scan_width = 0;
        g_scan_is_float = 0;
        g_scan_type = 0;
        g_scan_first_value = 0;
        g_Link.rets[0] = 1;
        break;
    case SfOp_PtrStart: {
        ensureMainBase();
        const u64 target = a0;
        int depth = (int)a1;
        u32 max_off = (u32)a2;
        if (depth < 1) depth = 3;
        if (depth > SF_PTR_MAX_DEPTH) depth = SF_PTR_MAX_DEPTH;
        if (max_off < 0x20) max_off = 0x4000;
        if (max_off > 0x10000) max_off = 0x10000;
        if (!target || target < 0x10000ull || target >= SF_PTR_MAX_ADDR || !g_main_base) {
            g_ptr_running = 0;
            g_ptr_done = 1;
            g_ptr_ok = 0;
            ptrSetStatus("指针扫描无法开始：目标地址或主模块基准无效");
            g_Link.rets[0] = 0;
            break;
        }
        g_ptr_frontier = g_ptr_buf_a;
        g_ptr_next = g_ptr_buf_b;
        memset(g_ptr_frontier, 0, sizeof(SfPtrNode) * SF_PTR_MAX_NODES);
        g_ptr_target = target;
        g_ptr_max_depth = (u8)depth;
        g_ptr_max_off = max_off;
        g_ptr_level = 1;
        g_ptr_phase = 0;
        g_ptr_cur = 0x1000;
        g_ptr_front_n = 1;
        g_ptr_frontier[0].addr = target;
        g_ptr_frontier[0].n = 0;
        g_ptr_next_n = 0;
        g_ptr_chain_n = 0;
        g_ptr_scanned = 0;
        g_ptr_regions = 0;
        g_ptr_hits = 0;
        g_ptr_done = 0;
        g_ptr_ok = 0;
        g_ptr_running = 1;
        ptrSeenClear();
        char msg[128];
        snprintf(msg, sizeof(msg), "深度 1/%d · 目标 0x%llx · 最大偏移 +0x%x", depth,
                 (unsigned long long)target, (unsigned)max_off);
        ptrSetStatus(msg);
        g_Link.rets[0] = 1;
        break;
    }
    case SfOp_PtrStep:
        ptrStep();
        ptrFillStatus();
        break;
    case SfOp_PtrStop:
        if (g_ptr_running) {
            g_ptr_running = 0;
            g_ptr_done = 1;
            g_ptr_ok = g_ptr_chain_n > 0 ? 1 : 0;
            ptrSetStatus("已停止指针扫描");
        }
        ptrFillStatus();
        break;
    case SfOp_PtrStatus:
        ptrFillStatus();
        break;
    case SfOp_PtrChain: {
        const u64 idx = a0;
        if (idx >= (u64)g_ptr_chain_n) {
            err = 0xE0000003u;
            break;
        }
        const SfPtrChain* c = &g_ptr_chains[idx];
        for (int i = 0; i < SF_PTR_MAX_DEPTH; i++)
            g_Link.rets[i] = i < (int)c->n ? (u64)c->offs[i] : 0;
        g_Link.rets[5] = (u64)c->n;
        g_Link.rets[6] = c->anchor_off;
        u64 target = 0;
        g_Link.rets[7] = ptrResolveChain(c, &target) ? target : 0;
        break;
    }
    default:
        err = 0xE0000004u;
        break;
    }
    g_Link.error = err;
}

static u8 g_Stack[0x4000] __attribute__((aligned(16)));

static void worker(void* arg) {
    (void)arg;
    u64 last_tick = svcGetSystemTick();
    const u64 ms_ticks = 19200ull; /* 19.2 MHz */
    for (;;) {
        const u32 id = __atomic_load_n(&g_Link.command_id, __ATOMIC_ACQUIRE);
        if (id != __atomic_load_n(&g_Link.done_id, __ATOMIC_RELAXED)) {
            runOp();
            __atomic_store_n(&g_Link.done_id, id, __ATOMIC_RELEASE);
        }
        __atomic_add_fetch(&g_Link.beat, 1, __ATOMIC_RELAXED);
        const u64 now = svcGetSystemTick();
        if ((now - last_tick) >= (g_interval_ms * ms_ticks)) {
            last_tick = now;
            if (g_committed)
                tickOnce();
            tickWatches();
        }
        svcSleepThread(1000000);
    }
}

__attribute__((visibility("hidden"))) void SfHelperInit(void) {
    g_Link.attach_result = attachSelf();
    Handle th;
    const Result rc = svcCreateThread(&th, worker, NULL, g_Stack + sizeof(g_Stack), 0x2C, -2);
    g_Link.thread_error = (u32)rc;
    if (R_SUCCEEDED(rc))
        svcStartThread(th);
}
