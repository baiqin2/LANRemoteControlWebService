// ============================================================================
// Baiqin02.cpp
// 柏钦远控 - 全屏终端调度子站 DLL (Baiqin02)
// ----------------------------------------------------------------------------
//   被 LANRemoteControlWebService.exe 动态 LoadLibrary 加载;
//   缺失或初始化失败时主服务 /Baiqin02 返回兜底提示页, 主服务其他功能不受影响。
//
//   导出:
//     Baiqin02_Init   (LPCWSTR cfgDir)                     -> BOOL
//     Baiqin02_GetPage(const char* siteNameUtf8,
//                      char* buf, int bufSize)             -> int  (写入字节数, 失败 <0)
//     Baiqin02_Api    (const char* body, char* out, int)   -> int  (JSON 字节数, 失败 <0)
//
//   职责边界(严格限定, 见任务书 3.3):
//     · 只做三件事: 定位 Baiqin03.exe、启动、停止、回报只读状态;
//     · 不创建窗口、不持有窗口句柄、不操作窗口层级、不代其恢复桌面;
//     · 不读写配置文件、不解析组合键、不感知窗口样式/置顶间隔等任何配置;
//     · 除约定退出请求外不向目标进程发送任何窗口消息, 不查询/枚举其窗口;
//     · 启动时工作目录设为 exe 所在目录、继承父进程环境、不产生控制台窗口;
//     · 只接受固定文件名 Baiqin03.exe, 接口参数中不接受任意可执行文件路径。
//
//   单实例判定(与 Baiqin03.exe 共用内核命名对象, 逐字一致):
//     Global\Baiqin03_Mutex       单实例互斥体
//     Global\Baiqin03_ExitEvent   远程退出事件
//   非管理员会话下 Global\ 命名空间可能不可创建, 两侧均按 Global -> Local 顺序
//   自动降级(会话内同名), 不使用任何磁盘锁文件/pid 文件/临时标记。
//
//   子站地址: http://电脑IP:7281/Baiqin02  (复用主远控端口, 以路径区分)
//   开发环境: VS2022 x64 Release, 纯 Win32, 无 MFC/Qt, 静态运行库(MT)
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

// 强制窄字符串字面量以 UTF-8 编码存储(执行字符集), 保证浏览器按 UTF-8 正确解析
#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

#include <windows.h>
#include <tlhelp32.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// ---- 与 Baiqin03.exe 共享的三处标识(必须逐字一致, 见任务书第 6 节) ----
static const WCHAR BQ02_EXE_NAME[]     = L"Baiqin03.exe";
static const WCHAR BQ02_MUTEX_GLOBAL[] = L"Global\\Baiqin03_Mutex";
static const WCHAR BQ02_MUTEX_LOCAL[]  = L"Local\\Baiqin03_Mutex";
static const WCHAR BQ02_EVENT_GLOBAL[] = L"Global\\Baiqin03_ExitEvent";
static const WCHAR BQ02_EVENT_LOCAL[]  = L"Local\\Baiqin03_ExitEvent";

#define BQ02_STOP_WAIT_MS   5000u   // 停止: 等待进程自行退出的时长, 超时后按 pid 终止
#define BQ02_EVENT_WAIT_MS  1000u   // 停止: 等待退出事件创建(进程刚启动)的上限

// ============================================================================
// 模块状态(所有共享状态均由一次性初始化 + 临界区保护)
// ============================================================================
static HMODULE          g_bq02_hSelf    = NULL;   // 本 DLL 模块句柄
static INIT_ONCE        g_bq02_initOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_bq02_cs;                // 调度互斥: 启动/停止串行化
static BOOL             g_bq02_csReady  = FALSE;

// 三个可执行文件查找目录(均以反斜杠结尾)
static WCHAR g_bq02_dir0[MAX_PATH] = { 0 };       // 1) 进程当前工作目录
static WCHAR g_bq02_dir1[MAX_PATH] = { 0 };       // 2) 配置基准目录(Init 传入, 仅作目录用)
static WCHAR g_bq02_dir2[MAX_PATH] = { 0 };       // 3) 主服务 exe 所在目录

