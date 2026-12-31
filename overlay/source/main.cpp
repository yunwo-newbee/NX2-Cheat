// SFCheat 金手指 · 独立 Tesla/Ultrahand overlay (Switch 2, kaiHEN nx-ovlloader)
//
// The overlay owns the UI and the SD-side cheat files; the actual pointer-chain
// resolution, value writes and locks happen inside the game process through the
// sfcheat core module (kaiHEN game module /switch/sfcheat/attach/core.nso; it
// can reach the game heap, which ro:dmnt cannot map).
#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include <switch.h>
#include <switch/services/pm.h>
#include <kaihen.h>

#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cctype>
#include <string>
#include <vector>
#include <algorithm>
#include <dirent.h>
#include <sys/stat.h>

namespace {

constexpr u64 kSfMagic = 0x3154414548434653ULL; // "SFCHEAT1"
constexpr u32 kSfVersion = 2;
constexpr u32 kDataMax = 1024;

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
    u8 data[kDataMax];
} SfLink;

static_assert(sizeof(SfLink) == 1200, "SfLink layout must match the game module");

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
};

constexpr const char* kCacheDir = "sdmc:/switch/sfcheat/cache";
constexpr const char* kRootDir = "sdmc:/switch/sfcheat";
constexpr const char* kStateDir = "sdmc:/switch/sfcheat/state";
constexpr const char* kActiveIni = "sdmc:/switch/sfcheat/state/active.ini";
constexpr const char* kEnabledIni = "sdmc:/switch/sfcheat/state/enabled.ini";
constexpr const char* kLogDir = "sdmc:/switch/sfcheat/logs";
constexpr const char* kLogFile = "sdmc:/switch/sfcheat/logs/overlay.log";
constexpr const char* kSeedswapStateIni = "sdmc:/switch/seedswap/state.ini";

void logLine(const char* fmt, ...) {
#ifdef SF_NO_LOG
    // v6 A/B: logging switched off completely -- no mkdir/fopen/write on SD.
    (void)fmt;
    return;
#else
    mkdir(kLogDir, 0777);
    FILE* f = fopen(kLogFile, "a");
    if (!f)
        return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
#endif
}

u32 crcText(const std::string& s) {
    u32 c = 2166136261u;
    for (unsigned char ch : s) {
        c ^= ch;
        c *= 16777619u;
    }
    return c;
}

// Case-insensitive compare of the first 16 hex digits of a state line.
bool sameHexPrefix(const char* line, const char* want16) {
    for (int i = 0; i < 16; i++) {
        const unsigned char a = (unsigned char)tolower((unsigned char)line[i]);
        const unsigned char b = (unsigned char)want16[i];
        if (a != b)
            return false;
    }
    return true;
}

bool isHex16(const char* s, size_t n) {
    if (n != 16)
        return false;
    for (size_t i = 0; i < 16; i++) {
        const char c = s[i];
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok)
            return false;
    }
    return true;
}

u64 parseHex16(const char* s) {
    u64 v = 0;
    for (int i = 0; i < 16; i++) {
        const char c = s[i];
        u64 d;
        if (c >= '0' && c <= '9')
            d = (u64)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (u64)(c - 'a' + 10);
        else
            d = (u64)(c - 'A' + 10);
        v = (v << 4) | d;
    }
    return v;
}

bool readWholeFile(const char* path, std::string& out) {
    FILE* f = fopen(path, "r");
    if (!f)
        return false;
    char buf[1024];
    size_t got = 0;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
        out.append(buf, got);
    fclose(f);
    return true;
}

// ---------------------------------------------------------------------------
// Engine: talks to the in-game module
// ---------------------------------------------------------------------------
class Engine {
public:
    static Engine& get() {
        static Engine e;
        return e;
    }

    Service ro = {};
    bool roOpen = false;
    u64 pid = 0, tid = 0;       // tid = host (running application) TID
    u64 contentTid = 0;         // content TID resolved from active registry
    bool contentFound = false;
    Handle proc = INVALID_HANDLE;
    u64 link = 0;
    bool linkOk = false;
    u32 helperVersion = 0, heartbeat = 0;
    u64 mainBase = 0, heapBase = 0;
    u64 sessionId = 0; // per-launch token from the game module (ASLR address)
    int count = 0, supported = 0, sfceFiles = 0, txtFiles = 0;
    u64 loadedTid = 0, loadedContent = 0;
    u32 lastError = 0;
    std::string note;
    std::string sourceLabel;
    std::vector<std::string> names;
    std::vector<u8> enabled;

