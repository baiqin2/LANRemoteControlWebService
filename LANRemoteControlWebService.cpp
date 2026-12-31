// ============================================================================
// [01]  / Compile Options
// ============================================================================
#pragma comment(linker, "/subsystem:windows")
#pragma comment(linker, "/entry:wWinMainCRTStartup")
// WIN32_LEAN_AND_MEAN 已移除：避免 windows.h 跳过 basetsd/rpcndr 等基础类型头文件，
// 修复新版SDK下 in6addr.h/ks.h 报 UCHAR/ULONG 未定义及匿名联合等连锁 IntelliSense 错误
#define _WINSOCK_DEPRECATED_NO_WARNINGS
// ============================================================================
// [02]  / Headers
// ============================================================================
#include <winsock2.h>   // WinSock2  windows.h 
#include <basetsd.h>      // UCHAR/USHORT/ULONG 基础类型，确保在 in6addr.h 之前可见
#include <windows.h>
#include <ws2tcpip.h>
#include <mstcpip.h>    // SIO_TCP_SET_ACK_FREQUENCY(Windows  ACK )
#include <shellapi.h>   // CommandLineToArgvW / ShellExecuteW(CMD命令行参数解析)
#include <tlhelp32.h>   // CreateToolhelp32Snapshot (检测壁纸服务进程)
#include <ole2.h>       //  IStream / CreateStreamOnHGlobal
#include <mmdeviceapi.h>    // WASAPI 
#include <audioclient.h>    // WASAPI 
#include <gdiplus.h>
#include <string>
#include <vector>
#include <cstdlib>      // atexit (BqLog 退出兜底落盘)
#include <cstring>      // strcmp/memcpy/strlen (BqLog 去重)
#include <cctype>       // tolower (User-Agent 大小写归一)
#include <thread>
#include <atomic>
#include <chrono>
#include <sstream>
#include <fstream>
#include <algorithm>
#include <mutex>
#include <condition_variable>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "kernel32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")   // CommandLineToArgvW / ShellExecuteW
// 强制UTF-8执行字符集：确保源码中的中文窄字符串常量按UTF-8编码，避免网页弹窗中文乱码
#pragma execution_character_set("utf-8")
#pragma warning(disable: 6262 28193 6385 6031)

// ============================================================================
// 统一运行日志: 写入 LANRemoteexecution.log (本exe所在目录)
//  - 线程安全 (CRITICAL_SECTION)
//  - 自动加时间戳 [MM-DD HH:MM:SS]
//  - 超过 100 行自动截断, 仅保留最后 100 行 (内存缓冲中实时截断, 语义不变)
//  - 原子写入: 先写 .tmp 再 MoveFileEx 替换, 避免读取端读到半截内容
//  - v1.4 稳定性优化 (设备连接每秒刷屏导致日志堆积):
//      · 日志改为【内存行缓冲 + 节流落盘】: 高频写入(如设备连接风暴)不再
//        每条都全文件重读+重写+原子替换, 磁盘写入最多每秒 1 次, 消除写入放大;
//      · 同内容 1 秒内去重: "设备连接: 192.168.1.3" 每秒刷 N 条只保留 1 条,
//        100 行窗口不再被重复刷屏占满, 启动/停止/DLL 状态等有效日志不丢失;
//      · 进程正常退出时 atexit 兜底落盘, 不丢最后几行日志;
//      · 首次调用时载入旧文件已有行 (兼容历史日志, 只取最近 100 行)。
// ============================================================================
static void BqLog_FlushLocked();                 // 前置声明 (调用者须持锁)
static void BqLog_FlushOnExit(void);             // atexit 兜底落盘

static const size_t BQLOG_MAX = 100;             // 行数上限 (语义: 仅保留最后 100 行)
static const ULONGLONG BQLOG_FLUSH_MS = 1000;    // 落盘节流: 距上次落盘 >=1 秒才写
static const ULONGLONG BQLOG_DEDUP_MS = 1000;    // 去重窗口: 同内容 1 秒内只记一条
static CRITICAL_SECTION bqlog_cs;                // 全局日志锁
static bool  bqlog_csInit = false;
static std::wstring bqlog_path;                  // 日志完整路径 (首次调用时缓存)
static std::vector<std::string> bqlog_lines;     // 内存行缓冲 (恒 <= BQLOG_MAX)
static bool  bqlog_loaded = false;               // 旧文件是否已载入
static ULONGLONG bqlog_lastFlushTick = 0;        // 上次落盘时刻
static char  bqlog_lastDedup[256] = {0};         // 上次内容 (去重用)
static ULONGLONG bqlog_lastDedupTick = 0;        // 上次去重记录时刻

