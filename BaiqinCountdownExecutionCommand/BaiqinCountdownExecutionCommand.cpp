// ============================================================================
// BaiqinCountdownExecutionCommand.cpp
// 倒计时执行脚本子站 DLL 主逻辑
// ----------------------------------------------------------------------------
// 被 LANRemoteControlWebService.exe 动态 LoadLibrary 加载; 缺失时主服务自动
// 降级为兜底提示页, 不影响主服务。导出接口见 BaiqinCountdownExecutionCommand.h。
//
// 口径:
//   - 脚本目录固定为宿主 exe 同级 BaiqinCountdownExecutionCommand\, 仅枚举
//     .bat/.cmd/.vbs/.ps1, 不接任意路径、不接外部上传;
//   - 多条脚本条目各自独立并发倒计时, 并发槽位上限由 baiqin_config.ini
//     [baiqin] CountdownMaxTasks 控制(默认 3, 钳制 1~32); 超出走 FIFO 排队;
//   - 占槽位、计入并发上限的只有"进行中"; 已暂停/排队中均不占槽位;
//   - 暂停即移出运行槽位释放名额; 恢复时空槽直接运行, 槽满则排入队尾,
//     不插队、不保留优先恢复权;
//   - "立即执行"为手动一次性调起, 不起任务、不排队、不占槽、不参与计数;
//   - 只记录"是否已执行", 不解析退出码、不判断脚本内部成败;
//   - ini: BaiqinCountdownTemp.ini, 每条任务一段(Task0/Task1...), 存
//     Script / Status / TotalSeconds / RemainSeconds; 进行中不持续写盘,
//     仅开始/暂停/继续/取消/退出/挂起时落盘;
//   - 重启后按 ini 记录恢复: 进行中/暂停态以暂停态续跑剩余秒, 排队态保持排队;
//     已执行完的任务不恢复; 旧单任务 ini 兼容读取。
// 编译: VS2022 x64 Release, MT 静态链接, 纯 Win32, 无 MFC/Qt。
// ============================================================================

#define BAIQIN_COUNTDOWN_BUILD_DLL
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#if !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0601
#endif
#if !defined(WINVER)
#define WINVER 0x0601
#endif

#include <windows.h>
#include "BaiqinCountdownExecutionCommand.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <ctime>
#include <string>
#include <vector>
#include <sstream>
#include <mutex>
#include <atomic>
#include <thread>
#include <chrono>
#include <algorithm>

#if defined(_MSC_VER)
#pragma comment(lib, "kernel32.lib")
#endif

namespace BQC {
// 来自两个 HTML cpp: 返回内置静态 HTML 字符串
const char* PcHtml();
const char* MobileHtml();
}