    // True only when an application (a game or a shell host) is running.
    static bool gameRunning() {
        u64 p = 0;
        if (R_FAILED(pmdmntGetApplicationProcessId(&p)) || !p)
            return false;
        return true;
    }

    void shutdown() {
        if (proc != INVALID_HANDLE) {
            svcCloseHandle(proc);
            proc = INVALID_HANDLE;
        }
        if (roOpen) {
            serviceClose(&ro);
            roOpen = false;
        }
        linkOk = false;
        link = 0;
        pid = tid = contentTid = 0;
        contentFound = false;
        helperVersion = heartbeat = 0;
        sessionId = 0;
        loadedTid = loadedContent = 0;
        count = supported = 0;
        names.clear();
        enabled.clear();
        sourceLabel.clear();
    }

    // content TID: sfcheat/state/active.ini ("<host>=<content>") first, then
    // SeedFusion/SeedSwap state.ini ("active.<host>=<content>"); otherwise the
    // content is the host itself (plain game / unrecognised shell).
    void resolveContent() {
        contentTid = 0;
        contentFound = false;
        if (!tid)
            return;
        char host[24];
        snprintf(host, sizeof(host), "%016llx", (unsigned long long)tid);
        std::string body;
        if (readWholeFile(kActiveIni, body)) {
            size_t pos = 0;
            while (pos <= body.size()) {
                size_t end = body.find('\n', pos);
                if (end == std::string::npos)
                    end = body.size();
                std::string line = body.substr(pos, end - pos);
                pos = end + 1;
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                    line.pop_back();
                size_t b = 0;
                while (b < line.size() && (line[b] == ' ' || line[b] == '\t'))
                    b++;
                line = line.substr(b);
                if (line.empty() || line[0] == '#' || line[0] == ';')
                    continue;
                const size_t eq = line.find('=');
                if (eq == std::string::npos)
                    continue;
                const size_t kl = eq, vl = line.size() - eq - 1;
                if (isHex16(line.c_str(), kl) && isHex16(line.c_str() + eq + 1, vl)) {
                    char key[24];
                    for (size_t i = 0; i < 16; i++)
                        key[i] = (char)tolower((unsigned char)line[i]);
                    key[16] = 0;
                    if (strcmp(key, host) == 0) {
                        for (size_t i = 0; i < 16; i++)
                            key[i] = (char)tolower((unsigned char)line[eq + 1 + i]);
                        contentTid = parseHex16(key);
                        contentFound = contentTid != 0;
                        return;
                    }
                }
            }
        }
        body.clear();
        if (readWholeFile(kSeedswapStateIni, body)) {
            char key[40];
            snprintf(key, sizeof(key), "active.%s=", host);
            size_t pos = 0;
            while (pos <= body.size()) {
                size_t end = body.find('\n', pos);
                if (end == std::string::npos)
                    end = body.size();
                std::string line = body.substr(pos, end - pos);
                pos = end + 1;
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
                    line.pop_back();
                if (line.size() == strlen(key) + 16 && strncmp(line.c_str(), key, strlen(key)) == 0 &&
                    isHex16(line.c_str() + strlen(key), 16)) {
                    char val[24];
                    for (int i = 0; i < 16; i++)
                        val[i] = (char)tolower((unsigned char)line[strlen(key) + i]);
                    contentTid = parseHex16(val);
                    contentFound = contentTid != 0;
                    return;
                }
            }
        }
        contentTid = tid; // fallback: plain game, or shell without a registry entry
        contentFound = false;
    }

    bool openRo() {
        if (roOpen)
            return true;
        if (R_FAILED(kaihenOpenProcessMemoryService(&ro)))
            return false;
        roOpen = true;
        return true;
    }

    bool refreshGame() {
        if (!openRo())
            return false;
        if (pid && proc != INVALID_HANDLE)
            return true;
        u64 p = 0;
        if (R_FAILED(pmdmntGetApplicationProcessId(&p)) || !p)
            return false;
        pid = p;
        tid = 0;
        pmdmntGetProgramId(&tid, p);
        if (proc == INVALID_HANDLE) {
            if (R_FAILED(kaihenGetApplicationProcess(&ro, pid, &proc)))
                return false;
        }
        return proc != INVALID_HANDLE;
    }

    bool linkAt(u64 addr) {
        SfLink l;
        if (R_FAILED(kaihenReadApplicationMemory(&ro, proc, addr, &l, sizeof(l))))
            return false;
        return l.magic == kSfMagic && l.version == kSfVersion;
    }

    void cachePath(char* out, size_t cap) const {
        snprintf(out, cap, "%s/sfcheat-%016llx.txt", kCacheDir, (unsigned long long)tid);
    }