// ============================================================================
// 字符串/路径小工具
// ============================================================================
// 取模块所在目录(保留末尾反斜杠); 失败返回 FALSE
static BOOL Bq02_ModuleDir(HMODULE hMod, WCHAR* out, size_t outCount)
{
    if (!out || outCount < 4) return FALSE;
    out[0] = L'\0';

    WCHAR tmp[MAX_PATH] = { 0 };
    DWORD n = GetModuleFileNameW(hMod, tmp, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return FALSE;

    WCHAR* slash = NULL;
    for (WCHAR* q = tmp; *q != L'\0'; ++q)
    {
        if (*q == L'\\' || *q == L'/') slash = q;
    }
    if (!slash) return FALSE;
    slash[1] = L'\0';

    if (wcslen(tmp) + 1 > outCount) return FALSE;
    wcscpy_s(out, outCount, tmp);
    return TRUE;
}

// 规范化目录: 空串返回 FALSE; 保证以反斜杠结尾
static BOOL Bq02_NormalizeDir(const WCHAR* in, WCHAR* out, size_t outCount)
{
    if (!in || !in[0] || !out || outCount < 4) return FALSE;
    size_t len = wcslen(in);
    if (len >= outCount) return FALSE;
    wcscpy_s(out, outCount, in);
    if (len > 0 && (out[len - 1] == L'\\' || out[len - 1] == L'/'))
        out[len] = L'\0';
    else
        wcscat_s(out, outCount, L"\\");
    return TRUE;
}

// 拼出 dir + fileName 的完整路径
static BOOL Bq02_JoinPath(const WCHAR* dir, const WCHAR* fileName,
                          WCHAR* out, size_t outCount)
{
    if (!dir || !dir[0] || !fileName || !out) return FALSE;
    int n = _snwprintf_s(out, outCount, _TRUNCATE, L"%s%s", dir, fileName);
    return (n > 0);
}

// 文件存在且不是目录
static BOOL Bq02_FileExists(const WCHAR* path)
{
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static void Bq02_EnsureInit(void);

static BOOL CALLBACK Bq02_InitOnceProc(PINIT_ONCE once, PVOID param, PVOID* ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&g_bq02_cs);
    g_bq02_csReady = TRUE;
    Bq02_ModuleDir(NULL, g_bq02_dir2, MAX_PATH);   // 主服务 exe 所在目录
    return TRUE;
}

static void Bq02_EnsureInit(void)
{
    InitOnceExecuteOnce(&g_bq02_initOnce, Bq02_InitOnceProc, NULL, NULL);
}

// ============================================================================
// 可执行文件定位 / 运行状态判定
//   · 只认固定文件名 Baiqin03.exe, 依次在 工作目录 / 配置基准目录 / exe 目录 查找
//   · 运行判定优先命名互斥体, 其次进程快照按文件名匹配
//   · 全程不使用任何磁盘文件或标记判断运行状态
// ============================================================================
static BOOL Bq02_LocateExe(WCHAR* outPath, size_t outCount, WCHAR* outDir, size_t dirCount)
{
    Bq02_EnsureInit();
    const WCHAR* dirs[3] = { g_bq02_dir0, g_bq02_dir1, g_bq02_dir2 };
    for (int i = 0; i < 3; ++i)
    {
        if (!dirs[i][0]) continue;
        WCHAR path[MAX_PATH] = { 0 };
        if (!Bq02_JoinPath(dirs[i], BQ02_EXE_NAME, path, MAX_PATH)) continue;
        if (!Bq02_FileExists(path)) continue;
        if (outPath && outCount) wcscpy_s(outPath, outCount, path);
        if (outDir && dirCount)  wcscpy_s(outDir, dirCount, dirs[i]);
        return TRUE;
    }
    return FALSE;
}

// 互斥体判活: 存在同名内核互斥体即视为已有实例在运行
static BOOL Bq02_MutexRunning(void)
{
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, BQ02_MUTEX_GLOBAL);
    if (h) { CloseHandle(h); return TRUE; }
    h = OpenMutexW(SYNCHRONIZE, FALSE, BQ02_MUTEX_LOCAL);
    if (h) { CloseHandle(h); return TRUE; }
    return FALSE;
}