namespace {

// ----------------------------------------------------------------------------
// 常量
// ----------------------------------------------------------------------------
const wchar_t* const kScriptSubDir  = L"BaiqinCountdownExecutionCommand";
const wchar_t* const kIniFileName   = L"BaiqinCountdownTemp.ini";
const wchar_t* const kConfigIniName = L"baiqin_config.ini";
const size_t         kMaxLogs       = 20;     // 内存记录条数上限
const DWORD          kChildWaitMs   = 10000;  // 退出时等待子进程收尾超时
const int            kDefaultMax    = 3;      // 默认并发槽位
const int            kMinMax        = 1;
const int            kMaxMax        = 32;
const int            kMaxRecoverSeg = 64;     // 恢复时最多读取的 ini 段数

enum TaskState { ST_IDLE = 0, ST_RUNNING = 1, ST_PAUSED = 2, ST_QUEUED = 3 };

struct Task {
    std::wstring script;      // 脚本名(纯文件名)
    long long    totalSec  = 0;   // 设定总秒数
    long long    remainSec = 0;   // 剩余秒数
    TaskState    state     = ST_IDLE;  // 任务状态
    HANDLE       childProc = NULL; // 该任务到点调起的子进程句柄(可能为 NULL)
};

// ----------------------------------------------------------------------------
// 全局状态 (g_mtx 保护全部可变数据)
// ----------------------------------------------------------------------------
std::mutex             g_mtx;
std::wstring           g_hostDir;       // 配置基目录(末尾带反斜杠)
std::wstring           g_scriptDir;     // 脚本目录(末尾带反斜杠)
std::wstring           g_iniPath;       // 任务 ini 完整路径
std::wstring           g_cfgIniPath;     // baiqin_config.ini 完整路径
int                    g_maxTasks = kDefaultMax;  // 并发槽位上限
std::vector<Task>      g_tasks;         // 任务表(vector 顺序即排队先后)
std::vector<HANDLE>    g_zombies;       // 已脱离任务的子进程句柄(退出时统一等待)
std::thread            g_tickThread;
std::atomic<bool>      g_threadRunning(false);

struct LogEntry {
    std::string time;
    std::wstring script;
    std::wstring note;
};
std::vector<LogEntry> g_logs;

// ----------------------------------------------------------------------------
// 编码 / JSON / 表单 工具
// ----------------------------------------------------------------------------
std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return "";
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

std::wstring Utf8ToW(const std::string& u) {
    if (u.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u.c_str(), (int)u.size(), NULL, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u.c_str(), (int)u.size(), &w[0], n);
    return w;
}

void JsonEscape(const std::string& in, std::string& out) {
    out.push_back('"');
    for (size_t i = 0; i < in.size(); ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back((char)c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
        else out.push_back((char)c);
    }
    out.push_back('"');
}

std::string JStr(const std::string& s) {
    std::string o; JsonEscape(s, o); return o;
}

std::string FormValue(const std::string& body, const char* key) {
    std::string k = std::string(key) + "=";
    size_t pos = 0;
    for (;;) {
        pos = body.find(k, pos);
        if (pos == std::string::npos) return "";
        if (pos == 0 || body[pos - 1] == '&' || body[pos - 1] == '?') break;
        pos += 1;
    }
    size_t vs = pos + k.size();
    size_t ve = body.find('&', vs);
    if (ve == std::string::npos) ve = body.size();
    return body.substr(vs, ve - vs);
}

std::string UrlDecode(const std::string& s) {
    std::string o; o.reserve(s.size());
    auto hx = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '+') o.push_back(' ');
        else if (c == '%' && i + 2 < s.size()) {
            int h = hx(s[i + 1]), l = hx(s[i + 2]);
            if (h >= 0 && l >= 0) { o.push_back((char)((h << 4) | l)); i += 2; }
            else o.push_back(c);
        }
        else o.push_back(c);
    }
    return o;
}

// ----------------------------------------------------------------------------
// 脚本名与后缀校验
// ----------------------------------------------------------------------------
bool HasValidExt(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = name.substr(dot + 1);
    for (size_t i = 0; i < ext.size(); ++i) ext[i] = (wchar_t)towlower(ext[i]);
    return ext == L"bat" || ext == L"cmd" || ext == L"vbs" || ext == L"ps1";
}

// 拒绝路径分隔符、盘符、目录穿越与非法字符, 只允许纯文件名
bool IsSafeName(const std::wstring& name) {
    if (name.empty() || name.size() >= 255) return false;
    if (name == L"." || name == L"..") return false;
    if (name.find(L"..") != std::wstring::npos) return false;
    const wchar_t bad[] = L"\\/:*?\"<>|";
    for (size_t i = 0; i < name.size(); ++i) {
        for (size_t j = 0; bad[j]; ++j) {
            if (name[i] == bad[j]) return false;
        }
    }
    return HasValidExt(name);
}

std::string ExtLabel(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return "";
    std::wstring ext = name.substr(dot + 1);
    for (size_t i = 0; i < ext.size(); ++i) ext[i] = (wchar_t)towlower(ext[i]);
    return WToUtf8(ext);
}

// ----------------------------------------------------------------------------
// 目录 / 配置 / ini
// ----------------------------------------------------------------------------
void EnsureDirs(LPCWSTR hostDirUtf16) {
    if (hostDirUtf16 && hostDirUtf16[0]) {
        g_hostDir = hostDirUtf16;
    } else {
        wchar_t modPath[MAX_PATH + 2] = { 0 };
        GetModuleFileNameW(NULL, modPath, MAX_PATH);
        wchar_t* slash = wcsrchr(modPath, L'\\');
        if (slash) *(slash + 1) = 0;
        g_hostDir = modPath;
    }
    if (!g_hostDir.empty() && g_hostDir.back() != L'\\') g_hostDir += L'\\';

    g_scriptDir  = g_hostDir + kScriptSubDir + L"\\";
    g_cfgIniPath = g_hostDir + kConfigIniName;
    // 目录已存在时忽略错误; 不可写则后续枚举/落盘自然失败, 不拖垮主服务
    (void)CreateDirectoryW(g_scriptDir.c_str(), NULL);
    g_iniPath = g_scriptDir + kIniFileName;
}