static void BqLog_Write(const char* utf8Line) {
    if (!bqlog_csInit) {
        InitializeCriticalSection(&bqlog_cs);
        atexit(BqLog_FlushOnExit);               // 进程正常退出兜底落盘
        bqlog_csInit = true;
    }
    EnterCriticalSection(&bqlog_cs);

    // 缓存日志路径 (exe 所在目录, 运行时不会变)
    if (bqlog_path.empty()) {
        wchar_t exePath[MAX_PATH] = {0};
        GetModuleFileNameW(NULL, exePath, MAX_PATH);
        std::wstring dir(exePath);
        size_t slash = dir.find_last_of(L"\\/");
        bqlog_path = (slash != std::wstring::npos ? dir.substr(0, slash + 1) : L"")
                   + L"LANRemoteexecution.log";
    }

    // 首次调用: 载入旧文件已有行 (兼容历史日志, 只取最近 BQLOG_MAX 行)
    if (!bqlog_loaded) {
        HANDLE hRd = CreateFileW(bqlog_path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hRd != INVALID_HANDLE_VALUE) {
            DWORD sz = GetFileSize(hRd, NULL);
            if (sz > 0) {
                std::string old;
                old.resize(sz);
                DWORD rd = 0;
                BOOL br = ReadFile(hRd, &old[0], sz, &rd, NULL);
                if (!br) { CloseHandle(hRd); LeaveCriticalSection(&bqlog_cs); return; }
                old.resize(rd);
                if (old.size() >= 3 && (unsigned char)old[0]==0xEF &&
                    (unsigned char)old[1]==0xBB && (unsigned char)old[2]==0xBF)
                    old.erase(0, 3);
                size_t pos = 0;
                while (pos <= old.size()) {
                    size_t nl = old.find('\n', pos);
                    if (nl == std::string::npos) {
                        std::string t = old.substr(pos);
                        if (!t.empty()) bqlog_lines.push_back(t);
                        break;
                    }
                    std::string t = old.substr(pos, nl - pos);
                    if (!t.empty() && t.back() == '\r') t.pop_back();
                    if (!t.empty()) bqlog_lines.push_back(t);
                    pos = nl + 1;
                }
                if (bqlog_lines.size() > BQLOG_MAX)
                    bqlog_lines.erase(bqlog_lines.begin(),
                                      bqlog_lines.begin() + (bqlog_lines.size() - BQLOG_MAX));
            }
            CloseHandle(hRd);
        }
        bqlog_loaded = true;
    }

    // 同内容短窗口去重: 1 秒内相同日志只记一条 (压掉"设备连接"风暴刷屏)
    if (utf8Line && utf8Line[0]) {
        ULONGLONG now = GetTickCount64();
        if (strcmp(bqlog_lastDedup, utf8Line) == 0 &&
            (now - bqlog_lastDedupTick) < BQLOG_DEDUP_MS) {
            LeaveCriticalSection(&bqlog_cs);
            return;
        }
        size_t clen = strlen(utf8Line);
        if (clen >= sizeof(bqlog_lastDedup)) clen = sizeof(bqlog_lastDedup) - 1;
        memcpy(bqlog_lastDedup, utf8Line, clen);
        bqlog_lastDedup[clen] = 0;
        bqlog_lastDedupTick = now;
    }

    SYSTEMTIME st; GetLocalTime(&st);
    char ts[64];
    snprintf(ts, sizeof(ts), "[%02d-%02d %02d:%02d:%02d] ",
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::string newline = ts;
    if (utf8Line) newline += utf8Line;
    bqlog_lines.push_back(newline);
    if (bqlog_lines.size() > BQLOG_MAX)
        bqlog_lines.erase(bqlog_lines.begin(),
                          bqlog_lines.begin() + (bqlog_lines.size() - BQLOG_MAX));

    // 节流落盘: 距上次落盘 >=1 秒才写盘, 高频写入每秒至多 1 次全量写
    ULONGLONG now2 = GetTickCount64();
    if (now2 - bqlog_lastFlushTick >= BQLOG_FLUSH_MS) {
        BqLog_FlushLocked();
        bqlog_lastFlushTick = now2;
    }
    LeaveCriticalSection(&bqlog_cs);
}

// 落盘: 先写 .tmp 再 MoveFileEx 原子替换 (调用者须持锁)
// v1.5: 加跨进程命名 Mutex, 与 BaiqinStreamGuard.dll 共用同一日志文件时串行化,
//       双方均基于当前完整文件"读-追加-截断-原子替换", 不互相覆盖丢行。
static void BqLog_FlushLocked() {
    if (bqlog_path.empty()) return;
    HANDLE hMutex = CreateMutexW(NULL, FALSE, L"BaiqinLanLogMutex");
    if (hMutex) {
        DWORD wm = WaitForSingleObject(hMutex, 5000);    // 5s 超时防死锁
        if (wm != WAIT_OBJECT_0) {                       // 拿不到锁: 放弃本次落盘
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);
            return;                                      // 内存缓冲保留, 下轮再写
        }
    }
    std::wstring tmpPath = bqlog_path + L".tmp";
    HANDLE hWr = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, NULL,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hWr != INVALID_HANDLE_VALUE) {
        unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD wr = 0;
        (void)WriteFile(hWr, bom, 3, &wr, NULL);        // C6031: 显式有意忽略
        for (size_t i = 0; i < bqlog_lines.size(); ++i) {
            (void)WriteFile(hWr, bqlog_lines[i].data(),
                            (DWORD)bqlog_lines[i].size(), &wr, NULL);
            (void)WriteFile(hWr, "\r\n", 2, &wr, NULL);
        }
        CloseHandle(hWr);
        MoveFileExW(tmpPath.c_str(), bqlog_path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    if (hMutex) { ReleaseMutex(hMutex); CloseHandle(hMutex); }
}

// atexit 兜底: 进程正常退出时把内存缓冲最后几行落盘
static void BqLog_FlushOnExit(void) {
    if (!bqlog_csInit) return;
    EnterCriticalSection(&bqlog_cs);
    BqLog_FlushLocked();
    LeaveCriticalSection(&bqlog_cs);
    DeleteCriticalSection(&bqlog_cs);
}

//  ID ( resource.h)
//  :IDI_K01_ICON(), exe
//   IDR_K01_RCDATA(101) k01.ico , /favicon.ico
#ifndef IDR_K01_RCDATA
#define IDR_K01_RCDATA   101
#endif
// WASAPI IEEE Float sub-format GUID
static const GUID baiqin_IeeeFloatGuid =
    { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
// ---- ( ini ) ----
static const int    BAIQIN_MAX_CLIENT_THREADS = 32;   // ()
static const DWORD  BAIQIN_KEEPALIVE_MS       = 8000; //  keep-alive 
static const DWORD  BAIQIN_STREAM_SENDTO_MS   = 10000;// /
// ---- ( ini ) ----
//   400000(4.2s)  1200000(12.5s@48k/16bit/mono)
static const size_t BAIQIN_AUDIO_RING_CAPACITY  = 1200000;
//  ( 81922048)
static const size_t BAIQIN_AUDIO_MIN_SEND       = 2048;
//  (ms)/
static const int    BAIQIN_AUDIO_FORCE_FLUSH_MS = 20;
//  (ms)( 10015)
static const int    BAIQIN_AUDIO_WAIT_MS        = 15;
// TCP_QUICKACKLinux Windows  setsockopt 
// ( WSAENOPROTOOPT)Windows  SIO_TCP_SET_ACK_FREQUENCY
#ifndef TCP_QUICKACK
#define TCP_QUICKACK 12
#endif
// ============================================================================
// [03]  / Text Configuration
// ============================================================================
namespace baiqin_Text {
    const wchar_t* AppTitle = L"LANRemoteControlWebService";
    const wchar_t* MutexName = L"Global\\LANRemoteControlWebService_baiqin_Mutex";
    const wchar_t* DupTitle = L"Notice";
    const wchar_t* DupMsg = L"Program is already running!";
    const wchar_t* BindFailTitle = L"Startup Failed";
    const wchar_t* BindFailMsg = L"Web service failed to start. Port may be in use. Check ini config!";
    const wchar_t* NotifyTitle = L"Notification";
    const char* HtmlCharset = "text/html; charset=utf-8";
    const char* RespOk = "OK";
}
// ============================================================================
// [04]  / Custom Configuration (baiqin )
// ============================================================================
struct BaiqinConfig {
    std::wstring ip = L"0.0.0.0";
    int          port = 7281;
    int          jpegQuality = 19;
    int          frameIntervalMs = 45;
    int          arrowStep = 15;
    int          scrollStep = 3;
    int          dotSize = 8;
    std::wstring siteName = L"LAN Remote Control";
    std::wstring iniFile = L"baiqin_config.ini";
    std::wstring txtFile = L"baiqin_input.txt";
    int          sockTimeoutMs = 4000;   // ( keep-alive  BAIQIN_KEEPALIVE_MS)
    // ---- 🐓 程序启动功能配置 ----
    int          runexeWhitelist = 1;     // 白名单限制: 1=开启(默认), 0=关闭(允许全盘扫描)
    int          runexeScanTimeout = 30000; // 全盘扫描超时(毫秒), 默认30秒
    int          runexeSkipHidden = 1;    // 跳过系统隐藏目录: 1=跳过(默认), 0=全扫描
    int          runexeFuzzyMatch = 1;    // 白名单匹配模式: 1=name模糊匹配(默认), 0=路径末尾文件名精确匹配(如QQ匹配所有路径的QQ.exe)
    // ---- 🎁 文件互传服务配置 ----
    int          filesharePort = 7283;    // 文件互传网站端口(默认7283, 与主远控端口分开)
    int          fileshareMainPort = 7281;// 主远控端口(文件互传页"返回主远控"跳转, 与Port同步)
    // ---- 🌙 壁纸服务配置 ----
    int          wallpaperPort = 7285;    // 壁纸网站端口(默认7285, 与主远控端口分开)
    // ---- 📊 进程管理服务配置 ----
    int          processMgmtPort = 7279;  // 进程管理服务端口(默认7279, 独立服务 BaiqinProcessManagement.exe)
    // ---- 👁 键盘记录服务配置 ----
    int          kbLoggerPort = 7287;     // 键盘记录网站端口(默认7287, 独立服务 BaiqinKeyboardLogger.exe, "返回主控"跳主端口)
    // ---- 🎥 视频流配置 (Baiqin05.dll, H.264 fMP4 / MSE) ----
    int          videoMode = 2;            // 0=纯JPEG, 1=纯H.264, 2=混合(默认, H.264优先+失败回退JPEG)
    int          videoFps = 15;           // 目标帧率
    int          videoBitrateKbps = 1500; // 目标码率 kbps
    int          videoMinFps = 5;          // 自适应帧率下限
    int          videoMaxFps = 25;        // 自适应帧率上限
    int          keyFrameIntervalSec = 2;  // 关键帧间隔(秒)
    int          videoScale = 100;        // 编码分辨率缩放百分比 50-100
    int          mirrorExcludeSelf = 1;   // 镜中镜递归自显: 1=在采集层遮罩自身客户端窗口矩形
    std::wstring mirrorMaskColor = L"000000"; // 遮罩颜色 RGB 十六进制 (RRGGBB)
};
BaiqinConfig g_baiqin_Cfg;
// ============================================================================
// [05]  / Global Variables
// ============================================================================
std::atomic<bool> g_baiqin_Running(true);
CLSID             g_baiqin_JpgClsid;
ULONG_PTR         g_baiqin_GdiToken = 0;
HANDLE            g_baiqin_Mutex = NULL;
SOCKET            g_baiqin_Listen = INVALID_SOCKET;
// ()
HANDLE            g_baiqin_ThreadSem = NULL;
// ---- ( GDI ) ----
std::mutex              g_baiqin_FrameMtx;
std::condition_variable g_baiqin_FrameCV;
std::vector<BYTE>       g_baiqin_LatestFrame;     //  JPEG
uint64_t                g_baiqin_FrameSeq = 0;    // ( FrameMtx )
std::atomic<bool>       g_baiqin_CaptureReady(false);
//  + ( CPU)
std::atomic<int>        g_baiqin_StreamClients(0);
std::mutex              g_baiqin_StreamMtx;
std::condition_variable g_baiqin_StreamCV;
// 
std::atomic<bool> g_baiqin_MouseHolding(false);
// ()
std::atomic<bool> g_baiqin_NotifyShowing(false);
// ---- (WASAPI Loopback) ----
std::mutex              g_baiqin_AudioMtx;
std::condition_variable g_baiqin_AudioCV;
std::vector<BYTE>       g_baiqin_AudioRing;
size_t                  g_baiqin_AudioCapacity = 0;
size_t                  g_baiqin_AudioWritePos = 0;
uint64_t                g_baiqin_AudioTotalWritten = 0;
std::atomic<int>        g_baiqin_AudioSampleRate(48000);
std::atomic<bool>       g_baiqin_AudioReady(false);
// ============================================================================
// [05.5]   - ()
// ============================================================================
//  : /runexe  EXE 
//   
//   :RunExeHelper.dll //g_baiqin_RunExeAvailable
//    false/runexe  DISABLED
//   :g_baiqin_RunExeDll  HMODULE OS 
//   
std::atomic<bool> g_baiqin_RunExeDllTried(false);   // DLL(LoadLibrary)
std::atomic<bool> g_baiqin_RunExeAvailable(false);  // DLL(++Init)
std::atomic<bool> g_baiqin_RunExeScanning(false);   // 🐓(,/刷新)
HMODULE           g_baiqin_RunExeDll = NULL;        // RunExeHelper.dll 
static std::wstring g_baiqin_TempIniFile;            // UTF-8转UTF-16临时ini路径(进程退出时清理)
// ---- CMD命令行控制(stop/start/exit) ----
static HANDLE g_baiqin_CmdExitEvent  = NULL;          // 退出事件(命名事件,cmd发送exit触发)
static HANDLE g_baiqin_CmdStopEvent  = NULL;          // 停止Web服务事件(cmd发送stop触发)
static HANDLE g_baiqin_CmdStartEvent = NULL;          // 启动Web服务事件(cmd发送start触发)
static std::atomic<bool> g_baiqin_WebRunning(true);   // Web服务运行状态(stop后为false,start后恢复true)
// ---- DLL ( RunExeHelper.cpp ) ----
typedef BOOL (WINAPI *PFN_RunExe_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_RunExe_GetCount)(void);
typedef BOOL (WINAPI *PFN_RunExe_GetItem)(int, LPWSTR, int, LPWSTR, int);
typedef BOOL (WINAPI *PFN_RunExe_Execute)(LPCWSTR, LPWSTR, int);
typedef BOOL (WINAPI *PFN_RunExe_RunByName)(LPCWSTR, LPWSTR, int);
typedef BOOL (WINAPI *PFN_RunExe_FullScanRun)(LPCWSTR, LPWSTR, int, DWORD, BOOL);
typedef int  (WINAPI *PFN_RunExe_FullScanFindAll)(LPCWSTR, LPWSTR, int, DWORD, BOOL);
typedef BOOL (WINAPI *PFN_RunExe_ExecuteByPath)(LPCWSTR, LPWSTR, int);
typedef int  (WINAPI *PFN_RunExe_WhitelistFindAll)(LPCWSTR, LPWSTR, int, BOOL);
typedef BOOL (WINAPI *PFN_RunExe_CancelScan)(void);
PFN_RunExe_Init      g_baiqin_pfnRunExe_Init     = NULL;
PFN_RunExe_GetCount  g_baiqin_pfnRunExe_GetCount = NULL;
PFN_RunExe_GetItem   g_baiqin_pfnRunExe_GetItem  = NULL;
PFN_RunExe_Execute   g_baiqin_pfnRunExe_Execute  = NULL;
PFN_RunExe_RunByName g_baiqin_pfnRunExe_RunByName = NULL;
PFN_RunExe_FullScanRun g_baiqin_pfnRunExe_FullScanRun = NULL;
PFN_RunExe_FullScanFindAll g_baiqin_pfnRunExe_FullScanFindAll = NULL;
PFN_RunExe_ExecuteByPath g_baiqin_pfnRunExe_ExecuteByPath = NULL;
PFN_RunExe_WhitelistFindAll g_baiqin_pfnRunExe_WhitelistFindAll = NULL;
PFN_RunExe_CancelScan       g_baiqin_pfnRunExe_CancelScan = NULL;
std::mutex           g_baiqin_RunExeLoadMtx;      // DLL()
// ---- DLL ( ProcessKillHelper.cpp ) ----
//   :/killproc  EXE 
//   :ProcessKillHelper.dll //g_baiqin_KillProcAvailable
//    false/killproc DISABLED
//   :g_baiqin_KillProcDll  HMODULE OS 
std::atomic<bool> g_baiqin_KillProcDllTried(false);   // DLL(LoadLibrary)
std::atomic<bool> g_baiqin_KillProcAvailable(false);  // DLL(++Init)
HMODULE           g_baiqin_KillProcDll = NULL;        // ProcessKillHelper.dll 
typedef BOOL (WINAPI *PFN_KillProc_Init)(LPCWSTR);
typedef BOOL (WINAPI *PFN_KillProc_KillByName)(LPCWSTR, LPWSTR, int);
PFN_KillProc_Init       g_baiqin_pfnKillProc_Init       = NULL;
PFN_KillProc_KillByName g_baiqin_pfnKillProc_KillByName = NULL;
std::mutex              g_baiqin_KillProcLoadMtx;      // DLL()
// ---- DLL ( BaiqinLANCommand.cpp ) ----
//   :BaiqinLANCommand.dll //g_baiqin_CmdAvailable
std::atomic<bool> g_baiqin_CmdDllTried(false);
std::atomic<bool> g_baiqin_CmdAvailable(false);
HMODULE           g_baiqin_CmdDll = NULL;
typedef BOOL (WINAPI *PFN_Cmd_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_Cmd_Exec)(const char*, char*, int);
PFN_Cmd_Init g_baiqin_pfnCmd_Init = NULL;
PFN_Cmd_Exec g_baiqin_pfnCmd_Exec = NULL;
std::mutex   g_baiqin_CmdLoadMtx;
// ---- DLL ( BaiqinMenuNavLoader.cpp ) ----
//   :/MenuNav  (), ⋮ /MenuNav
//   :BaiqinMenuNavLoader.dll //g_baiqin_MenuNavAvailable
//    false ⋮ ,
//   :g_baiqin_MenuNavDll  HMODULE OS 
std::atomic<bool> g_baiqin_MenuNavDllTried(false);   // DLL(LoadLibrary)
std::atomic<bool> g_baiqin_MenuNavAvailable(false);  // DLL(++Init)
HMODULE           g_baiqin_MenuNavDll = NULL;        // BaiqinMenuNavLoader.dll 
typedef BOOL (WINAPI *PFN_MenuNav_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_MenuNav_GetPage)(const char*, int, int, int, char*, int);
PFN_MenuNav_Init    g_baiqin_pfnMenuNav_Init    = NULL;
PFN_MenuNav_GetPage g_baiqin_pfnMenuNav_GetPage = NULL;
std::mutex          g_baiqin_MenuNavLoadMtx;      // DLL()
// ---- DLL ( BaiqinRegeditPage.cpp ) ----
//   功能: /BaiqinRegedit 注册表编辑器子站 (同端口不同路径, 不开放新端口)
//   文件: BaiqinRegeditPage.dll, 缺失时 /BaiqinRegedit 返回兜底提示页
//   导出: BaiqinRegedit_Init / BaiqinRegedit_GetPage / BaiqinRegedit_Api
std::atomic<bool> g_baiqin_RegeditDllTried(false);   // DLL(LoadLibrary)是否已尝试
std::atomic<bool> g_baiqin_RegeditAvailable(false);  // DLL(加载+Init)是否可用
HMODULE           g_baiqin_RegeditDll = NULL;        // BaiqinRegeditPage.dll 句柄
typedef BOOL (WINAPI *PFN_Regedit_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_Regedit_GetPage)(const char*, char*, int);
typedef int  (WINAPI *PFN_Regedit_Api)(const char*, char*, int);
PFN_Regedit_Init    g_baiqin_pfnRegedit_Init    = NULL;
PFN_Regedit_GetPage g_baiqin_pfnRegedit_GetPage = NULL;
PFN_Regedit_Api     g_baiqin_pfnRegedit_Api     = NULL;
std::mutex          g_baiqin_RegeditLoadMtx;      // DLL(加载)互斥锁
// ---- DLL ( BaiqinCountdownExecutionCommand.cpp ) ----
//   功能: /CountdownExecutionCommand 倒计时执行脚本子站 (同端口不同路径, 不开放新端口)
//   文件: BaiqinCountdownExecutionCommand.dll, 缺失时页面返回兜底提示页
//   导出: BaiqinCountdown_Init / GetPcPage / GetMobilePage / Api / Shutdown
std::atomic<bool> g_baiqin_CountdownDllTried(false);   // DLL(LoadLibrary)是否已尝试
std::atomic<bool> g_baiqin_CountdownAvailable(false);  // DLL(加载+Init)是否可用
HMODULE           g_baiqin_CountdownDll = NULL;        // BaiqinCountdownExecutionCommand.dll 句柄
typedef BOOL (WINAPI *PFN_Countdown_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_Countdown_GetPcPage)(const char*, char*, int);
typedef int  (WINAPI *PFN_Countdown_GetMobilePage)(const char*, char*, int);
typedef int  (WINAPI *PFN_Countdown_Api)(const char*, char*, int);
typedef void (WINAPI *PFN_Countdown_Shutdown)(void);
typedef void (WINAPI *PFN_Countdown_PausePersist)(void);
PFN_Countdown_Init        g_baiqin_pfnCountdown_Init     = NULL;
PFN_Countdown_GetPcPage   g_baiqin_pfnCountdown_GetPcPage = NULL;
PFN_Countdown_GetMobilePage g_baiqin_pfnCountdown_GetMobilePage = NULL;
PFN_Countdown_Api         g_baiqin_pfnCountdown_Api      = NULL;
PFN_Countdown_Shutdown    g_baiqin_pfnCountdown_Shutdown = NULL;
PFN_Countdown_PausePersist g_baiqin_pfnCountdown_PausePersist = NULL;
std::mutex                g_baiqin_CountdownLoadMtx;     // DLL(加载)互斥锁
// ---- DLL ( BaiqinMacroRecord.cpp ) ----
//   功能: /BaiqinMacroRecord 键鼠宏录制回放子站 (同端口不同路径, 不开放新端口)
//   文件: BaiqinMacroRecord.dll, 缺失时 /BaiqinMacroRecord 返回兜底提示页
//   导出: BaiqinMacroRecord_Init / GetPage / Api / GetFrame / GetAudio /
//         GetAudioSampleRate (屏幕渲染与音频传输由其内部调用
//         BaiqinStreamGuard.dll 完成)
std::atomic<bool> g_baiqin_MacroDllTried(false);     // DLL(LoadLibrary)是否已尝试
std::atomic<bool> g_baiqin_MacroAvailable(false);    // DLL(加载+Init)是否可用
HMODULE           g_baiqin_MacroDll = NULL;          // BaiqinMacroRecord.dll 句柄
typedef BOOL (WINAPI *PFN_MacroRecord_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_MacroRecord_GetPage)(const char*, char*, int);
typedef int  (WINAPI *PFN_MacroRecord_Api)(const char*, char*, int);
typedef int  (WINAPI *PFN_MacroRecord_GetFrame)(unsigned char*, int);
typedef int  (WINAPI *PFN_MacroRecord_GetAudio)(unsigned char*, int);
typedef int  (WINAPI *PFN_MacroRecord_GetAudioSampleRate)(void);
PFN_MacroRecord_Init             g_baiqin_pfnMacroRecord_Init    = NULL;
PFN_MacroRecord_GetPage          g_baiqin_pfnMacroRecord_GetPage = NULL;
PFN_MacroRecord_Api              g_baiqin_pfnMacroRecord_Api     = NULL;
PFN_MacroRecord_GetFrame         g_baiqin_pfnMacroRecord_GetFrame = NULL;
PFN_MacroRecord_GetAudio         g_baiqin_pfnMacroRecord_GetAudio = NULL;
PFN_MacroRecord_GetAudioSampleRate g_baiqin_pfnMacroRecord_GetRate = NULL;
std::mutex          g_baiqin_MacroLoadMtx;         // DLL(加载)互斥锁
// ---- DLL ( BaiqinMusic.cpp ) ----
//   功能: /Music 音乐子站 (MCI mpegvideo 静默后台播放 + Core Audio 静默调音量)
//   文件: BaiqinMusic.dll, 缺失时 /Music 返回兜底提示页
//   导出: BaiqinMusic_Init / BaiqinMusic_GetPage / BaiqinMusic_Api
//   说明: 不监听新端口, 复用主远控端口(同端口不同路径); 全程无窗口, 不抢前台
std::atomic<bool> g_baiqin_MusicDllTried(false);     // DLL(LoadLibrary)是否已尝试
std::atomic<bool> g_baiqin_MusicAvailable(false);    // DLL(加载+Init)是否可用
HMODULE           g_baiqin_MusicDll = NULL;          // BaiqinMusic.dll 句柄
typedef BOOL (WINAPI *PFN_Music_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_Music_GetPage)(const char*, char*, int);
typedef int  (WINAPI *PFN_Music_Api)(const char*, char*, int);
PFN_Music_Init    g_baiqin_pfnMusic_Init    = NULL;
PFN_Music_GetPage g_baiqin_pfnMusic_GetPage = NULL;
PFN_Music_Api     g_baiqin_pfnMusic_Api     = NULL;
std::mutex        g_baiqin_MusicLoadMtx;             // DLL(加载)互斥锁
// ---- DLL ( Baiqin02.cpp ) ----
//   功能: /Baiqin02 全屏终端调度子站 (启动/停止 Baiqin03.exe, 只回报只读状态)
//   文件: Baiqin02.dll, 缺失时 /Baiqin02 返回兜底提示页, 主服务其他功能不受影响
//   导出: Baiqin02_Init / Baiqin02_GetPage / Baiqin02_Api
//   说明: 不监听新端口, 复用主远控端口(同端口不同路径); 不创建窗口、不操作窗口层级
std::atomic<bool> g_baiqin_Baiqin02DllTried(false);  // DLL(LoadLibrary)是否已尝试
std::atomic<bool> g_baiqin_Baiqin02Available(false); // DLL(加载+Init)是否可用
HMODULE           g_baiqin_Baiqin02Dll = NULL;       // Baiqin02.dll 句柄
typedef BOOL (WINAPI *PFN_Baiqin02_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_Baiqin02_GetPage)(const char*, char*, int);
typedef int  (WINAPI *PFN_Baiqin02_Api)(const char*, char*, int);
PFN_Baiqin02_Init    g_baiqin_pfnBaiqin02_Init    = NULL;
PFN_Baiqin02_GetPage g_baiqin_pfnBaiqin02_GetPage = NULL;
PFN_Baiqin02_Api     g_baiqin_pfnBaiqin02_Api     = NULL;
std::mutex           g_baiqin_Baiqin02LoadMtx;       // DLL(加载)互斥锁
// ---- DLL ( Baiqin05.cpp ) ----
//   功能: H.264 视频采集/编码/fMP4 分片 (MSE 播放), 缺失或编码失败时回退 MJPEG
//   文件: Baiqin05.dll, 复用主远控端口(同端口不同路径 /video, /streaminfo)
//   导出: Baiqin05_Init/StartVideo/StopVideo/IsRunning/ReadChunk/GetMimeType/
//         GetVideoSize/SetFpsRange/SetBitrate/RequestKeyFrame/GetStats/Release
std::atomic<bool> g_baiqin_VideoDllTried(false);     // DLL(LoadLibrary)是否已尝试
std::atomic<bool> g_baiqin_VideoAvailable(false);    // DLL(加载+Init)是否可用
HMODULE           g_baiqin_VideoDll = NULL;          // Baiqin05.dll 句柄
typedef const char* (WINAPI *PFN_BQ05_GetVersion)(void);
typedef int  (WINAPI *PFN_BQ05_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_BQ05_StartVideo)(int, int, int, int);
typedef void (WINAPI *PFN_BQ05_StopVideo)(void);
typedef int  (WINAPI *PFN_BQ05_IsRunning)(void);
typedef int  (WINAPI *PFN_BQ05_ReadChunk)(unsigned char*, int, int*, int*);
typedef int  (WINAPI *PFN_BQ05_ReadInitSegment)(unsigned char*, int, int*);
typedef int  (WINAPI *PFN_BQ05_SetKeyFrameInterval)(int);
typedef void (WINAPI *PFN_BQ05_SetMirrorEnabled)(int);
typedef void (WINAPI *PFN_BQ05_SetMirrorColor)(int, int, int);
typedef void (WINAPI *PFN_BQ05_AddMirrorRect)(int, int, int, int);
typedef void (WINAPI *PFN_BQ05_ClearMirrorRects)(void);
typedef const char* (WINAPI *PFN_BQ05_GetMimeType)(void);
typedef int  (WINAPI *PFN_BQ05_GetVideoSize)(int*, int*);
typedef int  (WINAPI *PFN_BQ05_SetFpsRange)(int, int);
typedef int  (WINAPI *PFN_BQ05_SetBitrate)(int);
typedef void (WINAPI *PFN_BQ05_RequestKeyFrame)(void);
typedef int  (WINAPI *PFN_BQ05_GetStats)(int*, int*, int*, int*);
typedef void (WINAPI *PFN_BQ05_Release)(void);
PFN_BQ05_Init            g_baiqin_pfnBq05_Init = NULL;
PFN_BQ05_StartVideo      g_baiqin_pfnBq05_StartVideo = NULL;
PFN_BQ05_StopVideo       g_baiqin_pfnBq05_StopVideo = NULL;
PFN_BQ05_IsRunning      g_baiqin_pfnBq05_IsRunning = NULL;
PFN_BQ05_ReadChunk       g_baiqin_pfnBq05_ReadChunk = NULL;
PFN_BQ05_ReadInitSegment g_baiqin_pfnBq05_ReadInitSegment = NULL;
PFN_BQ05_SetKeyFrameInterval g_baiqin_pfnBq05_SetKeyFrameInterval = NULL;
PFN_BQ05_SetMirrorEnabled   g_baiqin_pfnBq05_SetMirrorEnabled = NULL;
PFN_BQ05_SetMirrorColor     g_baiqin_pfnBq05_SetMirrorColor = NULL;
PFN_BQ05_AddMirrorRect      g_baiqin_pfnBq05_AddMirrorRect = NULL;
PFN_BQ05_ClearMirrorRects   g_baiqin_pfnBq05_ClearMirrorRects = NULL;
PFN_BQ05_GetMimeType     g_baiqin_pfnBq05_GetMimeType = NULL;
PFN_BQ05_GetVideoSize    g_baiqin_pfnBq05_GetVideoSize = NULL;
PFN_BQ05_SetFpsRange      g_baiqin_pfnBq05_SetFpsRange = NULL;
PFN_BQ05_SetBitrate      g_baiqin_pfnBq05_SetBitrate = NULL;
PFN_BQ05_RequestKeyFrame g_baiqin_pfnBq05_RequestKeyFrame = NULL;
PFN_BQ05_GetStats        g_baiqin_pfnBq05_GetStats = NULL;
PFN_BQ05_Release         g_baiqin_pfnBq05_Release = NULL;
std::mutex               g_baiqin_VideoLoadMtx;     // DLL(加载)互斥锁
std::atomic<int>         g_baiqin_VideoClients(0);    // /video 在线客户端计数
// ---- DLL ( Baiqin06.cpp ) 局域网发现广播组件 ----
//   功能: UDP 7290 应答客户端探测包 + 周期 Beacon 广播, 供 BaiqinLanRcWebSvc 发现本机
//   文件: Baiqin06.dll, 缺失或失败不影响主服务运行(降级); 显式 LoadLibrary, 不链接 .lib
//   导出: Baiqin06_GetVersion/Init/StartAnnounce/StopAnnounce/Release
std::atomic<bool> g_baiqin_Bq06DllTried(false);      // DLL(LoadLibrary)是否已尝试
std::atomic<bool> g_baiqin_Bq06Available(false);     // DLL(加载+Init)是否可用
HMODULE           g_baiqin_Bq06Dll = NULL;           // Baiqin06.dll 句柄
typedef const char* (WINAPI *PFN_BQ06_GetVersion)(void);
typedef int  (WINAPI *PFN_BQ06_Init)(LPCWSTR);
typedef int  (WINAPI *PFN_BQ06_StartAnnounce)(int);
typedef void (WINAPI *PFN_BQ06_StopAnnounce)(void);
typedef void (WINAPI *PFN_BQ06_Release)(void);
PFN_BQ06_GetVersion    g_baiqin_pfnBq06_GetVersion    = NULL;
PFN_BQ06_Init           g_baiqin_pfnBq06_Init          = NULL;
PFN_BQ06_StartAnnounce  g_baiqin_pfnBq06_StartAnnounce  = NULL;
PFN_BQ06_StopAnnounce   g_baiqin_pfnBq06_StopAnnounce  = NULL;
PFN_BQ06_Release        g_baiqin_pfnBq06_Release      = NULL;
std::mutex              g_baiqin_Bq06LoadMtx;        // DLL(加载)互斥锁
// ---- 镜中镜遮罩: 客户端上报的自身窗口屏幕矩形 (采集层填充遮罩色) ----
struct BqMirrorRect { int x; int y; int w; int h; };
std::mutex               g_baiqin_MirrorMtx;
std::vector<BqMirrorRect> g_baiqin_MirrorRects;
// 回环(本机自测)在线客户端计数: 仅当存在回环对端时才启用自身窗口遮罩, 远端连接画面不涂黑
std::atomic<int>         g_baiqin_LoopbackClients(0);

// 判断对端是否为本机回环地址 (IPv4 127.0.0.0/8)
static bool baiqin_PeerIsLoopback(SOCKET s) {
    sockaddr_in addr;
    int addrLen = sizeof(addr);
    if (getpeername(s, (sockaddr*)&addr, &addrLen) != 0) return false;
    const unsigned char* b = (const unsigned char*)&addr.sin_addr.s_addr;
    return b[0] == 127;
}
// Baiqin05 DLL 返回码 (与 Baiqin05.h 对齐)
#ifndef BQ05_OK
#define BQ05_OK              0
#define BQ05_ERR_UNAVAILABLE (-1)
#define BQ05_ERR_PARAM       (-2)
#define BQ05_ERR_FAILED      (-3)
#endif
static void baiqin_ApplyMirrorMask(HDC hdc, int w, int h);
static void baiqin_SyncMirrorToVideoDll();
static void baiqin_ClearMirrorRects();
// ---- DLL ( BaiqinLANSubProcessLauncher.cpp ) ----
//   LANRemoteControlWebService.exe ,  4 (BaiqinProcessManagement / LANFileShareSvc / LANRemoteWallpaperServer / BaiqinKeyboardLogger)
//   :BaiqinLANSubProcessLauncher.dll, Start(), FreeLibrary
//   :, 
std::atomic<bool> g_baiqin_SubProcLauncherTried(false); // DLL(LoadLibrary)
std::atomic<bool> g_baiqin_SubProcLaunched(false);      // Start()
typedef int (WINAPI *PFN_SubProcLauncher_Start)(LPCWSTR);
typedef int (WINAPI *PFN_SubProcLauncher_Stop)(void);
std::mutex g_baiqin_SubProcLauncherMtx;        // DLL()
// ============================================================================
// [06] DLL  / DLL Responsibilities
// ============================================================================
//   1) user32.dll   : / SendInput DC
//   2) kernel32.dll : //
//   3) ucrtbase.dll : C (memcpy/strlen/atoi )
//   4) gdi32.dll    : BitBlt DC
//   5) ws2_32.dll   : WinSock TCP/HTTP
//   6) gdiplus.dll  : JPEG 
//   7) ole32.dll    : CreateStreamOnHGlobal(IStream) + WASAPI COM
//   8) RunExeHelper.dll ():  +CreateProcess 
//       1-7 
// ============================================================================
// ============================================================================
// [07]  / Single Instance Check ( lock )
// ============================================================================
bool baiqin_CheckSingleInstance() {
    g_baiqin_Mutex = CreateMutexW(NULL, TRUE, baiqin_Text::MutexName);
    if (g_baiqin_Mutex == NULL || GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, baiqin_Text::DupMsg, baiqin_Text::DupTitle,
            MB_OK | MB_ICONINFORMATION | MB_TOPMOST);
        if (g_baiqin_Mutex) CloseHandle(g_baiqin_Mutex);
        return false;
    }
    return true;
}
// ============================================================================
// [08] INI  / INI Config Read & Write ()
// ============================================================================
std::wstring baiqin_ExePath() {
    wchar_t buf[MAX_PATH] = { 0 };
    DWORD n = GetModuleFileNameW(NULL, buf, MAX_PATH);
    if (n == 0) return L"";
    if (n < MAX_PATH) return std::wstring(buf, n);
    DWORD cap = MAX_PATH * 2;
    while (cap <= 32768) {
        std::wstring s; s.resize(cap);
        n = GetModuleFileNameW(NULL, &s[0], cap);
        if (n == 0) return L"";
        if (n < cap) { s.resize(n); return s; }
        cap *= 2;
    }
    return L"";
}
std::wstring baiqin_ExeDir() {
    std::wstring p = baiqin_ExePath();
    if (p.empty()) return L"";
    size_t pos = p.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? p.substr(0, pos + 1) : L"";
}
std::wstring baiqin_WorkDir() {
    wchar_t dir[MAX_PATH] = { 0 };
    DWORD n = GetCurrentDirectoryW(MAX_PATH, dir);
    if (n == 0 || n > MAX_PATH) return L"";
    std::wstring p = dir;
    if (!p.empty() && p.back() != L'\\') p += L'\\';
    return p;
}
bool baiqin_IsUnderWindowsDir(const std::wstring& path) {
    wchar_t winDir[MAX_PATH] = { 0 };
    if (GetWindowsDirectoryW(winDir, MAX_PATH) == 0) return false;
    std::wstring w = winDir;
    if (!w.empty() && w.back() != L'\\') w += L'\\';
    if (path.size() < w.size()) return false;
    return _wcsnicmp(path.c_str(), w.c_str(), w.size()) == 0;
}
bool baiqin_IsRelative(const std::wstring& p) {
    if (p.size() >= 2 && p[1] == L':') return false;
    if (!p.empty() && (p[0] == L'\\' || p[0] == L'/')) return false;
    return true;
}
std::wstring baiqin_AppDataDir() {
    wchar_t appData[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (n == 0 || n > MAX_PATH) return L"";
    std::wstring p = appData;
    if (!p.empty() && p.back() != L'\\') p += L'\\';
    p += L"LANRemoteControlWebService\\";
    CreateDirectoryW(p.c_str(), NULL);
    DWORD attr = GetFileAttributesW(p.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return L"";
    return p;
}
bool baiqin_IsDirWritable(const std::wstring& dir) {
    if (dir.empty()) return false;
    wchar_t tmp[MAX_PATH] = { 0 };
    wsprintfW(tmp, L"baiqin_wtest_%lu_%llu.tmp",
              (unsigned long)GetCurrentProcessId(),
              (unsigned long long)GetTickCount64());
    std::wstring path = dir + tmp;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    WriteFile(h, "ok", 2, &written, NULL);
    CloseHandle(h);
    DeleteFileW(path.c_str());
    return true;
}
std::wstring baiqin_ConfigBaseDir() {
    std::wstring exe = baiqin_ExeDir();
    if (!exe.empty() && baiqin_IsDirWritable(exe)) return exe;
    std::wstring appdata = baiqin_AppDataDir();
    if (!appdata.empty()) return appdata;
    return exe;
}
void baiqin_MigrateConfigIfNeeded(const std::wstring& configDir) {
    if (configDir.empty()) return;
    std::wstring exe = baiqin_ExeDir();
    if (exe.empty() || exe == configDir) return;
    std::wstring iniName = g_baiqin_Cfg.iniFile;
    std::wstring txtName = g_baiqin_Cfg.txtFile;
    for (int t = 0; t < 2; ++t) {
        std::wstring& name = (t == 0) ? iniName : txtName;
        if (baiqin_IsRelative(name)) continue;
        size_t p = name.find_last_of(L"\\/");
        name = (p != std::wstring::npos) ? name.substr(p + 1) : name;
    }
    std::wstring srcIni = exe + iniName;
    std::wstring dstIni = configDir + iniName;
    if (GetFileAttributesW(dstIni.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(srcIni.c_str()) != INVALID_FILE_ATTRIBUTES) {
        CopyFileW(srcIni.c_str(), dstIni.c_str(), TRUE);
    }
    std::wstring srcTxt = exe + txtName;
    std::wstring dstTxt = configDir + txtName;
    if (GetFileAttributesW(dstTxt.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(srcTxt.c_str()) != INVALID_FILE_ATTRIBUTES) {
        CopyFileW(srcTxt.c_str(), dstTxt.c_str(), TRUE);
    }
}
// ============================================================================
// [07.5] ini编码兼容: UTF-8/GBK ini 自动转 UTF-16 LE 临时文件
// 原因 : GetPrivateProfileStringW 不支持UTF-8编码ini,仅支持UTF-16 LE或ANSI(GBK)。
//        用户用记事本保存为UTF-8时中文会乱码,此处自动转换兼容。
// 参数 : iniFile - 原始ini文件路径
// 返回 : 可直接用于GetPrivateProfileStringW的路径(原文件或临时文件)
// ============================================================================
static std::wstring baiqin_ResolveIniPath(const std::wstring& iniFile) {
    HANDLE hFile = CreateFileW(iniFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return iniFile;
    BYTE bom[3] = { 0 };
    DWORD read = 0;
    if (!ReadFile(hFile, bom, 3, &read, NULL) || read < 2) {
        CloseHandle(hFile);
        return iniFile;
    }
    // UTF-16 LE BOM (FF FE) → 原生支持
    if (bom[0] == 0xFF && bom[1] == 0xFE) {
        CloseHandle(hFile);
        return iniFile;
    }
    // UTF-8 BOM (EF BB BF) 或 无BOM → 转换为UTF-16 LE
    bool isUtf8 = (read >= 3 && bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF);
    UINT codePage = isUtf8 ? CP_UTF8 : CP_ACP;
    int dataOffset = isUtf8 ? 3 : 0;
    DWORD fileSize = GetFileSize(hFile, NULL);
    if (fileSize == INVALID_FILE_SIZE || fileSize <= (DWORD)dataOffset) {
        CloseHandle(hFile);
        return iniFile;
    }
    std::vector<BYTE> fileData(fileSize);
    SetFilePointer(hFile, 0, NULL, FILE_BEGIN);
    if (!ReadFile(hFile, fileData.data(), fileSize, &read, NULL)) {
        CloseHandle(hFile);
        return iniFile;
    }
    CloseHandle(hFile);
    int wlen = MultiByteToWideChar(codePage, 0,
        (LPCSTR)(fileData.data() + dataOffset), (int)(fileSize - dataOffset), NULL, 0);
    if (wlen <= 0) return iniFile;
    std::vector<wchar_t> wbuf(wlen);
    MultiByteToWideChar(codePage, 0,
        (LPCSTR)(fileData.data() + dataOffset), (int)(fileSize - dataOffset), wbuf.data(), wlen);
    wchar_t tempDir[MAX_PATH] = { 0 };
    GetTempPathW(MAX_PATH, tempDir);
    wchar_t tempFile[MAX_PATH] = { 0 };
    GetTempFileNameW(tempDir, L"bqc", 0, tempFile);
    HANDLE hOut = CreateFileW(tempFile, GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) return iniFile;
    WORD utf16Bom = 0xFEFF;
    WriteFile(hOut, &utf16Bom, 2, &read, NULL);
    WriteFile(hOut, wbuf.data(), wlen * 2, &read, NULL);
    CloseHandle(hOut);
    if (!g_baiqin_TempIniFile.empty()) {
        DeleteFileW(g_baiqin_TempIniFile.c_str());
    }
    g_baiqin_TempIniFile = tempFile;
    return tempFile;
}
void baiqin_EnsureConfig() {
    std::wstring base = baiqin_ConfigBaseDir();
    baiqin_MigrateConfigIfNeeded(base);
    if (baiqin_IsRelative(g_baiqin_Cfg.iniFile)) g_baiqin_Cfg.iniFile = base + g_baiqin_Cfg.iniFile;
    if (baiqin_IsRelative(g_baiqin_Cfg.txtFile)) g_baiqin_Cfg.txtFile = base + g_baiqin_Cfg.txtFile;
    DWORD attr = GetFileAttributesW(g_baiqin_Cfg.iniFile.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        // 先创建UTF-16 LE编码的空文件(写入FF FE BOM),确保WritePrivateProfileStringW以UTF-16 LE写入,防止中文乱码
        HANDLE hIniBom = CreateFileW(g_baiqin_Cfg.iniFile.c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hIniBom != INVALID_HANDLE_VALUE) {
            WORD utf16Bom = 0xFEFF;
            DWORD bomWritten = 0;
            WriteFile(hIniBom, &utf16Bom, 2, &bomWritten, NULL);
            CloseHandle(hIniBom);
        }
        WritePrivateProfileStringW(L"baiqin", L"IP", g_baiqin_Cfg.ip.c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"Port", std::to_wstring(g_baiqin_Cfg.port).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"ArrowStep", std::to_wstring(g_baiqin_Cfg.arrowStep).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"ScrollStep", std::to_wstring(g_baiqin_Cfg.scrollStep).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"DotSize", std::to_wstring(g_baiqin_Cfg.dotSize).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"JpegQuality", std::to_wstring(g_baiqin_Cfg.jpegQuality).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"FrameIntervalMs", std::to_wstring(g_baiqin_Cfg.frameIntervalMs).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"SiteName", g_baiqin_Cfg.siteName.c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"RunExeWhitelist", std::to_wstring(g_baiqin_Cfg.runexeWhitelist).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"RunExeScanTimeout", std::to_wstring(g_baiqin_Cfg.runexeScanTimeout).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"RunExeSkipHidden", std::to_wstring(g_baiqin_Cfg.runexeSkipHidden).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"RunExeFuzzyMatch", std::to_wstring(g_baiqin_Cfg.runexeFuzzyMatch).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"FileSharePort", std::to_wstring(g_baiqin_Cfg.filesharePort).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"ProcessMgmtPort", std::to_wstring(g_baiqin_Cfg.processMgmtPort).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"Server", L"ProcessMgmtPort", std::to_wstring(g_baiqin_Cfg.processMgmtPort).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"KeyboardLoggerPort", std::to_wstring(g_baiqin_Cfg.kbLoggerPort).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"Server", L"KeyboardLoggerPort", std::to_wstring(g_baiqin_Cfg.kbLoggerPort).c_str(), g_baiqin_Cfg.iniFile.c_str());
        // 🎥 视频流默认值 (Baiqin05.dll)
        WritePrivateProfileStringW(L"baiqin", L"VideoMode", std::to_wstring(g_baiqin_Cfg.videoMode).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"VideoFps", std::to_wstring(g_baiqin_Cfg.videoFps).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"VideoBitrateKbps", std::to_wstring(g_baiqin_Cfg.videoBitrateKbps).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"VideoMinFps", std::to_wstring(g_baiqin_Cfg.videoMinFps).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"VideoMaxFps", std::to_wstring(g_baiqin_Cfg.videoMaxFps).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"KeyFrameIntervalSec", std::to_wstring(g_baiqin_Cfg.keyFrameIntervalSec).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"VideoScale", std::to_wstring(g_baiqin_Cfg.videoScale).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"MirrorExcludeSelf", std::to_wstring(g_baiqin_Cfg.mirrorExcludeSelf).c_str(), g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"baiqin", L"MirrorMaskColor", g_baiqin_Cfg.mirrorMaskColor.c_str(), g_baiqin_Cfg.iniFile.c_str());
        // 键盘记录开关默认值: 仅首次创建 ini 时写入 (此后由键盘记录网站切换并持久化, 此处不会覆盖用户选择)
        WritePrivateProfileStringW(L"baiqin", L"KeyLogEnabled", L"1", g_baiqin_Cfg.iniFile.c_str());
        WritePrivateProfileStringW(L"Server", L"KeyLogEnabled", L"1", g_baiqin_Cfg.iniFile.c_str());
    }
    // 编码兼容: UTF-8/GBK ini自动转UTF-16 LE临时文件,避免中文乱码
    std::wstring useIniFile = baiqin_ResolveIniPath(g_baiqin_Cfg.iniFile);
    wchar_t bufIP[64] = { 0 };
    wchar_t bufPort[16] = { 0 };
    wchar_t bufArrow[16] = { 0 };
    wchar_t bufScroll[16] = { 0 };
    wchar_t bufDot[16] = { 0 };
    wchar_t bufJpegQ[16] = { 0 };
    wchar_t bufFrame[16] = { 0 };
    wchar_t bufSiteName[128] = { 0 };
    wchar_t bufReWhitelist[16] = { 0 };
    wchar_t bufReScanTimeout[16] = { 0 };
    wchar_t bufReSkipHidden[16] = { 0 };
    wchar_t bufReFuzzyMatch[16] = { 0 };
    wchar_t bufFsPort[16] = { 0 };
    wchar_t bufWpPort[16] = L"7285";
    GetPrivateProfileStringW(L"baiqin", L"IP", g_baiqin_Cfg.ip.c_str(), bufIP, 64, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"Port", std::to_wstring(g_baiqin_Cfg.port).c_str(), bufPort, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"ArrowStep", std::to_wstring(g_baiqin_Cfg.arrowStep).c_str(), bufArrow, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"ScrollStep", std::to_wstring(g_baiqin_Cfg.scrollStep).c_str(), bufScroll, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"DotSize", std::to_wstring(g_baiqin_Cfg.dotSize).c_str(), bufDot, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"JpegQuality", std::to_wstring(g_baiqin_Cfg.jpegQuality).c_str(), bufJpegQ, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"FrameIntervalMs", std::to_wstring(g_baiqin_Cfg.frameIntervalMs).c_str(), bufFrame, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"SiteName", g_baiqin_Cfg.siteName.c_str(), bufSiteName, 128, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeWhitelist", std::to_wstring(g_baiqin_Cfg.runexeWhitelist).c_str(), bufReWhitelist, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeScanTimeout", std::to_wstring(g_baiqin_Cfg.runexeScanTimeout).c_str(), bufReScanTimeout, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeSkipHidden", std::to_wstring(g_baiqin_Cfg.runexeSkipHidden).c_str(), bufReSkipHidden, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeFuzzyMatch", std::to_wstring(g_baiqin_Cfg.runexeFuzzyMatch).c_str(), bufReFuzzyMatch, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"FileSharePort", std::to_wstring(g_baiqin_Cfg.filesharePort).c_str(), bufFsPort, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"WallpaperPort", std::to_wstring(g_baiqin_Cfg.wallpaperPort).c_str(), bufWpPort, 16, useIniFile.c_str());
    wchar_t bufPmPort[16] = { 0 };
    GetPrivateProfileStringW(L"baiqin", L"ProcessMgmtPort", std::to_wstring(g_baiqin_Cfg.processMgmtPort).c_str(), bufPmPort, 16, useIniFile.c_str());
    // 兼容 BaiqinProcessManagement.exe 读取 [Server] section
    wchar_t bufPmPort2[16] = { 0 };
    GetPrivateProfileStringW(L"Server", L"ProcessMgmtPort", bufPmPort, bufPmPort2, 16, useIniFile.c_str());
    if (bufPmPort2[0]) { wcsncpy_s(bufPmPort, bufPmPort2, _TRUNCATE); }
    // 👁 键盘记录服务端口 (BaiqinKeyboardLogger.exe, 兼容 [baiqin]/[Server] 两段)
    wchar_t bufKlPort[16] = { 0 };
    GetPrivateProfileStringW(L"baiqin", L"KeyboardLoggerPort", std::to_wstring(g_baiqin_Cfg.kbLoggerPort).c_str(), bufKlPort, 16, useIniFile.c_str());
    wchar_t bufKlPort2[16] = { 0 };
    GetPrivateProfileStringW(L"Server", L"KeyboardLoggerPort", bufKlPort, bufKlPort2, 16, useIniFile.c_str());
    if (bufKlPort2[0]) { wcsncpy_s(bufKlPort, bufKlPort2, _TRUNCATE); }
    // 🎥 视频流配置
    wchar_t bufVidMode[16] = { 0 };
    wchar_t bufVidFps[16] = { 0 };
    wchar_t bufVidBitrate[16] = { 0 };
    wchar_t bufVidMinFps[16] = { 0 };
    wchar_t bufVidMaxFps[16] = { 0 };
    wchar_t bufMirrorExcl[16] = { 0 };
    wchar_t bufMirrorColor[16] = { 0 };
    wchar_t bufKeyInt[16] = { 0 };
    wchar_t bufVidScale[16] = { 0 };
    GetPrivateProfileStringW(L"baiqin", L"VideoMode", std::to_wstring(g_baiqin_Cfg.videoMode).c_str(), bufVidMode, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoFps", std::to_wstring(g_baiqin_Cfg.videoFps).c_str(), bufVidFps, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoBitrateKbps", std::to_wstring(g_baiqin_Cfg.videoBitrateKbps).c_str(), bufVidBitrate, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoMinFps", std::to_wstring(g_baiqin_Cfg.videoMinFps).c_str(), bufVidMinFps, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoMaxFps", std::to_wstring(g_baiqin_Cfg.videoMaxFps).c_str(), bufVidMaxFps, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"KeyFrameIntervalSec", std::to_wstring(g_baiqin_Cfg.keyFrameIntervalSec).c_str(), bufKeyInt, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoScale", std::to_wstring(g_baiqin_Cfg.videoScale).c_str(), bufVidScale, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"MirrorExcludeSelf", std::to_wstring(g_baiqin_Cfg.mirrorExcludeSelf).c_str(), bufMirrorExcl, 16, useIniFile.c_str());
    GetPrivateProfileStringW(L"baiqin", L"MirrorMaskColor", g_baiqin_Cfg.mirrorMaskColor.c_str(), bufMirrorColor, 16, useIniFile.c_str());
    g_baiqin_Cfg.ip = bufIP;
    g_baiqin_Cfg.port = _wtoi(bufPort);
    g_baiqin_Cfg.arrowStep = _wtoi(bufArrow);
    g_baiqin_Cfg.scrollStep = _wtoi(bufScroll);
    g_baiqin_Cfg.dotSize = _wtoi(bufDot);
    g_baiqin_Cfg.jpegQuality = _wtoi(bufJpegQ);
    g_baiqin_Cfg.frameIntervalMs = _wtoi(bufFrame);
    g_baiqin_Cfg.siteName = bufSiteName;
    g_baiqin_Cfg.runexeWhitelist = _wtoi(bufReWhitelist);
    g_baiqin_Cfg.runexeScanTimeout = _wtoi(bufReScanTimeout);
    g_baiqin_Cfg.runexeSkipHidden = _wtoi(bufReSkipHidden);
    g_baiqin_Cfg.runexeFuzzyMatch = _wtoi(bufReFuzzyMatch);
    g_baiqin_Cfg.filesharePort = _wtoi(bufFsPort);
    if (g_baiqin_Cfg.filesharePort <= 0 || g_baiqin_Cfg.filesharePort > 65535) g_baiqin_Cfg.filesharePort = 7283;
    g_baiqin_Cfg.wallpaperPort = _wtoi(bufWpPort);
    if (g_baiqin_Cfg.wallpaperPort <= 0 || g_baiqin_Cfg.wallpaperPort > 65535) g_baiqin_Cfg.wallpaperPort = 7285;
    g_baiqin_Cfg.processMgmtPort = _wtoi(bufPmPort);
    if (g_baiqin_Cfg.processMgmtPort <= 0 || g_baiqin_Cfg.processMgmtPort > 65535) g_baiqin_Cfg.processMgmtPort = 7279;
    g_baiqin_Cfg.kbLoggerPort = _wtoi(bufKlPort);
    if (g_baiqin_Cfg.kbLoggerPort <= 0 || g_baiqin_Cfg.kbLoggerPort > 65535) g_baiqin_Cfg.kbLoggerPort = 7287;
    g_baiqin_Cfg.videoMode = _wtoi(bufVidMode);
    g_baiqin_Cfg.videoFps = _wtoi(bufVidFps);
    g_baiqin_Cfg.videoBitrateKbps = _wtoi(bufVidBitrate);
    g_baiqin_Cfg.videoMinFps = _wtoi(bufVidMinFps);
    g_baiqin_Cfg.videoMaxFps = _wtoi(bufVidMaxFps);
    g_baiqin_Cfg.keyFrameIntervalSec = _wtoi(bufKeyInt);
    g_baiqin_Cfg.videoScale = _wtoi(bufVidScale);
    g_baiqin_Cfg.mirrorExcludeSelf = _wtoi(bufMirrorExcl);
    g_baiqin_Cfg.mirrorMaskColor = bufMirrorColor[0] ? bufMirrorColor : L"000000";
    if (g_baiqin_Cfg.videoMode < 0 || g_baiqin_Cfg.videoMode > 2) g_baiqin_Cfg.videoMode = 2;
    if (g_baiqin_Cfg.videoFps < 1 || g_baiqin_Cfg.videoFps > 60) g_baiqin_Cfg.videoFps = 15;
    if (g_baiqin_Cfg.videoBitrateKbps < 100 || g_baiqin_Cfg.videoBitrateKbps > 20000) g_baiqin_Cfg.videoBitrateKbps = 1500;
    if (g_baiqin_Cfg.videoMinFps < 1 || g_baiqin_Cfg.videoMinFps > 60) g_baiqin_Cfg.videoMinFps = 5;
    if (g_baiqin_Cfg.videoMaxFps < 1 || g_baiqin_Cfg.videoMaxFps > 60) g_baiqin_Cfg.videoMaxFps = 25;
    if (g_baiqin_Cfg.videoMinFps > g_baiqin_Cfg.videoMaxFps) std::swap(g_baiqin_Cfg.videoMinFps, g_baiqin_Cfg.videoMaxFps);
    if (g_baiqin_Cfg.keyFrameIntervalSec < 1 || g_baiqin_Cfg.keyFrameIntervalSec > 30) g_baiqin_Cfg.keyFrameIntervalSec = 2;
    if (g_baiqin_Cfg.videoScale < 50 || g_baiqin_Cfg.videoScale > 100) g_baiqin_Cfg.videoScale = 100;
    if (g_baiqin_Cfg.mirrorExcludeSelf < 0 || g_baiqin_Cfg.mirrorExcludeSelf > 1) g_baiqin_Cfg.mirrorExcludeSelf = 1;
    g_baiqin_Cfg.fileshareMainPort = g_baiqin_Cfg.port;
    if (g_baiqin_Cfg.siteName.empty()) g_baiqin_Cfg.siteName = L"LAN Remote Control";
    if (g_baiqin_Cfg.port <= 0 || g_baiqin_Cfg.port > 65535) g_baiqin_Cfg.port = 7281;
    if (g_baiqin_Cfg.arrowStep <= 0) g_baiqin_Cfg.arrowStep = 15;
    if (g_baiqin_Cfg.scrollStep <= 0) g_baiqin_Cfg.scrollStep = 3;
    if (g_baiqin_Cfg.dotSize <= 0) g_baiqin_Cfg.dotSize = 8;
    if (g_baiqin_Cfg.jpegQuality <= 0 || g_baiqin_Cfg.jpegQuality > 100) g_baiqin_Cfg.jpegQuality = 19;
    if (g_baiqin_Cfg.frameIntervalMs <= 0) g_baiqin_Cfg.frameIntervalMs = 45;
}
// ============================================================================
// [09]  / Keyboard & Mouse Control (user32.dll)
// ============================================================================
void baiqin_MoveCursorAbsolute(int x, int y) {
    SetCursorPos(x, y);
}
void baiqin_MouseClick(bool left) {
    INPUT in[2] = {};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = left ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_RIGHTDOWN;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = left ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_RIGHTUP;
    SendInput(2, in, sizeof(INPUT));
}
void baiqin_SendVk(WORD vk) {
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = vk;
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = vk; in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}
void baiqin_MouseDown(bool left) {
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = left ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_RIGHTDOWN;
    SendInput(1, &in, sizeof(INPUT));
}
void baiqin_MouseUp(bool left) {
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = left ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_RIGHTUP;
    SendInput(1, &in, sizeof(INPUT));
}
void baiqin_KeyDown(WORD vk) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    SendInput(1, &in, sizeof(INPUT));
}
void baiqin_KeyUp(WORD vk) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
}
void baiqin_ArrowMove(const std::string& dir) {
    POINT p; GetCursorPos(&p);
    int step = g_baiqin_Cfg.arrowStep;
    if (dir == "up")    p.y -= step;
    else if (dir == "down")  p.y += step;
    else if (dir == "left")  p.x -= step;
    else if (dir == "right") p.x += step;
    baiqin_MoveCursorAbsolute(p.x, p.y);
}
void baiqin_ScrollWheel(const std::string& dir) {
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    int delta = (g_baiqin_Cfg.scrollStep * WHEEL_DELTA) / 3;
    if (delta <= 0) delta = WHEEL_DELTA;
    in.mi.mouseData = (dir == "up") ? (DWORD)delta : (DWORD)(-delta);
    SendInput(1, &in, sizeof(INPUT));
}
void baiqin_ToggleMouseHold() {
    bool wasHolding = g_baiqin_MouseHolding.load();
    g_baiqin_MouseHolding.store(!wasHolding);
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = wasHolding ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN;
    SendInput(1, &in, sizeof(INPUT));
}
void baiqin_PasteClipboard() {
    INPUT in[4] = {};
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = VK_CONTROL;
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = 'V';
    in[2].type = INPUT_KEYBOARD; in[2].ki.wVk = 'V'; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].type = INPUT_KEYBOARD; in[3].ki.wVk = VK_CONTROL; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
}
void baiqin_TypeWide(const std::wstring& s) {
    if (s.empty()) return;
    int n = (int)s.size();
    std::vector<INPUT> inputs;
    inputs.reserve(n * 2);
    for (int i = 0; i < n; ++i) {
        INPUT kd = {}; kd.type = INPUT_KEYBOARD;
        kd.ki.wScan = (WORD)s[i]; kd.ki.dwFlags = KEYEVENTF_UNICODE;
        INPUT ku = {}; ku.type = INPUT_KEYBOARD;
        ku.ki.wScan = (WORD)s[i]; ku.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        inputs.push_back(kd); inputs.push_back(ku);
    }
    SendInput((UINT)inputs.size(), inputs.data(), sizeof(INPUT));
}
// ============================================================================
// [10]  / Text File Save, Extract & Clipboard
// ============================================================================
// 双编译器: MSVC 的 fstream 原生支持 wchar_t* 路径; GCC/libstdc++ 需要 UTF-8 字节路径。
// 统一经 BqFSPath 抽象, 两套编译环境行为一致。
#ifdef _MSC_VER
typedef std::wstring BqFSPath;
#else
typedef std::string  BqFSPath;
#endif
static BqFSPath baiqin_FSPath(const std::wstring& w) {
#ifdef _MSC_VER
    return w;
#else
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
    BqFSPath s;
    if (len > 1) { s.resize((size_t)len - 1); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], len, NULL, NULL); }
    return s;
#endif
}
void baiqin_SaveText(const std::string& utf8) {
    std::wstring path = g_baiqin_Cfg.txtFile;
    BqFSPath fspath = baiqin_FSPath(path);
    std::ofstream ofs(fspath.c_str(), std::ios::binary | std::ios::trunc);
    if (ofs.is_open()) {
        ofs.write(utf8.data(), (std::streamsize)utf8.size());
        ofs.close();
    }
}
void baiqin_PasteText() {
    std::wstring path = g_baiqin_Cfg.txtFile;
    BqFSPath fspath = baiqin_FSPath(path);
    std::ifstream ifs(fspath.c_str(), std::ios::binary);
    if (!ifs.is_open()) return;
    std::string utf8((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    if (utf8.empty()) return;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), NULL, 0);
    if (wlen <= 0) return;
    std::wstring wide(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &wide[0], wlen);
    baiqin_TypeWide(wide);
}
void baiqin_CopyTextToClipboard() {
    std::wstring path = g_baiqin_Cfg.txtFile;
    BqFSPath fspath = baiqin_FSPath(path);
    std::ifstream ifs(fspath.c_str(), std::ios::binary);
    if (!ifs.is_open()) return;
    std::string utf8((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();
    if (utf8.empty()) return;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), NULL, 0);
    if (wlen <= 0) return;
    std::wstring wide(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &wide[0], wlen);
    if (OpenClipboard(NULL)) {
        EmptyClipboard();
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t));
        if (hMem) {
            wchar_t* p = (wchar_t*)GlobalLock(hMem);
            if (p) {
                memcpy(p, wide.c_str(), wide.size() * sizeof(wchar_t));
                p[wide.size()] = L'\0';
                GlobalUnlock(hMem);
                SetClipboardData(CF_UNICODETEXT, hMem);
            }
        }
        CloseClipboard();
    }
}
// ============================================================================
// 会话弹窗投递 /notify
//   03 在运行 -> 投 \\.\pipe\Baiqin03Popup, 由 Baiqin03 自己读
//                BaiqinSessionPopupConfig.ini 画在全屏画面上(避免被全屏置顶盖住)
//   03 未运行 -> 投 \\.\pipe\BaiqinSessionPopup, 照旧由 BaiqinSessionPopup.exe 显示
// ============================================================================
static bool baiqin_ProcessExists(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

static HANDLE baiqin_OpenPopupPipe(const wchar_t* name, DWORD waitMs) {
    HANDLE pipe = CreateFileW(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (pipe != INVALID_HANDLE_VALUE) return pipe;
    if (GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(name, waitMs)) {
            pipe = CreateFileW(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (pipe != INVALID_HANDLE_VALUE) return pipe;
        }
    }
    return INVALID_HANDLE_VALUE;
}

static bool baiqin_WritePopupPipe(const wchar_t* name, const std::string& utf8, DWORD waitMs) {
    HANDLE pipe = baiqin_OpenPopupPipe(name, waitMs);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = WriteFile(pipe, utf8.c_str(), (DWORD)utf8.size(), &wr, NULL);
    CloseHandle(pipe);
    return ok == TRUE;
}

void baiqin_ShowNotify(const std::string& utf8) {
    std::wstring wide;
    if (!utf8.empty()) {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), NULL, 0);
        if (wlen > 0) {
            wide.resize(wlen);
            MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &wide[0], wlen);
        }
    }
    std::thread([wide]() {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, NULL, 0, NULL, NULL);
        std::string utf8(n, 0);
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, &utf8[0], n, NULL, NULL);

        // 1) 03 在运行: 管道能连上就是最硬的证据, 由 03 自己渲染
        if (baiqin_WritePopupPipe(L"\\\\.\\pipe\\Baiqin03Popup", utf8, 150)) {
            BqLog_Write("弹窗通知投递: Baiqin03(内嵌弹窗)");
            return;
        }
        // 2) 03 进程在但管道未就绪(刚启动): 短暂重试, 避免误投到被盖住的弹窗
        if (baiqin_ProcessExists(L"Baiqin03.exe")) {
            Sleep(80);
            if (baiqin_WritePopupPipe(L"\\\\.\\pipe\\Baiqin03Popup", utf8, 250)) {
                BqLog_Write("弹窗通知投递: Baiqin03(内嵌弹窗, 重试命中)");
                return;
            }
        }
        // 3) 03 未运行: 原有链路, BaiqinSessionPopup.exe 照旧置顶显示
        if (baiqin_WritePopupPipe(L"\\\\.\\pipe\\BaiqinSessionPopup", utf8, 300)) {
            BqLog_Write("弹窗通知投递: BaiqinSessionPopup(独立弹窗)");
        } else {
            BqLog_Write("弹窗通知投递失败: 无接收端(03 未运行且弹窗进程未就绪)");
        }
    }).detach();
}
// ============================================================================
// [11]  / Screen Capture & JPEG Encode (gdi32 + gdiplus)
// ============================================================================
//  JPEG  CLSID()
bool baiqin_InitJpegEncoder() {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return false;
    Gdiplus::ImageCodecInfo* p = (Gdiplus::ImageCodecInfo*)malloc(size);
    if (!p) return false;
    if (Gdiplus::GetImageEncoders(num, size, p) != Gdiplus::Ok) { free(p); return false; }
    bool found = false;
    for (UINT i = 0; i < num && i < (size / sizeof(Gdiplus::ImageCodecInfo)); ++i) {
        if (wcscmp(p[i].MimeType, L"image/jpeg") == 0) {
            g_baiqin_JpgClsid = p[i].Clsid; found = true; break;
        }
    }
    free(p);
    return found;
}
//  JPEG (: baiqin_CaptureThread )
// :Bitmap  + SelectObject  + DeleteObject/DeleteDC/ReleaseDC
bool baiqin_CaptureOneFrame(std::vector<BYTE>& out) {
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return false;
    HDC hScreen = GetDC(NULL);
    HDC hMem = CreateCompatibleDC(hScreen);
    HBITMAP hBmp = CreateCompatibleBitmap(hScreen, w, h);
    HGDIOBJ old = SelectObject(hMem, hBmp);
    BitBlt(hMem, 0, 0, w, h, hScreen, 0, 0, SRCCOPY);
    baiqin_ApplyMirrorMask(hMem, w, h);
    bool ok = false;
    {
        // Bitmap  new/delete 
        Gdiplus::Bitmap bmp(hBmp, NULL);
        IStream* stream = NULL;
        if (CreateStreamOnHGlobal(NULL, TRUE, &stream) == S_OK && stream) {
            Gdiplus::EncoderParameters ep;
            ep.Count = 1;
            ep.Parameter[0].Guid = Gdiplus::EncoderQuality;
            ep.Parameter[0].NumberOfValues = 1;
            ep.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
            ULONG q = (ULONG)g_baiqin_Cfg.jpegQuality;
            ep.Parameter[0].Value = &q;
            if (bmp.Save(stream, &g_baiqin_JpgClsid, &ep) == Gdiplus::Ok) {
                LARGE_INTEGER li; li.QuadPart = 0;
                stream->Seek(li, STREAM_SEEK_SET, NULL);
                STATSTG st; stream->Stat(&st, STATFLAG_NONAME);
                SIZE_T sz = (SIZE_T)st.cbSize.QuadPart;
                out.resize(sz);
                ULONG rd = 0;
                stream->Read(out.data(), (ULONG)sz, &rd);
                out.resize(rd);
                ok = (rd > 0);
            }
            stream->Release();   //  IStream
        }
    }
    SelectObject(hMem, old);
    DeleteObject(hBmp);
    DeleteDC(hMem);
    ReleaseDC(NULL, hScreen);
    return ok;
}
// : frameIntervalMs +
// () CPU
//  GDI
void baiqin_CaptureThread() {
    HRESULT hrCom = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int interval = g_baiqin_Cfg.frameIntervalMs;
    if (interval < 1) interval = 45;
    auto intervalDur = std::chrono::milliseconds(interval);
    std::vector<BYTE> frame;
    while (g_baiqin_Running.load()) {
        // ( 200ms )
        {
            std::unique_lock<std::mutex> lk(g_baiqin_StreamMtx);
            g_baiqin_StreamCV.wait_for(lk, std::chrono::milliseconds(200), []{
                return g_baiqin_StreamClients.load() > 0 || !g_baiqin_Running.load();
            });
        }
        if (!g_baiqin_Running.load()) break;
        if (g_baiqin_StreamClients.load() <= 0) continue;
        auto t0 = std::chrono::steady_clock::now();
        if (baiqin_CaptureOneFrame(frame) && !frame.empty()) {
            {
                std::lock_guard<std::mutex> lk(g_baiqin_FrameMtx);
                g_baiqin_LatestFrame.swap(frame);   // 
                g_baiqin_FrameSeq++;
            }
            g_baiqin_FrameCV.notify_all();
            g_baiqin_CaptureReady.store(true);
        }
        //  pacing: CPU
        auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0);
        auto remain = intervalDur - dt;
        if (remain.count() > 0) std::this_thread::sleep_for(remain);
        else std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (SUCCEEDED(hrCom)) CoUninitialize();
}
// ============================================================================
// [12]  / System Audio Capture (WASAPI Loopback,  C++)
// ============================================================================
void baiqin_AudioWrite(const BYTE* data, size_t len) {
    {
        std::lock_guard<std::mutex> lk(g_baiqin_AudioMtx);
        if (g_baiqin_AudioCapacity == 0) return;
        if (len > g_baiqin_AudioCapacity) {
            data += (len - g_baiqin_AudioCapacity);
            len = g_baiqin_AudioCapacity;
        }
        size_t end = g_baiqin_AudioWritePos + len;
        if (end <= g_baiqin_AudioCapacity) {
            memcpy(&g_baiqin_AudioRing[g_baiqin_AudioWritePos], data, len);
        } else {
            size_t first = g_baiqin_AudioCapacity - g_baiqin_AudioWritePos;
            memcpy(&g_baiqin_AudioRing[g_baiqin_AudioWritePos], data, first);
            memcpy(&g_baiqin_AudioRing[0], data + first, len - first);
        }
        g_baiqin_AudioWritePos = end % g_baiqin_AudioCapacity;
        g_baiqin_AudioTotalWritten += len;
    }
    g_baiqin_AudioCV.notify_all();
}
size_t baiqin_AudioRead(uint64_t& readPos, BYTE* out, size_t maxLen) {
    std::lock_guard<std::mutex> lk(g_baiqin_AudioMtx);
    if (g_baiqin_AudioCapacity == 0) return 0;
    //  -> (/)
    if (g_baiqin_AudioTotalWritten > readPos + g_baiqin_AudioCapacity) {
        readPos = g_baiqin_AudioTotalWritten - g_baiqin_AudioCapacity;
    }
    if (g_baiqin_AudioTotalWritten <= readPos) return 0;
    size_t avail = (size_t)(g_baiqin_AudioTotalWritten - readPos);
    size_t toRead = (avail < maxLen) ? avail : maxLen;
    size_t startInRing = (size_t)(readPos % g_baiqin_AudioCapacity);
    size_t endInRing = startInRing + toRead;
    if (endInRing <= g_baiqin_AudioCapacity) {
        memcpy(out, &g_baiqin_AudioRing[startInRing], toRead);
    } else {
        size_t first = g_baiqin_AudioCapacity - startInRing;
        memcpy(out, &g_baiqin_AudioRing[startInRing], first);
        memcpy(out + first, &g_baiqin_AudioRing[0], toRead - first);
    }
    readPos += toRead;
    return toRead;
}
void baiqin_AudioCaptureThread() {
    HRESULT hrCom = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    //  
    //     Sleep  CPU
    //    ()/( SendInput)/()
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    IMMDeviceEnumerator* pEnum = NULL;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&pEnum)) || !pEnum) {
        if (SUCCEEDED(hrCom)) CoUninitialize(); return;
    }
    IMMDevice* pDevice = NULL;
    //  eConsole 失败回退 eMultimedia，兼容部分系统默认端点不在 console 类别
    HRESULT hrDev = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
    if (FAILED(hrDev) || !pDevice) {
        if (pDevice) { pDevice->Release(); pDevice = NULL; }
        hrDev = pEnum->GetDefaultAudioEndpoint(eRender, eMultimedia, &pDevice);
    }
    if (FAILED(hrDev) || !pDevice) {
        OutputDebugStringW(L"[BaiqinAudio] GetDefaultAudioEndpoint(eRender) failed\n");
        pEnum->Release(); if (SUCCEEDED(hrCom)) CoUninitialize(); return;
    }
    IAudioClient* pClient = NULL;
    if (FAILED(pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&pClient)) || !pClient) {
        pDevice->Release(); pEnum->Release(); if (SUCCEEDED(hrCom)) CoUninitialize(); return;
    }
    WAVEFORMATEX* pFormat = NULL;
    if (FAILED(pClient->GetMixFormat(&pFormat)) || !pFormat) {
        pClient->Release(); pDevice->Release(); pEnum->Release(); if (SUCCEEDED(hrCom)) CoUninitialize(); return;
    }
    int channels = pFormat->nChannels;
    int sampleRate = pFormat->nSamplesPerSec;
    int bitsPerSample = pFormat->wBitsPerSample;
    bool isFloat = false;
    if (pFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = true;
    } else if (pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        WAVEFORMATEXTENSIBLE* pExt = (WAVEFORMATEXTENSIBLE*)pFormat;
        isFloat = IsEqualGUID(pExt->SubFormat, baiqin_IeeeFloatGuid);
    }
    g_baiqin_AudioSampleRate.store(sampleRate);
    if (FAILED(pClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                   0, 0, pFormat, NULL))) {
        OutputDebugStringW(L"[BaiqinAudio] IAudioClient::Initialize(LOOPBACK) failed\n");
        CoTaskMemFree(pFormat); pClient->Release(); pDevice->Release(); pEnum->Release(); if (SUCCEEDED(hrCom)) CoUninitialize(); return;
    }
    IAudioCaptureClient* pCapture = NULL;
    if (FAILED(pClient->GetService(__uuidof(IAudioCaptureClient), (void**)&pCapture)) || !pCapture) {
        CoTaskMemFree(pFormat); pClient->Release(); pDevice->Release(); pEnum->Release(); if (SUCCEEDED(hrCom)) CoUninitialize(); return;
    }
    HRESULT hrStart = pClient->Start();
    if (FAILED(hrStart)) { OutputDebugStringW(L"[BaiqinAudio] pClient->Start() failed\n"); CoTaskMemFree(pFormat); pCapture->Release(); pClient->Release(); pDevice->Release(); pEnum->Release(); if (SUCCEEDED(hrCom)) CoUninitialize(); return; }
    g_baiqin_AudioReady.store(true);
    //  PCM ( reserve )
    //     std::vector  + push_back ( 72h )
    std::vector<BYTE> pcm16;
    while (g_baiqin_Running.load()) {
        Sleep(10);
        UINT32 packetLen = 0;
        pCapture->GetNextPacketSize(&packetLen);
        while (packetLen > 0 && g_baiqin_Running.load()) {
            BYTE* pData = NULL;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            if (SUCCEEDED(pCapture->GetBuffer(&pData, &numFrames, &flags, NULL, NULL)) && numFrames > 0) {
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && pData) {
                    //   pcm16 resize()
                    //     push_back 
                    size_t need = (size_t)numFrames * 2;  //  16-bit PCM 
                    if (pcm16.size() < need) pcm16.resize(need);
                    if (isFloat && bitsPerSample == 32) {
                        float* src = (float*)pData;
                        for (UINT32 i = 0; i < numFrames; i++) {
                            float sum = 0;
                            for (int c = 0; c < channels; c++) {
                                sum += src[i * channels + c];
                            }
                            float sample = sum / channels;
                            if (sample > 1.0f) sample = 1.0f;
                            else if (sample < -1.0f) sample = -1.0f;
                            int16_t val = (int16_t)(sample * 32767.0f);
                            pcm16[i * 2]     = (BYTE)(val & 0xFF);
                            pcm16[i * 2 + 1] = (BYTE)((val >> 8) & 0xFF);
                        }
                    } else if (!isFloat && bitsPerSample == 16) {
                        int16_t* src = (int16_t*)pData;
                        for (UINT32 i = 0; i < numFrames; i++) {
                            int sum = 0;
                            for (int c = 0; c < channels; c++) {
                                sum += src[i * channels + c];
                            }
                            int16_t val = (int16_t)(sum / channels);
                            pcm16[i * 2]     = (BYTE)(val & 0xFF);
                            pcm16[i * 2 + 1] = (BYTE)((val >> 8) & 0xFF);
                        }
                    } else if (!isFloat && bitsPerSample == 32) {
                    //  32-bit integer PCM (含24-bit打包在32位容器)
                    int32_t* src32 = (int32_t*)pData;
                    for (UINT32 i = 0; i < numFrames; i++) {
                        long long sum = 0;
                        for (int c = 0; c < channels; c++) {
                            sum += src32[i * channels + c];
                        }
                        int16_t val = (int16_t)(sum / channels / 65536);
                        pcm16[i * 2]     = (BYTE)(val & 0xFF);
                        pcm16[i * 2 + 1] = (BYTE)((val >> 8) & 0xFF);
                    }
                    } else {
                    need = 0;
                    }
                    if (need > 0) {
                        baiqin_AudioWrite(pcm16.data(), need);
                    }
                }
                pCapture->ReleaseBuffer(numFrames);
            }
            pCapture->GetNextPacketSize(&packetLen);
        }
    }
    g_baiqin_AudioReady.store(false);
    pClient->Stop();
    pCapture->Release();
    CoTaskMemFree(pFormat);
    pClient->Release();
    pDevice->Release();
    pEnum->Release();
    if (SUCCEEDED(hrCom)) CoUninitialize();
}
// ============================================================================
// [12.5] 主控页"⟳"按钮支撑: 检测/拉起 BaiqinLANRemoteControlMaster2.exe
//       点击⟳ 时: 若 Master2 未运行则自动拉起, 随后页面跳转到 7299 控制台
// ============================================================================
static const wchar_t* BAIQIN_MASTER2_MUTEX = L"Global\\BaiqinLANRemoteControlMaster2_Mutex_2024";
static const wchar_t* BAIQIN_MASTER2_EXE   = L"BaiqinLANRemoteControlMaster2.exe";