// 进程快照按文件名匹配(大小写不敏感), 命中返回 pid, 否则 0
static DWORD Bq02_SnapshotPid(void)
{
    DWORD pid = 0;
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe))
    {
        do
        {
            if (_wcsicmp(pe.szExeFile, BQ02_EXE_NAME) == 0)
            {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return pid;
}

// 综合判活: 互斥体优先, 进程快照兜底; 返回 TRUE 表示运行中, *outPid 尽量回填
static BOOL Bq02_IsRunning(DWORD* outPid)
{
    if (outPid) *outPid = 0;
    DWORD pid = Bq02_SnapshotPid();
    if (outPid) *outPid = pid;
    if (Bq02_MutexRunning()) return TRUE;
    return (pid != 0);
}

// ============================================================================
// 启动 / 停止
// ============================================================================
// 启动: 已运行直接返回既有 pid(不重复拉起、不新建窗口); 未运行校验文件后拉起
// 返回: 1=本次启动成功, 2=已在运行, 0=失败(errorMsg 填原因)
static int Bq02_Start(DWORD* outPid, char* errorMsg, size_t errCount)
{
    if (!outPid || !errorMsg || errCount == 0) return 0;
    *outPid = 0;
    errorMsg[0] = '\0';

    DWORD pid = 0;
    if (Bq02_IsRunning(&pid))
    {
        *outPid = pid;
        return 2;
    }

    WCHAR exePath[MAX_PATH] = { 0 };
    WCHAR exeDir[MAX_PATH]  = { 0 };
    if (!Bq02_LocateExe(exePath, MAX_PATH, exeDir, MAX_PATH))
    {
        _snprintf_s(errorMsg, errCount, _TRUNCATE,
                    "目标程序不存在: 未在工作目录/配置基准目录/主程序目录找到 %ls",
                    BQ02_EXE_NAME);
        return 0;
    }

    WCHAR cmdLine[MAX_PATH + 8] = { 0 };
    _snwprintf_s(cmdLine, MAX_PATH + 8, _TRUNCATE, L"\"%s\"", exePath);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    // CREATE_NO_WINDOW: 不出现控制台窗口; 工作目录=exe 所在目录; 继承父进程环境
    BOOL ok = CreateProcessW(exePath, cmdLine, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, exeDir, &si, &pi);
    if (!ok)
    {
        _snprintf_s(errorMsg, errCount, _TRUNCATE,
                    "启动失败: CreateProcess 错误码 %lu", (unsigned long)GetLastError());
        return 0;
    }

    *outPid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

// 向目标进程发出退出请求(置位命名退出事件), 等待若干秒仍未退出则按 pid 终止
// 全程不操作窗口句柄、不代为恢复桌面
// 返回: 1=已通知退出且进程结束, 2=超时已终止, 3=当前未运行, 0=失败
static int Bq02_Stop(char* infoMsg, size_t infoCount)
{
    if (!infoMsg || infoCount == 0) return 0;
    infoMsg[0] = '\0';

    DWORD pid = Bq02_SnapshotPid();
    if (!Bq02_MutexRunning() && pid == 0)
    {
        _snprintf_s(infoMsg, infoCount, _TRUNCATE, "当前未运行, 无需停止");
        return 3;
    }

    // 1) 置位命名退出事件(进程刚启动时事件可能尚未创建, 短暂轮询等待)
    HANDLE hEvent = NULL;
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)BQ02_EVENT_WAIT_MS;
    do
    {
        hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, BQ02_EVENT_GLOBAL);
        if (!hEvent) hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, BQ02_EVENT_LOCAL);
        if (hEvent) break;
        Sleep(100);
    } while (GetTickCount64() < deadline);

    if (hEvent)
    {
        SetEvent(hEvent);
        CloseHandle(hEvent);
    }

    // 2) 等进程自行退出(窗口由该进程自己销毁)
    if (pid == 0) pid = Bq02_SnapshotPid();
    if (pid == 0)
    {
        _snprintf_s(infoMsg, infoCount, _TRUNCATE, "已通知退出, 进程已结束");
        return 1;
    }

    HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
    if (!hProc)
    {
        _snprintf_s(infoMsg, infoCount, _TRUNCATE,
                    "无法打开目标进程(pid=%lu), 错误码 %lu",
                    (unsigned long)pid, (unsigned long)GetLastError());
        return 0;
    }

    DWORD wr = WaitForSingleObject(hProc, BQ02_STOP_WAIT_MS);
    if (wr == WAIT_OBJECT_0)
    {
        CloseHandle(hProc);
        _snprintf_s(infoMsg, infoCount, _TRUNCATE,
                    "已通知退出, 进程在 %lu 秒内结束",
                    (unsigned long)(BQ02_STOP_WAIT_MS / 1000));
        return 1;
    }

    // 3) 超时: 按进程标识终止(窗口随进程结束由系统回收)
    BOOL killed = TerminateProcess(hProc, 0);
    DWORD killErr = killed ? 0u : GetLastError();
    WaitForSingleObject(hProc, 2000);
    CloseHandle(hProc);

    if (killed)
    {
        _snprintf_s(infoMsg, infoCount, _TRUNCATE,
                    "退出请求超时, 已按进程标识终止(pid=%lu)", (unsigned long)pid);
        return 2;
    }
    _snprintf_s(infoMsg, infoCount, _TRUNCATE,
                "退出请求超时且终止失败(pid=%lu), 错误码 %lu",
                (unsigned long)pid, (unsigned long)killErr);
    return 0;
}

