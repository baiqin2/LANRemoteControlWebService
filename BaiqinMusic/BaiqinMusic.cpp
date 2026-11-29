// ============================================================================
// BaiqinMusic.cpp
// ----------------------------------------------------------------------------
// 柏钦远控 · /Music 音乐子站 DLL 实现
//
// 导出: BaiqinMusic_Init / BaiqinMusic_GetPage / BaiqinMusic_Api (WINAPI)
// 运行目录: <宿主exe目录>\BaiqinMusic\  (曲库 mp3, 只扫第一层, 不递归)
// 依赖库: mfplat/mfreadwrite(Media Foundation 解码) + ole32/uuid(Core Audio 音量与 WASAPI 渲染)
// 端口:   不监听任何端口, 由宿主 LANRemoteControlWebService.exe 以 /Music 路径分发
// 窗口:   全程无窗口/无托盘/无控制台/无 SetForegroundWindow, 不抢前台窗口
// 日志:   <曲库目录>\music.log, 单文件 1MB 轮转, 保留 2 份, 同错误 10s 去重
//
// 设计要点(与《BaiqinAgent2.txt》加固口径一致):
//   - MCI 只是执行器: 进度按 tick 推算, 绝不读 status position (已知假值);
//   - 播完判定三重条件: 进度到末尾且停滞 / mode=stopped 连续两次 / dur 未知时 2.5s 无进展;
//   - 单 alias 单实例: stop -> close(失败 Sleep(60) 重试,最多3次) -> 确认成功才 open;
//   - starting 过渡态 800ms 内不判定播完、不接受 seek;
//   - 250ms 监视线程做自动下一首与"静默卡住"复位; 全程同一把锁, 锁内不 join 线程。
// ============================================================================

#define _CRT_SECURE_NO_WARNINGS
#define BAIQIN_MUSIC_BUILD_DLL

#include <windows.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <time.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>

#include "BaiqinMusicApi.h"
#include "BqmsFFSource.h"

// 字符串字面量按 UTF-8 存储, 避免页面收到 GBK 字节后按 UTF-8 解析产生乱码
#pragma execution_character_set("utf-8")

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

// ============================================================================
// [01] 常量 / 状态定义
// ============================================================================
static const DWORD    BQMS_START_WINDOW  = 200;          // starting 过渡窗口(ms): 只用于拒绝过早 seek
static const DWORD    BQMS_WATCH_TICK    = 250;          // 监视线程周期(ms)
static const DWORD    BQMS_RENDER_TICK   = 8;            // 渲染线程补数周期(ms)
static const long long BQMS_END_GUARD    = 300;          // 末尾提前判定余量(ms)
static const unsigned long long BQMS_LOG_MAX = 1024ULL * 1024ULL;  // 单日志文件上限 1MB
static const UINT32   BQMS_OUT_BUFFER_MS = 300;          // WASAPI 共享模式缓冲时长(ms)
static const int      BQMS_CHUNK_FRAMES  = 1024;         // 单次填充的最大样本帧数
static const int      BQMS_MAX_INDEX_FRAMES = 4000000;   // 帧表上限(约 58 小时 44.1k), 防脏文件撑爆内存

enum BqmsPlayState {
    BQMS_STOPPED  = 0,
    BQMS_STARTING = 1,
    BQMS_PLAYING  = 2,
    BQMS_PAUSED   = 3
};

struct BqmsTrack {
    std::wstring       name;      // 文件名(UTF-16)
    unsigned long long size = 0;  // 字节
    long long          mtime = 0; // Unix 秒
};

// 单帧索引项: 帧在文件中的字节偏移 + 该帧采样数(时长与定位的唯一事实源)
struct BqmsFrame {
    unsigned int   off = 0;
    unsigned short samples = 0;
    unsigned short kbps = 0;
};

// 一首曲的完整帧表
struct BqmsIndex {
    std::vector<BqmsFrame> frames;
    long long totalSamples = 0;
    int       sr = 44100;
    int       badFrames = 0;
    bool      approx = false;     // 超过扫描上限后按比例外推
    bool      ok = false;
    long long durationMs() const { return (sr > 0) ? (totalSamples * 1000LL / sr) : 0; }
};

struct BqmsRuntime {
    // ---- 曲库 ----
    std::vector<BqmsTrack>            tracks;
    std::map<std::wstring, long long> durCache;   // 文件名 -> 时长(ms), 读一次就缓存

    // ---- 播放状态(唯一权威) ----
    int          state = BQMS_STOPPED;   // BqmsPlayState
    std::wstring curFile;                // 当前曲文件名(空=无)
    int          idx = -1;               // 当前曲在 tracks 的下标(-1=无)
    int          fileGone = 0;           // 当前曲文件已被删除

    BqmsIndex    index;                  // 当前曲帧表: 时长唯一事实源
    long long    dur = 0;                // 总长(ms) = index.durationMs()
    long long    playedSamples = 0;      // 已交给声卡的样本数: 位置唯一事实源

    ULONGLONG    startTick = 0;          // 本次起播 tick(starting 窗口起点)
    int          finishFlag = 0;         // 渲染线程读到尾部(由监视线程转成切歌)
    int          renderErr = 0;          // 渲染线程异常计数

    int          openFailCount = 0;      // 自动切歌连续打开失败曲数

    std::string  mode = "list";          // list|single|order
    std::string  source = "mf";          // 解码来源(mf), 保留字段供自检
    std::string  errCode;
    std::string  errText;

    long long    switchMs = 0;           // 最近一次切歌内部耗时
    unsigned long long seq = 0;          // 全局状态版本号

    ULONGLONG    lastNavTick = 0;        // next/prev 去重时间戳
    std::string  lastNavDir;             // next|prev

    // ---- 音量 ----
    int          volumeCache = -1;       // 系统主音量 0..100, -1=未知
    bool         mute = false;           // 系统主音量静音
    bool         volKnown = false;
    int          desiredSessionVol = -1; // "仅本曲"目标值(-1=未设置), 起播后重应用
    std::string  volTarget = "master";   // master|session
    int          sessVolCache = -1;      // 本进程音频会话音量 0..100, -1=未知
    bool         sessVolKnown = false;
    ULONGLONG    lastVolRefresh = 0;     // 上次刷新真实音量的 tick
    std::string  posSource = "samples";  // 进度数据来源(恒为已播样本计数, 供自检)
};

// ============================================================================
// [02] 全局
// ============================================================================
static std::mutex      g_mtx;                 // 一把锁保护全部播放状态与 MCI 调用
static std::mutex      g_logMtx;              // 日志锁(独立, 与 g_mtx 无嵌套关系)
static BqmsRuntime     g_rt;
static std::wstring    g_hostDir;             // 宿主 exe 目录(以 \ 结尾)
static std::wstring    g_musicDir;            // <宿主exe目录>\BaiqinMusic\ (以 \ 结尾)
static std::atomic<bool> g_run(true);
static std::atomic<bool> g_threadStarted(false);
static std::map<std::string, ULONGLONG> g_logLast;   // 日志去重表

// Core Audio: 设备枚举器 CLSID(接口 IID 走 __uuidof, 避免额外依赖)
static const CLSID BQMS_CLSID_MMDeviceEnumerator =
    { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };

// ============================================================================
// [03] 基础工具: 字符串 / 日志
// ============================================================================
static std::wstring BqmsU2W(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::string BqmsW2U(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return std::string();
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

static std::string BqmsS(long long v) {
    char b[32];
    _snprintf_s(b, sizeof(b), _TRUNCATE, "%lld", v);
    return std::string(b);
}

static std::string BqmsU(unsigned long long v) {
    char b[32];
    _snprintf_s(b, sizeof(b), _TRUNCATE, "%llu", v);
    return std::string(b);
}

// JSON 字符串转义: 引号 / 反斜杠 / 控制字符 (UTF-8 高位字节原样透传)
static std::string BqmsJsonEsc(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 16);
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\b': o += "\\b";  break;
        case '\f': o += "\\f";  break;
        case '\n': o += "\\n";  break;
        case '\r': o += "\\r";  break;
        case '\t': o += "\\t";  break;
        default:
            if (c < 0x20) {
                char b[8];
                _snprintf_s(b, sizeof(b), _TRUNCATE, "\\u%04x", (int)c);
                o += b;
            } else {
                o += (char)c;
            }
        }
    }
    return o;
}

static std::string BqmsHtmlEsc(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 16);
    for (size_t i = 0; i < s.size(); ++i) {
        switch (s[i]) {
        case '&': o += "&amp;";  break;
        case '<': o += "&lt;";   break;
        case '>': o += "&gt;";   break;
        case '"': o += "&quot;"; break;
        case '\'': o += "&#39;"; break;
        default:  o += s[i];
        }
    }
    return o;
}

static std::wstring BqmsLogPath() {
    return g_musicDir + L"music.log";
}

// 单文件超过 1MB: music.log -> music.log.1(覆盖旧 .1), 共保留 2 份
static void BqmsLogRotate() {
    std::wstring p = BqmsLogPath();
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return;
    ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    if (sz < BQMS_LOG_MAX) return;
    std::wstring bak = p + L".1";
    MoveFileExW(p.c_str(), bak.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

static void BqmsLog(const std::string& msg) {
    std::lock_guard<std::mutex> lk(g_logMtx);
    if (g_musicDir.empty()) return;
    BqmsLogRotate();
    HANDLE h = CreateFileW(BqmsLogPath().c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char head[64];
    _snprintf_s(head, sizeof(head), _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d.%03d ",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    std::string line = std::string(head) + msg + "\r\n";
    DWORD wr = 0;
    WriteFile(h, line.data(), (DWORD)line.size(), &wr, NULL);
    CloseHandle(h);
}

// 同一错误 10s 内只记一次
static void BqmsLogDedup(const std::string& key, const std::string& msg, int dedupSec) {
    ULONGLONG now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(g_logMtx);
        std::map<std::string, ULONGLONG>::iterator it = g_logLast.find(key);
        if (it != g_logLast.end()) {
            if (now - it->second < (ULONGLONG)dedupSec * 1000ULL) return;
            it->second = now;
        } else {
            g_logLast[key] = now;
        }
    }
    BqmsLog(msg);
}

// ============================================================================
// [04] URL 解码 / 表单参数解析
// ============================================================================
static int BqmsHexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static std::string BqmsUrlDecode(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '+') {
            o += ' ';
        } else if (c == '%' && i + 2 < s.size()) {
            int h = BqmsHexVal(s[i + 1]);
            int l = BqmsHexVal(s[i + 2]);
            if (h >= 0 && l >= 0) {
                o += (char)((h << 4) | l);
                i += 2;
            } else {
                o += c;
            }
        } else {
            o += c;
        }
    }
    return o;
}

typedef std::map<std::string, std::string> BqmsParams;

static BqmsParams BqmsParseBody(const std::string& body) {
    BqmsParams kv;
    size_t i = 0;
    while (i < body.size()) {
        size_t amp = body.find('&', i);
        std::string pair = (amp == std::string::npos) ? body.substr(i) : body.substr(i, amp - i);
        size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            kv[BqmsUrlDecode(pair.substr(0, eq))] = BqmsUrlDecode(pair.substr(eq + 1));
        } else if (!pair.empty()) {
            kv[BqmsUrlDecode(pair)] = std::string();
        }
        if (amp == std::string::npos) break;
        i = amp + 1;
    }
    return kv;
}

static std::string BqmsGet(const BqmsParams& kv, const char* k) {
    BqmsParams::const_iterator it = kv.find(std::string(k));
    return (it == kv.end()) ? std::string() : it->second;
}

static int BqmsGetInt(const BqmsParams& kv, const char* k, int defVal) {
    std::string v = BqmsGet(kv, k);
    if (v.empty()) return defVal;
    return atoi(v.c_str());
}

// ============================================================================
// [05] 自然序比较 (数字段按数值, 其余忽略大小写)
// ============================================================================
static bool BqmsNatLess(const std::wstring& a, const std::wstring& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        wchar_t ca = a[i], cb = b[j];
        bool da = (ca >= L'0' && ca <= L'9');
        bool db = (cb >= L'0' && cb <= L'9');
        if (da && db) {
            size_t ia = i, jb = j;
            while (ia < a.size() && a[ia] >= L'0' && a[ia] <= L'9') ++ia;
            while (jb < b.size() && b[jb] >= L'0' && b[jb] <= L'9') ++jb;
            size_t sa = i, sb = j;
            while (sa + 1 < ia && a[sa] == L'0') ++sa;
            while (sb + 1 < jb && b[sb] == L'0') ++sb;
            size_t la = ia - sa, lb = jb - sb;
            if (la != lb) return la < lb;
            for (size_t k = 0; k < la; ++k) {
                if (a[sa + k] != b[sb + k]) return a[sa + k] < b[sb + k];
            }
            i = ia; j = jb;
            continue;
        }
        wchar_t la = (wchar_t)towlower(ca);
        wchar_t lb = (wchar_t)towlower(cb);
        if (la != lb) return la < lb;
        ++i; ++j;
    }
    if (i < a.size()) return false;
    if (j < b.size()) return true;
    return false;
}

// ============================================================================
// [06] 路径 / 目录
// ============================================================================
static std::wstring BqmsExeDir() {
    wchar_t buf[MAX_PATH * 2] = { 0 };
    DWORD n = GetModuleFileNameW(NULL, buf, MAX_PATH * 2);
    std::wstring p(buf, (n > 0 && n < MAX_PATH * 2) ? n : 0);
    size_t s = p.find_last_of(L"\\/");
    if (s != std::wstring::npos) p.resize(s + 1);
    else p = L".\\";
    return p;
}

