// ============================================================================
// Baiqin03.cpp
// 柏钦远控 - 全屏空白显示客户端 (Baiqin03)
// ----------------------------------------------------------------------------
//   由 Baiqin02.dll 调度(也可手工直接运行):
//     · 无边框弹出式窗口, 无系统菜单/标题栏/滚动条, 因此没有关闭/最小化/还原按钮;
//     · 窗口矩形取目标显示器 rcMonitor(包含任务栏区域), 任务栏被完全覆盖;
//     · 客户区填充单一背景色(默认黑), 不绘制文字/图标/边框, 可选隐藏鼠标指针;
//     · 始终置顶: 定时重新置顶 + 前台切换事件回调立即重新激活并置顶;
//     · 可选严格模式: 低级键盘钩子吞掉系统键/切换窗口/关闭窗口/呼出开始菜单等组合;
//     · 单实例: 只依内核命名互斥体判定, 不使用任何磁盘文件/标记, 崩溃后不留残留;
//     · 退出三条途径(全局组合键 / 远程退出消息或命名事件 / 看门狗)走同一清理入口;
//     · 窗口与进程同生共死: 销毁窗口 -> 消息循环结束 -> 进程立即退出,
//       进程被外部终止时窗口随进程由系统一并回收, 不依赖任何清理代码。
//
//   与 Baiqin02.dll 共享的标识(三处必须逐字一致):
//     窗口类名      Baiqin03FullScreenWnd
//     单实例互斥体  Global\Baiqin03_Mutex
//     退出消息      WM_APP + 1
//   另附加命名退出事件 Global\Baiqin03_ExitEvent(供子站置位, 不必枚举窗口);
//   非管理员会话下 Global\ 命名空间可能不可用, 自动降级为 Local\ 同名对象。
//
//   配置文件: <本程序目录>\baiqin_config.ini 的 [Baiqin03] 节
//     键缺失时按默认值补写, 已存在则不改动; 读取兼容 UTF-8/UTF-16/ANSI 编码。
//     ExitHotkey 留空(等号后无值) 表示"不使用退出快捷键": 不注册任何组合键,
//       此时只能通过远程停止(AllowRemoteStop=1) 或 看门狗(WatchdogMinutes>0) 退出;
//       若同时禁止远程停止且未启用看门狗, 视为无任何退出通道, 拒绝进入全屏并写日志。
//     StrictMode 默认 1(严格模式开启): 装 WH_KEYBOARD_LL 吞掉 Win/Alt+Tab/Alt+Esc/
//       Ctrl+Esc/Alt+F4; 需要放行时在 ini 里显式写 StrictMode=0。
//
//   会话弹窗: 03 运行期间本进程监听 \\.\pipe\Baiqin03Popup, 收到文本后读同目录
//     BaiqinSessionPopupConfig.ini, 直接把 k04.gif/k05.gif/文字画在全屏窗口客户区;
//     不另建窗口, 因此不与全屏置顶/抢前台冲突, 也不依赖 BaiqinSessionPopup.exe。
//     03 未运行时由网页服务回落到 BaiqinSessionPopup.exe 显示(其窗口照旧置顶)。
//
//   系统边界(无法也不应拦截, 详见交付说明):
//     安全注意序列进入的安全桌面、系统锁定/切换用户、
//     更高权限且自身置顶的窗口与系统级弹窗、任务管理器结束进程。
//
//   开发环境: VS2022 x64 Release, 纯 Win32, 无 MFC/Qt, 静态运行库(MT),
//   窗口子系统, 宽字符入口 wWinMain。
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#if !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0601
#endif
#if !defined(WINVER)
#define WINVER 0x0601
#endif

// 强制窄字符串字面量以 UTF-8 编码存储(日志与 HTML 均为 UTF-8)
#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "msimg32.lib")

// ============================================================================
// 常量与共享标识
// ============================================================================
#define BQ03_WND_CLASS      L"Baiqin03FullScreenWnd"
#define BQ03_MUTEX_GLOBAL   L"Global\\Baiqin03_Mutex"
#define BQ03_MUTEX_LOCAL    L"Local\\Baiqin03_Mutex"
#define BQ03_EVENT_GLOBAL   L"Global\\Baiqin03_ExitEvent"
#define BQ03_EVENT_LOCAL    L"Local\\Baiqin03_ExitEvent"
#define BQ03_MSG_EXIT       (WM_APP + 1)          // 约定的远程退出消息

#define BQ03_INI_NAME       L"baiqin_config.ini"
#define BQ03_INI_SECTION    L"Baiqin03"
#define BQ03_LOG_NAME       L"Baiqin03.log"

#define IDT_REASSERT        1
#define IDT_WATCHDOG        2
#define IDT_POPUP           3
#define HOTKEY_ID_PRIMARY   1
#define HOTKEY_ID_SPARE     2

// ---- 内嵌会话弹窗(03 运行期间由 03 自己显示, 不走 BaqinSessionPopup.exe) ----
//   消息通道: 命名管道 \\.\pipe\Baiqin03Popup(UTF-8 文本), 服务端 /notify 优先投递到这里
//   版式来源: 同目录 BaiqinSessionPopupConfig.ini, 每次弹出时现读(只读不写)
//   绘制方式: 画在全屏窗口自身客户区, 不另建窗口 -> 不与置顶/抢前台策略冲突
#define BQ03_MSG_POPUP      (WM_APP + 2)          // 管道线程 -> 主线程
#define BQ03_POPUP_PIPE     L"\\\\.\\pipe\\Baiqin03Popup"
#define BQ03_POPUP_INI      L"BaiqinSessionPopupConfig.ini"
#define BQ03_POPUP_W        480
#define BQ03_POPUP_H        200
#define BQ03_POPUP_ANIM_MS  100
#define BQ03_POPUP_STATIC_MS 5000     // 非跑马灯: 静态显示时长(毫秒)
#define BQ03_POPUP_FADE_STEP  15      // 淡出透明度步长(每 100ms 一档)
#define BQ03_POPUP_SCROLL_PASSES 2    // 跑马灯: 完整跑完几趟后淡出
#define BQ03_POPUP_MAX_CHARS 2047

// 进程退出码(二次启动使用独立退出码, 与正常退出区分)
#define EXIT_OK             0
#define EXIT_ALREADY_RUNNING 2
#define EXIT_WINDOW_FAIL    3
#define EXIT_HOTKEY_FAIL    4
#define EXIT_MONITOR_FAIL   5
#define EXIT_MUTEX_FAIL     6

// 退出原因(仅用于日志)
enum Bq03_ExitReason
{
    BQ03_EXIT_HOTKEY = 0,
    BQ03_EXIT_REMOTE,
    BQ03_EXIT_WATCHDOG,
};

// ============================================================================
// 运行时状态
// ============================================================================
struct Bq03Config
{
    WCHAR exitHotkey[64];        // 退出组合键文本
    WCHAR exitHotkeySpare[64];   // 备用退出组合键文本(可为空)
    BOOL  coverAll;              // TRUE=全部显示器, FALSE=仅主显示器
    int   reassertMs;            // 重新置顶间隔
    int   watchdogMinutes;       // 最长运行分钟数, 0=不限制
    COLORREF bgColor;            // 背景色
    BOOL  hideCursor;
    BOOL  strictMode;
    BOOL  allowRemoteStop;
};

static Bq03Config   g_bq03_cfg;
static HWND         g_bq03_hwnd      = NULL;
static HANDLE       g_bq03_mutex     = NULL;
static HANDLE       g_bq03_exitEvent = NULL;   // 子站置位 -> 请求退出
static HANDLE       g_bq03_quitEvent = NULL;   // 监听线程退出信号
static HANDLE       g_bq03_watchThr  = NULL;   // 退出事件监听线程
static HBRUSH       g_bq03_brush     = NULL;
static HHOOK        g_bq03_keyHook   = NULL;
static HWINEVENTHOOK g_bq03_winEvent = NULL;
static BOOL         g_bq03_running   = TRUE;
static BOOL         g_bq03_exiting   = FALSE;
static UINT         g_bq03_hotkeyVk1 = 0;
static UINT         g_bq03_hotkeyVk2 = 0;
static BOOL         g_bq03_hotkey1Registered = FALSE;
static BOOL         g_bq03_hotkey2Registered = FALSE;
static int          g_bq03_exitReason = BQ03_EXIT_HOTKEY;
static WCHAR        g_bq03_exeDir[MAX_PATH] = { 0 };
static WCHAR        g_bq03_iniPath[MAX_PATH] = { 0 };
static BOOL         g_popup_visible  = FALSE;   // 内嵌会话弹窗是否显示中
static HANDLE       g_popup_pipeQuit = NULL;    // 弹窗管道线程退出事件