// ============================================================================
// 接口参数解析: 只接受 action=start|stop|status
// ============================================================================
static BOOL Bq02_ExtractAction(const char* body, char* out, size_t outCount)
{
    if (!out || outCount == 0) return FALSE;
    out[0] = '\0';
    if (!body) return FALSE;

    const char* q = strstr(body, "action=");
    if (!q) return FALSE;
    q += 7;

    size_t n = 0;
    while (q[n] != '\0' && q[n] != '&' && n + 1 < outCount)
    {
        char c = q[n];
        if (c == '+') c = ' ';
        out[n] = c;
        ++n;
    }
    out[n] = '\0';

    // 去掉首尾空白
    size_t b = 0, e = n;
    while (b < e && (out[b] == ' ' || out[b] == '\t')) ++b;
    while (e > b && (out[e - 1] == ' ' || out[e - 1] == '\t')) --e;
    if (b > 0) memmove(out, out + b, e - b);
    out[e - b] = '\0';
    return (out[0] != '\0');
}

// JSON 输出: 固定信封 {"ok":1,"code":"...","msg":"..."}
//   withState=TRUE 时附带 exists/running 与 pid(仅 start 使用);
//   状态查询单独走 Bq02_WriteStatusJson, 只返回 exists 与 running。
static int Bq02_WriteJson(char* out, int outSize, int ok, const char* code,
                          const char* msg, BOOL withState, BOOL exists,
                          BOOL running, DWORD pid)
{
    if (!out || outSize <= 0) return -1;
    int n;
    if (withState)
    {
        n = _snprintf_s(out, (size_t)outSize, _TRUNCATE,
            "{\"ok\":%d,\"code\":\"%s\",\"msg\":\"%s\",\"exists\":%d,\"running\":%d,\"pid\":%lu}",
            ok, code, msg, exists ? 1 : 0, running ? 1 : 0, (unsigned long)pid);
    }
    else
    {
        n = _snprintf_s(out, (size_t)outSize, _TRUNCATE,
            "{\"ok\":%d,\"code\":\"%s\",\"msg\":\"%s\"}", ok, code, msg);
    }
    if (n < 0) return -1;
    return n;
}