static bool BqmsPathExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// 曲库目录(<exe>\BaiqinMusic\), 不存在则创建; 返回是否可用(D2)
static bool BqmsEnsureMusicDir() {
    if (g_musicDir.empty()) return false;
    DWORD a = GetFileAttributesW(g_musicDir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return true;
    if (CreateDirectoryW(g_musicDir.c_str(), NULL)) return true;
    DWORD ec = GetLastError();
    if (ec == ERROR_ALREADY_EXISTS) return true;
    BqmsLogDedup("mkdirfail", "曲库目录创建失败: " + BqmsW2U(g_musicDir) + " err=" + BqmsU(ec), 60);
    return false;
}

// ============================================================================
// [07] Core Audio 音量 (master / session 双通道)
//   只做程序化设置: 不模拟按键, 不弹 OSD, 不改前台窗口
// ============================================================================
struct BqmsComScope {
    bool owned;
    BqmsComScope() {
        HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        owned = (hr == S_OK);
    }
    ~BqmsComScope() {
        if (owned) CoUninitialize();
    }
};

template <class T>
static void BqmsRelease(T*& p) {
    if (p) { p->Release(); p = NULL; }
}

static bool BqmsEnumDevice(IMMDeviceEnumerator* pEnum, EDataFlow flow, ERole role, IMMDevice** ppDev) {
    *ppDev = NULL;
    if (!pEnum) return false;
    HRESULT hr = pEnum->GetDefaultAudioEndpoint(flow, role, ppDev);
    return SUCCEEDED(hr) && *ppDev != NULL;
}

// 读系统主音量: 初始化只读不写(C4)
static bool BqmsMasterGet(int& vol, bool& mute) {
    BqmsComScope com;
    IMMDeviceEnumerator* pEnum = NULL;
    IMMDevice* pDev = NULL;
    IAudioEndpointVolume* pVol = NULL;
    bool ok = false;
    HRESULT hr = CoCreateInstance(BQMS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
    if (SUCCEEDED(hr) && pEnum && BqmsEnumDevice(pEnum, eRender, eConsole, &pDev)) {
        hr = pDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, NULL, (void**)&pVol);
        if (SUCCEEDED(hr) && pVol) {
            float f = 0.0f;
            BOOL m = FALSE;
            if (SUCCEEDED(pVol->GetMasterVolumeLevelScalar(&f)) && SUCCEEDED(pVol->GetMute(&m))) {
                int v = (int)(f * 100.0f + 0.5f);
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                vol = v;
                mute = (m != FALSE);
                ok = true;
            }
        }
    }
    BqmsRelease(pVol);
    BqmsRelease(pDev);
    BqmsRelease(pEnum);
    return ok;
}

// 写系统主音量(仅用户显式操作时调用)
static bool BqmsMasterSet(int vol) {
    BqmsComScope com;
    IMMDeviceEnumerator* pEnum = NULL;
    IMMDevice* pDev = NULL;
    IAudioEndpointVolume* pVol = NULL;
    bool ok = false;
    HRESULT hr = CoCreateInstance(BQMS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
    if (SUCCEEDED(hr) && pEnum && BqmsEnumDevice(pEnum, eRender, eConsole, &pDev)) {
        hr = pDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, NULL, (void**)&pVol);
        if (SUCCEEDED(hr) && pVol) {
            float f = (float)vol / 100.0f;
            ok = SUCCEEDED(pVol->SetMasterVolumeLevelScalar(f, NULL));
        }
    }
    BqmsRelease(pVol);
    BqmsRelease(pDev);
    BqmsRelease(pEnum);
    return ok;
}

static bool BqmsMasterMute(bool mute) {
    BqmsComScope com;
    IMMDeviceEnumerator* pEnum = NULL;
    IMMDevice* pDev = NULL;
    IAudioEndpointVolume* pVol = NULL;
    bool ok = false;
    HRESULT hr = CoCreateInstance(BQMS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
    if (SUCCEEDED(hr) && pEnum && BqmsEnumDevice(pEnum, eRender, eConsole, &pDev)) {
        hr = pDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, NULL, (void**)&pVol);
        if (SUCCEEDED(hr) && pVol) ok = SUCCEEDED(pVol->SetMute(mute ? TRUE : FALSE, NULL));
    }
    BqmsRelease(pVol);
    BqmsRelease(pDev);
    BqmsRelease(pEnum);
    return ok;
}

// 按本进程 PID 找音频会话, 只改"仅本曲"音量(C3: 停止态没有会话则缓存目标值)
static bool BqmsSessionSet(int vol) {
    BqmsComScope com;
    IMMDeviceEnumerator* pEnum = NULL;
    IMMDevice* pDev = NULL;
    IAudioSessionManager2* pMgr = NULL;
    IAudioSessionEnumerator* pSess = NULL;
    bool ok = false;
    HRESULT hr = CoCreateInstance(BQMS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
    if (SUCCEEDED(hr) && pEnum) {
        if (!BqmsEnumDevice(pEnum, eRender, eMultimedia, &pDev)) {
            BqmsEnumDevice(pEnum, eRender, eConsole, &pDev);
        }
    }
    if (pDev) {
        hr = pDev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER, NULL, (void**)&pMgr);
    }
    if (SUCCEEDED(hr) && pMgr && SUCCEEDED(pMgr->GetSessionEnumerator(&pSess)) && pSess) {
        int cnt = 0;
        if (SUCCEEDED(pSess->GetCount(&cnt))) {
            DWORD selfPid = GetCurrentProcessId();
            for (int i = 0; i < cnt; ++i) {
                IAudioSessionControl* pCtrl = NULL;
                if (FAILED(pSess->GetSession(i, &pCtrl)) || !pCtrl) continue;
                IAudioSessionControl2* pCtrl2 = NULL;
                DWORD pid = 0;
                if (SUCCEEDED(pCtrl->QueryInterface(__uuidof(IAudioSessionControl2), (void**)&pCtrl2)) && pCtrl2) {
                    pCtrl2->GetProcessId(&pid);
                }
                if (pid == selfPid) {
                    ISimpleAudioVolume* pSimple = NULL;
                    if (SUCCEEDED(pCtrl->QueryInterface(__uuidof(ISimpleAudioVolume), (void**)&pSimple)) && pSimple) {
                        float f = (float)vol / 100.0f;
                        ok = SUCCEEDED(pSimple->SetMasterVolume(f, NULL));
                        BqmsRelease(pSimple);
                    }
                }
                BqmsRelease(pCtrl2);
                BqmsRelease(pCtrl);
                if (ok) break;
            }
        }
    }
    BqmsRelease(pSess);
    BqmsRelease(pMgr);
    BqmsRelease(pDev);
    BqmsRelease(pEnum);
    return ok;
}

// 读本进程音频会话音量(读不到返回 false)
static bool BqmsSessionGet(int& vol, bool& mute) {
    BqmsComScope com;
    IMMDeviceEnumerator* pEnum = NULL;
    IMMDevice* pDev = NULL;
    IAudioSessionManager2* pMgr = NULL;
    IAudioSessionEnumerator* pSess = NULL;
    bool ok = false;
    HRESULT hr = CoCreateInstance(BQMS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
    if (SUCCEEDED(hr) && pEnum) {
        if (!BqmsEnumDevice(pEnum, eRender, eMultimedia, &pDev)) {
            BqmsEnumDevice(pEnum, eRender, eConsole, &pDev);
        }
    }
    if (pDev) hr = pDev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER, NULL, (void**)&pMgr);
    if (SUCCEEDED(hr) && pMgr && SUCCEEDED(pMgr->GetSessionEnumerator(&pSess)) && pSess) {
        int cnt = 0;
        if (SUCCEEDED(pSess->GetCount(&cnt))) {
            DWORD selfPid = GetCurrentProcessId();
            for (int i = 0; i < cnt; ++i) {
                IAudioSessionControl* pCtrl = NULL;
                if (FAILED(pSess->GetSession(i, &pCtrl)) || !pCtrl) continue;
                IAudioSessionControl2* pCtrl2 = NULL;
                DWORD pid = 0;
                if (SUCCEEDED(pCtrl->QueryInterface(__uuidof(IAudioSessionControl2), (void**)&pCtrl2)) && pCtrl2) {
                    pCtrl2->GetProcessId(&pid);
                }
                if (pid == selfPid) {
                    ISimpleAudioVolume* pSimple = NULL;
                    if (SUCCEEDED(pCtrl->QueryInterface(__uuidof(ISimpleAudioVolume), (void**)&pSimple)) && pSimple) {
                        float f = 0.0f;
                        BOOL m = FALSE;
                        if (SUCCEEDED(pSimple->GetMasterVolume(&f))) {
                            int v = (int)(f * 100.0f + 0.5f);
                            if (v < 0) v = 0;
                            if (v > 100) v = 100;
                            vol = v;
                            if (SUCCEEDED(pSimple->GetMute(&m))) mute = (m != FALSE);
                            ok = true;
                        }
                        BqmsRelease(pSimple);
                    }
                }
                BqmsRelease(pCtrl2);
                BqmsRelease(pCtrl);
                if (ok) break;
            }
        }
    }
    BqmsRelease(pSess);
    BqmsRelease(pMgr);
    BqmsRelease(pDev);
    BqmsRelease(pEnum);
    return ok;
}

// 起播后守"真的能出声": 用户没显式设过"仅本曲"时, 若会话音量被系统记为 0 则恢复到 100%
// (根治: 前端切 scope 时把 0% 写进 session, 之后每次起播都重放 0, 表现为"在播但无声")
static void BqmsEnsureAudibleLocked() {
    int sv = -1;
    bool sm = false;
    if (!BqmsSessionGet(sv, sm)) return;
    g_rt.sessVolCache = sv;
    g_rt.sessVolKnown = true;
    if (g_rt.desiredSessionVol >= 0) return;      // 用户显式指定过, 尊重其选择
    if (sv == 0 && !sm) {
        if (BqmsSessionSet(100)) {
            g_rt.sessVolCache = 100;
            g_rt.desiredSessionVol = 100;
            g_rt.volTarget = "session";
            BqmsLogDedup("sessionfix", "本进程会话音量被记为 0%, 已恢复到 100%", 30);
        }
    }
}

static bool BqmsHasAudioDevice() {
    BqmsComScope com;
    IMMDeviceEnumerator* pEnum = NULL;
    IMMDevice* pDev = NULL;
    bool ok = false;
    HRESULT hr = CoCreateInstance(BQMS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
    if (SUCCEEDED(hr) && pEnum) ok = BqmsEnumDevice(pEnum, eRender, eConsole, &pDev);
    BqmsRelease(pDev);
    BqmsRelease(pEnum);
    return ok;
}

// ============================================================================
// ============================================================================
// [08] 播放引擎: 帧表 + Media Foundation 解码 + WASAPI 渲染
// ----------------------------------------------------------------------------
// 三条硬口径(与《BaiqinMusic-播放引擎重构方案》一致):
//   R1 时长 = Σ每帧采样数 ÷ 采样率      —— 绝不按"文件字节 ÷ 码率"推导
//   R2 位置 = 已交给声卡的样本数        —— 绝不信驱动报的字节/时间位置
//   R3 定位 = 解码器按真实毫秒重定位     —— 不重建音频设备, 没有 3.2~3.5s 静音空窗
//
// 由此进度条(pos)与声音(同一批样本)同源, 结构上不存在"对不上"。
// 引擎对象只在 g_mtx 内被操作; 渲染线程每轮短暂持锁补一块 PCM, 不长期占锁。
// ============================================================================

static std::string BqmsHr(HRESULT hr) {
    char b[24];
    sprintf_s(b, sizeof(b), "0x%08X", (unsigned int)hr);
    return std::string(b);
}

// ----------------------------------------------------------------------------
// [08.1] 帧表: 逐帧解析 Layer3 帧头, 只统计真实采样数
// ----------------------------------------------------------------------------
// 对"首帧码率异常 / 缺 Xing 头 / 大封面 / 尾部垃圾"的转码文件天然正确:
// 头里声明的一切都只当参考, 唯一依据是数出来的帧与样本。
static bool BqmsBuildIndex(const std::wstring& full, BqmsIndex& idx, std::string& err) {
    idx = BqmsIndex();
    err.clear();

    HANDLE h = CreateFileW(full.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        err = "打开文件失败 err=" + BqmsU((unsigned long long)GetLastError());
        return false;
    }

    bool ok = false;
    LARGE_INTEGER szLI;
    szLI.QuadPart = 0;
    if (GetFileSizeEx(h, &szLI) && szLI.QuadPart > 0) {
        const long long fileSize = (long long)szLI.QuadPart;
        const long long capScan = 32LL * 1024 * 1024;                 // 单次最多扫 32MB
        const long long wantBytes = (fileSize < capScan) ? fileSize : capScan;
        std::vector<unsigned char> buf(static_cast<size_t>(wantBytes));
        DWORD got = 0;
        if (ReadFile(h, buf.data(), (DWORD)wantBytes, &got, NULL) && got >= 16) {
            const size_t n = (size_t)got;
            size_t start = 0;

            // 跳过 ID3v2(转码工具常把 2MB 封面塞进这里, 不跳会当成音频帧)
            if (n >= 10 && buf[0] == 'I' && buf[1] == 'D' && buf[2] == '3') {
                const long long tagSize = ((long long)(buf[6] & 0x7F) << 21) | ((long long)(buf[7] & 0x7F) << 14) |
                                          ((long long)(buf[8] & 0x7F) << 7) | (long long)(buf[9] & 0x7F);
                const size_t skip = (size_t)(10 + tagSize + ((buf[5] & 0x10) ? 10 : 0));
                if (skip < n) start = skip;
            }

            static const int brMpeg1[16] = { 0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0 };
            static const int brMpeg2[16] = { 0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0 };
            static const int srMpeg1[4]  = { 44100,48000,32000,0 };
            static const int srMpeg2[4]  = { 22050,24000,16000,0 };
            static const int srMpeg25[4] = { 11025,12000,8000,0 };

            size_t pos = start;
            long long samples = 0;
            int srRef = 0;
            int bad = 0;
            idx.frames.reserve((size_t)(wantBytes / 400) + 64);

            while (pos + 4 <= n) {
                if ((int)idx.frames.size() >= BQMS_MAX_INDEX_FRAMES) break;
                if (buf[pos] != 0xFF || (buf[pos + 1] & 0xE0) != 0xE0) { ++pos; ++bad; continue; }
                const int verBits = (buf[pos + 1] >> 3) & 0x03;        // 3=MPEG1 2=MPEG2 0=MPEG2.5
                const int layer   = (buf[pos + 1] >> 1) & 0x03;
                const int brIdx   = (buf[pos + 2] >> 4) & 0x0F;
                const int srIdx   = (buf[pos + 2] >> 2) & 0x03;
                const int pad     = (buf[pos + 2] >> 1) & 0x01;
                if (verBits == 1 || layer != 1) { ++pos; ++bad; continue; }   // 只认 Layer3
                const int kbps = (verBits == 3) ? brMpeg1[brIdx] : brMpeg2[brIdx];
                const int sr   = (verBits == 3) ? srMpeg1[srIdx] : ((verBits == 2) ? srMpeg2[srIdx] : srMpeg25[srIdx]);
                if (kbps <= 0 || sr <= 0) { ++pos; ++bad; continue; }
                const int spf = (verBits == 3) ? 1152 : 576;           // 每帧采样数
                const long long flen = (verBits == 3)
                    ? (144LL * kbps * 1000 / sr + pad)
                    : (72LL * kbps * 1000 / sr + pad);
                if (flen <= 0 || flen > 3000) { ++pos; ++bad; continue; }

                idx.frames.push_back(BqmsFrame{ static_cast<unsigned int>(pos),
                                                static_cast<unsigned short>(spf),
                                                static_cast<unsigned short>(kbps) });
                samples += spf;
                if (srRef == 0) srRef = sr;
                pos += (size_t)flen;
            }

            idx.badFrames = bad;
            idx.totalSamples = samples;
            idx.sr = srRef;
            if (wantBytes < fileSize && pos > 0) {
                idx.approx = true;
                idx.totalSamples = samples * fileSize / (long long)pos;   // 按扫描比例外推
            }
            ok = (idx.frames.size() >= 20 && samples > 0 && srRef > 0);
            if (!ok) err = "帧数不足, 可能不是有效 mp3";
        } else {
            err = "读取文件失败";
        }
    } else {
        err = "文件为空或取大小失败";
    }
    CloseHandle(h);
    return ok;
}

// 读一首曲的真实时长(只填 帧表/dur, 不解码、不占设备)
static void BqmsReadDurLocked(const std::wstring& name) {
    g_rt.index = BqmsIndex();
    g_rt.dur = 0;

    BqmsIndex idx;
    std::string err;
    if (BqmsBuildIndex(g_musicDir + name, idx, err)) {
        g_rt.index = idx;
        g_rt.dur = idx.durationMs();
        g_rt.durCache[name] = g_rt.dur;
        if (idx.approx || idx.badFrames > 0) {
            BqmsLogDedup("idxwarn",
                         "帧表告警: " + BqmsW2U(name) +
                         " frames=" + BqmsS((long long)idx.frames.size()) +
                         " bad=" + BqmsS(idx.badFrames) +
                         (idx.approx ? " approx=1" : "") +
                         " dur=" + BqmsS(g_rt.dur), 30);
        }
        return;
    }
    std::map<std::wstring, long long>::iterator it = g_rt.durCache.find(name);
    g_rt.dur = (it != g_rt.durCache.end()) ? it->second : 0;
    BqmsLogDedup("idxerr", "帧表解析失败: " + BqmsW2U(name) + " " + err, 10);
}

// ----------------------------------------------------------------------------
// [08.2] 解码源: MF(系统自带) / FFmpeg(自带二进制) 二选一
//   mode=0 走 Media Foundation;  mode=1 走 ffmpeg.exe 子进程(pipe:1)
//   两条路径对外提供同一套接口: Open / SeekMs / Read / Close / eof / sr / ch
//   注意: Read 必须非阻塞 —— 调用方 BqmsRenderFillLocked 持有全局锁
// ----------------------------------------------------------------------------
static std::wstring g_ffExe;                 // ffmpeg.exe 完整路径(mode=1 必填)

struct BqmsAudioSource {
    int                mode = 0;             // 0=MF, 1=FFmpeg
    BqmsFFSource       ff;                   // FFmpeg 子进程解码器
    IMFSourceReader*   rd = NULL;
    bool               eof = false;
    int                sr = 44100;
    int                ch = 2;
    std::vector<short> pend;      // 上一次样本里未消耗完的 PCM(交错)
    size_t             pendPos = 0;

    void Close() {
        if (mode == 1) ff.Close();
        if (rd) { rd->Release(); rd = NULL; }
        eof = false;
        pend.clear();
        pendPos = 0;
    }

    void ClearPending() {
        if (mode == 1) ff.ClearPending();
        pend.clear(); pendPos = 0;
    }

    bool Open(const std::wstring& full, std::string& err) {
        Close();
        err.clear();

        if (mode == 1) {
            if (!ff.Open(full, g_ffExe, err)) return false;
            sr  = ff.sr;
            ch  = ff.ch;
            eof = ff.eof;
            return true;
        }

        HRESULT hr = MFCreateSourceReaderFromURL(full.c_str(), NULL, &rd);
        if (FAILED(hr) || !rd) {
            err = "打开解码器失败 " + BqmsHr(hr);
            return false;
        }
        // 只留音频流(有些 mp3 里混了封面图/歌词流)
        rd->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
        rd->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

        IMFMediaType* mt = NULL;
        if (FAILED(MFCreateMediaType(&mt)) || !mt) {
            err = "创建媒体类型失败";
            Close();
            return false;
        }
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        mt->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        mt->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
        hr = rd->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, mt);
        mt->Release();
        if (FAILED(hr)) {
            err = "请求 PCM 输出失败 " + BqmsHr(hr);
            Close();
            return false;
        }

        IMFMediaType* cur = NULL;
        if (SUCCEEDED(rd->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &cur)) && cur) {
            UINT32 v = 0;
            if (SUCCEEDED(cur->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &v)) && v > 0) sr = (int)v;
            v = 0;
            if (SUCCEEDED(cur->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &v)) && v > 0) ch = (int)v;
            cur->Release();
        }
        return true;
    }

    bool SeekMs(long long ms, std::string& err) {
        err.clear();
        if (mode == 1) {
            if (!ff.SeekMs(ms, err)) return false;
            eof = ff.eof;
            return true;
        }
        if (!rd) { err = "解码器未打开"; return false; }
        if (ms < 0) ms = 0;
        PROPVARIANT pv;
        ZeroMemory(&pv, sizeof(pv));
        pv.vt = VT_I8;
        pv.hVal.QuadPart = (LONGLONG)ms * 10000LL;     // 100ns 单位
        HRESULT hr = rd->SetCurrentPosition(GUID_NULL, pv);
        if (FAILED(hr)) { err = "定位失败 " + BqmsHr(hr); return false; }
        eof = false;
        pend.clear();
        pendPos = 0;
        return true;
    }

    // 读满 framesWant 个交错立体声帧; 返回实际帧数(0=结尾或出错)
    int Read(short* out, int framesWant) {
        if (framesWant <= 0) return 0;
        if (mode == 1) {
            const int got = ff.Read(out, framesWant);
            eof = ff.eof;
            return got;
        }
        if (!rd) return 0;
        const size_t needShorts = (size_t)framesWant * 2;
        size_t have = 0;

        while (have < needShorts) {
            if (pendPos < pend.size()) {
                size_t avail = pend.size() - pendPos;
                size_t want = needShorts - have;
                if (want > avail) want = avail;
                memcpy(out + have, pend.data() + pendPos, want * sizeof(short));
                have += want;
                pendPos += want;
                continue;
            }
            if (eof) break;

            DWORD flags = 0;
            IMFSample* smp = NULL;
            HRESULT hr = rd->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0,
                                        NULL, &flags, NULL, &smp);
            if (FAILED(hr)) { eof = true; if (smp) smp->Release(); break; }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                eof = true;
                if (smp) smp->Release();
                break;
            }
            if (!smp) continue;

            IMFMediaBuffer* mb = NULL;
            if (SUCCEEDED(smp->ConvertToContiguousBuffer(&mb)) && mb) {
                BYTE* p = NULL;
                DWORD cb = 0;
                if (SUCCEEDED(mb->Lock(&p, NULL, &cb)) && p && cb >= 4) {
                    size_t shorts = (size_t)(cb / 2);
                    pend.resize(shorts);
                    memcpy(pend.data(), p, shorts * sizeof(short));
                    pendPos = 0;
                    mb->Unlock();
                }
                mb->Release();
            }
            smp->Release();
        }
        return (int)(have / 2);
    }
};