    bool tryCachedLink() {
        char path[160];
        cachePath(path, sizeof(path));
        FILE* f = fopen(path, "r");
        if (!f)
            return false;
        unsigned long long cachedPid = 0, cachedAddr = 0;
        const int got = fscanf(f, "%llu %llu", &cachedPid, &cachedAddr);
        fclose(f);
        if (got != 2 || cachedPid != pid || cachedAddr < 0x1000)
            return false;
        if (!linkAt((u64)cachedAddr))
            return false;
        link = (u64)cachedAddr;
        linkOk = true;
        return true;
    }

    void saveCachedLink() {
        mkdir(kCacheDir, 0777);
        char path[160];
        cachePath(path, sizeof(path));
        FILE* f = fopen(path, "w");
        if (!f)
            return;
        fprintf(f, "%llu %llu\n", (unsigned long long)pid, (unsigned long long)link);
        fclose(f);
    }

    static bool isHelperRegion(u32 type) {
        return type == MemType_ModuleCodeMutable || type == MemType_CodeWritable ||
               type == MemType_CodeMutable;
    }

    bool scanForLink() {
        std::vector<u8> buf(0x10000);
        u64 addr = 0x1000;
        for (int guard = 0; guard < 20000; guard++) {
            MemoryInfo mi;
            memset(&mi, 0, sizeof(mi));
            if (R_FAILED(kaihenQueryApplicationMemory(&ro, proc, addr, &mi)))
                break;
            if (mi.size == 0)
                break;
            const u64 next = mi.addr + mi.size;
            if (next <= addr)
                break;
            if (isHelperRegion(mi.type) && (mi.perm & Perm_R) && mi.size <= 0x2000000) {
                for (size_t off = 0; off < mi.size;) {
                    size_t chunk = mi.size - off;
                    if (chunk > buf.size())
                        chunk = buf.size();
                    if (R_SUCCEEDED(kaihenReadApplicationMemory(&ro, proc, mi.addr + off,
                                                               buf.data(), chunk))) {
                        for (size_t i = 0; i + sizeof(u64) <= chunk; i += 8) {
                            u64 v = 0;
                            memcpy(&v, buf.data() + i, sizeof(v));
                            if (v == kSfMagic) {
                                link = mi.addr + off + i;
                                linkOk = true;
                                saveCachedLink();
                                return true;
                            }
                        }
                    }
                    off += chunk;
                }
            }
            addr = next;
            if (addr >= 0x100000000000ULL)
                break;
        }
        return false;
    }

    bool bindLink() {
        if (linkOk && link && linkAt(link)) {
            SfLink l;
            if (readLink(l)) {
                helperVersion = l.version;
                heartbeat = l.beat;
            }
            return true;
        }
        linkOk = false;
        helperVersion = heartbeat = 0;
        if (!refreshGame())
            return false;
        if (!tryCachedLink() && !scanForLink())
            return false;
        SfLink l;
        if (readLink(l)) {
            helperVersion = l.version;
            heartbeat = l.beat;
        }
        return true;
    }

    bool writeAt(u64 off, const void* src, size_t n) {
        return R_SUCCEEDED(kaihenWriteApplicationMemory(&ro, proc, link + off, src, n));
    }

    bool readLink(SfLink& out) {
        return R_SUCCEEDED(kaihenReadApplicationMemory(&ro, proc, link, &out, sizeof(out)));
    }

    // One command round-trip: args + optional payload, then bump command_id.
    bool send(u32 op, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, const void* payload = nullptr,
              u32 payloadLen = 0, SfLink* outLink = nullptr) {
        if (!linkOk || !link)
            return false;
        SfLink cur;
        if (!readLink(cur))
            return false;
        for (int i = 0; i < 200 && cur.command_id != cur.done_id; i++) {
            svcSleepThread(2000000);
            if (!readLink(cur))
                return false;
        }
        if (cur.command_id != cur.done_id)
            return false; // module busy: try the next interaction
        struct Cmd {
            u32 op;
            u32 command_id;
            u32 done_id;
            u32 error;
            u32 reserved;
            u64 args[8];
        } cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.op = op;
        cmd.command_id = cur.command_id;
        cmd.done_id = cur.done_id;
        cmd.args[0] = a0;
        cmd.args[1] = a1;
        cmd.args[2] = a2;
        cmd.args[3] = a3;
        if (!writeAt(offsetof(SfLink, op), &cmd, sizeof(cmd)))
            return false;
        if (payload && payloadLen) {
            if (payloadLen > kDataMax)
                payloadLen = kDataMax;
            if (!writeAt(offsetof(SfLink, data), payload, payloadLen))
                return false;
        }
        const u32 next = cur.command_id + 1;
        if (!writeAt(offsetof(SfLink, command_id), &next, sizeof(next)))
            return false;
        for (int i = 0; i < 600; i++) {
            SfLink l;
            if (readLink(l) && l.done_id == next) {
                lastError = l.error;
                if (outLink)
                    *outLink = l;
                return true;
            }
            svcSleepThread(1000000);
        }
        lastError = 0xEFFFFFFFu;
        return false;
    }

