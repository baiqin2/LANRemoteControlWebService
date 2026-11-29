// ============================================================================
// BaiqinMacroRecord.cpp
// 强制窄字符串字面量以 UTF-8 编码输出 (MSVC 专用; MinGW 下自动跳过)
#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif
// ----------------------------------------------------------------------------
// 柏钦远控 - 键鼠宏 录制/回放 子站 DLL 扩展库 (BaiqinMacroRecord)
//   - 被 LANRemoteControlWebService.exe 动态 LoadLibrary 加载
//   - 缺失时主服务自动降级: /BaiqinMacroRecord 返回兜底提示页, 不影响主服务
//   - 导出: BaiqinMacroRecord_Init / GetPage / Api / GetFrame / GetAudio /
//           GetAudioSampleRate (详见 BaiqinMacroRecordApi.h)
//   - 子网站: http://电脑IP:7281/BaiqinMacroRecord (复用主远控端口, 路径区分)
//     页面按钮均为【纯表情图标按钮, 不带任何文字】(title 悬浮提示说明功能):
//       🔴 开始键鼠宏录制 (鼠标移动/点击/滚轮 + 键盘按键, 边录边写盘)
//       ⬛ 停止录制       (判定处于录制状态时停止钩子并停止持续写入)
//       ▶️ 回放           (读取脚本文件, 鼠标瞬移回录制起点帧位置,
//                          按录制原始时间轴 1:1 重放移动/点击/滚轮/按键)
//       ⏹️ 停止回放
//   - 回放速度约束: 【严格对齐录制时的真实时间流逝】, 1:1 原始速度回放,
//     不加速、不跳帧; 事件模拟耗时被绝对时间轴吸收, 不会累积导致整体跑快;
//     回放线程以 20ms 步长轮询, 网页点停止可及时响应。
//   - 状态判定规则:
//       · 钩子回调先判原子状态, 仅录制态事件入库; 重复移动节流去噪;
//       · 写入队列有界, 溢出只丢移动事件并计数, 点击/按键绝不丢失;
//       · 录制/回放状态驻留宿主进程 (DLL 全局区) 并同步落盘 state 文件,
//         网页刷新不感知、不影响; 宿主重启后残留 REC/PB 视为中断自动复位。
//   - 存储策略 (v1.2): 【默认写入路径 = 宿主 exe 目录 \BaiqinMacroRecord\】,
//     录制写入不再依赖 U 盘在位 (拔出 U 盘不影响录制);
//     录制完毕后自动备份一份 .bqm 到 U 盘 (X:\BaiqinMacroRecord\),
//     U 盘不在位/复制失败则跳过, 不影响主流程。
//   - v1.2 稳定版修复与增强:
//       · 修复 g_bqmr_PbThread 声明后从未赋值: 停止回放真正等待回放线程退出,
//         杜绝"停止回放后仍注入键鼠 + 随后开始录制并发冲突";
//       · 修复写盘失败自动停录未回收钩子线程 -> 二次录制双钩子重复采集;
//       · 回放线程不再读取全局 PbFile (消除跨线程数据竞争);
//       · DLL_PROCESS_DETACH 卸载低级钩子 / 关闭录制文件 / 清理线程句柄;
//       · 日志文件超过 5MB 自动归档 .log.bak, 防无限增长;
//       · 脚本解析设 64MB 上限, 防异常大文件耗尽内存;
//       · 事件时间戳 DWORD -> ULONGLONG (49.7 天回绕免疫);
//       · exe 目录不可写时自动回退 %APPDATA%\BaiqinMacroRecord\;
//       · 网页帧 blob URL 及时 revoke, 防长时间轮询内存增长。
//   - v1.3 (VS2022 分析器反馈):
//       · 修复 C6031 "返回值被忽略": ReadFile/WriteFile 全部显式接收返回值
//         或 (void) 标记, 不再静默丢弃;
//       · GetCursorPos 失败按 (0,0) 处理, 不再忽略返回值;
//       · 移动节流判定改 LONGLONG 乘法, 消除 32 位子表达式溢出误判;
//       · 录制时长 recms 改 64 位输出 (防 49.7 天 32 位截断)。
//   - v1.5 (日志堆积修复):
//       · BqmrLog 与主程序日志同策略: 内存 100 行缓冲 + 同内容 1 秒去重 +
//         每秒至多 1 次落盘 + DllMain 退出兜底, 日志不再无限增长/残留;
//       · 移除 5MB 归档逻辑 (100 行截断已约束体积)。
//   - 屏幕渲染与音频传输: 内部 LoadLibrary 加载 BaiqinStreamGuard.dll,
//     使用其 BqsgStartScreenStream / BqsgGetScreenJpegFrame /
//     BqsgStartAudioCapture / BqsgReadAudioPcm / BqsgGetAudioFormat。
//   - 脚本文件格式 (UTF-8 文本, 一行一事件):
//       BQMR|1|STARTX|x|STARTY|y|SCREEN|w|h   (头行, 录制起点)
//       M|t|x|y      鼠标移动   D|t|b|x|y   按下(b:0左1右2中)
//       U|t|b|x|y    抬起       W|t|d|x|y   垂直滚轮
//       H|t|d|x|y    水平滚轮   KD|t|vk     键按下   KU|t|vk 键抬起
//       (t = 距录制开始的毫秒数)
// 开发环境: VS2022 x64 Release, 纯 Win32, 无 MFC/Qt
// 双兼容:   MSVC (Visual Studio 2022) 与 MinGW-w64 (g++) 均可编译;
//           仅 MSVC 生效的 #pragma 均已条件编译包裹; _WIN32_WINNT 显式声明。
// 链接依赖: user32/kernel32 —— 系统默认链接库
// ============================================================================

#define BAIQIN_MACRO_RECORD_BUILD_DLL
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

// ---- 双兼容加固: 显式声明目标系统版本, 保证 GetTickCount64 /
//      MOUSEEVENTF_HWHEEL 等 API 在 MSVC 与 MinGW-w64 下均可见 ----
#if !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0601
#endif
#if !defined(WINVER)
#define WINVER 0x0601
#endif

#include <windows.h>
#include "BaiqinMacroRecordApi.h"   // BQMR_API / BQMR_CALL 宏与导出函数声明
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <ctime>
#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <thread>
#include <chrono>
#include <algorithm>

#if defined(_MSC_VER)
#pragma comment(lib, "user32.lib")
#endif

// ============================================================================
// 一、内部配置常量 (纯硬编码, 不使用外部配置文件)
// ============================================================================
namespace BQMR {

// 录制事件写入队列容量(条): 满时仅丢弃"鼠标移动"事件, 点击/按键永不丢
static const size_t EventQueueCapacity = 4096;

// 写盘冲刷间隔(毫秒): 每 200ms 强制 FlushFileBuffers 一次
static const int FlushIntervalMs = 200;

// 鼠标移动节流: 距上次入库移动 <2px 且 <40ms 的事件不重复记录
static const int MoveMinDistPx = 2;
static const int MoveMinIntervalMs = 40;

// 回放停止轮询步长(毫秒)
static const int PlayStopPollMs = 20;

// 脚本解析大小上限 (防异常大文件耗尽内存)
static const size_t MaxScriptBytes = 64u * 1024u * 1024u;

// 状态文件名 (位于存储目录)
static const wchar_t* const StateFileName = L"BaiqinMacroRecord.state";

// 存储子目录名 (宿主 exe 目录 / U 盘根下)
static const wchar_t* const StorageSubDir = L"BaiqinMacroRecord";

// 站点/路径名
static const char* const SiteName = "BaiqinMacroRecord";

// 运行日志文件名 (位于存储目录)
static const wchar_t* const LogFileName = L"BaiqinMacroRecord.log";

} // namespace BQMR