// ----------------------------------------------------------------------------
// [08.3] WASAPI 渲染端: 共享模式 + 系统自动重采样
// ----------------------------------------------------------------------------
struct BqmsAudioOut {
    IMMDeviceEnumerator* en = NULL;
    IMMDevice*           dev = NULL;
    IAudioClient*        ac = NULL;
    IAudioRenderClient*  rc = NULL;
    UINT32               bufFrames = 0;
    bool                 started = false;

    void Close() {
        if (ac) ac->Stop();
        started = false;
        if (rc) { rc->Release(); rc = NULL; }
        if (ac) { ac->Release(); ac = NULL; }
        if (dev) { dev->Release(); dev = NULL; }
        if (en) { en->Release(); en = NULL; }
        bufFrames = 0;
    }

    bool Open(std::string& err) {
        Close();
        err.clear();

        HRESULT hr = CoCreateInstance(BQMS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                      __uuidof(IMMDeviceEnumerator), (void**)&en);
        if (FAILED(hr) || !en) { err = "设备枚举器创建失败 " + BqmsHr(hr); return false; }
        hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        if (FAILED(hr) || !dev) { err = "没有可用的播放设备 " + BqmsHr(hr); Close(); return false; }
        hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, NULL, (void**)&ac);
        if (FAILED(hr) || !ac) { err = "音频客户端激活失败 " + BqmsHr(hr); Close(); return false; }

        // 我们自己产 44100/16bit/2ch PCM; 设备若是 48k/浮点, 交给系统重采样
        WAVEFORMATEX wf;
        ZeroMemory(&wf, sizeof(wf));
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 2;
        wf.nSamplesPerSec = 44100;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = 4;
        wf.nAvgBytesPerSec = 44100u * 4u;
        wf.cbSize = 0;

        const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        const REFERENCE_TIME dur = (REFERENCE_TIME)BQMS_OUT_BUFFER_MS * 10000LL;
        hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, dur, 0, &wf, NULL);
        if (FAILED(hr)) { err = "音频引擎初始化失败 " + BqmsHr(hr); Close(); return false; }

        hr = ac->GetBufferSize(&bufFrames);
        if (FAILED(hr) || bufFrames == 0) { err = "取缓冲大小失败"; Close(); return false; }
        hr = ac->GetService(__uuidof(IAudioRenderClient), (void**)&rc);
        if (FAILED(hr) || !rc) { err = "取渲染服务失败 " + BqmsHr(hr); Close(); return false; }
        return true;
    }

    bool Start() {
        if (!ac) return false;
        if (FAILED(ac->Start())) return false;
        started = true;
        return true;
    }
    void Stop() {
        if (ac) ac->Stop();
        started = false;
    }
    bool Reset() {
        if (!ac) return false;
        started = false;
        return SUCCEEDED(ac->Reset());
    }
    UINT32 Padding() {
        UINT32 pad = 0;
        if (ac && FAILED(ac->GetCurrentPadding(&pad))) pad = 0;
        return pad;
    }
};

// ----------------------------------------------------------------------------
// [08.4] 引擎实例 + 渲染线程
// ----------------------------------------------------------------------------
static BqmsAudioSource       g_src;            // 解码源(MF / FFmpeg)
static BqmsAudioOut          g_out;
static std::atomic<bool>     g_renderStarted(false);
static bool                  g_mfReady = false;
static bool                  g_mfMissing = false;   // 系统里根本没有 MF(如 WinPE / N 版 / 精简系统)
static std::string           g_mfWhy;               // 缺什么, 原样送给前端显示

// ---- 解码通道与自带解码器状态 ----
static std::string           g_decoder = "mf";      // 实际生效的解码器: mf / ffmpeg
static std::string           g_decoderCfg = "auto";  // ini 里用户写的档位: auto / mf / ffmpeg
                                                     // 与 g_decoder 分开: 页面按"用户选了什么"高亮,
                                                     // 而不是按"实际跑成什么", 才看得出配置与现实的差
static BqmsFFConfig          g_ffCfg;               // ini 读出的配置
static std::atomic<bool>     g_ffReady(false);      // ffmpeg.exe 可用
static std::atomic<bool>     g_ffFetching(false);   // 后台正在联网获取
static std::atomic<int>      g_ffProgress(0);       // 获取进度 0..100
static std::string           g_ffStage;             // 当前阶段(受 g_ffMtx 保护)
static std::string           g_ffWhy;               // 不可用原因
static std::mutex            g_ffMtx;               // 只保护 g_ffStage

// 下载进度回调: 供 BqmsFFEnsure 在后台线程回调
static void BqmsFFProgressCb(int percent, const char* stage, void* user) {
    (void)user;
    g_ffProgress.store(percent);
    std::lock_guard<std::mutex> lk(g_ffMtx);
    g_ffStage.assign(stage ? stage : "");
}

// ----------------------------------------------------------------------------
// 主配置文件 baiqin_config.ini 的位置
//   必须和主控 Mgr_ConfigBaseDir 保持一致, 否则"用户改了配置但程序没读到":
//     1) 宿主 exe 同目录可写  -> <exe目录>\baiqin_config.ini   (常规情况)
//     2) 不可写(装在 Program Files 等) -> %APPDATA%\LANRemoteControlWebService\baiqin_config.ini
// ----------------------------------------------------------------------------
static bool BqmsDirWritable(const std::wstring& dir) {
    if (dir.empty()) return false;
    std::wstring probe = dir + L"bqms_wtest_" +
                         std::to_wstring((unsigned long)GetCurrentProcessId()) + L".tmp";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

static std::wstring BqmsHostIniPath() {
    std::wstring dir = g_hostDir;
    if (dir.empty()) {
        wchar_t exe[MAX_PATH] = {0};
        if (GetModuleFileNameW(NULL, exe, MAX_PATH) > 0) {
            dir = exe;
            size_t pos = dir.find_last_of(L"\\/");
            if (pos != std::wstring::npos) dir.resize(pos + 1);
        }
    }
    if (!dir.empty() && BqmsDirWritable(dir)) return dir + L"baiqin_config.ini";

    wchar_t appData[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH) > 0) {
        std::wstring d = std::wstring(appData) + L"\\LANRemoteControlWebService\\";
        CreateDirectoryW(d.c_str(), NULL);
        return d + L"baiqin_config.ini";
    }
    return dir + L"baiqin_config.ini";
}

// 后台获取线程: 探测 → 下载(GitHub 5 秒→Gitee) → 校验 → 解压 → 装到 ffmpeg\bin
static DWORD WINAPI BqmsFFFetchProc(LPVOID param) {
    (void)param;
    std::wstring exe;
    std::string  why;
    BqmsFFEnsure(g_musicDir, g_ffCfg, exe, why, BqmsFFProgressCb, NULL);
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (!exe.empty()) {
            g_ffExe    = exe;
            g_ffReady.store(true);
            g_ffWhy.clear();
        } else {
            g_ffReady.store(false);
            g_ffWhy = (why.empty() ? std::string("获取失败(原因未知)") : why);
        }
        g_rt.seq++;
    }
    if (!exe.empty()) BqmsLog("FFmpeg 解码器已就绪: " + BqmsW2U(exe));
    else              BqmsLog("FFmpeg 解码器获取失败: " + why);
    g_ffFetching.store(false);
    g_ffProgress.store(exe.empty() ? 0 : 100);
    return 0;
}

// 引擎拆解(关设备与解码; 不 join 线程, 线程常驻)
static void BqmsEngineShutdownLocked() {
    g_out.Close();
    g_src.Close();
    g_rt.finishFlag = 0;
    g_rt.renderErr = 0;
}

// 暂停/恢复: 直接停/启渲染流, 已提交的缓冲随之停住, 位置立刻冻住
static void BqmsEnginePauseLocked(bool pause) {
    if (pause) g_out.Stop();
    else g_out.Start();
}

// 读一首曲: 建帧表 → 开解码 → 开设备 → 定位到 startMs → 起播
static bool BqmsEngineStartLocked(const std::wstring& full, long long startMs, std::string& err) {
    err.clear();
    BqmsEngineShutdownLocked();

    // 解码通道由 ini 的 decoder 决定。
    // 兜底只在 Init 里做一次: 选了 mf 但本机缺 MF → 自动改 ffmpeg;
    // ffmpeg 缺失又不许下载且 MF 可用 → 临时改 MF。运行中不再静默换通道。
    if (g_decoder == "ffmpeg") {
        g_src.mode = 1;
        if (!g_ffReady.load()) {
            if (g_ffFetching.load()) {
                int pct = g_ffProgress.load();
                err = "FFmpeg 解码器正在获取(" + BqmsS(pct) + "%)，稍候重试";
            } else {
                err = g_ffWhy.empty() ? std::string("FFmpeg 解码器未就绪")
                                      : ("FFmpeg 不可用: " + g_ffWhy);
            }
            return false;
        }
    } else {
        g_src.mode = 0;
        if (!g_mfReady) {
            err = g_mfMissing ? ("本机无法播放音频: " + g_mfWhy) : std::string("Media Foundation 未初始化");
            return false;
        }
    }
    if (!g_src.Open(full, err)) return false;
    if (!g_out.Open(err)) { g_src.Close(); return false; }

    // 解码输出的采样率与帧表不一致时(极少见), 保持时长不变、按输出采样率重算总样本
    if (g_src.sr > 0 && g_src.sr != g_rt.index.sr && g_rt.dur > 0) {
        g_rt.index.totalSamples = g_rt.dur * g_src.sr / 1000;
        g_rt.index.sr = g_src.sr;
        BqmsLogDedup("srfix", "解码输出采样率与帧表不一致, 已按 " + BqmsS(g_src.sr) + " 重算", 10);
    }

    long long sr = (g_rt.index.sr > 0) ? g_rt.index.sr : 44100;
    long long target = startMs;
    if (target < 0) target = 0;
    if (g_rt.dur > 0 && target > g_rt.dur - 1) target = g_rt.dur - 1;

    std::string serr;
    if (!g_src.SeekMs(target, serr) && target > 0) {
        g_src.SeekMs(0, serr);          // 定位失败就从开头播, 不让整首打不开
        target = 0;
    }

    g_rt.playedSamples = target * sr / 1000;
    if (g_rt.playedSamples < 0) g_rt.playedSamples = 0;
    g_rt.finishFlag = 0;
    g_rt.renderErr = 0;

    if (!g_out.Start()) {
        err = "渲染启动失败";
        g_src.Close();
        g_out.Close();
        return false;
    }
    return true;
}

// 补一块 PCM 进声卡(调用者持锁)。返回 true = 本轮确实写入过数据
static bool BqmsRenderFillLocked() {
    if (!g_out.rc || g_out.bufFrames == 0) return false;

    const UINT32 pad = g_out.Padding();
    if (pad >= g_out.bufFrames) return true;                       // 缓冲满, 等下一轮
    const UINT32 avail = g_out.bufFrames - pad;
    const int want = (int)(avail > (UINT32)BQMS_CHUNK_FRAMES ? (UINT32)BQMS_CHUNK_FRAMES : avail);

    short tmp[BQMS_CHUNK_FRAMES * 2];
    const int got = g_src.Read(tmp, want);
    if (got <= 0) {
        // 解码到头: 等缓冲排空再交回监视线程切歌, 避免"还没播完就切下一首"
        if (g_src.eof && pad == 0) g_rt.finishFlag = 1;
        return false;
    }

    BYTE* p = NULL;
    if (FAILED(g_out.rc->GetBuffer((UINT32)got, &p)) || !p) {
        g_rt.renderErr++;
        return false;
    }
    memcpy(p, tmp, (size_t)got * 4);                                // 2ch × 16bit
    g_out.rc->ReleaseBuffer((UINT32)got, 0);

    g_rt.playedSamples += got;
    if (g_rt.index.totalSamples > 0 && g_rt.playedSamples > g_rt.index.totalSamples)
        g_rt.playedSamples = g_rt.index.totalSamples;
    return true;
}

// 常驻渲染线程: 不随曲目启停, 因此不需要 join, 也不会和切歌互相死锁
static DWORD WINAPI BqmsRenderProc(LPVOID param) {
    (void)param;
    const HRESULT comhr = CoInitializeEx(NULL, COINIT_MULTITHREADED);   // MF/WASAPI 需要 COM
    const bool comOk = SUCCEEDED(comhr);
    while (g_run.load()) {
        bool did = false;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            if (g_rt.state == BQMS_PLAYING && g_out.ac && g_out.started && !g_rt.finishFlag) {
                did = BqmsRenderFillLocked();
            }
        }
        Sleep(did ? 2 : BQMS_RENDER_TICK);
    }
    if (comOk) CoUninitialize();
    return 0;
}

// ----------------------------------------------------------------------------
// [09] 状态机 (调用者必须已持有 g_mtx)
//   只有三个态: stopped / playing / paused。
//   不再有 starting 缓冲期、不再有 stalled 复位、不再有 seek 宽限期 ——
//   在"位置与声音同源"的引擎里, 这些机制都没有存在的必要。
// ----------------------------------------------------------------------------

static const char* BqmsStateName(int st) {
    switch (st) {
    case BQMS_PLAYING:  return "playing";
    case BQMS_PAUSED:   return "paused";
    case BQMS_STARTING: return "starting";
    default:            return "stopped";
    }
}

// 当前位置(毫秒): 唯一来源 = 已交给声卡的样本数
static long long BqmsNowPosLocked(ULONGLONG now) {
    (void)now;
    long long sr = (g_rt.index.sr > 0) ? g_rt.index.sr : 44100;
    long long p = g_rt.playedSamples * 1000LL / sr;
    if (p < 0) p = 0;
    if (g_rt.dur > 0 && p > g_rt.dur) p = g_rt.dur;
    return p;
}

static void BqmsEnterStoppedLocked(const std::string& code, const std::string& text) {
    BqmsEngineShutdownLocked();
    g_rt.state = BQMS_STOPPED;
    g_rt.playedSamples = 0;
    g_rt.dur = 0;
    g_rt.index = BqmsIndex();
    g_rt.errCode = code;
    g_rt.errText = text;
    g_rt.seq++;
}

// 起播成功后重应用"仅本曲"音量缓存值
static void BqmsApplyDesiredSessionLocked() {
    if (g_rt.desiredSessionVol >= 0) BqmsSessionSet(g_rt.desiredSessionVol);
}

// 切歌: 关旧引擎 → 建帧表 → 开解码与设备 → 起播。
// 任一步失败都落到 stopped 并带上真实原因, 绝不"假装切成功"。
static bool BqmsSwitchLocked(int newIdx, std::string& code, std::string& text) {
    code.clear();
    text.clear();
    if (newIdx < 0 || newIdx >= (int)g_rt.tracks.size()) {
        code = "E_BAD_PARAM";
        text = "曲目索引越界";
        return false;
    }

    const ULONGLONG t0 = GetTickCount64();

    // 1) 关旧: 先落 stopped, 让渲染线程立刻停手, 再拆设备与解码器
    g_rt.state = BQMS_STOPPED;
    g_rt.playedSamples = 0;
    g_rt.finishFlag = 0;
    BqmsEngineShutdownLocked();

    // 2) 开新: 时长先由帧表算准, 再开引擎
    const std::wstring name = g_rt.tracks[newIdx].name;
    g_rt.idx = newIdx;
    g_rt.curFile = name;
    g_rt.fileGone = 0;
    g_rt.errCode.clear();
    g_rt.errText.clear();
    BqmsReadDurLocked(name);

    std::string err;
    if (!BqmsEngineStartLocked(g_musicDir + name, 0, err)) {
        BqmsLogDedup("openfail:" + BqmsW2U(name),
                     "引擎打开失败: " + BqmsW2U(name) + " (" + err + ")", 10);
        BqmsEnterStoppedLocked("E_OPEN_FAIL", "打开失败(" + err + ")");
        return false;
    }

    g_rt.state = BQMS_PLAYING;
    g_rt.source = (g_src.mode == 1) ? "ffmpeg" : "mf";   // 本次实际使用的解码通道
    g_rt.startTick = GetTickCount64();
    BqmsApplyDesiredSessionLocked();
    BqmsEnsureAudibleLocked();
    g_rt.seq++;
    g_rt.switchMs = (long long)(GetTickCount64() - t0);
    return true;
}