// 读取 Master2 控制台端口(与 baiqin_config.ini [Control] Port 一致, 缺省 7299)
static int baiqin_Master2Port() {
    int port = (int)GetPrivateProfileIntW(L"Control", L"Port", 7299, g_baiqin_Cfg.iniFile.c_str());
    if (port < 1 || port > 65535) port = 7299;
    return port;
}

// Master2 是否已在运行(互斥体存在即视为运行中)
static bool baiqin_Master2Running() {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, BAIQIN_MASTER2_MUTEX);
    if (h) { CloseHandle(h); return true; }
    return false;
}

// 自动拉起 Master2(必须与本程序 exe 同目录, CREATE_NO_WINDOW 无窗口后台)
static bool baiqin_LaunchMaster2() {
    WCHAR exePath[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(NULL, exePath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    WCHAR* p = wcsrchr(exePath, L'\\');
    if (!p) return false;
    p[1] = L'\0';   // 保留 exe 目录尾斜杠
    WCHAR full[MAX_PATH] = {0};
    if (wsprintfW(full, L"%s%s", exePath, BAIQIN_MASTER2_EXE) <= 0) return false;
    if (GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) return false;  // 同目录不存在则不拉起
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(full, NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, exePath, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// POST /master2ensure: 检测并拉起 Master2, 返回 JSON {"ok":true,"running":..,"launched":..}
static std::string baiqin_Master2Ensure() {
    bool running = baiqin_Master2Running();
    bool launched = false;
    if (!running) launched = baiqin_LaunchMaster2();
    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"running\":%s,\"launched\":%s}",
             (running || launched) ? "true" : "false",
             launched ? "true" : "false");
    return std::string(buf);
}

// ============================================================================
// [13]  / Embedded HTML/JS Frontend ()
// ============================================================================
// (//):
//   * /cursor  setTimeout:;;
//      100ms
//   * (Date.now ) stream
//     ;stream (onerror)()
std::string baiqin_MainPage() {
    std::wstring ws = g_baiqin_Cfg.siteName;
    if (ws.empty()) ws = L"LAN Remote Control";
    int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(ulen > 0 ? ulen : 0, '\0');
    if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &siteNameUtf8[0], ulen, NULL, NULL);
    std::string page = std::string(R"HTMLRAW(<!DOCTYPE html>
<html lang="zh">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no,viewport-fit=cover">
<title>)HTMLRAW") + siteNameUtf8; page += R"HTMLRAW(</title>
<link rel="icon" href="/favicon.ico?v=2" type="image/x-icon">
<link rel="apple-touch-icon" href="/favicon.ico?v=2">
<style>
*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent;-webkit-user-select:none;user-select:none;}
html,body{background:#000;overflow:hidden;font-family:system-ui,sans-serif;}
body{display:flex;flex-direction:column;width:100vw;height:100vh;height:100dvh;position:relative;}
#stage{flex:1 1 auto;position:relative;background:#000;touch-action:none;overflow:hidden;min-height:0;}
#screen{width:100%;height:100%;object-fit:contain;display:block;}
#screenVideo{width:100%;height:100%;object-fit:contain;display:block;background:#000;}
#dot{position:absolute;width:32px;height:32px;background:url(/k03.png) no-repeat center/contain;transform:translate(-50%,-50%);pointer-events:none;display:none;}
#bar{flex:0 0 auto;background:#1a1a1a;display:flex;flex-wrap:wrap;align-items:center;justify-content:center;gap:5px;padding:6px;padding-bottom:calc(6px + env(safe-area-inset-bottom,0px));z-index:10;}
.btn{width:44px;height:44px;border-radius:50%;border:none;background:#333;color:#fff;display:flex;align-items:center;justify-content:center;flex:0 0 auto;cursor:pointer;font-size:20px;line-height:1;}
.btn:active{transform:scale(0.92);}
.btn.on{background:#0a84ff;}
.btn svg{width:22px;height:22px;fill:#fff;}
#pad{position:absolute;bottom:10px;left:50%;transform:translateX(-50%);display:none;flex-direction:column;gap:8px;align-items:center;z-index:9;}
#pad.show{display:flex;}
#arrowgrid{display:grid;grid-template-columns:repeat(3,52px);grid-template-rows:repeat(3,52px);gap:5px;}
#arrowgrid .btn{width:52px;height:52px;}
#arrowgrid .btn svg{width:24px;height:24px;}
#scrollrow{display:flex;gap:20px;padding-top:6px;border-top:1px solid #444;}
#scrollrow .btn{width:52px;height:40px;background:#3a3a5a;font-size:16px;}
#scrollrow .btn:active{background:#4a4a6a;}
#scrollrow .btn svg{width:20px;height:20px;}
#up{grid-column:2;grid-row:1;}#left{grid-column:1;grid-row:2;}#right{grid-column:3;grid-row:2;}#down{grid-column:2;grid-row:3;}
#inp{position:absolute;bottom:10px;left:0;width:100%;background:#222;padding:8px;padding-bottom:calc(8px + env(safe-area-inset-bottom,0px));display:none;flex-direction:column;gap:6px;z-index:9;}
#inp.show{display:flex;}
#ta{width:100%;height:54px;border-radius:8px;border:1px solid #444;background:#111;color:#fff;padding:6px;font-size:15px;resize:none;}
#row{display:flex;justify-content:flex-end;gap:8px;}
.mini{width:44px;height:44px;border-radius:50%;border:none;background:#0a84ff;color:#fff;display:flex;align-items:center;justify-content:center;}
.mini svg{width:22px;height:22px;fill:#fff;}
.mini.warn{background:#e0830a;font-size:22px;}
.mini.warn:active{background:#c9720a;}
a{color:#0a84ff;}
</style>
</head>)HTMLRAW"; page += R"HTMLRAW(
<body>
<div id="stage">
<img id="screen" src="/stream" alt="">
<video id="screenVideo" autoplay muted playsinline style="display:none"></video>
<div id="dot"></div>
<div id="pad">
<div id="arrowgrid">
<button class="btn" id="up"><svg viewBox="0 0 24 24"><path d="M12 4l8 8h-5v8h-6v-8H4z"/></svg></button>
<button class="btn" id="left"><svg viewBox="0 0 24 24"><path d="M4 12l8-8v5h8v6h-8v5z"/></svg></button>
<button class="btn" id="right"><svg viewBox="0 0 24 24"><path d="M20 12l-8 8v-5H4v-6h8V4z"/></svg></button>
<button class="btn" id="down"><svg viewBox="0 0 24 24"><path d="M12 20l-8-8h5V4h6v8h5z"/></svg></button>
</div>
<div id="scrollrow">
<button class="btn" id="sup"><svg viewBox="0 0 24 24"><path d="M12 4l8 8h-5v8h-6v-8H4z"/></svg></button>
<button class="btn" id="sdown"><svg viewBox="0 0 24 24"><path d="M12 20l-8-8h5V4h6v8h5z"/></svg></button>
</div>
</div>
<div id="inp">
<textarea id="ta" placeholder="输入文字后点发送(保存到电脑txt)；或点☢弹窗通知..."></textarea>
<div id="row"><button class="mini warn" id="notify" title="弹窗通知">&#9762;</button><button class="mini" id="send"><svg viewBox="0 0 24 24"><path d="M2 4l20 8-20 8 3-8z"/></svg></button></div>
</div>
</div>
<div id="bar">
<button class="btn" id="b-full"><svg viewBox="0 0 24 24"><path d="M4 4h6v2H6v4H4V4zm10 0h6v6h-2V6h-4V4zM4 14h2v4h4v2H4v-6zm14 0h2v6h-6v-2h4v-4z"/></svg></button>
<button class="btn" id="b-left"><svg viewBox="0 0 24 24"><path d="M5 3l13 6.5-5.5 1.6L10 17 5 3z"/></svg></button>
<button class="btn" id="b-right"><svg viewBox="0 0 24 24"><path d="M5 3l13 6.5-5.5 1.6L10 17 5 3z"/><rect x="13" y="14" width="9" height="8" rx="1.5"/></svg></button>
<button class="btn" id="b-arrow"><svg viewBox="0 0 24 24"><path d="M12 2l2.5 2.5v3.5h3.5L21 11l-3 3h-3.5v3.5L12 20l-2.5-2.5V14H6L3 11l3-3h3.5V4.5z"/></svg></button>
<button class="btn" id="b-copy">&#128196;</button>
<button class="btn" id="b-paste">&#128203;</button>
<button class="btn" id="b-hold">&#128522;</button>
<button class="btn" id="b-audio">&#128266;</button>
<button class="btn" id="b-input"><svg viewBox="0 0 24 24"><path d="M2 6h20v12H2V6zm2 2v8h16V8H4zm2 1h2v2H6V9zm3 0h2v2H9V9zm3 0h2v2h-2V9zm3 0h2v2h-2V9zM6 12h12v2H6v-2z"/></svg></button>
<button class="btn" id="b-back"><svg viewBox="0 0 24 24"><path d="M9 5h11a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H9l-7-7 7-7zm3.2 3.5L11 10.3 13.2 12.5 11 14.7l1.2 1.3 3.3-3.3-3.3-3.2z"/></svg></button>
<button class="btn" id="b-enter">&#9166;</button>
<button class="btn" id="b-restart"><svg viewBox="0 0 24 24"><path d="M17 6.3A7 7 0 1 0 19 12h2a9 9 0 1 1-2.6-6.4L21 4v6h-6l2-3.7z"/></svg></button>
    </div>)HTMLRAW"; page += R"HTMLRAW(
<script>
)HTMLRAW";
    // ⟳ 按钮跳转目标端口: 与 baiqin_config.ini [Control] Port 保持一致(缺省 7299)
    page += "var MASTER2_PORT=" + std::to_string(baiqin_Master2Port()) + ";\n";
    page += R"HTMLRAW(
var scr=document.getElementById('screen'),vEl=document.getElementById('screenVideo'),dot=document.getElementById('dot'),stage=document.getElementById('stage');
var view=scr;
var sw=0,sh=0,ds=8;
fetch('/info').then(function(r){return r.text();}).then(function(s){var a=s.split(',');sw=+a[0]||0;sh=+a[1]||0;ds=+a[2]||8;dot.style.width=ds+'px';dot.style.height=ds+'px';}).catch(function(){});
function post(u,d){return fetch(u,{method:'POST',body:d,cache:'no-store'});}
function imgRect(){
  var r=view.getBoundingClientRect();
  var cw=r.width,ch=r.height,ca=cw/ch,ia=sw/sh,dw,dh,ox,oy;
  if(ia>ca){dw=cw;dh=cw/ia;ox=0;oy=(ch-dh)/2;}else{dh=ch;dw=ch*ia;oy=0;ox=(cw-dw)/2;}
  return {left:r.left+ox,top:r.top+oy,w:dw,h:dh};
}
function moveAt(cx,cy){
  if(sw<=0)return;
  var ir=imgRect();
  if(cx<ir.left||cx>ir.left+ir.w||cy<ir.top||cy>ir.top+ir.h)return;
  var x=Math.round((cx-ir.left)/ir.w*sw);
  var y=Math.round((cy-ir.top)/ir.h*sh);
  if(x<0)x=0;if(y<0)y=0;if(x>sw)x=sw;if(y>sh)y=sh;
  post('/move',x+','+y);
}
stage.addEventListener('touchstart',function(e){if(inUIPanel(e))return;e.preventDefault();if(e.target!==scr&&e.target!==vEl&&e.target!==stage)return;var t=e.touches[0];moveAt(t.clientX,t.clientY);},{passive:false});
stage.addEventListener('touchmove',function(e){if(inUIPanel(e))return;e.preventDefault();if(e.target!==scr&&e.target!==vEl&&e.target!==stage)return;var t=e.touches[0];moveAt(t.clientX,t.clientY);},{passive:false});
// 光标轮询:隐藏暂停 / 失败降频 / 成功恢复(替代原固定 100ms setInterval)
var curTimer=null,curMs=100,curFail=0;
function pollCursor(){
  if(document.hidden)return;
  fetch('/cursor',{cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    curFail=0;if(curMs>100){curMs=100;}
    if(sw>0){var p=s.split(',');var ir=imgRect();var x=ir.left+(+p[0])/sw*ir.w;var y=ir.top+(+p[1])/sh*ir.h;dot.style.left=x+'px';dot.style.top=y+'px';dot.style.display='block';}
  }).catch(function(){curFail++;if(curMs<2000){curMs=Math.min(2000,100*(1<<Math.min(curFail,4)));}});
}
function schedCursor(){
  if(curTimer){clearTimeout(curTimer);curTimer=null;}
  if(document.hidden)return;
  curTimer=setTimeout(function(){pollCursor();schedCursor();},curMs);
}
document.addEventListener('visibilitychange',function(){if(document.hidden){if(curTimer){clearTimeout(curTimer);curTimer=null;}}else{schedCursor();}});
schedCursor();
document.getElementById('b-full').onclick=function(){if(!document.fullscreenElement){document.documentElement.requestFullscreen&&document.documentElement.requestFullscreen();}else{document.exitFullscreen&&document.exitFullscreen();}};
// ===== 视频通道: H.264 fMP4/MSE 优先, 失败/卡顿回退 MJPEG =====
var streamMode=2, videoReady=false, videoFallback=false;
var ms=null, sbuf=null, videoReader=null, videoAbort=null;
var jpegFail=0, reconnectDelay=1000, stallTimer=0, lastVideoTime=-1, stallCheckTimer=null;

function stopVideoChannel(){
  if(videoAbort){try{videoAbort.abort();}catch(e){}videoAbort=null;}
  if(videoReader){try{videoReader.cancel();}catch(e){}videoReader=null;}
  if(ms){try{if(sbuf&&ms.sourceBuffers&&ms.sourceBuffers.length)ms.removeSourceBuffer(sbuf);}catch(e){}try{if(ms.readyState==='open')ms.endOfStream();}catch(e){}ms=null;}
  sbuf=null;
  if(stallCheckTimer){clearInterval(stallCheckTimer);stallCheckTimer=null;}
}
function showJpeg(){
  stopVideoChannel();
  view=scr;
  vEl.style.display='none';
  scr.style.display='block';
  if(!scr.src||scr.src.indexOf('/stream')<0){scr.src='/stream';}
}
function startJpegChannel(){
  showJpeg();
  scr.onerror=function(){
    jpegFail++;
    var d=Math.min(10000,1000*(1<<Math.min(jpegFail,4)));
    setTimeout(function(){scr.src='data:,';setTimeout(function(){scr.src='/stream';},0);},d);
  };
}
function appendChunk(ab){
  if(!sbuf)return;
  if(sbuf.updating){sbuf._pending=sbuf._pending||[];sbuf._pending.push(ab);return;}
  try{sbuf.appendBuffer(ab);}catch(e){}
}
function startVideoChannel(){
  if(!window.MediaSource||!window.MediaSource.isTypeSupported('video/mp4; codecs="avc1.42E01E"')){startJpegChannel();return;}
  stopVideoChannel();
  view=vEl;
  scr.style.display='none';
  vEl.style.display='block';
  ms=new MediaSource();
  vEl.src=URL.createObjectURL(ms);
  ms.addEventListener('sourceopen',function(){
    try{
      sbuf=ms.addSourceBuffer('video/mp4; codecs="avc1.42E01E"');
      sbuf.mode='segments';
      sbuf.addEventListener('updateend',function(){if(sbuf._pending&&sbuf._pending.length){appendChunk(sbuf._pending.shift());}});
    }catch(e){if(!videoReady||streamMode===2)startJpegChannel();return;}
    fetchVideoStream();
    startStallWatch();
  });
  vEl.onerror=function(){if(!videoReady||streamMode===2){startJpegChannel();}else{scheduleVideoReconnect();}};
}
function fetchVideoStream(){
  videoAbort=new AbortController();
  fetch('/video',{signal:videoAbort.signal}).then(function(resp){
    if(!resp.ok){throw new Error('http '+resp.status);}
    videoReader=resp.body.getReader();
    function pump(){
      videoReader.read().then(function(r){
        if(r.done){throw new Error('eos');}
        if(r.value&&r.value.byteLength){
          var ab=r.value.buffer.slice(r.value.byteOffset,r.value.byteOffset+r.value.byteLength);
          appendChunk(ab);
        }
        pump();
      }).catch(function(){onVideoChannelDown();});
    }
    pump();
  }).catch(function(){onVideoChannelDown();});
}
function onVideoChannelDown(){
  if(!videoReady||streamMode===2){startJpegChannel();}else{scheduleVideoReconnect();}
}
function scheduleVideoReconnect(){
  stopVideoChannel();
  reconnectDelay=Math.min(10000,reconnectDelay*1.5);
  setTimeout(startVideoChannel,reconnectDelay);
}
function startStallWatch(){
  lastVideoTime=-1;stallTimer=0;
  stallCheckTimer=setInterval(function(){
    if(vEl.paused||vEl.readyState<2)return;
    if(vEl.currentTime===lastVideoTime){
      stallTimer++;
      if(stallTimer>=3){onVideoChannelDown();}
    }else{stallTimer=0;lastVideoTime=vEl.currentTime;}
  },1000);
}
function refreshMirrorRect(){
  // 仅本机回环自测才上报自身页面视口矩形; 远端连接不上报, 服务端也不遮罩
  var host=location.hostname||'';
  var isLoop=(host==='127.0.0.1'||host==='localhost'||host.indexOf('127.')===0);
  if(!isLoop) return;
  var r=stage.getBoundingClientRect();
  var x=Math.round((window.screenX||window.screenLeft||0)+r.left);
  var y=Math.round((window.screenY||window.screenTop||0)+r.top);
  var w=Math.round(r.width), h=Math.round(r.height);
  if(w<=0||h<=0) return;
  post('/mirrorrect',x+','+y+','+w+','+h);
}
fetch('/streaminfo').then(function(r){return r.json();}).then(function(info){
  streamMode=(info.mode!=null)?info.mode:2;
  videoReady=!!info.videoReady;
  videoFallback=!!info.videoFallback;
  if(info.width)sw=info.width;if(info.height)sh=info.height;
  if(streamMode===0){startJpegChannel();}
  else if(!videoReady){startJpegChannel();}
  else if(streamMode===1){startVideoChannel();}
  else{startVideoChannel();}
}).catch(function(){startJpegChannel();});
setInterval(refreshMirrorRect,2000);
document.getElementById('b-left').onclick=function(){post('/click','left');};
document.getElementById('b-right').onclick=function(){post('/click','right');};
var pad=document.getElementById('pad'),inp=document.getElementById('inp');
pad.addEventListener('touchstart',function(e){e.stopPropagation();},{passive:true});
inp.addEventListener('touchstart',function(e){e.stopPropagation();},{passive:true});
var aon=false;document.getElementById('b-arrow').onclick=function(){aon=!aon;this.classList.toggle('on',aon);pad.classList.toggle('show',aon);if(aon){ion=false;document.getElementById('b-input').classList.remove('on');inp.classList.remove('show');}};
// ⟳ 刷新: 先经服务端检测/拉起 Master2(未运行则自动拉起), 再跳转到 7299 控制台(新窗口)
document.getElementById('b-restart').onclick=function(){
  fetch('/master2ensure',{method:'POST',cache:'no-store'}).then(function(){
    window.open('http://'+location.hostname+':'+MASTER2_PORT+'/','_blank');
  }).catch(function(){
    window.open('http://'+location.hostname+':'+MASTER2_PORT+'/','_blank');
  });
};
var ion=false;document.getElementById('b-input').onclick=function(){ion=!ion;this.classList.toggle('on',ion);inp.classList.toggle('show',ion);if(ion){aon=false;document.getElementById('b-arrow').classList.remove('on');pad.classList.remove('show');}};
document.getElementById('b-back').onclick=function(){post('/key','backspace');};
document.getElementById('b-enter').onclick=function(){post('/key','enter');};
function hold(id,fn){var el=document.getElementById(id),iv=null;function s(e){e.preventDefault();e.stopPropagation();fn();iv=setInterval(fn,110);}function en(){if(iv){clearInterval(iv);iv=null;}}el.addEventListener('touchstart',s,{passive:false});el.addEventListener('touchend',en);el.addEventListener('touchcancel',en);el.addEventListener('mousedown',function(e){e.preventDefault();fn();iv=setInterval(fn,110);});el.addEventListener('mouseup',en);el.addEventListener('mouseleave',en);}
hold('up',function(){post('/key','up');});hold('down',function(){post('/key','down');});hold('left',function(){post('/key','left');});hold('right',function(){post('/key','right');});
hold('sup',function(){post('/scroll','up');});hold('sdown',function(){post('/scroll','down');});
document.getElementById('send').onclick=function(){var v=document.getElementById('ta').value;post('/text',v);};
document.getElementById('notify').onclick=function(){var v=document.getElementById('ta').value;post('/notify',v);};
document.getElementById('b-copy').onclick=function(){post('/copytxt','');};
document.getElementById('b-paste').onclick=function(){post('/pasteclip','');};
document.getElementById('b-hold').onclick=function(){this.classList.toggle('on');post('/holdtoggle','');};
// ===== 鼠标透传(PC物理鼠标) =====
var mouseInStage=false;
var mouseDownInScreen=false; // 记录mousedown是否在投屏画面内发起
stage.addEventListener('mouseenter',function(){mouseInStage=true;});
stage.addEventListener('mouseleave',function(){mouseInStage=false;});
stage.addEventListener('mousemove',function(e){
  if(!mouseInStage)return;
  moveAt(e.clientX,e.clientY);
});
// 检查坐标是否落在实际投屏画面内(排除letterbox黑边)
function inScreenRect(cx,cy){
  if(sw<=0)return false;
  var ir=imgRect();
  return cx>=ir.left&&cx<=ir.left+ir.w&&cy>=ir.top&&cy<=ir.top+ir.h;
}
// 判断事件目标是否在输入面板/触摸面板等UI区域内，是则不拦截
function inUIPanel(e){
  var el=e.target;
  while(el&&el!==stage){
    if(el.id==='inp'||el.id==='pad'||el.tagName==='TEXTAREA'||el.tagName==='INPUT'||el.tagName==='BUTTON'||el.tagName==='SELECT')
      return true;
    el=el.parentElement;
  }
  return false;
}
stage.addEventListener('mousedown',function(e){
  if(inUIPanel(e))return; // 点击输入框等UI元素时不拦截，允许获得焦点
  e.preventDefault(); // 阻止默认行为(防止文字选中/图片拖拽)
  if(!inScreenRect(e.clientX,e.clientY))return; // 超出投屏画面不执行
  if(e.button===0){mouseDownInScreen=true;post('/mousedown','left');}
  else if(e.button===2){mouseDownInScreen=true;post('/mousedown','right');}
});
window.addEventListener('mouseup',function(e){
  // 只有在投屏画面内发起的mousedown才发送mouseup，避免无谓请求
  // 但只要发起过mousedown，无论鼠标当前在哪都必须mouseup，防止被控端按键卡死
  if(!mouseDownInScreen)return;
  mouseDownInScreen=false;
  if(e.button===0)post('/mouseup','left');
  else if(e.button===2)post('/mouseup','right');
});
stage.addEventListener('wheel',function(e){
  if(inUIPanel(e))return; // 在输入面板内允许原生滚动
  e.preventDefault();
  if(!inScreenRect(e.clientX,e.clientY))return; // 超出投屏画面不执行滚轮
  if(e.deltaY<0)post('/scroll','up');
  else post('/scroll','down');
},{passive:false});
stage.addEventListener('contextmenu',function(e){e.preventDefault();});
// ===== 键盘透传(PC物理键盘) =====
var pressedVk=new Set();
// 初始用实时焦点状态，解决页面加载后focus事件未及时触发的问题
var kbFocused=document.hasFocus();
function setKbFocused(v){kbFocused=v;}
window.addEventListener('focus',function(){setKbFocused(true);});
window.addEventListener('blur',function(){
  setKbFocused(false);
  // 失去焦点时释放全部已按下的键，防止被控端卡死
  var arr=Array.from(pressedVk);
  pressedVk.clear();
  for(var i=0;i<arr.length;i++){post('/keyup',String(arr[i]));}
});
// 点击stage区域获得焦点并激活键盘透传(解决点击后键盘不生效)
stage.addEventListener('click',function(e){
  if(inUIPanel(e))return; // 点击输入框等UI元素时不抢占焦点
  setKbFocused(true);window.focus();
});
window.addEventListener('keydown',function(e){
  // 实时检查焦点:不仅依赖事件标志，防止focus事件遗漏导致键盘失效
  if(!kbFocused){
    if(document.hasFocus()){kbFocused=true;}
    else return;
  }
  // 焦点在textarea/input时不转发，留给输入框编辑
  var ae=document.activeElement;
  if(ae&&(ae.tagName==='TEXTAREA'||ae.tagName==='INPUT'||ae.isContentEditable))return;
  var vk=e.keyCode||e.which;
  if(!vk||vk===0)return;
  // 优先用e.repeat判断自动重复(浏览器原生属性更可靠)，fallback到pressedVk
  if(e.repeat||pressedVk.has(vk))return;
  pressedVk.add(vk);
  post('/keydown',String(vk));
});
window.addEventListener('keyup',function(e){
  var vk=e.keyCode||e.which;
  if(!vk||vk===0)return;
  // keyup总是清除pressedVk，即使失焦也要清理(防止pressedVk残留导致后续keydown被误拦)
  pressedVk.delete(vk);
  // 只有当前有焦点时才发送keyup(失焦时blur已统一发送过keyup)
  if(!kbFocused&&!document.hasFocus())return;
  post('/keyup',String(vk));
});
)HTMLRAW"; page += R"HTMLRAW(
// ===== 原有音频播放代码 =====
var audioCtx=null,audioPlaying=false,audioAbort=null,audioNextTime=0;
async function startAudio(){
  if(audioPlaying)return;audioPlaying=true;
  try{
    audioAbort=new AbortController();
    var response=await fetch('/audio',{signal:audioAbort.signal});
    var sr=parseInt(response.headers.get('X-Audio-SampleRate'))||48000;
    if(!audioCtx||audioCtx.sampleRate!==sr){if(audioCtx){audioCtx.close();}audioCtx=new(window.AudioContext||window.webkitAudioContext)({sampleRate:sr});}
    if(audioCtx.state==='suspended'){await audioCtx.resume();}
    var reader=response.body.getReader();
    var accum=new Uint8Array(0);
    var started=false;
    var MIN_SAMPLES=2048;
    // ④ 初始预缓冲提升：开播前囤积≈400ms(原150ms)，开局即有充裕领先量。
    var PREBUFFER_START=Math.floor(sr*0.4);
    // ④ 低水位保护：播放头领先不足 80ms 时先囤积，防缓冲耗尽导致断续。
    var LOW_WATER=0.08;
    // ④ 低水位触发后攒够≈120ms 再排程，一次性重建领先量。
    var REBUILD_TARGET=Math.floor(sr*0.12);
    // ④ 初始领先 250ms(原100ms)，吸收网络抖动。
    audioNextTime=audioCtx.currentTime+0.25;
    while(audioPlaying){
      var r=await reader.read();if(r.done)break;var value=r.value;
      var combined=new Uint8Array(accum.length+value.length);
      combined.set(accum);combined.set(value,accum.length);
      accum=combined;
      var evenLen=accum.length-(accum.length%2);
      if(evenLen<2)continue;
      var numSamples=evenLen/2;
      if(!started){
        if(numSamples<PREBUFFER_START)continue;
        started=true;
      }
      // ④ 低水位等待：领先量不足时继续囤积，避免缓冲区耗尽造成静音断续。
      if(audioNextTime-audioCtx.currentTime<LOW_WATER){
        if(numSamples<REBUILD_TARGET)continue;
      }
      if(numSamples<MIN_SAMPLES)continue;
      var samples=new Int16Array(accum.buffer,0,numSamples);
      var f32=new Float32Array(numSamples);
      for(var i=0;i<numSamples;i++){f32[i]=samples[i]/32768;}
      var buf=audioCtx.createBuffer(1,numSamples,sr);
      buf.copyToChannel(f32,0);
      var src=audioCtx.createBufferSource();src.buffer=buf;src.connect(audioCtx.destination);
      // ④ 落后恢复地板提升至 50ms(原5ms 过小致反复欠载断续)。
      if(audioNextTime<audioCtx.currentTime)audioNextTime=audioCtx.currentTime+0.05;
      src.start(audioNextTime);audioNextTime+=buf.duration;
      accum=accum.slice(evenLen);
    }
  }catch(e){if(e.name!=='AbortError')console.error(e);}
  audioPlaying=false;
}
function stopAudio(){audioPlaying=false;if(audioAbort){audioAbort.abort();audioAbort=null;}}
var audioOn=false;
document.getElementById('b-audio').onclick=async function(){audioOn=!audioOn;this.classList.toggle('on',audioOn);if(audioOn){if(!audioCtx){audioCtx=new(window.AudioContext||window.webkitAudioContext)();}if(audioCtx.state==='suspended'){try{await audioCtx.resume();}catch(e){}}startAudio();}else stopAudio();};
</script>
</body>
</html>)HTMLRAW";
    return page;
}
// ============================================================================
// [14]  / Settings Page
// ============================================================================
std::string baiqin_SettingsPage() {
    int ipLen = WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), NULL, 0, NULL, NULL);
    std::string ip(ipLen > 0 ? ipLen : 0, '\0');
    if (ipLen > 0) WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), &ip[0], ipLen, NULL, NULL);
    std::wstring wsn = g_baiqin_Cfg.siteName;
    if (wsn.empty()) wsn = L"LAN Remote Control";
    int snLen = WideCharToMultiByte(CP_UTF8, 0, wsn.c_str(), (int)wsn.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(snLen > 0 ? snLen : 0, '\0');
    if (snLen > 0) WideCharToMultiByte(CP_UTF8, 0, wsn.c_str(), (int)wsn.size(), &siteNameUtf8[0], snLen, NULL, NULL);
    int mcLen = WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.mirrorMaskColor.c_str(), (int)g_baiqin_Cfg.mirrorMaskColor.size(), NULL, 0, NULL, NULL);
    std::string maskColorUtf8(mcLen > 0 ? mcLen : 0, '\0');
    if (mcLen > 0) WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.mirrorMaskColor.c_str(), (int)g_baiqin_Cfg.mirrorMaskColor.size(), &maskColorUtf8[0], mcLen, NULL, NULL);
    std::ostringstream h;
    h << "<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
        << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        << "<title>Settings</title>"
        << "<link rel='icon' href='/favicon.ico?v=2' type='image/x-icon'>"
        << "<style>body{font-family:system-ui;background:#111;color:#eee;"
        << "max-width:420px;margin:40px auto;padding:16px;}input{width:100%;padding:10px;margin:8px 0;"
        << "border-radius:8px;border:1px solid #444;background:#222;color:#fff;font-size:16px;box-sizing:border-box;}"
        << "button{padding:12px 18px;border:none;border-radius:8px;background:#0a84ff;color:#fff;font-size:16px;}"
        << "a{color:#0a84ff;}</style></head><body>"
        << "<h2>Settings</h2><form method='post' action='/settings'>"
        << "<label>Site Name:</label><input name='sitename' value='" << siteNameUtf8 << "'>"
        << "<label>Listen IP:</label><input name='ip' value='" << ip << "'>"
        << "<label>Port:</label><input name='port' value='" << g_baiqin_Cfg.port << "'>"
        << "<label>File Share Port:</label><input name='fileshareport' value='" << g_baiqin_Cfg.filesharePort << "'>"
        << "<label>Process Mgmt Port:</label><input name='procmgmtport' value='" << g_baiqin_Cfg.processMgmtPort << "'>"
        << "<label>Arrow Step (px):</label><input name='arrowstep' value='" << g_baiqin_Cfg.arrowStep << "'>"
        << "<label>Scroll Step (lines):</label><input name='scrollstep' value='" << g_baiqin_Cfg.scrollStep << "'>"
        << "<label>Cursor Dot Size (px):</label><input name='dotsize' value='" << g_baiqin_Cfg.dotSize << "'>"
        << "<label>JPEG Quality (1-100):</label><input name='jpegquality' value='" << g_baiqin_Cfg.jpegQuality << "'>"
        << "<label>Frame Interval (ms):</label><input name='frameinterval' value='" << g_baiqin_Cfg.frameIntervalMs << "'>"
        << "<label>Video Mode:</label><select name='videomode'>"
        << "<option value='0'" << (g_baiqin_Cfg.videoMode == 0 ? " selected" : "") << ">JPEG 仅刷新</option>"
        << "<option value='1'" << (g_baiqin_Cfg.videoMode == 1 ? " selected" : "") << ">H.264 连续视频</option>"
        << "<option value='2'" << (g_baiqin_Cfg.videoMode == 2 ? " selected" : "") << ">混合 (H.264 优先, 失败回退 JPEG)</option>"
        << "</select>"
        << "<label>Video FPS:</label><input name='videofps' value='" << g_baiqin_Cfg.videoFps << "'>"
        << "<label>Video Bitrate (kbps):</label><input name='videobitrate' value='" << g_baiqin_Cfg.videoBitrateKbps << "'>"
        << "<label>Video Min FPS:</label><input name='videominfps' value='" << g_baiqin_Cfg.videoMinFps << "'>"
        << "<label>Video Max FPS:</label><input name='videomaxfps' value='" << g_baiqin_Cfg.videoMaxFps << "'>"
        << "<label>Keyframe Interval (sec):</label><input name='keyframeinterval' value='" << g_baiqin_Cfg.keyFrameIntervalSec << "'>"
        << "<label>Video Scale (50-100%):</label><input name='videoscale' value='" << g_baiqin_Cfg.videoScale << "'>"
        << "<label>Mask Self Window (mirror):</label><select name='mirrorexclude'>"
        << "<option value='1'" << (g_baiqin_Cfg.mirrorExcludeSelf == 1 ? " selected" : "") << ">开启遮罩</option>"
        << "<option value='0'" << (g_baiqin_Cfg.mirrorExcludeSelf == 0 ? " selected" : "") << ">关闭</option>"
        << "</select>"
        << "<label>Mask Color (RRGGBB):</label><input name='mirrorcolor' value='" << maskColorUtf8 << "'>"
        << "<button type='submit'>Save</button></form>"
        << "<p>Restart required after saving.</p>"
        << "<p><a href='/'>Back to Control</a> &nbsp; <a href='#' id='rs'>Restart Now</a></p>"
        << "<script>document.getElementById('rs').onclick=function(e){e.preventDefault();"
        << "fetch('/restart',{method:'POST'});};</script>"
        << "</body></html>";
    return h.str();
}
// ============================================================================
// [15] HTTP  / HTTP Helpers
// ============================================================================
bool baiqin_SendAll(SOCKET s, const char* buf, int len) {
    int total = 0;
    while (total < len) {
        int n = send(s, buf + total, len - total, 0);
        if (n <= 0) return false;
        total += n;
    }

    return true;
}

//  发送 chunked 编码数据块: <hexlen>\r\n<data>\r\n
bool baiqin_SendChunked(SOCKET s, const void* buf, int len) {
    char hdr[32];
    int hlen = wsprintfA(hdr, "%X\r\n", len);
    if (!baiqin_SendAll(s, hdr, hlen)) return false;
    if (len > 0 && !baiqin_SendAll(s, (const char*)buf, len)) return false;
    if (!baiqin_SendAll(s, "\r\n", 2)) return false;
    return true;
}

// :keepAlive=true  keep-alive (), close
void baiqin_Respond(SOCKET s, int code, const char* ct, const std::string& body, bool keepAlive) {
    const char* reason = "OK";
    if (code == 400) reason = "Bad Request";
    else if (code == 404) reason = "Not Found";
    else if (code == 500) reason = "Internal Server Error";
    else if (code == 503) reason = "Service Unavailable";
    std::ostringstream h;
    h << "HTTP/1.1 " << code << " " << reason << "\r\n"
        << "Content-Type: " << ct << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n";
    if (keepAlive) h << "Connection: keep-alive\r\nKeep-Alive: timeout=8\r\n";
    else           h << "Connection: close\r\n";
    h << "\r\n";
    std::string head = h.str();
    baiqin_SendAll(s, head.c_str(), (int)head.size());
    baiqin_SendAll(s, body.c_str(), (int)body.size());
}
//  HTTP ( Content-Length  body) keep-alive  socket
// SO_RCVTIMEO 
std::string baiqin_ReadRequest(SOCKET s) {
    std::string req;
    char buf[2048];
    while (true) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, n);
        size_t h = req.find("\r\n\r\n");
        if (h != std::string::npos) {
            //  Content-Length
            std::string lower = req;
            size_t headEnd = h;
            for (size_t i = 0; i < headEnd; ++i) {
                char c = lower[i];
                if (c >= 'A' && c <= 'Z') lower[i] = (char)(c + 32);
            }
            size_t clpos = lower.find("content-length:");
            if (clpos != std::string::npos && clpos < headEnd) {
                int cl = atoi(req.c_str() + clpos + 15);
                if (cl < 0) cl = 0;
                size_t bodyStart = h + 4;
                if ((int)(req.size() - bodyStart) < cl) continue;
            }
            break;
        }
        if (req.size() > (1 << 20)) break;
    }
    return req;
}
std::string baiqin_UrlDecode(const std::string& s) {
    std::string o; o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '+') o += ' ';
        else if (c == '%' && i + 2 < s.size()) {
            auto hx = [](char ch)->int { return (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : 0; };
            o += (char)((hx(s[i + 1]) << 4) | hx(s[i + 2]));
            i += 2;
        }
        else o += c;
    }
    return o;
}
// (Connection: close  HTTP/1.0  close)
bool baiqin_ReqWantClose(const std::string& req) {
    size_t headEnd = req.find("\r\n\r\n");
    if (headEnd == std::string::npos) headEnd = req.size();
    std::string lower;
    lower.resize(headEnd);
    for (size_t i = 0; i < headEnd; ++i) {
        char c = req[i];
        lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    size_t pos = lower.find("connection:");
    if (pos != std::string::npos) {
        size_t v = pos + 11;
        while (v < headEnd && (lower[v] == ' ' || lower[v] == '\t')) v++;
        if (v + 5 <= headEnd && lower.compare(v, 5, "close") == 0) return true;
        return false;
    }
    //  Connection :HTTP/1.1  keep-alive;HTTP/1.0  close
    // () "HTTP/" 
    size_t firstEOL = req.find("\r\n");
    size_t hpos = req.find("HTTP/");
    if (hpos != std::string::npos && (firstEOL == std::string::npos || hpos < firstEOL) &&
        hpos + 7 <= req.size()) {
        if (req[hpos + 5] == '1' && req[hpos + 6] == '.' && req[hpos + 7] == '0') return true;
    }
    return false;
}
// ============================================================================
// [16]  / Favicon Serving (k01.ico base64)
// ============================================================================
std::vector<BYTE> baiqin_GenerateDefaultIcon() {
    const int W = 16, H = 16;
    const DWORD pixelSize = (DWORD)(W * H * 4);
    const DWORD maskSize  = (DWORD)(W * H / 8);
    const DWORD bmpHeader = 40;
    const DWORD imgData   = bmpHeader + pixelSize + maskSize;
    const DWORD totalSize = 6 + 16 + imgData;
    std::vector<BYTE> ico(totalSize, 0);
    ico[2] = 1;
    ico[4] = 1;
    ico[6]  = (BYTE)W;
    ico[7]  = (BYTE)H;
    ico[10] = 1;
    ico[12] = 32;
    ico[14] = (BYTE)(imgData & 0xFF);
    ico[15] = (BYTE)((imgData >> 8) & 0xFF);
    ico[18] = 22;
    ico[22] = 40;
    ico[26] = (BYTE)W;
    ico[30] = (BYTE)(H * 2);
    ico[32] = 1;
    ico[34] = 32;
    ico[38] = (BYTE)(pixelSize & 0xFF);
    ico[39] = (BYTE)((pixelSize >> 8) & 0xFF);
    for (int i = 0; i < W * H; ++i) {
        int off = 62 + i * 4;
        ico[off]     = 0xFF;
        ico[off + 1] = 0x84;
        ico[off + 2] = 0x0A;
        ico[off + 3] = 0xFF;
    }
    return ico;
}
bool baiqin_TryReadIcoFile(SOCKET s, bool keepAlive) {
    std::vector<std::wstring> candidates;
    std::wstring workdir = baiqin_WorkDir();
    std::wstring cfgdir  = baiqin_ConfigBaseDir();
    std::wstring exe = baiqin_ExeDir();
    if (!workdir.empty()) candidates.push_back(workdir + L"k01.ico");
    if (!cfgdir.empty())  candidates.push_back(cfgdir  + L"k01.ico");
    if (!exe.empty()) {
        candidates.push_back(exe + L"k01.ico");
        for (int i = 0; i < 4; ++i) {
            size_t pos = exe.find_last_of(L"\\/", exe.size() - 2);
            if (pos == std::string::npos) break;
            exe = exe.substr(0, pos + 1);
            candidates.push_back(exe + L"k01.ico");
        }
    }
    std::string conn = keepAlive ? "Connection: keep-alive\r\nKeep-Alive: timeout=8\r\n" : "Connection: close\r\n";
    for (const auto& path : candidates) {
        BqFSPath fspath = baiqin_FSPath(path);
        std::ifstream ifs(fspath.c_str(), std::ios::binary);
        if (ifs.is_open()) {
            std::string data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            ifs.close();
            if (!data.empty()) {
            std::string head = "HTTP/1.1 200 OK\r\nContent-Type: image/x-icon\r\nContent-Length: "
                + std::to_string(data.size()) + "\r\nConnection: close\r\nCache-Control: public, max-age=86400\r\n\r\n";
                baiqin_SendAll(s, head.c_str(), (int)head.size());
                baiqin_SendAll(s, data.data(), (int)data.size());
                return true;
            }
        }
    }
    return false;
}
void baiqin_ServeFavicon(SOCKET s, bool keepAlive) {
    std::string conn = keepAlive ? "Connection: keep-alive\r\nKeep-Alive: timeout=8\r\n" : "Connection: close\r\n";
    HRSRC hR = FindResourceW(NULL, MAKEINTRESOURCEW(IDR_K01_RCDATA), RT_RCDATA);
    if (hR) {
        HGLOBAL hG = LoadResource(NULL, hR);
        if (hG) {
            DWORD sz = SizeofResource(NULL, hR);
            void* p = LockResource(hG);
            if (p && sz > 0) {
                std::string head = "HTTP/1.1 200 OK\r\nContent-Type: image/x-icon\r\nContent-Length: "
                    + std::to_string(sz) + "\r\n" + conn + "Cache-Control: public, max-age=86400\r\n\r\n";
                baiqin_SendAll(s, head.c_str(), (int)head.size());
                baiqin_SendAll(s, (const char*)p, (int)sz);
                return;
            }
        }
    }
    if (baiqin_TryReadIcoFile(s, keepAlive)) return;
    std::vector<BYTE> defaultIco = baiqin_GenerateDefaultIcon();
    std::string head = "HTTP/1.1 200 OK\r\nContent-Type: image/x-icon\r\nContent-Length: "
        + std::to_string(defaultIco.size()) + "\r\n" + conn + "Cache-Control: public, max-age=86400\r\n\r\n";
    baiqin_SendAll(s, head.c_str(), (int)head.size());
    baiqin_SendAll(s, (const char*)defaultIco.data(), (int)defaultIco.size());
}
// ============================================================================
// [17]  / MJPEG Stream ()
// ============================================================================
//  RAII: +1 -1()
struct BaiqinStreamGuard {
    BaiqinStreamGuard() {
        g_baiqin_StreamClients.fetch_add(1);
        { std::lock_guard<std::mutex> lk(g_baiqin_StreamMtx); }
        g_baiqin_StreamCV.notify_one();
    }
    ~BaiqinStreamGuard() { g_baiqin_StreamClients.fetch_sub(1); }
};
// : GDI
// ()
void baiqin_HandleStream(SOCKET s) {
    BaiqinStreamGuard sguard;   // ()
    const bool lbPeer = baiqin_PeerIsLoopback(s);
    if (lbPeer) g_baiqin_LoopbackClients.fetch_add(1);
    struct LbGuard {
        bool lb;
        ~LbGuard() {
            if (lb) {
                g_baiqin_LoopbackClients.fetch_sub(1);
                if (g_baiqin_LoopbackClients.load() <= 0) baiqin_ClearMirrorRects();
            }
        }
    } lbg{ lbPeer };
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&nodelay, sizeof(nodelay));
    DWORD sd = BAIQIN_STREAM_SENDTO_MS;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&sd, sizeof(sd));
    std::string head =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=baiqinframe\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: keep-alive\r\n\r\n";
    if (!baiqin_SendAll(s, head.c_str(), (int)head.size())) { closesocket(s); return; }
    int interval = g_baiqin_Cfg.frameIntervalMs;
    if (interval < 1) interval = 45;
    auto intervalDur = std::chrono::milliseconds(interval);
    uint64_t lastSeq = 0;
    while (g_baiqin_Running.load()) {
        auto t0 = std::chrono::steady_clock::now();
        std::vector<BYTE> jpg;
        {
            std::unique_lock<std::mutex> lk(g_baiqin_FrameMtx);
            // ( 2 )
            g_baiqin_FrameCV.wait_for(lk, intervalDur * 2, [&]{
                return g_baiqin_FrameSeq != lastSeq || !g_baiqin_Running.load();
            });
            if (!g_baiqin_Running.load()) break;
            if (g_baiqin_FrameSeq == lastSeq) {
                // :()
                if (!g_baiqin_LatestFrame.empty()) jpg = g_baiqin_LatestFrame;
            } else {
                lastSeq = g_baiqin_FrameSeq;
                jpg = g_baiqin_LatestFrame;
            }
        }
        if (!jpg.empty()) {
            std::string frame;
            frame.reserve(128 + jpg.size());
            frame += "--baiqinframe\r\nContent-Type: image/jpeg\r\nContent-Length: ";
            frame += std::to_string(jpg.size());
            frame += "\r\n\r\n";
            frame.append((const char*)jpg.data(), jpg.size());
            frame += "\r\n";
            if (!baiqin_SendAll(s, frame.data(), (int)frame.size())) break;
        }
        //  pacing:
        auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0);
        auto remain = intervalDur - dt;
        if (remain.count() > 0) std::this_thread::sleep_for(remain);
    }
    closesocket(s);
}
// ============================================================================
// [18]  / PCM Audio Stream (WASAPI Loopback -> )
// ============================================================================
void baiqin_HandleAudioStream(SOCKET s) {
    for (int i = 0; i < 30 && !g_baiqin_AudioReady.load() && g_baiqin_Running.load(); i++) {
        Sleep(100);
    }
    if (!g_baiqin_AudioReady.load()) {
        baiqin_Respond(s, 503, "text/plain", "Audio not available", false);
        closesocket(s);
        return;
    }
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&nodelay, sizeof(nodelay));
    //  TCP_QUICKACK ACK (Linux 
    //    Windows  setsockopt  WSAENOPROTOOPT)
    BOOL quickack = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_QUICKACK, (char*)&quickack, sizeof(quickack));
    //  Windows SIO_TCP_SET_ACK_FREQUENCY=1 ACK
    //     ACK(Windows 10 1709+ SDK  SDK )