// ============================================================================
// 二、全局状态
// ============================================================================
namespace {

// 录制状态: 0=空闲 1=录制中 (原子态, 钩子回调只读)
std::atomic<int> g_bqmr_State(0);
// 回放状态: 0=空闲 1=回放中
std::atomic<int> g_bqmr_Pb(0);
// 回放停止请求
std::atomic<bool> g_bqmr_PbStop(false);

// 宿主 exe 目录 (Init 传入, 末尾带反斜杠; 主存储根)
std::wstring g_bqmr_HostDir;
// 当前存储目录 (末尾带反斜杠)
std::wstring g_bqmr_RecDir;
// U 盘是否在位 (1=在位, 作为备份目标; 前端展示用)
std::atomic<int> g_bqmr_UsbMode(0);
// 自身模块句柄 (DllMain 记录, 用于定位本 DLL 所在目录)
HMODULE g_bqmr_SelfModule = NULL;
// 当前回放脚本文件名 (仅回放期间有值; 仅在 ApiMtx 持锁时读写)
std::wstring g_bqmr_PbFile;

// 录制会话
HANDLE       g_bqmr_RecFile = NULL;          // 录制文件句柄
std::wstring g_bqmr_RecFileName;             // 当前录制文件名(不含路径)
ULONGLONG    g_bqmr_RecStartTick = 0;        // 录制开始时刻
std::atomic<unsigned long long> g_bqmr_EventCount(0);
std::atomic<unsigned long long> g_bqmr_Dropped(0);
std::atomic<bool>   g_bqmr_WriteFailed(false);

// 钩子线程
HANDLE g_bqmr_HookThread = NULL;
DWORD  g_bqmr_HookThreadId = 0;
HHOOK  g_bqmr_HookMouse = NULL;
HHOOK  g_bqmr_HookKbd = NULL;

// 事件写入队列 (有界, 边录边写, 不在内存积压)
std::mutex g_bqmr_QMtx;
std::condition_variable g_bqmr_QCv;
std::deque<std::string> g_bqmr_Queue;
std::atomic<bool> g_bqmr_WriterDone(true);
HANDLE g_bqmr_WriterThread = NULL;

// 回放线程 (v1.2: 句柄由控制侧管理, 见 CleanupFinishedPlayback / DoStopPlayback)
HANDLE g_bqmr_PbThread = NULL;

// 移动节游标
ULONGLONG g_bqmr_LastMoveTick = 0;
LONG g_bqmr_LastMoveX = -1, g_bqmr_LastMoveY = -1;

// 全局串行锁 (start/stop/play 状态迁移互斥)
std::mutex g_bqmr_ApiMtx;

// StreamGuard
std::mutex g_bqsg_Mtx;
HMODULE g_bqsg_Dll = NULL;
std::atomic<bool> g_bqsg_Tried(false);
typedef int  (WINAPI* PFN_BqsgStartScreenStream)(void);
typedef void (WINAPI* PFN_BqsgStopScreenStream)(void);
typedef int  (WINAPI* PFN_BqsgGetScreenJpegFrame)(unsigned char*, unsigned int, unsigned int*);
typedef int  (WINAPI* PFN_BqsgStartAudioCapture)(void);
typedef void (WINAPI* PFN_BqsgStopAudioCapture)(void);
typedef int  (WINAPI* PFN_BqsgReadAudioPcm)(unsigned char*, unsigned int, unsigned int*);
typedef int  (WINAPI* PFN_BqsgGetAudioFormat)(int*, int*, int*);
PFN_BqsgStartScreenStream g_bqsg_StartScreen = NULL;
PFN_BqsgGetScreenJpegFrame g_bqsg_GetFrame = NULL;
PFN_BqsgStartAudioCapture  g_bqsg_StartAudio = NULL;
PFN_BqsgReadAudioPcm       g_bqsg_ReadAudio = NULL;
PFN_BqsgGetAudioFormat     g_bqsg_GetFormat = NULL;
std::atomic<bool> g_bqsg_ScreenOn(false);
std::atomic<bool> g_bqsg_AudioOn(false);

} // anonymous namespace