// 状态查询专用: 只返回 exists 与 running(不返回 pid、配置项或运行时长)
static int Bq02_WriteStatusJson(char* out, int outSize, BOOL exists, BOOL running)
{
    if (!out || outSize <= 0) return -1;
    int n = _snprintf_s(out, (size_t)outSize, _TRUNCATE,
        "{\"ok\":1,\"code\":\"status\",\"msg\":\"%s\",\"exists\":%d,\"running\":%d}",
        exists ? "program_ready" : "program_missing",
        exists ? 1 : 0, running ? 1 : 0);
    if (n < 0) return -1;
    return n;
}

// ============================================================================
// 导出函数 1: 初始化(保留既有签名以对齐子站约定, 内部不使用该参数读取配置)
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI Baiqin02_Init(LPCWSTR cfgDir)
{
    Bq02_EnsureInit();

    // 目录 1: 进程当前工作目录
    WCHAR cur[MAX_PATH] = { 0 };
    DWORD n = GetCurrentDirectoryW(MAX_PATH, cur);
    if (n > 0 && n < MAX_PATH)
        Bq02_NormalizeDir(cur, g_bq02_dir0, MAX_PATH);

    // 目录 2: 配置基准目录(仅作为查找目录使用, 不读取其中任何配置项)
    if (cfgDir && cfgDir[0])
        Bq02_NormalizeDir(cfgDir, g_bq02_dir1, MAX_PATH);

    // 目录 3: 主服务 exe 所在目录
    Bq02_ModuleDir(NULL, g_bq02_dir2, MAX_PATH);

    return TRUE;
}

// ============================================================================
// 页面拼装工具: 原样追加(Put) / 格式化追加(Fmt)
// ============================================================================
static BOOL Bq02_Put(char*& p, size_t& remain, size_t& total, const char* raw)
{
    if (!raw) return FALSE;
    size_t len = strlen(raw);
    if (len + 1 > remain) return FALSE;
    memcpy(p, raw, len);
    p += len;
    remain -= len;
    total += len;
    return TRUE;
}

static BOOL Bq02_Fmt(char*& p, size_t& remain, size_t& total, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf_s(p, remain, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) return FALSE;
    p += n;
    remain -= (size_t)n;
    total += (size_t)n;
    return TRUE;
}

#define BQ02_PUT(raw_)                                        \
    do {                                                      \
        if (!Bq02_Put(p, remain, total, (raw_))) return -1;    \
    } while (0)