    // Read every .txt / .sfce in one directory (sorted by name). Returns the
    // number of non-empty files appended; 0 means the directory has no cheats.
    int readCheatDir(const char* dirPath, std::string& text, int& txtN, int& sfceN) {
        txtN = 0;
        sfceN = 0;
        DIR* d = opendir(dirPath);
        if (!d)
            return 0;
        std::vector<std::string> files;
        while (struct dirent* ent = readdir(d)) {
            const char* n = ent->d_name;
            if (n[0] == '.')
                continue;
            const size_t len = strlen(n);
            if (len > 5 && strcmp(n + len - 5, ".sfce") == 0) {
                files.emplace_back(n); // SFCE1 groups are parsed by the core module
                continue;
            }
            if (len > 4 && strcmp(n + len - 4, ".txt") == 0)
                files.emplace_back(n);
        }
        closedir(d);
        std::sort(files.begin(), files.end());
        for (const auto& n : files) {
            char path[300];
            snprintf(path, sizeof(path), "%s/%s", dirPath, n.c_str());
            FILE* f = fopen(path, "r");
            if (!f)
                continue;
            std::string body;
            char buf[1024];
            size_t got = 0;
            while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
                body.append(buf, got);
            fclose(f);
            if (body.empty())
                continue;
            if (text.size() + body.size() + 1 > 23000)
                break; // protocol budget: stop adding further files
            if (!text.empty())
                text += "\n";
            text += body;
            const char* fn = n.c_str();
            const size_t len = strlen(fn);
            if (len > 5 && strcmp(fn + len - 5, ".sfce") == 0)
                sfceN++;
            else
                txtN++;
        }
        return txtN + sfceN;
    }

    bool ready() {
        if (!refreshGame())
            return false;
        return bindLink();
    }