// ============================================================================
// 三、工具函数
// ============================================================================
namespace {

// 运行日志: 写入存储目录 BQMR LogFileName
// v1.5 堆积修复 —— 与主程序日志同策略:
//   · 内存行缓冲 + 实时 100 行截断 (日志文件恒为最近 100 行, 不再无限增长);
//   · 同内容 1 秒去重 (压掉每秒重复刷屏, 如连接风暴);
//   · 节流落盘: 距上次落盘 >=1 秒才写盘, 高频写入每秒至多 1 次全量写;
//   · 原子替换 .tmp + MoveFileEx 保留, 避免读取端读到半截内容;
//   · DllMain(DLL_PROCESS_DETACH) 经 TryEnterCriticalSection 兜底落盘。
void BqmrLog_FlushLocked();               // 前置声明 (调用者须持锁)
void BqmrLog_FlushFinal();                // 退出兜底 (TryEnter, 防 DllMain 死锁)
static const size_t BQMR_LOG_MAX = 100;             // 行数上限
static const ULONGLONG BQMR_LOG_FLUSH_MS = 1000;    // 落盘节流窗口
static const ULONGLONG BQMR_LOG_DEDUP_MS = 1000;    // 同内容去重窗口
static CRITICAL_SECTION bqmr_logCs;                 // 日志锁
static bool  bqmr_logCsInit = false;
static std::wstring bqmr_logPath;                   // 日志完整路径 (首次调用缓存)
static std::vector<std::string> bqmr_logLines;      // 内存行缓冲 (恒 <= 100 行)
static bool  bqmr_logLoaded = false;
static ULONGLONG bqmr_logLastFlushTick = 0;
static char  bqmr_logLastDedup[256] = {0};
static ULONGLONG bqmr_logLastDedupTick = 0;

void BqmrLog(const char* line) {
    if (g_bqmr_RecDir.empty()) return;
    if (!bqmr_logCsInit) { InitializeCriticalSection(&bqmr_logCs); bqmr_logCsInit = true; }
    EnterCriticalSection(&bqmr_logCs);

    // 首次调用: 记录路径并载入旧文件已有行 (兼容历史日志, 取最近 100 行)
    if (!bqmr_logLoaded) {
        bqmr_logPath = g_bqmr_RecDir + BQMR::LogFileName;
        HANDLE hRd = CreateFileW(bqmr_logPath.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hRd != INVALID_HANDLE_VALUE) {
            DWORD sz = GetFileSize(hRd, NULL);
            if (sz > 0) {
                std::string old;
                old.resize(sz);
                DWORD rd = 0;
                BOOL br = ReadFile(hRd, &old[0], sz, &rd, NULL);   // C6031: 接收返回值
                (void)br;
                old.resize(rd);
                if (old.size() >= 3 && (unsigned char)old[0]==0xEF &&
                    (unsigned char)old[1]==0xBB && (unsigned char)old[2]==0xBF)
                    old.erase(0, 3);
                size_t pos = 0;
                while (pos <= old.size()) {
                    size_t nl = old.find('\n', pos);
                    if (nl == std::string::npos) {
                        std::string t = old.substr(pos);
                        if (!t.empty()) bqmr_logLines.push_back(t);
                        break;
                    }
                    std::string t = old.substr(pos, nl - pos);
                    if (!t.empty() && t.back() == '\r') t.pop_back();
                    if (!t.empty()) bqmr_logLines.push_back(t);
                    pos = nl + 1;
                }
                if (bqmr_logLines.size() > BQMR_LOG_MAX)
                    bqmr_logLines.erase(bqmr_logLines.begin(),
                                        bqmr_logLines.begin() + (bqmr_logLines.size() - BQMR_LOG_MAX));
            }
            CloseHandle(hRd);
        }
        bqmr_logLoaded = true;
    }

    // 同内容短窗口去重: 1 秒内相同日志只记一条 (压掉每秒重复刷屏)
    if (line && line[0]) {
        ULONGLONG now = GetTickCount64();
        if (strcmp(bqmr_logLastDedup, line) == 0 &&
            (now - bqmr_logLastDedupTick) < BQMR_LOG_DEDUP_MS) {
            LeaveCriticalSection(&bqmr_logCs);
            return;
        }
        size_t clen = strlen(line);
        if (clen >= sizeof(bqmr_logLastDedup)) clen = sizeof(bqmr_logLastDedup) - 1;
        memcpy(bqmr_logLastDedup, line, clen);
        bqmr_logLastDedup[clen] = 0;
        bqmr_logLastDedupTick = now;
    }

    SYSTEMTIME st; GetLocalTime(&st);
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "[%04u-%02u-%02u %02u:%02u:%02u] ",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::string newline = (n > 0) ? std::string(buf) : std::string();
    if (line) newline += line;
    bqmr_logLines.push_back(newline);
    if (bqmr_logLines.size() > BQMR_LOG_MAX)
        bqmr_logLines.erase(bqmr_logLines.begin(),
                            bqmr_logLines.begin() + (bqmr_logLines.size() - BQMR_LOG_MAX));

    // 节流落盘: 距上次落盘 >=1 秒才写盘
    ULONGLONG now2 = GetTickCount64();
    if (now2 - bqmr_logLastFlushTick >= BQMR_LOG_FLUSH_MS) {
        BqmrLog_FlushLocked();
        bqmr_logLastFlushTick = now2;
    }
    LeaveCriticalSection(&bqmr_logCs);
}

// 落盘: 先写 .tmp 再 MoveFileEx 原子替换 (调用者须持锁)
void BqmrLog_FlushLocked() {
    if (bqmr_logPath.empty()) return;
    std::wstring tmpPath = bqmr_logPath + L".tmp";
    HANDLE hWr = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, NULL,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hWr != INVALID_HANDLE_VALUE) {
        unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD wr = 0;
        (void)WriteFile(hWr, bom, 3, &wr, NULL);        // C6031: 显式有意忽略
        for (size_t i = 0; i < bqmr_logLines.size(); ++i) {
            (void)WriteFile(hWr, bqmr_logLines[i].data(),
                            (DWORD)bqmr_logLines[i].size(), &wr, NULL);
            (void)WriteFile(hWr, "\r\n", 2, &wr, NULL);
        }
        CloseHandle(hWr);
        MoveFileExW(tmpPath.c_str(), bqmr_logPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

// 退出兜底: DllMain(DLL_PROCESS_DETACH) 调用; TryEnter 拿不到锁则放弃 (尽力而为)
void BqmrLog_FlushFinal() {
    if (!bqmr_logCsInit) return;
    if (TryEnterCriticalSection(&bqmr_logCs)) {
        BqmrLog_FlushLocked();
        LeaveCriticalSection(&bqmr_logCs);
    }
}

// JSON 字符串转义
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
std::string JStr(const std::string& s) { std::string o; JsonEscape(s, o); return o; }

// 简易表单参数提取: 从 "a=1&b=2" 中取 b 的值 (URL 编码不解, 调用方自行解码)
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

// URL 解码 (UTF-8)
std::string UrlDecode(const std::string& s) {
    std::string o; o.reserve(s.size());
    auto hx = [](char ch)->int {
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

// 宽字符路径 -> UTF-8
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

} // anonymous namespace

// ============================================================================
// 四、存储目录管理 (默认 exe 目录, U 盘仅作备份)
// ============================================================================
namespace {

// 返回首个可移动磁盘根 (X:\); 无则返回空串
std::wstring FindUsbDriveRoot() {
    DWORD drives = GetLogicalDrives();
    for (int i = 25; i >= 4; --i) {           // 从后往前, 避开固定 C/D 优先级低
        if (!(drives & (1u << i))) continue;
        wchar_t root[4] = { (wchar_t)(L'A' + i), L':', L'\\', 0 };
        UINT t = GetDriveTypeW(root);
        if (t == DRIVE_REMOVABLE) return root;
    }
    return L"";
}

// 刷新存储目录选择 (每次开录/取文件列表时调用)
// v1.2: 主存储固定为宿主 exe 目录; 目录不可创建时回退 %APPDATA%;
//       U 盘仅作为"备份目标在位"标记 (录制写入不依赖 U 盘)
void RefreshRecDir() {
    std::wstring base = g_bqmr_HostDir;
    if (base.empty()) {
        wchar_t modPath[MAX_PATH + 2] = { 0 };
        GetModuleFileNameW(NULL, modPath, MAX_PATH); // 宿主 exe 目录兜底
        wchar_t* slash = wcsrchr(modPath, L'\\');
        if (slash) *(slash + 1) = 0;
        base = modPath;
    }
    std::wstring want = base + BQMR::StorageSubDir + L"\\";
    if (!CreateDirectoryW(want.c_str(), NULL) &&
        GetFileAttributesW(want.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // exe 目录不可写 (如 Program Files): 回退 %APPDATA% 下的子目录
        wchar_t appData[MAX_PATH] = { 0 };
        DWORD n = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
        if (n > 0 && n < MAX_PATH && appData[0]) {
            std::wstring fallback = std::wstring(appData) + L"\\" +
                                    BQMR::StorageSubDir + L"\\";
            CreateDirectoryW(fallback.c_str(), NULL);
            if (GetFileAttributesW(fallback.c_str()) != INVALID_FILE_ATTRIBUTES)
                want = fallback;
        }
    }
    int usbPresent = FindUsbDriveRoot().empty() ? 0 : 1;
    if (g_bqmr_RecDir != want) {
        g_bqmr_RecDir = want;
        char lb[96];
        snprintf(lb, sizeof(lb), "存储目录: %s (exe目录, U盘备份:%s)",
                 WToUtf8(want).c_str(), usbPresent ? "可用" : "未接");
        BqmrLog(lb);
    }
    g_bqmr_UsbMode.store(usbPresent);
}

// 状态文件落盘: "IDLE" / "REC|<file>" / "PB|<file>"
void WriteStateFile(const char* mode, const std::wstring& file) {
    if (g_bqmr_RecDir.empty()) return;
    std::wstring path = g_bqmr_RecDir + BQMR::StateFileName;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    std::string line = mode;
    if (!file.empty()) { line += "|"; line += WToUtf8(file); }
    line += "\r\n";
    DWORD wr = 0;
    (void)WriteFile(h, line.c_str(), (DWORD)line.size(), &wr, NULL);   // C6031
    CloseHandle(h);
}

// Init 时读取状态文件, 残留 REC/PB 视为宿主重启导致的中断, 复位 IDLE
void RecoverStateFile() {
    if (g_bqmr_RecDir.empty()) return;
    std::wstring path = g_bqmr_RecDir + BQMR::StateFileName;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[512] = { 0 };
    DWORD rd = 0;
    BOOL br = ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL);   // C6031: 接收返回值
    CloseHandle(h);
    (void)br;
    if (rd > 0 && (strncmp(buf, "REC", 3) == 0 || strncmp(buf, "PB", 2) == 0)) {
        BqmrLog("宿主重启检测: 上次状态未正常收尾, 已复位为 IDLE");
    }
    WriteStateFile("IDLE", L"");
}

// 录制停止后备份脚本到 U 盘 (U 盘不在位/复制失败不影响主流程)
void BackupRecToUsb() {
    if (g_bqmr_RecFileName.empty()) return;
    std::wstring usb = FindUsbDriveRoot();
    if (usb.empty()) { BqmrLog("U 盘未检测到, 跳过备份"); return; }
    std::wstring backupDir = usb + BQMR::StorageSubDir + L"\\";
    if (!CreateDirectoryW(backupDir.c_str(), NULL) &&
        GetFileAttributesW(backupDir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        BqmrLog("U 盘备份目录创建失败, 跳过备份");
        return;
    }
    std::wstring src = g_bqmr_RecDir + g_bqmr_RecFileName;
    std::wstring dst = backupDir + g_bqmr_RecFileName;
    if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
        char lb[192];
        snprintf(lb, sizeof(lb), "已备份脚本到 U 盘: %s", WToUtf8(dst).c_str());
        BqmrLog(lb);
    } else {
        BqmrLog("U 盘备份失败 (空间不足/只读/拔出?)");
    }
}

} // anonymous namespace

// ============================================================================
// 五、BaiqinStreamGuard.dll 加载与屏幕/音频转发
// ============================================================================
namespace {

bool BqsgLoad() {
    if (g_bqsg_Tried.load()) return g_bqsg_Dll != NULL;
    std::lock_guard<std::mutex> lk(g_bqsg_Mtx);
    if (g_bqsg_Tried.load()) return g_bqsg_Dll != NULL;
    g_bqsg_Tried.store(true);
    // 搜索目录: 本 DLL 所在目录 -> 宿主 exe 目录
    std::wstring dirs[2];
    wchar_t selfPath[MAX_PATH + 2] = { 0 };
    GetModuleFileNameW(g_bqmr_SelfModule, selfPath, MAX_PATH);
    wchar_t* slash = wcsrchr(selfPath, L'\\');
    if (slash) *(slash + 1) = 0;
    dirs[0] = selfPath;
    dirs[1] = g_bqmr_HostDir;
    for (int i = 0; i < 2; ++i) {
        if (dirs[i].empty()) continue;
        std::wstring p = dirs[i] + L"BaiqinStreamGuard.dll";
        HMODULE h = LoadLibraryW(p.c_str());
        if (h) {
            g_bqsg_Dll = h;
            g_bqsg_StartScreen = (PFN_BqsgStartScreenStream)(void*)GetProcAddress(h, "BqsgStartScreenStream");
            g_bqsg_GetFrame    = (PFN_BqsgGetScreenJpegFrame)(void*)GetProcAddress(h, "BqsgGetScreenJpegFrame");
            g_bqsg_StartAudio  = (PFN_BqsgStartAudioCapture)(void*)GetProcAddress(h, "BqsgStartAudioCapture");
            g_bqsg_ReadAudio   = (PFN_BqsgReadAudioPcm)(void*)GetProcAddress(h, "BqsgReadAudioPcm");
            g_bqsg_GetFormat   = (PFN_BqsgGetAudioFormat)(void*)GetProcAddress(h, "BqsgGetAudioFormat");
            if (g_bqsg_StartScreen && g_bqsg_GetFrame) {
                BqmrLog("BaiqinStreamGuard.dll 加载成功");
                return true;
            }
            FreeLibrary(h); g_bqsg_Dll = NULL;
        }
    }
    BqmrLog("BaiqinStreamGuard.dll 加载失败 (屏幕渲染/音频传输不可用)");
    return false;
}

// 确保投屏与音频已启动 (幂等)
void BqsgEnsureStreams() {
    if (!BqsgLoad()) return;
    if (!g_bqsg_ScreenOn.load()) {
        if (g_bqsg_StartScreen && g_bqsg_StartScreen() == 0) g_bqsg_ScreenOn.store(true);
    }
    if (!g_bqsg_AudioOn.load()) {
        if (g_bqsg_StartAudio && g_bqsg_StartAudio() == 0) g_bqsg_AudioOn.store(true);
    }
}

} // anonymous namespace

// ============================================================================
// 六、录制引擎 (低级钩子 + 有界队列 + 独立写盘线程)
// ============================================================================
namespace {

// 事件序列化并入队; forceWrite=false 时队列满可丢弃移动事件
void EnqueueEvent(const std::string& line, bool canDrop) {
    unsigned long long cnt = g_bqmr_EventCount.load() + 1;
    {
        std::lock_guard<std::mutex> lk(g_bqmr_QMtx);
        if (g_bqmr_Queue.size() >= BQMR::EventQueueCapacity) {
            if (canDrop) { g_bqmr_Dropped.fetch_add(1); return; }
            // 不可丢弃事件: 挤掉一条最老的移动事件腾位
            bool squeezed = false;
            for (std::deque<std::string>::iterator it = g_bqmr_Queue.begin();
                 it != g_bqmr_Queue.end(); ++it) {
                if (!it->empty() && (*it)[0] == 'M') {
                    g_bqmr_Queue.erase(it);
                    g_bqmr_Dropped.fetch_add(1);
                    squeezed = true;
                    break;
                }
            }
            if (!squeezed) { g_bqmr_Dropped.fetch_add(1); return; }
        }
        g_bqmr_Queue.push_back(line);
    }
    g_bqmr_EventCount.store(cnt);
    g_bqmr_QCv.notify_one();
}

// v1.2: 时间戳用 ULONGLONG, 免疫 49.7 天回绕
ULONGLONG NowMs() { return GetTickCount64() - g_bqmr_RecStartTick; }

LONG_PTR CALLBACK MouseHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && g_bqmr_State.load() == 1) {
        MSLLHOOKSTRUCT* p = (MSLLHOOKSTRUCT*)lParam;
        DWORD msg = (DWORD)wParam;
        char line[160];
        if (msg == WM_MOUSEMOVE) {
            ULONGLONG now = GetTickCount64();
            LONG dx = p->pt.x - g_bqmr_LastMoveX, dy = p->pt.y - g_bqmr_LastMoveY;
            // Int-arit: 用 64 位乘法, 防止 32 位 LONG 相乘溢出导致节流误判
            LONGLONG d2 = (LONGLONG)dx * dx + (LONGLONG)dy * dy;
            bool big = d2 >= (LONGLONG)(BQMR::MoveMinDistPx * BQMR::MoveMinDistPx);
            if (big || (now - g_bqmr_LastMoveTick) >= (ULONGLONG)BQMR::MoveMinIntervalMs) {
                g_bqmr_LastMoveTick = now;
                g_bqmr_LastMoveX = p->pt.x; g_bqmr_LastMoveY = p->pt.y;
                snprintf(line, sizeof(line), "M|%llu|%ld|%ld",
                         (unsigned long long)NowMs(), p->pt.x, p->pt.y);
                EnqueueEvent(line, true);
            }
        } else if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) {
            int b = (msg == WM_LBUTTONDOWN) ? 0 : (msg == WM_RBUTTONDOWN) ? 1 : 2;
            snprintf(line, sizeof(line), "D|%llu|%d|%ld|%ld",
                     (unsigned long long)NowMs(), b, p->pt.x, p->pt.y);
            EnqueueEvent(line, false);
        } else if (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP) {
            int b = (msg == WM_LBUTTONUP) ? 0 : (msg == WM_RBUTTONUP) ? 1 : 2;
            snprintf(line, sizeof(line), "U|%llu|%d|%ld|%ld",
                     (unsigned long long)NowMs(), b, p->pt.x, p->pt.y);
            EnqueueEvent(line, false);
        } else if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
            short delta = (short)HIWORD(p->mouseData);
            snprintf(line, sizeof(line), "%c|%llu|%d|%ld|%ld",
                     (msg == WM_MOUSEWHEEL) ? 'W' : 'H',
                     (unsigned long long)NowMs(), (int)delta, p->pt.x, p->pt.y);
            EnqueueEvent(line, false);
        }
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

LONG_PTR CALLBACK KbdHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && g_bqmr_State.load() == 1) {
        KBDLLHOOKSTRUCT* p = (KBDLLHOOKSTRUCT*)lParam;
        if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN ||
            wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
            bool up = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
            char line[64];
            snprintf(line, sizeof(line), "%s|%llu|%lu", up ? "KU" : "KD",
                     (unsigned long long)NowMs(), (unsigned long)p->vkCode);
            EnqueueEvent(line, false);
        }
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

// 钩子线程: 安装低级钩子并跑消息循环 (低级钩子必须挂在有消息循环的线程)
DWORD WINAPI HookThreadProc(LPVOID) {
    g_bqmr_HookMouse = SetWindowsHookExW(WH_MOUSE_LL, MouseHookProc, NULL, 0);
    g_bqmr_HookKbd = SetWindowsHookExW(WH_KEYBOARD_LL, KbdHookProc, NULL, 0);
    if (!g_bqmr_HookMouse && !g_bqmr_HookKbd) {
        BqmrLog("低级钩子安装失败");
    }
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_bqmr_HookKbd) { UnhookWindowsHookEx(g_bqmr_HookKbd); g_bqmr_HookKbd = NULL; }
    if (g_bqmr_HookMouse) { UnhookWindowsHookEx(g_bqmr_HookMouse); g_bqmr_HookMouse = NULL; }
    return 0;
}

// v1.2: 停止钩子采集并回收钩子线程 (录制正常停止 / 写盘失败自动停录共用)
void StopHooksAndWait() {
    if (g_bqmr_HookThread) {
        PostThreadMessageW(g_bqmr_HookThreadId, WM_QUIT, 0, 0);
        WaitForSingleObject(g_bqmr_HookThread, 3000);
        CloseHandle(g_bqmr_HookThread);
        g_bqmr_HookThread = NULL;
        g_bqmr_HookThreadId = 0;
    }
}

// 写盘线程: 队列批量落盘, 定期冲刷; 写失败自动停录
DWORD WINAPI WriterThreadProc(LPVOID) {
    ULONGLONG lastFlush = GetTickCount64();
    for (;;) {
        std::string batch;
        {
            std::unique_lock<std::mutex> lk(g_bqmr_QMtx);
            g_bqmr_QCv.wait_for(lk, std::chrono::milliseconds(BQMR::FlushIntervalMs), []() {
                return !g_bqmr_Queue.empty();
            });
            while (!g_bqmr_Queue.empty()) {
                batch += g_bqmr_Queue.front();
                batch += '\n';
                g_bqmr_Queue.pop_front();
            }
        }
        if (!batch.empty() && g_bqmr_RecFile != NULL) {
            DWORD wr = 0;
            if (!WriteFile(g_bqmr_RecFile, batch.c_str(), (DWORD)batch.size(), &wr, NULL)) {
                // v1.2 修复: 写失败必须先复位状态并回收钩子线程,
                // 否则二次录制会叠加第二套钩子造成重复采集
                g_bqmr_WriteFailed.store(true);
                g_bqmr_State.store(0);          // 复位状态, 钩子即刻停收
                StopHooksAndWait();             // 摘除钩子并回收线程
                WriteStateFile("IDLE", L"");
                BqmrLog("录制文件写入失败, 已自动停录并回收钩子");
                break;
            }
        }
        ULONGLONG now = GetTickCount64();
        if (now - lastFlush >= (ULONGLONG)BQMR::FlushIntervalMs) {
            lastFlush = now;
            if (g_bqmr_RecFile != NULL) FlushFileBuffers(g_bqmr_RecFile);
        }
        // 退出条件: 已不在录制态且队列排空
        if (g_bqmr_State.load() != 1) {
            std::lock_guard<std::mutex> lk(g_bqmr_QMtx);
            if (g_bqmr_Queue.empty()) break;
        }
    }
    // 收尾冲刷
    if (g_bqmr_RecFile != NULL) {
        std::string tail;
        {
            std::lock_guard<std::mutex> lk(g_bqmr_QMtx);
            while (!g_bqmr_Queue.empty()) {
                tail += g_bqmr_Queue.front(); tail += '\n';
                g_bqmr_Queue.pop_front();
            }
        }
        if (!tail.empty()) {
            DWORD wr = 0;
            (void)WriteFile(g_bqmr_RecFile, tail.c_str(), (DWORD)tail.size(), &wr, NULL);   // C6031
        }
        FlushFileBuffers(g_bqmr_RecFile);
        CloseHandle(g_bqmr_RecFile);
        g_bqmr_RecFile = NULL;
    }
    g_bqmr_WriterDone.store(true);
    return 0;
}

// 建立录制文件并写入头行 (返回 false = 打开失败)
bool OpenRecordFile() {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t name[64];
    swprintf(name, 64, L"BQMR_%04u%02u%02u_%02u%02u%02u.bqm",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring path = g_bqmr_RecDir + name;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    g_bqmr_RecFile = h;
    g_bqmr_RecFileName = name;
    POINT pt; pt.x = 0; pt.y = 0;
    if (!GetCursorPos(&pt)) { pt.x = 0; pt.y = 0; }   // C6031: 失败按 0,0 处理
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    char head[128];
    snprintf(head, sizeof(head), "BQMR|1|STARTX|%ld|STARTY|%ld|SCREEN|%d|%d\n",
             pt.x, pt.y, sw, sh);
    DWORD wr = 0;
    (void)WriteFile(g_bqmr_RecFile, head, (DWORD)strlen(head), &wr, NULL);   // C6031
    g_bqmr_LastMoveX = pt.x; g_bqmr_LastMoveY = pt.y;
    g_bqmr_LastMoveTick = 0;
    return true;
}

} // anonymous namespace

// ============================================================================
// 七、回放引擎 (读取脚本 -> 瞬移起点 -> 严格 1:1 原始时间轴 SendInput)
// ============================================================================
namespace {

struct BqmrEvent {
    int type;        // 0=M 1=D 2=U 3=W 4=H 5=KD 6=KU
    ULONGLONG t;     // 距开始毫秒 (v1.2: ULONGLONG, 免疫回绕)
    int b;           // 鼠标键 0/1/2 或 滚轮/水平增量或 VK
    LONG x, y;
};

// 解析单个 .bqm 脚本 (成功返回 true)
bool ParseScript(const std::wstring& path, std::vector<BqmrEvent>& evs,
                 LONG& startX, LONG& startY) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::string data;
    char buf[8192] = {0};   // 显式清零, 消除 IntelliSense "未初始化本地变量" 提示
    DWORD rd = 0;
    for (;;) {
        BOOL br = ReadFile(h, buf, sizeof(buf), &rd, NULL);   // C6031: 返回值不再忽略
        if (!br || rd == 0) break;                             // 读失败/读尽即止
        // v1.2: 上限 64MB, 防异常大文件耗尽内存
        if (data.size() + rd > BQMR::MaxScriptBytes) { data.clear(); break; }
        data.append(buf, rd);
    }
    CloseHandle(h);
    if (data.empty()) return false;