// ============================================================================
// 导出函数 2: 生成 /Baiqin02 子站页面
//   siteNameUtf8 : 站点名称(UTF-8), 可为 NULL
//   buf/bufSize  : 调用方分配的缓冲区
//   返回         : 写入字节数(不含 \0); 失败或缓冲区不足返回负数
//   页面只呈现只读事实(文件是否就绪/进程是否运行), 不出现任何配置项内容
// ============================================================================
extern "C" __declspec(dllexport) int WINAPI Baiqin02_GetPage(
    const char* siteNameUtf8, char* buf, int bufSize)
{
    if (!buf || bufSize <= 0) return -1;

    const char* site = (siteNameUtf8 && siteNameUtf8[0]) ? siteNameUtf8 : "LAN Remote Control";

    size_t total = 0;
    char* p = buf;
    size_t remain = (size_t)bufSize;

    // ---- 1. 头部 + 样式(浅色设计稿: 主色 #2F6FB3 / 运行态 #2F9E5F / 停止 #D9534F) ----
    if (!Bq02_Fmt(p, remain, total,
        "<!DOCTYPE html>\n"
        "<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\">\n"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
        "<title>%s · 全屏终端</title>\n"
        "<link rel=\"icon\" href=\"/favicon.ico?v=2\" type=\"image/x-icon\">\n"
        "<style>\n"
        "*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent;}\n"
        "body{background:#eef2f8;color:#1f2a37;font-family:system-ui,-apple-system,\"Segoe UI\",\"Microsoft YaHei\",sans-serif;"
        "min-height:100vh;padding:16px 14px 40px;-webkit-font-smoothing:antialiased;}\n"
        ".wrap{max-width:420px;margin:0 auto;display:flex;flex-direction:column;gap:14px;}\n"
        ".top{display:flex;align-items:center;gap:10px;padding:12px 14px;border-bottom:1px solid #e3e9f2;"
        "background:#fbfcfe;border-radius:18px 18px 0 0;}\n"
        ".back{display:inline-flex;align-items:center;gap:3px;padding:6px 12px 6px 9px;border:1px solid #d9e6f5;"
        "border-radius:20px;background:#eef5fc;color:#2f6fb3;font-size:13px;line-height:1;cursor:pointer;}\n"
        ".back:active{background:#e3eefa;}\n"
        ".site{font-size:14px;font-weight:600;color:#1f2a37;}\n"
        ".card{background:#fff;border:1px solid #e3e9f2;border-radius:14px;padding:16px;box-shadow:0 2px 8px rgba(31,42,55,.04);}\n"
        ".statusline{display:flex;align-items:center;gap:9px;margin-bottom:14px;}\n"
        ".dot{width:9px;height:9px;border-radius:50%%;background:#9aa6b8;box-shadow:0 0 0 3px rgba(154,166,184,.16);}\n"
        ".dot.on{background:#2f9e5f;box-shadow:0 0 0 3px rgba(47,158,95,.16);}\n"
        ".st{font-size:16px;font-weight:600;}\n"
        ".tag{margin-left:auto;font-size:11px;line-height:1;padding:4px 9px;border-radius:9px;color:#6b7a90;"
        "background:#f1f4f9;border:1px solid #e6ebf3;}\n"
        ".tag.on{color:#1e7a48;background:#e9f7ef;border-color:#cdecd9;}\n"
        ".kv{display:flex;justify-content:space-between;align-items:center;font-size:13px;padding:9px 0;}\n"
        ".kv+.kv{border-top:1px dashed #edf1f7;}\n"
        ".kv .k{color:#6b7a90;}\n"
        ".kv .v{font-weight:500;}\n"
        ".kv .v.ok{color:#2f9e5f;}\n"
        ".kv .v.off{color:#9aa6b8;}\n"
        ".btn{width:100%%;height:46px;border:none;border-radius:12px;font-size:15px;font-weight:600;"
        "cursor:pointer;letter-spacing:.2px;font-family:inherit;}\n"
        ".btn-primary{background:linear-gradient(180deg,#3a7abb,#2f6fb3);color:#fff;box-shadow:0 6px 14px rgba(47,111,179,.22);}\n"
        ".btn-primary:active{background:#285e99;box-shadow:none;}\n"
        ".btn-danger{background:#fff;color:#d9534f;border:1px solid #f0cbc9;}\n"
        ".btn-danger:active{background:#fdf3f2;}\n"
        ".btn[disabled]{background:#f3f6fa;color:#c9d2e0;border:1px solid #e6ebf3;box-shadow:none;cursor:not-allowed;}\n"
        ".err{min-height:18px;font-size:12.5px;line-height:1.5;color:#c0392b;padding:0 2px;}\n"
        ".notes{margin-top:2px;padding:0 4px;list-style:none;display:flex;flex-direction:column;gap:8px;}\n"
        ".notes li{position:relative;padding-left:12px;font-size:12px;line-height:1.65;color:#6b7a90;}\n"
        ".notes li::before{content:\"\";position:absolute;left:0;top:7px;width:4px;height:4px;border-radius:50%%;background:#c2ccdb;}\n"
        "</style>\n</head>\n<body>\n"
        "<div class=\"wrap\">\n"
        "  <div class=\"top\">\n"
        "    <button class=\"back\" onclick=\"history.length>1?history.back():location.href='/';\"\n"
        "      title=\"返回主站\">&#8249; 返回</button>\n"
        "    <span class=\"site\">%s · 全屏终端</span>\n"
        "  </div>\n", site, site))
        return -1;

    // ---- 2. 状态卡: 只呈现"程序文件是否就绪 / 进程是否在运行"两项只读事实 ----
    BQ02_PUT(
        "  <div class=\"card\">\n"
        "    <div class=\"statusline\">\n"
        "      <span class=\"dot\" id=\"dot\"></span>\n"
        "      <span class=\"st\" id=\"st\">未运行</span>\n"
        "      <span class=\"tag\" id=\"tag\">待调度</span>\n"
        "    </div>\n"
        "    <div class=\"kv\"><span class=\"k\">程序文件</span><span class=\"v off\" id=\"vexists\">检测中</span></div>\n"
        "    <div class=\"kv\"><span class=\"k\">进程状态</span><span class=\"v off\" id=\"vproc\">检测中</span></div>\n"
        "  </div>\n");

    // ---- 3. 操作区: 启动(点击即执行, 无需确认) / 停止(仅运行中可用) ----
    BQ02_PUT(
        "  <button class=\"btn btn-primary\" id=\"btnStart\" disabled>启动 Baiqin03</button>\n"
        "  <button class=\"btn btn-danger\" id=\"btnStop\" disabled>停止</button>\n"
        "  <div class=\"err\" id=\"err\"></div>\n");

    // ---- 4. 说明区: 固定文案三句, 不随配置变化 ----
    BQ02_PUT(
        "  <ul class=\"notes\">\n"
        "    <li>启动后目标机进入全屏空白显示</li>\n"
        "    <li>退出由目标机本地快捷键或本页停止按钮完成</li>\n"
        "    <li>重复启动不会产生第二个实例</li>\n"
        "  </ul>\n"
        "</div>\n");

    // ---- 5. 脚本: 状态轮询 + 启动(无需确认) + 停止 + 可读错误提示 ----
    BQ02_PUT(
        "<script>\n"
        "var API='/Baiqin02/api';\n"
        "var st={exists:false,running:false,pid:0};\n"
        "var dot=document.getElementById('dot'),elSt=document.getElementById('st'),elTag=document.getElementById('tag'),\n"
        "    vEx=document.getElementById('vexists'),vProc=document.getElementById('vproc'),\n"
        "    btnStart=document.getElementById('btnStart'),btnStop=document.getElementById('btnStop'),\n"
        "    errBox=document.getElementById('err');\n"
        "function showErr(t){errBox.textContent=t||'';}\n"
        "function render(){\n"
        "  elSt.textContent=st.running?'运行中':'未运行';\n"
        "  elTag.textContent=st.running?'已启动':'待调度';\n"
        "  dot.className='dot'+(st.running?' on':'');\n"
        "  elTag.className='tag'+(st.running?' on':'');\n"
        "  vEx.textContent=st.exists?'已就绪':'未找到';\n"
        "  vEx.className='v '+(st.exists?'ok':'off');\n"
        "  vProc.textContent=st.running?'正在运行':'未启动';\n"
        "  vProc.className='v '+(st.running?'':'off');\n"
        "  btnStart.textContent='启动 Baiqin03';\n"
        "  btnStart.disabled=st.running||!st.exists;\n"
        "  btnStop.disabled=!st.running;\n"
        "}\n"
        "function api(action){\n"
        "  return fetch(API,{method:'POST',cache:'no-store',\n"
        "    headers:{'Content-Type':'application/x-www-form-urlencoded'},\n"
        "    body:'action='+action}).then(function(r){return r.json();});\n"
        "}\n"
        "function refresh(){\n"
        "  api('status').then(function(j){\n"
        "    if(j&&j.ok){st.exists=!!j.exists;st.running=!!j.running;st.pid=j.pid||0;render();}\n"
        "    else{showErr((j&&j.msg)||'状态查询失败');}\n"
        "  }).catch(function(){showErr('状态查询请求失败');});\n"
        "}\n"
        "btnStart.onclick=function(){\n"
        "  if(btnStart.disabled)return;\n"
        "  showErr('');btnStart.textContent='启动中…';btnStart.disabled=true;\n"
        "  api('start').then(function(j){\n"
        "    if(!(j&&j.ok)){showErr((j&&j.msg)||'启动失败');}\n"
        "    refresh();\n"
        "  }).catch(function(){showErr('启动请求失败');refresh();});\n"
        "};\n"
        "btnStop.onclick=function(){\n"
        "  showErr('');btnStop.disabled=true;btnStop.textContent='停止中…';\n"
        "  api('stop').then(function(j){\n"
        "    btnStop.textContent='停止';\n"
        "    if(!(j&&j.ok)){showErr((j&&j.msg)||'停止失败');}\n"
        "    refresh();\n"
        "  }).catch(function(){btnStop.textContent='停止';showErr('停止请求失败');refresh();});\n"
        "};\n"
        "refresh();\n"
        "setInterval(refresh,2000);\n"
        "</script>\n"
        "</body>\n</html>\n");

    if (remain == 0) return -1;
    buf[total] = '\0';
    return (int)total;
}