// 读取并发槽位上限: 缺省/非法/读不到回退默认, 钳制 1~32
void LoadMaxTasks() {
    int v = GetPrivateProfileIntW(L"baiqin", L"CountdownMaxTasks",
                                  kDefaultMax, g_cfgIniPath.c_str());
    if (v < kMinMax) v = kMinMax;
    if (v > kMaxMax) v = kMaxMax;
    g_maxTasks = v;
}

const wchar_t* StateStr(TaskState st) {
    switch (st) {
    case ST_RUNNING: return L"running";
    case ST_PAUSED:  return L"paused";
    case ST_QUEUED:  return L"queued";
    default:         return L"idle";
    }
}

TaskState ParseState(const std::wstring& s) {
    if (s == L"running") return ST_RUNNING;
    if (s == L"paused")  return ST_PAUSED;
    if (s == L"queued")  return ST_QUEUED;
    return ST_IDLE;
}

// 调用者须持有 g_mtx
int FindTaskLocked(const std::wstring& name) {
    for (size_t i = 0; i < g_tasks.size(); ++i) {
        if (g_tasks[i].script == name) return (int)i;
    }
    return -1;
}

// 调用者须持有 g_mtx
int CountRunningLocked() {
    int n = 0;
    for (size_t i = 0; i < g_tasks.size(); ++i) {
        if (g_tasks[i].state == ST_RUNNING) ++n;
    }
    return n;
}

// 调用者须持有 g_mtx: 按 FIFO 把排队任务提到运行槽位(有空槽才提)
void RunNextLocked() {
    while (CountRunningLocked() < g_maxTasks) {
        int idx = -1;
        for (size_t i = 0; i < g_tasks.size(); ++i) {
            if (g_tasks[i].state == ST_QUEUED) { idx = (int)i; break; }
        }
        if (idx < 0) break;
        g_tasks[idx].state = ST_RUNNING;
    }
}

// 调用者须持有 g_mtx: 全量落盘任务 ini (先删旧文件再按段重写, 避免残留段)
void SaveAllLocked() {
    if (g_iniPath.empty()) return;
    (void)DeleteFileW(g_iniPath.c_str());
    for (size_t i = 0; i < g_tasks.size(); ++i) {
        wchar_t section[16];
        (void)_snwprintf_s(section, _countof(section), _TRUNCATE, L"Task%u", (unsigned)i);
        const Task& t = g_tasks[i];
        wchar_t numBuf[32];
        (void)WritePrivateProfileStringW(section, L"Script", t.script.c_str(), g_iniPath.c_str());
        (void)WritePrivateProfileStringW(section, L"Status", StateStr(t.state), g_iniPath.c_str());
        (void)_snwprintf_s(numBuf, _countof(numBuf), _TRUNCATE, L"%lld", t.totalSec);
        (void)WritePrivateProfileStringW(section, L"TotalSeconds", numBuf, g_iniPath.c_str());
        (void)_snwprintf_s(numBuf, _countof(numBuf), _TRUNCATE, L"%lld", t.remainSec);
        (void)WritePrivateProfileStringW(section, L"RemainSeconds", numBuf, g_iniPath.c_str());
    }
}