    size_t pos = 0;
    bool gotStart = false;
    while (pos <= data.size()) {
        size_t eol = data.find('\n', pos);
        std::string line = (eol == std::string::npos) ? data.substr(pos)
                                                      : data.substr(pos, eol - pos);
        pos = eol + 1;
        if (eol == std::string::npos) pos = data.size() + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) { if (eol == std::string::npos) break; continue; }
        // 按 | 切分
        std::vector<std::string> f;
        size_t p2 = 0;
        for (;;) {
            size_t bar = line.find('|', p2);
            if (bar == std::string::npos) { f.push_back(line.substr(p2)); break; }
            f.push_back(line.substr(p2, bar - p2));
            p2 = bar + 1;
        }
        if (f[0] == "BQMR") {   // 头行
            for (size_t i = 1; i + 1 < f.size(); ++i) {
                if (f[i] == "STARTX") startX = atol(f[i + 1].c_str());
                else if (f[i] == "STARTY") startY = atol(f[i + 1].c_str());
            }
            gotStart = true;
        } else {
            BqmrEvent ev; memset(&ev, 0, sizeof(ev));
            // 事件时间戳在 f[1], 不是 f[0]!
            // f[0] 是类型标识符("M"/"D"/"U"/"W"/"H"/"KD"/"KU"),
            // 原代码 atoll(f[0]) 恒为 0, 导致所有事件 t=0 回放瞬间执行。
            if (f.size() < 2) continue;                 // 防御: 至少 类型|时间戳 两字段
            ev.t = (ULONGLONG)strtoull(f[1].c_str(), NULL, 10);
            char c0 = f[0][0];
            switch (c0) {
            case 'M':
                if (f.size() < 4) continue;
                ev.type = 0; ev.x = atol(f[2].c_str()); ev.y = atol(f[3].c_str()); break;
            case 'D':
                if (f.size() < 5) continue;
                ev.type = 1; ev.b = atoi(f[2].c_str()); ev.x = atol(f[3].c_str()); ev.y = atol(f[4].c_str()); break;
            case 'U':
                if (f.size() < 5) continue;
                ev.type = 2; ev.b = atoi(f[2].c_str()); ev.x = atol(f[3].c_str()); ev.y = atol(f[4].c_str()); break;
            case 'W':
                if (f.size() < 5) continue;
                ev.type = 3; ev.b = atoi(f[2].c_str()); ev.x = atol(f[3].c_str()); ev.y = atol(f[4].c_str()); break;
            case 'H':
                if (f.size() < 5) continue;
                ev.type = 4; ev.b = atoi(f[2].c_str()); ev.x = atol(f[3].c_str()); ev.y = atol(f[4].c_str()); break;
            case 'K':
                if (f.size() < 3) continue;
                if (f[0] == "KD") { ev.type = 5; ev.b = atoi(f[2].c_str()); }
                else if (f[0] == "KU") { ev.type = 6; ev.b = atoi(f[2].c_str()); }
                else continue;
                break;
            default: continue;
            }
            evs.push_back(ev);
        }
        if (eol == std::string::npos) break;
    }
    (void)gotStart;
    return !evs.empty();
}