// 播完/单曲循环/顺序播放的推进逻辑
static void BqmsAdvanceLocked(bool fromFinish) {
    (void)fromFinish;
    if (g_rt.tracks.empty()) {
        BqmsEnterStoppedLocked("E_FILE_GONE", "曲库为空");
        return;
    }

    std::string code, text, lastText;

    for (int attempt = 0; attempt < 3; ++attempt) {
        int target = -1;
        if (g_rt.mode == "single" && g_rt.idx >= 0) {
            target = g_rt.idx;                       // 单曲循环: 重开同一首
        } else {
            int base = (g_rt.idx >= 0) ? g_rt.idx : -1;
            int next = base + 1;
            if (next >= (int)g_rt.tracks.size()) {
                if (g_rt.mode == "order") {
                    g_rt.openFailCount = 0;
                    BqmsEnterStoppedLocked("", "顺序播放已到最后一首");
                    return;
                }
                next = 0;                            // 列表循环
            }
            target = next;
        }
        if (target < 0) target = 0;

        if (BqmsSwitchLocked(target, code, text)) {
            g_rt.openFailCount = 0;
            return;
        }
        lastText = text;
        g_rt.openFailCount++;
        BqmsLogDedup("autonext", "自动切歌打开失败: " + text, 10);
        if (g_rt.openFailCount >= 3) {
            BqmsEnterStoppedLocked("E_OPEN_FAIL",
                                   "连续 3 首打开失败, 最后一首: " + BqmsW2U(g_rt.curFile) +
                                   " (" + lastText + ")");
            g_rt.openFailCount = 0;
            return;
        }
    }
    BqmsEnterStoppedLocked("E_OPEN_FAIL", "自动切歌失败: " + lastText);
    g_rt.openFailCount = 0;
}

// 引擎异常后按当前位置重开(定位走解码器, 不改时间轴语义)
static bool BqmsRecoverLocked(long long keepPos) {
    if (g_rt.idx < 0 || g_rt.curFile.empty()) return false;
    if (keepPos < 0) keepPos = 0;
    if (g_rt.dur > 0 && keepPos > g_rt.dur - 1) keepPos = g_rt.dur - 1;

    BqmsEngineShutdownLocked();
    std::string err;
    if (!BqmsEngineStartLocked(g_musicDir + g_rt.curFile, keepPos, err)) {
        BqmsEnterStoppedLocked("E_STALLED", "引擎反复失败: " + err);
        return false;
    }
    g_rt.state = BQMS_PLAYING;
    g_rt.startTick = GetTickCount64();
    g_rt.seq++;
    return true;
}

// ---- 播放控制动作 ----
static bool BqmsStopLocked(std::string& code, std::string& text) {
    code.clear();
    text.clear();
    BqmsEnterStoppedLocked("", "");
    return true;
}

// 运行时切换解码通道: 写 ini -> 停播 -> 关源 -> 重算 g_decoder / g_ffReady。
// 原则: 用户选什么就存什么, 本机支不支持由页面提示, 这里绝不"顺手"替用户换通道。
static bool BqmsSwitchDecoderLocked(const std::string& want, std::string& code, std::string& text) {
    code.clear();
    text.clear();
    if (want != "auto" && want != "mf" && want != "ffmpeg") {
        code = "E_BAD_PARAM";
        text = "decoder 只能是 auto|mf|ffmpeg";
        return false;
    }

    std::wstring iniPath = BqmsHostIniPath();
    std::string why;
    if (!BqmsFFSetIniDecoder(iniPath, std::wstring(want.begin(), want.end()), why)) {
        code = "E_INI_FAIL";
        text = "保存解码方式失败(" + why + ")";
        return false;
    }

    // 换通道前必须先停播: 旧通道的解码子进程/源阅读器还握着文件与设备
    if (g_rt.state == BQMS_PLAYING || g_rt.state == BQMS_STARTING || g_rt.state == BQMS_PAUSED) {
        std::string sc, st;
        BqmsStopLocked(sc, st);
    }
    g_src.Close();

    g_ffCfg.mode   = (want == "auto") ? 2 : ((want == "ffmpeg") ? 1 : 0);
    g_ffCfg.useFF  = (g_ffCfg.mode == 2) ? !g_mfReady : (g_ffCfg.mode == 1);
    g_decoder      = g_ffCfg.useFF ? "ffmpeg" : "mf";
    g_decoderCfg   = want;
    g_rt.source    = g_decoder;

    if (g_ffCfg.useFF) {
        std::wstring exe;
        std::string  pwhy;
        if (BqmsFFProbe(g_musicDir, exe, pwhy)) {
            g_ffExe = exe;
            g_ffReady.store(true);
            g_ffWhy.clear();
            BqmsLog("切换解码方式: ffmpeg (" + BqmsW2U(exe) + ")");
        } else {
            g_ffReady.store(false);
            g_ffWhy = pwhy;
            BqmsLog("切换解码方式: ffmpeg 不可用 — " + pwhy);
            // 切过去发现缺失也不自动下载: 交给页面上的下载按钮(user 手动触发 action=ffget)
            BqmsLog(g_ffCfg.autoDownload
                    ? "等待用户在页面点击下载按钮获取 ffmpeg（不会自动下载）"
                    : "auto_download=0(已禁止下载), 页面提示可切回 MF");
        }
    } else {
        BqmsLog("切换解码方式: mf" + (g_mfReady ? std::string() : ("（本机不可用: " + g_mfWhy + "）")));
    }
    g_rt.seq++;
    return true;
}

static bool BqmsPauseLocked(std::string& code, std::string& text) {
    code.clear();
    text.clear();
    if (g_rt.state != BQMS_PLAYING) {
        code = "E_BAD_PARAM";
        text = "当前状态不可暂停";
        return false;
    }
    // 直接停渲染流: 已提交的缓冲随之停住, 声音与位置在同一瞬间冻住
    BqmsEnginePauseLocked(true);
    g_rt.state = BQMS_PAUSED;
    g_rt.seq++;
    return true;
}

static bool BqmsResumeLocked(std::string& code, std::string& text) {
    code.clear();
    text.clear();
    if (g_rt.state != BQMS_PAUSED) {
        code = "E_BAD_PARAM";
        text = "当前状态不可恢复";
        return false;
    }
    BqmsEnginePauseLocked(false);
    g_rt.state = BQMS_PLAYING;
    g_rt.startTick = GetTickCount64();
    g_rt.seq++;
    return true;
}

static bool BqmsSeekLocked(long long ms, std::string& code, std::string& text) {
    code.clear();
    text.clear();
    // 通道分派: MF 用 rd 判断, FFmpeg 用子进程判断。
    // 早期这里只判 rd, 导致 decoder=ffmpeg 时 seek(含网页拖进度条)被一律拒绝。
    const bool hasSrc = (g_src.mode == 1) ? g_src.ff.IsOpen() : (g_src.rd != NULL);
    if (!g_out.ac || !hasSrc) {
        code = "E_BAD_PARAM";
        text = "当前没有可定位的播放实例";
        return false;
    }
    const ULONGLONG now = GetTickCount64();
    if (g_rt.startTick != 0 && (now - g_rt.startTick) < BQMS_START_WINDOW) {
        code = "E_SEEK_TOO_EARLY";
        text = "起播中, 请稍等";
        return false;                    // 不改动播放状态
    }
    if (ms < 0) ms = 0;
    if (g_rt.dur > 0 && ms > g_rt.dur - 1) ms = g_rt.dur - 1;

    const long long sr = (g_rt.index.sr > 0) ? g_rt.index.sr : 44100;
    const long long targetSamples = ms * sr / 1000;
    const bool wasPlaying = (g_rt.state == BQMS_PLAYING);

    // 清掉缓冲里尚未播出的旧音频, 否则定位后会先听到最多 300ms 的旧内容
    g_out.Stop();
    g_out.Reset();

    std::string err;
    if (!g_src.SeekMs(ms, err)) {
        code = "E_SEEK_FAIL";
        text = "定位失败(" + err + ")";
        if (wasPlaying) g_out.Start();   // 维持原有播放, 不影响现状
        return false;
    }

    g_rt.playedSamples = targetSamples;
    if (g_rt.playedSamples < 0) g_rt.playedSamples = 0;
    g_rt.startTick = GetTickCount64();

    if (wasPlaying) {
        if (!g_out.Start()) {
            code = "E_SEEK_FAIL";
            text = "定位后恢复渲染失败";
            g_rt.renderErr++;
            return false;
        }
    }
    g_rt.seq++;
    return true;
}

static bool BqmsNextPrevLocked(int dir, std::string& code, std::string& text) {
    code.clear();
    text.clear();
    if (g_rt.tracks.empty()) {
        code = "E_FILE_GONE";
        text = "曲库为空";
        return false;
    }
    // next/prev 300ms 去重(同方向连点合并为一次)
    ULONGLONG now = GetTickCount64();
    const char* dirName = (dir > 0) ? "next" : "prev";
    if (g_rt.lastNavDir == dirName && (now - g_rt.lastNavTick) < 300) {
        return true;                     // 合并, 直接回当前状态
    }
    g_rt.lastNavDir = dirName;
    g_rt.lastNavTick = now;

    int base = (g_rt.idx >= 0) ? g_rt.idx : ((dir > 0) ? -1 : 0);
    int target = base + dir;
    if (target < 0) target = (g_rt.mode == "order") ? 0 : (int)g_rt.tracks.size() - 1;
    if (target >= (int)g_rt.tracks.size()) target = (g_rt.mode == "order") ? (int)g_rt.tracks.size() - 1 : 0;

    if (!BqmsSwitchLocked(target, code, text)) return false;
    g_rt.openFailCount = 0;
    return true;
}

// ----------------------------------------------------------------------------
// [10] 监视线程: 播完判定 + 自动下一首
//   播完只有一个判据: 解码器读到结尾(渲染线程置 finishFlag), 且声卡缓冲已排空。
//   pos 由已播样本得出, 因此"pos 到 dur"与"声音到结尾"是同一件事。
// ----------------------------------------------------------------------------
static void BqmsWatchStep() {
    std::lock_guard<std::mutex> lk(g_mtx);
    ULONGLONG now = GetTickCount64();

    // 每 2 秒刷新一次真实音量(与播放状态无关)
    if (g_rt.lastVolRefresh == 0 || now - g_rt.lastVolRefresh >= 2000) {
        g_rt.lastVolRefresh = now;
        int v = -1;
        bool m = false;
        if (BqmsMasterGet(v, m)) { g_rt.volumeCache = v; g_rt.mute = m; g_rt.volKnown = true; }
        int sv = -1;
        bool sm = false;
        if (BqmsSessionGet(sv, sm)) {
            g_rt.sessVolCache = sv;
            g_rt.sessVolKnown = true;
            // 音频会话是起播后才建立的, 这里补一次"别静音"守卫
            if (sv == 0 && !sm && g_rt.desiredSessionVol < 0 && g_rt.state == BQMS_PLAYING) {
                if (BqmsSessionSet(100)) {
                    g_rt.sessVolCache = 100;
                    g_rt.desiredSessionVol = 100;
                    g_rt.volTarget = "session";
                    BqmsLogDedup("sessionfix", "起播后发现会话音量为 0%, 已恢复到 100%", 30);
                }
            }
        }
    }

    if (g_rt.state != BQMS_PLAYING) return;

    // 1) 播完: 解码器 EOF 且缓冲排空
    if (g_rt.finishFlag) {
        const long long pos = BqmsNowPosLocked(now);
        const bool drained = (g_out.Padding() == 0);
        if (drained && (g_rt.dur <= 0 || pos >= g_rt.dur - BQMS_END_GUARD)) {
            g_rt.finishFlag = 0;
            BqmsAdvanceLocked(true);
            return;
        }
    }

    // 2) 渲染写入异常: 按当前位置重开(位置语义不变)
    if (g_rt.renderErr >= 3) {
        g_rt.renderErr = 0;
        const long long pos = BqmsNowPosLocked(now);
        BqmsLogDedup("rendererr", "渲染写入异常, 按当前位置重开: " + BqmsW2U(g_rt.curFile) +
                     " pos=" + BqmsS(pos), 10);
        if (!BqmsRecoverLocked(pos)) return;
        return;
    }
}

static DWORD WINAPI BqmsWatchProc(LPVOID param) {
    (void)param;
    while (g_run.load()) {
        BqmsWatchStep();
        Sleep(BQMS_WATCH_TICK);
    }
    return 0;
}
// ============================================================================
// [11] 曲库扫描 (只扫第一层, 不递归; 自然序)
// ============================================================================
static long long BqmsFileTimeToUnix(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    unsigned long long t = u.QuadPart / 10000000ULL;
    if (t < 11644473600ULL) return 0;
    return (long long)(t - 11644473600ULL);
}

static bool BqmsEndsWithMp3(const std::wstring& name) {
    if (name.size() < 4) return false;
    return _wcsicmp(name.substr(name.size() - 4).c_str(), L".mp3") == 0;
}

// 对外显示名: 去掉 .mp3 后缀(曲库只收 mp3)。内部文件名一律保持完整, 磁盘操作不受影响。
// 放在后端而不仅靠前端: 浏览器缓存了旧页面时, 也能拿到不带后缀的名字。
static std::wstring BqmsStripExt(const std::wstring& n) {
    if (n.size() > 4 && BqmsEndsWithMp3(n)) return n.substr(0, n.size() - 4);
    return n;
}

static int BqmsScanLocked() {
    std::vector<BqmsTrack> list;
    if (g_musicDir.empty()) {
        g_rt.tracks.clear();
        return 0;
    }
    std::wstring pattern = g_musicDir + L"*.mp3";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring name = fd.cFileName;
            if (!BqmsEndsWithMp3(name)) continue;
            BqmsTrack t;
            t.name = name;
            t.size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            t.mtime = BqmsFileTimeToUnix(fd.ftLastWriteTime);
            list.push_back(t);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(list.begin(), list.end(), [](const BqmsTrack& a, const BqmsTrack& b) {
        return BqmsNatLess(a.name, b.name);
    });
    g_rt.tracks = list;

    // 重新定位当前曲: 文件被删则标记, 播放继续到自然结束(D1)
    if (!g_rt.curFile.empty()) {
        g_rt.idx = -1;
        g_rt.fileGone = 1;
        for (size_t i = 0; i < g_rt.tracks.size(); ++i) {
            if (_wcsicmp(g_rt.tracks[i].name.c_str(), g_rt.curFile.c_str()) == 0) {
                g_rt.idx = (int)i;
                g_rt.fileGone = 0;
                break;
            }
        }
    }
    return (int)g_rt.tracks.size();
}

// ============================================================================
// [12] JSON 构造 (调用者持锁)
// ============================================================================
static std::string BqmsBuildStateLocked() {
    ULONGLONG now = GetTickCount64();
    long long pos = BqmsNowPosLocked(now);
    std::string j;
    j.reserve(320);
    j  = "{\"ok\":1";
    j += ",\"state\":\"" + std::string(BqmsStateName(g_rt.state)) + "\"";
    j += ",\"file\":\"" + BqmsJsonEsc(BqmsW2U(g_rt.curFile)) + "\"";
    j += ",\"idx\":" + BqmsS(g_rt.idx);
    j += ",\"pos\":" + BqmsS(pos);
    j += ",\"dur\":" + BqmsS(g_rt.dur);
    int effVol = (g_rt.volTarget == "session" && g_rt.sessVolKnown) ? g_rt.sessVolCache : g_rt.volumeCache;
    j += ",\"volume\":" + BqmsS(effVol);
    j += ",\"volMaster\":" + BqmsS(g_rt.volumeCache);
    j += ",\"volSession\":" + BqmsS(g_rt.sessVolKnown ? g_rt.sessVolCache : -1);
    j += ",\"posSource\":\"" + BqmsJsonEsc(g_rt.posSource) + "\"";
    j += ",\"mute\":" + BqmsS(g_rt.mute ? 1 : 0);
    j += ",\"mode\":\"" + BqmsJsonEsc(g_rt.mode) + "\"";
    j += ",\"count\":" + BqmsS((long long)g_rt.tracks.size());
    j += ",\"error\":\"" + BqmsJsonEsc(g_rt.errText) + "\"";
    j += ",\"t\":" + BqmsU(now);
    j += ",\"seq\":" + BqmsU(g_rt.seq);
    j += ",\"errCode\":\"" + BqmsJsonEsc(g_rt.errCode) + "\"";
    j += ",\"source\":\"" + BqmsJsonEsc(g_rt.source) + "\"";
    j += ",\"switchMs\":" + BqmsS(g_rt.switchMs);
    j += ",\"stalled\":0";    // 新引擎不存在"卡死复位", 恒 0(保留键以免前端/面板读空)
    j += ",\"seeking\":0";    // 定位在解码器内部完成, 无静音空窗, 恒 0
    j += ",\"mciDur\":0";     // 已移除 MCI, 恒 0(保留键兼容调试面板)
    j += ",\"fileGone\":" + BqmsS(g_rt.fileGone ? 1 : 0);
    // mfReady 保留原名以免前端/旧面板读空，语义改为"当前解码通道是否可用"
    const bool         decOk  = (g_decoder == "ffmpeg") ? g_ffReady.load() : g_mfReady;
    const std::string& decWhy = (g_decoder == "ffmpeg") ? g_ffWhy : g_mfWhy;
    j += ",\"decoder\":\"" + BqmsJsonEsc(g_decoder) + "\"";
    j += ",\"decoderCfg\":\"" + BqmsJsonEsc(g_decoderCfg) + "\"";
    j += ",\"mfReady\":" + std::string(decOk ? "1" : "0");
    if (!decWhy.empty()) j += ",\"mfWhy\":\"" + BqmsJsonEsc(decWhy) + "\"";
    j += ",\"ffAllow\":" + std::string(g_ffCfg.autoDownload ? "1" : "0");  // 是否允许页面手动触发下载
    if (g_ffFetching.load()) {
        j += ",\"ffFetching\":1";
        j += ",\"ffPct\":" + BqmsS((long long)g_ffProgress.load());
        std::lock_guard<std::mutex> lk(g_ffMtx);
        if (!g_ffStage.empty()) j += ",\"ffStage\":\"" + BqmsJsonEsc(g_ffStage) + "\"";
    }
    j += ",\"volTarget\":\"" + BqmsJsonEsc(g_rt.volTarget) + "\"";
    j += "}";
    return j;
}