#ifdef SIO_TCP_SET_ACK_FREQUENCY
    DWORD ackFreq = 1;
    DWORD ioctlReturned = 0;
    WSAIoctl(s, SIO_TCP_SET_ACK_FREQUENCY, &ackFreq, sizeof(ackFreq),
             NULL, 0, &ioctlReturned, NULL, NULL);
#endif
    DWORD sd = BAIQIN_STREAM_SENDTO_MS;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&sd, sizeof(sd));
    int sr = g_baiqin_AudioSampleRate.load();
    std::string head = "HTTP/1.1 200 OK\r\n"
        "Content-Type: audio/pcm\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "X-Audio-SampleRate: " + std::to_string(sr) + "\r\n"
        "X-Audio-Channels: 1\r\n"
        "X-Audio-BitsPerSample: 16\r\n"
        "Transfer-Encoding: chunked\r\n\r\n";
    if (!baiqin_SendAll(s, head.c_str(), (int)head.size())) { closesocket(s); return; }
    uint64_t readPos;
    {
        std::lock_guard<std::mutex> lk(g_baiqin_AudioMtx);
        readPos = g_baiqin_AudioTotalWritten;
    }
    //  (81922048) + 
    //    / MIN_SEND 
    const size_t MIN_SEND = BAIQIN_AUDIO_MIN_SEND;
    const auto   FORCE_FLUSH = std::chrono::milliseconds(BAIQIN_AUDIO_FORCE_FLUSH_MS);
    std::vector<BYTE> sendBuf;
    sendBuf.reserve(65536);
    BYTE readbuf[32768];
    auto lastSend = std::chrono::steady_clock::now();
    while (g_baiqin_Running.load()) {
        size_t n = baiqin_AudioRead(readPos, readbuf, sizeof(readbuf));
        if (n > 0) sendBuf.insert(sendBuf.end(), readbuf, readbuf + n);
        auto now = std::chrono::steady_clock::now();
        //  MIN_SEND 
        bool forceFlush = !sendBuf.empty() &&
            (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastSend) >= FORCE_FLUSH);
        if (sendBuf.size() >= MIN_SEND || forceFlush) {
            if (!baiqin_SendChunked(s, sendBuf.data(), (int)sendBuf.size())) break;
            sendBuf.clear();
            lastSend = now;
        }
        if (n == 0) {
            // wait_for ( std::mutex )
            //  15ms
            {
                std::unique_lock<std::mutex> lk(g_baiqin_AudioMtx);
                g_baiqin_AudioCV.wait_for(lk, std::chrono::milliseconds(BAIQIN_AUDIO_WAIT_MS), [&]{
                    return g_baiqin_AudioTotalWritten > readPos || !g_baiqin_Running.load();
                });
            }
            if (!g_baiqin_Running.load()) break;
        }
    }
    baiqin_SendAll(s, "0\r\n\r\n", 5);
    closesocket(s);
}
// ============================================================================
// [19]  / Program Restart ( lock )
// ============================================================================
void baiqin_Restart() {
    if (g_baiqin_MouseHolding.load()) {
        INPUT in = {};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &in, sizeof(INPUT));
        g_baiqin_MouseHolding.store(false);
    }
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t sysDir[MAX_PATH] = { 0 };
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring cmdPath = std::wstring(sysDir) + L"\\cmd.exe";
    std::wstring cmd = L"/c timeout /t 2 >nul & start \"\" \"" + std::wstring(exe) + L"\"";
    STARTUPINFOW si = {}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    CreateProcessW(cmdPath.c_str(), (LPWSTR)cmd.c_str(), NULL, NULL, FALSE,
        CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (pi.hProcess) CloseHandle(pi.hProcess);
    if (pi.hThread)  CloseHandle(pi.hThread);
    g_baiqin_Running.store(false);
}
// ============================================================================
// [19.5]   / RunExe via DLL ()
// ============================================================================
//  :,!
//    RunExeHelper.dll ,DLL
//   DLL///Init,,DISABLED,
//   ////
//   :HMODULEOS;;
//   std::mutex;std::wstring

//  RunExeHelper.dll: /runexe 
// : ->  -> EXE(k01.ico)
// : + g_baiqin_RunExeDllTried ,LoadLibrary
bool baiqin_LoadRunExeDll() {
    // :
    if (g_baiqin_RunExeDllTried.load()) return g_baiqin_RunExeAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_RunExeLoadMtx);
    // :()
    if (g_baiqin_RunExeDllTried.load()) return g_baiqin_RunExeAvailable.load();
    g_baiqin_RunExeDllTried.store(true);

    // DLL
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"RunExeHelper.dll";
        g_baiqin_RunExeDll = LoadLibraryW(path.c_str());
        if (g_baiqin_RunExeDll) break;
    }
    if (!g_baiqin_RunExeDll) {
        g_baiqin_RunExeAvailable.store(false);
        return false;
    }
    // 4,DLL
    g_baiqin_pfnRunExe_Init     = (PFN_RunExe_Init)GetProcAddress(g_baiqin_RunExeDll, "RunExe_Init");
    g_baiqin_pfnRunExe_GetCount = (PFN_RunExe_GetCount)GetProcAddress(g_baiqin_RunExeDll, "RunExe_GetCount");
    g_baiqin_pfnRunExe_GetItem  = (PFN_RunExe_GetItem)GetProcAddress(g_baiqin_RunExeDll, "RunExe_GetItem");
    g_baiqin_pfnRunExe_Execute  = (PFN_RunExe_Execute)GetProcAddress(g_baiqin_RunExeDll, "RunExe_Execute");
    g_baiqin_pfnRunExe_RunByName = (PFN_RunExe_RunByName)GetProcAddress(g_baiqin_RunExeDll, "RunExe_RunByName");
    g_baiqin_pfnRunExe_FullScanRun = (PFN_RunExe_FullScanRun)GetProcAddress(g_baiqin_RunExeDll, "RunExe_FullScanRun");
    g_baiqin_pfnRunExe_FullScanFindAll = (PFN_RunExe_FullScanFindAll)GetProcAddress(g_baiqin_RunExeDll, "RunExe_FullScanFindAll");
    g_baiqin_pfnRunExe_ExecuteByPath = (PFN_RunExe_ExecuteByPath)GetProcAddress(g_baiqin_RunExeDll, "RunExe_ExecuteByPath");
    g_baiqin_pfnRunExe_WhitelistFindAll = (PFN_RunExe_WhitelistFindAll)GetProcAddress(g_baiqin_RunExeDll, "RunExe_WhitelistFindAll");
    g_baiqin_pfnRunExe_CancelScan = (PFN_RunExe_CancelScan)GetProcAddress(g_baiqin_RunExeDll, "RunExe_CancelScan");
    if (!g_baiqin_pfnRunExe_Init || !g_baiqin_pfnRunExe_GetCount ||
        !g_baiqin_pfnRunExe_GetItem || !g_baiqin_pfnRunExe_Execute ||
        !g_baiqin_pfnRunExe_RunByName || !g_baiqin_pfnRunExe_FullScanRun ||
        !g_baiqin_pfnRunExe_FullScanFindAll || !g_baiqin_pfnRunExe_ExecuteByPath ||
        !g_baiqin_pfnRunExe_WhitelistFindAll) {
        FreeLibrary(g_baiqin_RunExeDll);
        g_baiqin_RunExeDll = NULL;
        g_baiqin_pfnRunExe_Init = NULL;
        g_baiqin_pfnRunExe_GetCount = NULL;
        g_baiqin_pfnRunExe_GetItem = NULL;
        g_baiqin_pfnRunExe_Execute = NULL;
        g_baiqin_pfnRunExe_RunByName = NULL;
        g_baiqin_pfnRunExe_FullScanRun = NULL;
        g_baiqin_pfnRunExe_FullScanFindAll = NULL;
        g_baiqin_pfnRunExe_ExecuteByPath = NULL;
        g_baiqin_pfnRunExe_WhitelistFindAll = NULL;
        g_baiqin_pfnRunExe_CancelScan = NULL;
        g_baiqin_RunExeAvailable.store(false);
        return false;
    }
    // DLL(,DLL runexe_config.ini )
    std::wstring cfgDir = baiqin_ConfigBaseDir();
    if (!g_baiqin_pfnRunExe_Init(cfgDir.c_str())) {
        FreeLibrary(g_baiqin_RunExeDll);
        g_baiqin_RunExeDll = NULL;
        g_baiqin_pfnRunExe_Init = NULL;
        g_baiqin_pfnRunExe_GetCount = NULL;
        g_baiqin_pfnRunExe_GetItem = NULL;
        g_baiqin_pfnRunExe_Execute = NULL;
        g_baiqin_pfnRunExe_RunByName = NULL;
        g_baiqin_pfnRunExe_FullScanRun = NULL;
        g_baiqin_pfnRunExe_FullScanFindAll = NULL;
        g_baiqin_pfnRunExe_ExecuteByPath = NULL;
        g_baiqin_pfnRunExe_WhitelistFindAll = NULL;
        g_baiqin_pfnRunExe_CancelScan = NULL;
        g_baiqin_RunExeAvailable.store(false);
        return false;
    }
    g_baiqin_RunExeAvailable.store(true);
    return true;
}

// ============================================================================
// 😃 ProcessKillHelper.dll: /killproc 
// ============================================================================
//  : ->  ->  EXE (.exe)
//  : + g_baiqin_KillProcDllTried ,LoadLibrary
//  :DLL,  /killproc DISABLED,  (//)
bool baiqin_LoadKillProcDll() {
    // :
    if (g_baiqin_KillProcDllTried.load()) return g_baiqin_KillProcAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_KillProcLoadMtx);
    // :()
    if (g_baiqin_KillProcDllTried.load()) return g_baiqin_KillProcAvailable.load();
    g_baiqin_KillProcDllTried.store(true);
    // DLL
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"ProcessKillHelper.dll";
        g_baiqin_KillProcDll = LoadLibraryW(path.c_str());
        if (g_baiqin_KillProcDll) break;
    }
    if (!g_baiqin_KillProcDll) {
        g_baiqin_KillProcAvailable.store(false);
        return false;
    }
    g_baiqin_pfnKillProc_Init = (PFN_KillProc_Init)GetProcAddress(g_baiqin_KillProcDll, "KillProc_Init");
    g_baiqin_pfnKillProc_KillByName = (PFN_KillProc_KillByName)GetProcAddress(g_baiqin_KillProcDll, "KillProc_KillByName");
    if (!g_baiqin_pfnKillProc_Init || !g_baiqin_pfnKillProc_KillByName) {
        FreeLibrary(g_baiqin_KillProcDll);
        g_baiqin_KillProcDll = NULL;
        g_baiqin_pfnKillProc_Init = NULL;
        g_baiqin_pfnKillProc_KillByName = NULL;
        g_baiqin_KillProcAvailable.store(false);
        return false;
    }
    // DLL()
    std::wstring cfgDir = baiqin_ConfigBaseDir();
    if (!g_baiqin_pfnKillProc_Init(cfgDir.c_str())) {
        FreeLibrary(g_baiqin_KillProcDll);
        g_baiqin_KillProcDll = NULL;
        g_baiqin_pfnKillProc_Init = NULL;
        g_baiqin_pfnKillProc_KillByName = NULL;
        g_baiqin_KillProcAvailable.store(false);
        return false;
    }
    g_baiqin_KillProcAvailable.store(true);
    return true;
}

// ============================================================================
// ⌘ BaiqinLANCommand.dll 加载(惰性, 缺失则CMD按钮置灰)
// ============================================================================
bool baiqin_LoadCmdDll() {
    if (g_baiqin_CmdDllTried.load()) return g_baiqin_CmdAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_CmdLoadMtx);
    if (g_baiqin_CmdDllTried.load()) return g_baiqin_CmdAvailable.load();
    g_baiqin_CmdDllTried.store(true);
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"BaiqinLANCommand.dll";
        g_baiqin_CmdDll = LoadLibraryW(path.c_str());
        if (g_baiqin_CmdDll) break;
    }
    if (!g_baiqin_CmdDll) { g_baiqin_CmdAvailable.store(false); return false; }
    g_baiqin_pfnCmd_Init = (PFN_Cmd_Init)GetProcAddress(g_baiqin_CmdDll, "Command_Init");
    g_baiqin_pfnCmd_Exec = (PFN_Cmd_Exec)GetProcAddress(g_baiqin_CmdDll, "Command_Execute");
    if (!g_baiqin_pfnCmd_Init || !g_baiqin_pfnCmd_Exec) {
        FreeLibrary(g_baiqin_CmdDll); g_baiqin_CmdDll=NULL;
        g_baiqin_pfnCmd_Init=NULL; g_baiqin_pfnCmd_Exec=NULL;
        g_baiqin_CmdAvailable.store(false); return false;
    }
    if (!g_baiqin_pfnCmd_Init(baiqin_ConfigBaseDir().c_str())) {
        FreeLibrary(g_baiqin_CmdDll); g_baiqin_CmdDll=NULL;
        g_baiqin_pfnCmd_Init=NULL; g_baiqin_pfnCmd_Exec=NULL;
        g_baiqin_CmdAvailable.store(false); return false;
    }
    g_baiqin_CmdAvailable.store(true);
    return true;
}

std::string baiqin_CmdStatus() {
    return baiqin_LoadCmdDll() ? "1" : "0";
}

std::string baiqin_CmdExec(const std::string& cmdUtf8) {
    if (!baiqin_LoadCmdDll()) return "ERROR: 功能未启用(BaiqinLANCommand.dll缺失)";
    if (cmdUtf8.empty()) return "ERROR: 命令为空";
    char out[16384] = {0};
    int n = g_baiqin_pfnCmd_Exec(cmdUtf8.c_str(), out, sizeof(out));
    if (n < 0) return "ERROR: 执行失败";
    return std::string(out, n);
}

// ============================================================================
// 🧭 BaiqinMenuNavLoader.dll 加载(惰性, 缺失则⋮按钮回退传统下拉菜单)
//   - 不开放新端口, /MenuNav 复用主远控端口(同端口不同路径)
//   - DLL 提供菜单导航子站 HTML, 含返回按钮 + 各功能入口卡片
// ============================================================================
bool baiqin_LoadMenuNavDll() {
    if (g_baiqin_MenuNavDllTried.load()) return g_baiqin_MenuNavAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_MenuNavLoadMtx);
    if (g_baiqin_MenuNavDllTried.load()) return g_baiqin_MenuNavAvailable.load();
    g_baiqin_MenuNavDllTried.store(true);
    // DLL (3)
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"BaiqinMenuNavLoader.dll";
        g_baiqin_MenuNavDll = LoadLibraryW(path.c_str());
        if (g_baiqin_MenuNavDll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_MenuNavDll) {
        // 记录 DLL 加载失败日志(路径+错误码), 便于排查
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "MenuNav DLL加载失败: path=%s err=%lu", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_MenuNavAvailable.store(false); return false;
    }
    g_baiqin_pfnMenuNav_Init    = (PFN_MenuNav_Init)GetProcAddress(g_baiqin_MenuNavDll, "MenuNav_Init");
    g_baiqin_pfnMenuNav_GetPage = (PFN_MenuNav_GetPage)GetProcAddress(g_baiqin_MenuNavDll, "MenuNav_GetPage");
    if (!g_baiqin_pfnMenuNav_Init || !g_baiqin_pfnMenuNav_GetPage) {
        BqLog_Write("MenuNav DLL导出函数缺失: MenuNav_Init/MenuNav_GetPage");
        FreeLibrary(g_baiqin_MenuNavDll); g_baiqin_MenuNavDll = NULL;
        g_baiqin_pfnMenuNav_Init = NULL; g_baiqin_pfnMenuNav_GetPage = NULL;
        g_baiqin_MenuNavAvailable.store(false); return false;
    }
    if (!g_baiqin_pfnMenuNav_Init(baiqin_ConfigBaseDir().c_str())) {
        BqLog_Write("MenuNav DLL初始化失败: MenuNav_Init 返回 FALSE");
        FreeLibrary(g_baiqin_MenuNavDll); g_baiqin_MenuNavDll = NULL;
        g_baiqin_pfnMenuNav_Init = NULL; g_baiqin_pfnMenuNav_GetPage = NULL;
        g_baiqin_MenuNavAvailable.store(false); return false;
    }
    g_baiqin_MenuNavAvailable.store(true);
    return true;
}

// ============================================================================
// 🌍 BaiqinRegeditPage.dll 加载(惰性, 缺失则 /BaiqinRegedit 返回兜底提示页)
//   - 不开放新端口, /BaiqinRegedit 复用主远控端口(同端口不同路径)
//   - DLL 提供注册表编辑器子站 HTML + API 处理(枚举/保存/删除)
// ============================================================================
bool baiqin_LoadRegeditDll() {
    if (g_baiqin_RegeditDllTried.load()) return g_baiqin_RegeditAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_RegeditLoadMtx);
    if (g_baiqin_RegeditDllTried.load()) return g_baiqin_RegeditAvailable.load();
    g_baiqin_RegeditDllTried.store(true);
    // DLL 搜索目录 (3 个)
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"BaiqinRegeditPage.dll";
        g_baiqin_RegeditDll = LoadLibraryW(path.c_str());
        if (g_baiqin_RegeditDll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_RegeditDll) {
        // 记录 DLL 加载失败日志(路径+错误码), 便于排查
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "Regedit DLL加载失败: path=%s err=%lu", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_RegeditAvailable.store(false); return false;
    }
    g_baiqin_pfnRegedit_Init    = (PFN_Regedit_Init)GetProcAddress(g_baiqin_RegeditDll, "BaiqinRegedit_Init");
    g_baiqin_pfnRegedit_GetPage = (PFN_Regedit_GetPage)GetProcAddress(g_baiqin_RegeditDll, "BaiqinRegedit_GetPage");
    g_baiqin_pfnRegedit_Api     = (PFN_Regedit_Api)GetProcAddress(g_baiqin_RegeditDll, "BaiqinRegedit_Api");
    if (!g_baiqin_pfnRegedit_Init || !g_baiqin_pfnRegedit_GetPage || !g_baiqin_pfnRegedit_Api) {
        BqLog_Write("Regedit DLL导出函数缺失: BaiqinRegedit_Init/BaiqinRegedit_GetPage/BaiqinRegedit_Api");
        FreeLibrary(g_baiqin_RegeditDll); g_baiqin_RegeditDll = NULL;
        g_baiqin_pfnRegedit_Init = NULL; g_baiqin_pfnRegedit_GetPage = NULL; g_baiqin_pfnRegedit_Api = NULL;
        g_baiqin_RegeditAvailable.store(false); return false;
    }
    if (!g_baiqin_pfnRegedit_Init(baiqin_ConfigBaseDir().c_str())) {
        BqLog_Write("Regedit DLL初始化失败: BaiqinRegedit_Init 返回 FALSE");
        FreeLibrary(g_baiqin_RegeditDll); g_baiqin_RegeditDll = NULL;
        g_baiqin_pfnRegedit_Init = NULL; g_baiqin_pfnRegedit_GetPage = NULL; g_baiqin_pfnRegedit_Api = NULL;
        g_baiqin_RegeditAvailable.store(false); return false;
    }
    g_baiqin_RegeditAvailable.store(true);
    return true;
}

// /baiqinregeditstatus : 注册表编辑器子站可用性 (1=DLL可用, 0=缺失)
std::string baiqin_RegeditStatus() {
    return baiqin_LoadRegeditDll() ? "1" : "0";
}

// /BaiqinRegedit : 注册表编辑器子站 HTML (来自 DLL)
//   - DLL 缺失时返回兜底提示页(含返回按钮), 保证 /BaiqinRegedit 始终可访问
std::string baiqin_RegeditPage() {
    // 站点名转 UTF-8
    std::wstring ws = g_baiqin_Cfg.siteName;
    if (ws.empty()) ws = L"LAN Remote Control";
    int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(ulen > 0 ? ulen : 0, '\0');
    if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &siteNameUtf8[0], ulen, NULL, NULL);

    if (baiqin_LoadRegeditDll() && g_baiqin_pfnRegedit_GetPage) {
        // 注册表编辑器页 HTML 约几十 KB, 留足缓冲
        std::vector<char> buf(131072, 0);
        int n = g_baiqin_pfnRegedit_GetPage(siteNameUtf8.c_str(), buf.data(), (int)buf.size());
        if (n > 0 && n < (int)buf.size()) {
            return std::string(buf.data(), n);
        }
        BqLog_Write("Regedit DLL页面生成失败: BaiqinRegedit_GetPage 返回异常");
    }
    // ---- 兜底页: DLL 缺失时提示放置 BaiqinRegeditPage.dll ----
    std::ostringstream h;
    h << "<!DOCTYPE html><html lang='zh'><head><meta charset='utf-8'>"
      << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      << "<title>" << siteNameUtf8 << " - 注册表编辑器</title>"
      << "<style>body{font-family:system-ui;background:#0f1115;color:#e8e8e8;margin:0}"
      << ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;background:#1a1d24;border-bottom:1px solid #2a2f3a}"
      << ".back{padding:8px 14px;border:none;border-radius:20px;background:#0a84ff;color:#fff;font-size:15px;cursor:pointer}"
      << ".title{font-size:17px;font-weight:600;color:#fff}"
      << ".tip{margin:24px 16px;padding:16px;background:#1f2530;border-radius:12px;font-size:14px;line-height:1.7;color:#cfd6e0}</style></head><body>"
      << "<div class='topbar'>"
      << "<button class='back' onclick=\"history.length>1?history.back():location.href='/';\">← 返回</button>"
      << "<span class='title'>&#127760; 注册表编辑器</span></div>"
      << "<div class='tip'>功能未启用: 缺少 <b>BaiqinRegeditPage.dll</b><br>"
      << "请将 BaiqinRegeditPage.dll 放到主程序目录后重启服务, 即可在本页浏览与修改注册表。</div>"
      << "</body></html>";
    return h.str();
}