void PbMouseMove(LONG x, LONG y) {
    INPUT in; memset(&in, 0, sizeof(in));
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw < 2) sw = 2;
    if (sh < 2) sh = 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > sw - 1) x = sw - 1;
    if (y > sh - 1) y = sh - 1;
    in.mi.dx = (LONG)((double)x * 65535.0 / (double)(sw - 1));
    in.mi.dy = (LONG)((double)y * 65535.0 / (double)(sh - 1));
    SendInput(1, &in, sizeof(in));
}

void PbButton(int b, bool down) {
    INPUT in; memset(&in, 0, sizeof(in));
    in.type = INPUT_MOUSE;
    if (b == 0) in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    else if (b == 1) in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    else in.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    SendInput(1, &in, sizeof(in));
}

void PbWheel(int delta, bool horiz) {
    INPUT in; memset(&in, 0, sizeof(in));
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = horiz ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    in.mi.mouseData = (DWORD)delta;
    SendInput(1, &in, sizeof(in));
}

void PbKey(int vk, bool up) {
    INPUT in; memset(&in, 0, sizeof(in));
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = (WORD)vk;
    in.ki.wScan = (WORD)MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    if (up) in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(in));
}

// 回放线程: 严格对齐录制原始时间轴 (1:1 原始速度, 不加速、不跳帧)
// 以回放开始时刻为全局零点(等价录制 t=0), 只有系统真实流逝时间达到事件的
// 录制时间戳才执行该事件; 事件模拟耗时被绝对时间轴吸收, 不会累积导致整体
// 跑快; 卡顿恢复后自动追上当前时刻; 20ms 步长轮询可及时响应停止请求。
// v1.2: 不再读取全局 g_bqmr_PbFile (消除跨线程数据竞争), 由 path 提取文件名。
DWORD WINAPI PlayThreadProc(LPVOID param) {
    std::wstring* path = (std::wstring*)param;
    std::vector<BqmrEvent> evs;
    LONG startX = 0, startY = 0;
    bool ok = ParseScript(*path, evs, startX, startY);
    // 从完整路径提取脚本文件名, 用于状态文件 (线程内局部, 无竞争)
    std::wstring scriptName;
    {
        size_t bs = path->find_last_of(L"\\/");
        scriptName = (bs == std::wstring::npos) ? *path : path->substr(bs + 1);
    }
    delete path;
    if (!ok) {
        g_bqmr_Pb.store(0);
        WriteStateFile("IDLE", L"");
        return 0;
    }

    WriteStateFile("PB", scriptName);
    BqmrLog("回放开始 (严格对齐录制原始时间轴, 1:1 速度)");

    // 瞬移到录制开始那一帧的起点位置
    PbMouseMove(startX, startY);
    Sleep(120);

    const ULONGLONG playStartTick = GetTickCount64();   // 回放全局零点 = 录制 t=0
    size_t idx = 0;
    while (idx < evs.size()) {
        if (g_bqmr_PbStop.load()) break;

        const ULONGLONG elapsed = GetTickCount64() - playStartTick;
        const BqmrEvent& ev = evs[idx];
        // 未到该事件的录制时刻: 小步轮询等待 (兼响应停止请求), 不推进事件索引
        if (elapsed < ev.t) {
            ULONGLONG remain = ev.t - elapsed;
            if (remain > (ULONGLONG)BQMR::PlayStopPollMs)
                remain = (ULONGLONG)BQMR::PlayStopPollMs;
            Sleep((DWORD)remain);
            continue;
        }

        // 系统真实流逝时间 >= 事件录制时刻: 按原速执行该事件
        switch (ev.type) {
        case 0: PbMouseMove(ev.x, ev.y); break;
        case 1: PbMouseMove(ev.x, ev.y); PbButton(ev.b, true); break;
        case 2: PbMouseMove(ev.x, ev.y); PbButton(ev.b, false); break;
        case 3: PbWheel(ev.b, false); break;
        case 4: PbWheel(ev.b, true); break;
        case 5: PbKey(ev.b, false); break;
        case 6: PbKey(ev.b, true); break;
        default: break;
        }
        ++idx;
    }

    // 先保存停止标记再复位, 保证日志准确反映本次结束原因
    const bool stopped = g_bqmr_PbStop.load();
    g_bqmr_Pb.store(0);
    g_bqmr_PbStop.store(false);
    if (g_bqmr_State.load() != 1) WriteStateFile("IDLE", L"");
    BqmrLog(stopped ? "回放已手动中止" : "回放完成 (全程 1:1 原始速度)");
    return 0;
}

// 列出存储目录最近 20 个 .bqm 文件 (新 -> 旧)
std::vector<std::wstring> ListScripts() {
    std::vector<std::wstring> out;
    RefreshRecDir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_bqmr_RecDir + L"*.bqm").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    for (;;) {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(fd.cFileName);
        if (!FindNextFileW(h, &fd)) break;
    }
    FindClose(h);
    struct Cmp {
        bool operator()(const std::wstring& a, const std::wstring& b) const { return a > b; }
    };
    std::sort(out.begin(), out.end(), Cmp());   // 文件名含时间戳, 字典序即时间序
    if (out.size() > 20) out.resize(20);
    return out;
}

// 取最近一次录制脚本文件名 (无则返回空)
std::wstring LatestScript() {
    std::vector<std::wstring> v = ListScripts();
    return v.empty() ? L"" : v[0];
}