    void loadCheats(bool force = false) {
        note.clear();
        if (!gameRunning()) {
            note = "没有运行游戏";
            return;
        }
        // The host TID (tid) is only known after refreshGame(); resolveContent()
        // maps host -> content, so the game must be bound first.
        if (!refreshGame()) {
            note = "内存助手未连接（/switch/sfcheat/attach/core.nso 未注入，检查 kaiHEN 插件 sfcheat 与 attach=1）";
            logLine("open: helper link missing host=%016llx err=0x%x", (unsigned long long)tid,
                    lastError);
            return;
        }
        resolveContent();
        if (!bindLink()) {
            note = "内存助手未连接（/switch/sfcheat/attach/core.nso 未注入，检查 kaiHEN 插件 sfcheat 与 attach=1）";
            logLine("open: helper link missing host=%016llx err=0x%x", (unsigned long long)tid,
                    lastError);
            return;
        }
        std::string text;
        txtFiles = sfceFiles = 0;
        char cdir[160];
        // 1) sfcheat/cheats/<content>  2) seedswap/cheats/<content> (legacy read-only)
        // 3) sfcheat/cheats/<host>     4) seedswap/cheats/<host> (legacy layout)
        snprintf(cdir, sizeof(cdir), "%s/cheats/%016llx", kRootDir, (unsigned long long)contentTid);
        int got = readCheatDir(cdir, text, txtFiles, sfceFiles);
        if (got > 0) {
            snprintf(cdir, sizeof(cdir), "/switch/sfcheat/cheats/%016llx/", (unsigned long long)contentTid);
            sourceLabel = cdir;
        }
        if (got == 0) {
            snprintf(cdir, sizeof(cdir), "sdmc:/switch/seedswap/cheats/%016llx",
                     (unsigned long long)contentTid);
            got = readCheatDir(cdir, text, txtFiles, sfceFiles);
            if (got > 0) {
                snprintf(cdir, sizeof(cdir), "/switch/seedswap/cheats/%016llx/（旧路径）",
                         (unsigned long long)contentTid);
                sourceLabel = cdir;
            }
        }
        if (got == 0 && contentTid != tid) {
            snprintf(cdir, sizeof(cdir), "%s/cheats/%016llx", kRootDir, (unsigned long long)tid);
            got = readCheatDir(cdir, text, txtFiles, sfceFiles);
            if (got > 0) {
                snprintf(cdir, sizeof(cdir), "/switch/sfcheat/cheats/%016llx/（宿主目录兼容）",
                         (unsigned long long)tid);
                sourceLabel = cdir;
            }
            if (got == 0) {
                snprintf(cdir, sizeof(cdir), "sdmc:/switch/seedswap/cheats/%016llx",
                         (unsigned long long)tid);
                got = readCheatDir(cdir, text, txtFiles, sfceFiles);
                if (got > 0) {
                    snprintf(cdir, sizeof(cdir), "/switch/seedswap/cheats/%016llx/（宿主目录兼容）",
                             (unsigned long long)tid);
                    sourceLabel = cdir;
                }
            }
        }
        if (got == 0) {
            note = "没有金手指文件";
            char d[128];
            snprintf(d, sizeof(d), "/switch/sfcheat/cheats/%016llx/", (unsigned long long)contentTid);
            sourceLabel = d;
            loadedTid = tid;
            loadedContent = contentTid;
            count = 0;
            names.clear();
            enabled.clear();
            return;
        }
        if (text.size() > 24000)
            text.resize(24000);
        const u32 crc = crcText(text);

        // Ask the module what it already holds: if the cheat text is identical
        // the helpers keeps its state (running cheats keep running while this
        // overlay is closed). Only a changed text is re-uploaded.
        SfLink info;
        u64 hEntries = 0, hCrc = 0, hSession = 0;
        if (send(SfOp_Info, 0, 0, 0, 0, nullptr, 0, &info)) {
            hEntries = info.rets[1];
            hCrc = info.rets[2];
            mainBase = info.rets[3];
            heapBase = info.rets[4];
            hSession = info.rets[5];
            supported = (int)info.rets[6];
        }
        sessionId = hSession;
        const bool reuse = (!force && hCrc == crc && hEntries > 0);
        int entries = (int)hEntries;
        if (reuse) {
            count = entries;
        } else {
            if (!send(SfOp_LoadBegin)) {
                note = "无法与内存助手对话";
                logLine("upload: LoadBegin failed");
                return;
            }
            for (size_t off = 0; off < text.size();) {
                size_t chunk = text.size() - off;
                if (chunk > kDataMax)
                    chunk = kDataMax;
                if (!send(SfOp_LoadChunk, off, chunk, 0, 0, text.data() + off, (u32)chunk)) {
                    note = "金手指文本上传失败";
                    logLine("upload: chunk at %zu failed", off);
                    return;
                }
                off += chunk;
            }
            SfLink out;
            entries = 0;
            if (send(SfOp_Commit, (u64)text.size(), 0, 0, 0, nullptr, 0, &out)) {
                entries = (int)out.rets[0];
                supported = (int)out.rets[4];
                mainBase = out.rets[2];
                heapBase = out.rets[3];
            } else {
                note = "金手指文本提交失败";
                logLine("upload: commit failed err=0x%x", lastError);
                return;
            }
            count = entries;
        }

        loadedTid = tid;
        loadedContent = contentTid;
        names.clear();
        enabled.assign(count, 0);
        for (int i = 0; i < count; i++) {
            SfLink o;
            std::string nm;
            if (send(SfOp_Name, (u64)i, 0, 0, 0, nullptr, 0, &o))
                nm.assign((const char*)o.data);
            if (nm.empty()) {
                char fallback[32];
                snprintf(fallback, sizeof(fallback), "项目 %d", i + 1);
                nm = fallback;
            }
            names.push_back(nm);
        }

        // Same game session -> the switches the user left on come back on and
        // are pushed to the module again (a new session starts all OFF).
        const int restored = restoreMask();
        pushMask();
        send(SfOp_Tick);
        flushCodeQueue();

        logLine("open: host=%016llx content=%016llx found=%d pid=%llu entries=%d reuse=%d "
                "main=%016llx heap=%016llx session=%016llx restored=%d",
                (unsigned long long)tid, (unsigned long long)contentTid, contentFound ? 1 : 0,
                (unsigned long long)pid, count, reuse ? 1 : 0, (unsigned long long)mainBase,
                (unsigned long long)heapBase, (unsigned long long)sessionId, restored);
        dumpDiag();
        dumpEntries();

        char line[192];
        if (restored > 0)
            snprintf(line, sizeof(line), "已载入 %d 项（txt %d / sfce %d）· 已恢复开启 %d 项", count,
                     txtFiles, sfceFiles, restored);
        else
            snprintf(line, sizeof(line), "已载入 %d 项（txt %d 个 / sfce %d 个）", count, txtFiles,
                     sfceFiles);
        note = line;
    }