// 启动时从 ini 恢复任务(兼容旧单任务 [Task] 段)
void RecoverFromIni() {
    if (g_iniPath.empty()) return;
    bool loaded = false;

    // 新多任务格式: Task0 .. TaskN
    for (int i = 0; i < kMaxRecoverSeg; ++i) {
        wchar_t section[16];
        (void)_snwprintf_s(section, _countof(section), _TRUNCATE, L"Task%d", i);
        wchar_t script[260] = { 0 };
        (void)GetPrivateProfileStringW(section, L"Script", L"", script,
                                       _countof(script), g_iniPath.c_str());
        if (!script[0]) break;
        if (!IsSafeName(script)) continue;

        wchar_t status[16] = { 0 };
        (void)GetPrivateProfileStringW(section, L"Status", L"", status,
                                       _countof(status), g_iniPath.c_str());
        long long total  = GetPrivateProfileIntW(section, L"TotalSeconds", 0, g_iniPath.c_str());
        long long remain = GetPrivateProfileIntW(section, L"RemainSeconds", 0, g_iniPath.c_str());
        if (total <= 0) total = remain > 0 ? remain : 1;
        if (remain <= 0) remain = total;

        Task t;
        t.script = script;
        t.totalSec = total;
        t.remainSec = remain;
        t.childProc = NULL;
        TaskState st = ParseState(status);
        if (st == ST_QUEUED) {
            t.state = ST_QUEUED;
            t.remainSec = t.totalSec;  // 排队未计时, 剩余=总秒
        } else {
            // running/paused 重启后统一按暂停态恢复, 由页面点继续
            t.state = ST_PAUSED;
        }
        g_tasks.push_back(t);
        loaded = true;
    }
    if (loaded) return;

    // 兼容旧单任务 [Task] 段
    wchar_t script[260] = { 0 };
    wchar_t status[16]  = { 0 };
    (void)GetPrivateProfileStringW(L"Task", L"Script", L"", script,
                                   _countof(script), g_iniPath.c_str());
    (void)GetPrivateProfileStringW(L"Task", L"Status", L"", status,
                                  _countof(status), g_iniPath.c_str());
    int remain = GetPrivateProfileIntW(L"Task", L"RemainSeconds", 0, g_iniPath.c_str());
    if (script[0] && remain > 0 && IsSafeName(script)) {
        Task t;
        t.script = script;
        t.totalSec = remain;
        t.remainSec = remain;
        t.state = ST_PAUSED;
        t.childProc = NULL;
        g_tasks.push_back(t);
    }
    (void)status;
}

// ----------------------------------------------------------------------------
// 日志
// ----------------------------------------------------------------------------
std::string NowTimeStr() {
    SYSTEMTIME st; GetLocalTime(&st);
    char b[16];
    (void)snprintf(b, sizeof(b), "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    return std::string(b);
}

void AddLogLocked(const std::wstring& script, const std::wstring& note) {
    LogEntry e;
    e.time = NowTimeStr();
    e.script = script;
    e.note = note;
    g_logs.insert(g_logs.begin(), e);
    while (g_logs.size() > kMaxLogs) g_logs.pop_back();
}

// ----------------------------------------------------------------------------
// 枚举脚本目录内四类脚本(调用者持锁)
// ----------------------------------------------------------------------------
std::vector<std::wstring> ListScriptsLocked() {
    std::vector<std::wstring> out;
    if (g_scriptDir.empty()) return out;
    std::wstring pattern = g_scriptDir + L"*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name = fd.cFileName;
        if (IsSafeName(name)) out.push_back(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

// ----------------------------------------------------------------------------
// 静默后台调起脚本; 不等待退出、不解析退出码。返回新子进程句柄(失败为 NULL)。
// 调用方负责句柄回收; 日志在锁内追加。
// ----------------------------------------------------------------------------
HANDLE ExecuteScript(const std::wstring& name, const std::wstring& note) {
    if (!IsSafeName(name)) return NULL;
    std::wstring full = g_scriptDir + name;
    if (GetFileAttributesW(full.c_str()) == INVALID_FILE_ATTRIBUTES) return NULL;

    std::wstring ext;
    {
        size_t dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos) ext = name.substr(dot + 1);
        for (size_t i = 0; i < ext.size(); ++i) ext[i] = (wchar_t)towlower(ext[i]);
    }

    std::wstring exe;
    std::wstring args;
    if (ext == L"bat" || ext == L"cmd") {
        exe  = L"cmd.exe";
        args = L"/c \"" + full + L"\"";
    } else if (ext == L"vbs") {
        exe  = L"wscript.exe";
        args = L"\"" + full + L"\"";
    } else { // ps1
        exe  = L"powershell.exe";
        args = L"-NoProfile -ExecutionPolicy Bypass -File \"" + full + L"\"";
    }

    std::wstring cmdLine = exe + L" " + args;
    // CreateProcessW 需要可写命令行缓冲
    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    BOOL ok = CreateProcessW(NULL, &buf[0], NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, g_scriptDir.c_str(), &si, &pi);
    HANDLE proc = NULL;
    if (ok) {
        proc = pi.hProcess;
        CloseHandle(pi.hThread);
    }

    std::lock_guard<std::mutex> lk(g_mtx);
    if (ok) AddLogLocked(name, note);
    else    AddLogLocked(name, L"脚本调起失败");
    return proc;
}

// ----------------------------------------------------------------------------
// 倒计时后台线程: 每秒递减进行中任务, 到点触发; 空出槽位后 FIFO 补位
// ----------------------------------------------------------------------------
void TickLoop() {
    while (g_threadRunning.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!g_threadRunning.load()) break;

        std::vector<std::wstring> fires;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            bool changed = false;
            for (size_t i = 0; i < g_tasks.size(); ) {
                Task& t = g_tasks[i];
                if (t.state != ST_RUNNING) { ++i; continue; }
                if (t.remainSec > 0) --t.remainSec;
                if (t.remainSec <= 0) {
                    fires.push_back(t.script);
                    if (t.childProc) {
                        g_zombies.push_back(t.childProc);
                        t.childProc = NULL;
                    }
                    g_tasks.erase(g_tasks.begin() + i);
                    changed = true;
                } else {
                    ++i;
                }
            }
            int runningBefore = CountRunningLocked();
            RunNextLocked();
            if (CountRunningLocked() != runningBefore) changed = true;
            // 仅在任务结束或排队补位等状态变化时落盘; 普通计时递减不持续写盘
            if (changed) SaveAllLocked();
        }
        for (size_t i = 0; i < fires.size(); ++i) {
            HANDLE proc = ExecuteScript(fires[i], L"倒计时结束，脚本已被调起执行");
            if (proc) {
                std::lock_guard<std::mutex> lk(g_mtx);
                g_zombies.push_back(proc);
            }
        }
    }
}