// 文件名合法性校验 (防路径穿越)
bool ValidScriptName(const std::wstring& n) {
    if (n.size() < 5 || n.size() > 96) return false;
    if (n.compare(n.size() - 4, 4, L".bqm") != 0) return false;
    for (size_t i = 0; i < n.size(); ++i) {
        wchar_t c = n[i];
        if (!((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') ||
              (c >= L'a' && c <= L'z') || c == L'_' || c == L'.' || c == L'-'))
            return false;
    }
    if (n.find(L"..") != std::wstring::npos) return false;
    return true;
}

} // anonymous namespace

// ============================================================================
// 八、动作实现 (start / stop / play / stoppb / status / files / streamon)
// ============================================================================
namespace {

// v1.2: 清理已结束回放线程的残留句柄
// 仅在 g_bqmr_ApiMtx 持锁时调用; 此时 g_bqmr_Pb==0 说明回放线程已退出,
// 句柄可直接安全关闭 (线程对象引用计数由内核管理, 关闭句柄不影响已退出线程)
void CleanupFinishedPlayback() {
    if (g_bqmr_PbThread && g_bqmr_Pb.load() == 0) {
        CloseHandle(g_bqmr_PbThread);
        g_bqmr_PbThread = NULL;
    }
}

// 内部停止录制: 状态复位 -> 钩子线程退出 -> 写盘线程收尾 -> U盘备份
void DoStopRecording() {
    if (g_bqmr_State.load() != 1) return;
    g_bqmr_State.store(0);                       // 先复位: 钩子立刻停止入库
    WriteStateFile("IDLE", L"");
    StopHooksAndWait();                          // 摘除钩子并回收钩子线程
    // 等写盘线程排空队列并关闭文件 (最多 5 秒)
    if (!g_bqmr_WriterDone.load()) {
        for (int i = 0; i < 250 && !g_bqmr_WriterDone.load(); ++i) Sleep(20);
    }
    if (g_bqmr_WriterThread) { CloseHandle(g_bqmr_WriterThread); g_bqmr_WriterThread = NULL; }
    char lb[160];
    snprintf(lb, sizeof(lb), "录制结束: 文件=%s 事件=%llu 丢弃=%llu",
             WToUtf8(g_bqmr_RecFileName).c_str(),
             (unsigned long long)g_bqmr_EventCount.load(),
             (unsigned long long)g_bqmr_Dropped.load());
    BqmrLog(lb);
    // v1.2: 录制完毕后自动备份到 U 盘 (不在位则跳过)
    BackupRecToUsb();
}

// 内部停止回放
// v1.2: 修复 g_bqmr_PbThread 从未赋值问题 —— 真正等待回放线程退出,
//       杜绝"停止回放后仍注入键鼠 + 随后开始录制并发冲突"
void DoStopPlayback() {
    if (g_bqmr_Pb.load() != 1) {
        CleanupFinishedPlayback();
        return;
    }
    g_bqmr_PbStop.store(true);
    if (g_bqmr_PbThread) {
        WaitForSingleObject(g_bqmr_PbThread, 5000);
        CloseHandle(g_bqmr_PbThread);
        g_bqmr_PbThread = NULL;
    }
    g_bqmr_PbStop.store(false);
    g_bqmr_PbFile.clear();
    if (g_bqmr_State.load() != 1) WriteStateFile("IDLE", L"");
}

} // anonymous namespace

// ============================================================================
// 九、导出接口实现
// ============================================================================

// 初始化
BQMR_API BOOL BQMR_CALL BaiqinMacroRecord_Init(LPCWSTR hostDirUtf16) {
    if (hostDirUtf16 && hostDirUtf16[0]) {
        g_bqmr_HostDir = hostDirUtf16;
        if (g_bqmr_HostDir.back() != L'\\') g_bqmr_HostDir += L'\\';
    } else {
        wchar_t modPath[MAX_PATH + 2] = { 0 };
        GetModuleFileNameW(NULL, modPath, MAX_PATH);
        wchar_t* slash = wcsrchr(modPath, L'\\');
        if (slash) *(slash + 1) = 0;
        g_bqmr_HostDir = modPath;
    }
    RefreshRecDir();
    RecoverStateFile();
    BqmrLog("BaiqinMacroRecord 初始化完成");
    return TRUE;
}