    void dumpDiag() {
        SfLink b;
        if (send(SfOp_Diag, 0xFFFEull, 0, 0, 0, nullptr, 0, &b))
            logLine("diag: core_build=%llu", (unsigned long long)b.rets[0]);
        SfLink h;
        if (!send(SfOp_Diag, 0xFFFFull, 0, 0, 0, nullptr, 0, &h))
            return;
        const int n = (int)h.rets[0];
        logLine("diag: cands=%d roots=%llu regions=%llu sup=%d/%d", n,
                (unsigned long long)h.rets[1], (unsigned long long)h.rets[2], supported, count);
        logLine("diag: codebases=%llu blocks=%llu trunc=%llu main=%016llx heap=%016llx",
                (unsigned long long)h.rets[3], (unsigned long long)h.rets[4],
                (unsigned long long)h.rets[5], (unsigned long long)h.rets[6],
                (unsigned long long)h.rets[7]);
        const int lim = n > 6 ? 6 : n;
        for (int k = 0; k < lim; k++) {
            SfLink c;
            if (send(SfOp_Diag, (u64)k, 0, 0, 0, nullptr, 0, &c))
                logLine("  cand[%d] base=%016llx score=%lld type=%llu heap=%016llx", k,
                        (unsigned long long)c.rets[0], (long long)(s64)c.rets[1],
                        (unsigned long long)c.rets[2], (unsigned long long)c.rets[3]);
        }
    }

    void dumpEntries() {
        for (int i = 0; i < count && i < 32; i++) {
            EntryStatus s = status(i);
            logLine("  [%d] %s on=%d sup=%d ok=%llu fail=%llu addr=%016llx val=%llx",
                    i, names[i].c_str(), s.on() ? 1 : 0, s.supported() ? 1 : 0,
                    (unsigned long long)s.writes, (unsigned long long)s.fails,
                    (unsigned long long)s.addr, (unsigned long long)s.val);
        }
    }

    // Restore which switches were ON, but only for the same running game
    // session (sessionId is an ASLR address from that launch).
    int restoreMask() {
        FILE* f = fopen(kEnabledIni, "r");
        if (!f)
            return 0;
        char want[24], wantSess[24];
        snprintf(want, sizeof(want), "%016llx", (unsigned long long)contentTid);
        snprintf(wantSess, sizeof(wantSess), "%016llx", (unsigned long long)sessionId);
        char buf[256];
        int restored = 0;
        while (fgets(buf, sizeof(buf), f)) {
            char c[24] = {}, s[24] = {};
            unsigned int lo = 0, hi = 0;
            if (sscanf(buf, "%23s %23s %x %x", c, s, &lo, &hi) != 4)
                continue;
            if (!sameHexPrefix(buf, want) || strcmp(s, wantSess) != 0)
                continue;
            for (int i = 0; i < count && i < 64; i++) {
                const bool on = i < 32 ? ((lo >> i) & 1u) : ((hi >> (i - 32)) & 1u);
                if (on) {
                    enabled[i] = 1;
                    restored++;
                }
            }
            break;
        }
        fclose(f);
        return restored;
    }

    void saveMask() {
        mkdir(kStateDir, 0777);
        char want[24];
        snprintf(want, sizeof(want), "%016llx", (unsigned long long)contentTid);
        std::vector<std::string> lines;
        FILE* f = fopen(kEnabledIni, "r");
        if (f) {
            char buf[256];
            while (fgets(buf, sizeof(buf), f)) {
                std::string s(buf);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                    s.pop_back();
                if (s.empty() || s.size() < 16)
                    continue;
                if (sameHexPrefix(s.c_str(), want))
                    continue; // replace this game's line
                lines.push_back(s);
            }
            fclose(f);
        }
        u32 lo = 0, hi = 0;
        for (size_t i = 0; i < enabled.size() && i < 64; i++) {
            if (!enabled[i])
                continue;
            if (i < 32)
                lo |= (1u << i);
            else
                hi |= (1u << (i - 32));
        }
        char add[128];
        snprintf(add, sizeof(add), "%s %016llx %08x %08x", want, (unsigned long long)sessionId, lo,
                 hi);
        lines.push_back(add);
        f = fopen(kEnabledIni, "w");
        if (!f)
            return;
        for (const auto& l : lines)
            fprintf(f, "%s\n", l.c_str());
        fclose(f);
    }

    bool pushMask() {
        u32 lo = 0, hi = 0;
        for (size_t i = 0; i < enabled.size() && i < 64; i++) {
            if (!enabled[i])
                continue;
            if (i < 32)
                lo |= (1u << i);
            else
                hi |= (1u << (i - 32));
        }
        return send(SfOp_SetMask, lo, hi, 150);
    }