void EnsureTickThread() {
    if (!g_threadRunning.load()) {
        g_threadRunning.store(true);
        g_tickThread = std::thread(&TickLoop);
    }
}

} // anonymous namespace

// ============================================================================
// 导出接口
// ============================================================================

BQC_API BOOL BQC_CALL BaiqinCountdown_Init(LPCWSTR hostDirUtf16) {
    EnsureDirs(hostDirUtf16);
    LoadMaxTasks();
    RecoverFromIni();
    EnsureTickThread();
    return TRUE;
}

BQC_API int BQC_CALL BaiqinCountdown_GetPcPage(const char* /*siteNameUtf8*/,
                                               char* buf, int bufSize) {
    const char* html = BQC::PcHtml();
    if (!html || !buf || bufSize <= 0) return -1;
    size_t n = strlen(html);
    if (n + 1 > (size_t)bufSize) return -1;
    memcpy(buf, html, n + 1);
    return (int)n;
}

BQC_API int BQC_CALL BaiqinCountdown_GetMobilePage(const char* /*siteNameUtf8*/,
                                                   char* buf, int bufSize) {
    const char* html = BQC::MobileHtml();
    if (!html || !buf || bufSize <= 0) return -1;
    size_t n = strlen(html);
    if (n + 1 > (size_t)bufSize) return -1;
    memcpy(buf, html, n + 1);
    return (int)n;
}