static std::string BqmsBuildListLocked() {
    std::string dirU = BqmsW2U(g_musicDir);
    if (!dirU.empty() && dirU[dirU.size() - 1] == '\\') dirU.resize(dirU.size() - 1);

    ULONGLONG now = GetTickCount64();
    long long pos = BqmsNowPosLocked(now);

    std::string j;
    j.reserve(8192);
    j  = "{\"ok\":1";
    j += ",\"dir\":\"" + BqmsJsonEsc(dirU) + "\"";
    j += ",\"count\":" + BqmsS((long long)g_rt.tracks.size());
    j += ",\"missingDir\":0";
    j += ",\"t\":" + BqmsU(now);
    j += ",\"seq\":" + BqmsU(g_rt.seq);
    j += ",\"tracks\":[";
    for (size_t i = 0; i < g_rt.tracks.size(); ++i) {
        if (i) j += ",";
        const BqmsTrack& t = g_rt.tracks[i];
        long long d = 0;
        std::map<std::wstring, long long>::iterator it = g_rt.durCache.find(t.name);
        if (it != g_rt.durCache.end()) d = it->second;
        if ((int)i == g_rt.idx && d <= 0 && g_rt.dur > 0) d = g_rt.dur;
        int playing = ((int)i == g_rt.idx &&
                       (g_rt.state == BQMS_PLAYING || g_rt.state == BQMS_STARTING)) ? 1 : 0;
        j += "{\"name\":\"" + BqmsJsonEsc(BqmsW2U(t.name)) + "\"";
        j += ",\"size\":" + BqmsU(t.size);
        j += ",\"mtime\":" + BqmsS(t.mtime);
        j += ",\"dur\":" + BqmsS(d);
        j += ",\"playing\":" + BqmsS(playing);
        j += "}";
    }
    j += "]";
    // 内嵌状态(字段名按契约用 name)
    j += ",\"state\":{\"name\":\"" + BqmsJsonEsc(BqmsW2U(g_rt.curFile)) + "\"";
    j += ",\"state\":\"" + std::string(BqmsStateName(g_rt.state)) + "\"";
    j += ",\"pos\":" + BqmsS(pos);
    j += ",\"dur\":" + BqmsS(g_rt.dur);
    int effVol = (g_rt.volTarget == "session" && g_rt.sessVolKnown) ? g_rt.sessVolCache : g_rt.volumeCache;
    j += ",\"volume\":" + BqmsS(effVol);
    j += ",\"volMaster\":" + BqmsS(g_rt.volumeCache);
    j += ",\"volSession\":" + BqmsS(g_rt.sessVolKnown ? g_rt.sessVolCache : -1);
    j += ",\"mute\":" + BqmsS(g_rt.mute ? 1 : 0);
    j += ",\"mode\":\"" + BqmsJsonEsc(g_rt.mode) + "\"}";
    j += "}";
    return j;
}

static std::string BqmsBuildProbeLocked() {
    std::string dirU = BqmsW2U(g_musicDir);
    // 解码能力: mfReady 语义为"当前 decoder 通道是否可用", 另给出 decoder 名称
    const bool decOk = (g_decoder == "ffmpeg") ? g_ffReady.load() : g_mfReady;

    std::string j = "{\"ok\":1";
    j += ",\"dir\":\"" + BqmsJsonEsc(dirU) + "\"";
    j += ",\"count\":" + BqmsS((long long)g_rt.tracks.size());
    j += ",\"hasAudioDevice\":" + std::string(BqmsHasAudioDevice() ? "1" : "0");
    j += ",\"volume\":" + BqmsS(g_rt.volumeCache);
    j += ",\"volSession\":" + BqmsS(g_rt.sessVolKnown ? g_rt.sessVolCache : -1);
    j += ",\"posSource\":\"" + BqmsJsonEsc(g_rt.posSource) + "\"";
    j += ",\"mute\":" + BqmsS(g_rt.mute ? 1 : 0);
    j += ",\"dllReady\":1";
    j += ",\"mciReady\":0";
    j += ",\"decoder\":\"" + BqmsJsonEsc(g_decoder) + "\"";
    j += ",\"decoderCfg\":\"" + BqmsJsonEsc(g_decoderCfg) + "\"";
    j += ",\"mfReady\":" + std::string(decOk ? "1" : "0");
    j += ",\"pathMode\":\"" + BqmsJsonEsc(g_rt.source.empty() ? "none" : g_rt.source) + "\"";
    j += ",\"mciDriver\":\"\"";
    j += ",\"seq\":" + BqmsU(g_rt.seq);
    j += ",\"t\":" + BqmsU(GetTickCount64());
    j += "}";
    return j;
}

// 调试面板数据: 状态 JSON + music.log 尾部(最多 8KB), 纯只读, 不参与播放逻辑
static std::string BqmsBuildDebugLocked() {
    std::string tail;
    {
        std::lock_guard<std::mutex> lk(g_logMtx);
        HANDLE h = CreateFileW(BqmsLogPath().c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER fsz;
            fsz.QuadPart = 0;
            if (GetFileSizeEx(h, &fsz) && fsz.QuadPart > 0) {
                const long long want = 8192;
                long long start = (fsz.QuadPart > want) ? (fsz.QuadPart - want) : 0;
                LARGE_INTEGER off;
                off.QuadPart = start;
                if (SetFilePointerEx(h, off, NULL, FILE_BEGIN)) {
                    long long cnt = fsz.QuadPart - start;
                    std::vector<char> buf((size_t)cnt + 1, 0);
                    DWORD rd = 0;
                    if (ReadFile(h, &buf[0], (DWORD)cnt, &rd, NULL) && rd > 0) {
                        std::string all(&buf[0], (size_t)rd);
                        size_t nl = all.find('\n');       // 截断在整行处, 避免半行
                        if (start > 0 && nl != std::string::npos) all.erase(0, nl + 1);
                        tail = all;
                    }
                }
            }
            CloseHandle(h);
        }
    }
    std::string st = BqmsBuildStateLocked();
    if (!st.empty() && st[st.size() - 1] == '}') st.resize(st.size() - 1);
    st += ",\"logTail\":\"" + BqmsJsonEsc(tail) + "\"}";
    return st;
}

// ============================================================================
// [13] API 分发
// ============================================================================
static std::string BqmsFailJson(const std::string& code, const std::string& text, unsigned long long seq) {
    std::string j = "{\"ok\":0";
    j += ",\"err\":\"" + BqmsJsonEsc(text) + "\"";
    j += ",\"errCode\":\"" + BqmsJsonEsc(code) + "\"";
    j += ",\"seq\":" + BqmsU(seq);
    j += ",\"t\":" + BqmsU(GetTickCount64());
    j += "}";
    return j;
}

// 按名字找曲目: 先比完整文件名, 再比去掉 .mp3 的显示名。
// 前端(含缓存了旧页面的前端)可能只发显示名, 这里统一兜住。
static int BqmsFindTrackLocked(const std::wstring& fileW) {
    for (size_t i = 0; i < g_rt.tracks.size(); ++i) {
        if (_wcsicmp(g_rt.tracks[i].name.c_str(), fileW.c_str()) == 0) return (int)i;
    }
    const std::wstring bare = BqmsStripExt(fileW);
    for (size_t i = 0; i < g_rt.tracks.size(); ++i) {
        if (_wcsicmp(BqmsStripExt(g_rt.tracks[i].name).c_str(), bare.c_str()) == 0) return (int)i;
    }
    return -1;
}

static std::string BqmsDispatch(const std::string& body) {
    BqmsParams kv = BqmsParseBody(body);
    std::string action = BqmsGet(kv, "action");
    if (action.empty()) action = "state";

    std::lock_guard<std::mutex> lk(g_mtx);
    std::string code, text;

    if (action == "state") {
        return BqmsBuildStateLocked();
    }
    if (action == "list") {
        BqmsScanLocked();
        return BqmsBuildListLocked();
    }
    if (action == "refresh") {
        BqmsScanLocked();
        g_rt.seq++;
        return BqmsBuildListLocked();
    }
    if (action == "probe") {
        return BqmsBuildProbeLocked();
    }
    if (action == "debug") {
        return BqmsBuildDebugLocked();
    }

    if (action == "play") {
        std::string fileU = BqmsGet(kv, "file");
        if (fileU.empty()) return BqmsFailJson("E_BAD_PARAM", "file 参数为空", g_rt.seq);
        std::wstring fileW = BqmsU2W(fileU);
        int target = BqmsFindTrackLocked(fileW);
        if (target < 0) {
            BqmsScanLocked();                 // 曲库可能还没扫到, 先扫一次
            target = BqmsFindTrackLocked(fileW);
        }
        if (target < 0) return BqmsFailJson("E_FILE_GONE", "文件已不在曲库: " + fileU, g_rt.seq);

        if (!BqmsSwitchLocked(target, code, text)) {
            return BqmsFailJson(code.empty() ? "E_OPEN_FAIL" : code,
                                text.empty() ? g_rt.errText : text, g_rt.seq);
        }
        g_rt.openFailCount = 0;
        return BqmsBuildStateLocked();
    }

    if (action == "toggle") {
        if (g_rt.state == BQMS_PLAYING || g_rt.state == BQMS_STARTING) {
            if (!BqmsPauseLocked(code, text)) return BqmsFailJson(code, text, g_rt.seq);
        } else if (g_rt.state == BQMS_PAUSED) {
            if (!BqmsResumeLocked(code, text)) return BqmsFailJson(code, text, g_rt.seq);
        } else {
            if (g_rt.tracks.empty()) return BqmsFailJson("E_FILE_GONE", "曲库为空", g_rt.seq);
            int target = (g_rt.idx >= 0) ? g_rt.idx : 0;
            if (!BqmsSwitchLocked(target, code, text))
                return BqmsFailJson(code.empty() ? "E_OPEN_FAIL" : code, text, g_rt.seq);
        }
        return BqmsBuildStateLocked();
    }

    if (action == "pause") {
        if (!BqmsPauseLocked(code, text)) return BqmsFailJson(code, text, g_rt.seq);
        return BqmsBuildStateLocked();
    }
    if (action == "resume") {
        if (!BqmsResumeLocked(code, text)) return BqmsFailJson(code, text, g_rt.seq);
        return BqmsBuildStateLocked();
    }
    if (action == "stop") {
        BqmsStopLocked(code, text);
        if (!code.empty()) return BqmsFailJson(code, text, g_rt.seq);
        return BqmsBuildStateLocked();
    }
    if (action == "next" || action == "prev") {
        if (!BqmsNextPrevLocked(action == "next" ? 1 : -1, code, text))
            return BqmsFailJson(code, text, g_rt.seq);
        return BqmsBuildStateLocked();
    }
    if (action == "seek") {
        long long ms = _wtoi64(BqmsU2W(BqmsGet(kv, "pos")).c_str());
        if (!BqmsSeekLocked(ms, code, text)) return BqmsFailJson(code, text, g_rt.seq);
        return BqmsBuildStateLocked();
    }
    if (action == "volume") {
        int v = BqmsGetInt(kv, "v", -1);
        if (v < 0 || v > 100) return BqmsFailJson("E_BAD_PARAM", "音量越界(0..100)", g_rt.seq);
        std::string target = BqmsGet(kv, "target");
        if (target.empty()) target = "master";
        if (target == "session") {
            g_rt.desiredSessionVol = v;
            g_rt.volTarget = "session";
            bool applied = BqmsSessionSet(v);
            g_rt.seq++;
            if (!applied) {
                // 停止态没有音频会话: 缓存目标值, 起播后自动重应用(C3)
                std::string j = BqmsBuildStateLocked();
                j.erase(j.size() - 1);
                j += ",\"sessionApplied\":0}";
                return j;
            }
            // 设置成功要把缓存同步成新值, 否则 state 回旧值会让前端滑块弹回去
            g_rt.sessVolCache = v;
            g_rt.sessVolKnown = true;
        } else {
            g_rt.volTarget = "master";
            if (!BqmsMasterSet(v)) return BqmsFailJson("E_NO_AUDIO", "系统音量设置失败(无输出设备?)", g_rt.seq);
            int nv = g_rt.volumeCache;
            bool nm = g_rt.mute;
            if (BqmsMasterGet(nv, nm)) { g_rt.volumeCache = nv; g_rt.mute = nm; g_rt.volKnown = true; }
            g_rt.seq++;
        }
        return BqmsBuildStateLocked();
    }
    if (action == "mute") {
        int m = BqmsGetInt(kv, "m", -1);
        if (m != 0 && m != 1) return BqmsFailJson("E_BAD_PARAM", "m 只能是 0 或 1", g_rt.seq);
        if (!BqmsMasterMute(m == 1)) return BqmsFailJson("E_NO_AUDIO", "静音设置失败(无输出设备?)", g_rt.seq);
        // 静音与音量分离存储: 静音时保留音量值(C5)
        int nv = g_rt.volumeCache;
        bool nm = g_rt.mute;
        if (BqmsMasterGet(nv, nm)) { g_rt.volumeCache = nv; g_rt.mute = nm; }
        else g_rt.mute = (m == 1);
        g_rt.volKnown = true;
        g_rt.seq++;
        return BqmsBuildStateLocked();
    }
    // 页面下载按钮触发的联网获取: 这是唯一会下载 ffmpeg 的入口(启动时不再自动下载)
    if (action == "ffget") {
        code.clear();
        text.clear();
        if (g_ffFetching.load()) return BqmsFailJson("E_BUSY", "正在下载中, 请稍候", g_rt.seq);
        if (!g_ffCfg.autoDownload) return BqmsFailJson("E_DISABLED", "auto_download=0, 已禁止联网下载", g_rt.seq);

        std::wstring exe;
        std::string  why;
        if (BqmsFFProbe(g_musicDir, exe, why)) {   // 已经有了就不用下
            g_ffExe = exe;
            g_ffReady.store(true);
            g_ffWhy.clear();
            g_rt.seq++;
            return BqmsBuildStateLocked();
        }
        // exchange 返回的是"改之前的值": 之前已是 true 才算别人在跑, 否则本调用抢占成功
        if (g_ffFetching.exchange(true)) return BqmsFailJson("E_BUSY", "正在下载中, 请稍候", g_rt.seq);
        HANDLE h = CreateThread(NULL, 0, BqmsFFFetchProc, NULL, 0, NULL);
        if (!h) {
            g_ffFetching.store(false);
            return BqmsFailJson("E_SYS", "下载线程创建失败", g_rt.seq);
        }
        CloseHandle(h);
        BqmsLog("用户点击下载 FFmpeg: 启动获取线程 (GitHub 优先, 5 秒无进展自动切 Gitee)");
        g_rt.seq++;
        return BqmsBuildStateLocked();
    }
    if (action == "decoder") {
        std::string d = BqmsGet(kv, "d");
        if (d.empty()) d = BqmsGet(kv, "decoder");
        if (!BqmsSwitchDecoderLocked(d, code, text))
            return BqmsFailJson(code, text, g_rt.seq);
        return BqmsBuildStateLocked();
    }
    if (action == "mode") {
        std::string m = BqmsGet(kv, "m");
        if (m.empty()) m = BqmsGet(kv, "mode");
        if (m != "list" && m != "single" && m != "order")
            return BqmsFailJson("E_BAD_PARAM", "mode 只能是 list|single|order", g_rt.seq);
        g_rt.mode = m;
        g_rt.seq++;
        return BqmsBuildStateLocked();
    }

    return BqmsFailJson("E_BAD_PARAM", "未知 action: " + action, g_rt.seq);
}