    // Read-only / executable targets are queued by the module; apply them here
    // through ro:dmnt, the documented path for publishing code writes.
    void flushCodeQueue() {
        if (!linkOk)
            return;
        SfLink o;
        if (!send(SfOp_CodeQueue, 0xFFFFFFFFull, 0, 0, 0, nullptr, 0, &o))
            return;
        u32 n = (u32)o.rets[0];
        if (n > 48)
            n = 48;
        for (u32 i = 0; i < n; i++) {
            SfLink it;
            if (!send(SfOp_CodeQueue, i, 0, 0, 0, nullptr, 0, &it))
                break;
            const u64 addr = it.rets[1];
            const u64 val = it.rets[2];
            const u32 width = (u32)it.rets[3];
            if (!addr || (width != 1 && width != 2 && width != 4 && width != 8))
                continue;
            u8 bytes[8] = {};
            for (u32 k = 0; k < width; k++)
                bytes[k] = (u8)(val >> (k * 8));
            kaihenWriteApplicationMemory(&ro, proc, addr, bytes, width);
        }
    }

    void toggle(int idx, bool on) {
        if (idx < 0 || idx >= (int)enabled.size())
            return;
        enabled[idx] = on ? 1 : 0;
        pushMask();
        send(SfOp_Tick);
        flushCodeQueue();
        saveMask();
        const EntryStatus s = status(idx);
        logLine("toggle[%d] %s -> %s sup=%d ok=%llu fail=%llu addr=%016llx val=%llx",
                idx, names[idx].c_str(), on ? "on" : "off", s.supported() ? 1 : 0,
                (unsigned long long)s.writes, (unsigned long long)s.fails,
                (unsigned long long)s.addr, (unsigned long long)s.val);
    }

    struct EntryStatus {
        bool ok = false;
        u64 flags = 0, writes = 0, fails = 0, addr = 0, val = 0;
        bool on() const { return (flags & 1) != 0; }
        bool supported() const { return (flags & 2) != 0; }
        bool lastOk() const { return (flags & 4) != 0; }
        bool codeApplied() const { return (flags & 8) != 0; }
    };

    EntryStatus status(int idx) {
        EntryStatus s;
        SfLink o;
        if (!send(SfOp_Status, (u64)idx, 0, 0, 0, nullptr, 0, &o))
            return s;
        s.ok = true;
        s.flags = o.rets[0];
        s.writes = o.rets[1];
        s.fails = o.rets[2];
        s.addr = o.rets[3];
        s.val = o.rets[4];
        return s;
    }
};

// ---------------------------------------------------------------------------
// GUI: no running game -> only show the notice, touch nothing else
// ---------------------------------------------------------------------------
class NoGameGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override {
        auto* frame = new tsl::elm::OverlayFrame("NX2-Cheat 金手指", "v" APP_VERSION " · 独立 Overlay · 借壳通用");
        auto* list = new tsl::elm::List();
        list->addItem(new tsl::elm::ListItem("没有运行游戏"));
        frame->setContent(list);
        return frame;
    }
};

// ---------------------------------------------------------------------------
// GUI: cheat list with toggles
// ---------------------------------------------------------------------------
class ListGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override;
};

class StatusGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override {
        Engine& e = Engine::get();
        auto* frame = new tsl::elm::OverlayFrame("写入状态", "每项实时结果");
        auto* list = new tsl::elm::List();

        char head[128];
        snprintf(head, sizeof(head), "基准 %016llx · 项数 %d", (unsigned long long)e.mainBase,
                 e.count);
        list->addItem(new tsl::elm::ListItem(head));
        e.dumpEntries();

        for (int i = 0; i < e.count; i++) {
            Engine::EntryStatus s = e.status(i);
            char line[512];
            if (!s.ok) {
                snprintf(line, sizeof(line), "%s — 读取失败", e.names[i].c_str());
            } else if (!s.supported()) {
                snprintf(line, sizeof(line), "%s — 不支持（含条件/循环代码）", e.names[i].c_str());
            } else if (s.codeApplied()) {
                snprintf(line, sizeof(line), "%s — 代码补丁已写入", e.names[i].c_str());
            } else if (s.writes > 0 && s.fails == 0) {
                snprintf(line, sizeof(line), "%s — 写入 %llu 次 · 目标 %llx · 值 %llx",
                         e.names[i].c_str(), (unsigned long long)s.writes,
                         (unsigned long long)s.addr, (unsigned long long)s.val);
            } else if (s.fails > 0) {
                snprintf(line, sizeof(line), "%s — 失败 %llu 次（地址未解析/不可写）· 末次 %llx",
                         e.names[i].c_str(), (unsigned long long)s.fails,
                         (unsigned long long)s.addr);
            } else {
                snprintf(line, sizeof(line), "%s — 未开启", e.names[i].c_str());
            }
            list->addItem(new tsl::elm::ListItem(line));
        }
        if (e.count == 0)
            list->addItem(new tsl::elm::ListItem("没有金手指项目"));