BQC_API int BQC_CALL BaiqinCountdown_Api(const char* bodyUtf8,
                                         char* out, int outSize) {
    if (!bodyUtf8 || !out || outSize <= 0) return 0;
    std::string body(bodyUtf8);
    std::string action = FormValue(body, "action");
    std::string resp;

    std::lock_guard<std::mutex> lk(g_mtx);

    if (action == "status" || action.empty()) {
        std::vector<std::wstring> files = ListScriptsLocked();
        std::wstring dirNoSlash = g_scriptDir;
        if (!dirNoSlash.empty() && dirNoSlash.back() == L'\\') dirNoSlash.pop_back();
        std::ostringstream ss;
        ss << "{\"ok\":1,\"dir\":" << JStr(WToUtf8(dirNoSlash))
           << ",\"files\":[";
        for (size_t i = 0; i < files.size(); ++i) {
            if (i) ss << ",";
            ss << "{\"name\":" << JStr(WToUtf8(files[i]))
               << ",\"type\":" << JStr(ExtLabel(files[i])) << "}";
        }
        ss << "],\"maxTasks\":" << g_maxTasks
           << ",\"running\":" << CountRunningLocked()
           << ",\"tasks\":[";
        for (size_t i = 0; i < g_tasks.size(); ++i) {
            const Task& t = g_tasks[i];
            if (i) ss << ",";
            ss << "{\"script\":" << JStr(WToUtf8(t.script))
               << ",\"status\":" << JStr(WToUtf8(StateStr(t.state)))
               << ",\"remain\":" << t.remainSec
               << ",\"total\":" << t.totalSec << "}";
        }
        ss << "],\"logs\":[";
        for (size_t i = 0; i < g_logs.size(); ++i) {
            if (i) ss << ",";
            ss << "{\"time\":" << JStr(g_logs[i].time)
               << ",\"name\":" << JStr(WToUtf8(g_logs[i].script))
               << ",\"note\":" << JStr(WToUtf8(g_logs[i].note)) << "}";
        }
        ss << "]}";
        resp = ss.str();
    }
    else if (action == "start") {
        std::wstring name = Utf8ToW(UrlDecode(FormValue(body, "script")));
        std::string secStr = FormValue(body, "seconds");
        long long sec = strtoll(secStr.c_str(), NULL, 10);
        std::wstring full = g_scriptDir + name;

        if (!IsSafeName(name)) {
            resp = "{\"ok\":0,\"msg\":\"脚本名非法\"}";
        } else if (sec <= 0) {
            resp = "{\"ok\":0,\"msg\":\"倒计时秒数须大于 0\"}";
        } else if (GetFileAttributesW(full.c_str()) == INVALID_FILE_ATTRIBUTES) {
            resp = "{\"ok\":0,\"msg\":\"脚本不存在\"}";
        } else if (FindTaskLocked(name) >= 0) {
            resp = "{\"ok\":0,\"msg\":\"该脚本已有倒计时任务\"}";
        } else {
            Task t;
            t.script = name;
            t.totalSec = sec;
            t.remainSec = sec;
            t.childProc = NULL;
            t.state = (CountRunningLocked() < g_maxTasks) ? ST_RUNNING : ST_QUEUED;
            g_tasks.push_back(t);
            SaveAllLocked();
            resp = (t.state == ST_RUNNING)
                ? "{\"ok\":1,\"msg\":\"倒计时开始\"}"
                : "{\"ok\":1,\"msg\":\"已加入排队，等待槽位\"}";
        }
    }
    else if (action == "pause") {
        std::wstring name = Utf8ToW(UrlDecode(FormValue(body, "script")));
        int idx = FindTaskLocked(name);
        if (idx < 0 || g_tasks[idx].state != ST_RUNNING) {
            resp = "{\"ok\":0,\"msg\":\"当前不在进行中\"}";
        } else {
            g_tasks[idx].state = ST_PAUSED;
            RunNextLocked();  // 释放槽位, FIFO 补位
            SaveAllLocked();
            resp = "{\"ok\":1,\"msg\":\"已暂停\"}";
        }
    }
    else if (action == "resume") {
        std::wstring name = Utf8ToW(UrlDecode(FormValue(body, "script")));
        int idx = FindTaskLocked(name);
        if (idx < 0 || g_tasks[idx].state != ST_PAUSED) {
            resp = "{\"ok\":0,\"msg\":\"当前不在暂停态\"}";
        } else {
            Task t = g_tasks[idx];
            g_tasks.erase(g_tasks.begin() + idx);
            if (CountRunningLocked() < g_maxTasks) {
                t.state = ST_RUNNING;
                g_tasks.push_back(t);
            } else {
                // 槽满: 排到队尾, 不插队
                t.state = ST_QUEUED;
                g_tasks.push_back(t);
            }
            SaveAllLocked();
            resp = (t.state == ST_RUNNING)
                ? "{\"ok\":1,\"msg\":\"已继续\"}"
                : "{\"ok\":1,\"msg\":\"已加入排队，等待槽位\"}";
        }
    }
    else if (action == "stop") {
        std::wstring name = Utf8ToW(UrlDecode(FormValue(body, "script")));
        int idx = FindTaskLocked(name);
        if (idx < 0) {
            resp = "{\"ok\":1,\"msg\":\"当前无该任务\"}";
        } else {
            AddLogLocked(g_tasks[idx].script, L"规则已取消，未执行");
            if (g_tasks[idx].childProc) {
                g_zombies.push_back(g_tasks[idx].childProc);
                g_tasks[idx].childProc = NULL;
            }
            g_tasks.erase(g_tasks.begin() + idx);
            RunNextLocked();
            SaveAllLocked();
            resp = "{\"ok\":1,\"msg\":\"已取消\"}";
        }
    }
    else if (action == "runNow") {
        std::wstring name = Utf8ToW(UrlDecode(FormValue(body, "script")));
        if (!IsSafeName(name)) {
            resp = "{\"ok\":0,\"msg\":\"脚本名非法\"}";
        } else if (GetFileAttributesW((g_scriptDir + name).c_str()) == INVALID_FILE_ATTRIBUTES) {
            resp = "{\"ok\":0,\"msg\":\"脚本不存在\"}";
        } else {
            // 立即执行不改动倒计时任务; 起进程放到锁外
            resp = "{\"ok\":1,\"msg\":\"已调起执行\"}";
            g_mtx.unlock();
            HANDLE proc = ExecuteScript(name, L"已手动立即调起执行");
            g_mtx.lock();
            if (proc) g_zombies.push_back(proc);
        }
    }
    else {
        resp = "{\"ok\":0,\"msg\":\"unknown action\"}";
    }

    if ((int)resp.size() + 1 > outSize) return -1;
    memcpy(out, resp.c_str(), resp.size() + 1);
    return (int)resp.size();
}