// POST /BaiqinRegedit/api : 注册表编辑器 API (表单编码请求体 -> JSON 响应)
//   请求体由 BaiqinRegeditPage.dll 解析: action=list|save|delval|newkey|delkey
std::string baiqin_RegeditApi(const std::string& body) {
    if (!baiqin_LoadRegeditDll() || !g_baiqin_pfnRegedit_Api) {
        return "{\"ok\":0,\"err\":\"功能未启用(BaiqinRegeditPage.dll缺失)\"}";
    }
    if (body.empty()) return "{\"ok\":0,\"err\":\"请求为空\"}";
    // 枚举结果 JSON 可能较大(子项/键值列表), 留足缓冲
    std::vector<char> out(1048576, 0);
    int n = g_baiqin_pfnRegedit_Api(body.c_str(), out.data(), (int)out.size());
    if (n <= 0 || n >= (int)out.size()) {
        return "{\"ok\":0,\"err\":\"注册表操作执行失败\"}";
    }
    return std::string(out.data(), n);
}

// ============================================================================
// ⏱ 倒计时执行脚本子站 DLL (BaiqinCountdownExecutionCommand.dll)
//   - /CountdownExecutionCommand: 选择脚本 + 相对时长倒计时, 到点静默执行一次
//   - 不开放新端口, 复用主远控端口(同端口不同路径)
// ============================================================================
bool baiqin_LoadCountdownDll() {
    if (g_baiqin_CountdownDllTried.load()) return g_baiqin_CountdownAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_CountdownLoadMtx);
    if (g_baiqin_CountdownDllTried.load()) return g_baiqin_CountdownAvailable.load();
    g_baiqin_CountdownDllTried.store(true);
    // DLL 搜索目录 (3 个, 与其他子站一致)
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"BaiqinCountdownExecutionCommand.dll";
        g_baiqin_CountdownDll = LoadLibraryW(path.c_str());
        if (g_baiqin_CountdownDll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_CountdownDll) {
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "Countdown DLL加载失败: path=%s err=%lu", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_CountdownAvailable.store(false); return false;
    }
    g_baiqin_pfnCountdown_Init      = (PFN_Countdown_Init)GetProcAddress(g_baiqin_CountdownDll, "BaiqinCountdown_Init");
    g_baiqin_pfnCountdown_GetPcPage = (PFN_Countdown_GetPcPage)GetProcAddress(g_baiqin_CountdownDll, "BaiqinCountdown_GetPcPage");
    g_baiqin_pfnCountdown_GetMobilePage = (PFN_Countdown_GetMobilePage)GetProcAddress(g_baiqin_CountdownDll, "BaiqinCountdown_GetMobilePage");
    g_baiqin_pfnCountdown_Api       = (PFN_Countdown_Api)GetProcAddress(g_baiqin_CountdownDll, "BaiqinCountdown_Api");
    g_baiqin_pfnCountdown_Shutdown  = (PFN_Countdown_Shutdown)GetProcAddress(g_baiqin_CountdownDll, "BaiqinCountdown_Shutdown");
    g_baiqin_pfnCountdown_PausePersist = (PFN_Countdown_PausePersist)GetProcAddress(g_baiqin_CountdownDll, "BaiqinCountdown_PausePersist");
    if (!g_baiqin_pfnCountdown_Init || !g_baiqin_pfnCountdown_GetPcPage ||
        !g_baiqin_pfnCountdown_GetMobilePage || !g_baiqin_pfnCountdown_Api) {
        BqLog_Write("Countdown DLL导出函数缺失: Init/GetPcPage/GetMobilePage/Api");
        FreeLibrary(g_baiqin_CountdownDll); g_baiqin_CountdownDll = NULL;
        g_baiqin_pfnCountdown_Init = NULL; g_baiqin_pfnCountdown_GetPcPage = NULL;
        g_baiqin_pfnCountdown_GetMobilePage = NULL; g_baiqin_pfnCountdown_Api = NULL;
        g_baiqin_pfnCountdown_Shutdown = NULL; g_baiqin_pfnCountdown_PausePersist = NULL;
        g_baiqin_CountdownAvailable.store(false); return false;
    }
    if (!g_baiqin_pfnCountdown_Init(baiqin_ConfigBaseDir().c_str())) {
        BqLog_Write("Countdown DLL初始化失败: BaiqinCountdown_Init 返回 FALSE");
        FreeLibrary(g_baiqin_CountdownDll); g_baiqin_CountdownDll = NULL;
        g_baiqin_pfnCountdown_Init = NULL; g_baiqin_pfnCountdown_GetPcPage = NULL;
        g_baiqin_pfnCountdown_GetMobilePage = NULL; g_baiqin_pfnCountdown_Api = NULL;
        g_baiqin_pfnCountdown_Shutdown = NULL; g_baiqin_pfnCountdown_PausePersist = NULL;
        g_baiqin_CountdownAvailable.store(false); return false;
    }
    g_baiqin_CountdownAvailable.store(true);
    return true;
}

// /countdownstatus : 倒计时子站可用性 (1=DLL可用, 0=缺失)
std::string baiqin_CountdownStatus() {
    return baiqin_LoadCountdownDll() ? "1" : "0";
}

// /CountdownExecutionCommand : 倒计时执行脚本子站 HTML (来自 DLL)
//   mobile=true 返回移动端卡片页, 否则返回 PC 端表格页; DLL 缺失时返回兜底提示页
std::string baiqin_CountdownPage(bool mobile) {
    std::wstring ws = g_baiqin_Cfg.siteName;
    if (ws.empty()) ws = L"LAN Remote Control";
    int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(ulen > 0 ? ulen : 0, '\0');
    if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &siteNameUtf8[0], ulen, NULL, NULL);

    if (baiqin_LoadCountdownDll()) {
        std::vector<char> buf(131072, 0);
        int n = mobile
            ? g_baiqin_pfnCountdown_GetMobilePage(siteNameUtf8.c_str(), buf.data(), (int)buf.size())
            : g_baiqin_pfnCountdown_GetPcPage(siteNameUtf8.c_str(), buf.data(), (int)buf.size());
        if (n > 0 && n < (int)buf.size()) {
            return std::string(buf.data(), n);
        }
        BqLog_Write("Countdown DLL页面生成失败: GetPage 返回异常");
    }
    // ---- 兜底页: DLL 缺失时提示放置 BaiqinCountdownExecutionCommand.dll ----
    std::ostringstream h;
    h << "<!DOCTYPE html><html lang='zh'><head><meta charset='utf-8'>"
      << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      << "<title>" << siteNameUtf8 << " - 倒计时命令执行</title>"
      << "<style>body{font-family:system-ui;background:#eef1f6;color:#1f2733;margin:0}"
      << ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;background:#fff;border-bottom:1px solid #e2e8f0}"
      << ".back{padding:8px 14px;border:none;border-radius:20px;background:#0a84ff;color:#fff;font-size:15px;cursor:pointer}"
      << ".title{font-size:17px;font-weight:600}"
      << ".tip{margin:24px 16px;padding:16px;background:#fff;border:1px solid #e2e8f0;border-radius:12px;font-size:14px;line-height:1.7;color:#6b7686}</style></head><body>"
      << "<div class='topbar'>"
      << "<button class='back' onclick=\"history.length>1?history.back():location.href='/';\">← 返回</button>"
      << "<span class='title'>⏱ 倒计时命令执行</span></div>"
      << "<div class='tip'>功能未启用: 缺少 <b>BaiqinCountdownExecutionCommand.dll</b><br>"
      << "请将 BaiqinCountdownExecutionCommand.dll 放到主程序目录后重启服务, 即可使用倒计时执行脚本子站。</div>"
      << "</body></html>";
    return h.str();
}

// POST /CountdownExecutionCommand/api : 倒计时 API (表单编码 -> JSON)
//   action=status|start|pause|resume|stop|runNow, 由 DLL 解析处理
std::string baiqin_CountdownApi(const std::string& body) {
    if (!baiqin_LoadCountdownDll() || !g_baiqin_pfnCountdown_Api) {
        return "{\"ok\":0,\"err\":\"功能未启用(BaiqinCountdownExecutionCommand.dll缺失)\"}";
    }
    if (body.empty()) return "{\"ok\":0,\"err\":\"请求为空\"}";
    std::vector<char> out(1048576, 0);
    int n = g_baiqin_pfnCountdown_Api(body.c_str(), out.data(), (int)out.size());
    if (n <= 0 || n >= (int)out.size()) {
        return "{\"ok\":0,\"err\":\"倒计时操作执行失败\"}";
    }
    return std::string(out.data(), n);
}

// 轻量挂起倒计时(供"只关网页、进程不退"的停止事件调用): 暂停并落盘剩余秒,
// 不回收线程; 仅在 DLL 已加载时生效, 未加载则静默跳过。
static void baiqin_CountdownPausePersist() {
    if (g_baiqin_CountdownDll && g_baiqin_pfnCountdown_PausePersist) {
        g_baiqin_pfnCountdown_PausePersist();
    }
}

// ============================================================================
// 🔴 键鼠宏录制回放子站 DLL (BaiqinMacroRecord.dll)
//   - /BaiqinMacroRecord 子网站: 🔴录制 / ⬛停止录制 / ▶️回放 / ⏹️停止回放
//   - 屏幕渲染与音频传输由 DLL 内部调用 BaiqinStreamGuard.dll 完成
//   - 不开放新端口, 复用主远控端口(同端口不同路径)
// ============================================================================
bool baiqin_LoadMacroRecordDll() {
    if (g_baiqin_MacroDllTried.load()) return g_baiqin_MacroAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_MacroLoadMtx);
    if (g_baiqin_MacroDllTried.load()) return g_baiqin_MacroAvailable.load();
    g_baiqin_MacroDllTried.store(true);
    // DLL 搜索目录 (3 个, 与 Regedit 子站一致)
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"BaiqinMacroRecord.dll";
        g_baiqin_MacroDll = LoadLibraryW(path.c_str());
        if (g_baiqin_MacroDll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_MacroDll) {
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "MacroRecord DLL加载失败: path=%s err=%lu (/BaiqinMacroRecord 将返回兜底提示页)", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_MacroAvailable.store(false);
        return false;
    }
    // 解析全部导出函数
    g_baiqin_pfnMacroRecord_Init    = (PFN_MacroRecord_Init)GetProcAddress(g_baiqin_MacroDll, "BaiqinMacroRecord_Init");
    g_baiqin_pfnMacroRecord_GetPage = (PFN_MacroRecord_GetPage)GetProcAddress(g_baiqin_MacroDll, "BaiqinMacroRecord_GetPage");
    g_baiqin_pfnMacroRecord_Api     = (PFN_MacroRecord_Api)GetProcAddress(g_baiqin_MacroDll, "BaiqinMacroRecord_Api");
    g_baiqin_pfnMacroRecord_GetFrame = (PFN_MacroRecord_GetFrame)GetProcAddress(g_baiqin_MacroDll, "BaiqinMacroRecord_GetFrame");
    g_baiqin_pfnMacroRecord_GetAudio = (PFN_MacroRecord_GetAudio)GetProcAddress(g_baiqin_MacroDll, "BaiqinMacroRecord_GetAudio");
    g_baiqin_pfnMacroRecord_GetRate  = (PFN_MacroRecord_GetAudioSampleRate)GetProcAddress(g_baiqin_MacroDll, "BaiqinMacroRecord_GetAudioSampleRate");
    if (!g_baiqin_pfnMacroRecord_Init || !g_baiqin_pfnMacroRecord_GetPage || !g_baiqin_pfnMacroRecord_Api) {
        BqLog_Write("MacroRecord DLL导出函数缺失: BaiqinMacroRecord_Init/GetPage/Api");
        FreeLibrary(g_baiqin_MacroDll);
        g_baiqin_MacroDll = NULL;
        g_baiqin_pfnMacroRecord_Init = NULL; g_baiqin_pfnMacroRecord_GetPage = NULL;
        g_baiqin_pfnMacroRecord_Api = NULL; g_baiqin_pfnMacroRecord_GetFrame = NULL;
        g_baiqin_pfnMacroRecord_GetAudio = NULL; g_baiqin_pfnMacroRecord_GetRate = NULL;
        g_baiqin_MacroAvailable.store(false);
        return false;
    }
    // 初始化: 传入主服务 exe 所在目录 (作为硬盘存储备选根)
    if (!g_baiqin_pfnMacroRecord_Init(baiqin_ExeDir().c_str())) {
        BqLog_Write("MacroRecord DLL初始化失败: BaiqinMacroRecord_Init 返回 FALSE");
        FreeLibrary(g_baiqin_MacroDll);
        g_baiqin_MacroDll = NULL;
        g_baiqin_pfnMacroRecord_Init = NULL; g_baiqin_pfnMacroRecord_GetPage = NULL;
        g_baiqin_pfnMacroRecord_Api = NULL; g_baiqin_pfnMacroRecord_GetFrame = NULL;
        g_baiqin_pfnMacroRecord_GetAudio = NULL; g_baiqin_pfnMacroRecord_GetRate = NULL;
        g_baiqin_MacroAvailable.store(false);
        return false;
    }
    BqLog_Write("MacroRecord DLL加载成功: /BaiqinMacroRecord 键鼠宏子站就绪");
    g_baiqin_MacroAvailable.store(true);
    return true;
}

// GET /baiqinmacrorecordstatus : 1=DLL可用, 0=缺失(返回兜底提示页)
std::string baiqin_MacroRecordStatus() {
    return baiqin_LoadMacroRecordDll() ? "1" : "0";
}

// /BaiqinMacroRecord : 键鼠宏子站 HTML (来自 DLL, 缺失时兜底提示页)
std::string baiqin_MacroRecordPage() {
    // 站点名转 UTF-8
    std::wstring ws = g_baiqin_Cfg.siteName;
    if (ws.empty()) ws = L"LAN Remote Control";
    int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(ulen > 0 ? ulen : 0, '\0');
    if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &siteNameUtf8[0], ulen, NULL, NULL);

    if (baiqin_LoadMacroRecordDll() && g_baiqin_pfnMacroRecord_GetPage) {
        std::vector<char> buf(262144, 0);   // 子站页 HTML 约 30KB, 留足缓冲
        int n = g_baiqin_pfnMacroRecord_GetPage(siteNameUtf8.c_str(), buf.data(), (int)buf.size());
        if (n > 0 && n < (int)buf.size()) {
            return std::string(buf.data(), n);
        }
        BqLog_Write("MacroRecord DLL页面生成失败: BaiqinMacroRecord_GetPage 返回异常");
    }
    // ---- 兜底页: DLL 缺失时提示放置 BaiqinMacroRecord.dll ----
    std::ostringstream h;
    h << "<!DOCTYPE html><html lang='zh'><head><meta charset='utf-8'>"
      << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      << "<title>" << siteNameUtf8 << " - 键鼠宏</title>"
      << "<style>body{font-family:system-ui;background:#0f1115;color:#e8e8e8;margin:0}"
      << ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;background:#1a1d24;border-bottom:1px solid #2a2f3a}"
      << ".back{padding:8px 14px;border:none;border-radius:20px;background:#0a84ff;color:#fff;font-size:15px;cursor:pointer}"
      << ".title{font-size:17px;font-weight:600;color:#fff}"
      << ".tip{margin:24px 16px;padding:16px;background:#1f2530;border-radius:12px;font-size:14px;line-height:1.7;color:#cfd6e0}</style></head><body>"
      << "<div class='topbar'>"
      << "<button class='back' onclick=\"history.length>1?history.back():location.href='/';\">← 返回</button>"
      << "<span class='title'>&#128308; KBMMacroRecording 键鼠宏</span></div>"
      << "<div class='tip'>功能未启用: 缺少 <b>BaiqinMacroRecord.dll</b><br>"
      << "请将 BaiqinMacroRecord.dll 与 BaiqinStreamGuard.dll 放到主程序目录后重启服务, 即可在本页进行键鼠宏录制/回放。</div>"
      << "</body></html>";
    return h.str();
}

// POST /BaiqinMacroRecord/api : 键鼠宏 API (表单编码请求体 -> JSON 响应)
//   请求体由 BaiqinMacroRecord.dll 解析: action=status|start|stop|play|stoppb
std::string baiqin_MacroRecordApi(const std::string& body) {
    if (!baiqin_LoadMacroRecordDll() || !g_baiqin_pfnMacroRecord_Api) {
        return "{\"ok\":0,\"err\":\"功能未启用(BaiqinMacroRecord.dll缺失)\"}";
    }
    if (body.empty()) return "{\"ok\":0,\"err\":\"请求为空\"}";
    // status 携带文件列表, JSON 可能较大, 留足缓冲
    std::vector<char> out(262144, 0);
    int n = g_baiqin_pfnMacroRecord_Api(body.c_str(), out.data(), (int)out.size());
    if (n <= 0 || n >= (int)out.size()) {
        return "{\"ok\":0,\"err\":\"键鼠宏操作执行失败\"}";
    }
    return std::string(out.data(), n);
}

// ============================================================================
// 🎵 音乐子站 DLL (BaiqinMusic.dll)
//   - /Music 子网站: 远端静默后台播放 mp3, 关闭页面不影响出声
//   - 曲库目录 <主程序目录>\BaiqinMusic\ (只扫第一层 *.mp3)
//   - 进度由 DLL 内部按 tick 推算 + 前端 rAF 外推, 固定 1s 轮询
//   - 不开放新端口, 复用主远控端口(同端口不同路径)
// ============================================================================
bool baiqin_LoadMusicDll() {
    if (g_baiqin_MusicDllTried.load()) return g_baiqin_MusicAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_MusicLoadMtx);
    if (g_baiqin_MusicDllTried.load()) return g_baiqin_MusicAvailable.load();
    g_baiqin_MusicDllTried.store(true);
    // DLL 搜索目录 (3 个, 与 MacroRecord/Regedit 子站一致)
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"BaiqinMusic.dll";
        g_baiqin_MusicDll = LoadLibraryW(path.c_str());
        if (g_baiqin_MusicDll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_MusicDll) {
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "Music DLL加载失败: path=%s err=%lu (/Music 将返回兜底提示页)", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_MusicAvailable.store(false);
        return false;
    }
    // 解析导出函数
    g_baiqin_pfnMusic_Init    = (PFN_Music_Init)GetProcAddress(g_baiqin_MusicDll, "BaiqinMusic_Init");
    g_baiqin_pfnMusic_GetPage = (PFN_Music_GetPage)GetProcAddress(g_baiqin_MusicDll, "BaiqinMusic_GetPage");
    g_baiqin_pfnMusic_Api     = (PFN_Music_Api)GetProcAddress(g_baiqin_MusicDll, "BaiqinMusic_Api");
    if (!g_baiqin_pfnMusic_Init || !g_baiqin_pfnMusic_GetPage || !g_baiqin_pfnMusic_Api) {
        BqLog_Write("Music DLL导出函数缺失: BaiqinMusic_Init/GetPage/Api");
        FreeLibrary(g_baiqin_MusicDll);
        g_baiqin_MusicDll = NULL;
        g_baiqin_pfnMusic_Init = NULL; g_baiqin_pfnMusic_GetPage = NULL; g_baiqin_pfnMusic_Api = NULL;
        g_baiqin_MusicAvailable.store(false);
        return false;
    }
    // 初始化: 传入主服务 exe 目录, DLL 在其下创建 BaiqinMusic\ 曲库目录
    if (!g_baiqin_pfnMusic_Init(baiqin_ExeDir().c_str())) {
        BqLog_Write("Music DLL初始化失败: BaiqinMusic_Init 返回 FALSE");
        FreeLibrary(g_baiqin_MusicDll);
        g_baiqin_MusicDll = NULL;
        g_baiqin_pfnMusic_Init = NULL; g_baiqin_pfnMusic_GetPage = NULL; g_baiqin_pfnMusic_Api = NULL;
        g_baiqin_MusicAvailable.store(false);
        return false;
    }
    BqLog_Write("Music DLL加载成功: /Music 音乐子站就绪");
    g_baiqin_MusicAvailable.store(true);
    return true;
}

// GET /musicstatus : 1=DLL可用, 0=缺失(返回兜底提示页)
std::string baiqin_MusicStatus() {
    return baiqin_LoadMusicDll() ? "1" : "0";
}

// /Music : 音乐子站 HTML (来自 DLL, 缺失时兜底提示页)
std::string baiqin_MusicPage() {
    // 站点名转 UTF-8
    std::wstring ws = g_baiqin_Cfg.siteName;
    if (ws.empty()) ws = L"LAN Remote Control";
    int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(ulen > 0 ? ulen : 0, '\0');
    if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &siteNameUtf8[0], ulen, NULL, NULL);

    if (baiqin_LoadMusicDll() && g_baiqin_pfnMusic_GetPage) {
        std::vector<char> buf(262144, 0);   // 子站页 HTML 约 24KB, 留足缓冲
        int n = g_baiqin_pfnMusic_GetPage(siteNameUtf8.c_str(), buf.data(), (int)buf.size());
        if (n > 0 && n < (int)buf.size()) {
            return std::string(buf.data(), n);
        }
        BqLog_Write("Music DLL页面生成失败: BaiqinMusic_GetPage 返回异常");
    }
    // ---- 兜底页: DLL 缺失时提示放置 BaiqinMusic.dll ----
    std::ostringstream h;
    h << "<!DOCTYPE html><html lang='zh'><head><meta charset='utf-8'>"
      << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      << "<title>" << siteNameUtf8 << " - 音乐</title>"
      << "<style>body{font-family:system-ui;background:#0f1115;color:#e8e8e8;margin:0}"
      << ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;background:#1a1d24;border-bottom:1px solid #2a2f3a}"
      << ".back{padding:8px 14px;border:none;border-radius:20px;background:#0a84ff;color:#fff;font-size:15px;cursor:pointer}"
      << ".title{font-size:17px;font-weight:600;color:#fff}"
      << ".tip{margin:24px 16px;padding:16px;background:#1f2530;border-radius:12px;font-size:14px;line-height:1.7;color:#cfd6e0}</style></head><body>"
      << "<div class='topbar'>"
      << "<button class='back' onclick=\"history.length>1?history.back():location.href='/';\">← 返回</button>"
      << "<span class='title'>&#127925; 音乐</span></div>"
      << "<div class='tip'>功能未启用: 缺少 <b>BaiqinMusic.dll</b><br>"
      << "请将 BaiqinMusic.dll 放到主程序目录后重启服务, 即可在本页远端静默后台播放音乐。</div>"
      << "</body></html>";
    return h.str();
}

// POST /Music/api : 音乐 API (表单编码请求体 -> JSON 响应)
//   请求体由 BaiqinMusic.dll 解析: action=list|state|play|toggle|pause|resume|
//   stop|next|prev|seek|volume|mute|mode|refresh|probe
std::string baiqin_MusicApi(const std::string& body) {
    if (!baiqin_LoadMusicDll() || !g_baiqin_pfnMusic_Api) {
        return "{\"ok\":0,\"err\":\"功能未启用(BaiqinMusic.dll缺失)\"}";
    }
    if (body.empty()) return "{\"ok\":0,\"err\":\"请求为空\"}";
    // 曲库列表 JSON(最多 300 首)可能较大, 留足缓冲
    std::vector<char> out(524288, 0);
    int n = g_baiqin_pfnMusic_Api(body.c_str(), out.data(), (int)out.size());
    if (n <= 0 || n >= (int)out.size()) {
        return "{\"ok\":0,\"err\":\"音乐操作执行失败\"}";
    }
    return std::string(out.data(), n);
}

// ============================================================================
// 🖥 全屏终端调度子站 DLL (Baiqin02.dll)
//   - /Baiqin02 页面: 状态卡(程序文件是否就绪/进程是否运行) + 启动(二次确认)/停止
//   - 调度对象固定为 Baiqin03.exe(按 工作目录/配置基准目录/exe目录 查找),
//     接口不接受任意可执行文件路径
//   - 只回报只读状态, 不返回任何配置项内容与运行时长
//   - 不开放新端口, 复用主远控端口(同端口不同路径)
// ============================================================================
bool baiqin_LoadBaiqin02Dll() {
    if (g_baiqin_Baiqin02DllTried.load()) return g_baiqin_Baiqin02Available.load();
    std::lock_guard<std::mutex> lk(g_baiqin_Baiqin02LoadMtx);
    if (g_baiqin_Baiqin02DllTried.load()) return g_baiqin_Baiqin02Available.load();
    g_baiqin_Baiqin02DllTried.store(true);
    // DLL 搜索目录 (3 个, 与 Music/MacroRecord/Regedit 子站一致)
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"Baiqin02.dll";
        g_baiqin_Baiqin02Dll = LoadLibraryW(path.c_str());
        if (g_baiqin_Baiqin02Dll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_Baiqin02Dll) {
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "Baiqin02 DLL加载失败: path=%s err=%lu (/Baiqin02 将返回兜底提示页)", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_Baiqin02Available.store(false);
        return false;
    }
    // 解析导出函数
    g_baiqin_pfnBaiqin02_Init    = (PFN_Baiqin02_Init)GetProcAddress(g_baiqin_Baiqin02Dll, "Baiqin02_Init");
    g_baiqin_pfnBaiqin02_GetPage = (PFN_Baiqin02_GetPage)GetProcAddress(g_baiqin_Baiqin02Dll, "Baiqin02_GetPage");
    g_baiqin_pfnBaiqin02_Api     = (PFN_Baiqin02_Api)GetProcAddress(g_baiqin_Baiqin02Dll, "Baiqin02_Api");
    if (!g_baiqin_pfnBaiqin02_Init || !g_baiqin_pfnBaiqin02_GetPage || !g_baiqin_pfnBaiqin02_Api) {
        BqLog_Write("Baiqin02 DLL导出函数缺失: Baiqin02_Init/GetPage/Api");
        FreeLibrary(g_baiqin_Baiqin02Dll);
        g_baiqin_Baiqin02Dll = NULL;
        g_baiqin_pfnBaiqin02_Init = NULL; g_baiqin_pfnBaiqin02_GetPage = NULL; g_baiqin_pfnBaiqin02_Api = NULL;
        g_baiqin_Baiqin02Available.store(false);
        return false;
    }
    // 初始化: 传入配置基准目录(DLL 仅将其作为 exe 查找目录之一, 不读取其中配置项)
    if (!g_baiqin_pfnBaiqin02_Init(baiqin_ConfigBaseDir().c_str())) {
        BqLog_Write("Baiqin02 DLL初始化失败: Baiqin02_Init 返回 FALSE");
        FreeLibrary(g_baiqin_Baiqin02Dll);
        g_baiqin_Baiqin02Dll = NULL;
        g_baiqin_pfnBaiqin02_Init = NULL; g_baiqin_pfnBaiqin02_GetPage = NULL; g_baiqin_pfnBaiqin02_Api = NULL;
        g_baiqin_Baiqin02Available.store(false);
        return false;
    }
    BqLog_Write("Baiqin02 DLL加载成功: /Baiqin02 全屏终端调度子站就绪");
    g_baiqin_Baiqin02Available.store(true);
    return true;
}

// ============================================================================
// 📡 局域网发现广播组件 DLL (Baiqin06.dll)
//   - UDP 7290 监听客户端探测包并单播应答(主机名+主远控端口), 周期 Beacon 广播;
//   - 缺失/失败不影响主服务运行(降级); 显式 LoadLibrary, 不链接生成的 .lib
// ============================================================================
bool baiqin_LoadBaiqin06Dll() {
    if (g_baiqin_Bq06DllTried.load()) return g_baiqin_Bq06Available.load();
    std::lock_guard<std::mutex> lk(g_baiqin_Bq06LoadMtx);
    if (g_baiqin_Bq06DllTried.load()) return g_baiqin_Bq06Available.load();
    g_baiqin_Bq06DllTried.store(true);
    // DLL 搜索目录 (3 个, 与其他子站 DLL 一致)
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"Baiqin06.dll";
        g_baiqin_Bq06Dll = LoadLibraryW(path.c_str());
        if (g_baiqin_Bq06Dll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_Bq06Dll) {
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "Baiqin06 DLL加载失败: path=%s err=%lu (局域网发现降级, 主服务不受影响)", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_Bq06Available.store(false);
        return false;
    }
    // 解析导出函数
    g_baiqin_pfnBq06_GetVersion   = (PFN_BQ06_GetVersion)GetProcAddress(g_baiqin_Bq06Dll, "Baiqin06_GetVersion");
    g_baiqin_pfnBq06_Init          = (PFN_BQ06_Init)GetProcAddress(g_baiqin_Bq06Dll, "Baiqin06_Init");
    g_baiqin_pfnBq06_StartAnnounce = (PFN_BQ06_StartAnnounce)GetProcAddress(g_baiqin_Bq06Dll, "Baiqin06_StartAnnounce");
    g_baiqin_pfnBq06_StopAnnounce  = (PFN_BQ06_StopAnnounce)GetProcAddress(g_baiqin_Bq06Dll, "Baiqin06_StopAnnounce");
    g_baiqin_pfnBq06_Release       = (PFN_BQ06_Release)GetProcAddress(g_baiqin_Bq06Dll, "Baiqin06_Release");
    if (!g_baiqin_pfnBq06_Init || !g_baiqin_pfnBq06_StartAnnounce ||
        !g_baiqin_pfnBq06_StopAnnounce || !g_baiqin_pfnBq06_Release) {
        BqLog_Write("Baiqin06 DLL导出函数缺失: Init/StartAnnounce/StopAnnounce/Release");
        FreeLibrary(g_baiqin_Bq06Dll);
        g_baiqin_Bq06Dll = NULL;
        g_baiqin_pfnBq06_GetVersion = NULL; g_baiqin_pfnBq06_Init = NULL;
        g_baiqin_pfnBq06_StartAnnounce = NULL; g_baiqin_pfnBq06_StopAnnounce = NULL;
        g_baiqin_pfnBq06_Release = NULL;
        g_baiqin_Bq06Available.store(false);
        return false;
    }
    // 初始化: 传入配置基准目录(本组件不读写配置文件)
    if (!g_baiqin_pfnBq06_Init(baiqin_ConfigBaseDir().c_str())) {
        BqLog_Write("Baiqin06 DLL初始化失败: Baiqin06_Init 返回 FALSE");
        FreeLibrary(g_baiqin_Bq06Dll);
        g_baiqin_Bq06Dll = NULL;
        g_baiqin_pfnBq06_GetVersion = NULL; g_baiqin_pfnBq06_Init = NULL;
        g_baiqin_pfnBq06_StartAnnounce = NULL; g_baiqin_pfnBq06_StopAnnounce = NULL;
        g_baiqin_pfnBq06_Release = NULL;
        g_baiqin_Bq06Available.store(false);
        return false;
    }
    BqLog_Write("Baiqin06 DLL加载成功: 局域网发现广播组件就绪");
    g_baiqin_Bq06Available.store(true);
    return true;
}

// GET /baiqin02status : 1=DLL可用, 0=缺失(返回兜底提示页)
std::string baiqin_Baiqin02Status() {
    return baiqin_LoadBaiqin02Dll() ? "1" : "0";
}

// ============================================================================
// 🎥 Baiqin05.dll 视频编码链路 (H.264 fMP4 / MSE)
//   - 加载: 工作目录/配置基准目录/exe目录 顺序查找 Baiqin05.dll
//   - 生命周期: 独立视频客户端计数, 首个客户端接入 StartVideo, 末个离开 StopVideo
//   - 兜底: DLL 缺失/Init 失败/编码异常时, 前端自动回退现有 MJPEG (/stream)
// ============================================================================
bool baiqin_LoadVideoDll() {
    if (g_baiqin_VideoDllTried.load()) return g_baiqin_VideoAvailable.load();
    std::lock_guard<std::mutex> lk(g_baiqin_VideoLoadMtx);
    if (g_baiqin_VideoDllTried.load()) return g_baiqin_VideoAvailable.load();
    g_baiqin_VideoDllTried.store(true);

    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"Baiqin05.dll";
        g_baiqin_VideoDll = LoadLibraryW(path.c_str());
        if (g_baiqin_VideoDll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!g_baiqin_VideoDll) {
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "Baiqin05 DLL加载失败: path=%s err=%lu (/video 将回退 MJPEG)", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_VideoAvailable.store(false);
        return false;
    }

    g_baiqin_pfnBq05_Init            = (PFN_BQ05_Init)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_Init");
    g_baiqin_pfnBq05_StartVideo      = (PFN_BQ05_StartVideo)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_StartVideo");
    g_baiqin_pfnBq05_StopVideo       = (PFN_BQ05_StopVideo)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_StopVideo");
    g_baiqin_pfnBq05_IsRunning       = (PFN_BQ05_IsRunning)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_IsRunning");
    g_baiqin_pfnBq05_ReadChunk       = (PFN_BQ05_ReadChunk)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_ReadChunk");
    g_baiqin_pfnBq05_ReadInitSegment = (PFN_BQ05_ReadInitSegment)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_ReadInitSegment");
    g_baiqin_pfnBq05_SetKeyFrameInterval = (PFN_BQ05_SetKeyFrameInterval)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_SetKeyFrameInterval");
    g_baiqin_pfnBq05_SetMirrorEnabled = (PFN_BQ05_SetMirrorEnabled)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_SetMirrorEnabled");
    g_baiqin_pfnBq05_SetMirrorColor = (PFN_BQ05_SetMirrorColor)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_SetMirrorColor");
    g_baiqin_pfnBq05_AddMirrorRect = (PFN_BQ05_AddMirrorRect)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_AddMirrorRect");
    g_baiqin_pfnBq05_ClearMirrorRects = (PFN_BQ05_ClearMirrorRects)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_ClearMirrorRects");
    g_baiqin_pfnBq05_GetMimeType     = (PFN_BQ05_GetMimeType)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_GetMimeType");
    g_baiqin_pfnBq05_GetVideoSize    = (PFN_BQ05_GetVideoSize)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_GetVideoSize");
    g_baiqin_pfnBq05_SetFpsRange     = (PFN_BQ05_SetFpsRange)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_SetFpsRange");
    g_baiqin_pfnBq05_SetBitrate       = (PFN_BQ05_SetBitrate)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_SetBitrate");
    g_baiqin_pfnBq05_RequestKeyFrame  = (PFN_BQ05_RequestKeyFrame)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_RequestKeyFrame");
    g_baiqin_pfnBq05_GetStats         = (PFN_BQ05_GetStats)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_GetStats");
    g_baiqin_pfnBq05_Release          = (PFN_BQ05_Release)GetProcAddress(g_baiqin_VideoDll, "Baiqin05_Release");

    if (!g_baiqin_pfnBq05_Init || !g_baiqin_pfnBq05_StartVideo ||
        !g_baiqin_pfnBq05_StopVideo || !g_baiqin_pfnBq05_ReadChunk) {
        BqLog_Write("Baiqin05 DLL导出函数缺失: Init/StartVideo/StopVideo/ReadChunk");
        FreeLibrary(g_baiqin_VideoDll);
        g_baiqin_VideoDll = NULL;
        g_baiqin_pfnBq05_Init = NULL; g_baiqin_pfnBq05_StartVideo = NULL;
        g_baiqin_pfnBq05_StopVideo = NULL; g_baiqin_pfnBq05_ReadChunk = NULL;
        g_baiqin_VideoAvailable.store(false);
        return false;
    }
    if (g_baiqin_pfnBq05_Init(baiqin_ConfigBaseDir().c_str()) != 0) {
        BqLog_Write("Baiqin05 DLL初始化失败: Baiqin05_Init 返回非0");
        FreeLibrary(g_baiqin_VideoDll);
        g_baiqin_VideoDll = NULL;
        g_baiqin_pfnBq05_Init = NULL; g_baiqin_pfnBq05_StartVideo = NULL;
        g_baiqin_pfnBq05_StopVideo = NULL; g_baiqin_pfnBq05_ReadChunk = NULL;
        g_baiqin_VideoAvailable.store(false);
        return false;
    }
    BqLog_Write("Baiqin05 DLL加载成功: H.264 视频通道就绪");
    g_baiqin_VideoAvailable.store(true);
    return true;
}

static bool baiqin_VideoReady() {
    return baiqin_LoadVideoDll() && g_baiqin_pfnBq05_StartVideo != NULL &&
           g_baiqin_pfnBq05_ReadChunk != NULL;
}

static void baiqin_VideoConnect() {
    if (!baiqin_VideoReady()) return;
    int first = g_baiqin_VideoClients.fetch_add(1);
    if (first == 0) {
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        int w = sw * g_baiqin_Cfg.videoScale / 100;
        int h = sh * g_baiqin_Cfg.videoScale / 100;
        // H.264 要求偶数宽高, 兜底最小 32
        w = (w / 2) * 2; h = (h / 2) * 2;
        if (w < 32) w = 32; if (h < 32) h = 32;
        g_baiqin_pfnBq05_StartVideo(w, h, g_baiqin_Cfg.videoFps, g_baiqin_Cfg.videoBitrateKbps);
        if (g_baiqin_pfnBq05_SetFpsRange) {
            g_baiqin_pfnBq05_SetFpsRange(g_baiqin_Cfg.videoMinFps, g_baiqin_Cfg.videoMaxFps);
        }
        if (g_baiqin_pfnBq05_SetKeyFrameInterval) {
            g_baiqin_pfnBq05_SetKeyFrameInterval(g_baiqin_Cfg.keyFrameIntervalSec);
        }
        baiqin_SyncMirrorToVideoDll();
    }
    if (g_baiqin_pfnBq05_RequestKeyFrame) g_baiqin_pfnBq05_RequestKeyFrame();
}

static void baiqin_VideoDisconnect() {
    int n = g_baiqin_VideoClients.fetch_sub(1);
    if (n <= 1 && g_baiqin_pfnBq05_StopVideo) g_baiqin_pfnBq05_StopVideo();
}