// ============================================================================
// 导出函数 3: 处理 POST /Baiqin02/api
//   请求体: 表单编码, action = start | stop | status (其余动作一律拒绝)
//   返回  : JSON 字节数; 失败 <0
//   说明  : 不读写配置文件, 不返回任何配置键值, 不返回运行时长
// ============================================================================
extern "C" __declspec(dllexport) int WINAPI Baiqin02_Api(
    const char* body, char* out, int outSize)
{
    if (!out || outSize <= 0) return -1;
    out[0] = '\0';

    char action[64] = { 0 };
    if (!Bq02_ExtractAction(body, action, sizeof(action)))
        return Bq02_WriteJson(out, outSize, 0, "bad_request", "请求缺少 action 参数", FALSE, FALSE, FALSE, 0);

    Bq02_EnsureInit();
    if (!g_bq02_csReady)
        return Bq02_WriteJson(out, outSize, 0, "not_ready", "子站尚未初始化", FALSE, FALSE, FALSE, 0);

    int ret;
    EnterCriticalSection(&g_bq02_cs);

    if (strcmp(action, "status") == 0)
    {
        WCHAR exePath[MAX_PATH] = { 0 };
        BOOL exists = Bq02_LocateExe(exePath, MAX_PATH, NULL, 0);
        DWORD pid = 0;
        BOOL running = Bq02_IsRunning(&pid);
        ret = Bq02_WriteStatusJson(out, outSize, exists, running);
    }
    else if (strcmp(action, "start") == 0)
    {
        DWORD pid = 0;
        char errorMsg[512] = { 0 };
        int r = Bq02_Start(&pid, errorMsg, sizeof(errorMsg));
        if (r == 1)
            ret = Bq02_WriteJson(out, outSize, 1, "started", "已启动", TRUE, TRUE, TRUE, pid);
        else if (r == 2)
            ret = Bq02_WriteJson(out, outSize, 1, "already_running", "已在运行, 未重复启动", TRUE, TRUE, TRUE, pid);
        else
            ret = Bq02_WriteJson(out, outSize, 0, "start_failed", errorMsg, FALSE, FALSE, FALSE, 0);
    }
    else if (strcmp(action, "stop") == 0)
    {
        char infoMsg[512] = { 0 };
        int r = Bq02_Stop(infoMsg, sizeof(infoMsg));
        if (r == 1)
            ret = Bq02_WriteJson(out, outSize, 1, "stopped", infoMsg, FALSE, FALSE, FALSE, 0);
        else if (r == 2)
            ret = Bq02_WriteJson(out, outSize, 1, "terminated", infoMsg, FALSE, FALSE, FALSE, 0);
        else if (r == 3)
            ret = Bq02_WriteJson(out, outSize, 1, "not_running", infoMsg, FALSE, FALSE, FALSE, 0);
        else
            ret = Bq02_WriteJson(out, outSize, 0, "stop_failed", infoMsg, FALSE, FALSE, FALSE, 0);
    }
    else
    {
        // 未识别动作: 不执行任何进程操作
        char msg[128] = { 0 };
        _snprintf_s(msg, sizeof(msg), _TRUNCATE, "不支持的操作: %s", action);
        ret = Bq02_WriteJson(out, outSize, 0, "bad_action", msg, FALSE, FALSE, FALSE, 0);
    }

    LeaveCriticalSection(&g_bq02_cs);
    return ret;
}

// ============================================================================
// DLL 入口: 只记录模块句柄, 不在加载回调内启动进程或做耗时操作
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_bq02_hSelf = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