BQC_API void BQC_CALL BaiqinCountdown_PausePersist(void) {
    // 轻量挂起: 进行中 -> 暂停并落盘剩余秒; 排队/暂停态幂等不动。
    // 不回收后台线程、不等脚本进程, 程序继续存活。
    std::lock_guard<std::mutex> lk(g_mtx);
    bool changed = false;
    for (size_t i = 0; i < g_tasks.size(); ++i) {
        if (g_tasks[i].state == ST_RUNNING) {
            g_tasks[i].state = ST_PAUSED;
            changed = true;
        }
    }
    if (changed) SaveAllLocked();
}

BQC_API void BQC_CALL BaiqinCountdown_Shutdown(void) {
    // 优雅退出: 进行中 -> 暂停并落盘; 排队态保留
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        bool changed = false;
        for (size_t i = 0; i < g_tasks.size(); ++i) {
            if (g_tasks[i].state == ST_RUNNING) {
                g_tasks[i].state = ST_PAUSED;
                changed = true;
            }
        }
        if (changed) SaveAllLocked();
    }
    // 通知后台线程退出并等待其收尾
    g_threadRunning.store(false);
    if (g_tickThread.joinable()) g_tickThread.join();

    // 收集所有待等待子进程句柄(任务内 + 已脱离任务), 带超时后回收
    std::vector<HANDLE> procs;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        for (size_t i = 0; i < g_tasks.size(); ++i) {
            if (g_tasks[i].childProc) {
                procs.push_back(g_tasks[i].childProc);
                g_tasks[i].childProc = NULL;
            }
        }
        for (size_t i = 0; i < g_zombies.size(); ++i) procs.push_back(g_zombies[i]);
        g_zombies.clear();
    }
    for (size_t i = 0; i < procs.size(); ++i) {
        if (procs[i]) {
            (void)WaitForSingleObject(procs[i], kChildWaitMs);
            CloseHandle(procs[i]);
        }
    }
}

// ============================================================================
// DLL 标准入口
// ============================================================================
BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hinstDLL);
        break;
    case DLL_PROCESS_DETACH:
        // DllMain 中不能等待线程/获取锁: 仅置停止标志, 线程由 Shutdown 先行收尾
        g_threadRunning.store(false);
        break;
    default:
        break;
    }
    (void)hinstDLL;
    return TRUE;
}