// GET /video : H.264 fMP4 裸分片流 (MSE SourceBuffer 喂数据)
void baiqin_HandleVideoStream(SOCKET s) {
    if (!baiqin_VideoReady()) {
        baiqin_Respond(s, 503, "text/plain; charset=utf-8", "video unavailable, fallback to JPEG", false);
        closesocket(s);
        return;
    }
    baiqin_VideoConnect();
    struct VideoGuard { ~VideoGuard() { baiqin_VideoDisconnect(); } } vguard;
    const bool lbPeer = baiqin_PeerIsLoopback(s);
    if (lbPeer) g_baiqin_LoopbackClients.fetch_add(1);
    struct LbGuard {
        bool lb;
        ~LbGuard() {
            if (lb) {
                g_baiqin_LoopbackClients.fetch_sub(1);
                if (g_baiqin_LoopbackClients.load() <= 0) baiqin_ClearMirrorRects();
            }
        }
    } lbg{ lbPeer };

    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&nodelay, sizeof(nodelay));
    DWORD sd = BAIQIN_STREAM_SENDTO_MS;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&sd, sizeof(sd));

    const char* mime = g_baiqin_pfnBq05_GetMimeType ? g_baiqin_pfnBq05_GetMimeType() : "video/mp4";
    std::string head = "HTTP/1.1 200 OK\r\nContent-Type: ";
    head += mime;
    head += "\r\nCache-Control: no-store\r\nConnection: keep-alive\r\n\r\n";
    if (!baiqin_SendAll(s, head.c_str(), (int)head.size())) { closesocket(s); return; }

    // 每个新连接先补发初始化段 (ftyp+moov/SPS/PPS); 编码器刚启动时轮询等待其生成
    if (g_baiqin_pfnBq05_ReadInitSegment) {
        for (int tries = 0; tries < 30; ++tries) {
            int initSize = 0;
            g_baiqin_pfnBq05_ReadInitSegment(NULL, 0, &initSize);
            if (initSize > 0) {
                std::vector<BYTE> init(initSize);
                int got = 0;
                if (g_baiqin_pfnBq05_ReadInitSegment(init.data(), initSize, &got) == BQ05_OK && got > 0) {
                    if (!baiqin_SendAll(s, (const char*)init.data(), got)) { closesocket(s); return; }
                }
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    std::vector<BYTE> buf;
    while (g_baiqin_Running.load()) {
        int size = 0, isKey = 0;
        int hr = g_baiqin_pfnBq05_ReadChunk(NULL, 0, &size, &isKey);
        if (hr != BQ05_OK || size <= 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        buf.resize(size);
        hr = g_baiqin_pfnBq05_ReadChunk(buf.data(), size, &size, &isKey);
        if (hr != BQ05_OK || size <= 0) continue;
        if (!baiqin_SendAll(s, (const char*)buf.data(), size)) break;
    }
    closesocket(s);
}

// GET /streaminfo : 视频通道实时状态 JSON (前端混合模式判断回退/显示状态)
std::string baiqin_StreamInfoJson() {
    bool ready = baiqin_VideoReady();
    int fps = 0, q = 0, ems = 0, kf = 0, vw = 0, vh = 0;
    if (ready && g_baiqin_pfnBq05_GetStats) g_baiqin_pfnBq05_GetStats(&fps, &q, &ems, &kf);
    if (ready && g_baiqin_pfnBq05_GetVideoSize) g_baiqin_pfnBq05_GetVideoSize(&vw, &vh);
    if (vw <= 0) vw = GetSystemMetrics(SM_CXSCREEN);
    if (vh <= 0) vh = GetSystemMetrics(SM_CYSCREEN);

    std::string j = "{";
    j += "\"mode\":" + std::to_string(g_baiqin_Cfg.videoMode);
    j += ",\"videoReady\":" + std::string(ready ? "true" : "false");
    j += ",\"videoFallback\":" + std::string(ready ? "false" : "true");
    j += ",\"format\":\"fMP4\",\"codec\":\"H.264\"";
    j += ",\"fps\":" + std::to_string(fps);
    j += ",\"queue\":" + std::to_string(q);
    j += ",\"encodeMs\":" + std::to_string(ems);
    j += ",\"keyFrames\":" + std::to_string(kf);
    j += ",\"width\":" + std::to_string(vw);
    j += ",\"height\":" + std::to_string(vh);
    j += ",\"mirrorExcludeSelf\":" + std::to_string(g_baiqin_Cfg.mirrorExcludeSelf);
    j += ",\"clients\":" + std::to_string(g_baiqin_VideoClients.load());
    j += "}";
    return j;
}

// 解析遮罩颜色 (RRGGBB 十六进制) -> RGB
static void baiqin_MirrorColorRGB(unsigned int& r, unsigned int& g, unsigned int& b) {
    r = g = b = 0;
    swscanf_s(g_baiqin_Cfg.mirrorMaskColor.c_str(), L"%02x%02x%02x", &r, &g, &b);
    if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255;
}

// 把遮罩开关/颜色/矩形同步到视频 DLL (JPEG 与视频采集同一口径)
static void baiqin_SyncMirrorToVideoDll() {
    if (!g_baiqin_VideoAvailable.load()) return;
    // 仅回环自测且开关打开时, 视频通道才遮罩自身窗口; 远端连接不涂黑
    const bool enable = g_baiqin_Cfg.mirrorExcludeSelf && g_baiqin_LoopbackClients.load() > 0;
    if (g_baiqin_pfnBq05_SetMirrorEnabled) g_baiqin_pfnBq05_SetMirrorEnabled(enable ? 1 : 0);
    unsigned int r = 0, g = 0, b = 0;
    baiqin_MirrorColorRGB(r, g, b);
    if (g_baiqin_pfnBq05_SetMirrorColor) g_baiqin_pfnBq05_SetMirrorColor((int)r, (int)g, (int)b);
    if (g_baiqin_pfnBq05_ClearMirrorRects) g_baiqin_pfnBq05_ClearMirrorRects();
    if (enable && g_baiqin_pfnBq05_AddMirrorRect) {
        std::vector<BqMirrorRect> copy;
        {
            std::lock_guard<std::mutex> lk(g_baiqin_MirrorMtx);
            copy = g_baiqin_MirrorRects;
        }
        for (const auto& m : copy) g_baiqin_pfnBq05_AddMirrorRect(m.x, m.y, m.w, m.h);
    }
}

// 清空全部遮罩矩形 (宿主缓存 + 视频 DLL)
static void baiqin_ClearMirrorRects() {
    {
        std::lock_guard<std::mutex> lk(g_baiqin_MirrorMtx);
        g_baiqin_MirrorRects.clear();
    }
    if (g_baiqin_VideoAvailable.load()) {
        if (g_baiqin_pfnBq05_ClearMirrorRects) g_baiqin_pfnBq05_ClearMirrorRects();
        if (g_baiqin_pfnBq05_SetMirrorEnabled) g_baiqin_pfnBq05_SetMirrorEnabled(0);
    }
}

// POST /mirrorrect : 客户端上报自身页面视口屏幕矩形 (x,y,w,h), 采集层遮罩防递归自显
void baiqin_UpdateMirrorRect(const std::string& body) {
    int x = 0, y = 0, ww = 0, hh = 0;
    if (sscanf_s(body.c_str(), "%d,%d,%d,%d", &x, &y, &ww, &hh) != 4) return;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (ww <= 0 || hh <= 0 || sw <= 0 || sh <= 0) return;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= sw || y >= sh) return;
    if (x + ww > sw) ww = sw - x;
    if (y + hh > sh) hh = sh - y;
    if (ww <= 0 || hh <= 0) return;
    {
        std::lock_guard<std::mutex> lk(g_baiqin_MirrorMtx);
        g_baiqin_MirrorRects.clear();   // 只保留最新视口矩形, 不累积陈旧/错位矩形
        BqMirrorRect r; r.x = x; r.y = y; r.w = ww; r.h = hh;
        g_baiqin_MirrorRects.push_back(r);
    }
    // 同步到视频 DLL (先清空旧矩形再写入最新)
    if (g_baiqin_VideoAvailable.load()) {
        if (g_baiqin_pfnBq05_ClearMirrorRects) g_baiqin_pfnBq05_ClearMirrorRects();
        if (g_baiqin_pfnBq05_AddMirrorRect) g_baiqin_pfnBq05_AddMirrorRect(x, y, ww, hh);
    }
}

// 在采集 DC 上填充已登记的客户端窗口矩形 (遮罩色), 供 JPEG 与视频采集共用口径
static void baiqin_ApplyMirrorMask(HDC hdc, int w, int h) {
    if (!g_baiqin_Cfg.mirrorExcludeSelf) return;
    // 仅本机回环自测才遮罩自身窗口; 远端局域网连接保持原始画面
    if (g_baiqin_LoopbackClients.load() <= 0) return;
    std::lock_guard<std::mutex> lk(g_baiqin_MirrorMtx);
    if (g_baiqin_MirrorRects.empty()) return;

    unsigned int r = 0, gg = 0, b = 0;
    baiqin_MirrorColorRGB(r, gg, b);
    HBRUSH br = CreateSolidBrush(RGB(r, gg, b));
    for (const auto& m : g_baiqin_MirrorRects) {
        RECT rc;
        rc.left = m.x; rc.top = m.y; rc.right = m.x + m.w; rc.bottom = m.y + m.h;
        if (rc.left < 0) rc.left = 0;
        if (rc.top < 0) rc.top = 0;
        if (rc.right > w) rc.right = w;
        if (rc.bottom > h) rc.bottom = h;
        if (rc.right > rc.left && rc.bottom > rc.top) FillRect(hdc, &rc, br);
    }
    DeleteObject(br);
}

// /Baiqin02 : 全屏终端调度页 HTML (来自 DLL, 缺失时兜底提示页)
std::string baiqin_Baiqin02Page() {
    // 站点名转 UTF-8
    std::wstring ws = g_baiqin_Cfg.siteName;
    if (ws.empty()) ws = L"LAN Remote Control";
    int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(ulen > 0 ? ulen : 0, '\0');
    if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &siteNameUtf8[0], ulen, NULL, NULL);

    if (baiqin_LoadBaiqin02Dll() && g_baiqin_pfnBaiqin02_GetPage) {
        std::vector<char> buf(131072, 0);   // 子站页 HTML 约 14KB, 留足缓冲
        int n = g_baiqin_pfnBaiqin02_GetPage(siteNameUtf8.c_str(), buf.data(), (int)buf.size());
        if (n > 0 && n < (int)buf.size()) {
            return std::string(buf.data(), n);
        }
        BqLog_Write("Baiqin02 DLL页面生成失败: Baiqin02_GetPage 返回异常");
    }
    // ---- 兜底页: DLL 缺失时提示放置 Baiqin02.dll ----
    std::ostringstream h;
    h << "<!DOCTYPE html><html lang='zh'><head><meta charset='utf-8'>"
      << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      << "<title>" << siteNameUtf8 << " - 全屏终端</title>"
      << "<style>body{font-family:system-ui;background:#0f1115;color:#e8e8e8;margin:0}"
      << ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;background:#1a1d24;border-bottom:1px solid #2a2f3a}"
      << ".back{padding:8px 14px;border:none;border-radius:20px;background:#0a84ff;color:#fff;font-size:15px;cursor:pointer}"
      << ".title{font-size:17px;font-weight:600;color:#fff}"
      << ".tip{margin:24px 16px;padding:16px;background:#1f2530;border-radius:12px;font-size:14px;line-height:1.7;color:#cfd6e0}</style></head><body>"
      << "<div class='topbar'>"
      << "<button class='back' onclick=\"history.length>1?history.back():location.href='/';\">← 返回</button>"
      << "<span class='title'>&#128421; 全屏终端</span></div>"
      << "<div class='tip'>功能未启用: 缺少 <b>Baiqin02.dll</b><br>"
      << "请将 Baiqin02.dll 与 Baiqin03.exe 放到主程序目录后重启服务, 即可在本页调度全屏空白显示。</div>"
      << "</body></html>";
    return h.str();
}

// 从表单请求体提取 action 值(仅用于日志与高危通知; 实际动作仍由 DLL 解析)
static std::string baiqin_Baiqin02Action(const std::string& body) {
    size_t pos = body.find("action=");
    if (pos == std::string::npos) return "";
    pos += 7;
    size_t end = body.find('&', pos);
    if (end == std::string::npos) end = body.size();
    std::string raw = body.substr(pos, end - pos);
    // 表单编码还原: %XX -> 字节, '+' -> 空格
    std::string v;
    v.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '+') { v.push_back(' '); continue; }
        if (raw[i] == '%' && i + 2 < raw.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int h1 = hex(raw[i + 1]), h2 = hex(raw[i + 2]);
            if (h1 >= 0 && h2 >= 0) { v.push_back((char)(h1 * 16 + h2)); i += 2; continue; }
        }
        v.push_back(raw[i]);
    }
    return v;
}

// POST /Baiqin02/api : 全屏终端调度 API (表单编码请求体 -> JSON 响应)
//   请求体由 Baiqin02.dll 解析: action=status|start|stop
//   只接受固定目标 Baiqin03.exe, 不接受任意可执行文件路径
std::string baiqin_Baiqin02Api(const std::string& body) {
    if (!baiqin_LoadBaiqin02Dll() || !g_baiqin_pfnBaiqin02_Api) {
        return "{\"ok\":0,\"code\":\"dll_missing\",\"msg\":\"功能未启用(Baiqin02.dll缺失)\"}";
    }
    if (body.empty()) return "{\"ok\":0,\"code\":\"empty\",\"msg\":\"请求为空\"}";
    std::vector<char> out(65536, 0);
    int n = g_baiqin_pfnBaiqin02_Api(body.c_str(), out.data(), (int)out.size());
    if (n <= 0 || n >= (int)out.size()) {
        return "{\"ok\":0,\"code\":\"api_failed\",\"msg\":\"调度接口执行失败\"}";
    }
    return std::string(out.data(), n);
}

// GET /BaiqinMacroRecord/frame : 最近一帧屏幕 JPEG 二进制 (来自 StreamGuard)
void baiqin_MacroFrame(SOCKET s) {
    if (!baiqin_LoadMacroRecordDll() || !g_baiqin_pfnMacroRecord_GetFrame) {
        baiqin_Respond(s, 503, "text/plain", "Macro stream not available", false);
        return;
    }
    std::vector<unsigned char> buf(4u * 1024u * 1024u, 0);   // 单帧上限 4MB
    int n = g_baiqin_pfnMacroRecord_GetFrame(buf.data(), (int)buf.size());
    if (n <= 0) {
        baiqin_Respond(s, 503, "text/plain", "No frame yet", false);
        return;
    }
    std::string body((const char*)buf.data(), (size_t)n);
    baiqin_Respond(s, 200, "image/jpeg", body, false);
}

// GET /BaiqinMacroRecord/audio : 16bit 单声道 PCM 音频流 (来自 StreamGuard Loopback)
//   与主站 /audio 一致: 响应头带采样率, 请求期间持续推送, 断开即结束
void baiqin_MacroAudioStream(SOCKET s) {
    if (!baiqin_LoadMacroRecordDll() || !g_baiqin_pfnMacroRecord_GetAudio || !g_baiqin_pfnMacroRecord_GetRate) {
        baiqin_Respond(s, 503, "text/plain", "Audio not available", false);
        return;
    }
    int sr = g_baiqin_pfnMacroRecord_GetRate();
    if (sr <= 0) {
        baiqin_Respond(s, 503, "text/plain", "Audio capture not started", false);
        return;
    }
    std::string head = "HTTP/1.1 200 OK\r\n"
        "Content-Type: audio/pcm\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "X-Audio-SampleRate: " + std::to_string(sr) + "\r\n"
        "X-Audio-Channels: 1\r\n"
        "X-Audio-Bits: 16\r\n\r\n";
    if (!baiqin_SendAll(s, head.c_str(), (int)head.size())) return;
    std::vector<char> buf(8192, 0);
    while (g_baiqin_Running.load()) {
        int n = g_baiqin_pfnMacroRecord_GetAudio((unsigned char*)buf.data(), (int)buf.size());
        if (n < 0) break;                     // 采集异常
        if (n > 0 && !baiqin_SendAll(s, buf.data(), n)) break;   // 客户端断开
        if (n == 0) Sleep(5);                 // 暂无新音频数据
    }
}

// ============================================================================
// 子进程启动器 DLL (BaiqinLANSubProcessLauncher.dll)
//   - LANRemoteControlWebService.exe 启动时调用, 连带启动 4 个后台服务
//   - 启动完毕后 FreeLibrary 卸载 DLL, 不影响主服务
//   - 缺失时降级: 主服务照常运行, 仅连带启动功能失效
// ============================================================================
bool baiqin_LoadSubProcessLauncher() {
    if (g_baiqin_SubProcLauncherTried.load()) return g_baiqin_SubProcLaunched.load();
    std::lock_guard<std::mutex> lk(g_baiqin_SubProcLauncherMtx);
    if (g_baiqin_SubProcLauncherTried.load()) return g_baiqin_SubProcLaunched.load();
    g_baiqin_SubProcLauncherTried.store(true);

    // 从 3 个目录尝试加载 DLL
    std::wstring dirs[3];
    dirs[0] = baiqin_WorkDir();
    dirs[1] = baiqin_ConfigBaseDir();
    dirs[2] = baiqin_ExeDir();
    HMODULE hDll = NULL;
    std::wstring lastFailedPath;
    DWORD lastErr = 0;
    for (int i = 0; i < 3; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring path = dirs[i] + L"BaiqinLANSubProcessLauncher.dll";
        hDll = LoadLibraryW(path.c_str());
        if (hDll) break;
        lastFailedPath = path;
        lastErr = GetLastError();
    }
    if (!hDll) {
        char lb[512];
        std::string pUtf8;
        if (!lastFailedPath.empty()) {
            int pl = WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), NULL, 0, NULL, NULL);
            if (pl > 0) { pUtf8.resize(pl); WideCharToMultiByte(CP_UTF8, 0, lastFailedPath.c_str(), (int)lastFailedPath.size(), &pUtf8[0], pl, NULL, NULL); }
        }
        snprintf(lb, sizeof(lb), "SubProcessLauncher DLL加载失败: path=%s err=%lu (连带启动4个子进程功能失效, 主服务不受影响)", pUtf8.c_str(), (unsigned long)lastErr);
        BqLog_Write(lb);
        g_baiqin_SubProcLaunched.store(false);
        return false;
    }

    // 获取导出函数
    auto pfnStart = (PFN_SubProcLauncher_Start)GetProcAddress(hDll, "BaiqinSubProcessLauncher_Start");
    auto pfnStop  = (PFN_SubProcLauncher_Stop)GetProcAddress(hDll, "BaiqinSubProcessLauncher_Stop");
    if (!pfnStart) {
        BqLog_Write("SubProcessLauncher DLL导出函数缺失: BaiqinSubProcessLauncher_Start");
        FreeLibrary(hDll);
        g_baiqin_SubProcLaunched.store(false);
        return false;
    }

    // 调用 Start, 传入主服务 exe 所在目录
    int started = pfnStart(baiqin_ExeDir().c_str());

    // 记录启动结果
    char lb[256];
    snprintf(lb, sizeof(lb), "SubProcessLauncher: 已启动 %d/4 个子进程 (BaiqinProcessManagement/LANFileShareSvc/LANRemoteWallpaperServer/BaiqinKeyboardLogger)", started);
    BqLog_Write(lb);

    // 优雅卸载 DLL(启动任务已完成, 不再需要 DLL)
    (void)pfnStop;  // Stop 函数保留供将来扩展, 此处不调用(让子进程自行管理生命周期)
    FreeLibrary(hDll);

    g_baiqin_SubProcLaunched.store(true);
    return true;
}

// /menunavstatus : 1=DLL可用(⋮跳转/MenuNav), 0=缺失(⋮回退传统菜单)
std::string baiqin_MenuNavStatus() {
    return baiqin_LoadMenuNavDll() ? "1" : "0";
}

// /MenuNav : 菜单导航子站 HTML (来自 DLL)
//   - DLL 缺失时返回一个最简兜底页(含返回按钮), 保证 /MenuNav 始终可访问
std::string baiqin_MenuNavPage() {
    // 站点名转 UTF-8
    std::wstring ws = g_baiqin_Cfg.siteName;
    if (ws.empty()) ws = L"LAN Remote Control";
    int ulen = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), NULL, 0, NULL, NULL);
    std::string siteNameUtf8(ulen > 0 ? ulen : 0, '\0');
    if (ulen > 0) WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), &siteNameUtf8[0], ulen, NULL, NULL);

    if (baiqin_LoadMenuNavDll() && g_baiqin_pfnMenuNav_GetPage) {
        // 菜单导航页 HTML 通常 < 32KB, 留足缓冲
        std::vector<char> buf(65536, 0);
        int n = g_baiqin_pfnMenuNav_GetPage(siteNameUtf8.c_str(),
                                            g_baiqin_Cfg.filesharePort,
                                            g_baiqin_Cfg.processMgmtPort,
                                            g_baiqin_Cfg.kbLoggerPort,
                                            buf.data(), (int)buf.size());
        if (n > 0 && n < (int)buf.size()) {
            return std::string(buf.data(), n);
        }
    }
    // ---- 兜底页: DLL 缺失时仍提供菜单导航页(🎁文件互传+⌘CMD+📊进程管理+👁键盘记录, 风格对齐传统下拉菜单) ----
    int fsPort = g_baiqin_Cfg.filesharePort;
    std::ostringstream h;
    h << "<!DOCTYPE html><html lang='zh'><head><meta charset='utf-8'>"
      << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      << "<title>" << siteNameUtf8 << " - 菜单导航</title>"
      << "<style>"
      << "body{font-family:system-ui;background:#0f1115;color:#e8e8e8;margin:0;}"
      << ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;background:#1a1d24;border-bottom:1px solid #2a2f3a;}"
      << ".back{display:flex;align-items:center;gap:6px;padding:8px 14px;border:none;border-radius:20px;background:#0a84ff;color:#fff;font-size:15px;cursor:pointer;}"
      << ".title{font-size:17px;font-weight:600;color:#fff;}"
      << ".menuCard{margin:16px;background:#fff;border-radius:12px;box-shadow:0 4px 24px rgba(0,0,0,.22);overflow:hidden;}"
      << ".mi{display:flex;align-items:center;gap:10px;padding:13px 16px;cursor:pointer;font-size:15px;color:#333}"
      << ".mi:active{background:#f0f4ff}"
      << ".mi .ic{font-size:19px;width:22px;text-align:center}"
      << ".mi+.mi{border-top:1px solid #eee}"
      << "#cmdDlg{position:fixed;inset:0;background:rgba(0,0,0,.5);z-index:1000;display:none;align-items:center;justify-content:center;padding:16px;}"
      << "#cmdDlg.show{display:flex}"
      << "#cmdDlg .box{background:#fff;border-radius:12px;width:100%;max-width:480px;}"
      << "#cmdDlg .hd{padding:14px 16px;font-size:16px;font-weight:bold;border-bottom:1px solid #eee;color:#333;}"
      << "#cmdDlg .bd{padding:12px 16px}"
      << "#cmdDlg textarea{width:100%;box-sizing:border-box;height:70px;border:1px solid #ccc;border-radius:8px;padding:8px;font-family:Consolas,monospace;font-size:13px}"
      << "#cmdDlg pre{background:#1e1e1e;color:#d4d4d4;border-radius:8px;padding:10px;font-size:12px;white-space:pre-wrap;word-break:break-all;max-height:180px;overflow:auto;margin-top:8px;}"
      << "</style></head><body>"
      << "<div class='topbar'>"
      << "<button class='back' onclick=\"history.length>1?history.back():location.href='/';\">← 返回</button>"
      << "<span class='title'>" << siteNameUtf8 << " · 菜单导航</span>"
      << "</div>"
      << "<div class='menuCard'>"
      << "<div class='mi' id='mi-fs'><span class='ic'>🎁</span><span>文件互传</span></div>"
      << "<div class='mi' id='mi-cmd'><span class='ic'>⌘</span><span>CMD 命令面板</span></div>"
      << "<div class='mi' id='mi-pm'><span class='ic'>📊</span><span>进程管理</span></div>"
      << "<div class='mi' id='mi-keylog'><span class='ic'>👁</span><span>键盘记录</span></div>"
      << "<div class='mi' id='mi-regedit'><span class='ic'>🌍</span><span>注册表编辑器</span></div>"
      << "<div class='mi' id='mi-kbm'><span class='ic'>🔴</span><span>KBMMacroRecording 键鼠宏</span></div>"
      << "</div>"
      << "<div id='cmdDlg'><div class='box'><div class='hd'>CMD 远程执行</div><div class='bd'>"
      << "<textarea id='ci' placeholder=\"输入CMD命令, 如: ipconfig\"></textarea>"
      << "<pre id='co' style='display:none'></pre>"
      << "<div style='margin-top:10px;display:flex;gap:8px;justify-content:flex-end;'>"
      << "<button id='cc' style='padding:8px 16px;border:1px solid #ccc;border-radius:8px;background:#fff;cursor:pointer;color:#333'>关闭</button>"
      << "<button id='cg' style='padding:8px 16px;border:none;border-radius:8px;background:#2563eb;color:#fff;cursor:pointer'>执行</button>"
      << "</div></div></div></div>"
      << "<script>"
      << "var FS=" << fsPort << ",PM=" << g_baiqin_Cfg.processMgmtPort << ",KL=" << g_baiqin_Cfg.kbLoggerPort << ";"
      << "document.getElementById('mi-fs').onclick=function(){location.href='http://'+location.hostname+':'+FS+'/';};"
      << "document.getElementById('mi-pm').onclick=function(){location.href='http://'+location.hostname+':'+PM+'/';};"
      << "document.getElementById('mi-keylog').onclick=function(){location.href='http://'+location.hostname+':'+KL+'/';};"
      << "document.getElementById('mi-regedit').onclick=function(){location.href='/BaiqinRegedit';};"
      << "document.getElementById('mi-kbm').onclick=function(){location.href='/BaiqinMacroRecord';};"
      << "var dlg=document.getElementById('cmdDlg'),inp=document.getElementById('ci'),out=document.getElementById('co');"
      << "function sc(){dlg.classList.add('show');inp.value='';out.style.display='none';setTimeout(function(){inp.focus();},50);}"
      << "function hc(){dlg.classList.remove('show');}"
      << "document.getElementById('mi-cmd').onclick=sc;"
      << "document.getElementById('cc').onclick=hc;"
      << "dlg.onclick=function(e){if(e.target===dlg)hc();};"
      << "document.getElementById('cg').onclick=function(){var v=inp.value.trim();if(!v){out.style.display='block';out.textContent='(请输入命令)';return;}out.style.display='block';out.textContent='执行中...';fetch('/cmd',{method:'POST',body:v,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){out.textContent=s;}).catch(function(){out.textContent='请求失败';});};"
      << "</script></body></html>";
    return h.str();
}

// ============================================================================
// 😃 /killproc  (ProcessKillHelper.dll)
//  :GET /killprocstatus  DLL 1/0,  JS 😃
// ============================================================================
std::string baiqin_KillProcStatus() {
    return baiqin_LoadKillProcDll() ? "1" : "0";
}

// 😃 按进程名强制结束(自动补.exe, 大小写不敏感)
std::string baiqin_KillProcByName(const std::string& nameUtf8) {
    if (!baiqin_LoadKillProcDll()) return "ERROR: 功能未启用(ProcessKillHelper.dll缺失)";
    if (nameUtf8.empty()) return "ERROR: 进程名称为空";
    if (nameUtf8.size() > 256) return "ERROR: 进程名称过长";
    // UTF-8转宽字符
    int wlen = MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), NULL, 0);
    if (wlen <= 0 || wlen > 256) return "ERROR: 编码错误";
    std::wstring wname(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), &wname[0], wlen);
    // 调用DLL按进程名强制结束
    wchar_t msg[256] = { 0 };
    BOOL ok = g_baiqin_pfnKillProc_KillByName(wname.c_str(), msg, 256);
    // 结果转UTF-8
    std::string msgA;
    int mlen = WideCharToMultiByte(CP_UTF8, 0, msg, -1, NULL, 0, NULL, NULL);
    if (mlen > 1) {
        msgA.resize(mlen - 1);
        WideCharToMultiByte(CP_UTF8, 0, msg, -1, &msgA[0], mlen, NULL, NULL);
    }
    if (msgA.empty()) msgA = ok ? "已强制结束" : "结束失败";
    return ok ? ("OK: " + msgA) : ("ERROR: " + msgA);
}

//   HTML(,)
//  /runexelist , POST /runexe 
std::string baiqin_RunExePage() {
    return std::string(R"HTMLRAW(<!DOCTYPE html>
<html lang="zh">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<title>🐓 程序启动</title>
<style>
*{box-sizing:border-box;margin:0;padding:0;}
body{font-family:system-ui,sans-serif;background:#111;color:#eee;max-width:480px;margin:20px auto;padding:16px;}
h2{margin-bottom:12px;font-size:20px;}
.warn{background:#3a1a1a;border:1px solid #a04040;padding:10px 12px;border-radius:8px;margin-bottom:16px;font-size:13px;color:#ff9999;line-height:1.5;}
#list{display:flex;flex-direction:column;gap:8px;}
.item{display:flex;align-items:center;justify-content:space-between;background:#222;padding:12px 14px;border-radius:8px;}
.item .name{font-size:15px;}
.item .id{font-size:11px;color:#888;margin-top:2px;}
.item button{padding:8px 18px;border:none;border-radius:6px;background:#0a84ff;color:#fff;font-size:14px;cursor:pointer;flex-shrink:0;margin-left:10px;}
.item button:active{background:#0866cc;}
.item button:disabled{background:#555;cursor:not-allowed;}
#msg{margin-top:12px;padding:10px 12px;border-radius:8px;font-size:14px;display:none;line-height:1.4;}
#msg.ok{background:#1a3a1a;color:#99ff99;display:block;}
#msg.err{background:#3a1a1a;color:#ff9999;display:block;}
.back{margin-top:20px;display:inline-block;}
a{color:#0a84ff;text-decoration:none;}
</style>
</head>
<body>
<h2>🐓 本地程序启动</h2>
<div class="warn">⚠ 高危功能警告：本功能允许通过网页启动本地程序。<br>仅限局域网内网使用，严禁将端口暴露到公网！<br>仅可启动白名单(runexe_config.ini)中预先登记的程序。</div>
<div id="list">加载中...</div>
<div id="msg"></div>
<p class="back"><a href="/">← 返回控制页</a> &nbsp;|&nbsp; <a href="/settings">设置</a></p>
<script>
var msgEl=document.getElementById('msg');
function showMsg(text,isOk){msgEl.textContent=text;msgEl.className=isOk?'ok':'err';}
function exec(id,btn){
  if(btn)btn.disabled=true;
  showMsg('正在启动...',true);
  fetch('/runexe',{method:'POST',body:id,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    if(s.indexOf('OK')===0){showMsg(s,true);}else{showMsg(s,false);}
    if(btn)btn.disabled=false;
  }).catch(function(){showMsg('请求失败,请检查网络连接',false);if(btn)btn.disabled=false;});
}
fetch('/runexelist',{cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
  var list=document.getElementById('list');
  if(s==='DISABLED'){list.innerHTML='<div class="item"><span>功能未启用<br><span style="font-size:12px;color:#888">RunExeHelper.dll 缺失或加载失败</span></span></div>';return;}
  if(s===''){list.innerHTML='<div class="item"><span>白名单为空<br><span style="font-size:12px;color:#888">请在 runexe_config.ini 中配置程序</span></span></div>';return;}
  var lines=s.split('\n');list.innerHTML='';
  for(var i=0;i<lines.length;i++){
    var parts=lines[i].split('|');
    if(parts.length<2)continue;
    var div=document.createElement('div');div.className='item';
    var left=document.createElement('div');
    var name=document.createElement('div');name.className='name';name.textContent=parts[1];
    var idv=document.createElement('div');idv.className='id';idv.textContent='ID: '+parts[0];
    left.appendChild(name);left.appendChild(idv);
    var btn=document.createElement('button');btn.textContent='启动';
    btn.onclick=(function(pid,b){return function(){exec(pid,b);};})(parts[0],btn);
    div.appendChild(left);div.appendChild(btn);list.appendChild(div);
  }
}).catch(function(){document.getElementById('list').innerHTML='<div class="item"><span>加载失败</span></div>';});
</script>
</body>
</html>)HTMLRAW");
}

// (: id|name ,UTF-8)
// DLL "DISABLED",
std::string baiqin_RunExeGetList() {
    if (!baiqin_LoadRunExeDll()) return "DISABLED";
    int count = g_baiqin_pfnRunExe_GetCount();
    if (count <= 0) return "";
    if (count > 64) count = 64;  // ,DLL
    std::string result;
    for (int i = 0; i < count; ++i) {
        wchar_t id[64] = {0}, name[128] = {0};
        if (!g_baiqin_pfnRunExe_GetItem(i, id, 64, name, 128)) continue;
        // UTF-8
        std::string idA, nameA;
        int len1 = WideCharToMultiByte(CP_UTF8, 0, id, -1, NULL, 0, NULL, NULL);
        if (len1 > 1) {
            idA.resize(len1 - 1);
            WideCharToMultiByte(CP_UTF8, 0, id, -1, &idA[0], len1, NULL, NULL);
        }
        int len2 = WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0, NULL, NULL);
        if (len2 > 1) {
            nameA.resize(len2 - 1);
            WideCharToMultiByte(CP_UTF8, 0, name, -1, &nameA[0], len2, NULL, NULL);
        }
        if (idA.empty()) continue;
        if (!result.empty()) result += "\n";
        result += idA + "|" + nameA;
    }
    return result;
}

// ID(DLL+CreateProcess)
//  "OK: "  "ERROR: " ,UTF-8
std::string baiqin_RunExeExec(const std::string& idUtf8) {
    if (!baiqin_LoadRunExeDll()) return "ERROR: 功能未启用(RunExeHelper.dll缺失)";
    if (idUtf8.empty()) return "ERROR: 程序ID为空";
    if (idUtf8.size() > 64) return "ERROR: 程序ID过长";
    // UTF-8
    int wlen = MultiByteToWideChar(CP_UTF8, 0, idUtf8.c_str(), (int)idUtf8.size(), NULL, 0);
    if (wlen <= 0 || wlen > 64) return "ERROR: 程序ID编码错误";
    std::wstring wid(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, idUtf8.c_str(), (int)idUtf8.size(), &wid[0], wlen);
    // DLL
    wchar_t msg[256] = {0};
    BOOL ok = g_baiqin_pfnRunExe_Execute(wid.c_str(), msg, 256);
    // UTF-8
    std::string msgA;
    int mlen = WideCharToMultiByte(CP_UTF8, 0, msg, -1, NULL, 0, NULL, NULL);
    if (mlen > 1) {
        msgA.resize(mlen - 1);
        WideCharToMultiByte(CP_UTF8, 0, msg, -1, &msgA[0], mlen, NULL, NULL);
    }
    if (msgA.empty()) msgA = ok ? "" : "";
    return ok ? ("OK: " + msgA) : ("ERROR: " + msgA);
}

// ============================================================================
// 🐓 按名称运行程序(从输入框获取程序名,无需完整路径)
// 模式切换(由baiqin_config.ini的RunExeWhitelist配置控制):
//   RunExeWhitelist=1(默认): 白名单精确id -> 白名单模糊name -> SearchPath系统路径搜索
//   RunExeWhitelist=0:        全盘扫描所有本地驱动器,找到即运行(超时/跳过目录可配置)
// ============================================================================
std::string baiqin_RunExeByName(const std::string& nameUtf8) {
    if (!baiqin_LoadRunExeDll()) return "ERROR: 功能未启用(DLL缺失)";
    if (nameUtf8.empty()) return "ERROR: 程序名称为空";
    if (nameUtf8.size() > 256) return "ERROR: 程序名称过长";
    // UTF-8转宽字符
    int wlen = MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), NULL, 0);
    if (wlen <= 0 || wlen > 256) return "ERROR: 编码错误";
    std::wstring wname(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), &wname[0], wlen);
    // 调用DLL(根据配置选择白名单模式或全盘扫描模式)
    wchar_t msg[256] = { 0 };
    BOOL ok;
    if (g_baiqin_Cfg.runexeWhitelist != 0) {
        // 白名单模式: 白名单匹配 + SearchPath系统路径搜索
        ok = g_baiqin_pfnRunExe_RunByName(wname.c_str(), msg, 256);
    } else {
        // 全盘扫描模式: 枚举所有本地驱动器递归搜索,超时和跳过目录由配置决定
        DWORD timeout = (DWORD)g_baiqin_Cfg.runexeScanTimeout;
        BOOL skipHidden = (g_baiqin_Cfg.runexeSkipHidden != 0) ? TRUE : FALSE;
        ok = g_baiqin_pfnRunExe_FullScanRun(wname.c_str(), msg, 256, timeout, skipHidden);
    }
    // 结果转UTF-8
    std::string msgA;
    int mlen = WideCharToMultiByte(CP_UTF8, 0, msg, -1, NULL, 0, NULL, NULL);
    if (mlen > 1) {
        msgA.resize(mlen - 1);
        WideCharToMultiByte(CP_UTF8, 0, msg, -1, &msgA[0], mlen, NULL, NULL);
    }
    if (msgA.empty()) msgA = ok ? "启动成功" : "启动失败";
    return ok ? ("OK: " + msgA) : ("ERROR: " + msgA);
}

// ============================================================================
// 🐓 全盘扫描所有同名exe(关闭白名单时使用),自动去重存入白名单
// 返回: 路径列表(换行符分隔),供前端显示选择列表
// ============================================================================
std::string baiqin_RunExeScanAll(const std::string& nameUtf8) {
    // 防重复提交: 已在扫描中则直接拒绝,避免并发扫描
    bool expected = false;
    if (!g_baiqin_RunExeScanning.compare_exchange_strong(expected, true)) {
        return "ERROR: 正在扫描中，请稍候";
    }
    // RAII守卫: 函数任何路径退出(正常return/异常)都自动清除扫描状态
    struct ScanGuard {
        std::atomic<bool>& flag;
        ScanGuard(std::atomic<bool>& f) : flag(f) {}
        ~ScanGuard() { flag.store(false); }
    } guard(g_baiqin_RunExeScanning);
    if (!baiqin_LoadRunExeDll()) return "ERROR: 功能未启用(DLL缺失)";
    if (nameUtf8.empty()) return "ERROR: 程序名称为空";
    if (nameUtf8.size() > 256) return "ERROR: 程序名称过长";
    // UTF-8转宽字符
    int wlen = MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), NULL, 0);
    if (wlen <= 0 || wlen > 256) return "ERROR: 编码错误";
    std::wstring wname(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), &wname[0], wlen);
    // 调用DLL全盘扫描(收集所有匹配路径,自动存白名单)
    wchar_t paths[8192] = { 0 };
    DWORD timeout = (DWORD)g_baiqin_Cfg.runexeScanTimeout;
    BOOL skipHidden = (g_baiqin_Cfg.runexeSkipHidden != 0) ? TRUE : FALSE;
    int count = g_baiqin_pfnRunExe_FullScanFindAll(wname.c_str(), paths, 8192, timeout, skipHidden);
    if (count < 0) return "ERROR: 扫描失败";
    if (count == 0) return "ERROR: 未找到该程序";
    // 路径列表转UTF-8返回
    std::string result;
    int mlen = WideCharToMultiByte(CP_UTF8, 0, paths, -1, NULL, 0, NULL, NULL);
    if (mlen > 1) {
        result.resize(mlen - 1);
        WideCharToMultiByte(CP_UTF8, 0, paths, -1, &result[0], mlen, NULL, NULL);
    }
    return result;
}

// ============================================================================
// 🐓 按完整路径直接运行程序(多结果选择后调用)
// ============================================================================
std::string baiqin_RunExeByPath(const std::string& pathUtf8) {
    if (!baiqin_LoadRunExeDll()) return "ERROR: 功能未启用(DLL缺失)";
    if (pathUtf8.empty()) return "ERROR: 路径为空";
    if (pathUtf8.size() > MAX_PATH) return "ERROR: 路径过长";
    // UTF-8转宽字符
    int wlen = MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), (int)pathUtf8.size(), NULL, 0);
    if (wlen <= 0 || wlen > MAX_PATH) return "ERROR: 编码错误";
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), (int)pathUtf8.size(), &wpath[0], wlen);
    // 调用DLL按路径运行
    wchar_t msg[256] = { 0 };
    BOOL ok = g_baiqin_pfnRunExe_ExecuteByPath(wpath.c_str(), msg, 256);
    // 结果转UTF-8
    std::string msgA;
    int mlen = WideCharToMultiByte(CP_UTF8, 0, msg, -1, NULL, 0, NULL, NULL);
    if (mlen > 1) {
        msgA.resize(mlen - 1);
        WideCharToMultiByte(CP_UTF8, 0, msg, -1, &msgA[0], mlen, NULL, NULL);
    }
    if (msgA.empty()) msgA = ok ? "启动成功" : "启动失败";
    return ok ? ("OK: " + msgA) : ("ERROR: " + msgA);
}