// 生成子网站 HTML (按钮均为纯表情图标按钮, 无文字)
BQMR_API int BQMR_CALL BaiqinMacroRecord_GetPage(const char* siteNameUtf8,
                                                 char* buf, int bufSize) {
    (void)siteNameUtf8;
    if (!buf || bufSize <= 0) return -1;
    std::string page;
    page.reserve(24 * 1024);
    page +=
        "<!DOCTYPE html>\r\n<html lang='zh-CN'>\r\n<head>\r\n<meta charset='utf-8'>\r\n"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>\r\n"
        "<title>键鼠宏 BaiqinMacroRecord</title>\r\n"
        "<style>\r\n"
        "*{box-sizing:border-box;margin:0;padding:0;}\r\n"
        "body{font-family:'Segoe UI',system-ui,sans-serif;background:#0f172a;color:#e2e8f0;"
        "min-height:100vh;padding:14px;max-width:860px;margin:0 auto;}\r\n"
        "a{color:#60a5fa;text-decoration:none;}\r\n"
        ".bar{display:flex;align-items:center;gap:10px;margin-bottom:14px;}\r\n"
        ".back{display:inline-block;padding:7px 14px;border-radius:8px;background:#1e293b;"
        "color:#e2e8f0;font-size:14px;}\r\n"
        "h1{font-size:19px;font-weight:600;}\r\n"
        ".card{background:#1e293b;border-radius:12px;padding:14px;margin-bottom:12px;}\r\n"
        ".btnrow{display:flex;gap:10px;flex-wrap:wrap;}\r\n"
        "button.big{flex:1;min-width:120px;padding:16px 8px;font-size:26px;border:none;"
        "border-radius:12px;cursor:pointer;background:#334155;color:#e2e8f0;"
        "transition:transform .06s;}\r\n"
        "button.big:active{transform:scale(.96);}\r\n"
        "button.big:disabled{opacity:.35;cursor:not-allowed;}\r\n"
        "button.rec{background:#7f1d1d;}button.stop{background:#3f3f46;}\r\n"
        "button.play{background:#14532d;}button.stoppb{background:#7c2d12;}\r\n"
        ".pill{display:inline-block;padding:3px 12px;border-radius:999px;font-size:13px;"
        "background:#334155;}\r\n"
        ".pill.on{background:#b91c1c;color:#fff;}\r\n"
        ".pill.pb{background:#15803d;color:#fff;}\r\n"
        "img#scr{width:100%;border-radius:8px;background:#000;min-height:120px;"
        "display:block;}\r\n"
        "select{width:100%;padding:8px;border-radius:8px;background:#0f172a;color:#e2e8f0;"
        "border:1px solid #334155;font-size:14px;margin-top:6px;}\r\n"
        "label.chk{display:flex;align-items:center;gap:6px;font-size:13px;color:#94a3b8;"
        "margin-top:8px;cursor:pointer;}\r\n"
        ".info{font-size:13px;color:#94a3b8;line-height:1.9;word-break:break-all;}\r\n"
        ".info b{color:#e2e8f0;font-weight:600;}\r\n"
        "</style>\r\n"
        "</head>\r\n<body>\r\n"
        "<div class='bar'><a class='back' href='/'>&#x2b05; 返回主控</a>"
        "<h1>&#x1f534; 键鼠宏 BaiqinMacroRecord</h1></div>\r\n"
        "<div class='card'>\r\n"
        "  <div style='display:flex;align-items:center;gap:8px;margin-bottom:10px;'>"
        "<span id='pill' class='pill'>空闲</span>"
        "<span id='dur' class='info' style='margin-left:auto;'></span></div>\r\n"
        "  <div class='btnrow'>\r\n"
        "    <button class='big rec'  id='bRec'  title='开始录制'>&#x1f534;</button>\r\n"
        "    <button class='big stop' id='bStop' title='停止录制'>&#x2b1b;</button>\r\n"
        "    <button class='big play' id='bPlay' title='回放'>&#x25b6;&#xfe0f;</button>\r\n"
        "    <button class='big stoppb' id='bStopPb' title='停止回放'>&#x23f9;&#xfe0f;</button>\r\n"
        "  </div>\r\n"
        "  <div class='info' style='margin-top:10px;'>"
        "&#x1f4c1; 存储: <b id='stDir'>-</b> &#160; 事件: <b id='stEv'>0</b> "
        " 丢弃: <b id='stDrop'>0</b><br>&#x1f4c4; 文件: <b id='stFile'>-</b></div>\r\n"
        "</div>\r\n"
        "<div class='card'>\r\n"
        "  <div class='info' style='margin-bottom:6px;'>&#x1f5a5;&#xfe0f; 屏幕实时画面"
        " (BaiqinStreamGuard) <span id='scrState'></span></div>\r\n"
        "  <img id='scr' alt='屏幕画面'>\r\n"
        "  <label class='chk'><input type='checkbox' id='audChk'> &#x1f50a; 传输电脑声音"
        " (音频流, BaiqinStreamGuard Loopback)</label>\r\n"
        "</div>\r\n"
        "<div class='card'>\r\n"
        "  <div class='info'>&#x25b6;&#xfe0f; 回放脚本 (默认最近一次录制, 1:1 原始速度回放)</div>\r\n"
        "  <select id='selFile'></select>\r\n"
        "</div>\r\n"
        "<div class='card info' id='msg'>&#x2139;&#xfe0f; 提示: 录制/回放状态不受本页刷新影响; "
        "脚本默认保存在 exe 目录, 录制完毕后自动备份到 U 盘; 回放严格按录制时 "
        "1:1 原始速度执行。</div>\r\n"
        "<script>\r\n"
        "var API='/BaiqinMacroRecord/api';\r\n"
        "var rec=0,pb=0,rate=0,screenOn=0,audioOn=0,frameTimer=null,audioBusy=false,nextAt=0,actx=null;\r\n"
        "function $(id){return document.getElementById(id);}\r\n"
        "function post(body){\r\n"
        "  return fetch(API,{method:'POST',cache:'no-store',body:body})\r\n"
        "   .then(function(r){return r.json();})\r\n"
        "   .catch(function(){return null;});\r\n"
        "}\r\n"
        "function fmtMs(ms){\r\n"
        "  var s=Math.floor(ms/1000);var m=Math.floor(s/60);s=s%60;\r\n"
        "  return m+':'+(s<10?'0':'')+s;\r\n"
        "}\r\n"
        "function render(j){\r\n"
        "  if(!j||!j.ok)return;\r\n"
        "  rec=j.rec;pb=j.pb;rate=j.rate||0;screenOn=j.screen?1:0;\r\n"
        "  var pill=$('pill');\r\n"
        "  if(rec){pill.textContent='\\u5f55\\u5236\\u4e2d';pill.className='pill on';}\r\n"
        "  else if(pb){pill.textContent='\\u56de\\u653e\\u4e2d';pill.className='pill pb';}\r\n"
        "  else{pill.textContent='\\u7a7a\\u95f2';pill.className='pill';}\r\n"
        "  $('dur').textContent=rec?('\\u5df2\\u5f55 '+fmtMs(j.recms||0)):'';\r\n"
        "  $('bRec').disabled=rec||pb;$('bStop').disabled=!rec;\r\n"
        "  $('bPlay').disabled=rec||pb;$('bStopPb').disabled=!pb;\r\n"
        "  $('stDir').textContent=(j.dir||'-')+' (U\\u76d8\\u5907\\u4efd:'+(j.usb?'\\u2714':'\\u2716')+')';\r\n"
        "  $('stEv').textContent=j.events||0;$('stDrop').textContent=j.dropped||0;\r\n"
        "  $('stFile').textContent=(rec&&j.file)?j.file:(pb&&j.pbf)?j.pbf:(j.last||'-');\r\n"
        "  $('scrState').textContent=screenOn?'\\u2714':'\\u2716';\r\n"
        "  var sel=$('selFile'),cur=sel.value;sel.innerHTML='';\r\n"
        "  var opt=document.createElement('option');opt.value='';\r\n"
        "  opt.textContent='\\u6700\\u8fd1\\u4e00\\u6b21\\u5f55\\u5236';sel.appendChild(opt);\r\n"
        "  var files=j.files||[];\r\n"
        "  for(var i=0;i<files.length;i++){\r\n"
        "    var o=document.createElement('option');o.value=files[i];o.textContent=files[i];\r\n"
        "    sel.appendChild(o);\r\n"
        "  }\r\n"
        "  if(cur){sel.value=cur;if(sel.selectedIndex<0)sel.value='';}\r\n"
        "  startFrame();\r\n"
        "}\r\n"
        "function poll(){post('action=status').then(render);}\r\n"
        "function startFrame(){\r\n"
        "  if(frameTimer){clearInterval(frameTimer);frameTimer=null;}\r\n"
        "  if(!screenOn)return;\r\n"
        "  frameTimer=setInterval(function(){\r\n"
        "    fetch('/BaiqinMacroRecord/frame',{cache:'no-store'})\r\n"
        "      .then(function(r){if(!r.ok)throw 0;return r.blob();})\r\n"
        "      .then(function(b){\r\n"
        "        var im=$('scr');\r\n"
        "        if(im._u)URL.revokeObjectURL(im._u);   // v1.2: 及时释放旧 blob URL\r\n"
        "        im._u=URL.createObjectURL(b);im.src=im._u;\r\n"
        "      })\r\n"
        "      .catch(function(){});\r\n"
        "  },120);\r\n"
        "}\r\n"
        "function audioLoop(){\r\n"
        "  if(!audioOn||audioBusy)return;\r\n"
        "  audioBusy=true;\r\n"
        "  fetch('/BaiqinMacroRecord/audio',{cache:'no-store'})\r\n"
        "    .then(function(r){return r.arrayBuffer();})\r\n"
        "    .then(function(ab){\r\n"
        "      audioBusy=false;\r\n"
        "      if(!audioOn||!ab||ab.byteLength<4)return;\r\n"
        "      if(!rate)return;\r\n"
        "      if(!actx)actx=new (window.AudioContext||window.webkitAudioContext)();\r\n"
        "      var n=Math.floor(ab.byteLength/2);\r\n"
        "      var buf=actx.createBuffer(1,n,rate);\r\n"
        "      var ch=buf.getChannelData(0),dv=new DataView(ab);\r\n"
        "      for(var i=0;i<n;i++)ch[i]=dv.getInt16(i*2,true)/32768;\r\n"
        "      var src=actx.createBufferSource();src.buffer=buf;src.connect(actx.destination);\r\n"
        "      var now=actx.currentTime;if(nextAt<now+0.05)nextAt=now+0.05;\r\n"
        "      if(nextAt<now)nextAt=now;\r\n"
        "      src.start(nextAt);nextAt+=buf.duration;\r\n"
        "      if(audioOn)setTimeout(audioLoop,10);\r\n"
        "    })\r\n"
        "    .catch(function(){audioBusy=false;if(audioOn)setTimeout(audioLoop,400);});\r\n"
        "}\r\n"
        "$('bRec').onclick=function(){post('action=start').then(poll);msg2('\\u5f55\\u5236\\u542f\\u52a8\\u4e2d...');};\r\n"
        "$('bStop').onclick=function(){post('action=stop').then(poll);msg2('\\u5f55\\u5236\\u505c\\u6b62\\u4e2d...');};\r\n"
        "$('bPlay').onclick=function(){\r\n"
        "  var f=$('selFile').value;\r\n"
        "  post('action=play'+(f?('&file='+encodeURIComponent(f)):'')).then(function(j){\r\n"
        "    if(j&&!j.ok)msg2('\\u56de\\u653e\\u5931\\u8d25: '+(j.msg||''));\r\n"
        "    poll();\r\n"
        "  });\r\n"
        "};\r\n"
        "$('bStopPb').onclick=function(){post('action=stoppb').then(poll);};\r\n"
        "$('audChk').onchange=function(){\r\n"
        "  audioOn=this.checked;\r\n"
        "  if(audioOn){if(actx&&actx.state==='suspended')actx.resume();nextAt=0;audioLoop();}\r\n"
        "};\r\n"
        "function msg2(s){$('msg').textContent=s;}\r\n"
        "post('action=streamon');\r\n"
        "poll();setInterval(poll,1200);\r\n"
        "</script>\r\n"
        "</body>\r\n</html>\r\n";

    if ((int)page.size() + 1 > bufSize) return -1;
    memcpy(buf, page.c_str(), page.size() + 1);
    return (int)page.size();
}