// ============================================================================
// 日志(诊断用途, 不是运行状态标记, 不参与任何单实例判定)
// ============================================================================
static void Bq03_Log(const char* fmt, ...)
{
    if (!g_bq03_exeDir[0]) return;

    char line[1024] = { 0 };
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(line, sizeof(line), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (line[0] == '\0')
    {
        // 格式化失败(典型原因: 用 %ls 传了中文宽字符)时至少留下可读标记, 避免空行
        _snprintf_s(line, sizeof(line), _TRUNCATE,
                    "(log format failed: keep %%ls args ASCII)");
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    char stamp[64] = { 0 };
    _snprintf_s(stamp, sizeof(stamp), _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d ",
                (int)st.wYear, (int)st.wMonth, (int)st.wDay,
                (int)st.wHour, (int)st.wMinute, (int)st.wSecond);

    WCHAR path[MAX_PATH] = { 0 };
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s%s", g_bq03_exeDir, BQ03_LOG_NAME);

    HANDLE h = CreateFileW(path,
                           FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    DWORD written = 0;
    BOOL ok = TRUE;
    ok = WriteFile(h, stamp, (DWORD)strlen(stamp), &written, NULL) && ok;
    ok = WriteFile(h, line, (DWORD)strlen(line), &written, NULL) && ok;
    ok = WriteFile(h, "\r\n", 2, &written, NULL) && ok;
    (void)ok;
    CloseHandle(h);
}

// ============================================================================
// 目录 / 路径
// ============================================================================
static BOOL Bq03_InitExeDir(void)
{
    WCHAR path[MAX_PATH] = { 0 };
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return FALSE;

    WCHAR* slash = NULL;
    for (WCHAR* q = path; *q != L'\0'; ++q)
    {
        if (*q == L'\\' || *q == L'/') slash = q;
    }
    if (!slash) return FALSE;
    slash[1] = L'\0';
    wcscpy_s(g_bq03_exeDir, MAX_PATH, path);

    _snwprintf_s(g_bq03_iniPath, MAX_PATH, _TRUNCATE, L"%s%s", g_bq03_exeDir, BQ03_INI_NAME);
    return TRUE;
}

// ============================================================================
// 配置: 编码兼容读取(UTF-16 LE/BE、UTF-8(含 BOM)、ANSI) + 缺省补写
// ============================================================================
static WCHAR g_bq03_iniText[65536] = { 0 };   // 解码后的 INI 全文(宽字符)
static BOOL  g_bq03_iniLoaded = FALSE;

static BOOL Bq03_LoadIniText(void)
{
    if (g_bq03_iniLoaded) return (g_bq03_iniText[0] != L'\0');
    g_bq03_iniLoaded = TRUE;
    g_bq03_iniText[0] = L'\0';

    HANDLE h = CreateFileW(g_bq03_iniPath,
                           GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    static BYTE raw[262144];
    DWORD size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size == 0)
    {
        CloseHandle(h);
        return FALSE;
    }
    if (size > sizeof(raw)) size = (DWORD)sizeof(raw);

    DWORD rd = 0;
    BOOL readOk = ReadFile(h, raw, size, &rd, NULL);
    CloseHandle(h);
    if (!readOk || rd == 0) return FALSE;

    if (rd >= 2 && raw[0] == 0xFF && raw[1] == 0xFE)
    {
        // UTF-16 LE
        size_t chars = (size_t)(rd - 2) / 2;
        if (chars >= 65536) chars = 65535;
        memcpy(g_bq03_iniText, raw + 2, chars * 2);
        g_bq03_iniText[chars] = L'\0';
        return TRUE;
    }
    if (rd >= 2 && raw[0] == 0xFE && raw[1] == 0xFF)
    {
        // UTF-16 BE: 逐字交换字节
        size_t chars = (size_t)(rd - 2) / 2;
        if (chars >= 65536) chars = 65535;
        for (size_t i = 0; i < chars; ++i)
        {
            WCHAR c = (WCHAR)((raw[2 + i * 2] << 8) | raw[3 + i * 2]);
            g_bq03_iniText[i] = c;
        }
        g_bq03_iniText[chars] = L'\0';
        return TRUE;
    }

    // UTF-8(含 BOM) 或 ANSI: 先按 UTF-8 严格解码, 失败再按本地代码页
    int offset = 0;
    if (rd >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) offset = 3;
    int bytes = (int)(rd - (DWORD)offset);

    int cch = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                  (LPCCH)(raw + offset), bytes, NULL, 0);
    int cp = CP_UTF8;
    if (cch <= 0)
    {
        cp = CP_ACP;
        cch = MultiByteToWideChar(CP_ACP, 0, (LPCCH)(raw + offset), bytes, NULL, 0);
    }
    if (cch <= 0) return FALSE;
    if (cch >= 65536) cch = 65535;
    MultiByteToWideChar(cp, 0, (LPCCH)(raw + offset), bytes, g_bq03_iniText, cch);
    g_bq03_iniText[cch] = L'\0';
    return TRUE;
}

// 在当前节内查找键值; 命中返回 TRUE
//   section/key 大小写不敏感; 值去掉首尾空白与包裹引号
static BOOL Bq03_SearchKey(const WCHAR* section, const WCHAR* key,
                           WCHAR* out, size_t outCount)
{
    if (!section || !key || !out || outCount == 0) return FALSE;
    out[0] = L'\0';
    if (!Bq03_LoadIniText()) return FALSE;

    const WCHAR* p = g_bq03_iniText;
    BOOL inSection = FALSE;

    while (*p != L'\0')
    {
        // 取一行
        const WCHAR* lineEnd = p;
        while (*lineEnd != L'\0' && *lineEnd != L'\r' && *lineEnd != L'\n') ++lineEnd;
        const WCHAR* next = lineEnd;
        while (*next == L'\r' || *next == L'\n') ++next;

        // 跳行首空白
        const WCHAR* s = p;
        while (s < lineEnd && (*s == L' ' || *s == L'\t')) ++s;

        if (s < lineEnd && (*s == L';' || *s == L'#'))
        {
            p = next;                       // 注释行
            continue;
        }
        if (s < lineEnd && *s == L'[')
        {
            // 节头 [section]
            const WCHAR* e = s + 1;
            while (e < lineEnd && *e != L']') ++e;
            WCHAR name[128] = { 0 };
            size_t len = (size_t)(e - (s + 1));
            if (len >= 128) len = 127;
            for (size_t i = 0; i < len; ++i) name[i] = (s + 1)[i];
            name[len] = L'\0';
            // 去尾部空白
            while (len > 0 && (name[len - 1] == L' ' || name[len - 1] == L'\t')) name[--len] = L'\0';
            inSection = (_wcsicmp(name, section) == 0);
            p = next;
            continue;
        }

        if (inSection && s < lineEnd)
        {
            // key=value
            const WCHAR* eq = s;
            while (eq < lineEnd && *eq != L'=') ++eq;
            if (eq < lineEnd)
            {
                // 键名去尾空白
                const WCHAR* keyEnd = eq;
                while (keyEnd > s && (keyEnd[-1] == L' ' || keyEnd[-1] == L'\t')) --keyEnd;
                size_t keyLen = (size_t)(keyEnd - s);

                BOOL match = FALSE;
                if (keyLen == wcslen(key))
                {
                    match = TRUE;
                    for (size_t i = 0; i < keyLen; ++i)
                    {
                        WCHAR a = s[i];
                        WCHAR b = key[i];
                        if (a >= L'A' && a <= L'Z') a = (WCHAR)(a + 32);
                        if (b >= L'A' && b <= L'Z') b = (WCHAR)(b + 32);
                        if (a != b) { match = FALSE; break; }
                    }
                }
                if (match)
                {
                    const WCHAR* v = eq + 1;
                    while (v < lineEnd && (*v == L' ' || *v == L'\t')) ++v;
                    const WCHAR* ve = lineEnd;
                    while (ve > v && (ve[-1] == L' ' || ve[-1] == L'\t')) --ve;

                    size_t vlen = (size_t)(ve - v);
                    if (vlen >= 2 && v[0] == L'"' && v[vlen - 1] == L'"')
                    {
                        ++v;
                        vlen -= 2;
                    }
                    if (vlen >= outCount) vlen = outCount - 1;
                    for (size_t i = 0; i < vlen; ++i) out[i] = v[i];
                    out[vlen] = L'\0';
                    return TRUE;
                }
            }
        }
        p = next;
    }
    return FALSE;
}

// 读取字符串键; 缺失则用默认值并补写(只写缺失键, 不改动已存在键)
static void Bq03_GetStringKey(const WCHAR* key, const WCHAR* def, WCHAR* out, size_t outCount)
{
    if (!out || outCount == 0) return;
    if (!Bq03_SearchKey(BQ03_INI_SECTION, key, out, outCount))
    {
        wcsncpy_s(out, outCount, def, _TRUNCATE);
        WritePrivateProfileStringW(BQ03_INI_SECTION, key, def, g_bq03_iniPath);
    }
}

static int Bq03_GetIntKey(const WCHAR* key, int def)
{
    WCHAR val[64] = { 0 };
    if (!Bq03_SearchKey(BQ03_INI_SECTION, key, val, 64))
    {
        WCHAR defText[32] = { 0 };
        _snwprintf_s(defText, 32, _TRUNCATE, L"%d", def);
        WritePrivateProfileStringW(BQ03_INI_SECTION, key, defText, g_bq03_iniPath);
        return def;
    }
    if (!val[0]) return def;
    return _wtoi(val);
}

// 解析六位十六进制背景色 (允许前导 '#'、两端空白); 非法回退黑色并记日志
static COLORREF Bq03_ParseColor(const WCHAR* text)
{
    if (!text) return RGB(0, 0, 0);

    const WCHAR* p = text;
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p == L'#') ++p;
    size_t len = wcslen(p);
    while (len > 0 && (p[len - 1] == L' ' || p[len - 1] == L'\t')) --len;

    if (len != 6)
    {
        Bq03_Log("BackgroundColor 非法: \"%ls\", 需 6 位十六进制(可带 #), 回退黑色 000000", text);
        return RGB(0, 0, 0);
    }

    unsigned int v = 0;
    for (size_t i = 0; i < 6; ++i)
    {
        WCHAR c = p[i];
        unsigned int d;
        if (c >= L'0' && c <= L'9') d = (unsigned int)(c - L'0');
        else if (c >= L'a' && c <= L'f') d = (unsigned int)(c - L'a' + 10);
        else if (c >= L'A' && c <= L'F') d = (unsigned int)(c - L'A' + 10);
        else
        {
            Bq03_Log("BackgroundColor 非法: \"%ls\", 需 6 位十六进制(可带 #), 回退黑色 000000", text);
            return RGB(0, 0, 0);
        }
        v = (v << 4) | d;
    }
    return RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
}

static void Bq03_LoadConfig(void)
{
    ZeroMemory(&g_bq03_cfg, sizeof(g_bq03_cfg));

    {
        WCHAR tmp[64] = { 0 };
        Bq03_GetStringKey(L"ExitHotkey", L"Ctrl+Alt+Shift+F12", tmp, 64);
        wcscpy_s(g_bq03_cfg.exitHotkey, 64, tmp);

        WCHAR tmp2[64] = { 0 };
        Bq03_GetStringKey(L"ExitHotkey2", L"", tmp2, 64);
        wcscpy_s(g_bq03_cfg.exitHotkeySpare, 64, tmp2);
    }

    WCHAR cover[32] = { 0 };
    Bq03_GetStringKey(L"CoverMonitors", L"all", cover, 32);
    g_bq03_cfg.coverAll = (_wcsicmp(cover, L"primary") != 0);

    g_bq03_cfg.reassertMs = Bq03_GetIntKey(L"ReassertMs", 200);
    if (g_bq03_cfg.reassertMs < 100) g_bq03_cfg.reassertMs = 100;

    g_bq03_cfg.watchdogMinutes = Bq03_GetIntKey(L"WatchdogMinutes", 0);
    if (g_bq03_cfg.watchdogMinutes < 0) g_bq03_cfg.watchdogMinutes = 0;

    WCHAR color[32] = { 0 };
    Bq03_GetStringKey(L"BackgroundColor", L"000000", color, 32);
    g_bq03_cfg.bgColor = Bq03_ParseColor(color);

    g_bq03_cfg.hideCursor    = (Bq03_GetIntKey(L"HideCursor", 1) != 0);
    // 严格模式默认开启(键缺失即按 1 补写); 需要放行时在 ini 里显式写 StrictMode=0
    g_bq03_cfg.strictMode    = (Bq03_GetIntKey(L"StrictMode", 1) != 0);
    g_bq03_cfg.allowRemoteStop = (Bq03_GetIntKey(L"AllowRemoteStop", 1) != 0);
}

// ============================================================================
// 组合键解析: Ctrl/Alt/Shift/Win + F1~F24 / 字母 / 数字
// ============================================================================
static BOOL Bq03_ParseHotkey(const WCHAR* text, UINT* outMods, UINT* outVk)
{
    if (!outMods || !outVk) return FALSE;
    *outMods = 0;
    *outVk = 0;
    if (!text || !text[0]) return FALSE;

    WCHAR buf[64] = { 0 };
    wcsncpy_s(buf, 64, text, _TRUNCATE);

    UINT mods = 0;
    UINT vk = 0;
    WCHAR* ctx = NULL;
    WCHAR* token = wcstok_s(buf, L"+", &ctx);
    while (token)
    {
        // 去首尾空白
        while (*token == L' ' || *token == L'\t') ++token;
        WCHAR* end = token + wcslen(token);
        while (end > token && (end[-1] == L' ' || end[-1] == L'\t')) --end;
        *end = L'\0';

        if (_wcsicmp(token, L"Ctrl") == 0 || _wcsicmp(token, L"Control") == 0)
            mods |= MOD_CONTROL;
        else if (_wcsicmp(token, L"Alt") == 0)
            mods |= MOD_ALT;
        else if (_wcsicmp(token, L"Shift") == 0)
            mods |= MOD_SHIFT;
        else if (_wcsicmp(token, L"Win") == 0 || _wcsicmp(token, L"Windows") == 0)
            mods |= MOD_WIN;
        else if (wcslen(token) == 1)
        {
            WCHAR c = token[0];
            if (c >= L'a' && c <= L'z') c = (WCHAR)(c - 32);
            if (c >= L'A' && c <= L'Z')      vk = (UINT)c;
            else if (c >= L'0' && c <= L'9') vk = (UINT)c;
            else return FALSE;
        }
        else if (token[0] == L'F' || token[0] == L'f')
        {
            int idx = _wtoi(token + 1);
            if (idx < 1 || idx > 24) return FALSE;
            vk = (UINT)(VK_F1 + idx - 1);
        }
        else
        {
            return FALSE;
        }
        token = wcstok_s(NULL, L"+", &ctx);
    }

    if (vk == 0) return FALSE;
    *outMods = mods;
    *outVk = vk;
    return TRUE;
}

// ============================================================================
// DPI 感知(每监视器), 及显示器矩形计算
// ============================================================================
static void Bq03_EnableDpiAware(void)
{
    typedef BOOL (WINAPI *PFN_SPDAC)(HANDLE);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32)
    {
        PFN_SPDAC fn = (PFN_SPDAC)(void*)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (fn)
        {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4
            if (fn((HANDLE)(LONG_PTR)-4)) return;
        }
    }
    SetProcessDPIAware();
}