// ============================================================================
// 🐓 查询当前是否正在全盘扫描(供前端页面加载时判断按钮状态)
// 返回: "1"=正在扫描, "0"=空闲
// 说明: 服务端全局原子变量,刷新页面/重新打开都能获取到真实状态
// ============================================================================
std::string baiqin_RunExeIsScanning() {
    return g_baiqin_RunExeScanning.load() ? "1" : "0";
}

// ============================================================================
// 🐓 白名单内查找所有匹配程序(开启白名单时使用,多结果供前端选择)
// 返回: 匹配项列表,每行格式 "显示名称|完整路径",换行符分隔
// 模糊匹配由 baiqin_config.ini 的 RunExeFuzzyMatch 配置控制
// ============================================================================
std::string baiqin_RunExeWhitelistScanAll(const std::string& nameUtf8) {
    if (!baiqin_LoadRunExeDll()) return "ERROR: 功能未启用(DLL缺失)";
    if (nameUtf8.empty()) return "ERROR: 程序名称为空";
    if (nameUtf8.size() > 256) return "ERROR: 程序名称过长";
    // UTF-8转宽字符
    int wlen = MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), NULL, 0);
    if (wlen <= 0 || wlen > 256) return "ERROR: 编码错误";
    std::wstring wname(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, nameUtf8.c_str(), (int)nameUtf8.size(), &wname[0], wlen);
    // 调用DLL在白名单内查找所有匹配项
    wchar_t items[8192] = { 0 };
    BOOL fuzzy = (g_baiqin_Cfg.runexeFuzzyMatch != 0) ? TRUE : FALSE;
    int count = g_baiqin_pfnRunExe_WhitelistFindAll(wname.c_str(), items, 8192, fuzzy);
    if (count < 0) return "ERROR: 查找失败";
    if (count == 0) return "ERROR: 白名单中未找到该程序";
    // 结果转UTF-8返回
    std::string result;
    int mlen = WideCharToMultiByte(CP_UTF8, 0, items, -1, NULL, 0, NULL, NULL);
    if (mlen > 1) {
        result.resize(mlen - 1);
        WideCharToMultiByte(CP_UTF8, 0, items, -1, &result[0], mlen, NULL, NULL);
    }
    return result;
}

// ============================================================================
// [19.10] 请求中断当前全盘扫描(调用DLL的RunExe_CancelScan)
// 返回: "OK: 已发送中断指令" 或错误消息
// 说明: DLL缺失或函数不存在时返回错误,不崩溃
// ============================================================================
std::string baiqin_RunExeCancelScan() {
    if (!baiqin_LoadRunExeDll()) return "ERROR: 功能未启用(DLL缺失)";
    if (!g_baiqin_pfnRunExe_CancelScan) return "ERROR: 当前DLL不支持中断功能";
    g_baiqin_pfnRunExe_CancelScan();
    return "OK: 已发送中断指令";
}

// ============================================================================
// 🐓 增量注入:向主控页HTML注入🐓按钮(位于输入框行☢旁边)+JS逻辑
// ============================================================================
// 设计原则:
//   - 不修改baiqin_MainPage()函数体,通过字符串包装注入,原有HTML零改动。
//   - 注入失败时(锚点未找到)原样返回,主控页正常显示,仅缺少🐓按钮(优雅降级)。
//   - 注入内容:①CSS样式 ②#runexepanel面板HTML ③🐓按钮 ④JS切换/列表/启动逻辑。
std::string baiqin_InjectRunExeButton(const std::string& html) {
    std::string h = html;

    // ---- 1. 注入🐓按钮到输入框行(☢通知按钮旁边) ----
    const char* btnAnchor = "&#9762;</button>";
    const char* runexeBtn = "<button class=\"mini\" id=\"runexe\" title=\"运行程序\">&#128019;</button>";
    size_t pos = h.find(btnAnchor);
    if (pos != std::string::npos) {
        h.insert(pos + strlen(btnAnchor), runexeBtn);
    }

    // ---- 2. 注入JS逻辑(在</script>前) ----
    // 根据白名单配置决定运行模式: 1=白名单直接运行, 0=全盘扫描多结果选择
    const char* jsAnchor = "</script>";
    std::string modeJs = "var RUNEXE_WHITELIST=" + std::to_string(g_baiqin_Cfg.runexeWhitelist) + ";\n";
    const char* runexeJs = R"REJS(
var reBtn=document.getElementById('runexe');
// 实际执行运行/扫描逻辑(由onclick在确认非扫描状态后调用)
function doRunExe(v){
  var ta=document.getElementById('ta');
  if(RUNEXE_WHITELIST===1){
    // 白名单模式: 先在白名单内查找所有匹配项,多结果让用户选择
    fetch('/runexewhitelistscan',{method:'POST',body:v,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
      if(s.indexOf('ERROR:')===0){
        // 白名单未找到,回退到系统PATH搜索(保持原有行为)
        fetch('/runexename',{method:'POST',body:v,cache:'no-store'}).then(function(r2){return r2.text();}).then(function(s2){
          alert(s2);
        }).catch(function(){alert('请求失败');});
        return;
      }
      var lines=s.split('\n').filter(function(l){return l.trim();});
      var items=lines.map(function(l){
        var idx=l.indexOf('|');
        if(idx>=0)return {label:l.substring(0,idx),path:l.substring(idx+1)};
        return {label:l,path:l};
      });
      if(items.length===0){alert('未找到该程序');return;}
      if(items.length===1){runExeByPath(items[0].path);return;}
      showSelector('白名单中找到'+items.length+'个匹配程序，请选择：',items);
    }).catch(function(){alert('请求失败');});
  }else{
    // 全盘扫描模式(按钮不禁用,扫描中可再次点击中断)
    ta.placeholder='正在全盘扫描，请稍候...';
    fetch('/runexescan',{method:'POST',body:v,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
      ta.placeholder='输入文字后点发送；或点☢弹窗通知';
      if(s.indexOf('ERROR:')===0){alert(s);return;}
      var paths=s.split('\n').filter(function(p){return p.trim();});
      if(paths.length===0){alert('未找到该程序');return;}
      if(paths.length===1){runExeByPath(paths[0]);return;}
      var items=paths.map(function(p){return {label:p,path:p};});
      showSelector('全盘扫描找到'+paths.length+'个同名程序，请选择：',items);
    }).catch(function(){
      ta.placeholder='输入文字后点发送';
      alert('请求失败');
    });
  }
}
reBtn.onclick=function(){
  var ta=document.getElementById('ta');
  var v=ta.value.trim();
  // 点击时先查询扫描状态:正在扫描则弹窗确认中断,否则正常执行
  fetch('/runexescanning',{cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    if(s.trim()==='1'){
      // 正在扫描中,弹窗确认是否中断
      if(confirm('正在全盘扫描中，是否中断当前扫描？')){
        fetch('/runexecancel',{method:'POST',cache:'no-store'}).then(function(r2){return r2.text();}).then(function(s2){
          alert(s2);
        }).catch(function(){alert('中断请求失败');});
      }
      return;
    }
    // 未在扫描,正常执行
    if(!v){ta.placeholder='请输入文件名含后缀,如 notepad.exe / 报告.txt';return;}
    doRunExe(v);
  }).catch(function(){
    // 状态查询失败时降级直接执行
    if(!v){ta.placeholder='请输入文件名含后缀,如 notepad.exe / 报告.txt';return;}
    doRunExe(v);
  });
};
function runExeByPath(path){
  fetch('/runexebypath',{method:'POST',body:path,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    alert(s);
  }).catch(function(){alert('请求失败');});
}
function showSelector(title,items){
  var old=document.getElementById('rex_sel');
  if(old)document.body.removeChild(old);
  var panel=document.createElement('div');
  panel.id='rex_sel';
  panel.style.cssText='position:fixed;top:0;left:0;width:100%;height:100%;background:rgba(0,0,0,0.85);z-index:9999;display:flex;flex-direction:column;align-items:center;justify-content:center;padding:20px;box-sizing:border-box;';
  var t=document.createElement('div');
  t.style.cssText='color:#fff;font-size:16px;margin-bottom:15px;text-align:center;';
  t.textContent=title;
  panel.appendChild(t);
  var list=document.createElement('div');
  list.style.cssText='width:100%;max-width:560px;max-height:60vh;overflow-y:auto;';
  items.forEach(function(it,i){
    var btn=document.createElement('button');
    btn.style.cssText='width:100%;padding:12px;margin:5px 0;background:#2a2a2a;color:#fff;border:1px solid #444;border-radius:8px;font-size:13px;text-align:left;word-break:break-all;cursor:pointer;';
    btn.textContent=(i+1)+'. '+it.label;
    btn.onclick=function(){document.body.removeChild(panel);runExeByPath(it.path);};
    list.appendChild(btn);
  });
  panel.appendChild(list);
  var cancelBtn=document.createElement('button');
  cancelBtn.style.cssText='margin-top:15px;padding:10px 40px;background:#555;color:#fff;border:none;border-radius:8px;cursor:pointer;font-size:14px;';
  cancelBtn.textContent='取消';
  cancelBtn.onclick=function(){document.body.removeChild(panel);};
  panel.appendChild(cancelBtn);
  document.body.appendChild(panel);
}
)REJS";
    std::string fullJs = modeJs + runexeJs;
    pos = h.rfind(jsAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, fullJs);
    }

    return h;
}
// ============================================================================
// 😃 增量注入:向主控页HTML注入😃按钮(位于输入框行☢旁边)+JS逻辑
// ============================================================================
// 设计原则:
//   - 不修改baiqin_MainPage()函数体,通过字符串包装注入,原有HTML零改动。
//   - 注入失败时(锚点未找到)原样返回,主控页正常显示,仅缺少😃按钮(优雅降级)。
//   - 注入内容:①😃按钮 ②JS:点击取输入框进程名 -> POST /killproc -> alert结果
//   - DLL缺失时按钮置灰且不可按(disabled,/killprocstatus返回0),功能失效但不影响主程序。
std::string baiqin_InjectKillProcButton(const std::string& html) {
    std::string h = html;

    // ---- 1. 注入😃按钮到输入框行(☢通知按钮旁边) ----
    const char* btnAnchor = "&#9762;</button>";
    const char* killBtn = "<button class=\"mini\" id=\"killproc\" title=\"强制结束进程\">&#128515;</button>";
    size_t pos = h.find(btnAnchor);
    if (pos != std::string::npos) {
        h.insert(pos + strlen(btnAnchor), killBtn);
    }

    // ---- 2. 注入JS逻辑(在</script>前) ----
    // 点击😃: 取输入框进程名 -> POST /killproc -> alert结果; 探测DLL可用性,缺失则置灰
    const char* jsAnchor = "</script>";
    const char* killJs = R"REJS(
var kpBtn=document.getElementById('killproc');
// 防重叠样式: 行内按钮禁止压缩, 保证☢/😃/🐓/发送按钮不重叠
var kpStyle=document.createElement('style');
kpStyle.textContent='#row .mini{flex-shrink:0;}#killproc:disabled{background:#666;opacity:0.35;cursor:default;}';
document.head.appendChild(kpStyle);
// iOS 风格 toast (持续1.63s, 不阻塞网页)
function showKillToast(msg){
  var w=document.getElementById('killToastWrap');
  if(!w){w=document.createElement('div');w.id='killToastWrap';
    w.style.cssText='position:fixed;top:24px;left:50%;transform:translateX(-50%);z-index:9999;pointer-events:none;max-width:90vw;';
    document.body.appendChild(w);}
  var t=document.createElement('div');
  t.style.cssText='background:#fff;color:#1c1c1e;border-radius:16px;padding:12px 20px;font-size:15px;line-height:1.4;box-shadow:0 8px 30px rgba(0,0,0,.16),0 2px 8px rgba(0,0,0,.08);opacity:0;transform:translateY(-10px) scale(.96);transition:opacity .28s ease,transform .28s ease;max-width:100%;word-break:break-word;text-align:center;pointer-events:none;user-select:none;margin-bottom:8px;';
  t.textContent=msg;w.appendChild(t);
  requestAnimationFrame(function(){requestAnimationFrame(function(){t.style.opacity='1';t.style.transform='translateY(0) scale(1)';});});
  setTimeout(function(){t.style.opacity='0';t.style.transform='translateY(-10px) scale(.96)';
    setTimeout(function(){if(t.parentNode)t.parentNode.removeChild(t);},320);},1630);
}
function doKillProc(v){
  fetch('/killproc',{method:'POST',body:v,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){showKillToast(s);}).catch(function(){showKillToast('请求失败');});
}
if(kpBtn){
  kpBtn.onclick=function(){
    var ta=document.getElementById('ta');
    var v=ta.value.trim();
    if(!v){ta.placeholder='请输入要结束的进程名,如 notepad 或 notepad.exe';return;}
    if(!confirm('确定要强制结束进程 "'+v+'" 吗？'))return;
    doKillProc(v);
  };
  // DLL可用性探测: 不可用时置灰且不可按(disabled), 功能失效但不影响主程序
  fetch('/killprocstatus',{cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    if(s.trim()!=='1'){kpBtn.disabled=true;kpBtn.style.opacity='0.35';kpBtn.title='功能未启用(ProcessKillHelper.dll缺失)';}
  }).catch(function(){});
}
)REJS";
    pos = h.rfind(jsAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, killJs);
    }

    return h;
}

// ============================================================================
// ⌘ CMD按钮: 位于☢按钮左边, 圆形, 点击弹出命令输入框, 静默执行并回显结果
// ============================================================================
std::string baiqin_InjectCommandButton(const std::string& html) {
    std::string h = html;
    // 按钮插在 ☢ 按钮(<button class="mini warn" id="notify">) 之前
    const char* anchor = "<button class=\"mini warn\" id=\"notify\"";
    const char* cmdBtn  = "<button class=\"mini cmdbtn\" id=\"cmdrun\" title=\"CMD命令\">&#9000;</button>";
    size_t pos = h.find(anchor);
    if (pos != std::string::npos) {
        h.insert(pos, cmdBtn);
    }
    // JS: 弹窗输入命令 -> POST /cmd -> 显示结果; 探测DLL缺失则置灰
    const char* jsAnchor = "</script>";
    const char* cmdJs = R"REJS(
var cmdBtn=document.getElementById('cmdrun');
var cmdStyle=document.createElement('style');
cmdStyle.textContent='.cmdbtn{font-family:Consolas,monospace;font-weight:bold;font-size:13px;}'
  +'#cmdrun:disabled{background:#666;opacity:0.35;cursor:default;}'
  +'#cmdDlg{position:fixed;inset:0;background:rgba(0,0,0,.5);z-index:1000;display:none;align-items:center;justify-content:center;padding:16px;}'
  +'#cmdDlg.show{display:flex;}'
  +'#cmdDlg .box{background:#fff;border-radius:12px;width:100%;max-width:480px;max-height:85vh;display:flex;flex-direction:column;overflow:hidden;}'
  +'#cmdDlg .hd{padding:14px 16px;font-size:16px;font-weight:bold;border-bottom:1px solid #eee;}'
  +'#cmdDlg .bd{padding:12px 16px;overflow:auto;flex:1;}'
  +'#cmdDlg textarea{width:100%;box-sizing:border-box;height:70px;border:1px solid #ccc;border-radius:8px;padding:8px;font-family:Consolas,monospace;font-size:13px;}'
  +'#cmdDlg pre{background:#1e1e1e;color:#d4d4d4;border-radius:8px;padding:10px;font-size:12px;white-space:pre-wrap;word-break:break-all;max-height:220px;overflow:auto;margin-top:8px;}';
document.head.appendChild(cmdStyle);
var dlg=document.createElement('div');
dlg.id='cmdDlg';
dlg.innerHTML='<div class="box"><div class="hd">CMD 远程执行</div><div class="bd">'
  +'<textarea id="cmdInput" placeholder="输入CMD命令, 如: ipconfig 或 dir C:\\"></textarea>'
  +'<pre id="cmdOut" style="display:none"></pre>'
  +'<div style="margin-top:10px;display:flex;gap:8px;justify-content:flex-end;">'
  +'<button id="cmdCancel" style="padding:8px 16px;border:1px solid #ccc;border-radius:8px;background:#fff;cursor:pointer;">关闭</button>'
  +'<button id="cmdGo" style="padding:8px 16px;border:none;border-radius:8px;background:#2563eb;color:#fff;cursor:pointer;">执行</button>'
  +'</div></div></div>';
document.body.appendChild(dlg);
var cmdInp=document.getElementById('cmdInput');
var cmdOut=document.getElementById('cmdOut');
document.getElementById('cmdCancel').onclick=function(){dlg.classList.remove('show');};
dlg.onclick=function(e){if(e.target===dlg)dlg.classList.remove('show');};
document.getElementById('cmdGo').onclick=function(){
  var v=cmdInp.value.trim();
  if(!v){cmdOut.style.display='block';cmdOut.textContent='(请输入命令)';return;}
  cmdOut.style.display='block';cmdOut.textContent='执行中...';
  fetch('/cmd',{method:'POST',body:v,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    cmdOut.textContent=s;
  }).catch(function(){cmdOut.textContent='请求失败';});
};
if(cmdBtn){
  cmdBtn.onclick=function(){dlg.classList.add('show');cmdInp.value='';cmdOut.style.display='none';setTimeout(function(){cmdInp.focus();},50);};
  fetch('/cmdstatus',{cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    if(s.trim()!=='1'){cmdBtn.disabled=true;cmdBtn.style.opacity='0.35';cmdBtn.title='功能未启用(BaiqinLANCommand.dll缺失)';}
  }).catch(function(){});
}
)REJS";
    pos = h.rfind(jsAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, cmdJs);
    }
    return h;
}
// ============================================================================
// 🎁 增量注入: 向主控页HTML注入🎁按钮(位于☢按钮左侧)+JS逻辑
// ============================================================================
// 设计原则:
//   - 不修改baiqin_MainPage()函数体, 通过字符串包装注入, 原有HTML零改动。
//   - 点击🎁跳转到文件互传网站(http://主机IP:FileSharePort/), 端口取自baiqin_config.ini。
//   - 注入失败时(锚点未找到)原样返回, 主控页正常显示, 仅缺少🎁按钮(优雅降级)。
std::string baiqin_InjectFileShareButton(const std::string& html) {
    std::string h = html;
    // 🎁文件互传按钮已迁移到 ⋮ 更多菜单内(见 baiqin_InjectMoreMenu), 此处只注入端口变量+跳转逻辑
    const char* jsAnchor = "</script>";
    std::string modeJs = "var FILESHARE_PORT=" + std::to_string(g_baiqin_Cfg.filesharePort) + ";\r\n";
    modeJs += "var PROCMGMT_PORT=" + std::to_string(g_baiqin_Cfg.processMgmtPort) + ";\r\n";
    // 菜单点击绑定放在 InjectMoreMenu 中(那时菜单DOM才存在)
    const char* fsJs = "";
    size_t pos = h.rfind(jsAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, modeJs + fsJs);
    }
    return h;
}

// ============================================================================
// ⋮ 更多菜单: 在🌙按钮左侧注入⋮按钮
//   - 优先模式: BaiqinMenuNavLoader.dll 可用时, 点击⋮直接跳转到 /MenuNav 子站
//     (不开放新端口, 复用主远控端口同端口不同路径)
//   - 降级模式: DLL 缺失时, 点击⋮弹出传统下拉菜单(含🎁文件互传)
// ============================================================================
std::string baiqin_InjectMoreMenu(const std::string& html) {
    std::string h = html;
    // 1. ⋮ 按钮插在 b-wallpaper 之前
    const char* wpAnchor = "<button class=\"btn\" id=\"b-wallpaper\"";
    const char* moreBtn = "<button class=\"btn\" id=\"b-more\" title=\"更多\">&#8942;</button>";
    size_t pos = h.find(wpAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, moreBtn);
    }
    // 2. 菜单CSS+HTML+JS 插在 </body> 前
    const char* bodyAnchor = "</body>";
    std::string menuHtml = R"MENU(
<style>
#moreMenu{position:fixed;bottom:96px;left:50%;transform:translateX(-50%);z-index:999;background:#fff;border-radius:12px;box-shadow:0 4px 24px rgba(0,0,0,.22);display:none;overflow:hidden;min-width:170px}
#moreMenu.show{display:block}
#moreMenu .mi{display:flex;align-items:center;gap:10px;padding:13px 16px;cursor:pointer;font-size:15px;color:#333}
#moreMenu .mi:active{background:#f0f4ff}
#moreMenu .mi .ic{font-size:19px;width:22px;text-align:center}
</style>
<div id="moreMenu">
  <div class="mi" id="mi-fileshare"><span class="ic">&#127873;</span><span>文件互传</span></div>
  <div class="mi" id="mi-cmd"><span class="ic">&#9000;</span><span>CMD 命令面板</span></div>
  <div class="mi" id="mi-procmgmt"><span class="ic">&#128202;</span><span>进程管理</span></div>
  <div class="mi" id="mi-bq02"><span class="ic">&#128421;</span><span>全屏终端</span></div>
</div>
<div id="cmdDlg2" style="position:fixed;inset:0;background:rgba(0,0,0,.5);z-index:1001;display:none;align-items:center;justify-content:center;padding:16px;">
  <div style="background:#fff;border-radius:12px;width:100%;max-width:480px;max-height:85vh;display:flex;flex-direction:column;overflow:hidden;">
    <div style="padding:14px 16px;font-size:16px;font-weight:bold;border-bottom:1px solid #eee;color:#333;">CMD 远程执行</div>
    <div style="padding:12px 16px;overflow:auto;flex:1;">
      <textarea id="cmdInput2" style="width:100%;box-sizing:border-box;height:70px;border:1px solid #ccc;border-radius:8px;padding:8px;font-family:Consolas,monospace;font-size:13px;" placeholder="输入CMD命令, 如: ipconfig"></textarea>
      <pre id="cmdOut2" style="display:none;background:#1e1e1e;color:#d4d4d4;border-radius:8px;padding:10px;font-size:12px;white-space:pre-wrap;word-break:break-all;max-height:220px;overflow:auto;margin-top:8px;"></pre>
      <div style="margin-top:10px;display:flex;gap:8px;justify-content:flex-end;">
        <button id="cmdCancel2" style="padding:8px 16px;border:1px solid #ccc;border-radius:8px;background:#fff;cursor:pointer;color:#333;">关闭</button>
        <button id="cmdGo2" style="padding:8px 16px;border:none;border-radius:8px;background:#2563eb;color:#fff;cursor:pointer;">执行</button>
      </div>
    </div>
  </div>
</div>
<script>
// ⋮ 调用逻辑: 探测菜单导航子站可用性, 可用则跳转, 缺失则降级传统下拉菜单
var moreBtn=document.getElementById('b-more');
var moreMenu=document.getElementById('moreMenu');
var menuNavReady=false; // 菜单导航子站是否可用
function refreshMenuNavStatus(){
  fetch('/menunavstatus',{cache:'no-store'}).then(function(r){return r.text();}).then(function(s){
    menuNavReady=(s.trim()==='1');
  }).catch(function(){menuNavReady=false;});
}
refreshMenuNavStatus();
// 打开后周期性刷新(每 3 秒), 确保 DLL 加载状态变化时按钮行为实时更新
setInterval(refreshMenuNavStatus, 3000);
if(moreBtn&&moreMenu){
  moreBtn.onclick=function(e){
    e.stopPropagation();
    // 优先跳转菜单导航子站; 不可用时降级为传统下拉菜单
    if(menuNavReady){
      window.location.href='/MenuNav';
    }else{
      moreMenu.classList.toggle('show');
    }
  };
  moreMenu.onclick=function(e){e.stopPropagation();};
  document.addEventListener('click',function(){moreMenu.classList.remove('show');});
}
var fsItem=document.getElementById('mi-fileshare');
if(fsItem){
  fsItem.onclick=function(){window.location.href='http://'+location.hostname+':'+FILESHARE_PORT+'/';};
}
var pmItem=document.getElementById('mi-procmgmt');
if(pmItem){
  pmItem.onclick=function(){window.location.href='http://'+location.hostname+':'+PROCMGMT_PORT+'/';};
}
// 全屏终端: 同端口跳转到 /Baiqin02 全屏终端调度子站(与菜单导航子站保持同一入口)
var bq02Item=document.getElementById('mi-bq02');
if(bq02Item){
  bq02Item.onclick=function(){window.location.href='/Baiqin02';};
}
var mcItem=document.getElementById('mi-cmd');
if(mcItem){
  mcItem.onclick=function(){
    var dlg=document.getElementById('cmdDlg2');
    if(!dlg){return;}
    dlg.classList.add('show');
    var ci=document.getElementById('cmdInput2');
    if(ci){ci.value='';ci.focus();}
    var co=document.getElementById('cmdOut2');
    if(co){co.style.display='none';}
  };
}
// CMD 弹窗关闭/执行逻辑
var cmdDlg2=document.getElementById('cmdDlg2');
if(cmdDlg2){
  cmdDlg2.onclick=function(e){if(e.target===cmdDlg2)cmdDlg2.classList.remove('show');};
  var cc2=document.getElementById('cmdCancel2');
  if(cc2){cc2.onclick=function(){cmdDlg2.classList.remove('show');};}
  var cg2=document.getElementById('cmdGo2');
  if(cg2){cg2.onclick=function(){
    var ci2=document.getElementById('cmdInput2');
    var co2=document.getElementById('cmdOut2');
    if(!ci2||!co2)return;
    var v=ci2.value.trim();
    if(!v){co2.style.display='block';co2.textContent='(请输入命令)';return;}
    co2.style.display='block';co2.textContent='执行中...';
    fetch('/cmd',{method:'POST',body:v,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){co2.textContent=s;}).catch(function(){co2.textContent='请求失败';});
  };}
}
</script>
)MENU";
    pos = h.rfind(bodyAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, menuHtml);
    }
    return h;
}

// 前置声明: baiqin_InjectWallpaperButton 定义在本函数之后, 需先声明才能在 baiqin_BuildMainPage 中调用
std::string baiqin_InjectWallpaperButton(const std::string& html);

// ============================================================================
// 主控页构建: 依次应用各增量注入器(替代原深层嵌套调用链, 优化可读性)
//   注入顺序很重要: 先注入各功能按钮, 最后注入⋮菜单(依赖 FILESHARE_PORT 等变量)
// ============================================================================
std::string baiqin_BuildMainPage() {
    std::string html = baiqin_MainPage();
    html = baiqin_InjectRunExeButton(html);
    html = baiqin_InjectFileShareButton(html);
    html = baiqin_InjectKillProcButton(html);
    // [2026-09-28] 按网站截图要求移除输入框行左侧的⌨(cmdrun/CMD命令)按钮, 故不再注入
    // html = baiqin_InjectCommandButton(html);
    html = baiqin_InjectWallpaperButton(html);
    html = baiqin_InjectMoreMenu(html);
    return html;
}

// ============================================================================
// 🌙 增量注入: 向主控页HTML注入🌙按钮(位于喇叭🔊按钮左侧)+JS逻辑
//   - 点击🌙跳转到壁纸网站(http://主机IP:WallpaperPort/), 端口取自baiqin_config.ini。
//   - 轮询 /wallpaperstatus, 壁纸服务未运行时按钮置灰不可点。
// ============================================================================
std::string baiqin_InjectWallpaperButton(const std::string& html) {
    std::string h = html;
    // 插在喇叭按钮(b-audio)之前 => ... 😊 🌙 🔊 ⌨ ...
    const char* audioAnchor = "<button class=\"btn\" id=\"b-audio\">";
    const char* wpBtn = "<button class=\"btn\" id=\"b-wallpaper\" title=\"远程壁纸\">&#127769;</button>";
    size_t pos = h.find(audioAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, wpBtn);
    }
    // JS: 轮询状态 + 跳转
    const char* jsAnchor = "</script>";
    std::string wpJsHead = "var WALLPAPER_PORT=" + std::to_string(g_baiqin_Cfg.wallpaperPort) + ";\r\n";
    const char* wpJs = R"WPJS(
var wpBtn=document.getElementById('b-wallpaper');
function refreshWpStatus(){
  fetch('/wallpaperstatus').then(function(r){return r.text();}).then(function(t){
    if(!wpBtn)return;
    if(t.trim()==='1'){
      wpBtn.style.opacity='1';wpBtn.style.pointerEvents='auto';
      wpBtn.onclick=function(){window.location.href='http://'+location.hostname+':'+WALLPAPER_PORT+'/';};
    }else{
      wpBtn.style.opacity='0.35';wpBtn.style.pointerEvents='none';
      wpBtn.onclick=null;
    }
  }).catch(function(){});
}
refreshWpStatus();
setInterval(refreshWpStatus, 2000);
)WPJS";
    pos = h.rfind(jsAnchor);
    if (pos != std::string::npos) {
        h.insert(pos, wpJsHead + wpJs);
    }
    return h;
}

// 检测 LANRemoteWallpaperServer.exe 是否在运行
static bool baiqin_IsWallpaperRunning() {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"LANRemoteWallpaperServer.exe") == 0) {
                found = true; break;
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return found;
}
// ============================================================================
// [20]  / Client Request Router (keep-alive )
// ============================================================================
//  RAII :ClientThread  ReleaseSemaphore
struct BaiqinThreadGuard {
    HANDLE sem;
    explicit BaiqinThreadGuard(HANDLE s) : sem(s) {}
    ~BaiqinThreadGuard() { if (sem) ReleaseSemaphore(sem, 1, NULL); }
};
// 高危请求通知: 提取客户端IP, 通过 WM_COPYDATA 发送给主控程序
// 仅 RunExe 类高危操作调用, 键鼠模拟不调用
static void baiqin_NotifyMasterHighRisk(SOCKET s, const char* action) {
    if (!action) return;
    // 提取客户端IP
    char clientIP[64] = "未知";
    sockaddr_in addr;
    int addrLen = sizeof(addr);
    if (getpeername(s, (sockaddr*)&addr, &addrLen) == 0) {
        if (inet_ntop(AF_INET, &addr.sin_addr, clientIP, sizeof(clientIP)) == NULL) {
            strcpy_s(clientIP, "未知");
        }
    }
    // 统一日志: 高危请求记录IP与操作
    {
        char lb[320];
        snprintf(lb, sizeof(lb), "高危请求: %s  %s", clientIP, action);
        BqLog_Write(lb);
    }
    // 查找托盘窗口
    HWND hTray = FindWindowW(L"BaiqinLANRemoteControlMasterWnd", NULL);
    if (!hTray) return;  // 主控程序未运行, 不通知
    // 组装数据: "客户端IP\t操作详情" (UTF-16 LE)
    wchar_t dataBuf[512] = { 0 };
    wchar_t wIP[64] = { 0 };
    wchar_t wAction[256] = { 0 };
    MultiByteToWideChar(CP_UTF8, 0, clientIP, -1, wIP, 64);
    MultiByteToWideChar(CP_UTF8, 0, action, -1, wAction, 256);
    _snwprintf_s(dataBuf, 512, _TRUNCATE, L"%s\t%s", wIP, wAction);
    // 发送 WM_COPYDATA
    COPYDATASTRUCT cds;
    cds.dwData = 1;  // 高危日志标识
    cds.cbData = (DWORD)((wcslen(dataBuf) + 1) * sizeof(wchar_t));
    cds.lpData = dataBuf;
    SendMessageW(hTray, WM_COPYDATA, (WPARAM)NULL, (LPARAM)&cds);
}

