// SFCheat 金手指 · 独立 Tesla/Ultrahand overlay (Switch 2, kaiHEN nx-ovlloader)
//
// The overlay owns the UI and the SD-side cheat files; the actual pointer-chain
// resolution, value writes and locks happen inside the game process through the
// sfcheat core module (kaiHEN game module /switch/sfcheat/attach/core.nso; it
// can reach the game heap, which ro:dmnt cannot map).
#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include "i18n.h"

#include <switch.h>
#include <switch/arm/counter.h>
#include <switch/services/pm.h>
#include <kaihen.h>

#include <cstdio>
#include <cstdlib>
#include <cerrno>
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
constexpr u32 kSfVersion = 3;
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
    u64 code_addr;
    u64 code_buf;
    u32 code_state;
    u32 code_result;
    u32 code_size;
    u32 code_pad;
} SfLink;

static_assert(sizeof(SfLink) == 1232, "SfLink layout must match the game module");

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
    // v8 Cheat Engine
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
    // v12 pointer scan + pointer watches
    SfOp_PtrStart = 25,
    SfOp_PtrStep = 26,
    SfOp_PtrStop = 27,
    SfOp_PtrChain = 28,
    SfOp_WatchAddChain = 29,
    SfOp_WatchChain = 30,
    SfOp_PtrStatus = 31,
    // v3 TalNX2 .tnx trainer support
    SfOp_TnxInfo = 32,
    SfOp_TnxValGet = 33,
    SfOp_TnxValSet = 34,
    SfOp_TnxDiag = 35,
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

// v12 scan type ids: 0 u32, 1 u16, 2 u8, 3 f32, 4 f64, 5 u64, 6 s32, 7 s8, 8 s16, 9 s64
static int ceWidthForType(int t) {
    switch (t) {
    case 1: case 8: return 2;
    case 2: case 7: return 1;
    case 3: case 0: case 6: return 4;
    case 4: case 5: case 9: return 8;
    default: return 4;
    }
}
static bool ceFloatForType(int t) { return t == 3 || t == 4; }
static bool ceSignedForType(int t) { return t >= 6 && t <= 9; }
static int ceTypeForWidth(int width, bool isFloat) {
    if (isFloat) return width == 8 ? 4 : 3;
    if (width == 8) return 5;
    if (width == 4) return 0;
    if (width == 2) return 1;
    if (width == 1) return 2;
    return 0;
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

// One parser rule: a name must survive "|", "[", "]" and newlines untouched.
static std::string ceSanitizeName(const std::string& raw);

// v1.4.0: copies missing legacy cheats (seedswap/cheats slot + txt files) into
// the sfcheat cheat dir and folds the v1.3.0 ce-custom.sfce into ce-slot1.sfce.
// Declared here, defined after the SFCE slot helpers.
static void sfMigrateLegacyCheats(u64 contentTid);

static int sfHexVal(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// TalNX2 .tnx metadata parsed from the uploaded text (mirrors the core's
// entry order). Only used for the value editor / notes in the overlay.
struct TnxValueMeta {
    std::string name;
    std::string typeName;
    std::string presets;
    int type = 0; // TalNX2 type id 0..9
    u64 defBits = 0;
    double minv = 0, maxv = 0;
};
struct TnxMeta {
    std::string name, group, note;
    std::vector<TnxValueMeta> values;
    bool valid = false;
};

static int sfTnxTypeId(const std::string& s) {
    static const char* names[] = {"u8", "u16", "u32", "u64", "s8", "s16", "s32", "s64", "f32", "f64"};
    for (int i = 0; i < 10; i++)
        if (s == names[i])
            return i;
    return -1;
}
// TalNX2 type id -> CE type id used by ceShort/ceInputText/parseCeRaw/keypad.
static int sfTnxCeType(int t) {
    switch (t) {
    case 0: return 2;  // u8
    case 1: return 1;  // u16
    case 2: return 0;  // u32
    case 3: return 5;  // u64
    case 4: return 7;  // s8
    case 5: return 8;  // s16
    case 6: return 6;  // s32
    case 7: return 9;  // s64
    case 8: return 3;  // f32
    case 9: return 4;  // f64
    default: return 0;
    }
}
static const char* sfTnxErrName(int code) {
    switch (code) {
    case 1: return "Bad";
    case 2: return "Site";
    case 3: return "Pattern";
    case 4: return "Read";
    case 5: return "Write";
    case 6: return "NoSpace";
    case 7: return "Move";
    case 8: return "Mismatch";
    case 9: return "Pointer";
    case 10: return "Busy";
    default: return "Unknown";
    }
}
static const char* sfTnxErrText(int code) {
    switch (code) {
    case 1: return L("金手指格式错误");
    case 2: return L("找不到代码站点或版本不符");
    case 3: return L("特征码未唯一匹配");
    case 4: return L("读取游戏代码失败");
    case 5: return L("写入游戏代码失败");
    case 6: return L("找不到空闲的代码洞空间");
    case 7: return L("原指令无法迁移");
    case 8: return L("当前代码不匹配");
    case 9: return L("指针暂不可用");
    case 10: return L("资源繁忙，请重试");
    default: return L("未知错误");
    }
}
static u64 sfTnxFromDouble(int type, double value) {
    static const u8 sizes[10] = {1, 2, 4, 8, 1, 2, 4, 8, 4, 8};
    u64 bits = 0;
    if (type == 8) {
        const float f = (float)value;
        memcpy(&bits, &f, 4);
    } else if (type == 9) {
        memcpy(&bits, &value, 8);
    } else {
        bits = value < 0 ? (u64)(s64)value : (u64)value;
        if (sizes[type] < 8)
            bits &= (1ull << (sizes[type] * 8)) - 1;
    }
    return bits;
}
static bool sfParseD(const std::string& s, double& v) {
    if (s.empty())
        return false;
    char* end = nullptr;
    v = strtod(s.c_str(), &end);
    return end != s.c_str() && *end == 0;
}
static bool sfTnxParseNum(int type, const std::string& s, u64& bits) {
    if (s.empty())
        return false;
    if (type == 3 || type == 7) {
        char* end = nullptr;
        if (s[0] == '-')
            bits = (u64)strtoll(s.c_str(), &end, 10);
        else
            bits = strtoull(s.c_str(), &end, 10);
        return end != s.c_str() && *end == 0;
    }
    double d = 0;
    if (!sfParseD(s, d))
        return false;
    bits = sfTnxFromDouble(type, d);
    return true;
}
static std::vector<std::string> sfSplitStr(const std::string& s, char sep) {
    std::vector<std::string> out(1);
    for (char c : s) {
        if (c == sep)
            out.emplace_back();
        else
            out.back().push_back(c);
    }
    return out;
}

// Walks the uploaded cheat text with the same entry rules as the helper's
// parseText() and records each entry's kind: 1 = SFCE W record (value-based,
// editable from the overlay), 2 = TalNX2 .tnx cheat, 0 = native hex code
// words, -1 = empty group. Also collects .tnx metadata for the value editor.
static void sfClassifyText(const std::string& t, std::vector<s8>& out,
                           std::vector<TnxMeta>* metaOut = nullptr) {
    out.clear();
    if (metaOut)
        metaOut->clear();
    const int kMaxEntries = 96;
    const size_t len = t.size();
    size_t i = 0;
    int cur = -1;
    bool tnxMode = false;
    TnxMeta* curMeta = nullptr;
    auto pushMeta = [&]() {
        if (metaOut)
            metaOut->push_back(TnxMeta{});
    };
    while (i < len && (int)out.size() < kMaxEntries) {
        while (i < len && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n'))
            i++;
        if (i >= len)
            break;
        if (t[i] == ';' && i + 9 <= len && t.compare(i, 9, ";!tnx-end") == 0) {
            tnxMode = false;
            cur = -1;
            curMeta = nullptr;
            while (i < len && t[i] != '\n')
                i++;
            continue;
        }
        if (t[i] == ';' && i + 5 <= len && t.compare(i, 5, ";!tnx") == 0) {
            tnxMode = true;
            cur = -1;
            curMeta = nullptr;
            while (i < len && t[i] != '\n')
                i++;
            continue;
        }
        if (tnxMode) {
            const size_t ls = i;
            while (i < len && t[i] != '\n')
                i++;
            size_t le = i;
            while (le > ls && (t[le - 1] == '\r' || t[le - 1] == ' ' || t[le - 1] == '\t'))
                le--;
            const std::string line = t.substr(ls, le - ls);
            if (line.empty() || line[0] == '#')
                continue;
            if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
                out.push_back(2);
                pushMeta();
                cur = (int)out.size() - 1;
                if (metaOut) {
                    curMeta = &metaOut->back();
                    curMeta->valid = true;
                }
                continue;
            }
            if (!curMeta)
                continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = line.substr(0, eq);
            const std::string val = line.substr(eq + 1);
            if (key == "name") {
                curMeta->name = val;
            } else if (key == "group") {
                curMeta->group = val;
            } else if (key == "note") {
                curMeta->note = val;
            } else if (key == "value") {
                const std::vector<std::string> p = sfSplitStr(val, ';');
                if (p.size() == 5) {
                    TnxValueMeta vm;
                    vm.name = p[0];
                    vm.typeName = p[1];
                    vm.type = sfTnxTypeId(p[1]);
                    if (vm.type >= 0) {
                        sfTnxParseNum(vm.type, p[2], vm.defBits);
                        sfParseD(p[3], vm.minv);
                        sfParseD(p[4], vm.maxv);
                        curMeta->values.push_back(vm);
                    }
                }
            } else if (key == "names") {
                if (!curMeta->values.empty())
                    curMeta->values.back().presets = val;
            }
            continue;
        }
        if (t[i] == ';' || t[i] == '#' || (t[i] == '/' && i + 1 < len && t[i + 1] == '/') ||
            (t[i] == 'S' && i + 4 < len && t.compare(i, 5, "SFCE1") == 0)) {
            while (i < len && t[i] != '\n')
                i++;
            continue;
        }
        if (t[i] == '[') {
            i++;
            while (i < len && t[i] != ']' && t[i] != '\n')
                i++;
            if (i < len && t[i] == ']')
                i++;
            out.push_back(-1);
            pushMeta();
            cur = (int)out.size() - 1;
            continue;
        }
        if (t[i] == 'W' && i + 1 < len && t[i + 1] == '|') {
            const size_t ls = i;
            while (i < len && t[i] != '\n')
                i++;
            size_t le = i;
            while (le > ls && (t[le - 1] == '\r' || t[le - 1] == ' ' || t[le - 1] == '\t'))
                le--;
            int nf = 0;
            size_t q = ls;
            while (q <= le && nf < 17) {
                size_t r = q;
                while (r < le && t[r] != '|')
                    r++;
                nf++;
                if (r >= le)
                    break;
                q = r + 1;
            }
            if (nf < 9)
                continue;
            if (cur < 0) {
                out.push_back(1);
                pushMeta();
                cur = (int)out.size() - 1;
            }
            if (out[cur] < 0)
                out[cur] = 1;
            continue;
        }
        int wl = 0;
        while (i < len && sfHexVal(t[i]) >= 0 && wl < 9) {
            i++;
            wl++;
        }
        if (wl > 0 && wl <= 8) {
            if (cur < 0) {
                out.push_back(0);
                pushMeta();
                cur = (int)out.size() - 1;
            }
            if (out[cur] < 0)
                out[cur] = 0;
            continue;
        }
        while (i < len && t[i] != '\n')
            i++;
    }
    if (metaOut && metaOut->size() < out.size())
        metaOut->resize(out.size());
}

constexpr const char* kUiIni = "sdmc:/switch/sfcheat/state/ui.ini";

// v1.2.0: UI language. state/ui.ini wins; otherwise follow the console language
// (Chinese console -> Chinese UI, anything else -> English).
int detectSystemLang() {
    if (R_FAILED(setInitialize()))
        return nx2i18n::LangZh;
    u64 code = 0;
    SetLanguage sys = SetLanguage_ZHCN;
    const bool ok =
        R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &sys));
    setExit();
    if (!ok)
        return nx2i18n::LangZh;
    return (sys == SetLanguage_ZHCN || sys == SetLanguage_ZHTW) ? nx2i18n::LangZh : nx2i18n::LangEn;
}

void loadLangSetting() {
    std::string text;
    int lang = -1;
    if (readWholeFile(kUiIni, text)) {
        const size_t at = text.find("lang=");
        if (at != std::string::npos && at + 5 < text.size()) {
            const char c = text[at + 5];
            if (c == 'z' || c == 'Z')
                lang = nx2i18n::LangZh;
            else if (c == 'e' || c == 'E')
                lang = nx2i18n::LangEn;
        }
    }
    if (lang < 0)
        lang = detectSystemLang();
    nx2i18n::g_lang = lang;
    logLine("ovl: ui lang=%d (%s)", lang, lang == nx2i18n::LangEn ? "en" : "zh");
}