struct Bq03_RectCtx
{
    RECT rc;
    BOOL any;
};

static BOOL CALLBACK Bq03_MonitorProc(HMONITOR, HDC, LPRECT rc, LPARAM param)
{
    Bq03_RectCtx* ctx = (Bq03_RectCtx*)param;
    if (!ctx || !rc) return TRUE;
    if (!ctx->any)
    {
        ctx->rc = *rc;
        ctx->any = TRUE;
    }
    else
    {
        RECT merged;
        UnionRect(&merged, &ctx->rc, rc);
        ctx->rc = merged;
    }
    return TRUE;
}

// 目标矩形: 全部显示器取并集; 仅主显示器取 rcMonitor(含任务栏区域)
static BOOL Bq03_ComputeRect(BOOL coverAll, RECT* out)
{
    if (!out) return FALSE;
    SetRectEmpty(out);

    if (coverAll)
    {
        Bq03_RectCtx ctx;
        ctx.any = FALSE;
        SetRectEmpty(&ctx.rc);
        if (!EnumDisplayMonitors(NULL, NULL, Bq03_MonitorProc, (LPARAM)&ctx)) return FALSE;
        if (!ctx.any) return FALSE;
        *out = ctx.rc;
        return TRUE;
    }

    POINT origin;
    origin.x = 0;
    origin.y = 0;
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    if (!mon) return FALSE;

    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return FALSE;
    *out = mi.rcMonitor;
    return TRUE;
}

// ============================================================================
// 置顶 / 抢回前台
// ============================================================================
static void Bq03_ForceForeground(HWND hwnd)
{
    if (!hwnd || g_bq03_exiting) return;
    HWND fg = GetForegroundWindow();
    if (fg == hwnd) return;

    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    DWORD myThread = GetCurrentThreadId();
    BOOL attached = FALSE;
    if (fgThread && fgThread != myThread)
    {
        attached = AttachThreadInput(myThread, fgThread, TRUE);
    }
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    SetFocus(hwnd);
    if (attached)
    {
        AttachThreadInput(myThread, fgThread, FALSE);
    }
}

static void Bq03_ReassertTopmost(void)
{
    if (!g_bq03_hwnd || g_bq03_exiting) return;
    // SWP_NOREDRAW: 只是把自己提到置顶带最上层, 不让系统因 z 序变化把整窗重绘一遍,
    //   否则每 200ms 一次整窗重绘会让弹窗"一闪一闪"(内容不变, 只是白重绘)
    SetWindowPos(g_bq03_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
    if (GetForegroundWindow() != g_bq03_hwnd)
    {
        Bq03_ForceForeground(g_bq03_hwnd);
    }
}

// 前台切换监听: 前台不是本窗口时立即重新激活并置顶
static void CALLBACK Bq03_WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
                                       LONG idObject, LONG idChild,
                                       DWORD, DWORD)
{
    if (event != EVENT_SYSTEM_FOREGROUND) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    if (g_bq03_exiting || !g_bq03_hwnd) return;
    if (hwnd == g_bq03_hwnd) return;
    Bq03_ForceForeground(g_bq03_hwnd);
}

// ============================================================================
// 严格模式: 低级键盘钩子(吞掉系统键/切换窗口/关闭窗口/呼出开始菜单)
//   组合键本身放行, 避免开启严格模式后无法退出
// ============================================================================
static BOOL Bq03_ModifierDown(UINT vk)
{
    return (GetAsyncKeyState((int)vk) & 0x8000) != 0;
}

static LRESULT CALLBACK Bq03_LowLevelKeyProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code != HC_ACTION)
        return CallNextHookEx(g_bq03_keyHook, code, wParam, lParam);

    const KBDLLHOOKSTRUCT* ks = (const KBDLLHOOKSTRUCT*)lParam;
    if (!ks)
        return CallNextHookEx(g_bq03_keyHook, code, wParam, lParam);

    UINT vk = (UINT)ks->vkCode;

    // 退出组合键放行(主键与备用键)
    if ((g_bq03_hotkeyVk1 && vk == g_bq03_hotkeyVk1) ||
        (g_bq03_hotkeyVk2 && vk == g_bq03_hotkeyVk2))
    {
        return CallNextHookEx(g_bq03_keyHook, code, wParam, lParam);
    }

    BOOL swallow = FALSE;
    if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS)
    {
        swallow = TRUE;                                   // Windows 键 / 开始菜单 / 上下文菜单键
    }
    else if (vk == VK_TAB && Bq03_ModifierDown(VK_MENU))
    {
        swallow = TRUE;                                   // Alt+Tab 切换窗口
    }
    else if (vk == VK_ESCAPE && (Bq03_ModifierDown(VK_CONTROL) || Bq03_ModifierDown(VK_LWIN) || Bq03_ModifierDown(VK_RWIN)))
    {
        swallow = TRUE;                                   // Ctrl+Esc 等呼出开始菜单
    }
    else if (vk == VK_F4 && Bq03_ModifierDown(VK_MENU))
    {
        swallow = TRUE;                                   // Alt+F4 关闭窗口
    }

    if (swallow)
        return 1;
    return CallNextHookEx(g_bq03_keyHook, code, wParam, lParam);
}

// ============================================================================
// 退出事件监听线程: 等待命名退出事件, 命中后用约定的退出消息通知主线程
//   (主线程保持经典 GetMessage 循环, 低级键盘钩子才不会因等待而延迟)
// ============================================================================
static DWORD WINAPI Bq03_ExitWatcher(LPVOID)
{
    HANDLE waits[2];
    waits[0] = g_bq03_exitEvent;
    waits[1] = g_bq03_quitEvent;
    if (!waits[0] || !waits[1]) return 0;

    for (;;)
    {
        DWORD r = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (r == WAIT_OBJECT_0 + 1) break;              // 主线程要求退出
        if (r != WAIT_OBJECT_0) break;

        if (!g_bq03_cfg.allowRemoteStop)
        {
            ResetEvent(g_bq03_exitEvent);               // 配置禁止远程停止: 忽略请求
            continue;
        }
        if (g_bq03_hwnd)
        {
            PostMessageW(g_bq03_hwnd, BQ03_MSG_EXIT, 0, 0);
        }
        break;
    }
    return 0;
}