void baiqin_ClientThread(SOCKET s) {
    BaiqinThreadGuard guard(g_baiqin_ThreadSem);   // :
    // 统一日志: 设备IP连接
    {
        char cip[64] = "?";
        sockaddr_in ca; int clen = sizeof(ca);
        if (getpeername(s, (sockaddr*)&ca, &clen) == 0)
            inet_ntop(AF_INET, &ca.sin_addr, cip, sizeof(cip));
        char lb[128]; snprintf(lb, sizeof(lb), "设备连接: %s", cip);
        BqLog_Write(lb);
    }
    //  TCP_NODELAY
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&nodelay, sizeof(nodelay));
    //  keep-alive (/)
    DWORD to = BAIQIN_KEEPALIVE_MS;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&to, sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&to, sizeof(to));
    // : socket (HTTP )
    while (g_baiqin_Running.load()) {
        std::string req = baiqin_ReadRequest(s);
        if (req.empty()) break;
        size_t sp1 = req.find(' ');
        size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : req.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) {
            baiqin_Respond(s, 400, "text/plain", "Bad Request", false);
            break;
        }
        std::string method = req.substr(0, sp1);
        std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
        size_t q = path.find('?');
        if (q != std::string::npos) path = path.substr(0, q);
        size_t hh = req.find("\r\n\r\n");
        std::string body = (hh != std::string::npos) ? req.substr(hh + 4) : "";
        bool ka = !baiqin_ReqWantClose(req);
        // (/) socket()
        if (method == "GET" && path == "/stream") { baiqin_HandleStream(s); return; }
        if (method == "GET" && path == "/audio")  { baiqin_HandleAudioStream(s); return; }
        if (method == "GET" && path == "/video")  { baiqin_HandleVideoStream(s); return; }
        try {
            if (method == "GET" && (path == "/" || path == "/index.html")) {
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_BuildMainPage(), ka);
            }
            else if (method == "GET" && (path == "/MenuNav" || path == "/menunav")) {
                // 🧭 菜单导航子站(同端口不同路径, 不开放新端口)
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_MenuNavPage(), ka);
            }
            else if (method == "GET" && path == "/menunavstatus") {
                // 菜单导航子站可用性: 1=DLL可用(⋮跳转/MenuNav), 0=缺失(⋮回退传统菜单)
                baiqin_Respond(s, 200, "text/plain", baiqin_MenuNavStatus(), ka);
            }
            else if (method == "GET" && (path == "/BaiqinRegedit" || path == "/baiqinregedit")) {
                // 🌍 注册表编辑器子站(同端口不同路径, 不开放新端口)
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_RegeditPage(), ka);
            }
            else if (method == "GET" && path == "/baiqinregeditstatus") {
                // 注册表编辑器子站可用性: 1=DLL可用, 0=缺失(返回兜底提示页)
                baiqin_Respond(s, 200, "text/plain", baiqin_RegeditStatus(), ka);
            }
            else if (method == "POST" && (path == "/BaiqinRegedit/api" || path == "/baiqinregedit/api")) {
                // 🌍 注册表编辑器 API(枚举/保存/删除, 表单编码 -> JSON, 由 BaiqinRegeditPage.dll 处理)
                baiqin_Respond(s, 200, "application/json; charset=utf-8", baiqin_RegeditApi(body), ka);
            }
            else if (method == "GET" && (path == "/CountdownExecutionCommand" || path == "/countdownexecutioncommand")) {
                // ⏱ 倒计时执行脚本子站(同端口不同路径, 不开放新端口); 按 User-Agent 区分 PC / 移动端页面
                bool cdMobile = false;
                {
                    size_t uaPos = req.find("User-Agent:");
                    if (uaPos == std::string::npos) uaPos = req.find("user-agent:");
                    if (uaPos != std::string::npos) {
                        size_t eol = req.find("\r\n", uaPos);
                        std::string ua = req.substr(uaPos, eol == std::string::npos ? std::string::npos : eol - uaPos);
                        for (size_t i = 0; i < ua.size(); ++i) ua[i] = (char)tolower((unsigned char)ua[i]);
                        if (ua.find("mobile") != std::string::npos || ua.find("android") != std::string::npos ||
                            ua.find("iphone") != std::string::npos || ua.find("ipad") != std::string::npos ||
                            ua.find("phone") != std::string::npos) cdMobile = true;
                    }
                }
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_CountdownPage(cdMobile), ka);
            }
            else if (method == "GET" && path == "/countdownstatus") {
                // 倒计时子站可用性: 1=DLL可用, 0=缺失(返回兜底提示页)
                baiqin_Respond(s, 200, "text/plain", baiqin_CountdownStatus(), ka);
            }
            else if (method == "POST" && (path == "/CountdownExecutionCommand/api" || path == "/countdownexecutioncommand/api")) {
                // ⏱ 倒计时 API(status/start/pause/resume/stop/runNow, 表单编码 -> JSON, 由 DLL 处理)
                baiqin_Respond(s, 200, "application/json; charset=utf-8", baiqin_CountdownApi(body), ka);
            }
            else if (method == "GET" && (path == "/BaiqinMacroRecord" || path == "/baiqinmacrorecord")) {
                // 🔴 键鼠宏录制回放子站(同端口不同路径, 不开放新端口)
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_MacroRecordPage(), ka);
            }
            else if (method == "GET" && path == "/baiqinmacrorecordstatus") {
                // 键鼠宏子站可用性: 1=DLL可用, 0=缺失(返回兜底提示页)
                baiqin_Respond(s, 200, "text/plain", baiqin_MacroRecordStatus(), ka);
            }
            else if (method == "POST" && (path == "/BaiqinMacroRecord/api" || path == "/baiqinmacrorecord/api")) {
                // 🔴 键鼠宏 API(录制/停止/回放/停止回放, 表单编码 -> JSON, 由 BaiqinMacroRecord.dll 处理)
                baiqin_Respond(s, 200, "application/json; charset=utf-8", baiqin_MacroRecordApi(body), ka);
            }
            else if (method == "GET" && (path == "/Music" || path == "/music")) {
                // 🎵 音乐子站(同端口不同路径, 不开放新端口; 页面由 BaiqinMusic.dll 渲染)
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_MusicPage(), ka);
            }
            else if (method == "GET" && path == "/musicstatus") {
                // 音乐子站可用性: 1=DLL可用, 0=缺失(返回兜底提示页)
                baiqin_Respond(s, 200, "text/plain", baiqin_MusicStatus(), ka);
            }
            else if (method == "POST" && (path == "/Music/api" || path == "/music/api")) {
                // 🎵 音乐 API(列表/状态/播放/暂停/切歌/定位/音量/静音/模式/刷新/自检)
                baiqin_Respond(s, 200, "application/json; charset=utf-8", baiqin_MusicApi(body), ka);
            }
            else if (method == "GET" && (path == "/Baiqin02" || path == "/baiqin02")) {
                // 🖥 全屏终端调度子站(同端口不同路径, 不开放新端口; 页面由 Baiqin02.dll 渲染)
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_Baiqin02Page(), ka);
            }
            else if (method == "GET" && path == "/baiqin02status") {
                // 全屏终端子站可用性: 1=DLL可用, 0=缺失(返回兜底提示页)
                baiqin_Respond(s, 200, "text/plain", baiqin_Baiqin02Status(), ka);
            }
            else if (method == "POST" && (path == "/Baiqin02/api" || path == "/baiqin02/api")) {
                // 🖥 全屏终端调度 API(启动/停止/状态; 由 Baiqin02.dll 处理)
                std::string act = baiqin_Baiqin02Action(body);
                std::string resp02 = baiqin_Baiqin02Api(body);
                if (act == "start" || act == "stop") {
                    // 启动/停止属高危动作: 走既有高危通道通知主控端(内部记录来源IP与操作)
                    baiqin_NotifyMasterHighRisk(s, act == "start" ? "全屏客户端启动" : "全屏客户端停止");
                    if (resp02.find("\"ok\":0") != std::string::npos) {
                        char clientIP[64] = "未知";
                        sockaddr_in addr02;
                        int addr02Len = (int)sizeof(addr02);
                        if (getpeername(s, (sockaddr*)&addr02, &addr02Len) == 0) {
                            if (inet_ntop(AF_INET, &addr02.sin_addr, clientIP, sizeof(clientIP)) == NULL) {
                                strcpy_s(clientIP, "未知");
                            }
                        }
                        char lb[640];
                        snprintf(lb, sizeof(lb), "Baiqin02 调度失败: ip=%s action=%s resp=%s",
                                 clientIP, act.c_str(), resp02.c_str());
                        BqLog_Write(lb);
                    }
                }
                baiqin_Respond(s, 200, "application/json; charset=utf-8", resp02, ka);
            }
            else if (method == "GET" && (path == "/BaiqinMacroRecord/frame" || path == "/baiqinmacrorecord/frame")) {
                // 🔴 键鼠宏子站屏幕渲染帧(由 BaiqinMacroRecord.dll 调用 BaiqinStreamGuard.dll 采集)
                baiqin_MacroFrame(s);
                return;   // 二进制响应内部自行结束(非 keep-alive)
            }
            else if (method == "GET" && (path == "/BaiqinMacroRecord/audio" || path == "/baiqinmacrorecord/audio")) {
                // 🔴 键鼠宏子站音频流(由 BaiqinMacroRecord.dll 调用 BaiqinStreamGuard.dll Loopback 采集)
                baiqin_MacroAudioStream(s);
                return;   // 流式响应, 连接保持到客户端断开
            }
            else if (method == "GET" && path == "/info") {
                std::string info = std::to_string(GetSystemMetrics(SM_CXSCREEN)) + ","
                    + std::to_string(GetSystemMetrics(SM_CYSCREEN)) + ","
                    + std::to_string(g_baiqin_Cfg.dotSize);
                baiqin_Respond(s, 200, "text/plain", info, ka);
            }
            else if (method == "GET" && path == "/streaminfo") {
                baiqin_Respond(s, 200, "application/json; charset=utf-8", baiqin_StreamInfoJson(), ka);
            }
            else if (method == "POST" && path == "/mirrorrect") {
                baiqin_UpdateMirrorRect(body);
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "GET" && path == "/wallpaperstatus") {
                baiqin_Respond(s, 200, "text/plain", baiqin_IsWallpaperRunning() ? "1" : "0", ka);
            }
            else if (method == "GET" && path == "/cursor") {
                POINT p; GetCursorPos(&p);
                baiqin_Respond(s, 200, "text/plain", std::to_string(p.x) + "," + std::to_string(p.y), ka);
            }
            else if (method == "GET" && path == "/k03.png") {
                WCHAR szExeDir[MAX_PATH] = {0};
                GetModuleFileNameW(NULL, szExeDir, MAX_PATH);
                LPWSTR p = wcsrchr(szExeDir, L'\\'); if (p) p[1] = L'\0';
                WCHAR szPng[MAX_PATH] = {0}; wsprintfW(szPng, L"%sk03.png", szExeDir);
                HANDLE hf = CreateFileW(szPng, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (hf == INVALID_HANDLE_VALUE) { baiqin_Respond(s, 404, "text/plain", "no k03.png", ka); }
                else {
                    DWORD sz = GetFileSize(hf, NULL);
                    std::string body; body.resize(sz);
                    DWORD rd = 0; BOOL brd = ReadFile(hf, &body[0], sz, &rd, NULL); (void)brd;
                    CloseHandle(hf);
                    baiqin_Respond(s, 200, "image/png", body, ka);
                }
            }
            else if (method == "GET" && path == "/favicon.ico") {
                baiqin_ServeFavicon(s, ka);
            }
            else if (method == "GET" && path == "/settings") {
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_SettingsPage(), ka);
            }
            else if (method == "POST" && path == "/move") {
                size_t c = body.find(',');
                if (c != std::string::npos) baiqin_MoveCursorAbsolute(atoi(body.c_str()), atoi(body.c_str() + c + 1));
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/click") {
                baiqin_MouseClick(body == "left");
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/key") {
                if (body == "backspace") baiqin_SendVk(VK_BACK);
                else if (body == "enter") baiqin_SendVk(VK_RETURN);
                else baiqin_ArrowMove(body);
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/scroll") {
                baiqin_ScrollWheel(body);
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/mousedown") {
                baiqin_MouseDown(body == "left");
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/mouseup") {
                baiqin_MouseUp(body == "left");
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/keydown") {
                int vk = atoi(body.c_str());
                if (vk > 0 && vk < 256) baiqin_KeyDown((WORD)vk);
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/keyup") {
                int vk = atoi(body.c_str());
                if (vk > 0 && vk < 256) baiqin_KeyUp((WORD)vk);
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/text") {
                baiqin_SaveText(body);
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/notify") {
                {
                    char cip[64] = "?";
                    sockaddr_in ca; int clen = sizeof(ca);
                    if (getpeername(s, (sockaddr*)&ca, &clen) == 0)
                        inet_ntop(AF_INET, &ca.sin_addr, cip, sizeof(cip));
                    std::string nb = body;
                    if (nb.size() > 200) nb.resize(200);
                    char lb[360];
                    snprintf(lb, sizeof(lb), "弹窗通知: %s  %s", cip, nb.c_str());
                    BqLog_Write(lb);
                }
                baiqin_ShowNotify(body);
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/paste") {
                baiqin_PasteText();
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/copytxt") {
                baiqin_CopyTextToClipboard();
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/pasteclip") {
                baiqin_PasteClipboard();
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/holdtoggle") {
                baiqin_ToggleMouseHold();
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, ka);
            }
            else if (method == "POST" && path == "/settings") {
                int nipLen = WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), NULL, 0, NULL, NULL);

                std::string nip(nipLen > 0 ? nipLen : 0, '\0');

                if (nipLen > 0) WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), &nip[0], nipLen, NULL, NULL);
                std::string nport = std::to_string(g_baiqin_Cfg.port);
                std::string narrowStep = std::to_string(g_baiqin_Cfg.arrowStep);
                std::string nscrollStep = std::to_string(g_baiqin_Cfg.scrollStep);
                std::string ndotSize = std::to_string(g_baiqin_Cfg.dotSize);
                std::string njpegQ = std::to_string(g_baiqin_Cfg.jpegQuality);
                std::string nframeI = std::to_string(g_baiqin_Cfg.frameIntervalMs);
                std::string nfsPort = std::to_string(g_baiqin_Cfg.filesharePort);
                std::string npmPort = std::to_string(g_baiqin_Cfg.processMgmtPort);
                std::string nvMode = std::to_string(g_baiqin_Cfg.videoMode);
                std::string nvFps = std::to_string(g_baiqin_Cfg.videoFps);
                std::string nvBitrate = std::to_string(g_baiqin_Cfg.videoBitrateKbps);
                std::string nvMinFps = std::to_string(g_baiqin_Cfg.videoMinFps);
                std::string nvMaxFps = std::to_string(g_baiqin_Cfg.videoMaxFps);
                std::string nvKeyInt = std::to_string(g_baiqin_Cfg.keyFrameIntervalSec);
                std::string nvScale = std::to_string(g_baiqin_Cfg.videoScale);
                std::string nMirrorExcl = std::to_string(g_baiqin_Cfg.mirrorExcludeSelf);
                std::string nMirrorColor;
                for (wchar_t ch : g_baiqin_Cfg.mirrorMaskColor) nMirrorColor.push_back((char)(ch & 0xFF));
                int snLen = WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.siteName.c_str(), (int)g_baiqin_Cfg.siteName.size(), NULL, 0, NULL, NULL);
                std::string nSiteName(snLen > 0 ? snLen : 0, '\0');
                if (snLen > 0) WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.siteName.c_str(), (int)g_baiqin_Cfg.siteName.size(), &nSiteName[0], snLen, NULL, NULL);
                size_t pos = 0;
                while (pos < body.size()) {
                    size_t amp = body.find('&', pos);
                    std::string pair = body.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
                    size_t eq = pair.find('=');
                    if (eq != std::string::npos) {
                        std::string k = baiqin_UrlDecode(pair.substr(0, eq));
                        std::string v = baiqin_UrlDecode(pair.substr(eq + 1));
                        if (k == "ip") nip = v;
                        if (k == "port") nport = v;
                        if (k == "arrowstep") narrowStep = v;
                        if (k == "scrollstep") nscrollStep = v;
                        if (k == "dotsize") ndotSize = v;
                        if (k == "jpegquality") njpegQ = v;
                        if (k == "frameinterval") nframeI = v;
                        if (k == "sitename") nSiteName = v;
                        if (k == "fileshareport") nfsPort = v;
                        if (k == "procmgmtport") npmPort = v;
                        if (k == "videomode") nvMode = v;
                        if (k == "videofps") nvFps = v;
                        if (k == "videobitrate") nvBitrate = v;
                        if (k == "videominfps") nvMinFps = v;
                        if (k == "videomaxfps") nvMaxFps = v;
                        if (k == "keyframeinterval") nvKeyInt = v;
                        if (k == "videoscale") nvScale = v;
                        if (k == "mirrorexclude") nMirrorExcl = v;
                        if (k == "mirrorcolor") nMirrorColor = v;
                    }
                    if (amp == std::string::npos) break;
                    pos = amp + 1;
                }
                WritePrivateProfileStringW(L"baiqin", L"IP", std::wstring(nip.begin(), nip.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"Port", std::wstring(nport.begin(), nport.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"ArrowStep", std::wstring(narrowStep.begin(), narrowStep.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"ScrollStep", std::wstring(nscrollStep.begin(), nscrollStep.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"DotSize", std::wstring(ndotSize.begin(), ndotSize.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"JpegQuality", std::wstring(njpegQ.begin(), njpegQ.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"FrameIntervalMs", std::wstring(nframeI.begin(), nframeI.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"FileSharePort", std::wstring(nfsPort.begin(), nfsPort.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"ProcessMgmtPort", std::wstring(npmPort.begin(), npmPort.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"VideoMode", std::wstring(nvMode.begin(), nvMode.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"VideoFps", std::wstring(nvFps.begin(), nvFps.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"VideoBitrateKbps", std::wstring(nvBitrate.begin(), nvBitrate.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"VideoMinFps", std::wstring(nvMinFps.begin(), nvMinFps.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"VideoMaxFps", std::wstring(nvMaxFps.begin(), nvMaxFps.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"KeyFrameIntervalSec", std::wstring(nvKeyInt.begin(), nvKeyInt.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"VideoScale", std::wstring(nvScale.begin(), nvScale.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"MirrorExcludeSelf", std::wstring(nMirrorExcl.begin(), nMirrorExcl.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"baiqin", L"MirrorMaskColor", std::wstring(nMirrorColor.begin(), nMirrorColor.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                WritePrivateProfileStringW(L"Server", L"ProcessMgmtPort", std::wstring(npmPort.begin(), npmPort.end()).c_str(), g_baiqin_Cfg.iniFile.c_str());
                int snWLen = MultiByteToWideChar(CP_UTF8, 0, nSiteName.c_str(), (int)nSiteName.size(), NULL, 0);
                std::wstring snWide(snWLen > 0 ? snWLen : 0, L'\0');
                if (snWLen > 0) MultiByteToWideChar(CP_UTF8, 0, nSiteName.c_str(), (int)nSiteName.size(), &snWide[0], snWLen);
                WritePrivateProfileStringW(L"baiqin", L"SiteName", snWide.c_str(), g_baiqin_Cfg.iniFile.c_str());
                std::string msg = "<html><body style='font-family:system-ui;background:#111;color:#eee;padding:24px'>"
                    "<h3>Settings saved. Restarting in 2 seconds...</h3>"
                    "<p><a href='/'></a></p></body></html>";
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, msg, false);
                closesocket(s);
                baiqin_Restart();
                return;
            }
            else if (method == "POST" && path == "/restart") {
                baiqin_Respond(s, 200, "text/plain", baiqin_Text::RespOk, false);
                closesocket(s);
                baiqin_Restart();
                return;
            }
            // ⟳ 按钮支撑: 检测/拉起 Master2(未运行则自动拉起), 供主控页跳转 7299 控制台
            else if (method == "POST" && path == "/master2ensure") {
                baiqin_Respond(s, 200, "application/json; charset=utf-8", baiqin_Master2Ensure(), ka);
            }
            // ====  :() ====
            //  ,!DLLDISABLED/ERROR,
            else if (method == "GET" && path == "/runexe") {
                baiqin_Respond(s, 200, baiqin_Text::HtmlCharset, baiqin_RunExePage(), ka);
            }
            else if (method == "GET" && path == "/runexelist") {
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeGetList(), ka);
            }
            else if (method == "POST" && path == "/runexe") {
                baiqin_NotifyMasterHighRisk(s, "运行程序(按ID)");
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeExec(body), ka);
            }
            else if (method == "POST" && path == "/runexename") {
                baiqin_NotifyMasterHighRisk(s, "运行程序(按名称)");
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeByName(body), ka);
            }
            else if (method == "POST" && path == "/runexescan") {
                baiqin_NotifyMasterHighRisk(s, "运行程序(全盘扫描)");
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeScanAll(body), ka);
            }
            else if (method == "POST" && path == "/runexebypath") {
                baiqin_NotifyMasterHighRisk(s, "运行程序(按路径)");
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeByPath(body), ka);
            }
            else if (method == "GET" && path == "/runexescanning") {
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeIsScanning(), ka);
            }
            else if (method == "POST" && path == "/runexewhitelistscan") {
                baiqin_NotifyMasterHighRisk(s, "运行程序(白名单扫描)");
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeWhitelistScanAll(body), ka);
            }
            else if (method == "POST" && path == "/runexecancel") {
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_RunExeCancelScan(), ka);
            }
            // ==== 😃 强制结束进程(ProcessKillHelper.dll) ====
            else if (method == "GET" && path == "/killprocstatus") {
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_KillProcStatus(), ka);
            }
            else if (method == "POST" && path == "/killproc") {
                baiqin_NotifyMasterHighRisk(s, "强制结束进程(按名称)");
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_KillProcByName(body), ka);
            }
            else if (method == "GET" && path == "/cmdstatus") {
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_CmdStatus(), ka);
            }
            else if (method == "POST" && path == "/cmd") {
                baiqin_NotifyMasterHighRisk(s, "远程CMD命令执行");
                baiqin_Respond(s, 200, "text/plain; charset=utf-8", baiqin_CmdExec(body), ka);
            }
            // ====   ====
            else {
                baiqin_Respond(s, 404, "text/plain", "Not Found", false);
                break;
            }
            if (!ka) break;   //  -> 
        }
        catch (...) {
            baiqin_Respond(s, 500, "text/plain", "Internal Server Error", false);
            break;
        }
    }
    closesocket(s);
}

// ============================================================================
// [20.5] CMD命令行控制: 向运行中的实例发送控制指令(stop/start/exit)
// 说明 : 当用户从cmd运行 "LANRemoteControlWebService.exe stop/start/exit" 时,
//        本函数通过命名事件与正在运行的实例通信,发送指令后立即退出。
//        附加到父进程控制台(cmd)输出中文提示信息。
// ============================================================================
static void baiqin_WriteConsoleMsg(const wchar_t* msg) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut && hOut != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteConsoleW(hOut, msg, (DWORD)wcslen(msg), &written, NULL);
        WriteConsoleW(hOut, L"\r\n", 2, &written, NULL);
    }
}
// ============================================================================
// 显示CMD命令行帮助信息(用户输入 help / --help / ? 时调用)
// ============================================================================
static void baiqin_ShowCmdHelp() {
    AttachConsole(ATTACH_PARENT_PROCESS);
    wchar_t exePath[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    baiqin_WriteConsoleMsg(L"============================================================");
    baiqin_WriteConsoleMsg(L"  LANRemoteControlWebService  CMD命令行控制");
    baiqin_WriteConsoleMsg(L"============================================================");
    baiqin_WriteConsoleMsg(L"");
    baiqin_WriteConsoleMsg(L"  用法: <程序路径> <指令>");
    baiqin_WriteConsoleMsg(L"");
    baiqin_WriteConsoleMsg(L"  指令列表:");
    baiqin_WriteConsoleMsg(L"    stop    停止Web服务(网页端无法访问,投屏/音频继续运行)");
    baiqin_WriteConsoleMsg(L"    start   启动Web服务(网页端恢复访问)");
    baiqin_WriteConsoleMsg(L"    exit    优雅退出整个程序(投屏/音频/远控全部停止)");
    baiqin_WriteConsoleMsg(L"    help    显示此帮助信息");
    baiqin_WriteConsoleMsg(L"");
    baiqin_WriteConsoleMsg(L"  当前程序路径:");
    baiqin_WriteConsoleMsg(exePath);
    baiqin_WriteConsoleMsg(L"");
    baiqin_WriteConsoleMsg(L"  示例(在cmd中输入):");
    wchar_t example[MAX_PATH + 64];
    wsprintfW(example, L"    \"%s\" stop    停止Web服务", exePath);
    baiqin_WriteConsoleMsg(example);
    wsprintfW(example, L"    \"%s\" start   启动Web服务", exePath);
    baiqin_WriteConsoleMsg(example);
    wsprintfW(example, L"    \"%s\" exit    退出程序", exePath);
    baiqin_WriteConsoleMsg(example);
    baiqin_WriteConsoleMsg(L"");
    baiqin_WriteConsoleMsg(L"  注意: 必须先有一个实例正在运行,stop/start/exit才会生效!");
    baiqin_WriteConsoleMsg(L"============================================================");
}
static void baiqin_SendControlCommand(const wchar_t* cmd) {
    // 附加到父进程控制台(cmd),以便输出中文提示
    AttachConsole(ATTACH_PARENT_PROCESS);
    // 检查是否有正在运行的实例(通过单实例互斥锁)
    HANDLE hMutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\LANRemoteControlWebService_baiqin_Mutex");
    if (!hMutex) {
        baiqin_WriteConsoleMsg(L"[错误] 未找到正在运行的 LANRemoteControlWebService 实例");
        return;
    }
    CloseHandle(hMutex);
    // 根据指令打开对应命名事件并设置
    std::wstring eventName;
    const wchar_t* okMsg = L"";
    if (wcscmp(cmd, L"stop") == 0) {
        eventName = L"Global\\LANRemoteControlWebService_StopEvent";
        okMsg = L"[完成] 已发送停止Web服务指令,网页端将无法访问";
    } else if (wcscmp(cmd, L"start") == 0) {
        eventName = L"Global\\LANRemoteControlWebService_StartEvent";
        okMsg = L"[完成] 已发送启动Web服务指令,网页端恢复访问";
    } else if (wcscmp(cmd, L"exit") == 0) {
        eventName = L"Global\\LANRemoteControlWebService_ExitEvent";
        okMsg = L"[完成] 已发送退出指令,程序正在优雅退出(投屏/音频/远控全部停止)";
    } else {
        baiqin_WriteConsoleMsg(L"[错误] 未知指令,支持: stop / start / exit");
        return;
    }
    HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, eventName.c_str());
    if (!hEvent) {
        baiqin_WriteConsoleMsg(L"[错误] 无法连接到运行中的实例(事件打开失败)");
        return;
    }
    SetEvent(hEvent);
    CloseHandle(hEvent);
    baiqin_WriteConsoleMsg(okMsg);
}

// ============================================================================
// [20.6] 重启监听Socket(stop后重新start时调用)
// 返回 : TRUE 成功, FALSE 失败
// 说明 : 仅重建socket/bind/listen,不重新WSAStartup(进程级只初始化一次)
// ============================================================================
static bool baiqin_RestartListenSocket() {
    g_baiqin_Listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_baiqin_Listen == INVALID_SOCKET) return false;
    BOOL reuse = TRUE;
    setsockopt(g_baiqin_Listen, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    int ipStrLen = WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), NULL, 0, NULL, NULL);

    std::string ipStr(ipStrLen > 0 ? ipStrLen : 0, '\0');

    if (ipStrLen > 0) WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), &ipStr[0], ipStrLen, NULL, NULL);
    addr.sin_addr.s_addr = (ipStr == "0.0.0.0") ? htonl(INADDR_ANY) : inet_addr(ipStr.c_str());
    addr.sin_port = htons((u_short)g_baiqin_Cfg.port);
    if (bind(g_baiqin_Listen, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(g_baiqin_Listen);
        g_baiqin_Listen = INVALID_SOCKET;
        return false;
    }
    if (listen(g_baiqin_Listen, 64) == SOCKET_ERROR) {
        closesocket(g_baiqin_Listen);
        g_baiqin_Listen = INVALID_SOCKET;
        return false;
    }
    return true;
}

// ============================================================================
// [21] Web  / Server Accept Loop (ws2_32)
// ============================================================================
bool baiqin_StartServer() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    g_baiqin_Listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_baiqin_Listen == INVALID_SOCKET) return false;
    BOOL reuse = TRUE;
    setsockopt(g_baiqin_Listen, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    int ipStrLen = WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), NULL, 0, NULL, NULL);

    std::string ipStr(ipStrLen > 0 ? ipStrLen : 0, '\0');

    if (ipStrLen > 0) WideCharToMultiByte(CP_UTF8, 0, g_baiqin_Cfg.ip.c_str(), (int)g_baiqin_Cfg.ip.size(), &ipStr[0], ipStrLen, NULL, NULL);
    addr.sin_addr.s_addr = (ipStr == "0.0.0.0") ? htonl(INADDR_ANY) : inet_addr(ipStr.c_str());
    addr.sin_port = htons((u_short)g_baiqin_Cfg.port);
    if (bind(g_baiqin_Listen, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) return false;
    if (listen(g_baiqin_Listen, 64) == SOCKET_ERROR) return false;   //  backlog 
    return true;
}
void baiqin_AcceptLoop() {
    while (g_baiqin_Running.load()) {
        // ---- CMD控制事件检查(每轮循环开头) ----
        // 1. 退出事件: 优雅退出整个程序
        if (g_baiqin_CmdExitEvent && WaitForSingleObject(g_baiqin_CmdExitEvent, 0) == WAIT_OBJECT_0) {
            g_baiqin_Running.store(false);
            break;
        }
        // 2. 停止Web服务事件: 关闭监听socket,网页端无法访问(投屏/音频线程继续运行)
        if (g_baiqin_CmdStopEvent && WaitForSingleObject(g_baiqin_CmdStopEvent, 0) == WAIT_OBJECT_0) {
            if (g_baiqin_Listen != INVALID_SOCKET) {
                closesocket(g_baiqin_Listen);
                g_baiqin_Listen = INVALID_SOCKET;
            }
            g_baiqin_WebRunning.store(false);
            // 挂起倒计时: 暂停并落盘剩余秒, 避免关网页后后台继续到点执行;
            // 重新开网页后保持暂停态, 由页面手动点继续续跑。
            baiqin_CountdownPausePersist();
        }
        // 3. 启动Web服务事件: 重建监听socket,网页端恢复访问
        if (g_baiqin_CmdStartEvent && WaitForSingleObject(g_baiqin_CmdStartEvent, 0) == WAIT_OBJECT_0) {
            if (!g_baiqin_WebRunning.load() || g_baiqin_Listen == INVALID_SOCKET) {
                if (baiqin_RestartListenSocket()) {
                    g_baiqin_WebRunning.store(true);
                }
            }
        }
        // Web服务已停止或监听socket无效 → 休眠等待start事件(不accept)
        if (!g_baiqin_WebRunning.load() || g_baiqin_Listen == INVALID_SOCKET) {
            Sleep(500);
            continue;
        }
        // ---- 正常HTTP accept逻辑 ----
        fd_set fds; FD_ZERO(&fds); FD_SET(g_baiqin_Listen, &fds);
        timeval tv; tv.tv_sec = 1; tv.tv_usec = 0;
        int r = select(0, &fds, NULL, NULL, &tv);
        if (r > 0 && FD_ISSET(g_baiqin_Listen, &fds)) {
            SOCKET cs = accept(g_baiqin_Listen, NULL, NULL);
            if (cs != INVALID_SOCKET) {
                // :
                // /
                bool got = false;
                while (g_baiqin_Running.load()) {
                    if (WaitForSingleObject(g_baiqin_ThreadSem, 500) == WAIT_OBJECT_0) {
                        got = true; break;
                    }
                }
                if (!got) { closesocket(cs); break; }   // : socket
                std::thread(baiqin_ClientThread, cs).detach();
            }
        }
    }
}
// ============================================================================
// [22]  / WinMain Entry ()
// ============================================================================
int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR pCmdLine, _In_ int) {
    // ===== -1. DPI 感知: 必须在任何 GDI/截屏调用之前设置 =====
    // 否则在高 DPI 缩放屏幕(如 150%/200%)下, GetSystemMetrics 会返回虚拟化后的逻辑分辨率,
    // BitBlt 也只截到屏幕左上角一块(右侧/底部被裁掉), 导致投屏画面不完整。
    {
        typedef BOOL(WINAPI*PFN_SetProcessDpiAwarenessContext)(HANDLE);
        HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
        if (hUser32) {
            auto pSetCtx = (PFN_SetProcessDpiAwarenessContext)GetProcAddress(hUser32, "SetProcessDpiAwarenessContext");
            if (pSetCtx) {
                // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)(-4)
                pSetCtx((HANDLE)(LONG_PTR)-4);
            }
        }
        SetProcessDPIAware();
    }

    // ===== 0.5 Ensure k03.png exists =====
    {
        WCHAR szExeDir[MAX_PATH] = {0};
        GetModuleFileNameW(NULL, szExeDir, MAX_PATH);
        LPWSTR p = wcsrchr(szExeDir, L'\\'); if (p) p[1] = L'\0';
        WCHAR szPng[MAX_PATH] = {0}; wsprintfW(szPng, L"%sk03.png", szExeDir);
        if (GetFileAttributesW(szPng) == INVALID_FILE_ATTRIBUTES) {
            WCHAR szDyn[MAX_PATH] = {0}; wsprintfW(szDyn, L"%sBaiqinDynamicImageLibrary.exe", szExeDir);
            if (GetFileAttributesW(szDyn) != INVALID_FILE_ATTRIBUTES) {
                STARTUPINFOW si = {sizeof(si)}; PROCESS_INFORMATION pi = {0};
                if (CreateProcessW(szDyn, NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, szExeDir, &si, &pi)) {
                    WaitForSingleObject(pi.hProcess, 3000);
                    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
                }
            }
        }
    }

    // ===== 0. CMD命令行控制模式(stop/start/exit/help) =====
    // 从cmd运行 "LANRemoteControlWebService.exe stop" 等指令时,向运行中的实例发送控制指令后立即退出
    if (pCmdLine && wcslen(pCmdLine) > 0) {
        // 用CommandLineToArgvW解析参数(处理引号和空格)
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(pCmdLine, &argc);
        if (argv && argc > 0) {
            std::wstring cmd = argv[0];
            // 去除首尾引号
            if (!cmd.empty() && cmd.front() == L'"') cmd.erase(0, 1);
            if (!cmd.empty() && cmd.back() == L'"') cmd.pop_back();
            // 支持 stop / --stop, start / --start, exit / --exit / quit, help / --help / ?
            bool isCmd = true;
            if (cmd == L"stop" || cmd == L"--stop") {
                baiqin_SendControlCommand(L"stop");
            } else if (cmd == L"start" || cmd == L"--start") {
                baiqin_SendControlCommand(L"start");
            } else if (cmd == L"exit" || cmd == L"--exit" || cmd == L"quit" || cmd == L"--quit") {
                baiqin_SendControlCommand(L"exit");
            } else if (cmd == L"help" || cmd == L"--help" || cmd == L"?") {
                baiqin_ShowCmdHelp();
            } else {
                isCmd = false;  // 未知指令
                AttachConsole(ATTACH_PARENT_PROCESS);
                baiqin_WriteConsoleMsg(L"[错误] 未知指令");
                baiqin_ShowCmdHelp();
            }
            LocalFree(argv);
            if (isCmd) {
                Sleep(300);  // 等待控制台输出刷新,避免输出被提示符覆盖
                return 0;
            }
            Sleep(300);
            return 0;
        }
        if (argv) LocalFree(argv);
    }
    // 0.  COM( CreateStreamOnHGlobal  WASAPI )
    (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    // 1. ( lock )
    if (!baiqin_CheckSingleInstance()) { CoUninitialize(); return 0; }
    // 1.5 创建CMD控制命名事件(stop/start/exit),供命令行模式与本实例通信
    g_baiqin_CmdExitEvent  = CreateEventW(NULL, FALSE, FALSE, L"Global\\LANRemoteControlWebService_ExitEvent");
    g_baiqin_CmdStopEvent  = CreateEventW(NULL, FALSE, FALSE, L"Global\\LANRemoteControlWebService_StopEvent");
    g_baiqin_CmdStartEvent = CreateEventW(NULL, FALSE, FALSE, L"Global\\LANRemoteControlWebService_StartEvent");
    // 2. / ini 
    baiqin_EnsureConfig();
    // 2.5 子进程启动器 DLL: 连带启动 BaiqinProcessManagement / LANFileShareSvc / LANRemoteWallpaperServer
    //      DLL 缺失或失败不影响主服务运行(降级)
    baiqin_LoadSubProcessLauncher();
    // 3.  GDI+( JPEG )
    Gdiplus::GdiplusStartupInput gdiSI;
    if (Gdiplus::GdiplusStartup(&g_baiqin_GdiToken, &gdiSI, NULL) != Gdiplus::Ok) {
        if (g_baiqin_CmdExitEvent)  CloseHandle(g_baiqin_CmdExitEvent);
        if (g_baiqin_CmdStopEvent)  CloseHandle(g_baiqin_CmdStopEvent);
        if (g_baiqin_CmdStartEvent) CloseHandle(g_baiqin_CmdStartEvent);
        if (g_baiqin_Mutex) CloseHandle(g_baiqin_Mutex);
        CoUninitialize();
        return 0;
    }
    baiqin_InitJpegEncoder();
    // 4. ()
    g_baiqin_ThreadSem = CreateSemaphoreW(NULL, BAIQIN_MAX_CLIENT_THREADS, BAIQIN_MAX_CLIENT_THREADS, NULL);
    // 5.  WASAPI Loopback 
    //     400000(4.2s)1200000(12.5s@48k/16bit/mono)
    g_baiqin_AudioCapacity = BAIQIN_AUDIO_RING_CAPACITY;
    g_baiqin_AudioRing.resize(g_baiqin_AudioCapacity, 0);
    std::thread(baiqin_AudioCaptureThread).detach();
    // 6. (+)
    std::thread(baiqin_CaptureThread).detach();
    // 7.  Web 
    if (!baiqin_StartServer()) {
        MessageBoxW(NULL, baiqin_Text::BindFailMsg, baiqin_Text::BindFailTitle,
            MB_OK | MB_ICONERROR | MB_TOPMOST);
        g_baiqin_Running.store(false);
        Sleep(500);
        Gdiplus::GdiplusShutdown(g_baiqin_GdiToken);
        if (g_baiqin_ThreadSem) CloseHandle(g_baiqin_ThreadSem);
        if (g_baiqin_CmdExitEvent)  CloseHandle(g_baiqin_CmdExitEvent);
        if (g_baiqin_CmdStopEvent)  CloseHandle(g_baiqin_CmdStopEvent);
        if (g_baiqin_CmdStartEvent) CloseHandle(g_baiqin_CmdStartEvent);
        if (g_baiqin_Mutex) CloseHandle(g_baiqin_Mutex);
        CoUninitialize();
        return 0;
    }
    // 7.5 📡 局域网发现广播组件: 加载成功后开启 UDP 应答/Beacon, 通告主远控端口;
    //     缺失或失败静默降级, 不影响 Web 服务与远控功能
    if (baiqin_LoadBaiqin06Dll() && g_baiqin_pfnBq06_StartAnnounce) {
        g_baiqin_pfnBq06_StartAnnounce(g_baiqin_Cfg.port);
    }

    // 8. ()
    baiqin_AcceptLoop();
    // 9. 
    g_baiqin_Running.store(false);
    // /
    g_baiqin_StreamCV.notify_all();
    g_baiqin_FrameCV.notify_all();
    g_baiqin_AudioCV.notify_all();
    Sleep(500);
    if (g_baiqin_MouseHolding.load()) {
        INPUT in = {};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &in, sizeof(INPUT));
    }
    if (g_baiqin_Listen != INVALID_SOCKET) closesocket(g_baiqin_Listen);
    WSACleanup();
    Gdiplus::GdiplusShutdown(g_baiqin_GdiToken);
    if (g_baiqin_ThreadSem) CloseHandle(g_baiqin_ThreadSem);
    //  : RunExeHelper.dll()
    if (g_baiqin_RunExeDll) {
        FreeLibrary(g_baiqin_RunExeDll);
        g_baiqin_RunExeDll = NULL;
    }
    //  : BaiqinMenuNavLoader.dll()
    if (g_baiqin_MenuNavDll) {
        FreeLibrary(g_baiqin_MenuNavDll);
        g_baiqin_MenuNavDll = NULL;
    }
    //  : BaiqinRegeditPage.dll()
    if (g_baiqin_RegeditDll) {
        FreeLibrary(g_baiqin_RegeditDll);
        g_baiqin_RegeditDll = NULL;
    }
    // 倒计时执行脚本子站 DLL 卸载: 先回调 Shutdown 暂停落盘并等待脚本进程收尾, 再卸载
    if (g_baiqin_CountdownDll) {
        if (g_baiqin_pfnCountdown_Shutdown) g_baiqin_pfnCountdown_Shutdown();
        FreeLibrary(g_baiqin_CountdownDll);
        g_baiqin_CountdownDll = NULL;
        g_baiqin_pfnCountdown_Init = NULL;
        g_baiqin_pfnCountdown_GetPcPage = NULL;
        g_baiqin_pfnCountdown_GetMobilePage = NULL;
        g_baiqin_pfnCountdown_Api = NULL;
        g_baiqin_pfnCountdown_Shutdown = NULL;
        g_baiqin_pfnCountdown_PausePersist = NULL;
    }
    // 子站 DLL 卸载: Baiqin02.dll(全屏终端调度)
    if (g_baiqin_Baiqin02Dll) {
        FreeLibrary(g_baiqin_Baiqin02Dll);
        g_baiqin_Baiqin02Dll = NULL;
        g_baiqin_pfnBaiqin02_Init = NULL;
        g_baiqin_pfnBaiqin02_GetPage = NULL;
        g_baiqin_pfnBaiqin02_Api = NULL;
    }
    // 局域网发现广播组件 DLL 卸载: Baiqin06.dll
    if (g_baiqin_Bq06Dll) {
        if (g_baiqin_pfnBq06_Release) g_baiqin_pfnBq06_Release();
        FreeLibrary(g_baiqin_Bq06Dll);
        g_baiqin_Bq06Dll = NULL;
        g_baiqin_pfnBq06_GetVersion = NULL;
        g_baiqin_pfnBq06_Init = NULL;
        g_baiqin_pfnBq06_StartAnnounce = NULL;
        g_baiqin_pfnBq06_StopAnnounce = NULL;
        g_baiqin_pfnBq06_Release = NULL;
    }
    // 视频 DLL 卸载: Baiqin05.dll (H.264 编码)
    if (g_baiqin_VideoDll) {
        if (g_baiqin_pfnBq05_Release) g_baiqin_pfnBq05_Release();
        FreeLibrary(g_baiqin_VideoDll);
        g_baiqin_VideoDll = NULL;
        g_baiqin_pfnBq05_Init = NULL; g_baiqin_pfnBq05_StartVideo = NULL;
        g_baiqin_pfnBq05_StopVideo = NULL; g_baiqin_pfnBq05_ReadChunk = NULL;
        g_baiqin_pfnBq05_GetMimeType = NULL; g_baiqin_pfnBq05_GetVideoSize = NULL;
        g_baiqin_pfnBq05_SetFpsRange = NULL; g_baiqin_pfnBq05_SetBitrate = NULL;
        g_baiqin_pfnBq05_RequestKeyFrame = NULL; g_baiqin_pfnBq05_GetStats = NULL;
        g_baiqin_pfnBq05_ReadInitSegment = NULL; g_baiqin_pfnBq05_SetKeyFrameInterval = NULL;
        g_baiqin_pfnBq05_SetMirrorEnabled = NULL; g_baiqin_pfnBq05_SetMirrorColor = NULL;
        g_baiqin_pfnBq05_AddMirrorRect = NULL; g_baiqin_pfnBq05_ClearMirrorRects = NULL;
        g_baiqin_pfnBq05_Release = NULL;
    }
    if (g_baiqin_CmdExitEvent)  CloseHandle(g_baiqin_CmdExitEvent);
    if (g_baiqin_CmdStopEvent)  CloseHandle(g_baiqin_CmdStopEvent);
    if (g_baiqin_CmdStartEvent) CloseHandle(g_baiqin_CmdStartEvent);
    if (g_baiqin_Mutex) CloseHandle(g_baiqin_Mutex);
    CoUninitialize();
    return 0;
}