void saveLangSetting() {
    mkdir(kStateDir, 0777);
    FILE* f = fopen(kUiIni, "w");
    if (!f)
        return;
    fprintf(f, "lang=%s\n", nx2i18n::g_lang == nx2i18n::LangEn ? "en" : "zh");
    fclose(f);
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
    int count = 0, supported = 0, sfceFiles = 0, txtFiles = 0, tnxFiles = 0;
    u64 loadedTid = 0, loadedContent = 0;
    u32 lastError = 0;
    std::string note;
    std::string sourceLabel;
    std::vector<std::string> names;
    std::vector<u8> enabled;
    std::vector<s8> kinds; // v1.4.0: 1 SFCE value record, 0 native code, -1 empty, 2 TNX
    std::vector<TnxMeta> tnxMeta; // v3: aligned with entries (valid for kind 2)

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
        watchesLoadedSession = 0;
        loadedTid = loadedContent = 0;
        count = supported = 0;
        names.clear();
        enabled.clear();
        kinds.clear();
        tnxMeta.clear();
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
        if (!openRo()) {
            lastError = 0xE0000101u;
            return false;
        }
        if (pid && proc != INVALID_HANDLE)
            return true;
        u64 p = 0;
        Result rc = pmdmntGetApplicationProcessId(&p);
        if (R_FAILED(rc) || !p) {
            lastError = R_FAILED(rc) ? (u32)rc : 0xE0000103u;
            return false;
        }
        pid = p;
        tid = 0;
        pmdmntGetProgramId(&tid, p);
        if (proc == INVALID_HANDLE) {
            rc = kaihenGetApplicationProcess(&ro, pid, &proc);
            if (R_FAILED(rc)) {
                lastError = (u32)rc;
                proc = INVALID_HANDLE;
                pid = 0;
                return false;
            }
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

    static bool isReadableCodeRegion(u32 type) {
        return type == MemType_CodeStatic || type == MemType_CodeMutable ||
               type == MemType_ModuleCodeStatic || type == MemType_ModuleCodeMutable ||
               type == MemType_CodeReadOnly || type == MemType_CodeWritable;
    }

    // v1.4.1: walk every readable code/module region (RO can only map those),
    // tolerate query/read hiccups, verify the magic with linkAt(), and log the
    // walk summary so a failed bind can be diagnosed from overlay.log.
    bool scanForLink() {
        const u64 t0 = armGetSystemTick();
        std::vector<u8> buf(0x10000);
        struct RegLog {
            u64 addr, size;
            u32 type, perm;
            int ok;
        };
        RegLog regs[16];
        int regLog = 0;
        int regions = 0, cands = 0, readFail = 0, magicHits = 0, badMagic = 0;
        u64 bytes = 0;
        u64 addr = 0x1000;
        int failStreak = 0;
        auto msSince = [&](u64 s) -> u64 {
            const u64 f = armGetSystemTickFreq();
            return f ? ((armGetSystemTick() - s) * 1000ull) / f : 0;
        };
        auto logSummary = [&](int found) {
            logLine("link: scan regions=%d cands=%d bytes=%llu readfail=%d magic=%d bad=%d "
                    "elapsed=%llums found=%d",
                    regions, cands, (unsigned long long)bytes, readFail, magicHits, badMagic,
                    (unsigned long long)msSince(t0), found);
            for (int i = 0; i < regLog; i++)
                logLine("link: region %016llx size=%llx type=%u perm=%u read=%s",
                        (unsigned long long)regs[i].addr, (unsigned long long)regs[i].size,
                        regs[i].type, regs[i].perm, regs[i].ok ? "ok" : "fail");
        };
        for (int guard = 0; guard < 200000 && addr < 0x100000000000ULL; guard++) {
            MemoryInfo mi;
            memset(&mi, 0, sizeof(mi));
            const Result rc = kaihenQueryApplicationMemory(&ro, proc, addr, &mi);
            if (R_FAILED(rc) || mi.size == 0 || mi.addr + mi.size <= addr) {
                if (++failStreak > 64)
                    break;
                const u64 step = (!R_FAILED(rc) && mi.size && mi.addr + mi.size > addr)
                                     ? (mi.addr + mi.size - addr)
                                     : 0x1000;
                const u64 na = addr + (step ? step : 0x1000);
                if (na <= addr)
                    break;
                addr = na;
                continue;
            }
            failStreak = 0;
            regions++;
            const u64 rbase = mi.addr;
            const u64 rend = mi.addr + mi.size;
            if (isReadableCodeRegion(mi.type) && (mi.perm & Perm_R) && mi.size <= 0x4000000) {
                cands++;
                int regionOk = 0;
                for (size_t off = 0; off < mi.size;) {
                    size_t chunk = mi.size - off;
                    if (chunk > buf.size())
                        chunk = buf.size();
                    if (R_SUCCEEDED(kaihenReadApplicationMemory(&ro, proc, rbase + off,
                                                               buf.data(), chunk))) {
                        regionOk = 1;
                        bytes += chunk;
                        for (size_t i = 0; i + sizeof(u64) <= chunk; i += 8) {
                            u64 v = 0;
                            memcpy(&v, buf.data() + i, sizeof(v));
                            if (v == kSfMagic) {
                                magicHits++;
                                const u64 a = rbase + off + i;
                                if (linkAt(a)) {
                                    link = a;
                                    linkOk = true;
                                    saveCachedLink();
                                    logSummary(1);
                                    return true;
                                }
                                badMagic++;
                            }
                        }
                    } else {
                        readFail++;
                    }
                    off += chunk;
                }
                if (regLog < 16) {
                    regs[regLog].addr = rbase;
                    regs[regLog].size = mi.size;
                    regs[regLog].type = mi.type;
                    regs[regLog].perm = mi.perm;
                    regs[regLog].ok = regionOk;
                    regLog++;
                }
            }
            addr = rend;
        }
        logSummary(0);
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

    // v3: service one synchronous code read/write request from the helper
    // (the helper cannot read hidden code / cannot always write it itself).
    // ro:dmnt only accepts a range inside ONE memory region, so split at
    // region boundaries (pattern scan chunks may span adjacent regions).
    u64 appRegionEnd(u64 a) {
        MemoryInfo mi;
        if (R_SUCCEEDED(kaihenQueryApplicationMemory(&ro, proc, a, &mi)) && mi.size > 0 &&
            a >= mi.addr && a < mi.addr + mi.size)
            return mi.addr + mi.size;
        return a + 0x1000;
    }
    bool serviceCode(const SfLink& l) {
        if (l.code_state != 1 && l.code_state != 2)
            return true;
        u32 n = l.code_size;
        if (n > 0x10000)
            n = 0x10000;
        Result rc = 0;
        u32 off = 0;
        while (off < n && R_SUCCEEDED(rc)) {
            const u64 a = l.code_addr + off;
            const u64 b = l.code_buf + off;
            if (a < l.code_addr || b < l.code_buf) {
                rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
                break;
            }
            u32 step = n - off;
            const u64 ae = appRegionEnd(a), be = appRegionEnd(b);
            if (ae <= a || be <= b) {
                rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
                break;
            }
            if (ae - a < step)
                step = (u32)(ae - a);
            if (be - b < step)
                step = (u32)(be - b);
            static std::vector<u8> io;
            io.resize(step ? step : 1);
            if (l.code_state == 1) { // read code -> helper buffer
                rc = kaihenReadApplicationMemory(&ro, proc, a, io.data(), step);
                if (R_SUCCEEDED(rc))
                    rc = kaihenWriteApplicationMemory(&ro, proc, b, io.data(), step);
            } else { // write helper buffer -> code
                rc = kaihenReadApplicationMemory(&ro, proc, b, io.data(), step);
                if (R_SUCCEEDED(rc))
                    rc = kaihenWriteApplicationMemory(&ro, proc, a, io.data(), step);
            }
        if (R_FAILED(rc) || step == 0) {
            logLine("codeio: %s addr=%016llx buf=%016llx size=%x step=%x off=%x rc=0x%x",
                    l.code_state == 1 ? "read" : "write", (unsigned long long)a,
                    (unsigned long long)b, n, step, off, (u32)rc);
            if (step == 0)
                rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
            break;
        }
            off += step;
        }
        if (n == 0)
            rc = 0;
        const u32 result = R_SUCCEEDED(rc) ? 0u : (u32)rc;
        writeAt(offsetof(SfLink, code_result), &result, sizeof(result));
        const u32 st = 3;
        writeAt(offsetof(SfLink, code_state), &st, sizeof(st));
        return R_SUCCEEDED(rc);
    }

    // One command round-trip: args + optional payload, then bump command_id.
    // waitMs: how long to wait for the module to finish (scan ops take longer).
    bool send(u32 op, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, const void* payload = nullptr,
              u32 payloadLen = 0, SfLink* outLink = nullptr, int waitMs = 600) {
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
        const int loops = waitMs > 0 ? waitMs * 2 : 600;
        for (int i = 0; i < loops; i++) {
            SfLink l;
            if (readLink(l)) {
                if (l.code_state == 1 || l.code_state == 2)
                    serviceCode(l);
                if (l.done_id == next) {
                    lastError = l.error;
                    if (outLink)
                        *outLink = l;
                    return true;
                }
            }
            svcSleepThread(1000000);
        }
        lastError = 0xEFFFFFFFu;
        return false;
    }

    // Read every .txt / .sfce / .tnx in one directory (sorted by name). Returns
    // the number of non-empty files appended; 0 means the directory has no cheats.
    // .tnx (TalNX2 trainer) files are wrapped in ;!tnx markers so the core can
    // tell them apart from Atmosphere/SFCE text.
    int readCheatDir(const char* dirPath, std::string& text, int& txtN, int& sfceN,
                     int& tnxN) {
        txtN = 0;
        sfceN = 0;
        tnxN = 0;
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
            if (len > 4 && strcmp(n + len - 4, ".txt") == 0) {
                files.emplace_back(n);
                continue;
            }
            if (len > 4 && strcmp(n + len - 4, ".tnx") == 0)
                files.emplace_back(n); // TalNX2 trainer
        }
        closedir(d);
        std::sort(files.begin(), files.end());
        const size_t kTextBudget = 131000; // core SF_TEXT_MAX is 131072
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
            const char* fn = n.c_str();
            const size_t len = strlen(fn);
            const bool isSfce = len > 5 && strcmp(fn + len - 5, ".sfce") == 0;
            const bool isTnx = len > 4 && strcmp(fn + len - 4, ".tnx") == 0;
            const std::string wrapped =
                isTnx ? (";!tnx\n" + body + "\n;!tnx-end\n") : body;
            if (text.size() + wrapped.size() + 1 > kTextBudget)
                break; // protocol budget: stop adding further files
            if (!text.empty())
                text += "\n";
            text += wrapped;
            if (isSfce)
                sfceN++;
            else if (isTnx)
                tnxN++;
            else
                txtN++;
        }
        return txtN + sfceN + tnxN;
    }

    bool ready() {
        if (!refreshGame())
            return false;
        return bindLink();
    }

    void loadCheats(bool force = false) {
        note.clear();
        if (!gameRunning()) {
            note = L("没有运行游戏");
            return;
        }
        // The host TID (tid) is only known after refreshGame(); resolveContent()
        // maps host -> content, so the game must be bound first.
        if (!refreshGame()) {
            note = L("内存助手未连接（/switch/sfcheat/attach/core.nso 未注入，检查 kaiHEN 插件 sfcheat 与 attach=1）");
            logLine("open: attach missing host=%016llx err=0x%x (ro:dmnt / kaihenGetApplicationProcess failed)",
                    (unsigned long long)tid, lastError);
            return;
        }
        resolveContent();
        if (!bindLink()) {
            note = L("内存助手未连接（/switch/sfcheat/attach/core.nso 未注入，检查 kaiHEN 插件 sfcheat 与 attach=1）");
            logLine("open: helper core link missing host=%016llx content=%016llx err=0x%x",
                    (unsigned long long)tid, (unsigned long long)contentTid, lastError);
            return;
        }
        std::string text;
        txtFiles = sfceFiles = tnxFiles = 0;
        // v1.4.0: bring old seedswap cheats + the v1.3.0 ce-custom.sfce into the
        // sfcheat cheat dir first, so nothing disappears from the list.
        sfMigrateLegacyCheats(contentTid);
        char cdir[160];
        // 1) sfcheat/cheats/<content>  2) seedswap/cheats/<content> (legacy read-only)
        // Never fall back to the host TID: when a content game has no cheat
        // directory of its own, loading the host's cheats cross-contaminates
        // games (for example Wilds showing Ocarina of Time cheats).
        snprintf(cdir, sizeof(cdir), "%s/cheats/%016llx", kRootDir, (unsigned long long)contentTid);
        int got = readCheatDir(cdir, text, txtFiles, sfceFiles, tnxFiles);
        if (got > 0) {
            snprintf(cdir, sizeof(cdir), "/switch/sfcheat/cheats/%016llx/", (unsigned long long)contentTid);
            sourceLabel = cdir;
        }
        if (got == 0) {
            snprintf(cdir, sizeof(cdir), "sdmc:/switch/seedswap/cheats/%016llx",
                     (unsigned long long)contentTid);
            got = readCheatDir(cdir, text, txtFiles, sfceFiles, tnxFiles);
            if (got > 0) {
                snprintf(cdir, sizeof(cdir), L("/switch/seedswap/cheats/%016llx/（旧路径）"),
                         (unsigned long long)contentTid);
                sourceLabel = cdir;
            }
        }
        if (got == 0) {
            logLine("open: host=%016llx content=%016llx found=0 no cheat dir", 
                    (unsigned long long)tid, (unsigned long long)contentTid);
            SfLink info;
            if (send(SfOp_Info, 0, 0, 0, 0, nullptr, 0, &info)) {
                mainBase = info.rets[3];
                heapBase = info.rets[4];
                sessionId = info.rets[5];
                helperVersion = info.version;
            }
            loadWatches();
            note = L("没有金手指文件");
            char d[128];
            snprintf(d, sizeof(d), "/switch/sfcheat/cheats/%016llx/", (unsigned long long)contentTid);
            sourceLabel = d;
            loadedTid = tid;
            loadedContent = contentTid;
            count = 0;
            names.clear();
            enabled.clear();
            kinds.clear();
            tnxMeta.clear();
            return;
        }
        if (text.size() > 131000)
            text.resize(131000);
        // v1.4.0: per-entry kind (SFCE value record vs native code) for the
        // "adjust cheat value" list. v3: also parses .tnx metadata for UI.
        tnxMeta.clear();
        sfClassifyText(text, kinds, &tnxMeta);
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
            if (!send(SfOp_LoadBegin, 0, 0, 0, 0, nullptr, 0, nullptr, 20000)) {
                note = L("无法与内存助手对话");
                logLine("upload: LoadBegin failed");
                return;
            }
            for (size_t off = 0; off < text.size();) {
                size_t chunk = text.size() - off;
                if (chunk > kDataMax)
                    chunk = kDataMax;
                if (!send(SfOp_LoadChunk, off, chunk, 0, 0, text.data() + off, (u32)chunk)) {
                    note = L("金手指文本上传失败");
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
                note = L("金手指文本提交失败");
                logLine("upload: commit failed err=0x%x", lastError);
                return;
            }
            count = entries;
        }
        // Restore/locate CE watches only after the helper has chosen its final
        // main-module base (Commit calls selectMainBase); pointer watches store
        // anchor offsets relative to that base.
        loadWatches();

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
                snprintf(fallback, sizeof(fallback), L("项目 %d"), i + 1);
                nm = fallback;
            }
            names.push_back(nm);
        }
        if ((int)kinds.size() < count)
            kinds.resize(count, -1);
        else if ((int)kinds.size() > count)
            kinds.resize(count);
        if ((int)tnxMeta.size() < count)
            tnxMeta.resize(count);
        else if ((int)tnxMeta.size() > count)
            tnxMeta.resize(count);
        for (int i = 0; i < count; i++)
            if (i >= (int)kinds.size() || kinds[i] != 2)
                tnxMeta[i] = TnxMeta{};

        // Same game session -> the switches the user left on come back on and
        // are pushed to the module again (a new session starts all OFF).
        const int restored = restoreMask();
        pushMask();
        send(SfOp_Tick, 0, 0, 0, 0, nullptr, 0, nullptr, 20000);
        flushCodeQueue();

        logLine("load: dir=%s bytes=%zu txt=%d sfce=%d tnx=%d", sourceLabel.c_str(), text.size(),
                txtFiles, sfceFiles, tnxFiles);
        logLine("open: host=%016llx content=%016llx found=%d pid=%llu entries=%d reuse=%d "
                "main=%016llx heap=%016llx session=%016llx restored=%d",
                (unsigned long long)tid, (unsigned long long)contentTid, contentFound ? 1 : 0,
                (unsigned long long)pid, count, reuse ? 1 : 0, (unsigned long long)mainBase,
                (unsigned long long)heapBase, (unsigned long long)sessionId, restored);
        dumpDiag();
        dumpEntries();

        char line[192];
        if (restored > 0)
            snprintf(line, sizeof(line), L("已载入 %d 项（txt %d / sfce %d / tnx %d）· 已恢复开启 %d 项"), count,
                     txtFiles, sfceFiles, tnxFiles, restored);
        else
            snprintf(line, sizeof(line), L("已载入 %d 项（txt %d 个 / sfce %d 个 / tnx %d 个）"), count, txtFiles,
                     sfceFiles, tnxFiles);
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

    // v1.3.0: switch one entry on/off by name (used right after a custom cheat
    // is written + reloaded, so "加入金手指" behaves like turning a cheat on).
    bool enableByName(const std::string& n, bool on) {
        for (int i = 0; i < (int)names.size() && i < (int)enabled.size(); i++) {
            if (names[i] != n)
                continue;
            enabled[i] = on ? 1 : 0;
            pushMask();
            send(SfOp_Tick, 0, 0, 0, 0, nullptr, 0, nullptr, 20000);
            flushCodeQueue();
            saveMask();
            logLine("cheat: enable-by-name %s -> %d (idx %d)", n.c_str(), on ? 1 : 0, i);
            return true;
        }
        logLine("cheat: enable-by-name %s not found", n.c_str());
        return false;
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
        send(SfOp_Tick, 0, 0, 0, 0, nullptr, 0, nullptr, 20000);
        flushCodeQueue();
        saveMask();
        const EntryStatus s = status(idx);
        logLine("toggle[%d] %s -> %s sup=%d ok=%llu fail=%llu addr=%016llx val=%llx",
                idx, names[idx].c_str(), on ? "on" : "off", s.supported() ? 1 : 0,
                (unsigned long long)s.writes, (unsigned long long)s.fails,
                (unsigned long long)s.addr, (unsigned long long)s.val);
        if (idx < (int)kinds.size() && kinds[idx] == 2) {
            int vc = 0, ac = 0, ec = 0;
            bool applied = false;
            u64 la = 0;
            u32 okN = 0, failN = 0;
            if (tnxInfo(idx, vc, ac, applied, ec, la, okN, failN)) {
                logLine("tnx[%d] %s applied=%d err=%d(%s) acts=%d vals=%d addr=%016llx ok=%u fail=%u",
                        idx, names[idx].c_str(), applied ? 1 : 0, ec, sfTnxErrName(ec), ac, vc,
                        (unsigned long long)la, okN, failN);
                if (ec != 0 || !applied) {
                    std::string d;
                    if (tnxDiag(idx, d))
                        logLine("tnxdiag[%d] %s", idx, d.c_str());
                    else
                        logLine("tnxdiag[%d] unavailable (helper build too old?)", idx);
                }
            }
        }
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

    // -----------------------------------------------------------------
    // v8 Cheat Engine bridge (needs helper build tag >= 8)
    // -----------------------------------------------------------------
    int coreBuild = 0;
    u64 watchesLoadedSession = 0;
    // v1.4.1 diagnostics of the last CE scan (coreBuild >= 17 reports them)
    bool scanTimedOut = false;
    bool scanTrunc = false;
    bool scanQueryErr = false;
    u64 scanMs = 0;
    u64 scanBytes = 0;
    u32 scanRegions = 0;

    struct WatchInfo {
        u64 addr = 0, value = 0, cur = 0;
        int width = 4;
        int type = 0;
        bool used = false, on = false, lock = false, isFloat = false, ptr = false;
        // v1.3.0: filled for pointer watches so the entry can be copied into the
        // cheat list as a persistent chain.
        int noffs = 0;
        u32 offs[5] = {0, 0, 0, 0, 0};
        u64 anchor_off = 0;
        std::string name;
    };

    struct PtrStatus {
        bool ok = false, running = false, done = false, found = false;
        int level = 0, chains = 0, frontier = 0, next = 0;
        u64 cursor = 0;
        std::string text;
    };

    struct PtrChainInfo {
        u64 anchor_off = 0, resolved = 0;
        int n = 0;
        u32 offs[5] = {0, 0, 0, 0, 0};
    };

    bool ceReady() const { return linkOk && coreBuild >= 8; }

    struct ScanMeta {
        u32 count = 0;
        int type = 0;
        bool isFloat = false;
        u64 firstValue = 0;
    };

    ScanMeta scanMeta() {
        ScanMeta m;
        SfLink o;
        if (!send(SfOp_ScanGet, 0xFFFFFFFFull, 0, 0, 0, nullptr, 0, &o, 3000) || o.error)
            return m;
        m.count = (u32)o.rets[0];
        m.type = (int)o.rets[1];
        m.isFloat = o.rets[2] != 0;
        m.firstValue = o.rets[4];
        return m;
    }

    u32 scanFirst(int typeId, u64 value) {
        SfLink o;
        scanTimedOut = false;
        scanTrunc = scanQueryErr = false;
        scanMs = scanBytes = 0;
        scanRegions = 0;
        if (!send(SfOp_ScanFirst, (u64)typeId, value, 0, 0, nullptr, 0, &o, 90000)) {
            scanTimedOut = true;
            return 0;
        }
        if (o.error)
            return 0;
        if (coreBuild >= 17) {
            scanMs = o.rets[2];
            scanBytes = o.rets[3];
            scanRegions = (u32)o.rets[4];
            scanTrunc = (o.rets[5] & 1) != 0;
            scanQueryErr = (o.rets[5] & 2) != 0;
        }
        return (u32)o.rets[0];
    }

    u32 scanNext(int typeId, u64 value, int cmp) {
        SfLink o;
        scanTimedOut = false;
        if (!send(SfOp_ScanNext, (u64)typeId, value, 0, (u64)cmp, nullptr, 0, &o, 90000)) {
            scanTimedOut = true;
            return 0;
        }
        return (u32)o.rets[0];
    }

    bool scanGet(u32 idx, u64& addr, u64& cur) {
        SfLink o;
        if (!send(SfOp_ScanGet, (u64)idx, 0, 0, 0, nullptr, 0, &o, 5000) || o.error)
            return false;
        addr = o.rets[0];
        cur = o.rets[1];
        return true;
    }

    u32 scanCount() { return scanMeta().count; }

    void scanClear() { send(SfOp_ScanClear, 0, 0, 0, 0, nullptr, 0, nullptr, 2000); }

    bool memReadCe(u64 addr, int width, u64& out) {
        SfLink o;
        if (!send(SfOp_MemRead, addr, (u64)width, 0, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        out = o.rets[0];
        return true;
    }

    bool memWriteCe(u64 addr, int width, u64 value) {
        SfLink o;
        if (!send(SfOp_MemWrite, addr, (u64)width, value, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        return o.rets[0] != 0;
    }

    // ---- v3 TalNX2 .tnx value helpers ----
    bool tnxInfo(int idx, int& valCount, int& actCount, bool& applied, int& errCode,
                 u64& lastAddr, u32& okN, u32& failN) {
        SfLink o;
        if (!send(SfOp_TnxInfo, (u64)idx, 0, 0, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        if (!o.rets[0])
            return false;
        valCount = (int)o.rets[1];
        actCount = (int)o.rets[2];
        applied = o.rets[3] != 0;
        errCode = (int)o.rets[4];
        lastAddr = o.rets[5];
        okN = (u32)o.rets[6];
        failN = (u32)o.rets[7];
        return true;
    }

    bool tnxValGet(int idx, int valIdx, int& type, u64& bits) {
        SfLink o;
        if (!send(SfOp_TnxValGet, (u64)idx, (u64)valIdx, 0, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        type = (int)o.rets[0];
        bits = o.rets[1];
        return true;
    }

    int tnxValSet(int idx, int valIdx, u64 bits) {
        SfLink o;
        if (!send(SfOp_TnxValSet, (u64)idx, (u64)valIdx, bits, 0, nullptr, 0, &o, 20000))
            return 0xEE;
        return (int)o.rets[1];
    }

    bool tnxDiag(int idx, std::string& out) {
        SfLink o;
        if (!send(SfOp_TnxDiag, (u64)idx, 0, 0, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        if (!o.rets[0])
            return false;
        o.data[sizeof(o.data) - 1] = 0;
        out.assign((const char*)o.data);
        return !out.empty();
    }

    int watchCount() {
        SfLink o;
        int n = 0;
        if (!send(SfOp_WatchList, 0, 0, 0, 0, nullptr, 0, &o))
            return 0;
        const int maxN = (int)o.rets[5];
        for (int i = 0; i < maxN && i < 32; i++) {
            SfLink w;
            if (!send(SfOp_WatchList, (u64)i, 0, 0, 0, nullptr, 0, &w))
                break;
            if (w.rets[3] & 1)
                n++;
        }
        return n;
    }

    bool watchGet(int idx, WatchInfo& w) {
        SfLink o;
        if (!send(SfOp_WatchList, (u64)idx, 0, 0, 0, nullptr, 0, &o) || o.error)
            return false;
        w.addr = o.rets[0];
        w.width = (int)o.rets[1];
        w.value = o.rets[2];
        const u64 f = o.rets[3];
        w.used = (f & 1) != 0;
        w.on = (f & 2) != 0;
        w.lock = (f & 4) != 0;
        w.isFloat = (f & 8) != 0;
        w.ptr = (f & 0x10000ull) != 0;
        w.type = (int)((f >> 8) & 0xFFu);
        if (w.type < 0 || w.type >= 10)
            w.type = ceTypeForWidth(w.width, w.isFloat);
        w.cur = o.rets[4];
        w.name.assign((const char*)o.data);
        if (w.ptr) {
            u64 resolved = 0;
            int n = 0;
            u32 offs[5] = {0, 0, 0, 0, 0};
            u64 aoff = 0;
            if (watchChain(idx, aoff, n, offs, resolved)) {
                w.anchor_off = aoff;
                w.noffs = n;
                for (int k = 0; k < 5; k++)
                    w.offs[k] = offs[k];
            }
        }
        return true;
    }

    int watchAdd(u64 addr, int typeId, u64 value, bool lock, const std::string& name,
                 bool active = true) {
        const int width = ceWidthForType(typeId);
        const bool isFloat = ceFloatForType(typeId);
        const u64 flags = (active ? 2u : 0u) | (lock ? 4u : 0u) | (isFloat ? 8u : 0u) |
                          ((u64)(typeId & 0xF) << 8);
        SfLink o;
        if (!send(SfOp_WatchAdd, addr, (u64)width, value, flags, name.c_str(),
                  (u32)(name.size() + 1), &o, 2000) || o.error)
            return -1;
        return (int)o.rets[0];
    }

    int watchAddChain(u64 anchor_off, int noffs, const u32 offs[5], int typeId, u64 value,
                      bool lock, const std::string& name, bool active = true) {
        if (noffs < 1 || noffs > 5)
            return -1;
        u8 payload[128];
        memset(payload, 0, sizeof(payload));
        memcpy(payload, &anchor_off, 8);
        u32 n32 = (u32)noffs;
        memcpy(payload + 8, &n32, 4);
        u32 o5[5] = {0, 0, 0, 0, 0};
        for (int i = 0; i < noffs && i < 5; i++)
            o5[i] = offs[i];
        memcpy(payload + 12, o5, 20);
        size_t nl = name.size();
        if (nl > 60)
            nl = 60;
        memcpy(payload + 32, name.c_str(), nl);
        payload[32 + nl] = 0;
        const u64 flags = (active ? 2u : 0u) | (lock ? 4u : 0u);
        SfLink o;
        if (!send(SfOp_WatchAddChain, value, (u64)typeId, flags, 0, payload,
                  (u32)(32 + nl + 1), &o, 2000) || o.error)
            return -1;
        return (int)o.rets[0];
    }

    bool watchChain(int idx, u64& anchor_off, int& noffs, u32 offs[5], u64& resolved) {
        SfLink o;
        if (!send(SfOp_WatchChain, (u64)idx, 0, 0, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        for (int i = 0; i < 5; i++)
            offs[i] = (u32)o.rets[i];
        noffs = (int)o.rets[5];
        anchor_off = o.rets[6];
        resolved = o.rets[7];
        return true;
    }

    bool ptrStart(u64 target, int maxDepth, u32 maxOff) {
        SfLink o;
        if (!send(SfOp_PtrStart, target, (u64)maxDepth, (u64)maxOff, 0, nullptr, 0, &o, 2500) ||
            o.error)
            return false;
        return o.rets[0] != 0;
    }

    PtrStatus ptrStatusFrom(const SfLink& o) const {
        PtrStatus st;
        st.running = o.rets[0] != 0;
        st.done = o.rets[1] != 0;
        st.found = o.rets[2] != 0;
        st.level = (int)o.rets[3];
        st.chains = (int)o.rets[4];
        st.frontier = (int)o.rets[5];
        st.next = (int)o.rets[6];
        st.cursor = o.rets[7];
        st.text.assign((const char*)o.data);
        st.ok = true;
        return st;
    }

    PtrStatus ptrStep() {
        SfLink o;
        if (!send(SfOp_PtrStep, 0, 0, 0, 0, nullptr, 0, &o, 5000))
            return PtrStatus{};
        return ptrStatusFrom(o);
    }

    PtrStatus ptrQuery() {
        SfLink o;
        if (!send(SfOp_PtrStatus, 0, 0, 0, 0, nullptr, 0, &o, 2000))
            return PtrStatus{};
        return ptrStatusFrom(o);
    }

    void ptrStop() { send(SfOp_PtrStop, 0, 0, 0, 0, nullptr, 0, nullptr, 2000); }

    bool ptrChain(int idx, PtrChainInfo& c) {
        SfLink o;
        if (!send(SfOp_PtrChain, (u64)idx, 0, 0, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        for (int i = 0; i < 5; i++)
            c.offs[i] = (u32)o.rets[i];
        c.n = (int)o.rets[5];
        c.anchor_off = o.rets[6];
        c.resolved = o.rets[7];
        return true;
    }

    bool watchSet(int idx, u64 value, bool lock, bool on) {
        const u64 flags = (on ? 2u : 0u) | (lock ? 4u : 0u);
        SfLink o;
        if (!send(SfOp_WatchSet, (u64)idx, value, flags, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        return o.rets[0] != 0;
    }

    bool watchDel(int idx) {
        SfLink o;
        if (!send(SfOp_WatchDel, (u64)idx, 0, 0, 0, nullptr, 0, &o, 2000) || o.error)
            return false;
        return o.rets[0] != 0;
    }

    void watchClear() {
        send(SfOp_WatchClear, 0, 0, 0, 0, nullptr, 0, nullptr, 2000);
    }

    void watchPath(char* out, size_t cap) const {
        const u64 t = contentTid ? contentTid : tid;
        snprintf(out, cap, "%s/watch-%016llx.ini", kStateDir, (unsigned long long)t);
    }

    void saveWatches() {
        if (!ceReady())
            return;
        mkdir(kStateDir, 0777);
        char path[160];
        watchPath(path, sizeof(path));
        FILE* f = fopen(path, "w");
        if (!f)
            return;
        for (int i = 0; i < 32; i++) {
            WatchInfo w;
            if (!watchGet(i, w) || !w.used)
                continue;
            const char* nm = w.name.empty() ? "watch" : w.name.c_str();
            if (w.ptr) {
                u64 anchor = 0, resolved = 0;
                u32 offs[5] = {0, 0, 0, 0, 0};
                int noffs = 0;
                if (!watchChain(i, anchor, noffs, offs, resolved))
                    continue;
                fprintf(f, "P %d %016llx %d %u %u %u %u %u %d %016llx %s\n", w.type,
                        (unsigned long long)anchor, noffs, offs[0], offs[1], offs[2], offs[3],
                        offs[4], w.lock ? 1 : 0, (unsigned long long)w.value, nm);
            } else {
                fprintf(f, "W %d %016llx %d %016llx %s\n", w.type, (unsigned long long)w.addr,
                        w.lock ? 1 : 0, (unsigned long long)w.value, nm);
            }
        }
        fclose(f);
    }

    void loadWatches() {
        coreBuild = 0;
        if (!linkOk)
            return;
        SfLink b;
        if (send(SfOp_Diag, 0xFFFEull, 0, 0, 0, nullptr, 0, &b))
            coreBuild = (int)b.rets[0];
        if (coreBuild < 8)
            return;
        if (watchesLoadedSession == sessionId)
            return; // same game launch: the overlay process's watch table is still live
        // The helper lives in the game process: if it already holds watches, a
        // restarted overlay process must keep them (including active/lock state)
        // instead of clearing and restoring all-inactive copies from disk.
        const int liveWatches = watchCount();
        if (liveWatches > 0) {
            watchesLoadedSession = sessionId;
            logLine("watch: keep %d live entries (same game session)", liveWatches);
            return;
        }
        watchesLoadedSession = sessionId;
        watchClear();
        char path[160];
        watchPath(path, sizeof(path));
        FILE* f = fopen(path, "r");
        if (!f)
            return;
        // Saved CE watches belong to the previous launch. Restore them for
        // viewing/editing, but stopped (not locked) so stale addresses never
        // overwrite unrelated memory until the user enables them again.
        char buf[384];
        int added = 0;
        while (fgets(buf, sizeof(buf), f)) {
            if (buf[0] == 'P' && buf[1] == ' ') {
                unsigned type = 0, noffs = 0, o[5] = {0, 0, 0, 0, 0};
                int lock = 0;
                unsigned long long anchor = 0, value = 0;
                char name[160] = {};
                if (sscanf(buf, "P %u %llx %u %u %u %u %u %u %d %llx %159[^\n]", &type, &anchor,
                           &noffs, &o[0], &o[1], &o[2], &o[3], &o[4], &lock, &value, name) < 10)
                    continue;
                if (type >= 10 || noffs < 1 || noffs > 5)
                    continue;
                u32 offs[5] = {o[0], o[1], o[2], o[3], o[4]};
                if (watchAddChain((u64)anchor, (int)noffs, offs, (int)type, (u64)value, false, name,
                                  false) >= 0)
                    added++;
                continue;
            }
            if (buf[0] == 'W' && buf[1] == ' ') {
                unsigned type = 0;
                int lock = 0;
                unsigned long long addr = 0, value = 0;
                char name[160] = {};
                if (sscanf(buf, "W %u %llx %d %llx %159[^\n]", &type, &addr, &lock, &value,
                           name) < 4)
                    continue;
                if (type >= 10 || addr < 0x10000ull)
                    continue;
                if (watchAdd((u64)addr, (int)type, (u64)value, false, name, false) >= 0)
                    added++;
                continue;
            }
            unsigned long long addr = 0, value = 0;
            int width = 4, lock = 1, isFloat = 0;
            char name[128] = {};
            if (sscanf(buf, "%llx %d %d %d %llx %127[^\n]", &addr, &width, &lock, &isFloat, &value,
                       name) < 5)
                continue;
            if (addr < 0x10000ull || (width != 1 && width != 2 && width != 4 && width != 8))
                continue;
            const int type = ceTypeForWidth(width, isFloat != 0);
            if (watchAdd((u64)addr, type, (u64)value, false, name, false) >= 0)
                added++;
        }
        fclose(f);
        logLine("watch: restored %d entries (inactive)", added);
    }
};

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// CE (Cheat Engine) UI state and helpers
// ---------------------------------------------------------------------------
struct CeTypeDef {
    const char* name;
    int typeId;
    int width;
    bool isFloat;
    bool isSigned;
};
static const CeTypeDef kCeTypes[] = {
    {"u32", 0, 4, false, false}, {"u16", 1, 2, false, false}, {"u8", 2, 1, false, false},
    {"f32", 3, 4, true, false},  {"f64", 4, 8, true, false},  {"u64", 5, 8, false, false},
    {"s32", 6, 4, false, true},  {"s8", 7, 1, false, true},   {"s16", 8, 2, false, true},
    {"s64", 9, 8, false, true},
};
constexpr int kCeTypeCount = 10;

struct CeCmpDef {
    const char* name;
    int code;
    bool needsValue;
};
// Codes match the helper's scanMatchT(): 0 =, 1 !=, 2 >, 3 <, 4 >=, 5 <=,
// 6 changed, 7 increased, 8 decreased, 9 unchanged.
static const CeCmpDef kCeCmps[] = {
    {L("等于 (=)"), 0, true},       {L("不等于 (!=)"), 1, true}, {L("大于 (>)"), 2, true},
    {L("小于 (<)"), 3, true},       {L("大于等于 (>=)"), 4, true}, {L("小于等于 (<=)"), 5, true},
    {L("已变化"), 6, false},        {L("已增加"), 7, true},       {L("已减少"), 8, true},
    {L("未变化"), 9, false},
};
constexpr int kCeCmpCount = 10;

struct CeState {
    int typeIdx = 0;
    int compareIdx = 0;
    int resultsPage = 0;
    // keypad
    int keypadTarget = 0; // 0 first scan, 1 next scan, 2 watch value, 3 result lock value
    int keypadWatch = -1;
    int keypadResult = -1;
    int keypadType = 0;
    std::string keypadTitle;
    std::string input;
    int kpRow = 0, kpCol = 3;
    // busy scan
    int pendingKind = 0; // 1 first, 2 next
    int pendingType = 0;
    u64 pendingValue = 0;
    int pendingCmp = 0;
    int busyFrames = 0;
    int busySeq = 0;
    std::string busyDesc;
    // detail pages
    int detailWatch = -1;
    int detailResult = -1;
    // pointer scan
    u64 ptrTarget = 0;
    int ptrType = 0;
    int ptrDepth = 3;
    u32 ptrMaxOff = 0x4000;
    int ptrChainIdx = -1;
    int ptrPage = 0;
    int ptrPickPage = 0;
    bool ptrPickWatch = false;
    // v1.3.0 custom cheat entries ("加入金手指列表")
    int nameTarget = 0; // 1 from watch, 2 from pointer chain, 3 rename, 4 from cheat entry
    std::string nameText;
    int nameRow = 0, nameCol = 0;
    int cheatEntry = -1; // engine cheat entry index
    int cheatValIdx = 0; // v3: TNX value index being edited via keypad (target 5)
    int keypadReturn = 0; // 0 = old detail page, 1 = TalNX2-style panel (ListGui)
    std::string cheatName; // v1.4.0: group name of the cheat entry being edited
    std::string message;
};
static CeState g_ce;

static inline const CeTypeDef& ceType() {
    return kCeTypes[g_ce.typeIdx % kCeTypeCount];
}

static u32 ceMask(int width) {
    return width >= 4 ? 0xFFFFFFFFu : ((1u << (width * 8)) - 1u);
}

static bool parseCeRaw(const std::string& s, int typeId, u64& out) {
    if (s.empty())
        return false;
    if (typeId == 3) {
        char* end = nullptr;
        float f = strtof(s.c_str(), &end);
        if (!end || end == s.c_str() || *end)
            return false;
        u32 bits = 0;
        memcpy(&bits, &f, sizeof(bits));
        out = bits;
        return true;
    }
    if (typeId == 4) {
        char* end = nullptr;
        double d = strtod(s.c_str(), &end);
        if (!end || end == s.c_str() || *end)
            return false;
        u64 bits = 0;
        memcpy(&bits, &d, sizeof(bits));
        out = bits;
        return true;
    }
    if (ceSignedForType(typeId)) {
        char* end = nullptr;
        errno = 0;
        long long v = strtoll(s.c_str(), &end, 10);
        if (errno || !end || end == s.c_str() || *end)
            return false;
        const int width = ceWidthForType(typeId);
        if (width == 8) {
            out = (u64)v;
        } else {
            const u64 mask = (1ull << (width * 8)) - 1ull;
            out = (u64)v & mask;
        }
        return true;
    }
    if (s[0] == '-')
        return false;
    char* end = nullptr;
    errno = 0;
    unsigned long long v = strtoull(s.c_str(), &end, 10);
    if (errno || !end || end == s.c_str() || *end)
        return false;
    const int width = ceWidthForType(typeId);
    if (width == 8)
        out = (u64)v;
    else
        out = (u64)v & ((1ull << (width * 8)) - 1ull);
    return true;
}

static std::string ceShort(u64 v, int typeId) {
    char buf[64];
    switch (typeId) {
    case 1:
        snprintf(buf, sizeof(buf), "%u", (unsigned)(v & 0xFFFFu));
        break;
    case 2:
        snprintf(buf, sizeof(buf), "%u", (unsigned)(v & 0xFFu));
        break;
    case 3: {
        const u32 bits = (u32)v;
        float f = 0;
        memcpy(&f, &bits, sizeof(f));
        snprintf(buf, sizeof(buf), "%.7g", (double)f);
        break;
    }
    case 4: {
        double d = 0;
        memcpy(&d, &v, sizeof(d));
        snprintf(buf, sizeof(buf), "%.10g", d);
        break;
    }
    case 5:
        snprintf(buf, sizeof(buf), "%llu", (unsigned long long)v);
        break;
    case 6:
        snprintf(buf, sizeof(buf), "%d", (int)(s32)(u32)v);
        break;
    case 7:
        snprintf(buf, sizeof(buf), "%d", (int)(s8)(u8)v);
        break;
    case 8:
        snprintf(buf, sizeof(buf), "%d", (int)(s16)(u16)v);
        break;
    case 9:
        snprintf(buf, sizeof(buf), "%lld", (long long)(s64)v);
        break;
    default:
        snprintf(buf, sizeof(buf), "%u", (unsigned)(u32)v);
        break;
    }
    return buf;
}

static std::string ceInputText(u64 v, int typeId) {
    return ceShort(v, typeId);
}

static std::string ceTypeName(int typeId) {
    for (int i = 0; i < kCeTypeCount; i++) {
        if (kCeTypes[i].typeId == typeId)
            return kCeTypes[i].name;
    }
    return "u32";
}

static std::string ceFitText(tsl::gfx::Renderer* r, std::string s, u32 font, s32 maxW) {
    if (maxW <= 0)
        return "";
    if (r->getTextDimensions(s, false, font).first <= maxW)
        return s;
    while (!s.empty()) {
        // pop one UTF-8 code point
        while (!s.empty() && (s.back() & 0xC0) == 0x80)
            s.pop_back();
        if (!s.empty())
            s.pop_back();
        std::string t = s + "…";
        if (r->getTextDimensions(t, false, font).first <= maxW)
            return t;
    }
    return "";
}

// Two-line list row used by CE pages (title + subtitle + short right-side value).
class CeRow : public tsl::elm::ListItem {
public:
    CeRow(const std::string& title, const std::string& sub, const std::string& right = "")
        : tsl::elm::ListItem(title), m_title(title), m_sub(sub), m_right(right) {}

    // Broken entries (address no longer readable / pointer chain dead) are drawn
    // in red so a stale watch is obvious at a glance.
    void setBroken(bool broken) { m_broken = broken; }

    void draw(tsl::gfx::Renderer* r) override {
        const bool focused = this->hasFocus();
        const tsl::Color textCol = m_broken
                                       ? tsl::Color(0xF, 0x3, 0x3, 0xF)
                                       : (focused ? tsl::selectedTextColor : tsl::defaultTextColor);
        const s32 x = this->getX() + 16;
        const s32 y = this->getY();
        const s32 w = this->getWidth();
        // drawString takes a baseline, not a top edge. Center each line in its half of the 54px row.
        const s32 titleBase = r->getVerticalCenterBaseline(y, 28, 20);
        const s32 subBase = r->getVerticalCenterBaseline(y + 26, 28, 16);
        s32 rightW = 0;
        if (!m_right.empty()) {
            rightW = r->getTextDimensions(m_right, false, 18).first;
            r->drawString(m_right, false, this->getX() + w - rightW - 15, titleBase, 18, textCol);
            rightW += 14;
        }
        std::string title = ceFitText(r, m_title, 20, w - 16 - 17 - rightW);
        r->drawString(title, false, x, titleBase, 20, textCol);
        if (!m_sub.empty()) {
            std::string sub = ceFitText(r, m_sub, 16, w - 16 - 17);
            r->drawString(sub, false, x, subBase, 16,
                          m_broken ? tsl::Color(0xC, 0x2, 0x2, 0xF) : tsl::Color(0xA, 0xA, 0xA, 0xF));
        }
    }

private:
    std::string m_title, m_sub, m_right;
    bool m_broken = false;
};

// ---------------------------------------------------------------------------
// Numeric keypad (drawn in one element; controller + touch)
// ---------------------------------------------------------------------------
enum {
    KP_DOT = 10,
    KP_DEL = 11,
    KP_CLR = 12,
    KP_CANCEL = 13,
    KP_OK = 14,
    KP_NEG = 15,
    KP_NONE = -1,
};

static bool kpAllowDot() { return ceFloatForType(g_ce.keypadType); }
static bool kpAllowNeg() { return ceSignedForType(g_ce.keypadType); }

static int kpIdAt(int row, int col) {
    if (row < 0 || row > 3 || col < 0 || col > 3)
        return KP_NONE;
    if (row == 0)
        return col < 3 ? (col + 1) : KP_DEL;
    if (row == 1)
        return col < 3 ? (col + 4) : KP_CLR;
    if (row == 2)
        return col < 3 ? (col + 7) : KP_CANCEL;
    if (col == 0)
        return kpAllowNeg() ? KP_NEG : KP_NONE;
    if (col == 1)
        return 0;
    if (col == 2)
        return kpAllowDot() ? KP_DOT : KP_NONE;
    return KP_OK;
}

static int kpColsInRow(int row) {
    (void)row;
    return 4;
}

static void kpClampCursor() {
    if (g_ce.kpRow < 0)
        g_ce.kpRow = 0;
    if (g_ce.kpRow > 3)
        g_ce.kpRow = 3;
    if (g_ce.kpCol < 0)
        g_ce.kpCol = 0;
    if (g_ce.kpCol > 3)
        g_ce.kpCol = 3;
    if (kpIdAt(g_ce.kpRow, g_ce.kpCol) == KP_NONE) {
        int best = -1;
        for (int c = 0; c < 4; c++) {
            if (kpIdAt(g_ce.kpRow, c) == KP_NONE)
                continue;
            const int d = c > g_ce.kpCol ? c - g_ce.kpCol : g_ce.kpCol - c;
            if (best < 0)
                best = c;
            else {
                const int bd = best > g_ce.kpCol ? best - g_ce.kpCol : g_ce.kpCol - best;
                if (d < bd)
                    best = c;
            }
        }
        if (best >= 0)
            g_ce.kpCol = best;
    }
}

static void kpMove(int dx, int dy) {
    if (dx != 0) {
        int c = g_ce.kpCol + dx;
        while (c >= 0 && c < 4) {
            if (kpIdAt(g_ce.kpRow, c) != KP_NONE) {
                g_ce.kpCol = c;
                break;
            }
            c += dx;
        }
    }
    if (dy != 0) {
        int r = g_ce.kpRow + dy;
        if (r < 0)
            r = 0;
        if (r > 3)
            r = 3;
        g_ce.kpRow = r;
        kpClampCursor();
    }
}

static void ceKeypadActivate(int id);
static void ceKeypadCancel();

// v1.4.0: the numeric keypad draws its own centred header (title + subtitle),
// input box, key grid and hints inside the content area. The OverlayFrame
// title/subtitle stay empty on this page: drawing the same text through the
// frame header stack is what produced the doubled/overlapping line on top.
class KeypadView : public tsl::elm::Element {
public:
    void layout(u16 parentX, u16 parentY, u16 parentWidth, u16 parentHeight) override {
        this->setBoundaries(parentX, parentY, parentWidth, parentHeight);
    }

    tsl::elm::Element* requestFocus(tsl::elm::Element*, tsl::FocusDirection) override { return nullptr; }

    static constexpr int kCols = 4;
    static constexpr int kRows = 4;
    static constexpr s32 kGapX = 6;
    static constexpr s32 kGapY = 8;
    static constexpr s32 kCellH = 60;
    static constexpr s32 kBoxH = 52;
    static constexpr s32 kHeadH = 54; // title 30 + subtitle 24
    static constexpr s32 kTitleFont = 24;
    static constexpr s32 kSubFont = 16;

    struct Geom {
        s32 ox = 0, oy = 0, ow = 0, oh = 0;
        s32 titleBase = 0, subBase = 0;
        s32 boxY = 0, boxH = 0;
        s32 cellW = 0, cellH = 0;
        s32 gridX = 0, gridY = 0, gridW = 0, gridH = 0;
        s32 msgBase = 0, hintBase1 = 0, hintBase2 = 0;
        bool hasMsg = false;
    };

    static Geom geom(tsl::gfx::Renderer* r, s32 ox, s32 oy, s32 ow, s32 oh) {
        Geom g;
        g.ox = ox;
        g.oy = oy;
        g.ow = ow;
        g.oh = oh;
        g.cellW = (ow - (kCols - 1) * kGapX) / kCols;
        g.cellH = kCellH;
        g.gridW = kCols * g.cellW + (kCols - 1) * kGapX;
        g.gridH = kRows * g.cellH + (kRows - 1) * kGapY;
        g.boxH = kBoxH;
        g.hasMsg = !g_ce.message.empty();
        const s32 msgH = g.hasMsg ? 24 : 0;
        const s32 hintH = 22 + 22;
        const s32 total = kHeadH + 10 + g.boxH + 14 + g.gridH + 14 + msgH + hintH;
        s32 top = oy + (oh - total) / 2;
        if (top < oy + 2)
            top = oy + 2;
        g.boxY = top + kHeadH + 10;
        g.gridY = g.boxY + g.boxH + 14;
        g.gridX = ox + (ow - g.gridW) / 2;
        s32 y = g.gridY + g.gridH + 14;
        if (r) {
            g.titleBase = r->getVerticalCenterBaseline(top, 30, kTitleFont);
            g.subBase = r->getVerticalCenterBaseline(top + 30, 24, kSubFont);
            g.msgBase = r->getVerticalCenterBaseline(y, 22, 18);
        }
        if (g.hasMsg)
            y += 24;
        if (r) {
            g.hintBase1 = r->getVerticalCenterBaseline(y, 22, 17);
            g.hintBase2 = r->getVerticalCenterBaseline(y + 22, 22, 17);
        }
        return g;
    }

    static void cellRect(const Geom& g, int row, int col, s32& x, s32& y, s32& w, s32& h) {
        x = g.gridX + col * (g.cellW + kGapX);
        y = g.gridY + row * (g.cellH + kGapY);
        w = g.cellW;
        h = g.cellH;
    }

    static void drawCentered(tsl::gfx::Renderer* r, const std::string& text, s32 ox, s32 ow, s32 base,
                             u32 font, const tsl::Color& col) {
        if (text.empty())
            return;
        const s32 tw = r->getTextDimensions(text, false, font).first;
        r->drawString(text, false, ox + (ow - tw) / 2, base, font, col);
    }

    void draw(tsl::gfx::Renderer* r) override {
        const s32 x = this->getX();
        const s32 y = this->getY();
        const s32 w = this->getWidth();
        const s32 h = this->getHeight();
        const Geom g = geom(r, x, y, w, h);
        const auto textCol = tsl::Color(0xF, 0xF, 0xF, 0xF);

        // centred header: title + subtitle (the user's "再次扫描 · 等于 (=)" line)
        drawCentered(r, L("输入数值"), x, w, g.titleBase, kTitleFont, textCol);
        drawCentered(r, g_ce.keypadTitle, x, w, g.subBase, kSubFont, tsl::Color(0xB, 0xC, 0xF, 0xF));

        // input box
        r->drawRoundedRect(x, g.boxY, w, g.boxH, 8, tsl::Color(0x0, 0x0, 0x0, 0xF));
        std::string shown = g_ce.input.empty() ? "_" : g_ce.input + "_";
        const s32 tw = r->getTextDimensions(shown, false, 30).first;
        r->drawString(shown, false, x + w - tw - 14, r->getVerticalCenterBaseline(g.boxY, g.boxH, 30),
                      30, textCol);

        // buttons
        for (int row = 0; row < kRows; row++) {
            const int cols = kpColsInRow(row);
            for (int col = 0; col < cols; col++) {
                const int id = kpIdAt(row, col);
                if (id == KP_NONE)
                    continue;
                s32 bx, by, bw, bh;
                cellRect(g, row, col, bx, by, bw, bh);
                const bool sel = (g_ce.kpRow == row && g_ce.kpCol == col);
                tsl::Color bg = tsl::Color(0x2, 0x2, 0x3, 0xD);
                if (id == KP_OK)
                    bg = sel ? tsl::Color(0x1, 0x8, 0x3, 0xF) : tsl::Color(0x1, 0x5, 0x2, 0xE);
                else if (id == KP_CANCEL)
                    bg = sel ? tsl::Color(0x9, 0x2, 0x2, 0xF) : tsl::Color(0x5, 0x1, 0x1, 0xE);
                else if (sel)
                    bg = tsl::Color(0x2, 0x6, 0xC, 0xF);
                r->drawRoundedRect(bx, by, bw, bh, 8, bg);

                const char* label = "";
                char dbuf[8];
                if (id >= 0 && id <= 9) {
                    snprintf(dbuf, sizeof(dbuf), "%d", id);
                    label = dbuf;
                } else if (id == KP_DOT) {
                    label = ".";
                } else if (id == KP_NEG) {
                    label = "-";
                } else if (id == KP_DEL) {
                    label = L("退格");
                } else if (id == KP_CLR) {
                    label = L("清空");
                } else if (id == KP_CANCEL) {
                    label = L("取消");
                } else if (id == KP_OK) {
                    label = L("确定");
                }
                const u32 font = (id >= 0 && id <= 9) || id == KP_DOT || id == KP_NEG ? 28 : 22;
                const s32 lw = r->getTextDimensions(label, false, font).first;
                const s32 base = r->getVerticalCenterBaseline(by, bh, font);
                r->drawString(label, false, bx + (bw - lw) / 2, base, font, textCol);
            }
        }

        // message / hints (centred)
        if (g.hasMsg)
            drawCentered(r, ceFitText(r, g_ce.message, 18, w), x, w, g.msgBase, 18,
                         tsl::Color(0xF, 0x6, 0x4, 0xF));
        drawCentered(r, L("方向键 / A 选择    X 退格    Y 清空"), x, w, g.hintBase1, 17,
                     tsl::Color(0xB, 0xB, 0xB, 0xF));
        drawCentered(r, L("B 返回上一层（不会删除字符）"), x, w, g.hintBase2, 17,
                     tsl::Color(0xB, 0xB, 0xB, 0xF));
    }

    bool onTouch(tsl::elm::TouchEvent ev, s32 cx, s32 cy, s32 px, s32 py, s32 ix, s32 iy) override {
        (void)cx;
        (void)cy;
        if (ev != tsl::elm::TouchEvent::Release)
            return true;
        // only treat it as a tap when the finger did not drag far
        const s32 dx = ix - px, dy = iy - py;
        if (dx * dx + dy * dy > 40 * 40)
            return true;
        const Geom g = geom(nullptr, this->getX(), this->getY(), this->getWidth(), this->getHeight());
        for (int row = 0; row < kRows; row++) {
            const int cols = kpColsInRow(row);
            for (int col = 0; col < cols; col++) {
                const int id = kpIdAt(row, col);
                if (id == KP_NONE)
                    continue;
                s32 bx, by, bw, bh;
                cellRect(g, row, col, bx, by, bw, bh);
                if (ix >= bx && ix < bx + bw && iy >= by && iy < by + bh) {
                    g_ce.kpRow = row;
                    g_ce.kpCol = col;
                    ceKeypadActivate(id);
                    return true;
                }
            }
        }
        return true;
    }
};

class CeGui;
class CeTypeGui;
class CeFilterGui;
class KeypadGui;
class CeBusyGui;
class CeResultsGui;
class CeResultDetailGui;
class CeWatchGui;
class CeWatchDetailGui;
class CePtrGui;
class CePtrPickGui;
class CePtrBusyGui;
class CePtrResultsGui;
class CePtrDetailGui;
class ListGui;
class NameEditorGui;
class CheatPickGui;
class CheatEntryGui;

static void ceNameCommit();
static void ceNameCancel();

// ---------------------------------------------------------------------------
// TalNX2-style popup panel geometry (shared by the main panel and tool pages)
// ---------------------------------------------------------------------------
static constexpr s32 kPanelMargin = 8;
static constexpr s32 kPanelW = 432;
static constexpr s32 kPanelX = kPanelMargin;
static constexpr s32 kPad = 14;
static constexpr s32 kCX = kPanelX + kPad;      // 22
static constexpr s32 kCW = kPanelW - 2 * kPad;  // 404
static constexpr s32 kBarY = 8, kBarH = 52;
static constexpr s32 kPanelY = 64, kPanelH = 648;
static constexpr s32 kTabY = 130, kTabH = 28;
static constexpr s32 kContentTop = 168, kContentBottom = 662;
static constexpr s32 kContentH = kContentBottom - kContentTop;
static constexpr s32 kCardGap = 5;
static constexpr s32 kToolCount = 4;
static constexpr s32 kSettingCount = 4;
// Tool subpages have no tab strip: content starts right below the status line.
static constexpr s32 kPageContentTop = 138;
static constexpr s32 kPageContentBottom = 662;
static constexpr s32 kPageContentH = kPageContentBottom - kPageContentTop;

static u64 tnxPageMs() {
    static const u64 f = armGetSystemTickFreq();
    static const u64 t0 = armGetSystemTick();
    return f ? ((armGetSystemTick() - t0) * 1000ull) / f : 0;
}

// Shared TalNX2-style rounded popup list used by the "工具" subpages so they
// stay inside the same popup layer (same chrome, cards, touch scrolling and
// right-aligned layer coordinates) instead of falling back to the old Tesla
// full-frame list.
class TnxListGui : public tsl::Gui {
public:
    struct Row {
        std::string title, sub, value;
        bool error = false;
        bool disabled = false;
        bool chevron = true;
        int id = -1;
    };

    tsl::elm::Element* createUI() override;
    bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                     HidAnalogStickState analogStickL = {}, HidAnalogStickState analogStickR = {}) override;
    void drawPage(tsl::gfx::Renderer* r);

protected:
    virtual void build() = 0;
    virtual void onAction(int id) = 0;
    virtual void onBack() = 0;
    void selectFirstActionable();
    void setTitle(const std::string& t) { m_title = t; }
    void setSubtitle(const std::string& s) { m_sub = s; }
    void addRow(const std::string& title, const std::string& sub = std::string(),
                const std::string& value = std::string(), int id = -1, bool error = false,
                bool disabled = false, bool chevron = true) {
        Row r;
        r.title = title;
        r.sub = sub;
        r.value = value;
        r.id = id;
        r.error = error;
        r.disabled = disabled;
        r.chevron = chevron;
        m_rows.push_back(std::move(r));
    }
    void clearRows() { m_rows.clear(); }
    void resetScroll() { m_scroll = m_scrollTarget = 0; }

    std::string m_title, m_sub;
    std::vector<Row> m_rows;

private:
    struct Hit {
        int kind = 0; // 1 row, 2 back capsule
        int idx = 0;
        s32 x = 0, y = 0, w = 0, h = 0;
    };
    void moveSelection(int dir);
    void ensureSelectedVisible();
    s32 rowHeight(const Row& r) const;

    std::vector<Hit> m_hits;
    std::vector<s32> m_itemY, m_itemH;
    int m_selected = 0;
    float m_scroll = 0, m_scrollTarget = 0;
    float m_contentH = 0;
    bool m_touchDown = false, m_dragging = false, m_scrolled = false;
    s32 m_downX = 0, m_downY = 0, m_lastY = 0;
    float m_dragStart = 0;
};

class TnxPageElement : public tsl::elm::Element {
public:
    explicit TnxPageElement(TnxListGui* owner) : m_owner(owner) {}
    void layout(u16 parentX, u16 parentY, u16 parentWidth, u16 parentHeight) override {
        this->setBoundaries(parentX, parentY, parentWidth, parentHeight);
    }
    tsl::elm::Element* requestFocus(tsl::elm::Element*, tsl::FocusDirection) override { return nullptr; }
    void draw(tsl::gfx::Renderer* r) override {
        if (m_owner)
            m_owner->drawPage(r);
    }
private:
    TnxListGui* m_owner = nullptr;
};

tsl::elm::Element* TnxListGui::createUI() {
    m_rows.clear();
    m_title.clear();
    m_sub.clear();
    m_hits.clear();
    m_itemY.clear();
    m_itemH.clear();
    m_scroll = m_scrollTarget = 0;
    m_contentH = 0;
    m_touchDown = m_dragging = m_scrolled = false;
    m_selected = 0;
    build();
    if (m_title.empty())
        m_title = "NX2-Cheat";
    selectFirstActionable();
    return new TnxPageElement(this);
}

s32 TnxListGui::rowHeight(const Row& r) const {
    return r.sub.empty() ? 44 : 58;
}

void TnxListGui::selectFirstActionable() {
    m_selected = 0;
    for (int i = 0; i < (int)m_rows.size(); i++) {
        if (!m_rows[i].disabled && m_rows[i].id >= 0) {
            m_selected = i;
            return;
        }
    }
}

void TnxListGui::moveSelection(int dir) {
    const int n = (int)m_rows.size();
    if (n <= 0)
        return;
    int i = m_selected;
    for (int k = 0; k < n; k++) {
        i += dir;
        if (i < 0)
            i = n - 1;
        if (i >= n)
            i = 0;
        if (!m_rows[i].disabled && m_rows[i].id >= 0) {
            m_selected = i;
            break;
        }
    }
    ensureSelectedVisible();
}

void TnxListGui::ensureSelectedVisible() {
    if (m_selected < 0 || m_selected >= (int)m_itemY.size())
        return;
    s32 maxS = (s32)m_contentH - kPageContentH;
    if (maxS < 0)
        maxS = 0;
    s32 top = m_itemY[m_selected];
    s32 bottom = top + m_itemH[m_selected];
    if (top < (s32)m_scrollTarget + kPageContentTop)
        m_scrollTarget = (float)(top - kPageContentTop);
    else if (bottom > (s32)m_scrollTarget + kPageContentBottom)
        m_scrollTarget = (float)(bottom - kPageContentBottom);
    if (m_scrollTarget < 0)
        m_scrollTarget = 0;
    if (m_scrollTarget > maxS)
        m_scrollTarget = (float)maxS;
}

bool TnxListGui::handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                             HidAnalogStickState analogStickL, HidAnalogStickState analogStickR) {
    (void)keysHeld;
    (void)analogStickL;
    (void)analogStickR;

    if (keysDown & HidNpadButton_B) {
        onBack();
        return true;
    }
    if (keysDown & HidNpadButton_Up) {
        moveSelection(-1);
        return true;
    }
    if (keysDown & HidNpadButton_Down) {
        moveSelection(1);
        return true;
    }
    if (keysDown & HidNpadButton_A) {
        if (m_selected >= 0 && m_selected < (int)m_rows.size()) {
            const Row& r = m_rows[m_selected];
            if (!r.disabled && r.id >= 0) {
                const int id = r.id;
                onAction(id);
                return true;
            }
        }
        return true;
    }

    // Touch coordinates arrive in 1280x720 screen space; the overlay layer is
    // placed at the right edge (ult::layerEdge = 832 logical px) so subtract it
    // to get coordinates local to our 448x720 frame.
    const s32 edge = (s32)ult::layerEdge;
    const bool rawTouch = (touchPos.x != 0 || touchPos.y != 0);
    s32 tx = (s32)touchPos.x - edge;
    const s32 ty = (s32)touchPos.y;
    const bool touching = rawTouch && tx >= 0 && tx < 448;

    auto hitTest = [&](s32 x, s32 y, Hit& out) -> bool {
        for (int i = (int)m_hits.size() - 1; i >= 0; i--) {
            const Hit& h = m_hits[i];
            if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) {
                out = h;
                return true;
            }
        }
        return false;
    };

    if (!touching) {
        if (m_touchDown) {
            const bool dragged = m_dragging || m_scrolled;
            const s32 ux = m_downX, uy = m_downY;
            m_touchDown = false;
            m_dragging = false;
            m_scrolled = false;
            if (!dragged) {
                Hit h;
                if (hitTest(ux, uy, h)) {
                    if (h.kind == 2) {
                        onBack();
                        return true;
                    }
                    if (h.kind == 1 && h.idx >= 0 && h.idx < (int)m_rows.size()) {
                        const Row& r = m_rows[h.idx];
                        if (!r.disabled && r.id >= 0) {
                            m_selected = h.idx;
                            const int id = r.id;
                            onAction(id);
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    }

    if (!m_touchDown) {
        m_touchDown = true;
        m_dragging = false;
        m_scrolled = false;
        m_downX = tx;
        m_downY = m_lastY = ty;
        m_dragStart = m_scrollTarget;
    } else {
        const s32 dy = ty - m_downY;
        m_lastY = ty;
        if (!m_dragging && (dy > 8 || dy < -8))
            m_dragging = true;
        if (m_dragging) {
            m_scrolled = true;
            float maxS = m_contentH - (float)kPageContentH;
            if (maxS < 0)
                maxS = 0;
            m_scrollTarget = m_dragStart - (float)dy;
            if (m_scrollTarget < 0)
                m_scrollTarget = 0;
            if (m_scrollTarget > maxS)
                m_scrollTarget = maxS;
            m_scroll = m_scrollTarget;
        }
    }
    return false;
}

void TnxListGui::drawPage(tsl::gfx::Renderer* r) {
    using FC = tsl::FullColor;
    const FC panelCol(15, 18, 27, 226);
    const FC edgeCol(255, 255, 255, 60);
    const FC cardCol(255, 255, 255, 18);
    const FC chosenCol(58, 122, 246, 92);
    const FC heldCol(58, 122, 246, 150);
    const FC accent(96, 158, 255, 255);
    const FC dim(200, 208, 224, 205);
    const FC text(255, 255, 255, 255);
    const FC good(98, 220, 140, 255);
    const FC bad(255, 138, 120, 255);
    const FC lineCol(255, 255, 255, 30);
    const FC fieldCol(0, 0, 0, 110);

    m_hits.clear();
    r->clearScreen();

    // separate gradient title bar
    r->drawRoundedRect(kPanelX, kBarY, kPanelW, kBarH, 16, edgeCol);
    r->drawGradientRect(kPanelX + 1, kBarY + 1, kPanelW - 2, kBarH - 2, 15,
                        FC(30, 72, 140, 248), FC(18, 42, 86, 248));
    {
        const std::string t = ceFitText(r, m_title, 20, kPanelW - 24 - 54 - 12);
        r->drawString(t, false, kCX, r->getVerticalCenterBaseline(kBarY, kBarH, 20), 20, text);
    }
    const s32 closeX = kPanelX + kPanelW - 12 - 54;
    const s32 closeY = kBarY + (kBarH - 26) / 2;
    r->drawRoundedRect(closeX, closeY, 54, 26, 13, FC(255, 255, 255, 42));
    {
        std::string cl = std::string("B  ") + L("返回");
        const s32 tw = r->getTextDimensions(cl, false, 12).first;
        r->drawString(cl, false, closeX + (54 - tw) / 2,
                      r->getVerticalCenterBaseline(closeY, 26, 12), 12, text);
    }
    m_hits.push_back({2, 0, closeX, closeY, 54, 26});

    // main glass panel
    r->drawRoundedRect(kPanelX, kPanelY, kPanelW, kPanelH, 18, edgeCol);
    r->drawRoundedRect(kPanelX + 1, kPanelY + 1, kPanelW - 2, kPanelH - 2, 17, panelCol);

    {
        const s32 sw = r->getTextDimensions(m_sub, false, 12).first;
        r->drawString(ceFitText(r, m_sub, 12, kCW), false, kCX,
                      r->getVerticalCenterBaseline(86, 26, 12), 12, dim);
        (void)sw;
    }
    r->drawRect(kCX, 124, kCW, 1, lineCol);

    // content layout & scroll
    const int n = (int)m_rows.size();
    m_itemY.assign(n, 0);
    m_itemH.assign(n, 0);
    s32 total = 0;
    for (int i = 0; i < n; i++) {
        m_itemH[i] = rowHeight(m_rows[i]);
        m_itemY[i] = kPageContentTop + total;
        total += m_itemH[i] + (i + 1 < n ? kCardGap : 0);
    }
    m_contentH = (float)total;
    s32 maxS = total - kPageContentH;
    if (maxS < 0)
        maxS = 0;
    if (m_scrollTarget < 0)
        m_scrollTarget = 0;
    if (m_scrollTarget > maxS)
        m_scrollTarget = (float)maxS;
    if (!m_dragging) {
        const float d = m_scrollTarget - m_scroll;
        if (d > 0.3f || d < -0.3f)
            m_scroll += d * 0.35f;
        else
            m_scroll = m_scrollTarget;
    }
    if (m_scroll < 0)
        m_scroll = 0;
    if (m_scroll > maxS)
        m_scroll = (float)maxS;

    r->enableScissoring(kCX, kPageContentTop, kCW, kPageContentH);
    for (int i = 0; i < n; i++) {
        const Row& row = m_rows[i];
        const s32 y = (s32)(m_itemY[i] - m_scroll);
        const s32 h = m_itemH[i];
        if (y + h < kPageContentTop - 2 || y > kPageContentBottom + 2)
            continue;
        const bool active = (i == m_selected) && !row.disabled && row.id >= 0;
        const bool pressed = m_touchDown && !m_scrolled &&
                             m_downX >= kCX && m_downX < kCX + kCW &&
                             m_downY >= y && m_downY < y + h;
        if (active)
            r->drawRoundedRect(kCX - 1, y - 1, kCW + 2, h + 2, 11, FC(96, 158, 255, 190));
        r->drawRoundedRect(kCX, y, kCW, h, 10,
                           active ? chosenCol : (pressed ? heldCol : cardCol));

        // value pill / right label
        s32 rightW = 0;
        if (!row.value.empty()) {
            std::string v = ceFitText(r, row.value, 12, 108);
            const s32 vw = r->getTextDimensions(v, false, 12).first;
            const s32 pw = vw + 20;
            const s32 px = kCX + kCW - 12 - pw;
            const s32 py = y + (h - 24) / 2;
            r->drawRoundedRect(px, py, pw, 24, 12, row.error ? FC(255, 138, 120, 44) : FC(255, 255, 255, 26));
            r->drawString(v, false, px + 10, r->getVerticalCenterBaseline(py, 24, 12), 12,
                          row.error ? bad : text);
            rightW = pw + 6;
        } else if (row.chevron && !row.disabled) {
            rightW = 14;
            const char* chev = ">";
            const s32 cw = r->getTextDimensions(chev, false, 16).first;
            r->drawString(chev, false, kCX + kCW - 12 - cw, r->getVerticalCenterBaseline(y, h, 16),
                          16, accent);
        }
        const s32 textX = kCX + 12;
        const s32 maxTW = kCW - 24 - rightW;
        if (row.sub.empty()) {
            r->drawString(ceFitText(r, row.title, 15, maxTW), false, textX,
                          r->getVerticalCenterBaseline(y, h, 15), 15, text);
        } else {
            r->drawString(ceFitText(r, row.title, 15, maxTW), false, textX,
                          r->getVerticalCenterBaseline(y + 8, 24, 15), 15, text);
            r->drawString(ceFitText(r, row.sub, 12, maxTW), false, textX,
                          r->getVerticalCenterBaseline(y + 33, 17, 12), 12, row.error ? bad : dim);
        }

        // clip hit rect to content viewport
        s32 y0 = std::max(y, kPageContentTop);
        s32 y1 = std::min(y + h, kPageContentBottom);
        if (y1 - y0 >= 1)
            m_hits.push_back({1, i, kCX, y0, kCW, y1 - y0});
    }
    r->disableScissoring();

    if (n == 0) {
        r->drawRoundedRect(kCX, kPageContentTop, kCW, 62, 10, cardCol);
        r->drawString(L("没有可用项目"), false, kCX + 12,
                      r->getVerticalCenterBaseline(kPageContentTop, 62, 15), 15, dim);
        m_contentH = 0;
    }

    r->drawRect(kCX, 666, kCW, 1, lineCol);
    {
        const std::string left = std::string("[A] ") + L("选择") + "  [B] " + L("返回");
        r->drawString(left, false, kCX, r->getVerticalCenterBaseline(668, 42, 12), 12, dim);
        const std::string right = std::string("↑↓ ") + L("滚动");
        const s32 tw = r->getTextDimensions(right, false, 12).first;
        r->drawString(right, false, kCX + kCW - tw, r->getVerticalCenterBaseline(668, 42, 12),
                      12, dim);
    }
}

// ---------------------------------------------------------------------------
// CE pages
// ---------------------------------------------------------------------------
class CeGui : public TnxListGui {
protected:
    void build() override {
        Engine& e = Engine::get();
        const bool ready = e.ceReady();
        const Engine::ScanMeta sm = ready ? e.scanMeta() : Engine::ScanMeta{};
        const u32 scanN = sm.count;
        const int watchN = ready ? e.watchCount() : 0;
        char line[160];

        // Reopening the overlay (or a fresh overlay process) must keep the
        // helper's first-scan record: restore the scan type and summary.
        if (ready && scanN > 0) {
            for (int i = 0; i < kCeTypeCount; i++) {
                if (kCeTypes[i].typeId == sm.type) {
                    g_ce.typeIdx = i;
                    break;
                }
            }
            if (g_ce.message.empty()) {
                const auto& st = ceType();
                const std::string val = ceShort(sm.firstValue, st.typeId);
                snprintf(line, sizeof(line), L("已记录首次扫描 %s=%s：%u 条"), st.name, val.c_str(), scanN);
                g_ce.message = line;
            }
        }

        setTitle(L("内存工具 CE"));
        setSubtitle(g_ce.message.empty() ? std::string(L("扫描 · 监视 · 锁定")) : g_ce.message);

        const auto& t = ceType();
        addRow(t.name, ready ? L("内存助手已连接 · 点按切换数据类型") : L("内存助手未连接 · 点按切换数据类型"),
               std::string(), 0);

        addRow(L("首次扫描（输入数值）"),
               ready ? std::string(L("按当前数据类型搜索内存")) : std::string(L("内存助手未连接")),
               std::string(), 1, false, !ready);

        snprintf(line, sizeof(line), L("当前候选 %u 条"), scanN);
        addRow(L("再次扫描"), line, std::string(), 2, false, !ready);

        addRow(L("查看扫描结果"), line, std::string(), 3, false, !ready);
        snprintf(line, sizeof(line), L("%d 项"), watchN);
        addRow(L("监视与锁定"), std::string(), line, 4, false, !ready);

        if (g_ce.ptrTarget)
            snprintf(line, sizeof(line), "%016llx", (unsigned long long)g_ce.ptrTarget);
        else
            snprintf(line, sizeof(line), "%s", L("先选择目标"));
        addRow(L("指针扫描"), L("CE 值 → 多级指针链"), line, 5);

        addRow(L("清除当前扫描结果"), L("不会删除监视项"), std::string(), 6, false, !ready);
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        if (id == 0) {
            g_ce.message.clear();
            tsl::changeTo<CeTypeGui>();
            return;
        }
        if (!e.ceReady())
            return;
        if (id == 1) {
            const auto& t = ceType();
            g_ce.keypadTarget = 0;
            g_ce.keypadTitle = std::string(L("首次扫描")) + " · " + t.name;
            g_ce.keypadType = t.typeId;
            g_ce.input.clear();
            g_ce.message.clear();
            g_ce.kpRow = 0;
            g_ce.kpCol = 0;
            tsl::changeTo<KeypadGui>();
        } else if (id == 2) {
            if (e.scanCount() == 0) {
                g_ce.message = L("请先做一次首次扫描");
                tsl::changeTo<CeGui>();
                return;
            }
            g_ce.message.clear();
            tsl::changeTo<CeFilterGui>();
        } else if (id == 3) {
            if (e.scanCount() == 0) {
                g_ce.message = L("还没有扫描结果");
                tsl::changeTo<CeGui>();
                return;
            }
            g_ce.message.clear();
            g_ce.resultsPage = 0;
            tsl::changeTo<CeResultsGui>();
        } else if (id == 4) {
            g_ce.message.clear();
            tsl::changeTo<CeWatchGui>();
        } else if (id == 5) {
            g_ce.message.clear();
            tsl::changeTo<CePtrGui>();
        } else if (id == 6) {
            e.scanClear();
            g_ce.message = L("已清除扫描结果");
            tsl::changeTo<CeGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<ListGui>();
    }
};

class CeTypeGui : public TnxListGui {
protected:
    void build() override {
        setTitle(L("数据类型"));
        setSubtitle(L("首次扫描 / 再次扫描共用"));
        for (int i = 0; i < kCeTypeCount; i++) {
            const auto& t = kCeTypes[i];
            char vb[48];
            snprintf(vb, sizeof(vb), L("%d 位 · %s"), t.width * 8,
                     t.isFloat ? L("浮点") : (t.isSigned ? L("有符号整数") : L("无符号整数")));
            addRow(std::string(i == g_ce.typeIdx ? L("● ") : "  ") + t.name, std::string(), vb, i);
        }
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        if (id >= 0 && id < kCeTypeCount) {
            if (id != g_ce.typeIdx) {
                g_ce.typeIdx = id;
                if (e.ceReady() && e.scanCount() > 0) {
                    e.scanClear();
                    g_ce.message = L("已切换类型并清除旧扫描结果");
                } else {
                    g_ce.message.clear();
                }
            }
        }
        tsl::changeTo<CeGui>();
    }

    void onBack() override { tsl::changeTo<CeGui>(); }
};

class CeFilterGui : public TnxListGui {
protected:
    void build() override {
        Engine& e = Engine::get();
        const u32 n = e.ceReady() ? e.scanCount() : 0;
        char sub[96];
        snprintf(sub, sizeof(sub), L("当前候选 %u 条 · 选择比较条件"), n);
        setTitle(L("再次扫描"));
        setSubtitle(sub);
        for (int i = 0; i < kCeCmpCount; i++) {
            const auto& c = kCeCmps[i];
            addRow(c.name, c.needsValue ? L("输入数值比较") : L("无需输入值，直接筛选"),
                   c.needsValue ? std::string() : std::string(L("直接")), i);
        }
    }

    void onAction(int id) override {
        if (id < 0 || id >= kCeCmpCount)
            return;
        Engine& e = Engine::get();
        if (!e.ceReady())
            return;
        g_ce.compareIdx = id;
        const auto& c = kCeCmps[id];
        const auto& t = ceType();
        g_ce.message.clear();
        if (!c.needsValue) {
            g_ce.pendingKind = 2;
            g_ce.pendingType = t.typeId;
            g_ce.pendingValue = 0;
            g_ce.pendingCmp = c.code;
            g_ce.busyDesc = std::string(L("再次扫描")) + " · " + c.name;
            g_ce.busyFrames = 0;
            tsl::changeTo<CeBusyGui>();
        } else {
            g_ce.keypadTarget = 1;
            g_ce.keypadTitle = std::string(L("再次扫描")) + " · " + c.name;
            g_ce.keypadType = t.typeId;
            g_ce.input.clear();
            g_ce.kpRow = 0;
            g_ce.kpCol = 0;
            tsl::changeTo<KeypadGui>();
        }
    }

    void onBack() override { tsl::changeTo<CeGui>(); }
};
// Lightweight popup chrome that hosts the existing custom-drawn keypad/name
// views inside the same right-aligned TalNX2-style panel. Touch coordinates are
// translated from 1280x720 screen space into the 448x720 layer space before
// being forwarded to the child view.
class TnxChromeElement : public tsl::elm::Element {
public:
    TnxChromeElement(tsl::elm::Element* child, void (*onBack)())
        : m_child(child), m_back(onBack) {
        if (m_child)
            m_child->layout((u16)kPanelX, (u16)kPanelY, (u16)kPanelW, (u16)kPanelH);
    }
    ~TnxChromeElement() override { delete m_child; }

    void layout(u16 parentX, u16 parentY, u16 parentWidth, u16 parentHeight) override {
        this->setBoundaries(parentX, parentY, parentWidth, parentHeight);
        if (m_child)
            m_child->layout((u16)kPanelX, (u16)kPanelY, (u16)kPanelW, (u16)kPanelH);
    }
    tsl::elm::Element* requestFocus(tsl::elm::Element*, tsl::FocusDirection) override { return nullptr; }

    void draw(tsl::gfx::Renderer* r) override {
        using FC = tsl::FullColor;
        const FC panelCol(15, 18, 27, 226);
        const FC edgeCol(255, 255, 255, 60);
        const FC lineCol(255, 255, 255, 30);
        const FC text(255, 255, 255, 255);
        r->clearScreen();
        r->drawRoundedRect(kPanelX, kBarY, kPanelW, kBarH, 16, edgeCol);
        r->drawGradientRect(kPanelX + 1, kBarY + 1, kPanelW - 2, kBarH - 2, 15,
                            FC(30, 72, 140, 248), FC(18, 42, 86, 248));
        r->drawString("NX2-Cheat", false, kCX, r->getVerticalCenterBaseline(kBarY, kBarH, 20), 20, text);
        const s32 closeX = kPanelX + kPanelW - 12 - 54;
        const s32 closeY = kBarY + (kBarH - 26) / 2;
        r->drawRoundedRect(closeX, closeY, 54, 26, 13, FC(255, 255, 255, 42));
        {
            std::string cl = std::string("B  ") + L("返回");
            const s32 tw = r->getTextDimensions(cl, false, 12).first;
            r->drawString(cl, false, closeX + (54 - tw) / 2,
                          r->getVerticalCenterBaseline(closeY, 26, 12), 12, text);
        }
        r->drawRoundedRect(kPanelX, kPanelY, kPanelW, kPanelH, 18, edgeCol);
        r->drawRoundedRect(kPanelX + 1, kPanelY + 1, kPanelW - 2, kPanelH - 2, 17, panelCol);
        r->drawRect(kCX, 124, kCW, 1, lineCol);
        if (m_child) {
            m_child->layout((u16)kPanelX, (u16)kPanelY, (u16)kPanelW, (u16)kPanelH);
            m_child->draw(r);
        }
    }

    bool onTouch(tsl::elm::TouchEvent ev, s32 cx, s32 cy, s32 px, s32 py,
                 s32 ix, s32 iy) override {
        const s32 edge = (s32)ult::layerEdge;
        const s32 lx = cx - edge, ly = cy;
        const s32 lpx = px - edge, lpy = py;
        const s32 lix = ix - edge, liy = iy;
        const s32 closeX = kPanelX + kPanelW - 12 - 54;
        const s32 closeY = kBarY + (kBarH - 26) / 2;
        if (ev == tsl::elm::TouchEvent::Release &&
            lix >= closeX && lix < closeX + 54 && liy >= closeY && liy < closeY + 26) {
            if (m_back)
                m_back();
            return true;
        }
        if (m_child && lx >= 0 && lx < 448)
            return m_child->onTouch(ev, lx, ly, lpx, lpy, lix, liy);
        return true;
    }

private:
    tsl::elm::Element* m_child = nullptr;
    void (*m_back)() = nullptr;
};

class KeypadGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override {
        return new TnxChromeElement(new KeypadView(), [] { ceKeypadCancel(); });
    }

    bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                     HidAnalogStickState analogStickL = {}, HidAnalogStickState analogStickR = {}) override {
        (void)keysHeld; (void)touchPos; (void)analogStickL; (void)analogStickR;
        if (keysDown & HidNpadButton_B) {
            ceKeypadCancel();
            return true;
        }
        if (keysDown & HidNpadButton_X) {
            ceKeypadActivate(KP_DEL);
            return true;
        }
        if (keysDown & HidNpadButton_Y) {
            ceKeypadActivate(KP_CLR);
            return true;
        }
        if (keysDown & HidNpadButton_A) {
            kpClampCursor();
            ceKeypadActivate(kpIdAt(g_ce.kpRow, g_ce.kpCol));
            return true;
        }
        if (keysDown & HidNpadButton_Left)
            kpMove(-1, 0);
        else if (keysDown & HidNpadButton_Right)
            kpMove(1, 0);
        else if (keysDown & HidNpadButton_Up)
            kpMove(0, -1);
        else if (keysDown & HidNpadButton_Down)
            kpMove(0, 1);
        return true;
    }
};
// ---------------------------------------------------------------------------
// v1.3.0: name editor (A-Z 0-9 _ - .) used when a CE watch / pointer chain is
// added to the cheat list, or when a custom cheat is renamed.
// ---------------------------------------------------------------------------
// v1.4.0: QWERTY character rows + a 4-button control row.
static const char* const kNameRowDefs[] = {
    "QWERTYUIOP",
    "ASDFGHJKL",
    "ZXCVBNM_-.",
    "0123456789",
};
constexpr int kNameRows = 4;     // character rows, row kNameRows = control row
constexpr int kNameMaxCols = 10; // widest character row
constexpr int kNameMaxLen = 40;

static int ceNameRowLen(int row) {
    if (row < 0 || row >= kNameRows)
        return row == kNameRows ? 4 : 0;
    return (int)strlen(kNameRowDefs[row]);
}

static char ceNameCharAt(int row, int col) {
    if (row < 0 || row >= kNameRows)
        return 0;
    const int len = ceNameRowLen(row);
    if (col < 0 || col >= len)
        return 0;
    return kNameRowDefs[row][col];
}

static void ceNameClampCursor() {
    if (g_ce.nameRow < 0)
        g_ce.nameRow = 0;
    if (g_ce.nameRow > kNameRows)
        g_ce.nameRow = kNameRows;
    const int maxCol = ceNameRowLen(g_ce.nameRow) - 1;
    if (g_ce.nameCol < 0)
        g_ce.nameCol = 0;
    if (g_ce.nameCol > maxCol)
        g_ce.nameCol = maxCol;
}

static void ceNameMove(int dx, int dy) {
    if (dx != 0) {
        const int maxCol = ceNameRowLen(g_ce.nameRow) - 1;
        int c = g_ce.nameCol + dx;
        if (c < 0)
            c = 0;
        if (c > maxCol)
            c = maxCol;
        g_ce.nameCol = c;
    }
    if (dy != 0) {
        int r = g_ce.nameRow + dy;
        if (r < 0)
            r = 0;
        if (r > kNameRows)
            r = kNameRows;
        g_ce.nameRow = r;
    }
    ceNameClampCursor();
}
static void ceNameActivate(int row, int col);

// v1.4.0: QWERTY character keyboard, centred in the content area with its own
// header (the OverlayFrame title/subtitle are left empty on this page).
class NameView : public tsl::elm::Element {
public:
    void layout(u16 parentX, u16 parentY, u16 parentWidth, u16 parentHeight) override {
        this->setBoundaries(parentX, parentY, parentWidth, parentHeight);
    }

    tsl::elm::Element* requestFocus(tsl::elm::Element*, tsl::FocusDirection) override { return nullptr; }

    static constexpr s32 kGapX = 4;
    static constexpr s32 kGapY = 6;
    static constexpr s32 kCellH = 42;
    static constexpr s32 kCtrlH = 44;
    static constexpr s32 kCtrlGap = 6;
    static constexpr s32 kBoxH = 50;
    static constexpr s32 kHeadH = 54; // title 30 + subtitle 24
    static constexpr s32 kTitleFont = 24;
    static constexpr s32 kSubFont = 16;

    struct Geom {
        s32 ox = 0, oy = 0, ow = 0, oh = 0;
        s32 titleBase = 0, subBase = 0;
        s32 boxY = 0, boxH = 0;
        s32 cellW = 0, cellH = 0;
        s32 gridX = 0, gridY = 0, gridW = 0, gridH = 0;
        s32 ctrlY = 0, ctrlH = 0, ctrlW = 0;
        s32 msgBase = 0, hintBase1 = 0, hintBase2 = 0;
        bool hasMsg = false;
    };

    static Geom geom(tsl::gfx::Renderer* r, s32 ox, s32 oy, s32 ow, s32 oh) {
        Geom g;
        g.ox = ox;
        g.oy = oy;
        g.ow = ow;
        g.oh = oh;
        g.cellW = (ow - (kNameMaxCols - 1) * kGapX) / kNameMaxCols;
        g.cellH = kCellH;
        g.gridW = kNameMaxCols * g.cellW + (kNameMaxCols - 1) * kGapX;
        g.gridH = kNameRows * g.cellH + (kNameRows - 1) * kGapY;
        g.ctrlW = (ow - 3 * kCtrlGap) / 4;
        g.ctrlH = kCtrlH;
        g.boxH = kBoxH;
        g.hasMsg = !g_ce.message.empty();
        const s32 msgH = g.hasMsg ? 24 : 0;
        const s32 hintH = 22 + 22;
        const s32 total = kHeadH + 10 + g.boxH + 12 + g.gridH + 10 + g.ctrlH + 14 + msgH + hintH;
        s32 top = oy + (oh - total) / 2;
        if (top < oy + 2)
            top = oy + 2;
        g.boxY = top + kHeadH + 10;
        g.gridY = g.boxY + g.boxH + 12;
        g.gridX = ox + (ow - g.gridW) / 2;
        g.ctrlY = g.gridY + g.gridH + 10;
        s32 y = g.ctrlY + g.ctrlH + 14;
        if (r) {
            g.titleBase = r->getVerticalCenterBaseline(top, 30, kTitleFont);
            g.subBase = r->getVerticalCenterBaseline(top + 30, 24, kSubFont);
            g.msgBase = r->getVerticalCenterBaseline(y, 22, 18);
        }
        if (g.hasMsg)
            y += 24;
        if (r) {
            g.hintBase1 = r->getVerticalCenterBaseline(y, 22, 17);
            g.hintBase2 = r->getVerticalCenterBaseline(y + 22, 22, 17);
        }
        return g;
    }

    static void cellRect(const Geom& g, int row, int col, s32& x, s32& y, s32& w, s32& h) {
        if (row < kNameRows) {
            x = g.gridX + col * (g.cellW + kGapX);
            y = g.gridY + row * (g.cellH + kGapY);
            w = g.cellW;
            h = g.cellH;
        } else {
            x = g.ox + col * (g.ctrlW + kCtrlGap);
            y = g.ctrlY;
            w = g.ctrlW;
            h = g.ctrlH;
        }
    }

    static void drawCentered(tsl::gfx::Renderer* r, const std::string& text, s32 ox, s32 ow, s32 base,
                             u32 font, const tsl::Color& col) {
        if (text.empty())
            return;
        const s32 tw = r->getTextDimensions(text, false, font).first;
        r->drawString(text, false, ox + (ow - tw) / 2, base, font, col);
    }

    void draw(tsl::gfx::Renderer* r) override {
        const s32 x = this->getX();
        const s32 y = this->getY();
        const s32 w = this->getWidth();
        const s32 h = this->getHeight();
        const Geom g = geom(r, x, y, w, h);
        const auto textCol = tsl::Color(0xF, 0xF, 0xF, 0xF);

        // centred header
        drawCentered(r, L("输入名称"), x, w, g.titleBase, kTitleFont, textCol);
        drawCentered(r, L("A 确定 · 最多 40 个字符"), x, w, g.subBase, kSubFont,
                     tsl::Color(0xB, 0xC, 0xF, 0xF));

        // input box
        r->drawRoundedRect(x, g.boxY, w, g.boxH, 8, tsl::Color(0x0, 0x0, 0x0, 0xF));
        const std::string shown = g_ce.nameText.empty() ? "_" : g_ce.nameText + "_";
        const s32 tw = r->getTextDimensions(shown, false, 24).first;
        r->drawString(shown, false, x + w - tw - 14, r->getVerticalCenterBaseline(g.boxY, g.boxH, 24),
                      24, textCol);

        for (int row = 0; row <= kNameRows; row++) {
            const int cols = ceNameRowLen(row);
            for (int col = 0; col < cols; col++) {
                s32 bx, by, bw, bh;
                cellRect(g, row, col, bx, by, bw, bh);
                const bool sel = (g_ce.nameRow == row && g_ce.nameCol == col);
                tsl::Color bg = tsl::Color(0x2, 0x2, 0x3, 0xD);
                const char* label = "";
                char cbuf[2] = {0, 0};
                if (row < kNameRows) {
                    const char c = ceNameCharAt(row, col);
                    if (!c)
                        continue;
                    cbuf[0] = c;
                    label = cbuf;
                } else if (col == 0) {
                    label = L("退格");
                } else if (col == 1) {
                    label = L("清空");
                } else if (col == 2) {
                    label = L("取消");
                } else {
                    label = L("确定");
                }
                if (row >= kNameRows && col == 3)
                    bg = sel ? tsl::Color(0x1, 0x8, 0x3, 0xF) : tsl::Color(0x1, 0x5, 0x2, 0xE);
                else if (row >= kNameRows && col == 2)
                    bg = sel ? tsl::Color(0x9, 0x2, 0x2, 0xF) : tsl::Color(0x5, 0x1, 0x1, 0xE);
                else if (sel)
                    bg = tsl::Color(0x2, 0x6, 0xC, 0xF);
                r->drawRoundedRect(bx, by, bw, bh, 7, bg);
                const u32 font = row < kNameRows ? 20 : 20;
                const s32 lw = r->getTextDimensions(label, false, font).first;
                r->drawString(label, false, bx + (bw - lw) / 2,
                              r->getVerticalCenterBaseline(by, bh, font), font, textCol);
            }
        }

        if (g.hasMsg)
            drawCentered(r, ceFitText(r, g_ce.message, 18, w), x, w, g.msgBase, 18,
                         tsl::Color(0xF, 0x6, 0x4, 0xF));
        drawCentered(r, L("方向键 / A 选择    X 退格    Y 清空"), x, w, g.hintBase1, 17,
                     tsl::Color(0xB, 0xB, 0xB, 0xF));
        drawCentered(r, L("B 返回上一层（不会删除字符）"), x, w, g.hintBase2, 17,
                     tsl::Color(0xB, 0xB, 0xB, 0xF));
    }

    bool onTouch(tsl::elm::TouchEvent ev, s32 cx, s32 cy, s32 px, s32 py, s32 ix, s32 iy) override {
        (void)cx;
        (void)cy;
        if (ev != tsl::elm::TouchEvent::Release)
            return true;
        const s32 dx = ix - px, dy = iy - py;
        if (dx * dx + dy * dy > 40 * 40)
            return true; // dragged: scrolling, not a tap
        const Geom g = geom(nullptr, this->getX(), this->getY(), this->getWidth(), this->getHeight());
        for (int row = 0; row <= kNameRows; row++) {
            const int cols = ceNameRowLen(row);
            for (int col = 0; col < cols; col++) {
                if (row < kNameRows && !ceNameCharAt(row, col))
                    continue;
                s32 bx, by, bw, bh;
                cellRect(g, row, col, bx, by, bw, bh);
                if (ix >= bx && ix < bx + bw && iy >= by && iy < by + bh) {
                    g_ce.nameRow = row;
                    g_ce.nameCol = col;
                    ceNameActivate(row, col);
                    return true;
                }
            }
        }
        return true;
    }
};

class NameEditorGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override {
        return new TnxChromeElement(new NameView(), [] { ceNameCancel(); });
    }
    bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                     HidAnalogStickState analogStickL = {}, HidAnalogStickState analogStickR = {}) override {
        (void)keysHeld;
        (void)touchPos;
        (void)analogStickL;
        (void)analogStickR;
        if (keysDown & HidNpadButton_B) {
            ceNameCancel();
            return true;
        }
        if (keysDown & HidNpadButton_X) {
            if (!g_ce.nameText.empty())
                g_ce.nameText.pop_back();
            g_ce.message.clear();
            return true;
        }
        if (keysDown & HidNpadButton_Y) {
            g_ce.nameText.clear();
            g_ce.message.clear();
            return true;
        }
        if (keysDown & HidNpadButton_A) {
            ceNameClampCursor();
            ceNameActivate(g_ce.nameRow, g_ce.nameCol);
            return true;
        }
        if (keysDown & HidNpadButton_Left)
            ceNameMove(-1, 0);
        else if (keysDown & HidNpadButton_Right)
            ceNameMove(1, 0);
        else if (keysDown & HidNpadButton_Up)
            ceNameMove(0, -1);
        else if (keysDown & HidNpadButton_Down)
            ceNameMove(0, 1);
        return true;
    }
};

class CeBusyGui : public TnxListGui {
protected:
    void build() override {
        setTitle(L("CE 内存工具"));
        setSubtitle(L("正在搜索…"));
        addRow(g_ce.busyDesc.empty() ? L("扫描中") : g_ce.busyDesc, L("正在搜索内存，请稍候…"),
               std::string(), -1, false, true);
        addRow(L("搜索完成后自动显示结果"), std::string(), std::string(), -1, false, true);
    }
    void onAction(int) override {}
    void onBack() override {}

public:
    void update() override {
        if (g_ce.busyFrames < 1) {
            g_ce.busyFrames++;
            return; // let the L("正在搜索") page reach the screen first
        }
        Engine& e = Engine::get();
        char msg[160];
        if (g_ce.pendingKind == 1) {
            const u32 n = e.scanFirst(g_ce.pendingType, g_ce.pendingValue);
            const std::string val = ceShort(g_ce.pendingValue, g_ce.pendingType);
            if (e.scanTimedOut) {
                snprintf(msg, sizeof(msg), L("扫描超时：内存助手在 %u 秒内没有返回，请重试"), 180u);
                logLine("ce: scan first TIMEOUT type=%d value=%s", g_ce.pendingType, val.c_str());
            } else if (n == 0) {
                if (e.coreBuild >= 17) {
                    snprintf(msg, sizeof(msg),
                             L("没有找到匹配值（扫描 %llu MB / %u 个区域，用时 %.1f 秒）"),
                             (unsigned long long)(e.scanBytes >> 20), e.scanRegions,
                             (double)e.scanMs / 1000.0);
                } else {
                    snprintf(msg, sizeof(msg), L("没有找到匹配值"));
                }
                logLine("ce: scan first type=%d value=%s -> 0 (ms=%llu bytes=%llu regions=%u "
                        "trunc=%d qerr=%d)",
                        g_ce.pendingType, val.c_str(), (unsigned long long)e.scanMs,
                        (unsigned long long)e.scanBytes, e.scanRegions, e.scanTrunc ? 1 : 0,
                        e.scanQueryErr ? 1 : 0);
            } else {
                if (e.scanTrunc) {
                    snprintf(msg, sizeof(msg),
                             L("首次扫描 %s=%s：%u 条（已达上限，结果被截断）"),
                             ceTypeName(g_ce.pendingType).c_str(), val.c_str(), n);
                } else {
                    snprintf(msg, sizeof(msg), L("首次扫描 %s=%s：%u 条"),
                             ceTypeName(g_ce.pendingType).c_str(), val.c_str(), n);
                }
                logLine("ce: scan first type=%d value=%s -> %u (ms=%llu bytes=%llu regions=%u "
                        "trunc=%d qerr=%d)",
                        g_ce.pendingType, val.c_str(), n, (unsigned long long)e.scanMs,
                        (unsigned long long)e.scanBytes, e.scanRegions, e.scanTrunc ? 1 : 0,
                        e.scanQueryErr ? 1 : 0);
            }
            g_ce.message = msg;
        } else {
            const u32 n = e.scanNext(g_ce.pendingType, g_ce.pendingValue, g_ce.pendingCmp);
            if (e.scanTimedOut) {
                snprintf(msg, sizeof(msg), L("再次扫描超时：内存助手在 %u 秒内没有返回，请重试"), 180u);
                logLine("ce: scan next TIMEOUT cmp=%d type=%d", g_ce.pendingCmp, g_ce.pendingType);
            } else {
                snprintf(msg, sizeof(msg), L("再次扫描后剩余 %u 条"), n);
                logLine("ce: scan next cmp=%d type=%d -> %u", g_ce.pendingCmp, g_ce.pendingType, n);
            }
            g_ce.message = msg;
        }
        g_ce.pendingKind = 0;
        g_ce.busyFrames = 0;
        g_ce.resultsPage = 0;
        tsl::changeTo<CeResultsGui>();
    }

    bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                     HidAnalogStickState analogStickL = {}, HidAnalogStickState analogStickR = {}) override {
        (void)keysDown; (void)keysHeld; (void)touchPos; (void)analogStickL; (void)analogStickR;
        return true;
    }
};

class CeResultsGui : public TnxListGui {
    static constexpr u32 kPerPage = 6;
    u32 m_pages = 1;

protected:
    void build() override {
        Engine& e = Engine::get();
        const u32 total = e.ceReady() ? e.scanCount() : 0;
        m_pages = total == 0 ? 1 : (total + kPerPage - 1) / kPerPage;
        if (g_ce.resultsPage >= (int)m_pages)
            g_ce.resultsPage = (int)m_pages - 1;
        if (g_ce.resultsPage < 0)
            g_ce.resultsPage = 0;

        char sub[160];
        const auto& t = ceType();
        if (!g_ce.message.empty())
            snprintf(sub, sizeof(sub), "%s · %s", t.name, g_ce.message.c_str());
        else
            snprintf(sub, sizeof(sub), L("%s · 共 %u 条 · 第 %d/%u 页"), t.name, total,
                     g_ce.resultsPage + 1, m_pages);
        setTitle(L("扫描结果"));
        setSubtitle(sub);

        if (total == 0)
            addRow(L("没有匹配结果"), L("返回重新扫描"), std::string(), -1, false, true);
        const u32 first = (u32)g_ce.resultsPage * kPerPage;
        for (u32 k = 0; k < kPerPage && first + k < total; k++) {
            const u32 idx = first + k;
            u64 addr = 0, cur = 0;
            if (!e.scanGet(idx, addr, cur))
                continue;
            char title[96], subline[64];
            snprintf(title, sizeof(title), L("#%u  值 %s"), idx, ceShort(cur, t.typeId).c_str());
            snprintf(subline, sizeof(subline), "%016llx", (unsigned long long)addr);
            addRow(title, subline, std::string(), 1000 + (int)idx);
        }
        if (g_ce.resultsPage > 0)
            addRow(L("‹ 上一页"), std::string(), std::string(), 10);
        if (g_ce.resultsPage + 1 < (int)m_pages) {
            char line[64];
            snprintf(line, sizeof(line), L("第 %d / %u 页"), g_ce.resultsPage + 2, m_pages);
            addRow(L("下一页 ›"), line, std::string(), 11);
        }
    }

    void onAction(int id) override {
        if (id >= 1000) {
            g_ce.detailResult = id - 1000;
            g_ce.message.clear();
            tsl::changeTo<CeResultDetailGui>();
        } else if (id == 10) {
            g_ce.resultsPage--;
            tsl::changeTo<CeResultsGui>();
        } else if (id == 11) {
            g_ce.resultsPage++;
            tsl::changeTo<CeResultsGui>();
        }
    }

    void onBack() override { tsl::changeTo<CeGui>(); }
};
// v1.2.0: watch de-duplication (same address = one watch entry)
// ---------------------------------------------------------------------------
static int ceWatchSlotForAddr(u64 addr, int typeId, bool ptr) {
    if (!addr)
        return -1;
    Engine& e = Engine::get();
    if (!e.ceReady())
        return -1;
    for (int i = 0; i < 32; i++) {
        Engine::WatchInfo w;
        if (!e.watchGet(i, w) || !w.used)
            continue;
        if (w.ptr != ptr || w.type != typeId || w.addr != addr)
            continue;
        return i;
    }
    return -1;
}

static int ceDupWatchCount() {
    Engine& e = Engine::get();
    if (!e.ceReady())
        return 0;
    u64 seenAddr[32];
    int seenType[32], seenPtr[32], seenN = 0, dups = 0;
    for (int i = 0; i < 32; i++) {
        Engine::WatchInfo w;
        if (!e.watchGet(i, w) || !w.used || !w.addr)
            continue;
        bool dup = false;
        for (int k = 0; k < seenN; k++) {
            if (seenAddr[k] == w.addr && seenType[k] == w.type && seenPtr[k] == (w.ptr ? 1 : 0)) {
                dup = true;
                break;
            }
        }
        if (dup)
            dups++;
        else {
            seenAddr[seenN] = w.addr;
            seenType[seenN] = w.type;
            seenPtr[seenN] = w.ptr ? 1 : 0;
            seenN++;
        }
    }
    return dups;
}

// Keeps the first entry of every address/type pair, drops the later copies.
static int ceDedupeWatches() {
    Engine& e = Engine::get();
    if (!e.ceReady())
        return 0;
    u64 seenAddr[32];
    int seenType[32], seenPtr[32], seenN = 0, removed = 0;
    for (int i = 0; i < 32; i++) {
        Engine::WatchInfo w;
        if (!e.watchGet(i, w) || !w.used || !w.addr)
            continue;
        bool dup = false;
        for (int k = 0; k < seenN; k++) {
            if (seenAddr[k] == w.addr && seenType[k] == w.type && seenPtr[k] == (w.ptr ? 1 : 0)) {
                dup = true;
                break;
            }
        }
        if (dup) {
            if (e.watchDel(i))
                removed++;
        } else {
            seenAddr[seenN] = w.addr;
            seenType[seenN] = w.type;
            seenPtr[seenN] = w.ptr ? 1 : 0;
            seenN++;
        }
    }
    if (removed > 0)
        e.saveWatches();
    logLine("ce: watch dedupe removed=%d kept=%d", removed, seenN);
    return removed;
}

// ---------------------------------------------------------------------------
// v1.4.0: SFCE slot files for CE-authored cheats.
// Follows the old Fusion Cheat rules (docs/SFCE_FORMAT.md §6): a CE entry is a
// normal "[name]" group inside ce-slot1.sfce. A new name is appended to the end
// of the file (existing groups stay untouched), an existing name replaces only
// that group, and the file is capped at 8192 bytes. Nothing is written half-way.
// Paths: sdmc:/switch/sfcheat/cheats/<content>/ce-slot1..4.sfce (read-only
// compat: /switch/seedswap/cheats/<content>/ce-slot1..4.sfce).
// ---------------------------------------------------------------------------
constexpr size_t kSfSlotMaxBytes = 8192;

struct SfRow {
    std::vector<std::string> f; // up to 17 fields, f[0] == "W"
    int on = 1, ptr = 0, type = 0, lock = 0, noffs = 0;
    u64 value = 0, anchorOff = 0, anchorAbs = 0, addr = 0;
    u32 offs[5] = {0, 0, 0, 0, 0};
    std::string label;

    std::string line() const {
        std::string s;
        for (size_t i = 0; i < f.size(); i++) {
            if (i)
                s.push_back('|');
            s += f[i];
        }
        return s;
    }

    static bool parse(const std::string& s, SfRow& r) {
        r.f.clear();
        size_t p = 0;
        while (p <= s.size() && r.f.size() < 17) {
            const size_t q = s.find('|', p);
            if (q == std::string::npos) {
                r.f.push_back(s.substr(p));
                break;
            }
            r.f.push_back(s.substr(p, q - p));
            p = q + 1;
        }
        if (r.f.size() < 9 || r.f[0] != "W")
            return false;
        while (r.f.size() < 17)
            r.f.emplace_back();
        r.on = (!r.f[1].empty() && r.f[1][0] == '1') ? 1 : 0;
        r.ptr = (!r.f[2].empty() && r.f[2][0] == '1') ? 1 : 0;
        r.type = atoi(r.f[3].c_str());
        if (r.type < 0 || r.type >= kCeTypeCount)
            r.type = 0;
        r.value = strtoull(r.f[4].c_str(), nullptr, 10);
        r.anchorOff = strtoull(r.f[6].c_str(), nullptr, 16);
        r.anchorAbs = strtoull(r.f[7].c_str(), nullptr, 16);
        r.noffs = atoi(r.f[8].c_str());
        if (r.noffs < 0 || r.noffs > 5)
            r.noffs = 0;
        for (int k = 0; k < 5; k++)
            r.offs[k] = (u32)strtoul(r.f[9 + k].c_str(), nullptr, 16);
        r.addr = strtoull(r.f[14].c_str(), nullptr, 16);
        r.lock = (!r.f[16].empty() && r.f[16][0] == '1') ? 1 : 0;
        r.label = r.f[15];
        return true;
    }
};

struct SfGroup {
    std::string name;
    std::vector<SfRow> rows;
    bool anyOn() const {
        for (const auto& r : rows) {
            if (r.on)
                return true;
        }
        return false;
    }
};

struct SfBlock {
    bool group = false;
    std::string raw; // non-group line(s), newline kept
    SfGroup g;
};

struct SfSlot {
    std::string path;
    std::vector<SfBlock> blocks;

    int find(const std::string& name) const {
        for (size_t i = 0; i < blocks.size(); i++) {
            if (blocks[i].group && blocks[i].g.name == name)
                return (int)i;
        }
        return -1;
    }

    int groupCount() const {
        int n = 0;
        for (const auto& b : blocks) {
            if (b.group && !b.g.rows.empty())
                n++;
        }
        return n;
    }

    void append(const SfGroup& g) {
        SfBlock b;
        b.group = true;
        b.g = g;
        blocks.push_back(b);
    }

    std::string serialize() const {
        std::string out;
        for (const auto& b : blocks) {
            if (!b.group) {
                out += b.raw;
                continue;
            }
            out += "[";
            out += b.g.name;
            out += "]\n";
            for (const auto& r : b.g.rows) {
                out += r.line();
                out += "\n";
            }
        }
        if (out.compare(0, 5, "SFCE1") != 0)
            out = "SFCE1\n" + out;
        return out;
    }
};

static std::string sfDec(u64 v) {
    char b[24];
    snprintf(b, sizeof(b), "%llu", (unsigned long long)v);
    return b;
}

static std::string sfHex(u64 v) {
    char b[24];
    snprintf(b, sizeof(b), "%llx", (unsigned long long)v);
    return b;
}

static bool sfReadTextFile(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    char buf[1024];
    size_t got = 0;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
        out.append(buf, got);
    fclose(f);
    return true;
}

// Writes through "<path>.tmp" so a failed write never truncates the slot file.
static bool sfWriteTextFile(const std::string& path, const std::string& body) {
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f)
        return false;
    if (!body.empty() && fwrite(body.data(), 1, body.size(), f) != body.size()) {
        fclose(f);
        remove(tmp.c_str());
        return false;
    }
    fclose(f);
    remove(path.c_str());
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        remove(tmp.c_str());
        return false;
    }
    return true;
}

static bool sfFileExists(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    fclose(f);
    return true;
}

static std::string sfCheatDir(u64 ctid, bool legacy) {
    char buf[160];
    if (legacy)
        snprintf(buf, sizeof(buf), "sdmc:/switch/seedswap/cheats/%016llx",
                 (unsigned long long)ctid);
    else
        snprintf(buf, sizeof(buf), "sdmc:/switch/sfcheat/cheats/%016llx",
                 (unsigned long long)ctid);
    return buf;
}

static std::string sfSlotPath(u64 ctid, int slot, bool legacy = false) {
    char buf[192];
    snprintf(buf, sizeof(buf), "%s/ce-slot%d.sfce", sfCheatDir(ctid, legacy).c_str(), slot);
    return buf;
}

static void sfSlotParse(const std::string& body, SfSlot& out) {
    out.blocks.clear();
    size_t i = 0;
    const size_t n = body.size();
    while (i < n) {
        size_t e = body.find('\n', i);
        if (e == std::string::npos)
            e = n;
        std::string line = body.substr(i, e - i);
        i = e < n ? e + 1 : n;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        // trim for classification, keep the raw line for non-group blocks
        size_t b = 0;
        while (b < line.size() && (line[b] == ' ' || line[b] == '\t'))
            b++;
        size_t e2 = line.size();
        while (e2 > b && (line[e2 - 1] == ' ' || line[e2 - 1] == '\t'))
            e2--;
        const std::string t = line.substr(b, e2 - b);
        if (t.size() >= 3 && t[0] == '[') {
            const size_t c = t.find(']');
            if (c != std::string::npos && c > 1) {
                SfBlock blk;
                blk.group = true;
                blk.g.name = t.substr(1, c - 1);
                out.blocks.push_back(blk);
                continue;
            }
        }
        if (t.size() >= 2 && t[0] == 'W' && t[1] == '|' && !out.blocks.empty() &&
            out.blocks.back().group) {
            SfRow r;
            if (SfRow::parse(t, r)) {
                out.blocks.back().g.rows.push_back(r);
                continue;
            }
        }
        SfBlock raw;
        raw.group = false;
        raw.raw = line + "\n";
        out.blocks.push_back(raw);
    }
}

static bool sfSlotLoad(const std::string& path, SfSlot& out) {
    out.path = path;
    out.blocks.clear();
    std::string body;
    if (!sfReadTextFile(path, body) || body.empty())
        return false;
    sfSlotParse(body, out);
    return true;
}

// All slot files of this content game, new dir first then the legacy dir.
static void sfLoadAllSlots(u64 ctid, std::vector<SfSlot>& out) {
    out.clear();
    for (int pass = 0; pass < 2; pass++) {
        for (int s = 1; s <= 4; s++) {
            SfSlot slot;
            if (sfSlotLoad(sfSlotPath(ctid, s, pass == 1), slot))
                out.push_back(slot);
        }
    }
}

static bool sfFindInSlots(const std::vector<SfSlot>& slots, const std::string& name, size_t& si,
                          int& bi) {
    for (si = 0; si < slots.size(); si++) {
        bi = slots[si].find(name);
        if (bi >= 0)
            return true;
    }
    return false;
}

static void sfMigrateLegacyCheatsImpl(u64 ctid);

static void sfSlot1InitHeader(SfSlot& out, const std::string& path, u64 ctid) {
    out.path = path;
    out.blocks.clear();
    SfBlock h;
    h.group = false;
    char buf[96];
    snprintf(buf, sizeof(buf), "SFCE1\n# NX2-Cheat CE slot 1 (title %016llx)\n",
             (unsigned long long)ctid);
    h.raw = buf;
    out.blocks.push_back(h);
}

static bool sfSlot1ForUpdate(u64 ctid, SfSlot& out) {
    const std::string pNew = sfSlotPath(ctid, 1, false);
    if (sfFileExists(pNew)) {
        // an existing new-dir slot 1 is authoritative, even when it is empty:
        // never fall back to the legacy file and resurrect deleted groups.
        if (!sfSlotLoad(pNew, out) || out.blocks.empty())
            sfSlot1InitHeader(out, pNew, ctid);
        return true;
    }
    SfSlot old;
    if (sfSlotLoad(sfSlotPath(ctid, 1, true), old) && old.groupCount() > 0) {
        out = old;
        out.path = pNew;
        return true;
    }
    sfSlot1InitHeader(out, pNew, ctid);
    return true;
}

static void sfMigrateLegacyCheats(u64 contentTid) { sfMigrateLegacyCheatsImpl(contentTid); }

// mkdir -p for "sdmc:/a/b/c" style paths.
static void ceMkdirP(const std::string& path) {
    std::string cur;
    size_t i = 0;
    if (path.compare(0, 5, "sdmc:") == 0) {
        cur = "sdmc:";
        i = 5;
    }
    while (i < path.size()) {
        if (path[i] == '/') {
            i++;
            continue;
        }
        size_t j = i;
        while (j < path.size() && path[j] != '/')
            j++;
        cur += "/" + path.substr(i, j - i);
        mkdir(cur.c_str(), 0777);
        i = j;
    }
}

// One parser rule: a name must survive "|", "[", "]" and newlines untouched.
static std::string ceSanitizeName(const std::string& raw) {
    std::string n;
    for (char c : raw) {
        if (c == '|' || c == '[' || c == ']' || c == '\n' || c == '\r' || c == ';' || c == '#' ||
            c == '/' || c == '\\' || c == ':' || c == '"')
            n.push_back('_');
        else
            n.push_back(c);
    }
    if (n.empty())
        n = "CHEAT";
    while (n.size() > 40) {
        while (!n.empty() && (n.back() & 0xC0) == 0x80)
            n.pop_back();
        if (!n.empty())
            n.pop_back();
    }
    return n;
}

// Copies missing legacy cheats (ce-slot*.sfce / *.txt from the old seedswap
// directory) into the sfcheat cheat directory and folds the v1.3.0
// ce-custom.sfce into ce-slot1.sfce (same-name groups replace in place, new
// groups append), then removes ce-custom.sfce. Runs once per content TID.
static void sfMigrateLegacyCheatsImpl(u64 ctid) {
    if (!ctid)
        return;
    char b[192];
    const std::string newDir = sfCheatDir(ctid, false);
    const std::string oldDir = sfCheatDir(ctid, true);
    snprintf(b, sizeof(b), "sdmc:/switch/sfcheat/state/mig-%016llx", (unsigned long long)ctid);
    const std::string marker = b;
    const std::string customPath = newDir + "/ce-custom.sfce";
    if (sfFileExists(marker) && !sfFileExists(customPath))
        return;

    bool changed = false;
    // 1) old seedswap cheat files that do not exist in the new directory yet
    DIR* d = opendir(oldDir.c_str());
    if (d) {
        std::vector<std::string> files;
        while (struct dirent* ent = readdir(d)) {
            const char* n = ent->d_name;
            if (n[0] == '.')
                continue;
            const size_t len = strlen(n);
            const bool isSfce = len > 5 && strcmp(n + len - 5, ".sfce") == 0;
            const bool isTxt = len > 4 && strcmp(n + len - 4, ".txt") == 0;
            if (isSfce || isTxt)
                files.emplace_back(n);
        }
        closedir(d);
        std::sort(files.begin(), files.end());
        for (const auto& n : files) {
            const std::string np = newDir + "/" + n;
            if (sfFileExists(np))
                continue;
            std::string body;
            if (!sfReadTextFile(oldDir + "/" + n, body) || body.empty())
                continue;
            ceMkdirP(newDir);
            if (sfWriteTextFile(np, body)) {
                changed = true;
                logLine("migrate: copied legacy %s into sfcheat dir", n.c_str());
            }
        }
    }
    // 2) v1.3.0 ce-custom.sfce -> ce-slot1.sfce
    std::string cbody;
    if (sfReadTextFile(customPath, cbody) && !cbody.empty()) {
        SfSlot custom;
        sfSlotParse(cbody, custom);
        SfSlot slot1;
        if (!sfSlot1ForUpdate(ctid, slot1)) {
            logLine("migrate: cannot open ce-slot1.sfce for ce-custom fold");
            return;
        }
        int folded = 0;
        for (const auto& blk : custom.blocks) {
            if (!blk.group || blk.g.rows.empty())
                continue;
            SfGroup g = blk.g;
            std::string nm = ceSanitizeName(g.name);
            int dup = 1;
            while (slot1.find(nm) >= 0) {
                char nb[80];
                snprintf(nb, sizeof(nb), "%s-%d", g.name.c_str(), ++dup);
                nm = ceSanitizeName(nb);
            }
            g.name = nm;
            for (auto& r : g.rows) {
                if (r.f.size() > 15)
                    r.f[15] = nm;
            }
            slot1.append(g);
            folded++;
        }
        const std::string body = slot1.serialize();
        if (body.size() <= kSfSlotMaxBytes && sfWriteTextFile(slot1.path, body)) {
            remove(customPath.c_str());
            changed = true;
            logLine("migrate: folded %d ce-custom group(s) into ce-slot1.sfce", folded);
        } else {
            logLine("migrate: fold failed (size=%u)", (unsigned)body.size());
            return;
        }
    }
    ceMkdirP("sdmc:/switch/sfcheat/state");
    if (sfWriteTextFile(marker, changed ? "1\n" : "1\n"))
        logLine("migrate: done changed=%d", changed ? 1 : 0);
}

// v1.4.0: a row builder for "加入金手指列表".
static SfRow sfMakeRow(const std::string& name, int ptr, int type, u64 value, int lock,
                       u64 anchorOff, u64 anchorAbs, int noffs, const u32 offs[5], u64 addr) {
    SfRow r;
    r.f.clear();
    r.f.push_back("W");
    r.f.push_back("1");
    r.f.push_back(sfDec((u64)ptr));
    r.f.push_back(sfDec((u64)type));
    r.f.push_back(sfDec(value));
    r.f.push_back("-1");
    r.f.push_back(sfHex(anchorOff));
    r.f.push_back(sfHex(anchorAbs));
    r.f.push_back(sfDec((u64)noffs));
    for (int k = 0; k < 5; k++)
        r.f.push_back(sfHex(offs ? offs[k] : 0));
    r.f.push_back(sfHex(addr));
    r.f.push_back(name);
    r.f.push_back(sfDec((u64)(lock ? 1 : 0)));
    SfRow parsed;
    if (SfRow::parse(r.line(), parsed))
        return parsed;
    return r;
}

// Keeps group names unique across every slot file and every loaded cheat entry
// (oldName is the group's own current name when renaming).
static std::string sfUniqueGroupName(const std::string& want, const std::string& oldName) {
    Engine& e = Engine::get();
    const u64 ctid = e.contentTid;
    std::vector<SfSlot> slots;
    sfLoadAllSlots(ctid, slots);
    auto taken = [&](const std::string& n) {
        if (!oldName.empty() && n == oldName)
            return false;
        for (const auto& s : slots) {
            if (s.find(n) >= 0)
                return true;
        }
        for (int i = 0; i < e.count && i < (int)e.names.size(); i++) {
            if (e.names[i] == n)
                return true;
        }
        return false;
    };
    const std::string base = ceSanitizeName(want);
    if (!taken(base))
        return base;
    for (int k = 2; k < 100; k++) {
        char buf[80];
        snprintf(buf, sizeof(buf), "%s-%d", base.c_str(), k);
        const std::string cand = ceSanitizeName(buf);
        if (!taken(cand))
            return cand;
    }
    return base;
}

// Write the slot, reload the cheat list and switch the entry on.
static bool sfSlotCommit(const SfSlot& slot, const std::string& enableName, bool& saved,
                         bool& reloaded) {
    saved = false;
    reloaded = false;
    const std::string body = slot.serialize();
    if (body.size() > kSfSlotMaxBytes) {
        g_ce.message = L("ce-slot1.sfce 已满（上限 8192 字节），未写入");
        logLine("slot: %s is full (%u bytes > %u)", slot.path.c_str(), (unsigned)body.size(),
                (unsigned)kSfSlotMaxBytes);
        return false;
    }
    ceMkdirP(slot.path.substr(0, slot.path.rfind('/')));
    saved = sfWriteTextFile(slot.path, body);
    if (!saved)
        return false;
    Engine& e = Engine::get();
    e.loadCheats(true);
    reloaded = e.linkOk;
    if (reloaded && !enableName.empty())
        e.enableByName(enableName, true);
    logLine("slot: wrote %u bytes -> %s groups=%d enable=%s", (unsigned)body.size(),
            slot.path.c_str(), slot.groupCount(), enableName.c_str());
    return true;
}

// Appends a new group to ce-slot1.sfce (or replaces the same-name group in
// place, keeping every other group as it was). Returns false when the slot
// would exceed 8192 bytes; g_ce.message then explains why.
static bool sfAddGroupToSlot1(SfGroup g, const std::string& want, std::string& outName,
                              bool& saved) {
    Engine& e = Engine::get();
    SfSlot slot1;
    if (!sfSlot1ForUpdate(e.contentTid, slot1)) {
        g_ce.message = L("打开 ce-slot1.sfce 失败");
        return false;
    }
    const std::string nm = sfUniqueGroupName(want, std::string());
    g.name = nm;
    for (auto& r : g.rows) {
        if (r.f.size() > 15)
            r.f[15] = nm;
    }
    outName = nm;
    const int at = slot1.find(nm);
    if (at >= 0) {
        // same name: replace only that group, keep file layout and other groups
        slot1.blocks[at].g = g;
    } else {
        slot1.append(g);
    }
    bool reloaded = false;
    if (!sfSlotCommit(slot1, nm, saved, reloaded)) {
        if (saved == false && g_ce.message.empty())
            g_ce.message = L("写入 ce-slot1.sfce 失败");
        return false;
    }
    return true;
}

static bool ceCustomAddFromWatch(const std::string& want, std::string& outName, bool& saved) {
    Engine& e = Engine::get();
    Engine::WatchInfo w;
    const int idx = g_ce.detailWatch;
    if (idx < 0 || !e.watchGet(idx, w) || !w.used) {
        g_ce.message = L("该监视项已不存在");
        return false;
    }
    const std::string nm = sfUniqueGroupName(want, std::string());
    SfGroup g;
    g.name = nm;
    int ptr = 0, noffs = 0;
    u32 offs[5] = {0, 0, 0, 0, 0};
    u64 anchorOff = 0, anchorAbs = 0, addr = 0;
    if (w.ptr) {
        u64 aoff = 0, resolved = 0;
        int n = 0;
        u32 woffs[5] = {0, 0, 0, 0, 0};
        if (!e.watchChain(idx, aoff, n, woffs, resolved) || n < 1) {
            g_ce.message = L("读取指针链失败（该链当前不可用）");
            return false;
        }
        ptr = 1;
        noffs = n;
        for (int k = 0; k < 5; k++)
            offs[k] = woffs[k];
        anchorOff = aoff;
    } else {
        if (!w.addr) {
            g_ce.message = L("该监视地址无效，无法加入金手指");
            return false;
        }
        if (e.mainBase && w.addr > e.mainBase)
            anchorOff = w.addr - e.mainBase;
        else
            addr = w.addr;
    }
    u64 val = w.value;
    if (!val && w.addr) {
        u64 cur = 0;
        if (e.memReadCe(w.addr, w.width, cur))
            val = cur;
    }
    g.rows.push_back(sfMakeRow(nm, ptr, w.type, val, 1, anchorOff, anchorAbs, noffs, offs, addr));
    return sfAddGroupToSlot1(g, nm, outName, saved);
}

static bool ceCustomAddFromChain(const std::string& want, std::string& outName, bool& saved) {
    Engine& e = Engine::get();
    Engine::PtrChainInfo ci;
    if (g_ce.ptrChainIdx < 0 || !e.ptrChain(g_ce.ptrChainIdx, ci) || ci.n < 1) {
        g_ce.message = L("该指针链已失效，请重新扫描");
        return false;
    }
    const std::string nm = sfUniqueGroupName(want, std::string());
    SfGroup g;
    g.name = nm;
    u32 offs[5] = {0, 0, 0, 0, 0};
    for (int k = 0; k < 5; k++)
        offs[k] = ci.offs[k];
    u64 val = 0;
    if (ci.resolved)
        e.memReadCe(ci.resolved, ceWidthForType(g_ce.ptrType), val);
    g.rows.push_back(sfMakeRow(nm, 1, g_ce.ptrType, val, 1, ci.anchor_off, 0, ci.n, offs, 0));
    return sfAddGroupToSlot1(g, nm, outName, saved);
}

static bool ceCustomAddFromCheatEntry(const std::string& want, std::string& outName, bool& saved) {
    Engine& e = Engine::get();
    const int i = g_ce.cheatEntry;
    if (i < 0 || i >= e.count) {
        g_ce.message = L("该金手指项已不存在");
        return false;
    }
    Engine::EntryStatus s = e.status(i);
    if (!s.ok || !s.addr) {
        g_ce.message = L("该金手指没有可解析的目标地址，无法转成可调项");
        return false;
    }
    const std::string nm = sfUniqueGroupName(want, std::string());
    SfGroup g;
    g.name = nm;
    u64 anchorOff = 0, addr = 0;
    if (e.mainBase && s.addr > e.mainBase)
        anchorOff = s.addr - e.mainBase;
    else
        addr = s.addr;
    u64 val = s.val;
    u64 cur = 0;
    if (e.memReadCe(s.addr, 4, cur))
        val = cur;
    g.rows.push_back(sfMakeRow(nm, 0, 0, val, 1, anchorOff, 0, 0, nullptr, addr));
    return sfAddGroupToSlot1(g, nm, outName, saved);
}

// Sets the value of every W row in the named group (first row keeps lock=1,
// group switches on) and writes the file back.
static bool ceCustomSetValue(const std::string& name, u64 val, std::string& outName) {
    std::vector<SfSlot> slots;
    sfLoadAllSlots(Engine::get().contentTid, slots);
    size_t si = 0;
    int bi = -1;
    if (!sfFindInSlots(slots, name, si, bi))
        return false;
    SfSlot& slot = slots[si];
    SfGroup& g = slot.blocks[bi].g;
    for (size_t k = 0; k < g.rows.size(); k++) {
        SfRow& r = g.rows[k];
        if (r.f.size() < 17)
            continue;
        r.f[4] = sfDec(val);
        r.f[1] = "1";
        if (k == 0)
            r.f[16] = "1";
        SfRow parsed;
        if (SfRow::parse(r.line(), parsed))
            r = parsed;
    }
    outName = g.name;
    bool saved = false, reloaded = false;
    return sfSlotCommit(slot, name, saved, reloaded);
}

static bool ceCustomRename(const std::string& oldName, const std::string& want,
                           std::string& outName, bool& saved) {
    Engine& e = Engine::get();
    bool wasOn = false;
    for (int i = 0; i < e.count && i < (int)e.enabled.size(); i++) {
        if (e.names[i] == oldName && e.enabled[i])
            wasOn = true;
    }
    std::vector<SfSlot> slots;
    sfLoadAllSlots(e.contentTid, slots);
    size_t si = 0;
    int bi = -1;
    if (!sfFindInSlots(slots, oldName, si, bi)) {
        g_ce.message = L("该金手指项已不存在");
        return false;
    }
    const std::string nm = sfUniqueGroupName(want, oldName);
    SfSlot& slot = slots[si];
    slot.blocks[bi].g.name = nm;
    outName = nm;
    bool reloaded = false;
    if (!sfSlotCommit(slot, wasOn ? nm : std::string(), saved, reloaded))
        return false;
    return true;
}

static bool ceCustomDelete(const std::string& name, std::string& outName) {
    std::vector<SfSlot> slots;
    sfLoadAllSlots(Engine::get().contentTid, slots);
    size_t si = 0;
    int bi = -1;
    if (!sfFindInSlots(slots, name, si, bi))
        return false;
    SfSlot& slot = slots[si];
    outName = slot.blocks[bi].g.name;
    slot.blocks.erase(slot.blocks.begin() + bi);
    bool saved = false, reloaded = false;
    return sfSlotCommit(slot, std::string(), saved, reloaded);
}

// Groups that are plain on/off switches (lock HP, god mode, infinite ammo ...)
// hold no user-chosen value, so they are left out of the "adjust value" list.
static bool sfNameIsSwitchOnly(const std::string& raw) {
    std::string s;
    s.reserve(raw.size());
    for (unsigned char c : raw)
        s.push_back((char)tolower(c));
    static const char* kZh[] = {
        "锁血", "锁蓝", "锁魔", "锁精力", "锁耐力", "锁体力", "锁命", "锁血条", "锁数量",
        "锁定血", "锁定蓝", "锁定生命", "锁定生命值", "锁定魔法", "锁定精力", "锁定耐力",
        "血量锁定", "血量不减", "血不减", "不掉血", "不扣血", "不减血", "生命不减", "生命无限",
        "血量无限", "无限血", "无限蓝", "无限魔", "无限精", "无限耐", "无限体", "无限弹",
        "无限子弹", "无限箭", "无限道具", "无限使用", "无限次数", "无限耐久", "无限能量",
        "不消耗", "不耗", "不减", "不扣", "不掉落", "耐久不减", "耐久无限", "弹药无限",
        "道具不减", "次数不减", "金币不减", "金钱不减", "魔法不减", "体力不减", "能量不减",
        "无敌", "不死", "免伤", "无伤", "无伤害", "伤害无效", "不吃伤害", "不受伤", "免疫",
        "霸体", "秒杀", "秒死", "一击必杀", "一刀必杀", "瞬杀", "一击", "隐身", "隐形",
        "穿墙", "跳关", "不遇敌", "不遇怪", "无限", "时间停止", "暂停时间", "锁定时间",
        "不计时", "不减时间", "全解锁", "解锁全部", "开启全部",
    };
    static const char* kEn[] = {
        "god", "immortal", "invincib", "infinite", "unlimited", "inf ", "invicible",
        "no damage", "nodamage", "no cooldown", "no reload", "no ammo", "no drop",
        "no durability", "no hunger", "no stamina", "no weight", "no encumber", "no time",
        "no timer", "one hit", "one-hit", "1 hit", "instant kill", "instakill", "ohk",
        "stealth", "invisib", "noclip", "no clip", "freeze time", "stop time",
        "never die", "no die", "undying", "zero damage", "0 damage", "drain",
        "no knock", "no cd", "inf.", "max ammo", "full ammo",
    };
    for (const char* k : kZh) {
        if (s.find(k) != std::string::npos)
            return true;
    }
    for (const char* k : kEn) {
        if (s.find(k) != std::string::npos)
            return true;
    }
    return false;
}

class CeResultDetailGui : public TnxListGui {
    int m_idx = -1;
    bool m_ok = false;
    u64 m_addr = 0, m_cur = 0;

protected:
    void build() override {
        Engine& e = Engine::get();
        const auto& t = ceType();
        m_idx = g_ce.detailResult;
        m_addr = m_cur = 0;
        m_ok = m_idx >= 0 && e.scanGet((u32)m_idx, m_addr, m_cur);
        setTitle(L("结果详情"));
        setSubtitle(g_ce.message.empty() ? std::string(L("查看并加入监视")) : g_ce.message);
        if (!m_ok) {
            addRow(L("读取结果失败（请重新扫描）"), std::string(), std::string(), -1, true, true);
            return;
        }
        char line[160];
        snprintf(line, sizeof(line), L("结果 #%d"), m_idx);
        addRow(line, t.name, std::string(), -1, false, true, false);
        snprintf(line, sizeof(line), "%016llx", (unsigned long long)m_addr);
        addRow(L("地址"), line, std::string(), -1, false, true, false);
        addRow(L("当前值"), std::string(), ceShort(m_cur, t.typeId), -1, false, true, false);

        addRow(L("锁定为当前值"), L("加入监视并写入"), std::string(), 0);
        addRow(L("输入锁定值并加入监视"), std::string(), std::string(), 1);
        addRow(L("指针扫描此地址"), std::string(), std::string(), 2);
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        const auto& t = ceType();
        u64 addr = 0, cur = 0;
        if (g_ce.detailResult < 0 || !e.scanGet((u32)g_ce.detailResult, addr, cur))
            return;
        if (id == 0) {
            char nm[64];
            snprintf(nm, sizeof(nm), "CE-%08x", (unsigned)(addr & 0xFFFFFFFFull));
            const int dup = ceWatchSlotForAddr(addr, t.typeId, false);
            const int slot = dup >= 0 ? dup : e.watchAdd(addr, t.typeId, cur, true, nm, true);
            if (slot < 0) {
                g_ce.message = L("添加监视失败（已达 32 项上限或内存助手未就绪）");
                tsl::changeTo<CeResultDetailGui>();
                return;
            }
            if (dup >= 0)
                e.watchSet(dup, cur, true, true);
            e.memWriteCe(addr, t.width, cur);
            u64 rb = 0;
            const bool rbOk = e.memReadCe(addr, t.width, rb);
            e.saveWatches();
            char msg[128];
            if (dup >= 0)
                snprintf(msg, sizeof(msg), "%s", L("该地址已在监视中，已更新锁定值"));
            else
                snprintf(msg, sizeof(msg), L("已加入监视并锁定为 %s%s"),
                         ceShort(cur, t.typeId).c_str(),
                         rbOk ? (rb == cur ? L("（已写入）") : L("（读回不一致）"))
                              : L("（读回失败）"));
            g_ce.message = msg;
            g_ce.detailWatch = slot;
            logLine("ce: watch add slot=%d addr=%016llx val=%s lock=1", slot, (unsigned long long)addr,
                    ceShort(cur, t.typeId).c_str());
            tsl::changeTo<CeWatchDetailGui>();
        } else if (id == 1) {
            g_ce.keypadTarget = 3;
            g_ce.keypadResult = g_ce.detailResult;
            g_ce.keypadWatch = -1;
            g_ce.keypadType = t.typeId;
            g_ce.input = ceInputText(cur, t.typeId);
            g_ce.keypadTitle = L("加入监视 · 输入锁定值");
            g_ce.message.clear();
            g_ce.kpRow = 0;
            g_ce.kpCol = 0;
            tsl::changeTo<KeypadGui>();
        } else if (id == 2) {
            g_ce.ptrTarget = addr;
            g_ce.ptrType = t.typeId;
            g_ce.ptrDepth = 3;
            g_ce.ptrMaxOff = 0x4000;
            g_ce.ptrChainIdx = -1;
            g_ce.ptrPage = 0;
            g_ce.message.clear();
            tsl::changeTo<CePtrGui>();
        }
    }

    void onBack() override { tsl::changeTo<CeResultsGui>(); }
};

class CeWatchGui : public TnxListGui {
protected:
    void build() override {
        Engine& e = Engine::get();
        const int n = e.ceReady() ? e.watchCount() : 0;
        char sub[160];
        if (!g_ce.message.empty())
            snprintf(sub, sizeof(sub), "%s", g_ce.message.c_str());
        else
            snprintf(sub, sizeof(sub), L("共 %d 项 · 点按管理锁定 / 数值"), n);
        setTitle(L("监视与锁定"));
        setSubtitle(sub);
        if (n == 0)
            addRow(L("还没有监视项"), L("先在扫描结果里添加"), std::string(), -1, false, true, false);
        int broken = 0;
        for (int i = 0; i < 32; i++) {
            Engine::WatchInfo w;
            if (!e.watchGet(i, w) || !w.used)
                continue;
            u64 cur = 0;
            const bool ok = w.addr != 0 && e.memReadCe(w.addr, w.width, cur);
            if (!ok)
                broken++;
            char subline[128];
            const char* st = !ok ? L("失效") : ((w.on && w.lock) ? L("已锁定") : (w.on ? L("已启用") : L("未启用")));
            if (!ok && w.ptr)
                snprintf(subline, sizeof(subline), L("%016llx · %s · 指针链断开"), (unsigned long long)w.addr, st);
            else
                snprintf(subline, sizeof(subline), L("%016llx · %s · %s%s"), (unsigned long long)w.addr, st,
                         w.ptr ? L("指针·") : "", ceTypeName(w.type).c_str());
            addRow(w.name.empty() ? L("监视项") : w.name, subline,
                   ok ? ceShort(cur, w.type) : std::string(L("失效")), i, !ok);
        }
        if (broken > 0) {
            char label[128];
            snprintf(label, sizeof(label), L("删除全部失效项（%d 项）"), broken);
            addRow(label, std::string(), L("清理"), 100, true);
        }
        const int dups = n > 0 ? ceDupWatchCount() : 0;
        if (dups > 0) {
            char label[128];
            snprintf(label, sizeof(label), L("清理重复监视项（%d 项）"), dups);
            addRow(label, std::string(), L("清理"), 101);
        }
    }

    void onAction(int id) override {
        if (id >= 0 && id < 32) {
            g_ce.detailWatch = id;
            g_ce.message.clear();
            tsl::changeTo<CeWatchDetailGui>();
            return;
        }
        Engine& e = Engine::get();
        if (id == 100) {
            if (!e.ceReady()) {
                g_ce.message = L("内存助手未连接");
                tsl::changeTo<CeWatchGui>();
                return;
            }
            int removed = 0;
            for (int i = 31; i >= 0; i--) {
                Engine::WatchInfo w;
                if (!e.watchGet(i, w) || !w.used)
                    continue;
                u64 cur = 0;
                if (w.addr == 0 || !e.memReadCe(w.addr, w.width, cur)) {
                    if (e.watchDel(i))
                        removed++;
                }
            }
            if (removed > 0)
                e.saveWatches();
            char msg[128];
            snprintf(msg, sizeof(msg), L("已删除 %d 项失效监视"), removed);
            g_ce.message = msg;
            logLine("ce: watch delete-broken removed=%d", removed);
            tsl::changeTo<CeWatchGui>();
        } else if (id == 101) {
            const int removed = ceDedupeWatches();
            char msg[128];
            snprintf(msg, sizeof(msg), L("已删除 %d 项重复监视"), removed);
            g_ce.message = msg;
            tsl::changeTo<CeWatchGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<CeGui>();
    }
};

class CeWatchDetailGui : public TnxListGui {
protected:
    void build() override {
        Engine& e = Engine::get();
        Engine::WatchInfo w;
        const int idx = g_ce.detailWatch;
        const bool ok = idx >= 0 && e.watchGet(idx, w) && w.used;
        setTitle(L("监视详情"));
        std::string sub = !g_ce.message.empty() ? g_ce.message
                                                : (ok && !w.name.empty() ? w.name : std::string(L("监视项")));
        setSubtitle(sub);
        if (!ok) {
            addRow(L("该监视项已不存在"), std::string(), std::string(), -1, true, true, false);
            return;
        }
        char line[160];
        if (w.ptr)
            snprintf(line, sizeof(line), L("指针地址 %016llx%s"), (unsigned long long)w.addr,
                     w.addr ? "" : L("（链失效）"));
        else
            snprintf(line, sizeof(line), L("地址 %016llx"), (unsigned long long)w.addr);
        addRow(line, std::string(), std::string(), -1, false, true, false);
        u64 cur = 0;
        const bool readOk = w.addr != 0 && e.memReadCe(w.addr, w.width, cur);
        snprintf(line, sizeof(line), L("类型 %s · %s"), ceTypeName(w.type).c_str(),
                 w.ptr ? L("多级指针链") : L("直接地址"));
        addRow(line, std::string(), std::string(), -1, false, true, false);
        addRow(L("当前值"), std::string(), readOk ? ceShort(cur, w.type) : std::string(L("读取失败")),
               -1, !readOk, true, false);
        addRow(L("锁定值"), std::string(), ceShort(w.value, w.type), -1, false, true, false);

        const bool locked = w.on && w.lock;
        addRow(L("锁定"), locked ? L("点按关闭") : L("点按开启"),
               locked ? L("运行中") : L("已停止"), 0);
        addRow(L("修改锁定值…"), std::string(), std::string(), 1);
        addRow(L("立即写入一次"), std::string(), std::string(), 2);
        addRow(L("加入金手指列表…"), std::string(), std::string(), 3);
        addRow(L("以该地址做指针扫描"), std::string(), std::string(), 4);
        addRow(L("删除监视"), std::string(), L("删除"), 5, true);
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        Engine::WatchInfo w;
        const int idx = g_ce.detailWatch;
        if (idx < 0 || !e.watchGet(idx, w) || !w.used)
            return;
        if (id == 0) {
            const bool newOn = !(w.on && w.lock);
            if (!e.watchSet(idx, w.value, newOn, newOn)) {
                g_ce.message = L("切换锁定失败（内存助手未响应）");
                tsl::changeTo<CeWatchDetailGui>();
                return;
            }
            if (newOn) {
                const bool wr = e.memWriteCe(w.addr, w.width, w.value);
                u64 rb = 0;
                const bool rd = e.memReadCe(w.addr, w.width, rb);
                char msg[128];
                snprintf(msg, sizeof(msg), "%s", wr ? (rd && rb == w.value ? L("已锁定并写入") : L("已锁定（读回不一致）"))
                                                     : L("已锁定但写入失败（地址可能不可写）"));
                g_ce.message = msg;
            } else {
                g_ce.message = L("已停止锁定");
            }
            e.saveWatches();
            logLine("ce: watch toggle idx=%d locked=%d", idx, newOn ? 1 : 0);
            tsl::changeTo<CeWatchDetailGui>();
        } else if (id == 1) {
            g_ce.keypadTarget = 2;
            g_ce.keypadWatch = idx;
            g_ce.keypadType = w.type;
            g_ce.input = ceInputText(w.value, w.type);
            g_ce.keypadTitle = L("修改锁定值");
            g_ce.message.clear();
            g_ce.kpRow = 0;
            g_ce.kpCol = 0;
            tsl::changeTo<KeypadGui>();
        } else if (id == 2) {
            const bool wr = e.memWriteCe(w.addr, w.width, w.value);
            u64 rb = 0;
            const bool rd = e.memReadCe(w.addr, w.width, rb);
            char msg[128];
            if (!wr)
                snprintf(msg, sizeof(msg), L("写入失败（地址可能不可写）"));
            else if (rd && rb == w.value)
                snprintf(msg, sizeof(msg), L("已写入 %s"), ceShort(w.value, w.type).c_str());
            else if (rd)
                snprintf(msg, sizeof(msg), L("写入后读回 %s（不一致）"), ceShort(rb, w.type).c_str());
            else
                snprintf(msg, sizeof(msg), L("已写入但读回失败"));
            g_ce.message = msg;
            logLine("ce: watch write-once idx=%d ok=%d val=%s", idx, wr ? 1 : 0,
                    ceShort(w.value, w.type).c_str());
            tsl::changeTo<CeWatchDetailGui>();
        } else if (id == 3) {
            g_ce.nameTarget = 1;
            g_ce.nameText = w.name.empty() ? std::string("CHEAT") : w.name;
            g_ce.nameRow = 0;
            g_ce.nameCol = 0;
            g_ce.message.clear();
            tsl::changeTo<NameEditorGui>();
        } else if (id == 4) {
            if (!w.addr) {
                g_ce.message = L("该监视地址无效，无法作为指针扫描目标");
                tsl::changeTo<CeWatchDetailGui>();
                return;
            }
            g_ce.ptrTarget = w.addr;
            g_ce.ptrType = w.type;
            g_ce.ptrDepth = 3;
            g_ce.ptrMaxOff = 0x4000;
            g_ce.ptrChainIdx = -1;
            g_ce.ptrPage = 0;
            g_ce.message.clear();
            tsl::changeTo<CePtrGui>();
        } else if (id == 5) {
            e.watchDel(idx);
            e.saveWatches();
            g_ce.message = L("已删除监视项");
            g_ce.detailWatch = -1;
            tsl::changeTo<CeWatchGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<CeWatchGui>();
    }
};
// ---------------------------------------------------------------------------
// Keypad actions (defined after the pages so changeTo<T>() can see them)
// ---------------------------------------------------------------------------
static void ceKeypadCancel() {
    g_ce.message.clear();
    switch (g_ce.keypadTarget) {
    case 0:
        tsl::changeTo<CeGui>();
        break;
    case 1:
        tsl::changeTo<CeFilterGui>();
        break;
    case 2:
        tsl::changeTo<CeWatchDetailGui>();
        break;
    case 3:
        tsl::changeTo<CeResultDetailGui>();
        break;
    case 4:
        if (g_ce.keypadReturn == 1) tsl::changeTo<ListGui>();
        else tsl::changeTo<CheatEntryGui>();
        break;
    case 5:
        if (g_ce.keypadReturn == 1) tsl::changeTo<ListGui>();
        else tsl::changeTo<CheatEntryGui>();
        break;
    default:
        tsl::changeTo<CeGui>();
        break;
    }
}

static void ceKeypadActivate(int id) {
    if (id == KP_NONE)
        return;
    const int ktype = g_ce.keypadType;
    const bool allowDot = ceFloatForType(ktype);
    const bool allowNeg = ceSignedForType(ktype);
    if (id >= 0 && id <= 9) {
        if (g_ce.input.size() >= 16)
            return;
        if (g_ce.input == "0")
            g_ce.input.assign(1, (char)('0' + id));
        else if (g_ce.input == "-0")
            g_ce.input.assign("-").push_back((char)('0' + id));
        else
            g_ce.input.push_back((char)('0' + id));
        g_ce.message.clear();
        return;
    }
    if (id == KP_NEG) {
        if (!allowNeg)
            return;
        if (g_ce.input.empty())
            g_ce.input = "-";
        else if (g_ce.input[0] == '-')
            g_ce.input.erase(0, 1);
        else
            g_ce.input.insert(g_ce.input.begin(), '-');
        g_ce.message.clear();
        return;
    }
    if (id == KP_DOT) {
        if (!allowDot || g_ce.input.size() >= 16)
            return;
        if (g_ce.input.find('.') != std::string::npos)
            return;
        if (g_ce.input.empty())
            g_ce.input = "0.";
        else if (g_ce.input == "-")
            g_ce.input = "-0.";
        else
            g_ce.input.push_back('.');
        g_ce.message.clear();
        return;
    }
    if (id == KP_DEL) {
        if (!g_ce.input.empty())
            g_ce.input.pop_back();
        g_ce.message.clear();
        return;
    }
    if (id == KP_CLR) {
        g_ce.input.clear();
        g_ce.message.clear();
        return;
    }
    if (id == KP_CANCEL) {
        ceKeypadCancel();
        return;
    }
    if (id != KP_OK)
        return;

    u64 val = 0;
    if (!parseCeRaw(g_ce.input, ktype, val)) {
        if (allowDot)
            g_ce.message = L("输入无效（请输入数值，如 12.5 或 -3.5）");
        else if (allowNeg)
            g_ce.message = L("输入无效（请输入整数，如 -12 或 30）");
        else
            g_ce.message = L("输入无效（请输入非负整数）");
        return;
    }
    Engine& e = Engine::get();
    if (g_ce.keypadTarget == 0) {
        g_ce.pendingKind = 1;
        g_ce.pendingType = ktype;
        g_ce.pendingValue = val;
        g_ce.pendingCmp = 0;
        g_ce.busyDesc = std::string(L("首次扫描")) + " · " + ceTypeName(ktype) + " = " + ceShort(val, ktype);
        g_ce.busyFrames = 0;
        g_ce.busySeq = 0;
        g_ce.message.clear();
        tsl::changeTo<CeBusyGui>();
        return;
    }
    if (g_ce.keypadTarget == 1) {
        g_ce.pendingKind = 2;
        g_ce.pendingType = ktype;
        g_ce.pendingValue = val;
        g_ce.pendingCmp = kCeCmps[g_ce.compareIdx % kCeCmpCount].code;
        g_ce.busyDesc = std::string(L("再次扫描")) + " · " + kCeCmps[g_ce.compareIdx % kCeCmpCount].name + " " +
                        ceShort(val, ktype);
        g_ce.busyFrames = 0;
        g_ce.busySeq = 0;
        g_ce.message.clear();
        tsl::changeTo<CeBusyGui>();
        return;
    }
    if (g_ce.keypadTarget == 2) {
        Engine::WatchInfo w;
        const int idx = g_ce.keypadWatch;
        if (idx < 0 || !e.watchGet(idx, w) || !w.used) {
            g_ce.message = L("该监视项已不存在");
            tsl::changeTo<CeWatchGui>();
            return;
        }
        const bool setOk = e.watchSet(idx, val, w.lock, w.on);
        bool wr = false, rd = false;
        u64 rb = 0;
        if (setOk && w.addr) {
            wr = e.memWriteCe(w.addr, w.width, val);
            rd = e.memReadCe(w.addr, w.width, rb);
            e.saveWatches();
        } else if (setOk) {
            e.saveWatches();
        }
        char msg[160];
        if (!setOk)
            snprintf(msg, sizeof(msg), L("设置失败（内存助手未响应）"));
        else if (!w.addr)
            snprintf(msg, sizeof(msg), L("锁定值已保存；指针链当前无法解析"));
        else if (!wr)
            snprintf(msg, sizeof(msg), L("锁定值已保存；立即写入失败（地址不可写）"));
        else if (rd && rb == val)
            snprintf(msg, sizeof(msg), L("已设置 %s 并写入"), ceShort(val, w.type).c_str());
        else if (rd)
            snprintf(msg, sizeof(msg), L("已设置 %s；读回 %s（不一致）"), ceShort(val, w.type).c_str(),
                     ceShort(rb, w.type).c_str());
        else
            snprintf(msg, sizeof(msg), L("已设置 %s；读回失败"), ceShort(val, w.type).c_str());
        g_ce.message = msg;
        logLine("ce: watch set idx=%d val=%s set=%d wr=%d", idx, ceShort(val, w.type).c_str(),
                setOk ? 1 : 0, wr ? 1 : 0);
        tsl::changeTo<CeWatchDetailGui>();
        return;
    }
    if (g_ce.keypadTarget == 3) {
        const int ridx = g_ce.keypadResult;
        const auto& t = ceType();
        u64 addr = 0, cur = 0;
        if (ridx < 0 || !e.scanGet((u32)ridx, addr, cur)) {
            g_ce.message = L("读取结果失败");
            tsl::changeTo<CeResultDetailGui>();
            return;
        }
        char nm[64];
        snprintf(nm, sizeof(nm), "CE-%08x", (unsigned)(addr & 0xFFFFFFFFull));
        const int dup = ceWatchSlotForAddr(addr, t.typeId, false);
        const int slot = dup >= 0 ? dup : e.watchAdd(addr, t.typeId, val, true, nm, true);
        if (slot < 0) {
            g_ce.message = L("添加监视失败（已达 32 项上限或内存助手未就绪）");
            tsl::changeTo<CeWatchDetailGui>();
            return;
        }
        if (dup >= 0)
            e.watchSet(dup, val, true, true);
        const bool wr = e.memWriteCe(addr, t.width, val);
        u64 rb = 0;
        const bool rd = e.memReadCe(addr, t.width, rb);
        e.saveWatches();
        char msg[160];
        if (dup >= 0)
            snprintf(msg, sizeof(msg), "%s", L("该地址已在监视中，已更新锁定值"));
        else
            snprintf(msg, sizeof(msg), L("已加入监视并锁定为 %s%s"), ceShort(val, t.typeId).c_str(),
                     !wr ? L("（立即写入失败）") : (rd && rb == val ? L("（已写入）") : L("（读回不一致）")));
        g_ce.message = msg;
        g_ce.detailWatch = slot;
        logLine("ce: watch add slot=%d addr=%016llx val=%s lock=1", slot, (unsigned long long)addr,
                ceShort(val, t.typeId).c_str());
        tsl::changeTo<CeWatchDetailGui>();
        return;
    }
    if (g_ce.keypadTarget == 4) {
        // v1.4.0: set the locked value of a CE slot group inside ce-slot*.sfce
        std::string nm;
        const bool ok = ceCustomSetValue(g_ce.cheatName, val, nm);
        if (!ok || nm.empty()) {
            if (g_ce.message.empty())
                g_ce.message = nm.empty() ? L("该金手指项已不存在") : L("写入 ce-slot1.sfce 失败");
        } else {
            char msg[192];
            snprintf(msg, sizeof(msg), L("已设置「%s」= %s 并锁定"), nm.c_str(),
                     ceShort(val, ktype).c_str());
            g_ce.message = msg;
            logLine("slot: set group %s = %s", nm.c_str(), ceShort(val, ktype).c_str());
        }
        if (g_ce.keypadReturn == 1) tsl::changeTo<ListGui>();
        else tsl::changeTo<CheatEntryGui>();
        return;
    }
    if (g_ce.keypadTarget == 5) {
        // v3: edit a TalNX2 .tnx value (helper updates caves / freeze / once)
        int ei = g_ce.cheatEntry;
        if (ei < 0 || ei >= e.count || ei >= (int)e.names.size() ||
            (!g_ce.cheatName.empty() && e.names[ei] != g_ce.cheatName)) {
            ei = -1;
            for (int k = 0; k < e.count && k < (int)e.names.size(); k++) {
                if (e.names[k] == g_ce.cheatName) {
                    ei = k;
                    break;
                }
            }
        }
        char msg[192];
        if (ei < 0) {
            g_ce.message = L("该金手指项已不存在");
            if (g_ce.keypadReturn == 1) tsl::changeTo<ListGui>();
            else tsl::changeTo<CheatEntryGui>();
            return;
        }
        g_ce.cheatEntry = ei;
        const int err = e.tnxValSet(ei, g_ce.cheatValIdx, val);
        if (err != 0) {
            snprintf(msg, sizeof(msg), L("设置失败：%s"), sfTnxErrText(err));
            logLine("tnx: val set failed entry=%d(%s) vi=%d type=%d bits=%016llx err=%d(%s)",
                    ei, e.names[ei].c_str(), g_ce.cheatValIdx, ktype,
                    (unsigned long long)val, err, sfTnxErrName(err));
            std::string dg;
            if (e.tnxDiag(ei, dg))
                logLine("tnxdiag[%d] %s", ei, dg.c_str());
        } else {
            snprintf(msg, sizeof(msg), L("已设置数值 = %s"), ceShort(val, ktype).c_str());
            logLine("tnx: val set entry=%d vi=%d = %s", ei, g_ce.cheatValIdx,
                    ceShort(val, ktype).c_str());
        }
        g_ce.message = msg;
        if (g_ce.keypadReturn == 1) tsl::changeTo<ListGui>();
        else tsl::changeTo<CheatEntryGui>();
        return;
    }
}

// ---------------------------------------------------------------------------
// v1.3.0: name editor actions
// ---------------------------------------------------------------------------
static void ceNameActivate(int row, int col) {
    if (row < kNameRows) {
        const char c = ceNameCharAt(row, col);
        if (!c)
            return;
        if ((int)g_ce.nameText.size() >= kNameMaxLen)
            return;
        g_ce.nameText.push_back(c);
        g_ce.message.clear();
        return;
    }
    if (col == 0) {
        if (!g_ce.nameText.empty())
            g_ce.nameText.pop_back();
        g_ce.message.clear();
        return;
    }
    if (col == 1) {
        g_ce.nameText.clear();
        g_ce.message.clear();
        return;
    }
    if (col == 2) {
        ceNameCancel();
        return;
    }
    ceNameCommit();
}

static void ceNameCancel() {
    const int target = g_ce.nameTarget;
    g_ce.message.clear();
    g_ce.nameTarget = 0;
    if (target == 1) {
        tsl::changeTo<CeWatchDetailGui>();
    } else if (target == 2) {
        tsl::changeTo<CePtrDetailGui>();
    } else if (target == 3 || target == 4) {
        tsl::changeTo<CheatEntryGui>();
    } else {
        tsl::changeTo<ListGui>();
    }
}

static void ceNameCommit() {
    Engine& e = Engine::get();
    const int target = g_ce.nameTarget;
    const std::string want = ceSanitizeName(g_ce.nameText);
    std::string outName;
    bool saved = false;
    bool ok = false;
    g_ce.nameTarget = 0;
    if (target == 1) {
        ok = ceCustomAddFromWatch(want, outName, saved);
    } else if (target == 2) {
        ok = ceCustomAddFromChain(want, outName, saved);
    } else if (target == 4) {
        ok = ceCustomAddFromCheatEntry(want, outName, saved);
    } else if (target == 3) {
        ok = ceCustomRename(g_ce.cheatName, want, outName, saved);
        if (!ok && g_ce.message.empty())
            g_ce.message = L("该金手指项已不存在");
    }
    if (ok) {
        char msg[224];
        if (target == 3)
            snprintf(msg, sizeof(msg), L("已重命名为「%s」"), outName.c_str());
        else
            snprintf(msg, sizeof(msg), L("已加入金手指「%s」并开启"), outName.c_str());
        g_ce.message = msg;
        if (!saved)
            g_ce.message += L("；但写入金手指文件失败");
        else if (!e.linkOk)
            g_ce.message += L("；内存助手未连接，连上后重新读取金手指生效");
        if (target == 3)
            g_ce.cheatName = outName;
    }
    logLine("slot: commit target=%d name=%s ok=%d saved=%d", target, outName.c_str(), ok ? 1 : 0,
            saved ? 1 : 0);
    if (target == 1)
        tsl::changeTo<CeWatchDetailGui>();
    else if (target == 2)
        tsl::changeTo<CePtrDetailGui>();
    else if (target == 3 || target == 4)
        tsl::changeTo<CheatEntryGui>();
    else
        tsl::changeTo<ListGui>();
}

// ---------------------------------------------------------------------------
// GUI: no running game -> only show the notice, touch nothing else
// ---------------------------------------------------------------------------
void openSettingsGui(); // defined after SettingsGui (needs the complete type)

class NoGameGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override {
        auto* frame = new tsl::elm::OverlayFrame(L("NX2-Cheat 金手指"), std::string("v" APP_VERSION) + " · " + L("独立 Overlay · 借壳通用"));
        auto* list = new tsl::elm::List();
        list->addItem(new tsl::elm::ListItem(L("没有运行游戏")));
        auto* settings = new tsl::elm::ListItem(L("设置"));
        settings->setClickListener([](u64 keys) {
            if (keys & HidNpadButton_A) {
                openSettingsGui();
                return true;
            }
            return false;
        });
        list->addItem(settings);
        frame->setContent(list);
        return frame;
    }
};

// ---------------------------------------------------------------------------
// TalNX2-style popup panel (v1.5.1): floating rounded glass panel with a
// separate header bar, scrollable tabs, switch cards and inline value fields.
// Drawn directly with Renderer so colours/geometry follow TalNX2's theme.h.
// ---------------------------------------------------------------------------
class ListGui : public tsl::Gui {
public:
    struct DefVal {
        std::string name, presets;
        int type = 0;
        u64 defBits = 0;
    };
    struct ValView {
        std::string name, shown;
        int ct = 0, valIdx = 0;
        u64 bits = 0;
    };
    struct RowView {
        int entry = -1, kind = -1;
        bool tnx = false, enabled = false, loaded = false;
        bool ceValue = false, metaValid = false;
        int ceType = 0;
        u64 ceBits = 0;
        std::string name, group, note, sub;
        bool error = false;
        std::vector<DefVal> defs;
        std::vector<ValView> vals;
    };
    struct Tab {
        int kind = 0; // 0 group, 1 tools, 2 settings
        std::string title;
    };
    struct Hit {
        int kind = 0; // 1 card, 2 value field, 3 tab, 4 close, 5 tool, 6 setting
        int a = 0, b = 0;
        s32 x = 0, y = 0, w = 0, h = 0;
    };

    tsl::elm::Element* createUI() override;
    bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                     HidAnalogStickState analogStickL = {}, HidAnalogStickState analogStickR = {}) override;
    void drawPanel(tsl::gfx::Renderer* r);

private:
    void refreshView();
    void rebuildTabs();
    void restoreTab(int oldKind, const std::string& oldTitle);
    void fillRow(RowView& rv);
    void ensureTabLoaded();
    void selectTab(int idx);
    void moveSelection(int dir);
    void ensureSelectedVisible();
    void toggleRow(int rowIdx);
    void openValueEditor(int rowIdx, int valIdx);
    void toolAction(int id);
    void settingAction(int id);
    void activateHit(const Hit& h);
    int pageCount() const;
    s32 itemHeight(int item) const;
    const RowView* selectedRow() const;

    std::vector<Tab> m_tabs;
    std::vector<RowView> m_rows;
    std::vector<int> m_view;
    std::vector<Hit> m_hits;
    std::vector<s32> m_itemY, m_itemH;
    int m_tab = 0, m_selected = 0;
    int m_downHitKind = 0, m_downHitA = 0, m_downHitB = 0;
    float m_scroll = 0, m_scrollTarget = 0, m_contentH = 0;
    float m_tabScroll = 0, m_tabScrollTarget = 0, m_tabTotalW = 0;
    bool m_touchDown = false, m_dragging = false, m_tabDragging = false;
    s32 m_downX = 0, m_downY = 0, m_lastX = 0, m_lastY = 0;
    float m_dragStartScroll = 0, m_tabDragStartScroll = 0;
    u64 m_msgUntil = 0;
    std::string m_msg;
};

class TnxPanelElement : public tsl::elm::Element {
public:
    explicit TnxPanelElement(ListGui* owner) : m_owner(owner) {}
    void layout(u16 parentX, u16 parentY, u16 parentWidth, u16 parentHeight) override {
        this->setBoundaries(parentX, parentY, parentWidth, parentHeight);
    }
    tsl::elm::Element* requestFocus(tsl::elm::Element*, tsl::FocusDirection) override { return nullptr; }
    void draw(tsl::gfx::Renderer* r) override {
        if (m_owner)
            m_owner->drawPanel(r);
    }
private:
    ListGui* m_owner = nullptr;
};

class StatusGui : public TnxListGui {
protected:
    void build() override {
        Engine& e = Engine::get();
        setTitle(L("写入状态"));
        setSubtitle(L("每项实时结果"));
        char head[128];
        snprintf(head, sizeof(head), L("基准 %016llx · 项数 %d"), (unsigned long long)e.mainBase, e.count);
        addRow(head, std::string(), std::string(), -1, false, true, false);
        e.dumpEntries();
        for (int i = 0; i < e.count; i++) {
            Engine::EntryStatus s = e.status(i);
            char line[512];
            bool bad = false;
            const std::string name = i < (int)e.names.size() ? e.names[i] : std::string();
            if (i < (int)e.kinds.size() && e.kinds[i] == 2) {
                int vc = 0, ac = 0, ec = 0;
                bool applied = false;
                u64 la = 0;
                u32 okN = 0, failN = 0;
                if (e.tnxInfo(i, vc, ac, applied, ec, la, okN, failN)) {
                    if (applied)
                        snprintf(line, sizeof(line), L("TNX 已应用（%d 条动作）· 地址 %llx"), ac,
                                 (unsigned long long)la);
                    else if (ec) {
                        snprintf(line, sizeof(line), L("TNX 失败：%s"), sfTnxErrText(ec));
                        bad = true;
                    } else
                        snprintf(line, sizeof(line), "%s", L("TNX 未开启"));
                    addRow(name, line, std::string(), -1, bad, true, false);
                    continue;
                }
            }
            if (!s.ok) {
                snprintf(line, sizeof(line), "%s", L("读取失败"));
                bad = true;
            } else if (!s.supported()) {
                snprintf(line, sizeof(line), "%s", L("不支持（含条件/循环代码）"));
                bad = true;
            } else if (s.codeApplied()) {
                snprintf(line, sizeof(line), "%s", L("代码补丁已写入"));
            } else if (s.writes > 0 && s.fails == 0) {
                snprintf(line, sizeof(line), L("写入 %llu 次 · 目标 %llx · 值 %llx"),
                         (unsigned long long)s.writes, (unsigned long long)s.addr,
                         (unsigned long long)s.val);
            } else if (s.fails > 0) {
                snprintf(line, sizeof(line), L("失败 %llu 次（地址未解析/不可写）· 末次 %llx"),
                         (unsigned long long)s.fails, (unsigned long long)s.addr);
                bad = true;
            } else {
                snprintf(line, sizeof(line), "%s", L("未开启"));
            }
            addRow(name, line, std::string(), -1, bad, true, false);
        }
        if (e.count == 0)
            addRow(L("没有金手指项目"), std::string(), std::string(), -1, false, true, false);
    }

    void onAction(int) override {}

    void onBack() override { tsl::changeTo<ListGui>(); }
};
static u64 sfUiMs() {
    static const u64 f = armGetSystemTickFreq();
    static const u64 t0 = armGetSystemTick();
    return f ? ((armGetSystemTick() - t0) * 1000ull) / f : 0;
}
static u64 g_tnxPanelTid = 0;
static int g_tnxPanelSpecial = 0; // 0 group, -1 tools, -2 settings
static std::string g_tnxPanelGroup;

tsl::elm::Element* ListGui::createUI() {
    Engine& e = Engine::get();
    e.loadCheats();
    m_msg.clear();
    m_msgUntil = 0;
    if (!g_ce.message.empty()) {
        m_msg = g_ce.message;
        m_msgUntil = sfUiMs() + 5000;
    }
    m_tab = 0;
    m_selected = 0;
    m_scroll = m_scrollTarget = 0;
    m_tabScroll = m_tabScrollTarget = 0;
    refreshView();
    return new TnxPanelElement(this);
}

void ListGui::rebuildTabs() {
    m_tabs.clear();
    for (const RowView& rv : m_rows) {
        bool seen = false;
        for (const Tab& t : m_tabs) {
            if (t.kind == 0 && t.title == rv.group) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            Tab t;
            t.kind = 0;
            t.title = rv.group.empty() ? L("其他") : rv.group;
            m_tabs.push_back(t);
        }
    }
    if (m_tabs.empty()) {
        Tab t;
        t.kind = 0;
        t.title = L("金手指");
        m_tabs.push_back(t);
    }
    Tab tools;
    tools.kind = 1;
    tools.title = L("工具");
    m_tabs.push_back(tools);
    Tab settings;
    settings.kind = 2;
    settings.title = L("设置");
    m_tabs.push_back(settings);
}

void ListGui::refreshView() {
    Engine& e = Engine::get();
    int oldKind = -1;
    std::string oldTitle;
    if (m_tab >= 0 && m_tab < (int)m_tabs.size()) {
        oldKind = m_tabs[m_tab].kind;
        oldTitle = m_tabs[m_tab].title;
    }

    m_rows.clear();
    std::vector<SfSlot> slots;
    bool slotsLoaded = false;
    for (int i = 0; i < e.count && i < (int)e.names.size(); i++) {
        RowView rv;
        rv.entry = i;
        rv.kind = i < (int)e.kinds.size() ? (int)e.kinds[i] : -1;
        rv.name = e.names[i];
        rv.enabled = i < (int)e.enabled.size() && e.enabled[i] != 0;
        if (rv.kind == 2) {
            rv.tnx = true;
            if (i < (int)e.tnxMeta.size() && e.tnxMeta[i].valid) {
                const TnxMeta& tm = e.tnxMeta[i];
                rv.metaValid = true;
                rv.group = tm.group;
                rv.note = tm.note;
                for (const TnxValueMeta& vm : tm.values) {
                    DefVal d;
                    d.name = vm.name;
                    d.type = vm.type;
                    d.defBits = vm.defBits;
                    d.presets = vm.presets;
                    rv.defs.push_back(d);
                }
            }
        } else if (rv.kind == 1) {
            if (!slotsLoaded) {
                sfLoadAllSlots(e.contentTid, slots);
                slotsLoaded = true;
            }
            size_t si = 0;
            int bi = -1;
            if (sfFindInSlots(slots, rv.name, si, bi) && !slots[si].blocks[bi].g.rows.empty()) {
                const SfGroup& grp = slots[si].blocks[bi].g;
                rv.group = grp.name;
                rv.ceValue = true;
                rv.ceType = grp.rows.front().type;
                rv.ceBits = grp.rows.front().value;
            }
        } else if (rv.kind == 0) {
            if (!slotsLoaded) {
                sfLoadAllSlots(e.contentTid, slots);
                slotsLoaded = true;
            }
            size_t si = 0;
            int bi = -1;
            if (sfFindInSlots(slots, rv.name, si, bi))
                rv.group = slots[si].blocks[bi].g.name;
        }
        if (rv.group.empty())
            rv.group = L("其他");
        m_rows.push_back(std::move(rv));
    }
    rebuildTabs();

    u64 curTid = e.contentTid ? e.contentTid : e.tid;
    bool sameGame = (g_tnxPanelTid == curTid && curTid != 0);
    int pick = -1;
    if (oldKind >= 0) {
        if (oldKind == 1) {
            for (int t = 0; t < (int)m_tabs.size(); t++)
                if (m_tabs[t].kind == 1) { pick = t; break; }
        } else if (oldKind == 2) {
            for (int t = 0; t < (int)m_tabs.size(); t++)
                if (m_tabs[t].kind == 2) { pick = t; break; }
        } else {
            for (int t = 0; t < (int)m_tabs.size(); t++)
                if (m_tabs[t].kind == 0 && m_tabs[t].title == oldTitle) { pick = t; break; }
        }
    }
    if (pick < 0 && sameGame) {
        if (g_tnxPanelSpecial == -1) {
            for (int t = 0; t < (int)m_tabs.size(); t++)
                if (m_tabs[t].kind == 1) { pick = t; break; }
        } else if (g_tnxPanelSpecial == -2) {
            for (int t = 0; t < (int)m_tabs.size(); t++)
                if (m_tabs[t].kind == 2) { pick = t; break; }
        } else {
            for (int t = 0; t < (int)m_tabs.size(); t++)
                if (m_tabs[t].kind == 0 && m_tabs[t].title == g_tnxPanelGroup) { pick = t; break; }
        }
    }
    if (pick < 0)
        pick = 0;
    m_tab = pick;
    m_selected = 0;
    m_scroll = m_scrollTarget = 0;
    m_view.clear();
    if (m_tabs[m_tab].kind == 0) {
        for (int i = 0; i < (int)m_rows.size(); i++) {
            if (m_rows[i].group == m_tabs[m_tab].title)
                m_view.push_back(i);
        }
    }
    g_tnxPanelTid = curTid;
    if (m_tabs[m_tab].kind == 0) {
        g_tnxPanelSpecial = 0;
        g_tnxPanelGroup = m_tabs[m_tab].title;
    } else {
        g_tnxPanelSpecial = m_tabs[m_tab].kind == 1 ? -1 : -2;
        g_tnxPanelGroup.clear();
    }
    ensureTabLoaded();
}

void ListGui::fillRow(RowView& rv) {
    if (rv.loaded)
        return;
    rv.loaded = true;
    Engine& e = Engine::get();
    rv.error = false;
    if (rv.kind == 2 && rv.tnx) {
        int vc = 0, ac = 0, ec = 0;
        bool applied = false;
        u64 la = 0;
        u32 okN = 0, failN = 0;
        const bool info = e.linkOk && e.tnxInfo(rv.entry, vc, ac, applied, ec, la, okN, failN);
        const char* base = rv.note.empty() ? L("TalNX2 金手指") : rv.note.c_str();
        char b[160];
        if (info) {
            if (ec) {
                rv.error = true;
                snprintf(b, sizeof(b), "%s%s", L("失败："), sfTnxErrText(ec));
                rv.sub = b;
            } else if (applied) {
                snprintf(b, sizeof(b), "%s · %s %d %s", base, L("已应用"), ac, L("条动作"));
                rv.sub = b;
            } else {
                rv.sub = base;
            }
        } else {
            rv.sub = base;
        }
        rv.vals.clear();
        if (rv.metaValid) {
            for (int vi = 0; vi < (int)rv.defs.size(); vi++) {
                const DefVal& d = rv.defs[vi];
                int vt = d.type;
                u64 vb = d.defBits;
                if (!(info && vi < vc && e.tnxValGet(rv.entry, vi, vt, vb))) {
                    vt = d.type;
                    vb = d.defBits;
                }
                ValView vv;
                vv.name = d.name;
                vv.ct = sfTnxCeType(vt);
                vv.bits = vb;
                vv.valIdx = vi;
                vv.shown = ceShort(vb, vv.ct);
                rv.vals.push_back(std::move(vv));
            }
        }
        return;
    }
    if (rv.kind == 1) {
        rv.sub = rv.ceValue ? L("CE 金手指 · 可改值") : L("CE 金手指");
        rv.vals.clear();
        if (rv.ceValue) {
            ValView vv;
            vv.name = L("锁定值");
            vv.ct = rv.ceType;
            vv.bits = rv.ceBits;
            vv.valIdx = -1;
            vv.shown = ceShort(rv.ceBits, rv.ceType);
            rv.vals.push_back(std::move(vv));
        }
        return;
    }
    rv.vals.clear();
    if (rv.kind == 0)
        rv.sub = L("原生代码金手指");
    else if (rv.kind == -1)
        rv.sub = L("空金手指");
    else
        rv.sub = "";
}

void ListGui::ensureTabLoaded() {
    if (m_tab < 0 || m_tab >= (int)m_tabs.size() || m_tabs[m_tab].kind != 0)
        return;
    for (int idx : m_view) {
        if (idx >= 0 && idx < (int)m_rows.size())
            fillRow(m_rows[idx]);
    }
}

void ListGui::selectTab(int idx) {
    if (m_tabs.empty())
        return;
    if (idx < 0)
        idx = (int)m_tabs.size() - 1;
    if (idx >= (int)m_tabs.size())
        idx = 0;
    if (idx == m_tab)
        return;
    m_tab = idx;
    m_selected = 0;
    m_scroll = m_scrollTarget = 0;
    m_view.clear();
    if (m_tabs[m_tab].kind == 0) {
        for (int i = 0; i < (int)m_rows.size(); i++)
            if (m_rows[i].group == m_tabs[m_tab].title)
                m_view.push_back(i);
    }
    if (m_tabs[m_tab].kind == 0) {
        g_tnxPanelSpecial = 0;
        g_tnxPanelGroup = m_tabs[m_tab].title;
    } else {
        g_tnxPanelSpecial = m_tabs[m_tab].kind == 1 ? -1 : -2;
        g_tnxPanelGroup.clear();
    }
    ensureTabLoaded();
}

int ListGui::pageCount() const {
    if (m_tab < 0 || m_tab >= (int)m_tabs.size())
        return 0;
    const int kind = m_tabs[m_tab].kind;
    if (kind == 0)
        return m_view.empty() ? 1 : (int)m_view.size();
    if (kind == 1)
        return kToolCount;
    return kSettingCount;
}

s32 ListGui::itemHeight(int item) const {
    if (m_tab < 0 || m_tab >= (int)m_tabs.size())
        return 58;
    if (m_tabs[m_tab].kind != 0)
        return 58;
    if (m_view.empty())
        return 72;
    if (item < 0 || item >= (int)m_view.size())
        return 58;
    const RowView& rv = m_rows[m_view[item]];
    s32 h = 10 + 24 + 10;
    if (!rv.sub.empty())
        h += 17;
    if (!rv.vals.empty())
        h += 4 + (s32)rv.vals.size() * 30;
    return h;
}

void ListGui::ensureSelectedVisible() {
    if (m_selected < 0 || m_selected >= (int)m_itemY.size())
        return;
    s32 last = m_itemY.back() + m_itemH.back();
    s32 maxS = last - kContentBottom;
    if (maxS < 0)
        maxS = 0;
    s32 top = m_itemY[m_selected];
    s32 bottom = top + m_itemH[m_selected];
    if (top < (s32)m_scrollTarget + kContentTop)
        m_scrollTarget = (float)(top - kContentTop);
    else if (bottom > (s32)m_scrollTarget + kContentBottom)
        m_scrollTarget = (float)(bottom - kContentBottom);
    if (m_scrollTarget < 0)
        m_scrollTarget = 0;
    if (m_scrollTarget > maxS)
        m_scrollTarget = (float)maxS;
}

void ListGui::moveSelection(int dir) {
    int n = pageCount();
    if (n < 1)
        return;
    m_selected += dir;
    if (m_selected < 0)
        m_selected = n - 1;
    if (m_selected >= n)
        m_selected = 0;
    ensureSelectedVisible();
}

void ListGui::toggleRow(int rowIdx) {
    if (rowIdx < 0 || rowIdx >= (int)m_rows.size())
        return;
    RowView& rv = m_rows[rowIdx];
    Engine& e = Engine::get();
    const bool on = !rv.enabled;
    e.toggle(rv.entry, on);
    if (rv.entry < (int)e.enabled.size())
        rv.enabled = e.enabled[rv.entry] != 0;
    else
        rv.enabled = on;
    if (rv.tnx) {
        rv.loaded = false;
        fillRow(rv);
    }
}

void ListGui::openValueEditor(int rowIdx, int valIdx) {
    if (rowIdx < 0 || rowIdx >= (int)m_rows.size())
        return;
    RowView& rv = m_rows[rowIdx];
    if (valIdx < 0 || valIdx >= (int)rv.vals.size())
        return;
    const ValView& vv = rv.vals[valIdx];
    g_ce.keypadReturn = 1;
    if (rv.tnx) {
        g_ce.cheatEntry = rv.entry;
        g_ce.cheatName = rv.name;
        g_ce.cheatValIdx = vv.valIdx;
        g_ce.keypadTarget = 5;
        g_ce.keypadType = vv.ct;
        g_ce.input = ceInputText(vv.bits, vv.ct);
        g_ce.keypadTitle = std::string(L("设置数值")) + " · " + vv.name;
    } else if (rv.kind == 1) {
        g_ce.cheatName = rv.name;
        g_ce.keypadTarget = 4;
        g_ce.keypadType = rv.ceType;
        g_ce.input = ceInputText(rv.ceBits, rv.ceType);
        g_ce.keypadTitle = std::string(L("设置数值")) + " · " + rv.name;
    } else {
        return;
    }
    g_ce.message.clear();
    g_ce.kpRow = 0;
    g_ce.kpCol = 0;
    tsl::changeTo<KeypadGui>();
}

void ListGui::toolAction(int id) {
    g_ce.keypadReturn = 0;
    switch (id) {
    case 0:
        tsl::changeTo<CeGui>();
        break;
    case 1:
        g_ce.message.clear();
        tsl::changeTo<CheatPickGui>();
        break;
    case 2:
        tsl::changeTo<StatusGui>();
        break;
    case 3:
        Engine::get().loadCheats(true);
        g_ce.message = L("已重新读取金手指文件");
        m_msg = g_ce.message;
        m_msgUntil = sfUiMs() + 4000;
        refreshView();
        break;
    default:
        break;
    }
}

void ListGui::settingAction(int id) {
    if (id == 0) {
        nx2i18n::g_lang = nx2i18n::g_lang == nx2i18n::LangEn ? nx2i18n::LangZh : nx2i18n::LangEn;
        saveLangSetting();
        logLine("ovl: ui lang switched to %s",
                nx2i18n::g_lang == nx2i18n::LangEn ? "en" : "zh");
        refreshView();
    } else if (id == 3) {
        tsl::Overlay::get()->close();
    }
}

void ListGui::activateHit(const Hit& h) {
    switch (h.kind) {
    case 1: {
        for (int i = 0; i < (int)m_view.size(); i++) {
            if (m_view[i] == h.a) {
                m_selected = i;
                break;
            }
        }
        toggleRow(h.a);
        break;
    }
    case 2: {
        for (int i = 0; i < (int)m_view.size(); i++) {
            if (m_view[i] == h.a) {
                m_selected = i;
                break;
            }
        }
        openValueEditor(h.a, h.b);
        break;
    }
    case 3:
        selectTab(h.a);
        break;
    case 4:
        tsl::Overlay::get()->close();
        break;
    case 5:
        m_selected = h.a;
        toolAction(h.a);
        break;
    case 6:
        m_selected = h.a;
        settingAction(h.a);
        break;
    default:
        break;
    }
}

void ListGui::drawPanel(tsl::gfx::Renderer* r) {
    using FC = tsl::FullColor;
    const FC panelCol(15, 18, 27, 226);
    const FC edgeCol(255, 255, 255, 60);
    const FC cardCol(255, 255, 255, 18);
    const FC chosenCol(58, 122, 246, 92);
    const FC heldCol(58, 122, 246, 150);
    const FC accent(96, 158, 255, 255);
    const FC dim(200, 208, 224, 205);
    const FC text(255, 255, 255, 255);
    const FC good(98, 220, 140, 255);
    const FC bad(255, 138, 120, 255);
    const FC lineCol(255, 255, 255, 30);
    const FC fieldCol(0, 0, 0, 110);

    if (m_tab < 0 || m_tab >= (int)m_tabs.size())
        return;
    m_hits.clear();
    // The panel element replaces OverlayFrame, so it owns the transparent clear:
    // everything outside the rounded panel shows the game underneath.
    r->clearScreen();

    // ---- separate title bar (TalNX2 BarHeight / PanelRadius) ----
    r->drawRoundedRect(kPanelX, kBarY, kPanelW, kBarH, 16, edgeCol);
    r->drawGradientRect(kPanelX + 1, kBarY + 1, kPanelW - 2, kBarH - 2, 15,
                        FC(30, 72, 140, 248), FC(18, 42, 86, 248));
    r->drawString("NX2-Cheat", false, kCX, r->getVerticalCenterBaseline(kBarY, kBarH, 21), 21, text);
    char ver[32];
    snprintf(ver, sizeof(ver), "v%s", APP_VERSION);
    {
        const s32 vw = r->getTextDimensions(ver, false, 11).first;
        r->drawString(ver, false, kPanelX + kPanelW - 12 - 54 - 10 - vw,
                      r->getVerticalCenterBaseline(kBarY, kBarH, 11), 11, FC(255, 255, 255, 190));
    }
    const s32 closeX = kPanelX + kPanelW - 12 - 54;
    const s32 closeY = kBarY + (kBarH - 26) / 2;
    r->drawRoundedRect(closeX, closeY, 54, 26, 13, FC(255, 255, 255, 42));
    {
        std::string cl = std::string("B  ") + L("关闭");
        const s32 tw = r->getTextDimensions(cl, false, 12).first;
        r->drawString(cl, false, closeX + (54 - tw) / 2,
                      r->getVerticalCenterBaseline(closeY, 26, 12), 12, text);
    }
    m_hits.push_back({4, 0, 0, closeX, closeY, 54, 26});

    // ---- main glass panel ----
    r->drawRoundedRect(kPanelX, kPanelY, kPanelW, kPanelH, 18, edgeCol);
    r->drawRoundedRect(kPanelX + 1, kPanelY + 1, kPanelW - 2, kPanelH - 2, 17, panelCol);

    Engine& e = Engine::get();
    int onCount = 0;
    for (u8 v : e.enabled)
        onCount += v ? 1 : 0;

    // ---- info / status ----
    r->drawCircle(kCX + 6, 88, 4, true, e.linkOk ? good : bad);
    {
        char l1[128];
        if (e.linkOk)
            snprintf(l1, sizeof(l1), "%s · v%u", L("内存助手已连接"), e.helperVersion);
        else
            snprintf(l1, sizeof(l1), "%s · 0x%x", L("内存助手未连接"), e.lastError);
        r->drawString(l1, false, kCX + 16, r->getVerticalCenterBaseline(77, 22, 14), 14,
                      e.linkOk ? good : bad);
        char tid[64];
        if (e.contentTid)
            snprintf(tid, sizeof(tid), "%016llx", (unsigned long long)e.contentTid);
        else
            snprintf(tid, sizeof(tid), "%s", L("未识别内容"));
        const s32 tw = r->getTextDimensions(tid, false, 11).first;
        r->drawString(tid, false, kCX + kCW - tw, r->getVerticalCenterBaseline(77, 22, 11), 11,
                      FC(255, 255, 255, 150));
    }
    {
        const bool showMsg = !m_msg.empty() && (m_msgUntil == 0 || sfUiMs() < m_msgUntil);
        if (showMsg) {
            std::string m = ceFitText(r, m_msg, 12, kCW);
            r->drawString(m, false, kCX, r->getVerticalCenterBaseline(99, 19, 12), 12, accent);
        } else {
            char l2[128];
            snprintf(l2, sizeof(l2), L("金手指 %d 项 · 已开启 %d 项"), e.count, onCount);
            r->drawString(l2, false, kCX, r->getVerticalCenterBaseline(99, 19, 12), 12, dim);
            if (!e.sourceLabel.empty()) {
                const std::string src = ceFitText(r, e.sourceLabel, 11, 170);
                const s32 tw = r->getTextDimensions(src, false, 11).first;
                r->drawString(src, false, kCX + kCW - tw, r->getVerticalCenterBaseline(99, 19, 11),
                              11, FC(255, 255, 255, 150));
            }
        }
    }
    r->drawRect(kCX, 124, kCW, 1, lineCol);

    // ---- scrollable tab pills ----
    {
        struct TInfo { s32 x = 0, w = 0; };
        std::vector<TInfo> infos(m_tabs.size());
        s32 acc = 0;
        s32 selX = 0, selW = 0;
        for (int i = 0; i < (int)m_tabs.size(); i++) {
            const s32 tw = r->getTextDimensions(m_tabs[i].title, false, 13).first + 22;
            infos[i].x = acc;
            infos[i].w = tw;
            if (i == m_tab) {
                selX = acc;
                selW = tw;
            }
            acc += tw + 6;
        }
        m_tabTotalW = (float)(acc > 6 ? acc - 6 : acc);
        const float maxT = m_tabTotalW > (float)kCW ? m_tabTotalW - (float)kCW : 0.f;
        if (!m_tabDragging) {
            if (selX - 8 < (s32)m_tabScrollTarget)
                m_tabScrollTarget = (float)std::max(0, selX - 8);
            else if (selX + selW + 8 > (s32)m_tabScrollTarget + kCW)
                m_tabScrollTarget = (float)(selX + selW + 8 - kCW);
            if (m_tabScrollTarget < 0)
                m_tabScrollTarget = 0;
            if (m_tabScrollTarget > maxT)
                m_tabScrollTarget = maxT;
        }
        m_tabScroll += (m_tabScrollTarget - m_tabScroll) * 0.35f;
        if (m_tabScroll < 0)
            m_tabScroll = 0;
        if (m_tabScroll > maxT)
            m_tabScroll = maxT;

        r->enableScissoring(kCX, kTabY, kCW, kTabH);
        for (int i = 0; i < (int)m_tabs.size(); i++) {
            const s32 tx = kCX + infos[i].x - (s32)m_tabScroll;
            const s32 tw = infos[i].w;
            if (tx + tw < kCX || tx > kCX + kCW)
                continue;
            const bool sel = (i == m_tab);
            r->drawRoundedRect(tx, kTabY, tw, kTabH, 14,
                               sel ? FC(58, 122, 246, 235) : FC(255, 255, 255, 22));
            r->drawString(m_tabs[i].title, false, tx + 11,
                          r->getVerticalCenterBaseline(kTabY, kTabH, 13), 13,
                          sel ? text : dim);
            s32 hx0 = std::max(tx, kCX);
            s32 hx1 = std::min(tx + tw, kCX + kCW);
            if (hx1 > hx0)
                m_hits.push_back({3, i, 0, hx0, kTabY, hx1 - hx0, kTabH});
        }
        r->disableScissoring();
    }
    r->drawRect(kCX, 164, kCW, 1, lineCol);

    // ---- content layout ----
    const int n = pageCount();
    if (m_selected >= n)
        m_selected = n > 0 ? n - 1 : 0;
    if (m_selected < 0)
        m_selected = 0;

    m_itemY.assign(n, 0);
    m_itemH.assign(n, 0);
    s32 totalH = 0;
    for (int i = 0; i < n; i++) {
        m_itemH[i] = itemHeight(i);
        m_itemY[i] = kContentTop + totalH;
        totalH += m_itemH[i] + (i + 1 < n ? kCardGap : 0);
    }
    m_contentH = (float)totalH;
    s32 maxS = totalH - kContentH;
    if (maxS < 0)
        maxS = 0;
    if (m_scrollTarget < 0)
        m_scrollTarget = 0;
    if (m_scrollTarget > maxS)
        m_scrollTarget = (float)maxS;
    if (!m_dragging) {
        const float d = m_scrollTarget - m_scroll;
        if (d > 0.3f || d < -0.3f)
            m_scroll += d * 0.35f;
        else
            m_scroll = m_scrollTarget;
    }
    if (m_scroll < 0)
        m_scroll = 0;
    if (m_scroll > maxS)
        m_scroll = (float)maxS;

    auto addVisibleHit = [&](Hit h) {
        s32 y0 = std::max(h.y, kContentTop);
        s32 y1 = std::min(h.y + h.h, kContentBottom);
        if (y1 - y0 < 1)
            return;
        h.y = y0;
        h.h = y1 - y0;
        m_hits.push_back(h);
    };

    r->enableScissoring(kCX, kContentTop, kCW, kContentH);
    const bool emptyGroup = (m_tabs[m_tab].kind == 0 && m_view.empty());
    for (int item = 0; item < n; item++) {
        const s32 y = (s32)(m_itemY[item] - m_scroll);
        const s32 h = m_itemH[item];
        if (y + h < kContentTop - 2 || y > kContentBottom + 2)
            continue;
        const bool active = (item == m_selected);
        if (m_tabs[m_tab].kind == 0) {
            if (emptyGroup) {
                r->drawRoundedRect(kCX, y, kCW, h, 10, cardCol);
                const char* t = L("没有金手指项目");
                const char* s = L("将 .tnx / .sfce / .txt 放入 sdmc:/switch/sfcheat/cheats/<内容TID>/");
                r->drawString(t, false, kCX + 12, r->getVerticalCenterBaseline(y + 8, 24, 16),
                              16, text);
                std::string sub = ceFitText(r, s, 12, kCW - 24);
                r->drawString(sub, false, kCX + 12, r->getVerticalCenterBaseline(y + 34, 20, 12),
                              12, dim);
                continue;
            }
            const int rowIdx = m_view[item];
            RowView& rv = m_rows[rowIdx];
            const bool pressed = (m_downHitKind == 1 && m_downHitA == rowIdx) ||
                                 (m_downHitKind == 2 && m_downHitA == rowIdx);
            if (active)
                r->drawRoundedRect(kCX - 1, y - 1, kCW + 2, h + 2, 11, FC(96, 158, 255, 190));
            r->drawRoundedRect(kCX, y, kCW, h, 10,
                               active ? chosenCol : (pressed ? heldCol : cardCol));
            addVisibleHit({1, rowIdx, 0, kCX, y, kCW, h});

            s32 ty = y + 10;
            std::string title = ceFitText(r, rv.name, 16, kCW - 12 - 12 - 50);
            r->drawString(title, false, kCX + 12, r->getVerticalCenterBaseline(ty, 24, 16),
                          16, text);
            const s32 swX = kCX + kCW - 12 - 42;
            const s32 swY = ty + (24 - 22) / 2;
            r->drawRoundedRect(swX, swY, 42, 22, 11,
                               rv.enabled ? accent : FC(255, 255, 255, 46));
            r->drawCircle(rv.enabled ? swX + 42 - 11 : swX + 11, swY + 11, 8, true, text);

            s32 cy = ty + 24;
            if (!rv.sub.empty()) {
                std::string sub = ceFitText(r, rv.sub, 12, kCW - 24);
                r->drawString(sub, false, kCX + 12, r->getVerticalCenterBaseline(cy, 17, 12),
                              12, rv.error ? bad : dim);
                cy += 17;
            }
            if (!rv.vals.empty()) {
                cy += 4;
                for (int vi = 0; vi < (int)rv.vals.size(); vi++) {
                    const ValView& vv = rv.vals[vi];
                    const s32 ry = cy + vi * 30;
                    const s32 fx = kCX + kCW - 12 - 112;
                    const s32 fy = ry;
                    const s32 fw = 112, fh = 26;
                    std::string lbl = ceFitText(r, vv.name, 13, fw - 30);
                    r->drawString(lbl, false, kCX + 12,
                                  r->getVerticalCenterBaseline(ry, 26, 13), 13, dim);
                    r->drawRoundedRect(fx, fy, fw, fh, 7, fieldCol);
                    std::string shown = ceFitText(r, vv.shown, 14, fw - 22);
                    const s32 tw = r->getTextDimensions(shown, false, 14).first;
                    r->drawString(shown, false, fx + fw - 10 - tw,
                                  r->getVerticalCenterBaseline(fy, fh, 14), 14, text);
                    addVisibleHit({2, rowIdx, vi, fx, fy, fw, fh});
                }
            }
        } else if (m_tabs[m_tab].kind == 1) {
            const char* titles[kToolCount] = {
                L("CE 内存工具"), L("调整金手指数值"), L("写入状态"), L("重新读取金手指文件")};
            const char* subs[kToolCount] = {
                L("扫描 / 监视 / 锁定 / 指针扫描"), L("修改 CE / TNX 金手指数值与名称"),
                L("查看每项金手指实时写入结果"), L("重新载入当前目录金手指")};
            std::string sub4 = subs[3];
            if (!e.sourceLabel.empty())
                sub4 += " · " + e.sourceLabel;
            if (active)
                r->drawRoundedRect(kCX - 1, y - 1, kCW + 2, h + 2, 11, FC(96, 158, 255, 190));
            r->drawRoundedRect(kCX, y, kCW, h, 10, active ? chosenCol : cardCol);
            addVisibleHit({5, item, 0, kCX, y, kCW, h});
            r->drawString(titles[item], false, kCX + 12,
                          r->getVerticalCenterBaseline(y + 8, 24, 16), 16, text);
            std::string sub = ceFitText(r, item == 3 ? sub4 : subs[item], 12, kCW - 24 - 16);
            r->drawString(sub, false, kCX + 12, r->getVerticalCenterBaseline(y + 32, 18, 12),
                          12, dim);
            const char* chev = ">";
            const s32 cw = r->getTextDimensions(chev, false, 18).first;
            r->drawString(chev, false, kCX + kCW - 12 - cw,
                          r->getVerticalCenterBaseline(y, h, 18), 18, accent);
        } else {
            char up[64];
            snprintf(up, sizeof(up), "NX2-Cheat v%s", APP_VERSION);
            std::string title;
            if (item == 0) title = L("语言");
            else if (item == 1) title = up;
            else if (item == 2) title = L("致谢");
            else title = L("关闭弹出层");
            const char* subs[kSettingCount] = {
                L("界面语言，切换后立即生效"), L("独立 Overlay · 通用金手指 / TalNX2 .tnx"),
                "libultrahand · nx-ovlloader · kaiHEN · libnx · libounce · Atmosphère",
                L("按 B 或点右上角关闭")};
            if (active)
                r->drawRoundedRect(kCX - 1, y - 1, kCW + 2, h + 2, 11, FC(96, 158, 255, 190));
            r->drawRoundedRect(kCX, y, kCW, h, 10, active ? chosenCol : cardCol);
            if (item == 0 || item == 3)
                addVisibleHit({6, item, 0, kCX, y, kCW, h});
            const s32 maxTW = kCW - 24 - (item == 0 ? 76 : 0);
            r->drawString(ceFitText(r, title, 16, maxTW), false, kCX + 12,
                          r->getVerticalCenterBaseline(y + 8, 24, 16), 16, text);
            std::string sub = ceFitText(r, subs[item], 12, maxTW);
            r->drawString(sub, false, kCX + 12, r->getVerticalCenterBaseline(y + 32, 18, 12),
                          12, dim);
            if (item == 0) {
                const char* lab = nx2i18n::langLabel(nx2i18n::g_lang);
                const s32 lw = r->getTextDimensions(lab, false, 13).first;
                const s32 pw = lw + 24;
                const s32 px = kCX + kCW - 12 - pw;
                const s32 py = y + (h - 26) / 2;
                r->drawRoundedRect(px, py, pw, 26, 13, FC(255, 255, 255, 28));
                r->drawString(lab, false, px + 12, r->getVerticalCenterBaseline(py, 26, 13),
                              13, text);
            }
        }
    }
    r->disableScissoring();

    // ---- footer hints ----
    r->drawRect(kCX, 666, kCW, 1, lineCol);
    {
        const std::string left = std::string("[A] ") + L("选择") + "  [B] " + L("关闭") +
                                 "  [X] " + L("刷新");
        r->drawString(left, false, kCX, r->getVerticalCenterBaseline(668, 42, 12), 12, dim);
        const std::string right = std::string("L/R ") + L("标签");
        const s32 tw = r->getTextDimensions(right, false, 12).first;
        r->drawString(right, false, kCX + kCW - tw, r->getVerticalCenterBaseline(668, 42, 12),
                      12, dim);
    }
}

bool ListGui::handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                          HidAnalogStickState analogStickL, HidAnalogStickState analogStickR) {
    (void)keysHeld;
    (void)analogStickL;
    (void)analogStickR;

    auto hitTest = [&](s32 x, s32 y, Hit& out) -> bool {
        for (int i = (int)m_hits.size() - 1; i >= 0; i--) {
            const Hit& h = m_hits[i];
            if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) {
                out = h;
                return true;
            }
        }
        return false;
    };

    if (keysDown & HidNpadButton_B) {
        tsl::Overlay::get()->close();
        return true;
    }
    if (keysDown & HidNpadButton_X) {
        toolAction(3);
        return true;
    }
    if (keysDown & HidNpadButton_L) {
        selectTab(m_tab - 1);
        return true;
    }
    if (keysDown & HidNpadButton_R) {
        selectTab(m_tab + 1);
        return true;
    }
    if (keysDown & HidNpadButton_Up) {
        moveSelection(-1);
        return true;
    }
    if (keysDown & HidNpadButton_Down) {
        moveSelection(1);
        return true;
    }
    if (keysDown & HidNpadButton_A) {
        const int tk = (m_tab >= 0 && m_tab < (int)m_tabs.size()) ? m_tabs[m_tab].kind : 0;
        if (tk == 0) {
            const RowView* rv = selectedRow();
            if (rv) {
                for (int i = 0; i < (int)m_view.size(); i++) {
                    if (m_view[i] == rv->entry) {
                        toggleRow(m_view[i]);
                        break;
                    }
                }
            }
        } else if (tk == 1) {
            toolAction(m_selected);
        } else {
            settingAction(m_selected);
        }
        return true;
    }

    // Right-aligned layer: raw touch is in 1280x720 screen space; subtract the
    // layer edge so hit-testing stays in this 448x720 frame's local coordinates.
    const s32 localTouchX = (s32)touchPos.x - (s32)ult::layerEdge;
    const s32 localTouchY = (s32)touchPos.y;
    const bool touching = (touchPos.x != 0 || touchPos.y != 0) &&
                          localTouchX >= 0 && localTouchX < 448;
    if (!touching) {
        if (m_touchDown) {
            const bool dragged = m_dragging || m_tabDragging;
            const s32 tx = m_downX, ty = m_downY;
            m_touchDown = false;
            m_dragging = false;
            m_tabDragging = false;
            m_downHitKind = 0;
            if (!dragged) {
                Hit h;
                if (hitTest(tx, ty, h))
                    activateHit(h);
            }
        }
        return false;
    }

    const s32 tx = localTouchX, ty = localTouchY;
    if (!m_touchDown) {
        m_touchDown = true;
        m_dragging = false;
        m_tabDragging = false;
        m_downX = m_lastX = tx;
        m_downY = m_lastY = ty;
        m_downHitKind = 0;
        m_downHitA = m_downHitB = 0;
        Hit h;
        if (hitTest(tx, ty, h)) {
            m_downHitKind = h.kind;
            m_downHitA = h.a;
            m_downHitB = h.b;
        }
        if (ty >= kTabY && ty <= kTabY + kTabH)
            m_tabDragStartScroll = m_tabScrollTarget;
        else
            m_dragStartScroll = m_scrollTarget;
    } else {
        const s32 dx = tx - m_downX;
        const s32 dy = ty - m_downY;
        m_lastX = tx;
        m_lastY = ty;
        if (m_downY >= kTabY && m_downY <= kTabY + kTabH) {
            if (!m_tabDragging && (dx > 8 || dx < -8))
                m_tabDragging = true;
            if (m_tabDragging) {
                const float maxT = m_tabTotalW > (float)kCW ? m_tabTotalW - (float)kCW : 0.f;
                m_tabScrollTarget = m_tabDragStartScroll - (float)dx;
                if (m_tabScrollTarget < 0)
                    m_tabScrollTarget = 0;
                if (m_tabScrollTarget > maxT)
                    m_tabScrollTarget = maxT;
                m_tabScroll = m_tabScrollTarget;
                m_downHitKind = 0;
            }
        } else if (m_downY >= kContentTop && m_downY <= kContentBottom) {
            if (!m_dragging && (dy > 10 || dy < -10 || dx > 12 || dx < -12))
                m_dragging = true;
            if (m_dragging) {
                float maxS = m_contentH - (float)kContentH;
                if (maxS < 0)
                    maxS = 0;
                m_scrollTarget = m_dragStartScroll - (float)dy;
                if (m_scrollTarget < 0)
                    m_scrollTarget = 0;
                if (m_scrollTarget > maxS)
                    m_scrollTarget = maxS;
                m_scroll = m_scrollTarget;
                m_downHitKind = 0;
            }
        }
    }
    return false;
}

const ListGui::RowView* ListGui::selectedRow() const {
    if (m_tab < 0 || m_tab >= (int)m_tabs.size() || m_tabs[m_tab].kind != 0)
        return nullptr;
    if (m_selected < 0 || m_selected >= (int)m_view.size())
        return nullptr;
    return &m_rows[m_view[m_selected]];
}

// ---------------------------------------------------------------------------
// v1.2.0 settings (UI language, zh / en)
// ---------------------------------------------------------------------------
class SettingsGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override {
        auto* frame = new tsl::elm::OverlayFrame(L("设置"), std::string("NX2-Cheat v" APP_VERSION));
        auto* list = new tsl::elm::List();

        auto* lang = new tsl::elm::ListItem(L("语言"));
        lang->setValue(nx2i18n::langLabel(nx2i18n::g_lang));
        lang->setClickListener([](u64 keys) {
            if (!(keys & HidNpadButton_A))
                return false;
            nx2i18n::g_lang =
                nx2i18n::g_lang == nx2i18n::LangEn ? nx2i18n::LangZh : nx2i18n::LangEn;
            saveLangSetting();
            logLine("ovl: ui lang switched to %s",
                    nx2i18n::g_lang == nx2i18n::LangEn ? "en" : "zh");
            tsl::changeTo<SettingsGui>();
            return true;
        });
        list->addItem(lang);
        list->addItem(new tsl::elm::ListItem(L("界面语言（切换后立即生效）")));

        auto* back = new tsl::elm::ListItem(L("返回"));
        back->setClickListener([](u64 keys) {
            if (!(keys & HidNpadButton_A))
                return false;
            if (Engine::gameRunning())
                tsl::changeTo<ListGui>();
            else
                tsl::changeTo<NoGameGui>();
            return true;
        });
        list->addItem(back);

        frame->setContent(list);
        return frame;
    }

    bool handleInput(u64 keysDown, u64 keysHeld, const HidTouchState& touchPos,
                     HidAnalogStickState analogStickL = {}, HidAnalogStickState analogStickR = {}) override {
        (void)keysHeld; (void)touchPos; (void)analogStickL; (void)analogStickR;
        if (keysDown & HidNpadButton_B) {
            if (Engine::gameRunning())
                tsl::changeTo<ListGui>();
            else
                tsl::changeTo<NoGameGui>();
            return true;
        }
        return false;
    }
};

void openSettingsGui() { tsl::changeTo<SettingsGui>(); }

// ---------------------------------------------------------------------------
// v12 pointer scan UI
// ---------------------------------------------------------------------------
static bool ceAddPtrWatch(Engine& e, int chainIdx, bool lock, int& slotOut, bool* reusedOut = nullptr) {
    slotOut = -1;
    if (reusedOut)
        *reusedOut = false;
    Engine::PtrChainInfo c;
    if (!e.ptrChain(chainIdx, c) || c.n < 1)
        return false;
    const int typeId = g_ce.ptrType;
    const int width = ceWidthForType(typeId);
    char nm[64];
    snprintf(nm, sizeof(nm), "Ptr-%08x", (unsigned)(c.resolved & 0xFFFFFFFFull));
    u64 val = 0;
    if (c.resolved)
        e.memReadCe(c.resolved, width, val);
    // v1.2.0: the same resolved address is only watched once; a second add
    // refreshes the existing entry instead of cloning it.
    const int dup = ceWatchSlotForAddr(c.resolved, typeId, true);
    if (dup >= 0) {
        if (!e.watchSet(dup, val, lock, true))
            return false;
        if (lock && c.resolved) {
            e.memWriteCe(c.resolved, width, val);
            u64 rb = 0;
            e.memReadCe(c.resolved, width, rb);
        }
        e.saveWatches();
        slotOut = dup;
        if (reusedOut)
            *reusedOut = true;
        logLine("ce: ptr watch reuse chain=%d slot=%d type=%d resolved=%016llx lock=%d", chainIdx, dup,
                typeId, (unsigned long long)c.resolved, lock ? 1 : 0);
        return true;
    }
    const int slot = e.watchAddChain(c.anchor_off, c.n, c.offs, typeId, val, lock, nm, true);
    if (slot < 0)
        return false;
    if (lock && c.resolved) {
        e.memWriteCe(c.resolved, width, val);
        u64 rb = 0;
        e.memReadCe(c.resolved, width, rb);
    }
    e.saveWatches();
    slotOut = slot;
    logLine("ce: ptr watch add chain=%d slot=%d type=%d depth=%d anchor=%llx resolved=%016llx lock=%d",
            chainIdx, slot, typeId, c.n, (unsigned long long)c.anchor_off,
            (unsigned long long)c.resolved, lock ? 1 : 0);
    return true;
}

class CePtrGui : public TnxListGui {
protected:
    void build() override {
        Engine& e = Engine::get();
        setTitle(L("指针扫描"));
        setSubtitle(g_ce.message.empty() ? std::string(L("CE 值 → 多级指针链")) : g_ce.message);
        char line[160];
        if (g_ce.ptrTarget) {
            snprintf(line, sizeof(line), L("目标地址 %016llx · 值类型 %s"), (unsigned long long)g_ce.ptrTarget,
                     ceTypeName(g_ce.ptrType).c_str());
            addRow(L("目标地址"), line, std::string(), -1, false, true, false);
u64 tv = 0;
            const bool readable = e.ceReady() &&
                                  e.memReadCe(g_ce.ptrTarget, ceWidthForType(g_ce.ptrType), tv);
            if (readable)
                snprintf(line, sizeof(line), L("可读，可扫描"));
            else
                snprintf(line, sizeof(line), L("目标地址当前不可读：游戏可能已重启，需重新搜索地址"));
            addRow(L("目标状态"), line, readable ? std::string(L("正常")) : std::string(L("失效")),
                   -1, !readable, true, false);
        } else {
            addRow(L("目标地址"), L("未选择"), std::string(), -1, false, true, false);
        }
        addRow(L("从扫描结果选择目标…"), std::string(), std::string(), 0);
        addRow(L("从监视项选择目标…"), std::string(), std::string(), 1);
        snprintf(line, sizeof(line), L("%d 层"), g_ce.ptrDepth);
        addRow(L("最大深度"), L("点按切换 1-5"), line, 2);
        snprintf(line, sizeof(line), "+0x%X", (unsigned)g_ce.ptrMaxOff);
        addRow(L("最大偏移"), L("点按切换"), line, 3);
        addRow(L("开始指针扫描"), g_ce.ptrTarget ? L("执行") : L("先选目标"), std::string(), 4);
        Engine::PtrStatus ps;
        if (e.ceReady())
            ps = e.ptrQuery();
        if (ps.chains > 0) {
            snprintf(line, sizeof(line), L("%d 条"), ps.chains);
            addRow(L("查看上次指针链结果"), std::string(), line, 5);
        }
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        if (id == 0) {
            if (!e.ceReady()) {
                g_ce.message = L("内存助手未连接");
                tsl::changeTo<CePtrGui>();
                return;
            }
            if (e.scanCount() == 0) {
                g_ce.message = L("还没有扫描结果（先做一次数值扫描）");
                tsl::changeTo<CePtrGui>();
                return;
            }
            g_ce.ptrPickWatch = false;
            g_ce.ptrPickPage = 0;
            g_ce.message.clear();
            tsl::changeTo<CePtrPickGui>();
        } else if (id == 1) {
            if (!e.ceReady()) {
                g_ce.message = L("内存助手未连接");
                tsl::changeTo<CePtrGui>();
                return;
            }
            if (e.watchCount() == 0) {
                g_ce.message = L("还没有监视项");
                tsl::changeTo<CePtrGui>();
                return;
            }
            g_ce.ptrPickWatch = true;
            g_ce.ptrPickPage = 0;
            g_ce.message.clear();
            tsl::changeTo<CePtrPickGui>();
        } else if (id == 2) {
            g_ce.ptrDepth = (g_ce.ptrDepth % 5) + 1;
            g_ce.message.clear();
            tsl::changeTo<CePtrGui>();
        } else if (id == 3) {
            static const u32 offs[] = {0x100, 0x400, 0x1000, 0x2000, 0x4000, 0x8000, 0x10000};
            int cur = 4;
            for (int i = 0; i < (int)(sizeof(offs) / sizeof(offs[0])); i++) {
                if (offs[i] == g_ce.ptrMaxOff) {
                    cur = i;
                    break;
                }
            }
            g_ce.ptrMaxOff = offs[(cur + 1) % (int)(sizeof(offs) / sizeof(offs[0]))];
            g_ce.message.clear();
            tsl::changeTo<CePtrGui>();
        } else if (id == 4) {
            if (!e.ceReady()) {
                g_ce.message = L("内存助手未连接");
                tsl::changeTo<CePtrGui>();
                return;
            }
            if (!g_ce.ptrTarget) {
                g_ce.message = L("请先选择扫描结果或监视项作为目标地址");
                tsl::changeTo<CePtrGui>();
                return;
            }
            {
                u64 tv = 0;
                if (!e.memReadCe(g_ce.ptrTarget, ceWidthForType(g_ce.ptrType), tv)) {
                    g_ce.message = L("目标地址当前不可读（游戏可能已重启），请重新搜索地址后再扫描");
                    tsl::changeTo<CePtrGui>();
                    return;
                }
            }
            g_ce.message.clear();
            if (!e.ptrStart(g_ce.ptrTarget, g_ce.ptrDepth, g_ce.ptrMaxOff)) {
                g_ce.message = L("指针扫描启动失败（目标地址无效或内存助手未就绪）");
                tsl::changeTo<CePtrGui>();
                return;
            }
            g_ce.ptrChainIdx = -1;
            g_ce.ptrPage = 0;
            g_ce.busyFrames = 0;
            g_ce.busySeq = 0;
            logLine("ce: ptr start target=%016llx type=%d depth=%d maxoff=0x%x",
                    (unsigned long long)g_ce.ptrTarget, g_ce.ptrType, g_ce.ptrDepth,
                    (unsigned)g_ce.ptrMaxOff);
            tsl::changeTo<CePtrBusyGui>();
        } else if (id == 5) {
            g_ce.ptrPage = 0;
            g_ce.message.clear();
            tsl::changeTo<CePtrResultsGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<CeGui>();
    }
};

class CePtrPickGui : public TnxListGui {
    struct Pick {
        u64 addr;
        int type;
    };
    std::vector<Pick> m_picks;

protected:
    void build() override {
        Engine& e = Engine::get();
        constexpr int kPerPage = 6;
        m_picks.clear();
        setTitle(L("选择指针目标"));
        setSubtitle(g_ce.message.empty() ? std::string(g_ce.ptrPickWatch ? L("来自监视项") : L("来自扫描结果"))
                                         : g_ce.message);
        if (!g_ce.ptrPickWatch) {
            const u32 total = e.ceReady() ? e.scanCount() : 0;
            const u32 pages = total == 0 ? 1 : (total + kPerPage - 1) / kPerPage;
            if (g_ce.ptrPickPage >= (int)pages)
                g_ce.ptrPickPage = (int)pages - 1;
            if (g_ce.ptrPickPage < 0)
                g_ce.ptrPickPage = 0;
            char line[128];
            snprintf(line, sizeof(line), L("第 %d / %u 页（点按设为指针目标）"), g_ce.ptrPickPage + 1, pages);
            setSubtitle(line);
            if (total == 0)
                addRow(L("没有扫描结果"), std::string(), std::string(), -1, false, true, false);
            const u32 first = (u32)g_ce.ptrPickPage * kPerPage;
            for (u32 k = 0; k < kPerPage && first + k < total; k++) {
                const u32 idx = first + k;
                u64 addr = 0, cur = 0;
                if (!e.scanGet(idx, addr, cur))
                    continue;
                char title[96], subline[64];
                snprintf(title, sizeof(title), L("#%u  值 %s"), idx, ceShort(cur, ceType().typeId).c_str());
                snprintf(subline, sizeof(subline), "%016llx", (unsigned long long)addr);
                Pick p{addr, ceType().typeId};
                m_picks.push_back(p);
                addRow(title, subline, std::string(), (int)m_picks.size() - 1);
            }
            if (g_ce.ptrPickPage > 0)
                addRow(L("‹ 上一页"), std::string(), std::string(), 90);
            if (g_ce.ptrPickPage + 1 < (int)pages)
                addRow(L("下一页 ›"), std::string(), std::string(), 91);
        } else {
            struct Entry { int idx; u64 addr; int type; std::string name; };
            std::vector<Entry> ents;
            for (int i = 0; i < 32; i++) {
                Engine::WatchInfo w;
                if (!e.ceReady() || !e.watchGet(i, w) || !w.used)
                    continue;
                if (!w.addr)
                    continue;
                Entry ent;
                ent.idx = i;
                ent.addr = w.addr;
                ent.type = w.type;
                ent.name = w.name.empty() ? L("监视项") : w.name;
                ents.push_back(ent);
            }
            const int total = (int)ents.size();
            const int pages = total == 0 ? 1 : (total + kPerPage - 1) / kPerPage;
            if (g_ce.ptrPickPage >= pages)
                g_ce.ptrPickPage = pages - 1;
            if (g_ce.ptrPickPage < 0)
                g_ce.ptrPickPage = 0;
            char line[128];
            snprintf(line, sizeof(line), L("第 %d / %d 页（点按设为指针目标）"), g_ce.ptrPickPage + 1, pages);
            setSubtitle(line);
            if (total == 0)
                addRow(L("没有可用监视项"), std::string(), std::string(), -1, false, true, false);
            const int first = g_ce.ptrPickPage * kPerPage;
            for (int k = 0; k < kPerPage && first + k < total; k++) {
                const Entry& ent = ents[(size_t)(first + k)];
                char subline[96];
                snprintf(subline, sizeof(subline), "%016llx · %s", (unsigned long long)ent.addr,
                         ceTypeName(ent.type).c_str());
                Pick p{ent.addr, ent.type};
                m_picks.push_back(p);
                addRow(ent.name, subline, std::string(), (int)m_picks.size() - 1);
            }
            if (g_ce.ptrPickPage > 0)
                addRow(L("‹ 上一页"), std::string(), std::string(), 90);
            if (g_ce.ptrPickPage + 1 < pages)
                addRow(L("下一页 ›"), std::string(), std::string(), 91);
        }
    }

    void onAction(int id) override {
        if (id == 90) {
            g_ce.ptrPickPage--;
            tsl::changeTo<CePtrPickGui>();
            return;
        }
        if (id == 91) {
            g_ce.ptrPickPage++;
            tsl::changeTo<CePtrPickGui>();
            return;
        }
        if (id >= 0 && id < (int)m_picks.size()) {
            const Pick p = m_picks[(size_t)id];
            g_ce.ptrTarget = p.addr;
            g_ce.ptrType = p.type;
            g_ce.ptrChainIdx = -1;
            g_ce.message.clear();
            tsl::changeTo<CePtrGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<CePtrGui>();
    }
};

class CePtrBusyGui : public TnxListGui {
protected:
    void build() override {
        char line[160];
        setTitle(L("指针扫描"));
        setSubtitle(L("正在扫描，请稍候…"));
        snprintf(line, sizeof(line), L("目标 %016llx · 深度 %d · 最大偏移 +0x%X"),
                 (unsigned long long)g_ce.ptrTarget, g_ce.ptrDepth, (unsigned)g_ce.ptrMaxOff);
        addRow(L("正在分析内存中的多级指针链"), line, std::string(), -1, false, true, false);
        addRow(L("按 B 可取消"), std::string(), std::string(), -1, false, true, false);
    }

    void onAction(int) override {}

public:
    void update() override {
        if (g_ce.busyFrames < 1) {
            g_ce.busyFrames++;
            return;
        }
        Engine& e = Engine::get();
        Engine::PtrStatus st = e.ptrStep();
        if (!st.ok) {
            logLine("ce: ptr comm fail seq=%d", g_ce.busySeq);
            e.ptrStop();
            g_ce.busyFrames = 0;
            g_ce.busySeq = 0;
            g_ce.message = L("指针扫描通信失败（内存助手未响应）");
            tsl::changeTo<CePtrGui>();
            return;
        }
        if (st.running) {
            if (++g_ce.busySeq % 600 == 0)
                logLine("ce: ptr progress level=%d front=%d next=%d chains=%d cursor=%016llx text=%s",
                        st.level, st.frontier, st.next, st.chains,
                        (unsigned long long)st.cursor, st.text.c_str());
            if (g_ce.busySeq > 9000) {
                logLine("ce: ptr timeout level=%d front=%d next=%d chains=%d cursor=%016llx text=%s",
                        st.level, st.frontier, st.next, st.chains,
                        (unsigned long long)st.cursor, st.text.c_str());
                e.ptrStop();
                g_ce.busyFrames = 0;
                g_ce.busySeq = 0;
                g_ce.message = L("指针扫描超时，已停止");
                tsl::changeTo<CePtrGui>();
            }
            return;
        }
        logLine("ce: ptr done found=%d chains=%d level=%d front=%d next=%d cursor=%016llx text=%s",
                st.found ? 1 : 0, st.chains, st.level, st.frontier, st.next,
                (unsigned long long)st.cursor, st.text.c_str());
        g_ce.busyFrames = 0;
        g_ce.busySeq = 0;
        g_ce.ptrPage = 0;
        if (st.found && st.chains > 0) {
            tsl::changeTo<CePtrResultsGui>();
        } else {
            const bool noChain = st.text.empty() || st.text.find("未找到") != std::string::npos;
            g_ce.message = st.text.empty() ? L("指针扫描结束：未找到可用指针链") : st.text;
            if (noChain)
                g_ce.message += L("（可把最大偏移提到 0x8000/0x10000 或深度加到 4-5 后重试）");
            tsl::changeTo<CePtrGui>();
        }
    }

protected:
    void onBack() override {
        Engine::get().ptrStop();
        g_ce.busyFrames = 0;
        g_ce.busySeq = 0;
        g_ce.message = L("已取消指针扫描");
        tsl::changeTo<CePtrGui>();
    }
};

class CePtrResultsGui : public TnxListGui {
    int m_pages = 1;

protected:
    void build() override {
        Engine& e = Engine::get();
        constexpr int kPerPage = 6;
        Engine::PtrStatus ps = e.ceReady() ? e.ptrQuery() : Engine::PtrStatus{};
        const int total = ps.chains;
        m_pages = total <= 0 ? 1 : (total + kPerPage - 1) / kPerPage;
        if (g_ce.ptrPage >= m_pages)
            g_ce.ptrPage = m_pages - 1;
        if (g_ce.ptrPage < 0)
            g_ce.ptrPage = 0;
        char sub[160];
        snprintf(sub, sizeof(sub), L("共 %d 条 · 目标 0x%llx · 第 %d/%d 页"), total,
                 (unsigned long long)g_ce.ptrTarget, g_ce.ptrPage + 1, m_pages);
        setTitle(L("指针链结果"));
        setSubtitle(g_ce.message.empty() ? std::string(sub) : g_ce.message);
        if (total <= 0)
            addRow(L("没有指针链结果"), L("请重新扫描"), std::string(), -1, false, true, false);
        const int first = g_ce.ptrPage * kPerPage;
        for (int k = 0; k < kPerPage && first + k < total; k++) {
            const int idx = first + k;
            Engine::PtrChainInfo c;
            if (!e.ptrChain(idx, c))
                continue;
            char title[128], offs[192];
            snprintf(title, sizeof(title), L("[%d] 锚点 +0x%llx · 深度 %d"), idx,
                     (unsigned long long)c.anchor_off, c.n);
            int pos = 0;
            for (int j = 0; j < c.n && j < 5; j++) {
                const int w = snprintf(offs + pos, sizeof(offs) - (size_t)pos, j ? " → +0x%X" : "+0x%X",
                                       (unsigned)c.offs[j]);
                if (w < 0)
                    break;
                pos += w;
                if (pos >= (int)sizeof(offs) - 16)
                    break;
            }
            char subline[256];
            snprintf(subline, sizeof(subline), "%s → %016llx", offs, (unsigned long long)c.resolved);
            addRow(title, subline, std::string(), 1000 + idx);
        }
        if (g_ce.ptrPage > 0)
            addRow(L("‹ 上一页"), std::string(), std::string(), 10);
        if (g_ce.ptrPage + 1 < m_pages)
            addRow(L("下一页 ›"), std::string(), std::string(), 11);
        if (total > 1)
            addRow(L("全部加入监视"), L("不锁定"), std::string(), 12);
    }

    void onAction(int id) override {
        if (id >= 1000) {
            g_ce.ptrChainIdx = id - 1000;
            g_ce.message.clear();
            tsl::changeTo<CePtrDetailGui>();
        } else if (id == 10) {
            g_ce.ptrPage--;
            tsl::changeTo<CePtrResultsGui>();
        } else if (id == 11) {
            g_ce.ptrPage++;
            tsl::changeTo<CePtrResultsGui>();
        } else if (id == 12) {
            Engine& e = Engine::get();
            Engine::PtrStatus ps = e.ceReady() ? e.ptrQuery() : Engine::PtrStatus{};
            int added = 0;
            for (int i = 0; i < ps.chains; i++) {
                int slot = -1;
                bool reused = false;
                if (ceAddPtrWatch(e, i, false, slot, &reused) && !reused)
                    added++;
            }
            char msg[128];
            snprintf(msg, sizeof(msg), L("已加入 %d 项指针监视（未锁定）"), added);
            g_ce.message = msg;
            tsl::changeTo<CePtrResultsGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<CePtrGui>();
    }
};

class CePtrDetailGui : public TnxListGui {
protected:
    void build() override {
        Engine& e = Engine::get();
        const int idx = g_ce.ptrChainIdx;
        Engine::PtrChainInfo c;
        const bool ok = idx >= 0 && e.ptrChain(idx, c) && c.n >= 1;
        char title[64];
        snprintf(title, sizeof(title), L("指针链 #%d"), idx);
        setTitle(L("指针链详情"));
        setSubtitle(!g_ce.message.empty() ? g_ce.message : (ok ? std::string(title) : std::string(L("已失效"))));
        if (!ok) {
            addRow(L("该指针链已不存在"), L("请重新扫描"), std::string(), -1, false, true, false);
            return;
        }
        char line[256];
        snprintf(line, sizeof(line), "%016llx", (unsigned long long)c.resolved);
        addRow(L("目标地址"), line, ceTypeName(g_ce.ptrType), -1, false, true, false);
        snprintf(line, sizeof(line), L("锚点 +0x%llx · 深度 %d"), (unsigned long long)c.anchor_off, c.n);
        addRow(L("模块锚点"), line, std::string(), -1, false, true, false);
        char offs[192];
        int pos = 0;
        for (int j = 0; j < c.n && j < 5; j++) {
            const int w = snprintf(offs + pos, sizeof(offs) - (size_t)pos, j ? " → +0x%X" : "+0x%X",
                                   (unsigned)c.offs[j]);
            if (w < 0)
                break;
            pos += w;
            if (pos >= (int)sizeof(offs) - 16)
                break;
        }
        addRow(L("偏移链"), offs, std::string(), -1, false, true, false);
        u64 cur = 0;
        const bool rd = c.resolved && e.memReadCe(c.resolved, ceWidthForType(g_ce.ptrType), cur);
        addRow(L("当前值"), std::string(), rd ? ceShort(cur, g_ce.ptrType) : std::string(L("读取失败")),
               -1, !rd, true, false);
        addRow(L("加入监视（不锁定）"), std::string(), std::string(), 0);
        addRow(L("加入监视并锁定当前值"), std::string(), std::string(), 1);
        addRow(L("加入金手指列表…"), std::string(), std::string(), 2);
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        if (id == 0) {
            int slot = -1;
            bool reused = false;
            if (!ceAddPtrWatch(e, g_ce.ptrChainIdx, false, slot, &reused)) {
                g_ce.message = L("加入指针监视失败（已达上限或链已失效）");
                tsl::changeTo<CePtrDetailGui>();
                return;
            }
            g_ce.detailWatch = slot;
            g_ce.message = reused ? L("该地址已在监视中") : L("已加入指针监视（未锁定）");
            tsl::changeTo<CeWatchDetailGui>();
        } else if (id == 1) {
            int slot = -1;
            bool reused = false;
            if (!ceAddPtrWatch(e, g_ce.ptrChainIdx, true, slot, &reused)) {
                g_ce.message = L("加入指针监视失败（已达上限或链已失效）");
                tsl::changeTo<CePtrDetailGui>();
                return;
            }
            g_ce.detailWatch = slot;
            g_ce.message = reused ? L("该地址已在监视中，已更新锁定值")
                                  : L("已加入指针监视并锁定当前值");
            tsl::changeTo<CeWatchDetailGui>();
        } else if (id == 2) {
            Engine::PtrChainInfo c;
            const int idx = g_ce.ptrChainIdx;
            if (idx < 0 || !e.ptrChain(idx, c))
                return;
            g_ce.nameTarget = 2;
            char pre[32];
            snprintf(pre, sizeof(pre), "PTR-%08x", (unsigned)(c.resolved & 0xFFFFFFFFull));
            g_ce.nameText = pre;
            g_ce.nameRow = 0;
            g_ce.nameCol = 0;
            g_ce.message.clear();
            tsl::changeTo<NameEditorGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<CePtrResultsGui>();
    }
};
// ---------------------------------------------------------------------------
// v1.4.0: CE cheat value editor.
// Only SFCE value groups (kind 1) with an editable number are listed: native
// code cheats and plain on/off switches (lock HP, god mode, infinite ammo ...)
// are left out. Values are written back to the [group] inside ce-slot*.sfce.
// ---------------------------------------------------------------------------
class CheatPickGui : public TnxListGui {
    std::vector<int> m_entries;

protected:
    void build() override {
        Engine& e = Engine::get();
        m_entries.clear();
        setTitle(L("调整金手指数值"));
        setSubtitle(g_ce.message.empty() ? std::string(L("仅列出可改数值的 CE / TNX 项")) : g_ce.message);
        std::vector<SfSlot> slots;
        sfLoadAllSlots(e.contentTid, slots);
        int shown = 0;
        for (int i = 0; i < e.count && i < (int)e.names.size(); i++) {
            const int kind = i < (int)e.kinds.size() ? (int)e.kinds[i] : -1;
            if (kind == 2) {
                const TnxMeta* tm =
                    (i < (int)e.tnxMeta.size() && e.tnxMeta[i].valid) ? &e.tnxMeta[i] : nullptr;
                if (!tm || tm->values.empty())
                    continue; // TNX cheat without adjustable values
                char sub[224];
                snprintf(sub, sizeof(sub), "%s", L("TNX 金手指"));
                int vc = 0, ac = 0, ec = 0, vt = 0;
                bool applied = false;
                u64 la = 0, bits = 0;
                u32 okN = 0, failN = 0;
                if (e.tnxInfo(i, vc, ac, applied, ec, la, okN, failN) && vc > 0 &&
                    e.tnxValGet(i, 0, vt, bits)) {
                    snprintf(sub, sizeof(sub), L("TNX 金手指 · %s = %s"), tm->values[0].name.c_str(),
                             ceShort(bits, sfTnxCeType(vt)).c_str());
                }
                m_entries.push_back(i);
                addRow(e.names[i], sub, e.enabled[i] ? L("开") : L("关"), (int)m_entries.size() - 1);
                shown++;
                continue;
            }
            if (kind != 1)
                continue; // native code cheat: the value is baked into the code lines
            if (sfNameIsSwitchOnly(e.names[i]))
                continue; // lock HP / god mode / infinite ...: a plain on/off switch
            size_t si = 0;
            int bi = -1;
            char sub[192];
            if (sfFindInSlots(slots, e.names[i], si, bi) && !slots[si].blocks[bi].g.rows.empty()) {
                const SfRow& r = slots[si].blocks[bi].g.rows.front();
                snprintf(sub, sizeof(sub), L("CE 金手指 · 锁定值 %s"),
                         ceShort(r.value, r.type).c_str());
            } else {
                snprintf(sub, sizeof(sub), "%s", L("CE 金手指"));
            }
            m_entries.push_back(i);
            addRow(e.names[i], sub, e.enabled[i] ? L("开") : L("关"), (int)m_entries.size() - 1);
            shown++;
        }
        if (shown == 0) {
            if (e.count == 0)
                addRow(L("没有金手指项目"), std::string(), std::string(), -1, false, true, false);
            else
                addRow(L("没有可调整数值的金手指项"), std::string(), std::string(), -1, false, true, false);
        }
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        if (id < 0 || id >= (int)m_entries.size())
            return;
        const int idx = m_entries[(size_t)id];
        if (idx < 0 || idx >= (int)e.names.size())
            return;
        g_ce.cheatEntry = idx;
        g_ce.cheatName = e.names[idx];
        g_ce.message.clear();
        tsl::changeTo<CheatEntryGui>();
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<ListGui>();
    }
};

class CheatEntryGui : public TnxListGui {
    int resolveEntry(Engine& e) const {
        int i = -1;
        if (!g_ce.cheatName.empty()) {
            for (int k = 0; k < e.count && k < (int)e.names.size(); k++) {
                if (e.names[k] == g_ce.cheatName) {
                    i = k;
                    break;
                }
            }
        }
        if (i < 0 && g_ce.cheatEntry >= 0 && g_ce.cheatEntry < e.count &&
            g_ce.cheatEntry < (int)e.names.size())
            i = g_ce.cheatEntry;
        return i;
    }

protected:
    void build() override {
        Engine& e = Engine::get();
        int i = resolveEntry(e);
        const bool ok = i >= 0 && i < e.count && i < (int)e.names.size();
        const std::string ename = ok ? e.names[i] : g_ce.cheatName;
        if (ok && g_ce.cheatName.empty())
            g_ce.cheatName = e.names[i];

        std::vector<SfSlot> slots;
        size_t si = 0;
        int bi = -1;
        bool found = false;
        SfGroup grp;
        if (ok) {
            sfLoadAllSlots(e.contentTid, slots);
            found = sfFindInSlots(slots, ename, si, bi) && !slots[si].blocks[bi].g.rows.empty();
            if (found)
                grp = slots[si].blocks[bi].g;
        }

        setTitle(L("金手指项"));
        setSubtitle(!g_ce.message.empty() ? g_ce.message
                                          : (ok ? ename : std::string(L("已不存在"))));
        if (!ok) {
            addRow(L("该金手指项已不存在"), L("金手指文件可能刚被重新读取"), std::string(), -1, true, true, false);
            return;
        }

        addRow(L("启用 / 关闭"), ename, e.enabled[i] ? L("开") : L("关"), 0);

        const int kind = ok && i < (int)e.kinds.size() ? (int)e.kinds[i] : -1;
        if (kind == 2) {
            // v3: TalNX2 .tnx cheat (switch on/off + editable values)
            char line[256];
            int vc = 0, ac = 0, ec = 0;
            bool applied = false;
            u64 la = 0;
            u32 okN = 0, failN = 0;
            const bool hasInfo = e.tnxInfo(i, vc, ac, applied, ec, la, okN, failN);
            if (hasInfo) {
                if (applied)
                    snprintf(line, sizeof(line), L("已应用（%d 条动作）"), ac);
                else if (ec)
                    snprintf(line, sizeof(line), L("应用失败 · %s"), sfTnxErrText(ec));
                else
                    snprintf(line, sizeof(line), "%s", L("未开启"));
                addRow(L("状态"), line, std::string(), -1, ec != 0, true, false);
                if (applied || ec)
                    snprintf(line, sizeof(line), L("动作成功 %u / 失败 %u"), okN, failN);
                else
                    snprintf(line, sizeof(line), L("动作数 %d · 可调数值 %d"), ac, vc);
                addRow(L("动作"), line, std::string(), -1, false, true, false);
            }
            const TnxMeta* tm =
                (i < (int)e.tnxMeta.size() && e.tnxMeta[i].valid) ? &e.tnxMeta[i] : nullptr;
            if (tm) {
                if (!tm->group.empty())
                    addRow(L("分类"), tm->group, std::string(), -1, false, true, false);
                if (!tm->note.empty())
                    addRow(L("说明"), tm->note, std::string(), -1, false, true, false);
                const int vals = (hasInfo && vc > 0 && vc < (int)tm->values.size())
                                     ? vc
                                     : (int)tm->values.size();
                if (vals == 0)
                    addRow(L("可调数值"), L("此项没有可调数值"), std::string(), -1, false, true, false);
                for (int vi = 0; vi < vals && vi < (int)tm->values.size(); vi++) {
                    const TnxValueMeta& vm = tm->values[vi];
                    int vt = vm.type;
                    u64 bits = vm.defBits;
                    if (!(hasInfo && vi < vc && e.tnxValGet(i, vi, vt, bits))) {
                        vt = vm.type;
                        bits = vm.defBits;
                    }
                    const int ct = sfTnxCeType(vt);
                    addRow(vm.name, vm.presets.empty() ? std::string(L("点按设置数值"))
                                                       : (std::string(L("可选值: ")) + vm.presets),
                           ceShort(bits, ct), 100 + vi);
                }
            } else {
                addRow(L("缺少该 TNX 项的数值信息"), L("请重新载入金手指"), std::string(), -1, true, true, false);
            }
            return;
        }

        auto* sw_dummy = (void*)0;
        (void)sw_dummy;

        if (found) {
            const SfRow& r = grp.rows.front();
            char line[192];
            snprintf(line, sizeof(line), L("类型 %s · %s"), ceTypeName(r.type).c_str(),
                     r.ptr ? L("多级指针链") : L("直接地址"));
            addRow(L("自定义金手指"), line, std::string(), -1, false, true, false);
            if (r.ptr)
                snprintf(line, sizeof(line), L("锚点 +0x%llx · 深度 %d"), (unsigned long long)r.anchorOff,
                         r.noffs);
            else
                snprintf(line, sizeof(line), L("地址 %016llx"),
                         (unsigned long long)(r.addr ? r.addr : (e.mainBase ? e.mainBase + r.anchorOff : 0)));
            addRow(L("目标"), line, std::string(), -1, false, true, false);
            if (grp.rows.size() > 1) {
                snprintf(line, sizeof(line), L("包含 %d 条记录（改值时一起写入）"), (int)grp.rows.size());
                addRow(L("记录"), line, std::string(), -1, false, true, false);
            }

            Engine::EntryStatus s = e.status(i);
            u64 cur = 0;
            bool rd = false;
            if (s.ok && s.addr) {
                cur = s.val;
                rd = true;
            } else if (!r.ptr) {
                const u64 at = r.addr ? r.addr : (e.mainBase ? e.mainBase + r.anchorOff : 0);
                if (at)
                    rd = e.memReadCe(at, ceWidthForType(r.type), cur);
            }
            addRow(L("当前值"), std::string(), rd ? ceShort(cur, r.type) : std::string(L("读取失败")),
                   -1, !rd, true, false);
            addRow(L("锁定值"), L("点按修改并锁定"), ceShort(r.value, r.type), 1);
            addRow(L("重命名…"), std::string(), std::string(), 2);
            addRow(L("删除这项金手指"), std::string(), L("删除"), 3, true);
        } else {
            char line[192];
            Engine::EntryStatus s = e.status(i);
            if (s.ok && s.addr)
                snprintf(line, sizeof(line), L("目标地址 %016llx · 值 %s"), (unsigned long long)s.addr,
                         ceShort(s.val, 0).c_str());
            else
                snprintf(line, sizeof(line), "%s", L("该金手指没有可解析的目标地址"));
            addRow(L("目标"), line, std::string(), -1, false, true, false);
            addRow(L("代码型金手指"), L("值写死在文件里，界面不能直接改数值"), std::string(), -1, false, true, false);
            if (s.ok && s.addr)
                addRow(L("转成可调数值项…"), std::string(), std::string(), 4);
        }
    }

    void onAction(int id) override {
        Engine& e = Engine::get();
        int i = resolveEntry(e);
        if (i < 0 || i >= e.count || i >= (int)e.names.size())
            return;
        const std::string ename = e.names[i];
        if (id == 0) {
            e.toggle(i, !(e.enabled[i] != 0));
            tsl::changeTo<CheatEntryGui>();
            return;
        }
        const int kind = i < (int)e.kinds.size() ? (int)e.kinds[i] : -1;
        if (kind == 2 && id >= 100) {
            const int vi = id - 100;
            const TnxMeta* tm =
                (i < (int)e.tnxMeta.size() && e.tnxMeta[i].valid) ? &e.tnxMeta[i] : nullptr;
            if (!tm || vi < 0 || vi >= (int)tm->values.size())
                return;
            const TnxValueMeta& vm = tm->values[vi];
            int vc = 0, ac = 0, ec = 0, vt = vm.type;
            bool applied = false;
            u64 la = 0, bits = vm.defBits;
            u32 okN = 0, failN = 0;
            if (e.tnxInfo(i, vc, ac, applied, ec, la, okN, failN) && vi < vc && e.tnxValGet(i, vi, vt, bits)) {
                // keep bits/type from engine
            } else {
                vt = vm.type;
                bits = vm.defBits;
            }
            const int ct = sfTnxCeType(vt);
            g_ce.cheatEntry = i;
            g_ce.cheatName = ename;
            g_ce.cheatValIdx = vi;
            g_ce.keypadReturn = 0;
            g_ce.keypadTarget = 5;
            g_ce.keypadType = ct;
            g_ce.input = ceInputText(bits, ct);
            g_ce.keypadTitle = std::string(L("设置数值")) + " · " + vm.name;
            g_ce.message.clear();
            g_ce.kpRow = 0;
            g_ce.kpCol = 0;
            tsl::changeTo<KeypadGui>();
            return;
        }
        if (id == 1) {
            std::vector<SfSlot> sl;
            sfLoadAllSlots(Engine::get().contentTid, sl);
            size_t a = 0;
            int b = -1;
            if (!sfFindInSlots(sl, ename, a, b) || sl[a].blocks[b].g.rows.empty()) {
                g_ce.message = L("该金手指项已不存在");
                tsl::changeTo<CheatEntryGui>();
                return;
            }
            const SfRow& rr = sl[a].blocks[b].g.rows.front();
            g_ce.cheatName = ename;
            g_ce.keypadReturn = 0;
            g_ce.keypadTarget = 4;
            g_ce.keypadType = rr.type;
            g_ce.input = ceInputText(rr.value, rr.type);
            g_ce.keypadTitle = std::string(L("设置数值")) + " · " + ename;
            g_ce.message.clear();
            g_ce.kpRow = 0;
            g_ce.kpCol = 0;
            tsl::changeTo<KeypadGui>();
        } else if (id == 2) {
            g_ce.cheatName = ename;
            g_ce.nameTarget = 3;
            g_ce.nameText = ename;
            g_ce.nameRow = 0;
            g_ce.nameCol = 0;
            g_ce.message.clear();
            tsl::changeTo<NameEditorGui>();
        } else if (id == 3) {
            g_ce.message.clear();
            std::string out;
            if (!ceCustomDelete(ename, out)) {
                if (g_ce.message.empty())
                    g_ce.message = L("该金手指项已不存在");
                tsl::changeTo<CheatEntryGui>();
                return;
            }
            char msg[192];
            snprintf(msg, sizeof(msg), L("已删除金手指「%s」"), out.c_str());
            g_ce.message = msg;
            g_ce.cheatName.clear();
            g_ce.cheatEntry = -1;
            tsl::changeTo<ListGui>();
        } else if (id == 4) {
            std::string convName = ename + "-CE";
            if (convName.size() > 40)
                convName.resize(40);
            g_ce.cheatEntry = i;
            g_ce.nameTarget = 4;
            g_ce.nameText = convName;
            g_ce.nameRow = 0;
            g_ce.nameCol = 0;
            g_ce.message.clear();
            tsl::changeTo<NameEditorGui>();
        }
    }

    void onBack() override {
        g_ce.message.clear();
        tsl::changeTo<CheatPickGui>();
    }
};
// ---------------------------------------------------------------------------
// v8 CE screens
// ---------------------------------------------------------------------------
} // namespace

class SeedFusionCheatOverlay : public tsl::Overlay {
public:
    void initServices() override { loadLangSetting(); }
    void exitServices() override {
        logLine("ovl: exit services game=%d", Engine::gameRunning() ? 1 : 0);
        Engine::get().shutdown();
    }
    void onShow() override {
        // Force the TalNX2-style panel to the right edge of the screen regardless
        // of Ultrahand's own right_alignment setting, then re-layout the VI layer
        // so ult::layerEdge (832) and the layer position match.
        ult::useRightAlignment = true;
        tsl::gfx::Renderer::get().updateLayerSize();
        logLine("ovl: show game=%d right=%d edge=%d", Engine::gameRunning() ? 1 : 0,
                ult::useRightAlignment ? 1 : 0, (int)ult::layerEdge);
    }
    void onHide() override {
        // v1.1.3 behavior: exit the overlay process on hide and release VI /
        // glass layer immediately (fixes black screen in hbmenu after closing
        // the game). Live watches stay inside the game helper and are reused
        // by loadWatches() when the overlay is opened again.
        logLine("ovl: hide game=%d (exit overlay process)", Engine::gameRunning() ? 1 : 0);
        this->closeAfter();
    }
    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        // 打开 SFCheat 先判断有没有在跑游戏：没有就只提示，不做任何其他操作。
        if (!Engine::gameRunning()) {
            logLine("open: no game running");
            return std::make_unique<NoGameGui>();
        }
        logLine("open: overlay start game running");
        return std::make_unique<ListGui>();
    }
};

int main(int argc, char** argv) {
    return tsl::loop<SeedFusionCheatOverlay>(argc, argv);
}