// ============================================================================
// 统一退出清理入口: 置退出标志 -> 注销组合键 -> 卸载钩子 -> 停定时器 ->
//                   销毁窗口 -> 消息循环结束 -> 进程返回退出码
// ============================================================================
static void Bq03_RequestExit(int reason)
{
    if (g_bq03_exiting) return;
    g_bq03_exiting = TRUE;
    g_bq03_exitReason = reason;

    if (g_bq03_hotkey1Registered)
    {
        UnregisterHotKey(NULL, HOTKEY_ID_PRIMARY);
        g_bq03_hotkey1Registered = FALSE;
    }
    if (g_bq03_hotkey2Registered)
    {
        UnregisterHotKey(NULL, HOTKEY_ID_SPARE);
        g_bq03_hotkey2Registered = FALSE;
    }
    if (g_bq03_keyHook)
    {
        UnhookWindowsHookEx(g_bq03_keyHook);
        g_bq03_keyHook = NULL;
    }
    if (g_bq03_winEvent)
    {
        UnhookWinEvent(g_bq03_winEvent);
        g_bq03_winEvent = NULL;
    }
    if (g_bq03_cfg.hideCursor)
    {
        // 平衡本线程之前的隐藏调用, 保证退出后鼠标指针恢复可见
        while (ShowCursor(TRUE) < 0) { /* 恢复到显示状态 */ }
    }
    if (g_bq03_hwnd)
    {
        KillTimer(g_bq03_hwnd, IDT_REASSERT);
        KillTimer(g_bq03_hwnd, IDT_WATCHDOG);
        KillTimer(g_bq03_hwnd, IDT_POPUP);
        g_popup_visible = FALSE;
        if (g_popup_pipeQuit) SetEvent(g_popup_pipeQuit);   // 唤醒管道线程(由 CancelSynchronousIo 打断阻塞)
        DestroyWindow(g_bq03_hwnd);                    // WM_DESTROY 中 PostQuitMessage
        g_bq03_hwnd = NULL;
    }
}

// ============================================================================
// 内嵌会话弹窗: k04.gif / k05.gif / 文字
//   03 运行时由 03 自己读 BaiqinSessionPopupConfig.ini 并画在全屏画面上,
//   从而不依赖 BaiqinSessionPopup.exe(其窗口会被全屏置顶盖住)。
// ============================================================================
struct Bq03PopupCfg
{
    WCHAR fontName[64];
    int   fontSize;
    BOOL  fontBold;
    COLORREF textColor;
    RECT  textRect;              // 相对弹窗左上角
    int   scrollThreshold;
    int   scrollSpeed;
    int   scrollLeft;            // 相对弹窗左上角
    int   scrollRight;
    RECT  k04;                   // 相对弹窗左上角
    RECT  k05;
};

static Bq03PopupCfg     g_popup_cfg;
static RECT             g_popup_rect;                          // 客户区坐标
static WCHAR            g_popup_text[BQ03_POPUP_MAX_CHARS + 1] = { 0 };
static Gdiplus::Bitmap* g_popup_k04       = NULL;
static Gdiplus::Bitmap* g_popup_k05       = NULL;
static UINT             g_popup_k04Count  = 0;
static UINT             g_popup_k05Count  = 0;
static UINT             g_popup_k04Frame  = 0;
static UINT             g_popup_k05Frame  = 0;
static Gdiplus::REAL    g_popup_textW     = 0;
static Gdiplus::REAL    g_popup_scrollX   = 0;
static BOOL             g_popup_needScroll = FALSE;
static int              g_popup_tick       = 0;    // 存活计数(100ms/帧)
static int              g_popup_scrollPass  = 0;    // 跑马灯已完成趟数
static BOOL             g_popup_fading      = FALSE;
static int              g_popup_fade        = 255;
static BOOL             g_popup_dbgLogged  = FALSE;  // 本次弹窗是否已写诊断日志(每轮一次性)
static HDC              g_popup_offDC       = NULL;  // 淡出用离屏位图
static HBITMAP          g_popup_offBmp      = NULL;
static HGDIOBJ          g_popup_offOld      = NULL;
static ULONG_PTR        g_bq03_gdiToken   = 0;
static HANDLE           g_popup_pipeThr   = NULL;

// 读取弹窗版式: 每次弹出时现读, 缺失/非法一律回退内置默认值, 不回写文件
static void Bq03_PopupLoadConfig(void)
{
    WCHAR ini[MAX_PATH] = { 0 };
    _snwprintf_s(ini, MAX_PATH, _TRUNCATE, L"%s%s", g_bq03_exeDir, BQ03_POPUP_INI);
    BOOL exists = (GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES);

    ZeroMemory(&g_popup_cfg, sizeof(g_popup_cfg));

    WCHAR buf[128] = { 0 };
    GetPrivateProfileStringW(L"TextStyle", L"FontName", L"KaiTi", buf, 128, ini);
    wcsncpy_s(g_popup_cfg.fontName, 64, buf, _TRUNCATE);

    g_popup_cfg.fontSize = GetPrivateProfileIntW(L"TextStyle", L"FontSize", 22, ini);
    if (g_popup_cfg.fontSize < 6 || g_popup_cfg.fontSize > 200) g_popup_cfg.fontSize = 22;

    GetPrivateProfileStringW(L"TextStyle", L"FontWeight", L"normal", buf, 128, ini);
    g_popup_cfg.fontBold = (_wcsicmp(buf, L"bold") == 0);

    int r = GetPrivateProfileIntW(L"TextStyle", L"TextColorR", 0, ini);
    int g = GetPrivateProfileIntW(L"TextStyle", L"TextColorG", 0, ini);
    int b = GetPrivateProfileIntW(L"TextStyle", L"TextColorB", 0, ini);
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (b < 0) b = 0; if (b > 255) b = 255;
    g_popup_cfg.textColor = RGB((BYTE)r, (BYTE)g, (BYTE)b);

    g_popup_cfg.textRect.left   = GetPrivateProfileIntW(L"TextLayout", L"RectLeft",   195, ini);
    g_popup_cfg.textRect.top    = GetPrivateProfileIntW(L"TextLayout", L"RectTop",     50, ini);
    g_popup_cfg.textRect.right  = GetPrivateProfileIntW(L"TextLayout", L"RectRight",  460, ini);
    g_popup_cfg.textRect.bottom = GetPrivateProfileIntW(L"TextLayout", L"RectBottom", 155, ini);
    if (g_popup_cfg.textRect.right <= g_popup_cfg.textRect.left)
    {
        g_popup_cfg.textRect.left = 195;
        g_popup_cfg.textRect.right = 460;
    }
    if (g_popup_cfg.textRect.bottom <= g_popup_cfg.textRect.top)
    {
        g_popup_cfg.textRect.top = 50;
        g_popup_cfg.textRect.bottom = 155;
    }

    g_popup_cfg.scrollThreshold = GetPrivateProfileIntW(L"TextScroll", L"ScrollThreshold", 10, ini);
    g_popup_cfg.scrollSpeed     = GetPrivateProfileIntW(L"TextScroll", L"ScrollSpeed",      2, ini);
    g_popup_cfg.scrollLeft      = GetPrivateProfileIntW(L"TextScroll", L"ScrollLeft",     210, ini);
    g_popup_cfg.scrollRight     = GetPrivateProfileIntW(L"TextScroll", L"ScrollRight",    445, ini);
    if (g_popup_cfg.scrollSpeed <= 0) g_popup_cfg.scrollSpeed = 2;
    if (g_popup_cfg.scrollRight <= g_popup_cfg.scrollLeft)
    {
        g_popup_cfg.scrollLeft = 210;
        g_popup_cfg.scrollRight = 445;
    }

    g_popup_cfg.k04.left   = GetPrivateProfileIntW(L"ImageLayout", L"K04X",   0, ini);
    g_popup_cfg.k04.top    = GetPrivateProfileIntW(L"ImageLayout", L"K04Y",  10, ini);
    g_popup_cfg.k04.right  = g_popup_cfg.k04.left + GetPrivateProfileIntW(L"ImageLayout", L"K04W", 180, ini);
    g_popup_cfg.k04.bottom = g_popup_cfg.k04.top  + GetPrivateProfileIntW(L"ImageLayout", L"K04H", 180, ini);

    g_popup_cfg.k05.left   = GetPrivateProfileIntW(L"ImageLayout", L"K05X", 180, ini);
    g_popup_cfg.k05.top    = GetPrivateProfileIntW(L"ImageLayout", L"K05Y",  30, ini);
    g_popup_cfg.k05.right  = g_popup_cfg.k05.left + GetPrivateProfileIntW(L"ImageLayout", L"K05W", 290, ini);
    g_popup_cfg.k05.bottom = g_popup_cfg.k05.top  + GetPrivateProfileIntW(L"ImageLayout", L"K05H", 140, ini);

    Bq03_Log("弹窗配置: ini存在=%d 字号=%d 阈值=%d 滚动左=%d 滚动右=%d 文字左=%d 文字右=%d 文字矩形宽=%d",
             (int)exists, g_popup_cfg.fontSize, g_popup_cfg.scrollThreshold,
             g_popup_cfg.scrollLeft, g_popup_cfg.scrollRight,
             g_popup_cfg.textRect.left, g_popup_cfg.textRect.right,
             g_popup_cfg.textRect.right - g_popup_cfg.textRect.left);

    if (!exists)
        Bq03_Log("会话弹窗配置不存在, 使用内置默认版式");
}