// ============================================================================
// [14] 页面
//   移动优先(max-width 720) + 宽屏两栏(>=900px 左曲库右播放);
//   进度只用服务端 pos + rAF 外推(不用 CSS transition 双重平滑);
//   点击后 pending 500ms, 请求失败保持上次状态并显示"重连中";
//   曲库最多渲染 300 首, 超出显示提示。
//   说明: 整页用 std::string 拼接, 不用 _snprintf_s 做整页格式化,
//         因此 CSS 里的 % 不需要写成 %%, 从根上避开"漏一个整页空白"。
// ============================================================================
static std::string BqmsBuildPage(const char* siteNameUtf8) {
    std::string dirU;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        dirU = BqmsW2U(g_musicDir);
    }
    if (!dirU.empty() && dirU[dirU.size() - 1] == '\\') dirU.resize(dirU.size() - 1);

    std::string site = (siteNameUtf8 && siteNameUtf8[0]) ? std::string(siteNameUtf8)
                                                         : std::string("LAN Remote Control");
    std::string siteH = BqmsHtmlEsc(site);
    std::string dirJs = BqmsJsonEsc(dirU);      // JSON 转义同时适用于 JS 双引号字符串
    std::string dirH  = BqmsHtmlEsc(dirU);

    std::string page;
    page.reserve(24576);

    page += R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>)HTML";
    page += siteH;
    page += R"HTML( - 音乐</title>