// API 通道
BQMR_API int BQMR_CALL BaiqinMacroRecord_Api(const char* bodyUtf8, char* out, int outSize) {
    if (!bodyUtf8 || !out || outSize <= 0) return 0;
    std::string body(bodyUtf8);
    std::string action = FormValue(body, "action");
    std::string resp;
    std::lock_guard<std::mutex> apiLk(g_bqmr_ApiMtx);

    if (action == "status" || action.empty()) {
        RefreshRecDir();
        std::vector<std::wstring> files = ListScripts();
        std::string filesArr = "[";
        for (size_t i = 0; i < files.size(); ++i) {
            if (i) filesArr += ",";
            filesArr += JStr(WToUtf8(files[i]));
        }
        filesArr += "]";
        int sr = 0, chn = 0, bits = 0;
        if (g_bqsg_GetFormat && g_bqsg_GetFormat(&sr, &chn, &bits) == 0) { /* ok */ }
        else sr = 0;
        char head[512];
        snprintf(head, sizeof(head),
                 "{\"ok\":1,\"rec\":%d,\"pb\":%d,\"file\":%s,\"pbf\":%s,\"last\":%s,"
                 "\"dir\":%s,\"usb\":%d,\"events\":%llu,\"dropped\":%llu,\"recms\":%llu,"
                 "\"screen\":%d,\"audio\":%d,\"rate\":%d,\"files\":%s}",
                 g_bqmr_State.load(), g_bqmr_Pb.load(),
                 JStr(WToUtf8(g_bqmr_RecFileName)).c_str(),
                 JStr(WToUtf8(g_bqmr_PbFile)).c_str(),
                 (g_bqmr_State.load() != 1 && !g_bqmr_RecFileName.empty()
                      ? JStr(WToUtf8(g_bqmr_RecFileName)).c_str() : "\"\""),
                 JStr(WToUtf8(g_bqmr_RecDir)).c_str(), g_bqmr_UsbMode.load(),
                 (unsigned long long)g_bqmr_EventCount.load(),
                 (unsigned long long)g_bqmr_Dropped.load(),
                 g_bqmr_State.load() == 1
                     ? (unsigned long long)(GetTickCount64() - g_bqmr_RecStartTick) : 0ull,
                 g_bqsg_ScreenOn.load() ? 1 : 0, g_bqsg_AudioOn.load() ? 1 : 0,
                 sr, filesArr.c_str());
        resp = head;
    }
    else if (action == "start") {
        if (g_bqmr_State.load() == 1) {
            resp = "{\"ok\":0,\"msg\":\"\\u5df2\\u5904\\u4e8e\\u5f55\\u5236\\u72b6\\u6001\"}";
        } else {
            DoStopPlayback();                       // 回放中先停回放 (真正等待线程退出)
            RefreshRecDir();
            if (OpenRecordFile()) {
                g_bqmr_EventCount.store(0);
                g_bqmr_Dropped.store(0);
                g_bqmr_WriteFailed.store(false);
                g_bqmr_RecStartTick = GetTickCount64();
                g_bqmr_State.store(1);
                WriteStateFile("REC", g_bqmr_RecFileName);
                g_bqmr_WriterDone.store(false);
                g_bqmr_WriterThread = CreateThread(NULL, 0, WriterThreadProc, NULL, 0, NULL);
                g_bqmr_HookThread = CreateThread(NULL, 0, HookThreadProc, NULL, 0,
                                                 &g_bqmr_HookThreadId);
                BqmrLog("录制开始");
                resp = "{\"ok\":1,\"msg\":\"\\u5f55\\u5236\\u5f00\\u59cb\",\"file\":" +
                       JStr(WToUtf8(g_bqmr_RecFileName)) + "}";
            } else {
                resp = "{\"ok\":0,\"msg\":\"\\u5f55\\u5236\\u6587\\u4ef6\\u521b\\u5efa\\u5931\\u8d25\"}";
            }
        }
    }
    else if (action == "stop") {
        if (g_bqmr_State.load() == 1) {
            DoStopRecording();
            resp = "{\"ok\":1,\"msg\":\"\\u5f55\\u5236\\u5df2\\u505c\\u6b62\",\"events\":" +
                   std::to_string((unsigned long long)g_bqmr_EventCount.load()) + "}";
        } else {
            resp = "{\"ok\":1,\"msg\":\"\\u5f53\\u524d\\u672a\\u5904\\u4e8e\\u5f55\\u5236\\u72b6\\u6001\"}";
        }
    }
    else if (action == "play") {
        if (g_bqmr_State.load() == 1) {
            resp = "{\"ok\":0,\"msg\":\"\\u8bf7\\u5148\\u505c\\u6b62\\u5f55\\u5236\\u518d\\u56de\\u653e\"}";
        } else if (g_bqmr_Pb.load() == 1) {
            resp = "{\"ok\":0,\"msg\":\"\\u5df2\\u5904\\u4e8e\\u56de\\u653e\\u72b6\\u6001\"}";
        } else {
            CleanupFinishedPlayback();              // 清理上次正常完成回放的残留句柄
            RefreshRecDir();
            std::string fname = UrlDecode(FormValue(body, "file"));
            std::wstring path;
            if (!fname.empty()) {
                std::wstring w = Utf8ToW(fname);
                if (!ValidScriptName(w)) {
                    resp = "{\"ok\":0,\"msg\":\"\\u6587\\u4ef6\\u540d\\u975e\\u6cd5\"}";
                    goto Done;
                }
                path = g_bqmr_RecDir + w;
                if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    resp = "{\"ok\":0,\"msg\":\"\\u6587\\u4ef6\\u4e0d\\u5b58\\u5728\"}";
                    goto Done;
                }
                g_bqmr_PbFile = w;
            } else {
                std::wstring latest = LatestScript();
                if (latest.empty()) {
                    resp = "{\"ok\":0,\"msg\":\"\\u6682\\u65e0\\u5f55\\u5236\\u811a\\u672c\\u6587\\u4ef6\"}";
                    goto Done;
                }
                path = g_bqmr_RecDir + latest;
                g_bqmr_PbFile = latest;
            }
            g_bqmr_PbStop.store(false);
            g_bqmr_Pb.store(1);
            std::wstring* param = new std::wstring(path);
            // v1.2: 句柄存全局由控制侧管理, 不再此处 CloseHandle,
            //       保证 DoStopPlayback 能真正等待回放线程退出
            g_bqmr_PbThread = CreateThread(NULL, 0, PlayThreadProc, param, 0, NULL);
            if (!g_bqmr_PbThread) {
                g_bqmr_Pb.store(0);
                delete param;
                resp = "{\"ok\":0,\"msg\":\"\\u56de\\u653e\\u7ebf\\u7a0b\\u521b\\u5efa\\u5931\\u8d25\"}";
                goto Done;
            }
            resp = "{\"ok\":1,\"msg\":\"\\u56de\\u653e\\u5f00\\u59cb\"}";
        }
    }
    else if (action == "stoppb") {
        if (g_bqmr_Pb.load() == 1) {
            DoStopPlayback();
            resp = "{\"ok\":1,\"msg\":\"\\u56de\\u653e\\u5df2\\u505c\\u6b62\"}";
        } else {
            resp = "{\"ok\":1,\"msg\":\"\\u5f53\\u524d\\u672a\\u5904\\u4e8e\\u56de\\u653e\\u72b6\\u6001\"}";
        }
    }
    else if (action == "streamon") {
        BqsgEnsureStreams();
        char b2[128];
        snprintf(b2, sizeof(b2),
                 "{\"ok\":1,\"screen\":%d,\"audio\":%d}",
                 g_bqsg_ScreenOn.load() ? 1 : 0, g_bqsg_AudioOn.load() ? 1 : 0);
        resp = b2;
    }
    else {
        resp = "{\"ok\":0,\"msg\":\"unknown action\"}";
    }
Done:
    if ((int)resp.size() + 1 > outSize) return -1;
    memcpy(out, resp.c_str(), resp.size() + 1);
    return (int)resp.size();
}

// 屏幕帧转发
BQMR_API int BQMR_CALL BaiqinMacroRecord_GetFrame(unsigned char* buf, int bufSize) {
    if (!BqsgLoad()) return 0;
    if (!g_bqsg_GetFrame) return 0;
    if (!g_bqsg_ScreenOn.load()) BqsgEnsureStreams();
    unsigned int need = 0;
    int rc = g_bqsg_GetFrame(buf, (unsigned int)bufSize, &need);
    if (rc == 0 && need > 0) return (int)need;
    if (rc != 0 && need > 0 && buf) return -(int)need;   // 缓冲不足, 返回负的所需大小
    return 0;
}

// 音频 PCM 转发
BQMR_API int BQMR_CALL BaiqinMacroRecord_GetAudio(unsigned char* buf, int bufSize) {
    if (!BqsgLoad()) return -1;
    if (!g_bqsg_ReadAudio) return -1;
    if (!g_bqsg_AudioOn.load()) BqsgEnsureStreams();
    unsigned int got = 0;
    if (g_bqsg_ReadAudio(buf, (unsigned int)bufSize, &got) == 0) return (int)got;
    return -1;
}

BQMR_API int BQMR_CALL BaiqinMacroRecord_GetAudioSampleRate(void) {
    if (!BqsgLoad() || !g_bqsg_GetFormat) return 0;
    int sr = 0, chn = 0, bits = 0;
    if (g_bqsg_GetFormat(&sr, &chn, &bits) == 0) return sr;
    return 0;
}

// ============================================================================
// 十、DLL 标准入口
// ============================================================================
BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hinstDLL);
        g_bqmr_SelfModule = (HMODULE)hinstDLL;   // 记录自身模块, 定位 StreamGuard
        break;
    case DLL_PROCESS_DETACH:
        // 宿主卸载: 尽力收尾 (DllMain 中不能等待线程/获取锁, 只能直接清理)
        g_bqmr_State.store(0);
        g_bqmr_PbStop.store(true);
        g_bqmr_Pb.store(0);
        // v1.2: 摘除低级钩子, 防止回调指向已卸载代码导致宿主崩溃
        if (g_bqmr_HookKbd) { UnhookWindowsHookEx(g_bqmr_HookKbd); g_bqmr_HookKbd = NULL; }
        if (g_bqmr_HookMouse) { UnhookWindowsHookEx(g_bqmr_HookMouse); g_bqmr_HookMouse = NULL; }
        if (g_bqmr_HookThreadId) PostThreadMessageW(g_bqmr_HookThreadId, WM_QUIT, 0, 0);
        // 关闭录制文件句柄, 尽量落盘
        if (g_bqmr_RecFile) { FlushFileBuffers(g_bqmr_RecFile); CloseHandle(g_bqmr_RecFile); g_bqmr_RecFile = NULL; }
        // 关闭残留回放线程句柄 (线程对象引用计数由内核管理)
        if (g_bqmr_PbThread) { CloseHandle(g_bqmr_PbThread); g_bqmr_PbThread = NULL; }
        // v1.5: 日志内存缓冲兜底落盘 (TryEnter, 尽力而为不阻塞卸载)
        BqmrLog_FlushFinal();
        break;
    default:
        break;
    }
    (void)hinstDLL;
    return TRUE;
}