// 字体兜底: 配置字体 -> 系统默认 GUI 字体 -> Microsoft YaHei UI
static void Bq03_PopupResolveFont(WCHAR* out, int cchOut)
{
    if (!out || cchOut <= 0) return;
    out[0] = L'\0';

    if (g_popup_cfg.fontName[0])
    {
        Gdiplus::FontFamily ff(g_popup_cfg.fontName);
        if (ff.GetLastStatus() == Gdiplus::Ok)
        {
            wcsncpy_s(out, (size_t)cchOut, g_popup_cfg.fontName, _TRUNCATE);
            return;
        }
    }
    HFONT hSys = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    LOGFONTW lf;
    ZeroMemory(&lf, sizeof(lf));
    if (hSys && GetObjectW(hSys, sizeof(lf), &lf) && lf.lfFaceName[0])
    {
        wcsncpy_s(out, (size_t)cchOut, lf.lfFaceName, _TRUNCATE);
        return;
    }
    wcsncpy_s(out, (size_t)cchOut, L"Microsoft YaHei UI", _TRUNCATE);
}

static void Bq03_PopupReleaseGifs(void)
{
    if (g_popup_k04) { delete g_popup_k04; g_popup_k04 = NULL; }
    if (g_popup_k05) { delete g_popup_k05; g_popup_k05 = NULL; }
    g_popup_k04Count = 0;
    g_popup_k05Count = 0;
    g_popup_k04Frame = 0;
    g_popup_k05Frame = 0;
}

// 图片缺失时尝试让同目录的 BaiqinDynamicImageLibrary.exe 释放资源(与弹窗程序一致)
static void Bq03_PopupEnsureResources(void)
{
    WCHAR p4[MAX_PATH] = { 0 }, p5[MAX_PATH] = { 0 };
    _snwprintf_s(p4, MAX_PATH, _TRUNCATE, L"%sk04.gif", g_bq03_exeDir);
    _snwprintf_s(p5, MAX_PATH, _TRUNCATE, L"%sk05.gif", g_bq03_exeDir);
    if (GetFileAttributesW(p4) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(p5) != INVALID_FILE_ATTRIBUTES)
        return;

    WCHAR lib[MAX_PATH] = { 0 };
    _snwprintf_s(lib, MAX_PATH, _TRUNCATE, L"%sBaiqinDynamicImageLibrary.exe", g_bq03_exeDir);
    if (GetFileAttributesW(lib) == INVALID_FILE_ATTRIBUTES) return;

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (CreateProcessW(lib, NULL, NULL, NULL, FALSE, 0, NULL, g_bq03_exeDir, &si, &pi))
    {
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

static void Bq03_PopupLoadGifOne(const WCHAR* path, Gdiplus::Bitmap** outBmp, UINT* outCount)
{
    *outBmp = NULL;
    *outCount = 0;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;

    Gdiplus::Bitmap* bmp = Gdiplus::Bitmap::FromFile(path, FALSE);
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok)
    {
        if (bmp) delete bmp;
        return;
    }
    UINT dimCount = bmp->GetFrameDimensionsCount();
    if (dimCount == 0)
    {
        *outBmp = bmp;
        *outCount = 1;
        return;
    }
    GUID dim;
    bmp->GetFrameDimensionsList(&dim, dimCount);
    UINT count = bmp->GetFrameCount(&dim);
    *outBmp = bmp;
    *outCount = (count == 0) ? 1 : count;
}

static BOOL Bq03_PopupEnsureGifs(void)
{
    if (g_popup_k04 && g_popup_k05) return TRUE;
    if (!g_bq03_gdiToken) return FALSE;

    Bq03_PopupEnsureResources();
    Bq03_PopupReleaseGifs();

    WCHAR p4[MAX_PATH] = { 0 }, p5[MAX_PATH] = { 0 };
    _snwprintf_s(p4, MAX_PATH, _TRUNCATE, L"%sk04.gif", g_bq03_exeDir);
    _snwprintf_s(p5, MAX_PATH, _TRUNCATE, L"%sk05.gif", g_bq03_exeDir);
    Bq03_PopupLoadGifOne(p4, &g_popup_k04, &g_popup_k04Count);
    Bq03_PopupLoadGifOne(p5, &g_popup_k05, &g_popup_k05Count);

    if (!g_popup_k04 || !g_popup_k05)
        Bq03_Log("会话弹窗图片缺失或无法解析: k04=%d 帧 k05=%d 帧, 仅显示文字",
                 (int)g_popup_k04Count, (int)g_popup_k05Count);
    return (g_popup_k04 && g_popup_k05);
}

static BOOL Bq03_PopupEnsureOffscreen(HDC refDc)
{
    if (g_popup_offDC && g_popup_offBmp) return TRUE;
    if (g_popup_offDC) { DeleteDC(g_popup_offDC); g_popup_offDC = NULL; }
    if (g_popup_offBmp) { DeleteObject(g_popup_offBmp); g_popup_offBmp = NULL; }
    g_popup_offDC = CreateCompatibleDC(refDc);
    if (!g_popup_offDC) return FALSE;
    g_popup_offBmp = CreateCompatibleBitmap(refDc, BQ03_POPUP_W, BQ03_POPUP_H);
    if (!g_popup_offBmp) { DeleteDC(g_popup_offDC); g_popup_offDC = NULL; return FALSE; }
    g_popup_offOld = SelectObject(g_popup_offDC, g_popup_offBmp);
    return TRUE;
}

static void Bq03_PopupFreeOffscreen(void)
{
    if (g_popup_offOld && g_popup_offDC) SelectObject(g_popup_offDC, g_popup_offOld);
    if (g_popup_offBmp) { DeleteObject(g_popup_offBmp); g_popup_offBmp = NULL; }
    if (g_popup_offDC) { DeleteDC(g_popup_offDC); g_popup_offDC = NULL; }
    g_popup_offOld = NULL;
}

// 弹窗内容绘制到给定 Graphics; ox/oy 为弹窗在目标上的原点, 离屏合成时传 0,0
static void Bq03_PopupDrawContent(Gdiplus::Graphics& g, INT ox, INT oy)
{
    GUID dim;
    if (g_popup_k04 && g_popup_k04Count > 1)
    {
        g_popup_k04->GetFrameDimensionsList(&dim, 1);
        g_popup_k04->SelectActiveFrame(&dim, g_popup_k04Frame % g_popup_k04Count);
    }
    if (g_popup_k04)
    {
        g.DrawImage(g_popup_k04,
                    (INT)(ox + g_popup_cfg.k04.left), (INT)(oy + g_popup_cfg.k04.top),
                    (INT)(g_popup_cfg.k04.right - g_popup_cfg.k04.left),
                    (INT)(g_popup_cfg.k04.bottom - g_popup_cfg.k04.top));
    }
    if (g_popup_k05 && g_popup_k05Count > 1)
    {
        g_popup_k05->GetFrameDimensionsList(&dim, 1);
        g_popup_k05->SelectActiveFrame(&dim, g_popup_k05Frame % g_popup_k05Count);
    }
    if (g_popup_k05)
    {
        g.DrawImage(g_popup_k05,
                    (INT)(ox + g_popup_cfg.k05.left), (INT)(oy + g_popup_cfg.k05.top),
                    (INT)(g_popup_cfg.k05.right - g_popup_cfg.k05.left),
                    (INT)(g_popup_cfg.k05.bottom - g_popup_cfg.k05.top));
    }

    if (g_popup_text[0])
    {
        WCHAR face[64] = { 0 };
        Bq03_PopupResolveFont(face, 64);
        Gdiplus::FontFamily family(face);
        Gdiplus::Font font(&family, (Gdiplus::REAL)g_popup_cfg.fontSize,
                           g_popup_cfg.fontBold ? Gdiplus::FontStyleBold
                                                : Gdiplus::FontStyleRegular,
                           Gdiplus::UnitPixel);
        Gdiplus::SolidBrush brush(Gdiplus::Color(255,
            GetRValue(g_popup_cfg.textColor),
            GetGValue(g_popup_cfg.textColor),
            GetBValue(g_popup_cfg.textColor)));

        Gdiplus::RectF layoutRect(
            (Gdiplus::REAL)(ox + g_popup_cfg.textRect.left),
            (Gdiplus::REAL)(oy + g_popup_cfg.textRect.top),
            (Gdiplus::REAL)(g_popup_cfg.textRect.right - g_popup_cfg.textRect.left),
            (Gdiplus::REAL)(g_popup_cfg.textRect.bottom - g_popup_cfg.textRect.top));

        Gdiplus::RectF textBound;
        g.MeasureString(g_popup_text, -1, &font, Gdiplus::PointF(0, 0), &textBound);
        g_popup_textW = textBound.Width;

        Gdiplus::REAL scrollAreaW =
            (Gdiplus::REAL)(g_popup_cfg.scrollRight - g_popup_cfg.scrollLeft);
        g_popup_needScroll = ((int)wcslen(g_popup_text) > g_popup_cfg.scrollThreshold)
                          && (g_popup_textW > scrollAreaW);

        if (!g_popup_dbgLogged)
        {
            g_popup_dbgLogged = TRUE;
            Bq03_Log("弹窗测量: 字数=%d 阈值=%d 文字宽=%.1f 滚动区宽=%.1f 文字矩形宽=%d 需跑马灯=%d",
                     (int)wcslen(g_popup_text), g_popup_cfg.scrollThreshold,
                     g_popup_textW, scrollAreaW,
                     g_popup_cfg.textRect.right - g_popup_cfg.textRect.left,
                     (int)g_popup_needScroll);
        }

        if (g_popup_needScroll)
        {
            Gdiplus::RectF clip((Gdiplus::REAL)(ox + g_popup_cfg.scrollLeft),
                                layoutRect.Y, scrollAreaW, layoutRect.Height);
            g.SetClip(clip);
            Gdiplus::StringFormat sf;
            sf.SetAlignment(Gdiplus::StringAlignmentNear);
            sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::RectF textRect((Gdiplus::REAL)ox + g_popup_scrollX, layoutRect.Y,
                                    g_popup_textW, layoutRect.Height);
            g.DrawString(g_popup_text, -1, &font, textRect, &sf, &brush);
            g.ResetClip();
        }
        else
        {
            Gdiplus::StringFormat sf;
            sf.SetAlignment(Gdiplus::StringAlignmentCenter);
            sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            g.DrawString(g_popup_text, -1, &font, layoutRect, &sf, &brush);
        }
    }
}

// 把弹窗内容直接合成到目标 DC(坐标取客户区绝对位置)
//   调用方负责先把底(背景色)铺好; 这里只叠加图片/文字, 不做任何清屏或中间贴图,
//   保证整帧只有一次最终输出, 不会出现"先擦掉再画回来"的闪烁。
//   淡出帧: 先画到离屏位图, 再按当前透明度 AlphaBlend 整体合成, 背景仍由调用方铺好。
static void Bq03_PopupCompose(HDC target)
{
    if (!g_popup_visible || !target) return;
    INT ox = g_popup_rect.left;
    INT oy = g_popup_rect.top;

    Gdiplus::Graphics g(target);
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);

    if (g_popup_fade >= 255)
    {
        Bq03_PopupDrawContent(g, ox, oy);
        return;
    }

    if (!Bq03_PopupEnsureOffscreen(target))
    {
        Bq03_PopupDrawContent(g, ox, oy);
        return;
    }
    Gdiplus::Graphics og(g_popup_offDC);
    og.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    og.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    og.Clear(Gdiplus::Color(0, 0, 0, 0));
    Bq03_PopupDrawContent(og, 0, 0);

    BLENDFUNCTION bf = { AC_SRC_OVER, 0, (BYTE)g_popup_fade, AC_SRC_ALPHA };
    AlphaBlend(target, ox, oy, BQ03_POPUP_W, BQ03_POPUP_H,
               g_popup_offDC, 0, 0, BQ03_POPUP_W, BQ03_POPUP_H, bf);
}