<link rel="icon" href="/favicon.ico?v=2" type="image/x-icon">
<style>
:root{--bg:#f2f5fa;--panel:#ffffff;--card:#ffffff;--line:#e1e6ef;--txt:#1b2330;--dim:#6b7482;--acc:#0a6cf0;--acc2:#0d9488;--r:14px}
*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent}
body{font-family:system-ui,-apple-system,"Segoe UI","PingFang SC","Microsoft YaHei",sans-serif;background:
radial-gradient(900px 520px at 12% -6%,rgba(10,108,240,.09),transparent 62%),
radial-gradient(760px 480px at 88% 4%,rgba(13,148,136,.07),transparent 66%),var(--bg);
color:var(--txt);-webkit-font-smoothing:antialiased;min-height:100vh}
.app{max-width:720px;margin:0 auto;display:flex;flex-direction:column;min-height:100vh}
@media(min-width:900px){.app{max-width:1120px}}
.topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;background:rgba(255,255,255,.92);border-bottom:1px solid var(--line);position:sticky;top:0;z-index:10;backdrop-filter:blur(8px)}
.back{display:flex;align-items:center;gap:5px;border:none;cursor:pointer;background:var(--acc);color:#fff;font-size:13px;padding:7px 13px;border-radius:999px;font-family:inherit}
.back:active{transform:scale(.96)}
.title{font-size:16px;font-weight:600}
.subtitle{font-size:12px;color:var(--dim);display:none}
@media(min-width:900px){.subtitle{display:inline}}
.live{margin-left:auto;display:flex;align-items:center;gap:6px;font-size:11px;color:var(--acc2);background:rgba(13,148,136,.08);border:1px solid rgba(13,148,136,.22);padding:5px 9px;border-radius:999px;white-space:nowrap}
.live.off{color:#6b7482;background:#f5f7fb;border-color:#e1e6ef}
.live .dot{width:6px;height:6px;border-radius:50%;background:currentColor;box-shadow:0 0 0 0 rgba(53,208,192,.5);animation:pulse 2s infinite}
@keyframes pulse{0%{box-shadow:0 0 0 0 rgba(53,208,192,.45)}70%{box-shadow:0 0 0 7px rgba(53,208,192,0)}100%{box-shadow:0 0 0 0 rgba(53,208,192,0)}}
.body{display:flex;flex-direction:column;flex:1;min-height:0}
@media(min-width:900px){.body{display:grid;grid-template-columns:1fr 336px;align-items:stretch}}
.side{display:flex;flex-direction:column;gap:8px;padding:12px 14px 4px}
@media(min-width:900px){.side{border-left:1px solid var(--line);padding:16px 22px;align-items:center;background:linear-gradient(180deg,rgba(255,255,255,.6),transparent 70%)}}
.now{display:flex;align-items:center;gap:12px;padding:12px;background:linear-gradient(160deg,#ffffff,#f9fbfe);border:1px solid var(--line);border-radius:var(--r);box-shadow:0 10px 26px rgba(20,30,50,.08);width:100%}
.cover{flex:none;display:grid;place-items:center;color:rgba(255,255,255,.9);border-radius:10px;font-size:20px;box-shadow:0 6px 16px rgba(10,132,255,.28)}
.cover.c1{background:linear-gradient(135deg,#0a84ff,#35d0c0)}
.cover.c2{background:linear-gradient(150deg,#123a63,#2d7ff9)}
.cover.c3{background:linear-gradient(140deg,#0f5c55,#35d0c0)}
.cover.c4{background:linear-gradient(165deg,#1b2a44,#4a8fe0)}
.cover.c5{background:linear-gradient(135deg,#08345c,#1fa9c8)}
.now .cover{width:56px;height:56px}
@media(min-width:900px){.now .cover{display:none}}
.meta{min-width:0;flex:1}
.meta .n{font-size:14.5px;font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.meta .s{font-size:11.5px;color:var(--dim);margin-top:3px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.eq{display:flex;align-items:flex-end;gap:3px;height:14px;margin-top:7px}
.eq i{display:block;width:3px;background:linear-gradient(180deg,var(--acc2),var(--acc));border-radius:2px;height:6px;animation:eq .9s ease-in-out infinite alternate;animation-play-state:paused}
.eq i:nth-child(2){animation-delay:.18s;height:11px}
.eq i:nth-child(3){animation-delay:.34s;height:8px}
.eq i:nth-child(4){animation-delay:.52s;height:13px}
.eq.on i{animation-play-state:running}
@keyframes eq{from{transform:scaleY(.45)}to{transform:scaleY(1)}}
.prog{width:100%;padding:0 2px}
/* 轨道视觉 8px, 触摸命中区靠上下透明 padding 撑到 44px(拇指好抓, 但外观不臃肿) */
.bar{position:relative;box-sizing:content-box;height:8px;padding:18px 0;border-radius:8px;background:#e3e8f1;background-clip:content-box;cursor:pointer;touch-action:none}
.bar .fill{position:absolute;left:0;top:18px;height:8px;border-radius:8px;background:linear-gradient(90deg,var(--acc),var(--acc2));width:0}
/* knob 是 .fill 的子元素, 参照的是 8px 高的 fill 而不是 44px 的 .bar:
   用 top:50% + translateY(-50%) 才能落在轨道中线上(写成 top:22px 会偏下 18px) */
.bar .knob{position:absolute;right:-8px;top:50%;width:16px;height:16px;border-radius:50%;background:var(--acc);transform:translateY(-50%);box-shadow:0 0 0 3px #ffffff,0 2px 6px rgba(20,30,50,.20)}
.times{display:flex;justify-content:space-between;font-size:11px;color:var(--dim);margin-top:4px;font-variant-numeric:tabular-nums}
.ctrl{display:flex;align-items:center;justify-content:center;gap:18px;padding:10px 2px 2px;width:100%}
.cbtn{border:none;background:transparent;cursor:pointer;color:#48525f;width:34px;height:34px;display:grid;place-items:center;border-radius:10px;font-size:17px}
.cbtn:active{background:rgba(10,108,240,.08)}
.play{width:52px;height:52px;border-radius:50%;border:none;cursor:pointer;background:linear-gradient(145deg,var(--acc),#39c9ff);display:grid;place-items:center;box-shadow:0 8px 22px rgba(10,108,240,.28);color:#fff;font-size:17px}
.play:active{transform:scale(.96)}
.play.busy{opacity:.7;pointer-events:none}
/* 停止: 与播放键同为 52px 正圆, 深底 + 方块图标, 无文字 */
.stopbtn{flex:none;width:52px;height:52px;border-radius:50%;border:1px solid #e1e6ef;background:#ffffff;display:grid;place-items:center;cursor:pointer;color:#e0453f;transition:background .15s,border-color .15s,transform .1s}
.stopbtn svg{width:18px;height:18px;display:block;pointer-events:none}
.stopbtn:active{transform:scale(.96);background:#fdecea;border-color:rgba(224,69,63,.45)}
.stopbtn.dim{opacity:.45}
.mode{font-size:11px;color:#5b6572;border:1px solid #e1e6ef;background:#ffffff;padding:5px 9px;border-radius:999px;cursor:pointer;white-space:nowrap;font-family:inherit}
.mode.on{color:var(--acc2);border-color:rgba(13,148,136,.30);background:rgba(13,148,136,.08)}
.vol{display:flex;align-items:center;gap:9px;padding:0 2px;width:100%;position:relative}
.vol .vic{color:#5b6572;font-size:15px;width:18px;text-align:center;cursor:pointer;user-select:none}
/* 音量滑轨同样 8px 视觉 + 44px 触摸命中区 */
.slider{position:relative;flex:1;box-sizing:content-box;height:8px;padding:18px 0;border-radius:8px;background:#e3e8f1;background-clip:content-box;cursor:pointer;touch-action:none}
.slider .s-fill{position:absolute;left:0;top:18px;height:8px;border-radius:8px;background:linear-gradient(90deg,var(--acc),var(--acc2));width:0}
.slider .s-knob{position:absolute;top:50%;width:16px;height:16px;border-radius:50%;background:var(--acc);transform:translate(-50%,-50%);box-shadow:0 0 0 3px #ffffff,0 2px 6px rgba(20,30,50,.20);left:0}
.vnum{font-size:11px;color:#5b6572;width:34px;text-align:right;font-variant-numeric:tabular-nums}
.vscope{font-size:10.5px;color:#6b7482;border:1px solid #e1e6ef;border-radius:999px;padding:4px 8px;cursor:pointer;white-space:nowrap;background:#ffffff;font-family:inherit}
.vscope.on{color:var(--acc2);border-color:rgba(13,148,136,.30);background:rgba(13,148,136,.08)}
/* 解码方式: 用户自己选, 不可用只提示不代改 */
.dec{display:flex;align-items:center;gap:6px;flex-wrap:wrap;margin-top:10px}
.declab{font-size:10.5px;color:#707a88;white-space:nowrap}
.dbtn{font-size:10.5px;color:#6b7482;border:1px solid #e1e6ef;border-radius:999px;padding:4px 9px;cursor:pointer;white-space:nowrap;background:#ffffff;font-family:inherit}
.dbtn.on{color:var(--acc2);border-color:rgba(13,148,136,.30);background:rgba(13,148,136,.08)}
.dbtn.bad{color:#c2453b;border-color:rgba(224,69,63,.35);background:rgba(224,69,63,.06)}
.decwhy{font-size:10.5px;color:#d4392f;margin-top:5px;line-height:1.45;white-space:pre-wrap}
/* 下载按钮: 圆形、纯图标、无文字 */
.dlbtn{width:26px;height:26px;border-radius:50%;border:1px solid #e1e6ef;background:#ffffff;color:#6b7482;
  display:inline-flex;align-items:center;justify-content:center;padding:0;cursor:pointer;font-family:inherit;
  flex:0 0 auto;transition:color .15s,border-color .15s}
.dlbtn:hover{color:var(--acc2);border-color:rgba(13,148,136,.35)}
.dlbtn.busy{color:var(--acc2);border-color:rgba(13,148,136,.4);cursor:default}
.dlbtn.busy svg{animation:dlspin 1.1s linear infinite}
@keyframes dlspin{to{transform:rotate(360deg)}}
.list{display:flex;flex-direction:column;min-height:0;padding:8px 14px 16px;flex:1}
@media(min-width:900px){.list{padding:16px 6px 16px 18px;order:1}.side{order:2}}
.lh{display:flex;align-items:center;gap:8px;padding:0 2px 6px;flex:none}
.lh b{font-size:13px;font-weight:600}
.lh .cnt{font-size:11px;color:#6b7482;background:#f5f7fb;border:1px solid #e1e6ef;padding:2px 7px;border-radius:6px}
.lh .btn{font-size:11px;color:#3d4653;background:#f5f7fb;border:1px solid #e1e6ef;padding:5px 9px;border-radius:8px;cursor:pointer;font-family:inherit}
.lh .btn+.btn{margin-left:6px}
/* 圆形图标按钮: 一键复制曲库完整路径, 无文字只放 copy 图标, 靠 margin-left:auto 贴右 */
.lh .circlebtn{margin-left:auto;flex:none;width:30px;height:30px;padding:0;display:inline-flex;align-items:center;justify-content:center;border:1px solid #e1e6ef;border-radius:50%;background:#f5f7fb;color:#3d4653;cursor:pointer;font-family:inherit;-webkit-tap-highlight-color:transparent;transition:color .15s,border-color .15s,background .15s}
.lh .circlebtn svg{width:15px;height:15px;display:block;pointer-events:none}
.lh .circlebtn:active{background:#eaf0f8;color:#0d9488;border-color:rgba(13,148,136,.35)}
.lh .circlebtn.ok{color:#0d9488;border-color:rgba(13,148,136,.4)}
.pathline{font-size:10.5px;color:#707a88;padding:0 2px 8px;font-family:Consolas,monospace;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;flex:none}
.rows{flex:1;min-height:0;overflow:auto;border-top:1px solid #e5eaf2;-webkit-overflow-scrolling:touch}
.row{display:flex;align-items:center;gap:10px;padding:9px 6px;border-bottom:1px solid #e9edf4;position:relative;cursor:pointer}
.row:active{background:#f5f8fd}
.row .idx{width:18px;text-align:center;font-size:11px;color:#707a88;font-variant-numeric:tabular-nums;flex:none}
.row .rn{flex:1;min-width:0;font-size:13px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;color:#232c38}
.row .rd{font-size:11px;color:#6b7482;font-variant-numeric:tabular-nums;flex:none}
.row.on{background:linear-gradient(90deg,rgba(10,108,240,.10),rgba(10,108,240,0) 72%)}
.row.on::before{content:"";position:absolute;left:0;top:6px;bottom:6px;width:3px;border-radius:3px;background:linear-gradient(180deg,var(--acc),var(--acc2))}
.row.on .rn{color:#0a6cf0;font-weight:600}
.row.gone .rn{color:#c2453b;text-decoration:line-through}
.empty{padding:26px 12px;text-align:center}
.empty .t{font-size:13px;color:#232c38}
.empty .s{font-size:10.5px;color:#6b7482;font-family:Consolas,monospace;word-break:break-all;margin-top:8px;line-height:1.6}
.empty .b{margin-top:14px;font-size:11px;color:#3d4653;border:1px solid #e1e6ef;background:#ffffff;padding:6px 14px;border-radius:8px;cursor:pointer;font-family:inherit}
.hint{font-size:11px;color:#6b7482;padding:8px 6px;text-align:center}
.toast{position:fixed;left:50%;bottom:34px;transform:translate(-50%,20px);background:#ffffff;color:#1b2330;border:1px solid #d8dfe9;box-shadow:0 8px 24px rgba(20,30,50,.14);border-radius:10px;padding:9px 16px;font-size:12.5px;opacity:0;transition:opacity .18s,transform .18s;pointer-events:none;z-index:60;max-width:88vw}
.toast.show{opacity:1;transform:translate(-50%,0)}
.offline{position:fixed;left:50%;top:58px;transform:translateX(-50%);background:#fff2f0;color:#b3261e;border:1px solid #f3c6c1;border-radius:999px;padding:5px 12px;font-size:11.5px;display:none;z-index:20}
.offline.show{display:block}
/* 右侧调试面板: 点"自检"滑出, 实时看状态字段 + music.log, 不占默认布局 */
.dbg{position:fixed;top:0;right:0;bottom:0;width:360px;max-width:94vw;background:#ffffff;border-left:1px solid #e1e6ef;box-shadow:-14px 0 34px rgba(20,30,50,.16);transform:translateX(101%);transition:transform .22s ease;z-index:70;display:flex;flex-direction:column;padding:10px 12px 12px}
.dbg.show{transform:none}
.dbgh{display:flex;align-items:center;gap:10px;padding:2px 2px 10px;border-bottom:1px solid #e9edf4;flex:none}
.dbgh b{font-size:13px;color:#1b2330;letter-spacing:.4px}
.dbgm{margin-left:auto;font-size:10.5px;color:#6b7482;font-family:Consolas,monospace}
.dbgx{font-size:11px;color:#3d4653;background:#f5f7fb;border:1px solid #e1e6ef;border-radius:8px;padding:5px 11px;cursor:pointer;font-family:inherit}
.dbgk{flex:none;display:grid;grid-template-columns:1fr 1fr;gap:6px 8px;padding:10px 2px;font-family:Consolas,monospace;font-size:11.5px}
.dbgk i{color:#707a88;font-style:normal;display:block;font-size:9.5px;letter-spacing:.5px;text-transform:uppercase}
.dbgk span{color:#232c38;display:block;word-break:break-all}
.dbgk span.good{color:#1a7f4b}
.dbgk span.warn{color:#c2453b}
.dbgt2{flex:none;font-size:10.5px;color:#707a88;padding:8px 2px 6px;border-top:1px solid #e9edf4}
.dbgl{flex:1;min-height:0;overflow:auto;margin:0;padding:8px;background:#fbfcfe;border:1px solid #e2e7f0;border-radius:8px;font-family:Consolas,monospace;font-size:10.5px;line-height:1.6;color:#4a5462;white-space:pre-wrap;word-break:break-all}
</style>
</head>
<body>
<div class="app">
  <div class="topbar">
    <button class="back" onclick="history.length>1?history.back():location.href='/';">&#8592; 返回</button>
    <span class="title">&#127925; 音乐</span>
    <span class="subtitle">远端静默后台播放 · 关闭本页不影响出声</span>
    <span class="live" id="badge"><i class="dot"></i><span id="badgeText">已停止</span></span>
  </div>
  <div class="offline" id="offline">连接中断, 重试中…</div>
  <div class="body">
    <aside class="side">
      <div class="now">
        <div class="cover c1" id="bigCover">&#9834;</div>
        <div class="meta">
          <div class="n" id="curName">未在播放</div>
          <div class="s" id="curSub">从下方曲库选一首开始</div>
          <div class="eq" id="eq"><i></i><i></i><i></i><i></i></div>
        </div>
      </div>
      <div class="prog">
        <div class="bar" id="bar"><div class="fill" id="fill"><span class="knob" id="knob"></span></div></div>
        <div class="times"><span id="tCur">00:00</span><span id="tDur">--:--</span></div>
      </div>
      <div class="ctrl">
        <button class="cbtn" id="bPrev" title="上一首">&#9198;</button>
        <button class="play" id="bPlay" title="播放/暂停">&#9654;</button>
        <button class="stopbtn" id="bStop" title="停止播放"><svg viewBox="0 0 20 20" fill="currentColor" aria-hidden="true"><rect x="0" y="0" width="20" height="20" rx="3"></rect></svg></button>
        <button class="cbtn" id="bNext" title="下一首">&#9197;</button>
        <button class="mode on" id="bMode">&#8635; 列表</button>
      </div>
      <div class="vol">
        <span class="vic" id="bMute" title="静音">&#128266;</span>
        <div class="slider" id="volBar"><div class="s-fill" id="vfill"></div><div class="s-knob" id="vknob"></div></div>
        <span class="vnum" id="vnum">--%</span>
        <button class="vscope" id="bScope" title="切换 系统音量 / 仅本曲">系统</button>
      </div>
      <div class="dec">
        <span class="declab">解码</span>
        <button class="dbtn" id="bDecAuto" title="自动: 系统支持就用 Media Foundation, 否则用 FFmpeg">自动</button>
        <button class="dbtn" id="bDecMf" title="只用系统 Media Foundation">系统 MF</button>
        <button class="dbtn" id="bDecFf" title="只用 FFmpeg">FFmpeg</button>
        <button class="dlbtn" id="bDl" title="联网下载 FFmpeg 组件" aria-label="联网下载 FFmpeg 组件" style="display:none"><svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 4v11"/><path d="M7.5 10.5 12 15l4.5-4.5"/><path d="M5 20h14"/></svg></button>
      </div>
      <div class="decwhy" id="decWhy"></div>
    </aside>
)HTML";
    // 首屏 HTML+CSS 段会撞 MSVC 单字符串 16K 上限(C2026), 在侧栏结束处切开, 拼接后等价
    page += R"HTML(
    <div class="list">
      <div class="lh">
        <b>曲库</b><span class="cnt" id="cnt">0 首</span>
        <button class="circlebtn" id="bCopyPath" title="复制曲库完整路径" aria-label="复制曲库完整路径"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><rect x="9" y="9" width="12" height="12" rx="2"></rect><path d="M5 15V5a2 2 0 0 1 2-2h10"></path></svg></button>
        <button class="btn" id="bProbe" title="环境自检">自检</button>
        <button class="btn" id="bRefresh">&#8635; 刷新</button>
      </div>
      <div class="pathline" id="path">扫描路径 )HTML";
    page += dirH;
    page += R"HTML(\</div>
      <div class="rows" id="rows"></div>
    </div>
  </div>
</div>
<div class="dbg" id="dbg">
  <div class="dbgh"><b>调试面板</b><span class="dbgm" id="dbgMode">实时 · 600ms</span><button class="dbgx" id="dbgClose">关闭</button></div>
  <div class="dbgk" id="dbgFields"></div>
  <div class="dbgt2">music.log（最近 8KB，越新越靠下）</div>
  <pre class="dbgl" id="dbgLog">点"自检"后开始刷新…</pre>
</div>
<div class="toast" id="toast"></div>
<script>
var API='/Music/api';
var DIR=")HTML";
    page += dirJs;
    page += "\";\n";
    page += R"HTML(
var LIMIT=300;
var st='stopped', dur=0, curName='', mode='list', vol=-1, mute=0;
var mfOk=1, mfWhy='', decoderName='mf', ffPct=0, ffFetching=0, ffStage='';
var decoderCfg='auto';   // ini 里用户选的档位; decoderName 是实际生效的通道
var ffAllow=1;           // ini auto_download: 0=连按钮也不允许下载
// 解码方式三选一的按钮态: 高亮"用户选的", 不可用时下方红字给原因, 绝不代用户改
function paintDec(){
  var map={auto:'bDecAuto',mf:'bDecMf',ffmpeg:'bDecFf'};
  for(var k in map){
    var b=$(map[k]); if(!b) continue;
    b.className='dbtn'+(decoderCfg===k?' on':'');
  }
  // 只有"选了 FFmpeg 但本机缺组件"时才出现下载按钮: 启动时不再自动下载, 由用户点它
  var dl=$('bDl');
  if(dl){
    var need = (decoderName==='ffmpeg' && !mfOk && ffAllow);
    dl.style.display = need ? 'inline-flex' : 'none';
    dl.className = 'dlbtn' + (ffFetching ? ' busy' : '');
    dl.title = ffFetching ? ('正在下载 '+(ffPct||0)+'%'+(ffStage?(' · '+ffStage):'')) : '联网下载 FFmpeg 组件';
  }
  var dw=$('decWhy');
  if(!dw) return;
  if(ffFetching){ dw.textContent='正在联网下载 FFmpeg 组件 '+(ffPct||0)+'%'+(ffStage?(' · '+ffStage):''); return; }
  if(mfOk){ dw.textContent=''; return; }
  var nm = (decoderName==='ffmpeg') ? 'FFmpeg' : 'Media Foundation';
  dw.textContent = (mfWhy||(nm+' 不可用'))+(ffAllow?'（可点上方圆形按钮下载，或切换解码方式）':'（已禁止联网下载，可切换解码方式）');
}
function pickDec(d){
  if(decoderCfg===d) return;
  decoderCfg=d; paint();
  toast('正在切换解码方式…');
  send('action=decoder&d='+encodeURIComponent(d)).then(function(j){
    if(j&&j.ok===0) toast(j.err||'切换失败');
    else toast('已切换: '+({auto:'自动',mf:'系统 MF',ffmpeg:'FFmpeg'}[d]||d));
  });
}
// 列表与当前曲只显示曲名, 去掉 .mp3 后缀; 协议里的 name/file 仍是完整文件名, 不影响播放
function disp(n){ return String(n||'').replace(/\.mp3$/i,''); }
var volMaster=-1, volSession=-1, posSource='tick';
var basePos=0, baseT=0, lastSeq=-1, seeking=0;
var pendingUntil=0, dragPos=-1, barDrag=false, volDrag=false;
var inFlight=false, failCount=0, offlineShown=false, inFlightT=0;
var scope='master', volTimer=null, volSeqWant=0;

function $(id){return document.getElementById(id);}
function fmt(ms){
  if(!ms||ms<0)return '--:--';
  var s=Math.floor(ms/1000), m=Math.floor(s/60); s=s%60;   // 向下取整: 326556ms 显示 05:26, 与播放器一致
  return (m<10?'0':'')+m+':'+(s<10?'0':'')+s;
}
function toast(msg){
  var t=$('toast'); t.textContent=msg; t.className='toast show';
  clearTimeout(t._h); t._h=setTimeout(function(){t.className='toast';},2200);
}
/* 每条请求 6 秒超时: 没有超时保护时一个挂起的请求会让 inFlight 永久为真,
   页面从此不再同步、进度条只靠本地外推 -> 就是"进度条与音频对不上"的根源之一 */
function post(body){
  var t0=performance.now(), ac=null, to=null;
  var opt={method:'POST',body:body,cache:'no-store'};
  try{
    if(window.AbortController){
      ac=new AbortController(); opt.signal=ac.signal;
      to=setTimeout(function(){ try{ ac.abort(); }catch(e){} },6000);
    }
  }catch(e){}
  function done(){ if(to){ clearTimeout(to); to=null; } }
  return fetch(API,opt).then(function(r){
    done();
    return r.json().then(function(j){ j._rtt=performance.now()-t0; return j; });
  },function(err){
    done();
    throw err;
  });
}
function busy(){ return performance.now()<pendingUntil; }
function setBadge(){
  var b=$('badge'), map={playing:'后台播放',starting:'起播中',paused:'已暂停',stopped:'已停止'};
  $('badgeText').textContent=map[st]||'已停止';
  b.className='live'+((st==='playing'||st==='starting')?'':' off');
}
function paint(){
  var playing=(st==='playing');
  $('eq').className=playing?'eq on':'eq';
  var b=$('bPlay');
  b.className='play'+(busy()?' busy':'');
  b.innerHTML = busy() ? '&#8987;' : (playing?'&#10074;&#10074;':'&#9654;');
  b.title = playing?'暂停':'播放';
  var sb=$('bStop');
  if(sb){ var idle=(st==='stopped'); sb.className='stopbtn'+(idle?' dim':''); sb.title=idle?'停止播放(当前未播放)':'停止播放'; }
  $('curName').textContent = curName ? disp(curName) : '未在播放';
  var sub = (st==='playing'?'后台播放中':st==='paused'?'已暂停':st==='starting'?'起播中':'已停止');
  var whyDef = (decoderName==='ffmpeg') ? 'FFmpeg 解码器未就绪' : '本机缺少 Media Foundation';
  if(ffFetching && !mfOk){
    $('curSub').textContent = '正在获取解码器 '+ffPct+'%';
  } else {
    $('curSub').textContent = mfOk
      ? (curName
          ? (sub+' · '+(mode==='single'?'单曲循环':mode==='order'?'顺序播放':'列表循环'))
          : '从下方曲库选一首开始')
      : ((mfWhy||whyDef)+' · 暂时无法播放');
  }
  $('tDur').textContent = dur>0?fmt(dur):'--:--';
  if(!volDrag){
    if(vol>=0){
      $('vnum').textContent=vol+'%';
      $('vfill').style.width=vol+'%';
      $('vknob').style.left=vol+'%';
    } else {
      $('vnum').textContent='--%';
    }
  }
  $('bScope').textContent = (scope==='session'?'仅本曲':'系统');
  $('bScope').className = 'vscope'+(scope==='session'?' on':'');
  $('bMute').innerHTML = mute? '&#128263;' : '&#128266;';
  var mo={list:'&#8635; 列表',single:'&#8634; 单曲',order:'&#8594; 顺序'};
  $('bMode').innerHTML=mo[mode]||mo.list;
  $('bMode').className='mode'+(mode!=='order'?' on':'');
  paintDec();
  setBadge();
}
function applyState(s,isPoll){
  if(!s||typeof s!=='object')return;
  if(s.ok===0){
    if(!isPoll) toast(s.err||'操作失败');
    return;
  }
  if(isPoll && typeof s.seq==='number' && typeof lastSeq==='number' && s.seq<lastSeq) return;
  if(typeof s.seq==='number') lastSeq=s.seq;
  st = s.state||'stopped';
  dur = s.dur||0;
  curName = s.file||'';
  mode = s.mode||'list';
  if(typeof s.volMaster==='number') volMaster=s.volMaster;
  if(typeof s.volSession==='number') volSession=s.volSession;
  mute = s.mute?1:0;
  if(typeof s.posSource==='string') posSource=s.posSource;
  seeking = 0;   // 新引擎在解码器内部定位, 没有静音空窗: 位置即声音, 进度条始终可外推
  // scope 由前端本地决定: 滑块显示的永远是"当前 scope 自己的真实音量",
  // 绝不再把某个 scope 的值当另一个 scope 的值(那是"在播但无声"的根源)
  vol = (scope==='session') ? volSession : volMaster;
  basePos = (s.pos||0) + ((s._rtt||0)/2);
  baseT = performance.now();
  if(typeof s.mfReady==='number'){ mfOk = s.mfReady?1:0; mfWhy = s.mfWhy||''; }
  decoderName = s.decoder || 'mf';
  if(typeof s.decoderCfg==='string' && s.decoderCfg) decoderCfg = s.decoderCfg;
  ffFetching = s.ffFetching ? 1 : 0;
  ffPct = (typeof s.ffPct==='number') ? s.ffPct : 0;
  ffStage = s.ffStage || '';
  if(typeof s.ffAllow==='number') ffAllow = s.ffAllow ? 1 : 0;
  if(s.fileGone&&s.file&&!isPoll) toast('当前文件已从曲库移除, 播完将自动切歌');
  paint();
  highlight();
}
)HTML";
    // 页面脚本过长会撞 MSVC 单字符串 16K 上限(C2026), 这里拆成两段拼回去
    page += R"HTML(
function localReset(){
  basePos=0; baseT=performance.now(); dragPos=-1;
  $('fill').style.width='0%';
  $('tCur').textContent='00:00';
}
function tick(){
  var now=performance.now();
  var pos = dragPos>=0 ? dragPos : (basePos+((st==='playing'&&!seeking)?(now-baseT):0));
  if(dur>0 && pos>dur) pos=dur;
  if(pos<0) pos=0;
  var pct = dur>0 ? Math.min(100,pos/dur*100) : (st==='stopped'?0:Math.min(100,pos/180000*100));
  $('fill').style.width = pct.toFixed(2)+'%';
  $('tCur').textContent = seeking ? '定位中…' : fmt(pos);
  var el=$('bPlay');
  if(busy()){ if(el.className.indexOf('busy')<0){ el.className='play busy'; el.innerHTML='&#8987;'; } }
  else if(el.className.indexOf('busy')>=0){ el.className='play'; el.innerHTML=(st==='playing')?'&#10074;&#10074;':'&#9654;'; }
  requestAnimationFrame(tick);
}
function send(body){
  return post(body).then(function(j){ applyState(j,false); return j; })
                  .catch(function(){ toast('请求失败, 请检查网络'); });
}
function fetchState(){
  var now=performance.now();
  if(inFlight && now-inFlightT<7000) return;   // 请求卡住最多占 7 秒, 之后强制让位, 避免永久停更
  inFlight=true; inFlightT=now;
  post('action=state').then(function(j){
    inFlight=false; failCount=0;
    if(offlineShown){ $('offline').className='offline'; offlineShown=false; }
    applyState(j,true);
  }).catch(function(){
    inFlight=false; failCount++;
    if(failCount>=3 && !offlineShown){ $('offline').className='offline show'; offlineShown=true; }
  });
}
function loadList(){
  post('action=list').then(function(j){
    if(!j||!j.ok){ toast(j&&j.err?j.err:'曲库读取失败'); return; }
    renderList(j);
  }).catch(function(){ toast('曲库读取失败'); });
}
function renderList(j){
  var tracks=j.tracks||[], dir=j.dir||'';
  $('path').textContent='扫描路径 '+dir+(dir?'\\':'');
  $('cnt').textContent=(j.count||0)+' 首';
  var rows=$('rows'); rows.innerHTML='';
  if(!tracks.length){
    var e=document.createElement('div'); e.className='empty';
    e.innerHTML='<div class="t">还没找到可播放的 mp3</div><div class="s"></div>'+
                '<button class="b">放好文件后点「刷新」</button>';
    e.querySelector('.s').textContent=dir;
    e.querySelector('.b').onclick=function(){ loadList(); };
    rows.appendChild(e);
    return;
  }
  var shown=tracks.slice(0,LIMIT);
  for(var i=0;i<shown.length;i++){
    var t=shown[i];
    var r=document.createElement('div'); r.className='row'; r.setAttribute('data-name',t.name);
    var idx=document.createElement('span'); idx.className='idx'; idx.textContent=(i+1);
    var rn=document.createElement('span'); rn.className='rn'; rn.textContent=disp(t.name);
    var rd=document.createElement('span'); rd.className='rd'; rd.textContent=(t.dur>0?fmt(t.dur):'--:--');
    r.appendChild(idx); r.appendChild(rn); r.appendChild(rd);
    r.onclick=(function(fileName){ return function(){
      localReset();
      st='starting'; pendingUntil=performance.now()+250; paint();
      send('action=play&file='+encodeURIComponent(fileName));
    };})(t.name);
    rows.appendChild(r);
  }
  if(tracks.length>LIMIT){
    var h=document.createElement('div'); h.className='hint';
    h.textContent='共 '+tracks.length+' 首, 仅显示前 '+LIMIT+' 首, 请用刷新/分批整理';
    rows.appendChild(h);
  }
  highlight();
}
function highlight(){
  var rs=$('rows').children;
  for(var i=0;i<rs.length;i++){
    var n=rs[i].getAttribute?rs[i].getAttribute('data-name'):null;
    if(!n)continue;
    var on = (curName && n===curName &&
              (st==='playing'||st==='paused'||st==='starting'));
    rs[i].className='row'+(on?' on':'');
  }
}
$('bPlay').onclick=function(){
  if(busy())return;
  pendingUntil=performance.now()+250;
  st = (st==='playing')?'paused':'starting';
  paint();
  send('action=toggle');
};
$('bNext').onclick=function(){ localReset(); pendingUntil=performance.now()+400; send('action=next'); };
$('bStop').onclick=function(){
  if(st==='stopped'){ toast('当前未在播放'); return; }
  localReset(); st='stopped'; pendingUntil=performance.now()+300; paint();
  send('action=stop'); toast('已停止播放');
};
$('bPrev').onclick=function(){ localReset(); pendingUntil=performance.now()+400; send('action=prev'); };
$('bMode').onclick=function(){
  var m = mode==='list'?'single':(mode==='single'?'order':'list');
  mode=m; paint();
  send('action=mode&m='+m);
};
$('bDecAuto').onclick=function(){ pickDec('auto'); };
$('bDecMf').onclick=function(){ pickDec('mf'); };
$('bDecFf').onclick=function(){ pickDec('ffmpeg'); };
// 圆形下载按钮: 唯一会联网下载 ffmpeg 的入口
$('bDl').onclick=function(){
  if(ffFetching || !ffAllow) return;
  ffFetching=1; paintDec();
  toast('开始下载 FFmpeg 组件…');
  send('action=ffget').then(function(j){
    if(j && j.ok===0){ ffFetching=0; paintDec(); toast(j.err||'下载启动失败'); return; }
    toast('已开始下载, 进度见下方');
  });
};
$('bRefresh').onclick=function(){ loadList(); toast('已重新扫描曲库'); };
/* 调试面板: 点"自检"从右侧滑出, 实时显示状态字段与 music.log, 手机/网页端都能直接看 */
var dbgOpen=0, dbgTimer=null;
function dbgField(k,v,cls){ return '<div><i>'+k+'</i><span'+(cls?' class="'+cls+'"':'')+'>'+v+'</span></div>'; }
function dbgRender(j){
  if(!j||!j.ok){ $('dbgFields').innerHTML=dbgField('error','调试接口返回失败','warn'); return; }
  var f='';
  f+=dbgField('state', (j.state||'-'), (j.state==='playing'?'good':(j.state==='stopped'?'':'warn')));
  f+=dbgField('file', j.file||'-');
  f+=dbgField('pos / dur', (j.pos||0)+' / '+(j.dur||0)+' ms');
  f+=dbgField('engine', 'MF+WASAPI', 'good');
  f+=dbgField('seeking', (j.seeking?'1 定位中':'0'), (j.seeking?'warn':''));
  f+=dbgField('stalled', String(j.stalled||0), ((j.stalled||0)>0?'warn':'good'));
  f+=dbgField('posSource', j.posSource||'-');
  f+=dbgField('switchMs', String(j.switchMs||0)+' ms');
  f+=dbgField('errCode', (j.errCode||'—'), (j.errCode?'warn':''));
  f+=dbgField('seq / t', String(j.seq||0)+' / '+String(j.t||0));
  $('dbgFields').innerHTML=f;
  var lg=$('dbgLog');
  var atEnd=Math.abs(lg.scrollHeight-lg.scrollTop-lg.clientHeight)<40;
  var txt=(j.logTail||'').replace(/\s+$/,'');
  lg.textContent = txt||'（暂无日志）';
  if(atEnd) lg.scrollTop=lg.scrollHeight;
}
function dbgPoll(){
  if(!dbgOpen) return;
  post('action=debug').then(function(j){ $('dbgMode').textContent='实时 · 600ms'; dbgRender(j); })
                        .catch(function(){ $('dbgMode').textContent='连接失败, 重试中…'; });
  dbgTimer=setTimeout(dbgPoll,600);
}
function dbgOpenPanel(){ dbgOpen=1; $('dbg').className='dbg show'; dbgPoll(); }
function dbgClosePanel(){ dbgOpen=0; $('dbg').className='dbg'; if(dbgTimer){ clearTimeout(dbgTimer); dbgTimer=null; } }
$('bProbe').onclick=function(){ if(dbgOpen) dbgClosePanel(); else dbgOpenPanel(); };
$('dbgClose').onclick=dbgClosePanel;
/* 局域网 http 下 navigator.clipboard 不可用(非安全上下文), 先走同步 execCommand 兜底 */
function bqCopyText(txt){
  var ok=false;
  try{
    var ta=document.createElement('textarea');
    ta.value=txt;
    ta.setAttribute('readonly','');
    ta.style.cssText='position:fixed;top:0;left:0;width:1px;height:1px;opacity:0;font-size:16px;border:0;padding:0';
    document.body.appendChild(ta);
    ta.focus(); ta.select();
    try{ ta.setSelectionRange(0,txt.length); }catch(e){}
    ok=document.execCommand('copy');
    document.body.removeChild(ta);
  }catch(e){ ok=false; }
  return ok;
}
$('bCopyPath').onclick=function(){
  var btn=this;
  var dir=(typeof DIR==='string')?DIR:'';
  if(!dir){ toast('曲库路径未知(目录创建失败)'); return; }
  var full=dir.replace(/[\\\/]+$/,'')+'\\';
  var mark=function(){ btn.className='circlebtn ok'; setTimeout(function(){ btn.className='circlebtn'; },1600); };
  if(bqCopyText(full)){ toast('已复制曲库路径'); mark(); return; }
  if(navigator.clipboard&&navigator.clipboard.writeText){
    navigator.clipboard.writeText(full).then(function(){ toast('已复制曲库路径'); mark(); })
      .catch(function(){ toast('复制失败, 请长按扫描路径手动复制'); });
  }else{
    toast('复制失败, 请长按扫描路径手动复制');
  }
};
$('bMute').onclick=function(){
  mute = mute?0:1;
  send('action=mute&m='+mute);
};
$('bScope').onclick=function(){
  scope = (scope==='session'?'master':'session');
  vol = (scope==='session') ? volSession : volMaster;
  paint();
  // 只切显示口径, 不把当前值写进另一个 scope
  toast(scope==='session'?'已切到"仅本曲"音量':'已切到"系统"音量');
};
function sliderPercent(ev){
  var r=$('volBar').getBoundingClientRect();
  var x=(ev.touches?ev.touches[0].clientX:ev.clientX)-r.left;
  return Math.max(0,Math.min(100,Math.round(x/r.width*100)));
}
function volPaint(p){
  $('vnum').textContent=p+'%';
  $('vfill').style.width=p+'%';
  $('vknob').style.left=p+'%';
}
$('volBar').addEventListener('pointerdown',function(ev){
  ev.preventDefault(); volDrag=true;
  try{ this.setPointerCapture(ev.pointerId); }catch(e){}   // 手指移出滑轨也不中断拖动
  var p=sliderPercent(ev); this._p=p; volPaint(p);
});
$('volBar').addEventListener('pointermove',function(ev){
  if(!volDrag)return;
  var p=sliderPercent(ev); this._p=p; volPaint(p);
});
function endVol(){
  if(!volDrag)return;
  volDrag=false;
  var p=$('volBar')._p;
  if(p===undefined)return;
  volSeqWant++;
  var want=volSeqWant;
  var body='action=volume&v='+p+'&target='+scope;
  clearTimeout(volTimer);
  volTimer=setTimeout(function(){
    if(want!==volSeqWant)return;
    post(body).then(function(j){
      if(want!==volSeqWant)return;
      if(!j.ok){ toast(j.err||'音量设置失败'); return; }
      if(typeof j.volMaster==='number') volMaster=j.volMaster;
      if(typeof j.volSession==='number') volSession=j.volSession;
      vol=(scope==='session')?volSession:volMaster; paint();
    }).catch(function(){ toast('音量请求失败'); });
  },150);
}
$('volBar').addEventListener('pointerup',endVol);
$('volBar').addEventListener('pointercancel',endVol);
$('volBar').addEventListener('pointerleave',endVol);
function seekTo(ev){
  if(dur<=0){ toast('时长未知, 暂不能拖动'); return; }
  var r=$('bar').getBoundingClientRect();
  var x=(ev.touches?ev.touches[0].clientX:ev.clientX)-r.left;
  var p=Math.max(0,Math.min(1,x/r.width));
  dragPos=p*dur;
  $('fill').style.width=(p*100).toFixed(2)+'%';
  $('tCur').textContent=fmt(dragPos);
}
$('bar').addEventListener('pointerdown',function(ev){ ev.preventDefault(); barDrag=true; try{ this.setPointerCapture(ev.pointerId); }catch(e){} seekTo(ev); });
$('bar').addEventListener('pointermove',function(ev){ if(barDrag)seekTo(ev); });
function endSeek(){
  if(!barDrag)return;
  barDrag=false;
  if(dragPos<0)return;
  var p=dragPos; dragPos=-1;
  if(st==='starting'||st==='stopped'){ toast('起播缓冲中, 请稍等'); return; }
  send('action=seek&pos='+Math.round(p));
}
$('bar').addEventListener('pointerup',endSeek);
$('bar').addEventListener('pointercancel',endSeek);
if(vol<0) vol=-1;
paint();
loadList();
fetchState();
setInterval(fetchState,1000);
requestAnimationFrame(tick);
</script>
</body>
</html>)HTML";
    return page;
}

// ============================================================================
// [15] 导出实现
// ============================================================================
BQMS_API BOOL BQMS_CALL BaiqinMusic_Init(LPCWSTR hostDirUtf16) {
    std::wstring host;
    if (hostDirUtf16 && hostDirUtf16[0]) host = hostDirUtf16;
    else host = BqmsExeDir();
    if (!host.empty() && host[host.size() - 1] != L'\\' && host[host.size() - 1] != L'/') host += L'\\';

    long long count = 0;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_hostDir  = host;
        g_musicDir = host + L"BaiqinMusic\\";
        g_rt.state = BQMS_STOPPED;
        g_rt.idx = -1;
        g_rt.dur = 0;
        g_rt.playedSamples = 0;
        g_rt.index = BqmsIndex();
        g_rt.finishFlag = 0;
        g_rt.renderErr = 0;
        g_rt.mode = "list";
        g_rt.volTarget = "master";
        g_rt.volumeCache = -1;
        g_rt.volKnown = false;
        g_rt.sessVolCache = -1;
        g_rt.sessVolKnown = false;
        g_rt.lastVolRefresh = 0;
        g_rt.posSource = "samples";
        // 必须复位为 -1: 静态零初始化时它是 0, 会变成"用户显式要求会话音量 0%",
        // 每次起播都把本曲音量写成 0 -> 表现为"在播但完全没声"
        g_rt.desiredSessionVol = -1;
        g_rt.openFailCount = 0;
        g_rt.durCache.clear();
        g_rt.seq = 0;
    }

    bool dirOk = BqmsEnsureMusicDir();
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        count = (long long)BqmsScanLocked();
    }

    // 音量只读不写(C4): 初始化只记录当前系统音量用于展示
    int v = -1;
    bool m = false;
    if (BqmsMasterGet(v, m)) {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_rt.volumeCache = v;
        g_rt.mute = m;
        g_rt.volKnown = true;
    }

    BqmsLog("BaiqinMusic 初始化完成: dir=" + BqmsW2U(g_musicDir) +
            " count=" + BqmsS(count) +
            (dirOk ? "" : " [曲库目录创建失败]"));
    BqmsLogDedup("initsum", "曲库扫描: " + BqmsS(count) + " 首", 3600);

    // Media Foundation 惰性初始化: 绝不在 DllMain 里做(宿主加载 DLL 时持锁, 会死等)
    // MFPlat / MFReadWrite 走延迟导入(/DELAYLOAD), 所以缺 MF 的机器(WinPE、N 版、精简系统)
    // 上本 DLL 仍能被宿主正常加载; 这里先探测两个模块是否在, 再决定是否调用 MF 函数。
    if (!g_mfReady && !g_mfMissing) {
        HMODULE hPlat = LoadLibraryW(L"MFPlat.dll");
        HMODULE hRW   = LoadLibraryW(L"MFReadWrite.dll");
        if (!hPlat || !hRW) {
            g_mfMissing = true;
            if (!hPlat && !hRW)  g_mfWhy = "本机缺少 MFPlat.dll 与 MFReadWrite.dll";
            else if (!hPlat)     g_mfWhy = "本机缺少 MFPlat.dll";
            else                 g_mfWhy = "本机缺少 MFReadWrite.dll";
            BqmsLog("Media Foundation 不可用: " + g_mfWhy +
                    " (WinPE/N 版/精简系统常见; 页面可正常打开, 只是无法解码播放)");
        } else {
            HRESULT mfhr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
            g_mfReady = SUCCEEDED(mfhr);
            if (g_mfReady) BqmsLog("Media Foundation 就绪: 解码与渲染均使用系统组件, 不再依赖 MCI");
            else {
                g_mfWhy = "MFStartup 失败 " + BqmsHr(mfhr);
                BqmsLog("Media Foundation 初始化失败 " + BqmsHr(mfhr) + ", 播放将不可用");
            }
        }
    }

    // ---- 解码通道: 读 ini → 决定 mf / ffmpeg → ffmpeg 缺失时后台获取 ----
    {
        // 配置统一放在主配置文件 baiqin_config.ini（与主控同目录、同一套不可写回落规则），
        // 不再单独维护 BaiqinMusic.ini；用户在同一个文件里就能改播放模式和下载直链。
        std::wstring iniPath = BqmsHostIniPath();
        {
            std::string iniWhy;
            BqmsFFEnsureIniSection(iniPath, iniWhy);   // 首次运行在最下方追加 [baiqin_config] 段
            BqmsLog(std::string("配置文件: ") + BqmsW2U(iniPath) +
                    (iniWhy.empty() ? " (已就绪)" : " (" + iniWhy + ")"));
        }
        BqmsFFLoadConfig(iniPath, g_ffCfg);
        // decoder=auto：系统 MF 能用就用 MF，用不了自动转 FFmpeg（这是 auto 本身的语义，不算强制）
        if (g_ffCfg.mode == 2) {
            g_ffCfg.useFF = !g_mfReady;
            BqmsLog(std::string("decoder=auto, 实际使用 ") + (g_ffCfg.useFF ? "ffmpeg" : "mf"));
        } else if (!g_ffCfg.useFF && !g_mfReady) {
            // 配置明确写了 mf: 即使本机没有 Media Foundation 也绝不擅自改通道。
            // 配置即真相 —— 页面把原因显示出来, 由用户自己决定要不要切到 FFmpeg。
            BqmsLog("decoder=mf, 但 Media Foundation 不可用(" + g_mfWhy +
                    "), 按配置保持 mf; 页面提示可切换");
        }
        g_decoder = g_ffCfg.useFF ? "ffmpeg" : "mf";
        g_decoderCfg = (g_ffCfg.mode == 2) ? "auto" : (g_ffCfg.mode == 1 ? "ffmpeg" : "mf");
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            g_rt.source = g_decoder;
        }

        if (g_ffCfg.useFF) {
            std::wstring exe;
            std::string  why;
            if (BqmsFFProbe(g_musicDir, exe, why)) {
                g_ffExe = exe;
                g_ffReady.store(true);
                BqmsLog("解码通道: ffmpeg (" + BqmsW2U(exe) + ")");
            } else {
                g_ffReady.store(false);
                g_ffWhy = why;
                BqmsLog("解码通道: ffmpeg, 但解码器缺失: " + why);
                // 2026-11-15 起不再自动联网下载: 必须由用户在页面点下载按钮触发 action=ffget。
                // 同样不擅自回退成 MF —— 页面给出原因与下载入口, 由用户自行决定。
                BqmsLog(g_ffCfg.autoDownload
                        ? "等待用户在页面点击下载按钮获取 ffmpeg（不会自动下载）"
                        : "auto_download=0(已禁止下载), 页面提示可切到 MF");
            }
        } else {
            BqmsLog("解码通道: Media Foundation");
        }
    }

    // 常驻渲染线程(不随曲目启停, 因此切歌不需要 join, 也不会互相死锁)
    if (!g_renderStarted.exchange(true)) {
        HANDLE hr2 = CreateThread(NULL, 0, BqmsRenderProc, NULL, 0, NULL);
        if (hr2) CloseHandle(hr2);
    }

    if (!g_threadStarted.exchange(true)) {
        HANDLE h = CreateThread(NULL, 0, BqmsWatchProc, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }
    return TRUE;
}

BQMS_API int BQMS_CALL BaiqinMusic_GetPage(const char* siteNameUtf8, char* buf, int bufSize) {
    if (!buf || bufSize <= 0) return -1;
    std::string page = BqmsBuildPage(siteNameUtf8);
    if ((int)page.size() >= bufSize) return -1;
    memcpy(buf, page.data(), page.size());
    buf[page.size()] = '\0';
    return (int)page.size();
}

BQMS_API int BQMS_CALL BaiqinMusic_Api(const char* bodyUtf8, char* out, int outSize) {
    if (!out || outSize <= 0) return -1;
    std::string body = bodyUtf8 ? std::string(bodyUtf8) : std::string();
    std::string resp;
    if (body.empty()) {
        resp = "{\"ok\":0,\"err\":\"请求为空\",\"errCode\":\"E_BAD_PARAM\"}";
    } else {
        try {
            resp = BqmsDispatch(body);
        } catch (...) {
            resp = "{\"ok\":0,\"err\":\"内部异常\",\"errCode\":\"E_BAD_PARAM\"}";
        }
    }
    if ((int)resp.size() >= outSize) {
        std::string err = "{\"ok\":0,\"err\":\"响应超出缓冲区\",\"errCode\":\"E_BAD_PARAM\"}";
        if ((int)err.size() >= outSize) return -1;
        memcpy(out, err.data(), err.size());
        out[err.size()] = '\0';
        return (int)err.size();
    }
    memcpy(out, resp.data(), resp.size());
    out[resp.size()] = '\0';
    return (int)resp.size();
}

// ============================================================================
// DllMain: 只做最轻量的事, 禁止建线程/初始化 COM/调用 MCI
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
    (void)lpReserved;
    if (dwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