        auto* back = new tsl::elm::ListItem("返回");
        back->setClickListener([](u64 keys) {
            if (keys & HidNpadButton_A) {
                tsl::changeTo<ListGui>();
                return true;
            }
            return false;
        });
        list->addItem(back);

        frame->setContent(list);
        return frame;
    }
};

tsl::elm::Element* ListGui::createUI() {
    Engine& e = Engine::get();
    e.loadCheats();

    auto* frame = new tsl::elm::OverlayFrame("NX2-Cheat 金手指", "v" APP_VERSION " · 独立 Overlay · 借壳通用");
    auto* list = new tsl::elm::List();

    char line[192];
    list->addItem(new tsl::elm::CategoryHeader("运行状态"));
    if (e.tid)
        snprintf(line, sizeof(line), "宿主: %016llx", (unsigned long long)e.tid);
    else
        snprintf(line, sizeof(line), "宿主: 未识别");
    list->addItem(new tsl::elm::ListItem(line));

    if (e.contentFound)
        snprintf(line, sizeof(line), "内容: %016llx", (unsigned long long)e.contentTid);
    else
        snprintf(line, sizeof(line), "内容: 未识别（按宿主 %016llx）",
                 (unsigned long long)e.contentTid);
    list->addItem(new tsl::elm::ListItem(line));

    if (e.linkOk) {
        snprintf(line, sizeof(line), "内存助手: 已连接 · v%u · 心跳 %u", e.helperVersion,
                 e.heartbeat);
    } else {
        snprintf(line, sizeof(line), "内存助手: 未连接 0x%x", e.lastError);
    }
    list->addItem(new tsl::elm::ListItem(line));

    if (e.mainBase) {
        snprintf(line, sizeof(line), "基准 %016llx · 堆 %016llx", (unsigned long long)e.mainBase,
                 (unsigned long long)e.heapBase);
        list->addItem(new tsl::elm::ListItem(line));
    } else if (e.linkOk) {
        list->addItem(new tsl::elm::ListItem("基准: 未定位（主模块基址为 0，写入不会生效）"));
    }

    if (!e.sourceLabel.empty()) {
        snprintf(line, sizeof(line), "来源: %s", e.sourceLabel.c_str());
        list->addItem(new tsl::elm::ListItem(line));
    }

    if (!e.note.empty()) {
        snprintf(line, sizeof(line), "%s", e.note.c_str());
        list->addItem(new tsl::elm::ListItem(line));
    }

    int onCount = 0;
    for (u8 v : e.enabled)
        onCount += v ? 1 : 0;
    if (e.count > 0) {
        snprintf(line, sizeof(line), "金手指 %d 项 · 已开启 %d 项", e.count, onCount);
        list->addItem(new tsl::elm::CategoryHeader(line));
    }

    for (int i = 0; i < e.count; i++) {
        auto* row = new tsl::elm::ToggleListItem(e.names[i], e.enabled[i] != 0, "开", "关");
        row->setStateChangedListener([i](bool on) { Engine::get().toggle(i, on); });
        list->addItem(row);
    }

    if (e.count > 0) {
        auto* st = new tsl::elm::ListItem("查看写入状态");
        st->setClickListener([](u64 keys) {
            if (keys & HidNpadButton_A) {
                tsl::changeTo<StatusGui>();
                return true;
            }
            return false;
        });
        list->addItem(st);
    }

    auto* reload = new tsl::elm::ListItem("重新读取金手指文件");
    reload->setClickListener([](u64 keys) {
        if (keys & HidNpadButton_A) {
            Engine::get().loadCheats(true);
            tsl::changeTo<ListGui>();
            return true;
        }
        return false;
    });
    list->addItem(reload);

    frame->setContent(list);
    return frame;
}

} // namespace

class SeedFusionCheatOverlay : public tsl::Overlay {
public:
    void initServices() override {}
    void exitServices() override { Engine::get().shutdown(); }
    void onShow() override {}
    void onHide() override {}
    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        // 打开 SFCheat 先判断有没有在跑游戏：没有就只提示，不做任何其他操作。
        if (!Engine::gameRunning()) {
            logLine("open: no game running");
            return std::make_unique<NoGameGui>();
        }
        return std::make_unique<ListGui>();
    }
};

int main(int argc, char** argv) {
    return tsl::loop<SeedFusionCheatOverlay>(argc, argv);
}