// ---- 全屏窗口后台缓冲: 整帧先在内存里拼好, 再一次性 BitBlt 到窗口 ----
static HDC     g_bq03_backDC  = NULL;
static HBITMAP g_bq03_backBmp = NULL;
static HGDIOBJ g_bq03_backOld = NULL;
static int     g_bq03_backW   = 0;
static int     g_bq03_backH   = 0;

static void Bq03_FreeBackBuffer(void)
{
    if (g_bq03_backDC)
    {
        if (g_bq03_backOld) SelectObject(g_bq03_backDC, g_bq03_backOld);
        if (g_bq03_backBmp) DeleteObject(g_bq03_backBmp);
        DeleteDC(g_bq03_backDC);
    }
    g_bq03_backDC = NULL;
    g_bq03_backBmp = NULL;
    g_bq03_backOld = NULL;
    g_bq03_backW = 0;
    g_bq03_backH = 0;
}

static BOOL Bq03_EnsureBackBuffer(HDC dc, int w, int h)
{
    if (w <= 0 || h <= 0) return FALSE;
    if (g_bq03_backDC && g_bq03_backW == w && g_bq03_backH == h) return TRUE;

    Bq03_FreeBackBuffer();
    g_bq03_backDC = CreateCompatibleDC(dc);
    if (!g_bq03_backDC) return FALSE;
    g_bq03_backBmp = CreateCompatibleBitmap(dc, w, h);
    if (!g_bq03_backBmp)
    {
        DeleteDC(g_bq03_backDC);
        g_bq03_backDC = NULL;
        return FALSE;
    }
    g_bq03_backOld = SelectObject(g_bq03_backDC, g_bq03_backBmp);
    g_bq03_backW = w;
    g_bq03_backH = h;
    return TRUE;
}

static void Bq03_PopupShow(const WCHAR* text)
{
    if (!g_bq03_hwnd) return;
    if (!text) text = L"";

    wcsncpy_s(g_popup_text, BQ03_POPUP_MAX_CHARS + 1, text, _TRUNCATE);

    Bq03_PopupLoadConfig();
    Bq03_PopupEnsureGifs();

    g_popup_k04Frame = 0;
    g_popup_k05Frame = 0;
    g_popup_needScroll = FALSE;
    g_popup_scrollX = (Gdiplus::REAL)g_popup_cfg.scrollRight;
    g_popup_textW = 0;
    g_popup_tick = 0;
    g_popup_scrollPass = 0;
    g_popup_fading = FALSE;
    g_popup_fade = 255;
    g_popup_dbgLogged = FALSE;

    // 位置: 主屏居中(远端截图取主屏 BitBlt), 再换算成客户区坐标
    int sx = GetSystemMetrics(SM_CXSCREEN);
    int sy = GetSystemMetrics(SM_CYSCREEN);
    POINT pt;
    pt.x = (sx - BQ03_POPUP_W) / 2;
    pt.y = (sy - BQ03_POPUP_H) / 2;
    if (pt.x < 0) pt.x = 0;
    if (pt.y < 0) pt.y = 0;
    ScreenToClient(g_bq03_hwnd, &pt);

    g_popup_rect.left   = pt.x;
    g_popup_rect.top    = pt.y;
    g_popup_rect.right  = pt.x + BQ03_POPUP_W;
    g_popup_rect.bottom = pt.y + BQ03_POPUP_H;

    g_popup_visible = TRUE;
    InvalidateRect(g_bq03_hwnd, &g_popup_rect, FALSE);
    SetTimer(g_bq03_hwnd, IDT_POPUP, BQ03_POPUP_ANIM_MS, NULL);

    Bq03_Log("会话弹窗: 文字=%d 字 位置=%ld,%ld 尺寸=%dx%d 图片=%d/%d",
             (int)wcslen(g_popup_text), (long)g_popup_rect.left, (long)g_popup_rect.top,
             BQ03_POPUP_W, BQ03_POPUP_H,
             (int)g_popup_k04Count, (int)g_popup_k05Count);
}

static void Bq03_PopupHide(void)
{
    if (!g_popup_visible) return;
    g_popup_visible = FALSE;
    if (g_bq03_hwnd)
    {
        KillTimer(g_bq03_hwnd, IDT_POPUP);
        InvalidateRect(g_bq03_hwnd, &g_popup_rect, FALSE);
    }
}

// 管道线程: 监听 \\.\pipe\Baiqin03Popup, 每条消息为一段 UTF-8 文本
static DWORD WINAPI Bq03_PopupPipeThread(LPVOID)
{
    while (WaitForSingleObject(g_popup_pipeQuit, 0) != WAIT_OBJECT_0)
    {
        HANDLE pipe = CreateNamedPipeW(BQ03_POPUP_PIPE,
                                       PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                       1, 8192, 8192, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE)
        {
            Sleep(200);
            continue;
        }

        BOOL connected = ConnectNamedPipe(pipe, NULL) ? TRUE
                        : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (connected)
        {
            char buf[4096];
            DWORD rd = 0;
            ZeroMemory(buf, sizeof(buf));
            if (ReadFile(pipe, buf, sizeof(buf) - 1, &rd, NULL) && rd > 0)
            {
                buf[rd] = '\0';
                UINT cp = CP_UTF8;
                int wlen = MultiByteToWideChar(cp, 0, buf, (int)rd, NULL, 0);
                if (wlen <= 0)
                {
                    cp = CP_ACP;
                    wlen = MultiByteToWideChar(cp, 0, buf, (int)rd, NULL, 0);
                }
                if (wlen > 0)
                {
                    WCHAR* full = (WCHAR*)malloc(((size_t)wlen + 1) * sizeof(WCHAR));
                    if (full)
                    {
                        int got = MultiByteToWideChar(cp, 0, buf, (int)rd, full, wlen);
                        if (got > 0)
                        {
                            full[got] = L'\0';
                            size_t keep = ((size_t)got > BQ03_POPUP_MAX_CHARS)
                                        ? (size_t)BQ03_POPUP_MAX_CHARS : (size_t)got;
                            WCHAR* pw = (WCHAR*)malloc((keep + 1) * sizeof(WCHAR));
                            if (pw)
                            {
                                memcpy(pw, full, keep * sizeof(WCHAR));
                                pw[keep] = L'\0';
                                if (g_bq03_hwnd)
                                    PostMessageW(g_bq03_hwnd, BQ03_MSG_POPUP, 0, (LPARAM)pw);
                                else
                                    free(pw);
                            }
                        }
                        free(full);
                    }
                }
            }
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }
    return 0;
}

// ============================================================================
// 窗口过程
// ============================================================================
static LRESULT CALLBACK Bq03_WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        // 背景不在这里刷: 整帧都在 WM_PAINT 的后台缓冲里拼好后一次性贴出。
        // 若在这里先刷一遍背景, 每次整窗重绘都会"先擦掉弹窗、再画回来" -> 一闪一闪。
        return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rcClient;
        GetClientRect(hwnd, &rcClient);
        int W = rcClient.right - rcClient.left;
        int H = rcClient.bottom - rcClient.top;

        RECT rcUpd = ps.rcPaint;
        if (rcUpd.right <= rcUpd.left || rcUpd.bottom <= rcUpd.top) rcUpd = rcClient;

        if (W > 0 && H > 0 && Bq03_EnsureBackBuffer(dc, W, H))
        {
            // 1) 后台缓冲里铺背景(只铺本次要更新的区域)
            FillRect(g_bq03_backDC, &rcUpd, g_bq03_brush);
            // 2) 弹窗合成到同一张缓冲里(不再是先画窗口再叠一层)
            Bq03_PopupCompose(g_bq03_backDC);
            // 3) 一次性贴到窗口, 整个更新区只有这一次输出
            BitBlt(dc, rcUpd.left, rcUpd.top,
                   rcUpd.right - rcUpd.left, rcUpd.bottom - rcUpd.top,
                   g_bq03_backDC, rcUpd.left, rcUpd.top, SRCCOPY);
        }
        else
        {
            // 兜底: 后台缓冲创建失败时直接画(内容一致, 只是没有整帧原子性)
            FillRect(dc, &rcUpd, g_bq03_brush);
            Bq03_PopupCompose(dc);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SETCURSOR:
        if (g_bq03_cfg.hideCursor)
        {
            SetCursor(NULL);
            return TRUE;
        }
        break;

    case WM_SYSCOMMAND:
        switch (wParam & 0xFFF0)
        {
        case SC_CLOSE:
        case SC_MINIMIZE:
        case SC_MAXIMIZE:
        case SC_RESTORE:
        case SC_MOVE:
        case SC_SIZE:
            return 0;                                  // 全部直接丢弃
        default:
            break;
        }
        break;

    case WM_CLOSE:
        if (g_bq03_exiting)
        {
            DestroyWindow(hwnd);
        }
        return 0;                                      // 仅退出标志置位时放行

    case WM_DESTROY:
        g_bq03_hwnd = NULL;
        g_bq03_running = FALSE;
        PostQuitMessage(0);
        return 0;

    case WM_TIMER:
        if (wParam == IDT_REASSERT)
        {
            Bq03_ReassertTopmost();
            return 0;
        }
        if (wParam == IDT_WATCHDOG)
        {
            Bq03_RequestExit(BQ03_EXIT_WATCHDOG);
            return 0;
        }
        if (wParam == IDT_POPUP)
        {
            if (g_popup_visible)
            {
                if (g_popup_k04Count > 1) g_popup_k04Frame = (g_popup_k04Frame + 1) % g_popup_k04Count;
                if (g_popup_k05Count > 1) g_popup_k05Frame = (g_popup_k05Frame + 1) % g_popup_k05Count;
                if (g_popup_needScroll)
                {
                    g_popup_scrollX -= (Gdiplus::REAL)g_popup_cfg.scrollSpeed;
                    if (g_popup_scrollX + g_popup_textW < (Gdiplus::REAL)g_popup_cfg.scrollLeft)
                    {
                        g_popup_scrollX = (Gdiplus::REAL)g_popup_cfg.scrollRight;
                        g_popup_scrollPass++;   // 完整跑完一趟
                    }
                }

                // 生命周期: 静态满 5 秒 / 跑马灯满 2 趟 -> 进入淡出
                if (!g_popup_fading)
                {
                    BOOL startFade = FALSE;
                    if (g_popup_needScroll)
                    {
                        if (g_popup_scrollPass >= BQ03_POPUP_SCROLL_PASSES) startFade = TRUE;
                    }
                    else
                    {
                        g_popup_tick++;
                        if (g_popup_tick >= BQ03_POPUP_STATIC_MS / BQ03_POPUP_ANIM_MS) startFade = TRUE;
                    }
                    if (startFade) g_popup_fading = TRUE;
                }

                if (g_popup_fading)
                {
                    g_popup_fade -= BQ03_POPUP_FADE_STEP;
                    if (g_popup_fade <= 0)
                    {
                        g_popup_fade = 0;
                        Bq03_PopupHide();
                    }
                }
                if (g_popup_visible) InvalidateRect(hwnd, &g_popup_rect, FALSE);
            }
            else
            {
                KillTimer(hwnd, IDT_POPUP);
            }
            return 0;
        }
        break;

    case BQ03_MSG_POPUP:
    {
        WCHAR* pw = (WCHAR*)lParam;
        if (pw)
        {
            Bq03_PopupShow(pw);
            free(pw);
        }
        return 0;
    }

    case BQ03_MSG_EXIT:
        if (g_bq03_cfg.allowRemoteStop)
        {
            Bq03_RequestExit(BQ03_EXIT_REMOTE);
        }
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ============================================================================
// 入口: 宽字符
// ============================================================================
int WINAPI wWinMain(_In_ HINSTANCE hInstance,
                    _In_opt_ HINSTANCE hPrevInstance,
                    _In_ LPWSTR lpCmdLine,
                    _In_ int nShowCmd)
{
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    UNREFERENCED_PARAMETER(nShowCmd);

    Bq03_EnableDpiAware();
    if (!Bq03_InitExeDir()) return EXIT_FAILURE;

    // ---- 0. GDI+ 初始化(会话弹窗绘制 k04/k05 与文字需要) ----
    {
        Gdiplus::GdiplusStartupInput gsi;
        if (Gdiplus::GdiplusStartup(&g_bq03_gdiToken, &gsi, NULL) != Gdiplus::Ok)
        {
            g_bq03_gdiToken = 0;
            Bq03_Log("GDI+ 初始化失败, 会话弹窗将只能显示背景");
        }
    }

    // ---- 1. 单实例: 只依内核命名互斥体, 不使用任何磁盘文件或标记 ----
    g_bq03_mutex = CreateMutexW(NULL, TRUE, BQ03_MUTEX_GLOBAL);
    if (!g_bq03_mutex)
        g_bq03_mutex = CreateMutexW(NULL, TRUE, BQ03_MUTEX_LOCAL);
    if (!g_bq03_mutex)
    {
        Bq03_Log("单实例互斥体创建失败(错误码 %lu)", (unsigned long)GetLastError());
        return EXIT_MUTEX_FAIL;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        // 二次启动: 不建窗口、不注册组合键、不起定时器, 静默退出并使用独立退出码
        CloseHandle(g_bq03_mutex);
        g_bq03_mutex = NULL;
        return EXIT_ALREADY_RUNNING;
    }

    // ---- 2. 配置读取(缺失键按默认值补写) ----
    Bq03_LoadConfig();

    // ---- 3. 组合键解析 ----
    //   ExitHotkey 留空(键存在但值为空) = 明确不使用退出快捷键: 不注册任何组合键,
    //     此时仅可通过远程停止(AllowRemoteStop=1)或看门狗(WatchdogMinutes>0)退出;
    //   键缺失(未配置)仍按默认 Ctrl+Alt+Shift+F12 补写;
    //   值非法则回退默认并写日志。
    BOOL hasMainHotkey = FALSE;
    UINT mods1 = 0, vk1 = 0;
    if (g_bq03_cfg.exitHotkey[0] == L'\0')
    {
        Bq03_Log("ExitHotkey 为空: 不注册退出快捷键(仅可远程停止/看门狗退出)");
    }
    else if (!Bq03_ParseHotkey(g_bq03_cfg.exitHotkey, &mods1, &vk1))
    {
        Bq03_Log("退出组合键配置非法: \"%ls\", 回退默认 Ctrl+Alt+Shift+F12", g_bq03_cfg.exitHotkey);
        wcscpy_s(g_bq03_cfg.exitHotkey, 64, L"Ctrl+Alt+Shift+F12");
        Bq03_ParseHotkey(g_bq03_cfg.exitHotkey, &mods1, &vk1);
        hasMainHotkey = TRUE;
    }
    else
    {
        hasMainHotkey = TRUE;
    }
    UINT mods2 = 0, vk2 = 0;
    BOOL hasSpareHotkey = Bq03_ParseHotkey(g_bq03_cfg.exitHotkeySpare, &mods2, &vk2);

    // ---- 4. 命名退出事件(供子站置位, 不必枚举/操作窗口) ----
    g_bq03_exitEvent = CreateEventW(NULL, TRUE, FALSE, BQ03_EVENT_GLOBAL);
    if (!g_bq03_exitEvent)
        g_bq03_exitEvent = CreateEventW(NULL, TRUE, FALSE, BQ03_EVENT_LOCAL);
    g_bq03_quitEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_bq03_quitEvent)
    {
        Bq03_Log("退出监听事件创建失败(错误码 %lu)", (unsigned long)GetLastError());
    }

    // ---- 5. 注册全局组合键(仅注册被配置的项) ----
    //   未配置(留空)的项不注册; 配置了但全部注册失败则不创建全屏窗口;
    //   未配置快捷键时若远程停止与看门狗同时不可用, 也拒绝进入全屏(避免无退出通道)
    g_bq03_hotkeyVk1 = hasMainHotkey ? vk1 : 0;
    g_bq03_hotkeyVk2 = hasSpareHotkey ? vk2 : 0;
    if (hasMainHotkey)
    {
        g_bq03_hotkey1Registered = RegisterHotKey(NULL, HOTKEY_ID_PRIMARY, mods1, vk1);
        if (!g_bq03_hotkey1Registered)
            Bq03_Log("主退出组合键注册失败: \"%ls\"", g_bq03_cfg.exitHotkey);
    }
    if (hasSpareHotkey && !g_bq03_hotkey1Registered)
    {
        g_bq03_hotkey2Registered = RegisterHotKey(NULL, HOTKEY_ID_SPARE, mods2, vk2);
        if (!g_bq03_hotkey2Registered)
            Bq03_Log("备用退出组合键注册失败: \"%ls\"", g_bq03_cfg.exitHotkeySpare);
    }
    if ((hasMainHotkey || hasSpareHotkey) && !g_bq03_hotkey1Registered && !g_bq03_hotkey2Registered)
    {
        // 安全降级: 配置了退出组合键却全部被占用, 坚决避免"锁住了却退不出来"
        Bq03_Log("全部退出组合键注册失败, 不创建全屏窗口, 进程退出");
        if (g_bq03_exitEvent) { CloseHandle(g_bq03_exitEvent); g_bq03_exitEvent = NULL; }
        if (g_bq03_quitEvent) { CloseHandle(g_bq03_quitEvent); g_bq03_quitEvent = NULL; }
        CloseHandle(g_bq03_mutex);
        g_bq03_mutex = NULL;
        return EXIT_HOTKEY_FAIL;
    }
    {
        BOOL hasHotkey   = (g_bq03_hotkey1Registered || g_bq03_hotkey2Registered);
        BOOL hasRemote   = (g_bq03_cfg.allowRemoteStop && g_bq03_exitEvent && g_bq03_quitEvent);
        BOOL hasWatchdog = (g_bq03_cfg.watchdogMinutes > 0);
        if (!hasHotkey && !hasRemote && !hasWatchdog)
        {
            // 无快捷键 + 禁止远程停止 + 未启用看门狗 = 无任何退出通道, 拒绝进入全屏
            Bq03_Log("未配置退出快捷键且禁止远程停止、未启用看门狗: 无任何退出通道, 不创建全屏窗口, 进程退出");
            if (g_bq03_exitEvent) { CloseHandle(g_bq03_exitEvent); g_bq03_exitEvent = NULL; }
            if (g_bq03_quitEvent) { CloseHandle(g_bq03_quitEvent); g_bq03_quitEvent = NULL; }
            CloseHandle(g_bq03_mutex);
            g_bq03_mutex = NULL;
            return EXIT_HOTKEY_FAIL;
        }
    }

    // ---- 6. 目标矩形 ----
    RECT rc;
    if (!Bq03_ComputeRect(g_bq03_cfg.coverAll, &rc))
    {
        Bq03_Log("显示器枚举失败, 进程退出");
        Bq03_RequestExit(BQ03_EXIT_HOTKEY);
        if (g_bq03_exitEvent) { CloseHandle(g_bq03_exitEvent); g_bq03_exitEvent = NULL; }
        if (g_bq03_quitEvent) { CloseHandle(g_bq03_quitEvent); g_bq03_quitEvent = NULL; }
        CloseHandle(g_bq03_mutex);
        g_bq03_mutex = NULL;
        return EXIT_MONITOR_FAIL;
    }

    // ---- 7. 创建无边框弹出式全屏窗口(无系统菜单/标题栏/滚动条) ----
    g_bq03_brush = CreateSolidBrush(g_bq03_cfg.bgColor);

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = Bq03_WndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = NULL;
    wc.hbrBackground = g_bq03_brush;
    wc.lpszClassName = BQ03_WND_CLASS;
    if (!RegisterClassExW(&wc))
    {
        Bq03_Log("窗口类注册失败(错误码 %lu), 进程退出", (unsigned long)GetLastError());
        Bq03_RequestExit(BQ03_EXIT_HOTKEY);
        if (g_bq03_brush) { DeleteObject(g_bq03_brush); g_bq03_brush = NULL; }
        if (g_bq03_exitEvent) { CloseHandle(g_bq03_exitEvent); g_bq03_exitEvent = NULL; }
        if (g_bq03_quitEvent) { CloseHandle(g_bq03_quitEvent); g_bq03_quitEvent = NULL; }
        CloseHandle(g_bq03_mutex);
        g_bq03_mutex = NULL;
        return EXIT_WINDOW_FAIL;
    }

    g_bq03_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                                  BQ03_WND_CLASS, L"Baiqin03",
                                  WS_POPUP | WS_VISIBLE,
                                  rc.left, rc.top,
                                  rc.right - rc.left, rc.bottom - rc.top,
                                  NULL, NULL, hInstance, NULL);
    if (!g_bq03_hwnd)
    {
        Bq03_Log("全屏窗口创建失败(错误码 %lu), 进程退出", (unsigned long)GetLastError());
        Bq03_RequestExit(BQ03_EXIT_HOTKEY);
        UnregisterClassW(BQ03_WND_CLASS, hInstance);
        if (g_bq03_brush) { DeleteObject(g_bq03_brush); g_bq03_brush = NULL; }
        if (g_bq03_exitEvent) { CloseHandle(g_bq03_exitEvent); g_bq03_exitEvent = NULL; }
        if (g_bq03_quitEvent) { CloseHandle(g_bq03_quitEvent); g_bq03_quitEvent = NULL; }
        CloseHandle(g_bq03_mutex);
        g_bq03_mutex = NULL;
        return EXIT_WINDOW_FAIL;
    }

    // ---- 8. 置顶安排 + 可选隐藏鼠标指针 ----
    SetWindowPos(g_bq03_hwnd, HWND_TOPMOST, rc.left, rc.top,
                 rc.right - rc.left, rc.bottom - rc.top,
                 SWP_SHOWWINDOW);
    ShowWindow(g_bq03_hwnd, SW_SHOW);
    if (g_bq03_cfg.hideCursor)
    {
        SetCursor(NULL);
        while (ShowCursor(FALSE) >= 0) { /* 降到隐藏状态 */ }
    }

    // ---- 9. 定时重新置顶 + 看门狗 ----
    SetTimer(g_bq03_hwnd, IDT_REASSERT, (UINT)g_bq03_cfg.reassertMs, NULL);
    if (g_bq03_cfg.watchdogMinutes > 0)
    {
        ULONGLONG ms = (ULONGLONG)g_bq03_cfg.watchdogMinutes * 60000ull;
        if (ms > 0x7FFFFFFFull) ms = 0x7FFFFFFFull;
        SetTimer(g_bq03_hwnd, IDT_WATCHDOG, (UINT)ms, NULL);
    }

    // ---- 10. 前台切换监听 + 严格模式键盘钩子 ----
    g_bq03_winEvent = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                                      NULL, Bq03_WinEventProc,
                                      0, 0, WINEVENT_OUTOFCONTEXT);
    if (g_bq03_cfg.strictMode)
    {
        g_bq03_keyHook = SetWindowsHookExW(WH_KEYBOARD_LL, Bq03_LowLevelKeyProc,
                                          GetModuleHandleW(NULL), 0);
        if (!g_bq03_keyHook)
            Bq03_Log("严格模式键盘钩子安装失败(错误码 %lu), 继续以非严格模式运行",
                     (unsigned long)GetLastError());
    }

    // ---- 11. 退出事件监听线程 ----
    if (g_bq03_exitEvent && g_bq03_quitEvent)
    {
        g_bq03_watchThr = CreateThread(NULL, 0, Bq03_ExitWatcher, NULL, 0, NULL);
        if (!g_bq03_watchThr)
            Bq03_Log("退出事件监听线程创建失败(错误码 %lu)", (unsigned long)GetLastError());
    }

    // ---- 11b. 会话弹窗管道监听线程(03 在运行 -> 弹窗由本进程自己画) ----
    g_popup_pipeQuit = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_popup_pipeQuit)
    {
        g_popup_pipeThr = CreateThread(NULL, 0, Bq03_PopupPipeThread, NULL, 0, NULL);
        if (g_popup_pipeThr)
            Bq03_Log("会话弹窗通道已就绪: %ls", BQ03_POPUP_PIPE);
        else
            Bq03_Log("会话弹窗管道线程创建失败(错误码 %lu)", (unsigned long)GetLastError());
    }
    else
    {
        Bq03_Log("会话弹窗管道退出事件创建失败(错误码 %lu)", (unsigned long)GetLastError());
    }

    Bq03_ForceForeground(g_bq03_hwnd);
    Bq03_Log("全屏窗口已创建: 矩形 %ld,%ld %ldx%ld 覆盖=%ls 置顶间隔=%dms 严格模式=%d 看门狗=%d分",
             (long)rc.left, (long)rc.top,
             (long)(rc.right - rc.left), (long)(rc.bottom - rc.top),
             g_bq03_cfg.coverAll ? L"all" : L"primary",
             g_bq03_cfg.reassertMs,
             g_bq03_cfg.strictMode ? 1 : 0,
             g_bq03_cfg.watchdogMinutes);
    // 说明: %ls 只传 ASCII 文本(组合键字面量), 中文写入格式串本身,
    //       避免 CRT 在 C 区域设置下无法把中文宽字符转窄而整行丢失
    Bq03_Log("退出快捷键: 主键已注册=%d 键值=%ls 备用键已注册=%d 键值=%ls 远程停止=%d",
             g_bq03_hotkey1Registered ? 1 : 0,
             g_bq03_cfg.exitHotkey[0] ? g_bq03_cfg.exitHotkey : L"none",
             g_bq03_hotkey2Registered ? 1 : 0,
             g_bq03_cfg.exitHotkeySpare[0] ? g_bq03_cfg.exitHotkeySpare : L"none",
             g_bq03_cfg.allowRemoteStop ? 1 : 0);

    // ---- 12. 消息循环 ----
    MSG msg;
    while (g_bq03_running)
    {
        BOOL gm = GetMessageW(&msg, NULL, 0, 0);
        if (gm == 0) break;                            // WM_QUIT: 窗口已销毁, 进程随之结束
        if (gm == -1) break;

        if (msg.message == WM_HOTKEY)
        {
            if ((int)msg.wParam == HOTKEY_ID_PRIMARY || (int)msg.wParam == HOTKEY_ID_SPARE)
            {
                Bq03_RequestExit(BQ03_EXIT_HOTKEY);
            }
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // ---- 13. 清理(幂等): 退出标志/组合键/钩子/定时器/窗口已在 RequestExit 处理 ----
    Bq03_RequestExit(g_bq03_exitReason);

    if (g_bq03_watchThr)
    {
        if (g_bq03_quitEvent) SetEvent(g_bq03_quitEvent);
        WaitForSingleObject(g_bq03_watchThr, 2000);
        CloseHandle(g_bq03_watchThr);
        g_bq03_watchThr = NULL;
    }
    if (g_bq03_exitEvent) { CloseHandle(g_bq03_exitEvent); g_bq03_exitEvent = NULL; }
    if (g_bq03_quitEvent) { CloseHandle(g_bq03_quitEvent); g_bq03_quitEvent = NULL; }

    // ---- 13b. 收尾: 停弹窗管道线程 -> 释放图片 -> 关闭 GDI+ ----
    if (g_popup_pipeThr)
    {
        CancelSynchronousIo(g_popup_pipeThr);          // 打断 ConnectNamedPipe/ReadFile 的阻塞
        WaitForSingleObject(g_popup_pipeThr, 2000);
        CloseHandle(g_popup_pipeThr);
        g_popup_pipeThr = NULL;
    }
    if (g_popup_pipeQuit) { CloseHandle(g_popup_pipeQuit); g_popup_pipeQuit = NULL; }
    Bq03_PopupReleaseGifs();
    Bq03_PopupFreeOffscreen();
    Bq03_FreeBackBuffer();
    if (g_bq03_gdiToken)
    {
        Gdiplus::GdiplusShutdown(g_bq03_gdiToken);
        g_bq03_gdiToken = 0;
    }

    if (g_bq03_brush) { DeleteObject(g_bq03_brush); g_bq03_brush = NULL; }
    UnregisterClassW(BQ03_WND_CLASS, hInstance);
    if (g_bq03_mutex) { CloseHandle(g_bq03_mutex); g_bq03_mutex = NULL; }

    Bq03_Log("进程退出: 原因=%s", g_bq03_exitReason == BQ03_EXIT_REMOTE ? "remote"
                                : (g_bq03_exitReason == BQ03_EXIT_WATCHDOG ? "watchdog" : "hotkey"));
    return EXIT_OK;
}
