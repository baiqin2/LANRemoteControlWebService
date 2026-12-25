//=====================================================================
//【优化：程序展示名称调整】程序内置产品描述字符串改为「文件后台传输Web服务器」
//   注意: 磁盘 exe 文件名仍为 LANFileShareSvc.exe 不变
//   注意: 任务管理器/属性窗口显示名称需同步修改 LANFileShareSvc.rc 中 VERSIONINFO 的 FileDescription 字段
//         (此处仅标注, .rc 文件不在输出范围, 但编译时 rc 文件须与本描述保持一致)
// LANFileShareSvc.cpp - 文件后台传输Web服务器 (exe)
// 编译(VS2022 Release):
//   rc LANFileShareSvc.rc
//   cl /EHsc /MT /O2 LANFileShareSvc.cpp LANFileShareSvc.res /link ws2_32.lib
//   运行库选 /MT(静态链接), 确保无 VS 环境也能运行
// 【更新】已移除k01.ico图标资源, exe使用系统默认控制台图标, 不再依赖ico文件
// 功能: 读取 baiqin_config.ini(与主程序全面合并) -> 加载两个 DLL -> 启动 HTTP 服务 -> 请求分发
//=====================================================================

//FIX: 抑制 MSVC CRT 安全警告(C4996), 如 fopen/atoi 等, 防止 /WX 或 SDL 检查下编译失败
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

//FIX: 抑制 MSVC 编码警告(C4819), 防止 UTF-8 源文件在 GBK(936) 系统下报警告
#if defined(_MSC_VER)
#pragma warning(disable: 4819)
#endif

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

// 静默 VS2022 中 std::tr1 弃用警告(C4996 / STL4002), 防止 /WX 下编译失败
#ifndef _SILENCE_STDEXT_TR1_NAMESPACE_DEPRECATION_WARNING
#define _SILENCE_STDEXT_TR1_NAMESPACE_DEPRECATION_WARNING
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>   //FIX: 新增, 用于调试日志的 va_list/vfprintf
#include <string>
#include <vector>
#include <map>
#include <algorithm>

//=====================================================================
// 删除保护名单（与 FileApi / WebRender / BaiqinUploadqueue 共用的唯一配置区）
//   本 exe 内也编译进一份，用于和 FileApi.dll 里的名单比对指纹，
//   从而在 /api/protect/list 里直接暴露"DLL 到底换没换"。
//=====================================================================
#include "../Shared/BaiqinProtectedFiles.h"

#pragma comment(lib, "ws2_32.lib")

//=====================================================================
// 【单实例控制】Mutex 名称, 仅依靠 Windows 内核机制实现单实例
//   程序重复打开时直接自动退出, 无报错弹窗
//=====================================================================
static const char* SINGLE_INSTANCE_MUTEX = "LANFileShareSvc_SingleInstance_Mutex_2026";
static HANDLE g_hSingleInstanceMutex = NULL;
//=====================================================================
// 【新增】命名关闭事件: GUI 管理器通过 OpenEvent+SetEvent 触发本服务优雅退出
//   手动重置事件, 初始未触发; 同会话 Local 命名空间, GUI 与 Svc 均可访问
//=====================================================================
static const char* SHUTDOWN_EVENT_NAME = "LANFileShareSvc_Shutdown_Event_2026";
static HANDLE g_hShutdownEvent = NULL;

//【优化：程序展示名称调整】程序内置产品描述字符串, 磁盘文件名LANFileShareSvc不变
static const char* PRODUCT_DESCRIPTION = "LANFileShareSvc"; // v14: 移除自定义描述, 取决于项目名

//=====================================================================
// 【模块1】配置管理 —— 全面重构: 配置统一并入 baiqin_config.ini
//   原 configA.ini 已废弃, 所有配置项与主程序/托盘共用同一份 ini:
//     [baiqin]  FileSharePort = 文件互传服务端口(默认7283)
//               Port          = 主远控网站端口(默认7281, 供"返回主远控"跳转)
//               IP            = 监听IP(默认0.0.0.0)
//     [server]  upload_limit_kb = 上传限速(KB/s, 0=不限)
//     [upload]  chunk_size_mb / temp_upload_dir
//     [search]  max_depth / max_results
//     [ui]      color_interval_ms
//   ini 查找顺序: exe所在目录 -> %APPDATA%\LANRemoteControlWebService\
//=====================================================================
static const int DEFAULT_PORT      = 7283;   // 文件互传服务默认端口
static const int DEFAULT_MAIN_PORT = 7281;   // 主远控网站默认端口

struct ServerConfig {
    char ip[64];
    int  port;
    int  main_port;              // 主远控网站端口(返回主远控按钮使用)
    int  upload_limit_kb;
    int  chunk_size_mb;          // 单分片大小(MB), 可配置
    int  max_upload_files;      // 单次批量上传文件数上限(默认20)
    int  file_sort;              // 网站文件列表排序: 0=名称 1=修改时间(新->旧) 2=文件大小(大->小) [web]
    char temp_upload_dir[260];   // 分片临时存储目录
    //【重构】搜索配置字段统一从 baiqin_config.ini 读取
    int  search_max_depth;       // 搜索最大递归深度, 默认10
    int  search_max_results;     // 搜索最大返回条目数, 默认500
    int  crypt_max_concurrent;   // 同时在跑的加解密文件数, 默认3, 范围1~16
    int  crypt_policy;           // 加解密落地策略: 0=strict 严格 1=fallback 降级 [crypt] fallback_policy
};

// 获取 exe 所在目录
static void GetExeDir(char* dir, int size) {
    GetModuleFileNameA(NULL, dir, size);
    char* p = strrchr(dir, '\\');
    if (p) *p = '\0';
}

// ---- 配置持久化状态(baiqin_config.ini) ----
static char    g_iniPathA[MAX_PATH] = {0};   // ini 路径(ANSI)
static wchar_t g_iniPathW[MAX_PATH] = {0};   // ini 路径(宽字符)
static bool    g_iniUtf16 = false;           // ini 是否为 UTF-16 LE 编码

// 检测 ini 编码: UTF-16 LE(FF FE BOM)返回 true, 否则 false
static bool DetectIniEncoding(const char* path) {
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BYTE bom[3] = {0};
    DWORD read = 0;
    bool utf16 = false;
    if (ReadFile(h, bom, 3, &read, NULL) && read >= 2 &&
        bom[0] == 0xFF && bom[1] == 0xFE) {
        utf16 = true;
    }
    CloseHandle(h);
    return utf16;
}

// 定位 baiqin_config.ini: 优先 exe 目录, 其次 APPDATA(与主程序 ConfigBaseDir 一致)
static bool GetBaiqinIniPath(char* outPath, int size) {
    char dir[MAX_PATH];
    GetExeDir(dir, MAX_PATH);
    snprintf(outPath, size, "%s\\baiqin_config.ini", dir);
    if (GetFileAttributesA(outPath) != INVALID_FILE_ATTRIBUTES) return true;
    char appData[MAX_PATH] = {0};
    if (GetEnvironmentVariableA("APPDATA", appData, MAX_PATH) > 0) {
        snprintf(outPath, size, "%s\\LANRemoteControlWebService\\baiqin_config.ini", appData);
        if (GetFileAttributesA(outPath) != INVALID_FILE_ATTRIBUTES) return true;
    }
    return false;
}

// UTF-16 ini: 按 W API 读取字符串并转为 ANSI(GBK) 写入 char 缓冲区
static void GetIniStrW2A(const wchar_t* section, const wchar_t* key,
                         const wchar_t* def, char* out, int outLen,
                         const wchar_t* iniW) {
    wchar_t buf[512] = {0};
    GetPrivateProfileStringW(section, key, def, buf, 512, iniW);
    int len = WideCharToMultiByte(CP_ACP, 0, buf, -1, NULL, 0, NULL, NULL);
    if (len > 0 && len <= outLen) {
        WideCharToMultiByte(CP_ACP, 0, buf, -1, out, len, NULL, NULL);
    } else if (outLen > 0) {
        out[0] = '\0';
    }
}

// 缺失配置项自动补写默认值(UTF-16/ANSI 自适应), 使用户可在同一份 ini 中直接查看修改
static void EnsureConfigKeys() {
    if (g_iniUtf16) {
        if (GetPrivateProfileIntW(L"baiqin", L"FileSharePort", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"baiqin", L"FileSharePort", L"7283", g_iniPathW);
        if (GetPrivateProfileIntW(L"server", L"upload_limit_kb", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"server", L"upload_limit_kb", L"0", g_iniPathW);
        if (GetPrivateProfileIntW(L"upload", L"chunk_size_mb", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"upload", L"chunk_size_mb", L"5", g_iniPathW);
        if (GetPrivateProfileIntW(L"upload", L"max_upload_files", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"upload", L"max_upload_files", L"20", g_iniPathW);
        if (GetPrivateProfileIntW(L"search", L"max_depth", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"search", L"max_depth", L"10", g_iniPathW);
        if (GetPrivateProfileIntW(L"search", L"max_results", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"search", L"max_results", L"500", g_iniPathW);
        if (GetPrivateProfileIntW(L"ui", L"color_interval_ms", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"ui", L"color_interval_ms", L"500", g_iniPathW);
        if (GetPrivateProfileIntW(L"crypt", L"max_concurrent", -1, g_iniPathW) == -1)
            WritePrivateProfileStringW(L"crypt", L"max_concurrent", L"3", g_iniPathW);
        {   wchar_t polDef[16] = { 0 };
            GetPrivateProfileStringW(L"crypt", L"fallback_policy", L"", polDef, 16, g_iniPathW);
            if (polDef[0] == L'\0') WritePrivateProfileStringW(L"crypt", L"fallback_policy", L"strict", g_iniPathW);
        }
    } else {
        if (GetPrivateProfileIntA("baiqin", "FileSharePort", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("baiqin", "FileSharePort", "7283", g_iniPathA);
        if (GetPrivateProfileIntA("server", "upload_limit_kb", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("server", "upload_limit_kb", "0", g_iniPathA);
        if (GetPrivateProfileIntA("upload", "chunk_size_mb", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("upload", "chunk_size_mb", "5", g_iniPathA);
        if (GetPrivateProfileIntA("upload", "max_upload_files", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("upload", "max_upload_files", "20", g_iniPathA);
        if (GetPrivateProfileIntA("search", "max_depth", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("search", "max_depth", "10", g_iniPathA);
        if (GetPrivateProfileIntA("search", "max_results", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("search", "max_results", "500", g_iniPathA);
        if (GetPrivateProfileIntA("ui", "color_interval_ms", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("ui", "color_interval_ms", "500", g_iniPathA);
        if (GetPrivateProfileIntA("crypt", "max_concurrent", -1, g_iniPathA) == -1)
            WritePrivateProfileStringA("crypt", "max_concurrent", "3", g_iniPathA);
        {   char polDef[16] = { 0 };
            GetPrivateProfileStringA("crypt", "fallback_policy", "", polDef, 16, g_iniPathA);
            if (polDef[0] == '\0') WritePrivateProfileStringA("crypt", "fallback_policy", "strict", g_iniPathA);
        }
    }
}

// 加载配置: 统一从 baiqin_config.ini 读取(原 configA.ini 已废弃)
static void LoadConfig(ServerConfig& cfg) {
    char exeDir[MAX_PATH];
    GetExeDir(exeDir, MAX_PATH);

    // 默认值
    snprintf(cfg.ip, 64, "0.0.0.0");
    cfg.port = DEFAULT_PORT;
    cfg.main_port = DEFAULT_MAIN_PORT;
    cfg.upload_limit_kb = 0;
    cfg.chunk_size_mb = 5;
    cfg.max_upload_files = 20;
    cfg.file_sort = 0;
    cfg.search_max_depth = 10;
    cfg.search_max_results = 500;
    cfg.crypt_max_concurrent = 3;
    cfg.crypt_policy = 0;
    cfg.temp_upload_dir[0] = '\0';

    // 定位 baiqin_config.ini
    if (!GetBaiqinIniPath(g_iniPathA, MAX_PATH)) {
        // ini 不存在: 使用默认端口并回退到默认临时目录
        snprintf(cfg.temp_upload_dir, 260, "%s\\temp_upload", exeDir);
        return;
    }

    // 编码检测: UTF-16 LE 用 W API, ANSI/无BOM 用 A API
    g_iniUtf16 = DetectIniEncoding(g_iniPathA);
    if (g_iniUtf16) {
        MultiByteToWideChar(CP_ACP, 0, g_iniPathA, -1, g_iniPathW, MAX_PATH);
    }

    if (g_iniUtf16) {
        cfg.port             = GetPrivateProfileIntW(L"baiqin", L"FileSharePort", DEFAULT_PORT, g_iniPathW);
        cfg.main_port        = GetPrivateProfileIntW(L"baiqin", L"Port", DEFAULT_MAIN_PORT, g_iniPathW);
        cfg.upload_limit_kb  = GetPrivateProfileIntW(L"server", L"upload_limit_kb", 0, g_iniPathW);
        cfg.chunk_size_mb    = GetPrivateProfileIntW(L"upload", L"chunk_size_mb", 5, g_iniPathW);
        cfg.search_max_depth   = GetPrivateProfileIntW(L"search", L"max_depth", 10, g_iniPathW);
        cfg.max_upload_files   = GetPrivateProfileIntW(L"upload", L"max_upload_files", 20, g_iniPathW);        {   // [web] file_sort 字符串 -> 0/1/2 (未知回退名称)
            wchar_t bufSort[16] = { 0 };
            GetPrivateProfileStringW(L"web", L"file_sort", L"name", bufSort, 16, g_iniPathW);
            if (_wcsicmp(bufSort, L"time") == 0)      cfg.file_sort = 1;
            else if (_wcsicmp(bufSort, L"size") == 0) cfg.file_sort = 2;
            else                                      cfg.file_sort = 0;
        }
        cfg.search_max_results = GetPrivateProfileIntW(L"search", L"max_results", 500, g_iniPathW);
        cfg.crypt_max_concurrent = GetPrivateProfileIntW(L"crypt", L"max_concurrent", 3, g_iniPathW);
        {   // [crypt] fallback_policy: strict=0 严格 / fallback=1 降级 (未知回退严格)
            wchar_t bufPol[16] = { 0 };
            GetPrivateProfileStringW(L"crypt", L"fallback_policy", L"strict", bufPol, 16, g_iniPathW);
            cfg.crypt_policy = (_wcsicmp(bufPol, L"fallback") == 0) ? 1 : 0;
        }
        GetIniStrW2A(L"baiqin", L"IP", L"0.0.0.0", cfg.ip, 64, g_iniPathW);
        GetIniStrW2A(L"upload", L"temp_upload_dir", L"", cfg.temp_upload_dir, 260, g_iniPathW);
    } else {
        cfg.port             = GetPrivateProfileIntA("baiqin", "FileSharePort", DEFAULT_PORT, g_iniPathA);
        cfg.main_port        = GetPrivateProfileIntA("baiqin", "Port", DEFAULT_MAIN_PORT, g_iniPathA);
        cfg.upload_limit_kb  = GetPrivateProfileIntA("server", "upload_limit_kb", 0, g_iniPathA);
        cfg.chunk_size_mb    = GetPrivateProfileIntA("upload", "chunk_size_mb", 5, g_iniPathA);
        cfg.search_max_depth   = GetPrivateProfileIntA("search", "max_depth", 10, g_iniPathA);
        cfg.max_upload_files   = GetPrivateProfileIntA("upload", "max_upload_files", 20, g_iniPathA);        {   // [web] file_sort 字符串 -> 0/1/2 (未知回退名称)
            char bufSort[16] = { 0 };
            GetPrivateProfileStringA("web", "file_sort", "name", bufSort, 16, g_iniPathA);
            if (_stricmp(bufSort, "time") == 0)      cfg.file_sort = 1;
            else if (_stricmp(bufSort, "size") == 0) cfg.file_sort = 2;
            else                                     cfg.file_sort = 0;
        }
        cfg.search_max_results = GetPrivateProfileIntA("search", "max_results", 500, g_iniPathA);
        cfg.crypt_max_concurrent = GetPrivateProfileIntA("crypt", "max_concurrent", 3, g_iniPathA);
        {   // [crypt] fallback_policy: strict=0 严格 / fallback=1 降级 (未知回退严格)
            char bufPol[16] = { 0 };
            GetPrivateProfileStringA("crypt", "fallback_policy", "strict", bufPol, 16, g_iniPathA);
            cfg.crypt_policy = (_stricmp(bufPol, "fallback") == 0) ? 1 : 0;
        }
        GetPrivateProfileStringA("baiqin", "IP", "0.0.0.0", cfg.ip, 64, g_iniPathA);
        GetPrivateProfileStringA("upload", "temp_upload_dir", "", cfg.temp_upload_dir, 260, g_iniPathA);
    }

    // 安全边界
    if (cfg.chunk_size_mb < 1) cfg.chunk_size_mb = 1;
    if (cfg.chunk_size_mb > 500) cfg.chunk_size_mb = 500;
    if (cfg.max_upload_files < 1) cfg.max_upload_files = 1;
    if (cfg.file_sort < 0 || cfg.file_sort > 2) cfg.file_sort = 0;
    if (cfg.max_upload_files > 1000) cfg.max_upload_files = 1000;
    if (cfg.search_max_depth < 1) cfg.search_max_depth = 1;
    if (cfg.search_max_depth > 1000) cfg.search_max_depth = 1000;
    if (cfg.search_max_results < 1) cfg.search_max_results = 1;
    if (cfg.search_max_results > 1000) cfg.search_max_results = 1000;
    if (cfg.crypt_max_concurrent < 1) cfg.crypt_max_concurrent = 1;
    if (cfg.crypt_max_concurrent > 16) cfg.crypt_max_concurrent = 16;
    if (cfg.crypt_policy < 0 || cfg.crypt_policy > 1) cfg.crypt_policy = 0;

    // 临时分片目录: 未配置则默认 exe目录\temp_upload
    if (cfg.temp_upload_dir[0] == '\0') {
        snprintf(cfg.temp_upload_dir, 260, "%s\\temp_upload", exeDir);
    }

    // 缺失配置项自动补写默认值(与主程序共用同一份 ini)
    EnsureConfigKeys();
}

//=====================================================================
// 【模块1b】上次浏览路径持久化 (configB.ini)  ---- 【新增逻辑】
//   作用: 记录用户最后一次浏览/搜索的目录路径, 单条覆盖写入
//   文件: configB.ini (与 exe 同目录), 格式 [last] path=...
//   编码: ini 文件内容为 Windows ANSI(GBK), 内存缓存/JSON 输出为 UTF-8
//   容错: 读写失败静默处理, 不抛异常不阻断主服务, 不弹窗
//   约束: 路径长度限制 260 字符, 缓冲区边界截断
//=====================================================================

//---- 【新增】UTF-8 -> GBK 编码转换 (供 configB.ini 写入使用) ----
static std::string LastPathUtf8ToGbk(const std::string& utf8) {
    if (utf8.empty()) return "";
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), NULL, 0);
    if (wlen <= 0) return utf8;
    std::wstring wstr(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &wstr[0], wlen);
    int glen = WideCharToMultiByte(CP_ACP, 0, wstr.c_str(), (int)wstr.size(), NULL, 0, NULL, NULL);
    if (glen <= 0) return utf8;
    std::string gbk(glen, '\0');
    WideCharToMultiByte(CP_ACP, 0, wstr.c_str(), (int)wstr.size(), &gbk[0], glen, NULL, NULL);
    return gbk;
}

//---- 【新增】GBK -> UTF-8 编码转换 (供 configB.ini 读取使用) ----
static std::string LastPathGbkToUtf8(const std::string& gbk) {
    if (gbk.empty()) return "";
    int wlen = MultiByteToWideChar(CP_ACP, 0, gbk.c_str(), (int)gbk.size(), NULL, 0);
    if (wlen <= 0) return gbk;
    std::wstring wstr(wlen, L'\0');
    MultiByteToWideChar(CP_ACP, 0, gbk.c_str(), (int)gbk.size(), &wstr[0], wlen);
    int ulen = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), NULL, 0, NULL, NULL);
    if (ulen <= 0) return gbk;
    std::string utf8(ulen, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), &utf8[0], ulen, NULL, NULL);
    return utf8;
}

//---- 【新增】JSON 字符串转义 (防止反斜杠/中文/特殊符号破坏 JSON 结构) ----
static std::string LastPathJsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() * 2);
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    return out;
}

//---- 【新增】全局缓存: 上次浏览路径 (UTF-8) + 线程安全临界区 ----
static std::string       g_lastBrowsePath;     // 内存缓存, UTF-8 编码
static CRITICAL_SECTION  g_lastPathCs;         // 多线程读写保护
static bool              g_lastPathCsInited = false;

//---- 【新增】懒初始化临界区 (与 DebugLog 同模式, 兼容多线程首次访问) ----
static void LastPathEnsureCsInit() {
    if (!g_lastPathCsInited) {
        InitializeCriticalSection(&g_lastPathCs);
        g_lastPathCsInited = true;
    }
}

//---- 【新增】获取 configB.ini 完整路径 (与 exe 同目录) ----
static void GetConfigBPath(char* out, int size) {
    char dir[MAX_PATH];
    GetExeDir(dir, MAX_PATH);
    snprintf(out, size, "%s\\configB.ini", dir);
}

//---- 【新增】SaveLastBrowsePath: 覆盖写入上次浏览路径 ----
//   接收 UTF-8 路径 -> 转 GBK -> 覆盖写入 configB.ini [last] 段 path 键
//   同时更新全局缓存 g_lastBrowsePath
//   读写失败静默处理, 不抛异常不阻断主流程
static void SaveLastBrowsePath(const char* pathUtf8) {
    LastPathEnsureCsInit();

    // 1. 更新全局缓存 (UTF-8), 260 字符边界截断
    EnterCriticalSection(&g_lastPathCs);
    if (pathUtf8 && pathUtf8[0]) {
        g_lastBrowsePath.assign(pathUtf8);
        if (g_lastBrowsePath.size() > 260) g_lastBrowsePath.resize(260);
    } else {
        g_lastBrowsePath.clear();
    }
    LeaveCriticalSection(&g_lastPathCs);

    // 2. UTF-8 -> GBK, 260 字节边界截断
    std::string gbkPath = LastPathUtf8ToGbk(pathUtf8 ? pathUtf8 : "");
    if (gbkPath.size() > 260) gbkPath.resize(260);

    // 3. 覆盖写入 configB.ini (WritePrivateProfileStringA 单条覆盖, 不堆积历史)
    char iniPath[MAX_PATH];
    GetConfigBPath(iniPath, MAX_PATH);
    WritePrivateProfileStringA("last", "path", gbkPath.c_str(), iniPath);
    // 写入失败返回 0, 静默忽略
}

//---- 【新增】LoadLastBrowsePath: 启动时读取上次浏览路径 ----
//   读取 configB.ini [last] 段 path 键 (GBK) -> 转 UTF-8
//   无文件或无记录返回空字符串, 同时写入全局缓存
//   读取失败静默处理, 不抛异常
static std::string LoadLastBrowsePath() {
    LastPathEnsureCsInit();

    char iniPath[MAX_PATH];
    GetConfigBPath(iniPath, MAX_PATH);

    // 无文件返回空串
    if (GetFileAttributesA(iniPath) == INVALID_FILE_ATTRIBUTES) {
        return "";
    }

    // 读取 [last] path (GBK), 260 字节缓冲区边界
    char gbkBuf[260] = {0};
    GetPrivateProfileStringA("last", "path", "", gbkBuf, 260, iniPath);

    // GBK -> UTF-8
    std::string utf8Path = LastPathGbkToUtf8(gbkBuf);
    if (utf8Path.size() > 260) utf8Path.resize(260);

    // 写入全局缓存
    EnterCriticalSection(&g_lastPathCs);
    g_lastBrowsePath = utf8Path;
    LeaveCriticalSection(&g_lastPathCs);

    return utf8Path;
}

//=====================================================================
// 【模块2】DLL 加载与函数指针
//=====================================================================
typedef int (*PFN_GenerateIndexPage)(char* buffer, int bufferSize);
typedef void (*PFN_SetMainPort)(int port);   // 可选: 注入主远控端口
typedef int (*PFN_ApiList)(const char* path, const char* query, int sortMode, char* outJson, int outJsonSize);
typedef int (*PFN_ApiDownload)(SOCKET client, const char* path, const char* rangeHeader, int inlineMode);
typedef int (*PFN_ApiDelete)(const char* path, char* outJson, int outJsonSize);
typedef int (*PFN_ApiClearFolder)(const char* path, char* outJson, int outJsonSize);
typedef int (*PFN_ApiOpen)(const char* path, char* outJson, int outJsonSize);
// ---- 新增: 异步删除任务导出函数指针 ----
typedef int (*PFN_ApiDeleteAsync)(const char* path, int kind, char* outJson, int outJsonSize);
typedef int (*PFN_ApiDeleteProgress)(const char* taskId, char* outJson, int outJsonSize);
typedef int (*PFN_ApiDeleteList)(char* outJson, int outJsonSize);
typedef int (*PFN_ApiDeleteCancel)(const char* taskId, char* outJson, int outJsonSize);
// ---- 新增: 删除保护名单自检接口(可选, 旧 DLL 缺失时对应路由返回 ok:false) ----
typedef int          (*PFN_ApiProtectedCount)(void);
typedef unsigned int (*PFN_ApiProtectedHash)(void);
typedef int          (*PFN_ApiProtectedList)(char* outJson, int outJsonSize);
typedef int          (*PFN_ApiIsProtectedName)(const char* utf8Name);
// ---- 新增: 文件对称加解密导出函数指针 ----
typedef int (*PFN_ApiCryptFile)(const char* path, char* outJson, int outJsonSize);
typedef int (*PFN_ApiCryptStatus)(const char* path, char* outJson, int outJsonSize);
typedef int (*PFN_ApiCryptAsync)(const char* path, int kind, char* outJson, int outJsonSize);
typedef int (*PFN_ApiCryptList)(char* outJson, int outJsonSize);
typedef int (*PFN_ApiCryptBatchAsync)(const char* pathsJson, int kind, char* outJson, int outJsonSize);
typedef int (*PFN_ApiCryptIsBusy)(void);
// ---- 新增: 分片上传三个导出函数指针 ----
typedef void (*PFN_ApiSetUploadLimit)(int maxFiles);
typedef void (*PFN_ApiSetCryptConcurrency)(int n);
typedef void (*PFN_ApiSetCryptPolicy)(int policy);
typedef int (*PFN_ApiUploadInit)(const char* dirPath, const char* fileName,
                                 long long fileSize, int chunkSize,
                                 const char* tempDir,
                                 char* outJson, int outJsonSize);
typedef int (*PFN_ApiUploadChunk)(const char* tempDir, const char* uploadId,
                                  int chunkIndex,
                                  const char* chunkData, int chunkDataSize,
                                  int uploadLimitKb,
                                  char* outJson, int outJsonSize);
typedef int (*PFN_ApiUploadMerge)(const char* dirPath, const char* fileName,
                                  const char* tempDir, const char* uploadId,
                                  int totalChunks, long long expectedSize,
                                  char* outJson, int outJsonSize);

// ---- 新增: 上传队列 DLL (BaiqinUploadqueue) 函数指针 ----
typedef int  (*PFN_UploadQueueGenPage)(char* buffer, int bufferSize);
typedef int  (*PFN_UploadQueueGenData)(char* buffer, int bufferSize);
typedef void (*PFN_UploadQueueSetLimit)(int maxItems);
typedef int  (*PFN_ApiUploadCancel)(const char* tempDir, const char* uploadId,
                                    char* outJson, int outJsonSize);
static HMODULE             g_hRender   = NULL;
static HMODULE             g_hFileApi  = NULL;
static PFN_GenerateIndexPage g_fnIndex = NULL;
static PFN_SetMainPort        g_fnSetMainPort = NULL;
static PFN_ApiList          g_fnList    = NULL;
static PFN_ApiDownload      g_fnDownload = NULL;
static PFN_ApiDelete        g_fnDelete   = NULL;
static PFN_ApiClearFolder   g_fnClear    = NULL;
static PFN_ApiOpen          g_fnOpen     = NULL;
static PFN_ApiDeleteAsync    g_fnDeleteAsync    = NULL;
static PFN_ApiDeleteProgress g_fnDeleteProgress = NULL;
static PFN_ApiDeleteList     g_fnDeleteList     = NULL;
static PFN_ApiDeleteCancel   g_fnDeleteCancel   = NULL;
// ---- 新增: 删除保护名单自检函数指针对象 ----
static PFN_ApiProtectedCount    g_fnProtCount = NULL;
static PFN_ApiProtectedHash     g_fnProtHash  = NULL;
static PFN_ApiProtectedList     g_fnProtList  = NULL;
static PFN_ApiIsProtectedName   g_fnProtCheck = NULL;
// ---- 新增: 文件对称加解密函数指针对象 ----
static PFN_ApiCryptFile    g_fnEncryptFile = NULL;
static PFN_ApiCryptFile    g_fnDecryptFile = NULL;
static PFN_ApiCryptStatus  g_fnCryptStatus = NULL;
static PFN_ApiCryptAsync   g_fnCryptAsync  = NULL;
static PFN_ApiCryptList    g_fnCryptList   = NULL;
static PFN_ApiCryptBatchAsync g_fnCryptBatch = NULL;
static PFN_ApiCryptIsBusy  g_fnCryptBusy   = NULL;
// ---- 新增: 分片上传函数指针对象 ----
static PFN_ApiSetUploadLimit g_fnSetUploadLimit = NULL;
static PFN_ApiSetCryptConcurrency g_fnSetCryptConcurrency = NULL;
static PFN_ApiSetCryptPolicy      g_fnSetCryptPolicy = NULL;
static PFN_ApiUploadInit   g_fnUploadInit  = NULL;
static PFN_ApiUploadChunk  g_fnUploadChunk = NULL;
static PFN_ApiUploadMerge  g_fnUploadMerge = NULL;
static HMODULE             g_hUploadQueue = NULL;
static PFN_UploadQueueGenPage  g_fnUqPage     = NULL;
static PFN_UploadQueueGenData  g_fnUqData     = NULL;
static PFN_UploadQueueSetLimit g_fnUqSetLimit = NULL;
static PFN_ApiUploadCancel     g_fnUploadCancel = NULL;

// ---- 宿主在线 / 收尾等待标志(供路由闸判定; 标志位用 volatile 即可) ----
static volatile bool g_hostOnline  = true;   // 宿主 WebService 是否在线; 查询失败按在线
static volatile bool g_stopPending = false;  // 已收到退出事件, 等待加解密排空中

static bool LoadDlls() {
    char dir[MAX_PATH];
    GetExeDir(dir, MAX_PATH);
    char path[MAX_PATH];

    snprintf(path, MAX_PATH, "%s\\WebRender.dll", dir);
    g_hRender = LoadLibraryA(path);
    if (!g_hRender) return false;

    snprintf(path, MAX_PATH, "%s\\FileApi.dll", dir);
    g_hFileApi = LoadLibraryA(path);
    if (!g_hFileApi) { FreeLibrary(g_hRender); g_hRender = NULL; return false; }

    g_fnIndex    = (PFN_GenerateIndexPage)GetProcAddress(g_hRender,  "GenerateIndexPage");
    g_fnSetMainPort = (PFN_SetMainPort)GetProcAddress(g_hRender, "SetMainPort");  // 可选接口
    g_fnList     = (PFN_ApiList)         GetProcAddress(g_hFileApi, "ApiList");
    g_fnDownload = (PFN_ApiDownload)     GetProcAddress(g_hFileApi, "ApiDownload");
    // ---- 新增: 获取分片上传三个导出函数 ----
    g_fnUploadInit  = (PFN_ApiUploadInit) GetProcAddress(g_hFileApi, "ApiUploadInit");
    g_fnSetUploadLimit = (PFN_ApiSetUploadLimit)GetProcAddress(g_hFileApi, "ApiSetUploadLimit");
    g_fnSetCryptConcurrency = (PFN_ApiSetCryptConcurrency)GetProcAddress(g_hFileApi, "ApiSetCryptConcurrency");
    g_fnSetCryptPolicy = (PFN_ApiSetCryptPolicy)GetProcAddress(g_hFileApi, "ApiSetCryptPolicy");
    g_fnUploadChunk = (PFN_ApiUploadChunk)GetProcAddress(g_hFileApi, "ApiUploadChunk");
    g_fnUploadMerge = (PFN_ApiUploadMerge)GetProcAddress(g_hFileApi, "ApiUploadMerge");


    // ---- 加载上传队列 DLL (可选, 缺失时 /Uploadqueue 路由返回 404) ----
    snprintf(path, MAX_PATH, "%s\\BaiqinUploadqueue.dll", dir);
    g_hUploadQueue = LoadLibraryA(path);
    if (g_hUploadQueue) {
        g_fnUqPage     = (PFN_UploadQueueGenPage) GetProcAddress(g_hUploadQueue, "UploadQueueGenPage");
        g_fnUqData     = (PFN_UploadQueueGenData) GetProcAddress(g_hUploadQueue, "UploadQueueGenData");
        g_fnUqSetLimit = (PFN_UploadQueueSetLimit)GetProcAddress(g_hUploadQueue, "UploadQueueSetLimit");
    }
    g_fnUploadCancel = (PFN_ApiUploadCancel)GetProcAddress(g_hFileApi, "ApiUploadCancel");
    g_fnDelete       = (PFN_ApiDelete)GetProcAddress(g_hFileApi, "ApiDelete");
    g_fnClear        = (PFN_ApiClearFolder)GetProcAddress(g_hFileApi, "ApiClearFolder");
    g_fnOpen         = (PFN_ApiOpen)GetProcAddress(g_hFileApi, "ApiOpen");
    // ---- 新增: 异步删除任务接口(可选, 旧 DLL 缺失时对应路由返回 500/404) ----
    g_fnDeleteAsync    = (PFN_ApiDeleteAsync)GetProcAddress(g_hFileApi, "ApiDeleteAsync");
    g_fnDeleteProgress = (PFN_ApiDeleteProgress)GetProcAddress(g_hFileApi, "ApiDeleteProgress");
    g_fnDeleteList     = (PFN_ApiDeleteList)GetProcAddress(g_hFileApi, "ApiDeleteList");
    g_fnDeleteCancel   = (PFN_ApiDeleteCancel)GetProcAddress(g_hFileApi, "ApiDeleteCancel");
    // ---- 新增: 删除保护名单自检接口(可选绑定) ----
    g_fnProtCount = (PFN_ApiProtectedCount)   GetProcAddress(g_hFileApi, "ApiProtectedCount");
    g_fnProtHash  = (PFN_ApiProtectedHash)    GetProcAddress(g_hFileApi, "ApiProtectedHash");
    g_fnProtList  = (PFN_ApiProtectedList)    GetProcAddress(g_hFileApi, "ApiProtectedList");
    g_fnProtCheck = (PFN_ApiIsProtectedName)  GetProcAddress(g_hFileApi, "ApiIsProtectedName");
    // ---- 新增: 文件对称加解密接口(可选绑定, 旧 DLL 缺失时对应路由返回 500) ----
    g_fnEncryptFile = (PFN_ApiCryptFile)   GetProcAddress(g_hFileApi, "ApiEncryptFile");
    g_fnDecryptFile = (PFN_ApiCryptFile)   GetProcAddress(g_hFileApi, "ApiDecryptFile");
    g_fnCryptStatus = (PFN_ApiCryptStatus) GetProcAddress(g_hFileApi, "ApiCryptStatus");
    g_fnCryptAsync = (PFN_ApiCryptAsync) GetProcAddress(g_hFileApi, "ApiCryptAsync");
    g_fnCryptList   = (PFN_ApiCryptList)   GetProcAddress(g_hFileApi, "ApiCryptList");
    g_fnCryptBatch  = (PFN_ApiCryptBatchAsync) GetProcAddress(g_hFileApi, "ApiCryptBatchAsync");
    g_fnCryptBusy   = (PFN_ApiCryptIsBusy) GetProcAddress(g_hFileApi, "ApiCryptIsBusy");
    // 必选接口校验: ApiUpload 已被分片上传接口替代, 不再作为必选
    // 分片上传三接口为新增核心功能, 缺失则视为加载失败
    if (!g_fnIndex || !g_fnList || !g_fnDownload ||
        !g_fnUploadInit || !g_fnUploadChunk || !g_fnUploadMerge) {
        FreeLibrary(g_hRender);  g_hRender  = NULL;
        FreeLibrary(g_hFileApi); g_hFileApi = NULL;
        g_fnUploadInit = NULL;
        g_fnUploadChunk = NULL;
        g_fnUploadMerge = NULL;
        return false;
    }
    return true;
}

static void UnloadDlls() {
    if (g_hRender)  { FreeLibrary(g_hRender);  g_hRender  = NULL; }
    g_fnSetMainPort = NULL;
    g_fnDelete = NULL;
    g_fnClear  = NULL;
    g_fnDeleteAsync    = NULL;
    g_fnDeleteProgress = NULL;
    g_fnDeleteList     = NULL;
    g_fnDeleteCancel   = NULL;
    if (g_hFileApi) { FreeLibrary(g_hFileApi); g_hFileApi = NULL; }
    g_fnUploadInit  = NULL;
    g_fnUploadChunk = NULL;
    g_fnUploadMerge = NULL;
    g_fnSetUploadLimit = NULL;
    g_fnSetCryptConcurrency = NULL;
    g_fnSetCryptPolicy = NULL;
    g_fnCryptBusy = NULL;
    if (g_hUploadQueue) { FreeLibrary(g_hUploadQueue); g_hUploadQueue = NULL; }
    g_fnUqPage = NULL;
    g_fnUqData = NULL;
    g_fnUqSetLimit = NULL;
    g_fnUploadCancel = NULL;
}

//=====================================================================
// 【模块3】HTTP 工具函数
//=====================================================================

//FIX: 调试日志开关, 设为 0 彻底关闭, 编译期所有 DebugLog() 调用变为空操作, 不产生任何日志文件
#define DEBUG_LOG_ENABLE 0
//=====================================================================

// ============================================================================
// 统一运行日志: 写入 LANRemoteexecution.log (本exe所在目录)
//  - 线程安全, 自动时间戳, 超100行自动截断, 原子写入
// ============================================================================
static void BqLog_Write(const char* utf8Line) {
    static CRITICAL_SECTION s_cs;
    static bool s_init = false;
    if (!s_init) { InitializeCriticalSection(&s_cs); s_init = true; }
    EnterCriticalSection(&s_cs);
    wchar_t exePath[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    std::wstring dir(exePath);
    size_t slash = dir.find_last_of(L"\\/");
    std::wstring logPath = (slash != std::wstring::npos ? dir.substr(0, slash + 1) : L"")
                         + L"LANRemoteexecution.log";
    SYSTEMTIME st; GetLocalTime(&st);
    char ts[64];
    snprintf(ts, sizeof(ts), "[%02d-%02d %02d:%02d:%02d] ",
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::string old;
    HANDLE hRd = CreateFileW(logPath.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, NULL);
    if (hRd != INVALID_HANDLE_VALUE) {
        DWORD sz = GetFileSize(hRd, NULL);
        if (sz > 0) {
            old.resize(sz);
            DWORD rd = 0;
            if (!ReadFile(hRd, &old[0], sz, &rd, NULL)) rd = 0;
            old.resize(rd);
        }
        CloseHandle(hRd);
    }
    if (old.size() >= 3 && (unsigned char)old[0]==0xEF &&
        (unsigned char)old[1]==0xBB && (unsigned char)old[2]==0xBF)
        old.erase(0, 3);
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= old.size()) {
        size_t nl = old.find('\n', pos);
        if (nl == std::string::npos) {
            std::string t = old.substr(pos);
            if (!t.empty()) lines.push_back(t);
            break;
        }
        std::string t = old.substr(pos, nl - pos);
        if (!t.empty() && t.back() == '\r') t.pop_back();
        if (!t.empty()) lines.push_back(t);
        pos = nl + 1;
    }
    std::string newline = ts;
    if (utf8Line) newline += utf8Line;
    lines.push_back(newline);
    const size_t BQLOG_MAX = 100;
    if (lines.size() > BQLOG_MAX)
        lines.erase(lines.begin(), lines.begin() + (lines.size() - BQLOG_MAX));
    std::wstring tmpPath = logPath + L".tmp";
    HANDLE hWr = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, NULL,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hWr != INVALID_HANDLE_VALUE) {
        unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD wr = 0;
        (void)WriteFile(hWr, bom, 3, &wr, NULL);
        for (size_t i = 0; i < lines.size(); ++i) {
            (void)WriteFile(hWr, lines[i].data(), (DWORD)lines[i].size(), &wr, NULL);
            (void)WriteFile(hWr, "\r\n", 2, &wr, NULL);
        }
        CloseHandle(hWr);
        (void)MoveFileExW(tmpPath.c_str(), logPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    LeaveCriticalSection(&s_cs);
}

// 【新增】事件日志: 追加 UTF-8 编码日志到 svc_events.log, 供 GUI 管理器读取显示
//   注意: 所有中文格式串必须用 u8"..." 前缀, 否则 MSVC 窄字面量按 GBK 编码导致 GUI 乱码
//   每次打开追加写并立即关闭, 保证 GUI 随时能读取到最新内容
//=====================================================================
static void AppendEventLog(const char* utf8Line) {
    // 统一日志: 委托给 BqLog_Write (LANRemoteexecution.log, 自动截断100行)
    BqLog_Write(utf8Line);
}
// 获取客户端 IPv4 地址字符串
static void GetClientIp(SOCKET client, char* out, int size) {
    sockaddr_in sa = {};
    int len = sizeof(sa);
    if (getpeername(client, (sockaddr*)&sa, &len) == 0) {
        inet_ntop(AF_INET, &sa.sin_addr, out, size);
    } else {
        snprintf(out, size, "unknown");
    }
}


static void DebugLog(const char* fmt, ...) {
#if DEBUG_LOG_ENABLE
    static CRITICAL_SECTION logCs;               //FIX: 线程安全日志写入
    static bool logInited = false;
    if (!logInited) {
        InitializeCriticalSection(&logCs);
        logInited = true;
    }

    EnterCriticalSection(&logCs);
    char dir[MAX_PATH];
    GetExeDir(dir, MAX_PATH);
    char logPath[MAX_PATH];
    snprintf(logPath, MAX_PATH, "%s\\debug.log", dir);
    FILE* fp = fopen(logPath, "a");
    if (fp) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(fp, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ",
                st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(fp, fmt, ap);
        va_end(ap);
        fprintf(fp, "\n");
        fclose(fp);
    }
    LeaveCriticalSection(&logCs);
#else
    (void)fmt;
#endif
}

// URL 解码(支持 %XX 和 +)
static std::string UrlDecode(const std::string& str) {
    std::string out;
    out.reserve(str.size());
    for (size_t i = 0; i < str.size(); ) {
        char c = str[i];
        if (c == '%' && i + 2 < str.size()) {
            int hi = 0, lo = 0;
            char h = str[i + 1], l = str[i + 2];
            if      (h >= '0' && h <= '9') hi = h - '0';
            else if (h >= 'a' && h <= 'f') hi = h - 'a' + 10;
            else if (h >= 'A' && h <= 'F') hi = h - 'A' + 10;
            else { out += c; i++; continue; }
            if      (l >= '0' && l <= '9') lo = l - '0';
            else if (l >= 'a' && l <= 'f') lo = l - 'a' + 10;
            else if (l >= 'A' && l <= 'F') lo = l - 'A' + 10;
            else { out += c; i++; continue; }
            out += (char)((hi << 4) | lo);
            i += 3;
        } else if (c == '+') {
            out += ' '; i++;
        } else {
            out += c; i++;
        }
    }
    return out;
}

// HTTP 请求结构
struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;
    std::map<std::string, std::string> headers;
    std::string body;
};

// 不区分大小写查找 header
static std::string GetHeaderCI(const HttpRequest& req, const char* name) {
    for (auto& kv : req.headers) {
        if (_stricmp(kv.first.c_str(), name) == 0) return kv.second;
    }
    return "";
}

// 从 query 中取参数
static std::string GetQueryParam(const std::string& query, const char* key) {
    std::string search = key;
    search += "=";
    size_t pos = query.find(search);
    if (pos == std::string::npos) {
        search = "&" + search;
        pos = query.find(search);
        if (pos == std::string::npos) return "";
        pos += 1;
    }
    pos += search.size();
    size_t end = query.find('&', pos);
    if (end == std::string::npos) end = query.size();
    return query.substr(pos, end - pos);
}

//=====================================================================
// 【工具: 简易 JSON 值提取】
//   从 JSON 字符串中提取指定 key 的字符串值, 支持转义字符
//   返回值已做 JSON 转义还原
//=====================================================================
static std::string GetJsonStrValue(const std::string& json, const char* key) {
    std::string search = "\"";
    search += key;
    search += "\"";
    size_t pos = json.find(search);
    if (pos == std::string::npos) return "";
    pos += search.size();
    // 跳过空白和冒号
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
           json[pos] == '\r' || json[pos] == '\n')) pos++;
    if (pos >= json.size() || json[pos] != ':') return "";
    pos++;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
           json[pos] == '\r' || json[pos] == '\n')) pos++;
    if (pos >= json.size()) return "";
    if (json[pos] != '"') {
        // 数字/裸字面量(如 {"kind":1}): 读到 , } 或空白为止
        std::string value;
        while (pos < json.size() && json[pos] != ',' && json[pos] != '}' &&
               json[pos] != ' ' && json[pos] != '\t' && json[pos] != '\r' && json[pos] != '\n') {
            value += json[pos++];
        }
        return value;
    }
    pos++;
    std::string value;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            pos++;
            switch (json[pos]) {
                case '"':  value += '"'; break;
                case '\\': value += '\\'; break;
                case '/':  value += '/'; break;
                case 'b':  value += '\b'; break;
                case 'f':  value += '\f'; break;
                case 'n':  value += '\n'; break;
                case 'r':  value += '\r'; break;
                case 't':  value += '\t'; break;
                case 'u': {
                    // \uXXXX 简化处理: 仅支持 ASCII 范围
                    if (pos + 4 < json.size()) {
                        char hex[5] = {0};
                        memcpy(hex, &json[pos + 1], 4);
                        unsigned int code = strtoul(hex, NULL, 16);
                        if (code < 0x80) value += (char)code;
                        pos += 4;
                    }
                    break;
                }
                default: value += json[pos]; break;
            }
        } else {
            value += json[pos];
        }
        pos++;
    }
    return value;
}

// 提取 JSON 中的数值(long long)
static long long GetJsonInt64Value(const std::string& json, const char* key) {
    std::string search = "\"";
    search += key;
    search += "\"";
    size_t pos = json.find(search);
    if (pos == std::string::npos) return 0;
    pos += search.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
           json[pos] == '\r' || json[pos] == '\n')) pos++;
    if (pos >= json.size() || json[pos] != ':') return 0;
    pos++;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
           json[pos] == '\r' || json[pos] == '\n')) pos++;
    if (pos >= json.size()) return 0;
    const char* p = json.c_str() + pos;
    return _atoi64(p);
}

// 提取 JSON 中的数值(int)
static int GetJsonIntValue(const std::string& json, const char* key) {
    return (int)GetJsonInt64Value(json, key);
}

// 提取 JSON 中某个数组字段的原文(含方括号), 交给 FileApi 解析路径清单
static std::string GetJsonArrayRawValue(const std::string& json, const char* key) {
    std::string search = "\"";
    search += key;
    search += "\"";
    size_t pos = json.find(search);
    if (pos == std::string::npos) return "";
    pos += search.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
           json[pos] == '\r' || json[pos] == '\n')) pos++;
    if (pos >= json.size() || json[pos] != ':') return "";
    pos++;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
           json[pos] == '\r' || json[pos] == '\n')) pos++;
    if (pos >= json.size() || json[pos] != '[') return "";
    size_t start = pos;
    int depth = 0;
    while (pos < json.size()) {
        if (json[pos] == '[') ++depth;
        else if (json[pos] == ']') { --depth; if (depth == 0) { ++pos; break; } }
        ++pos;
    }
    return json.substr(start, pos - start);
}

//FIX: 前向声明 SendAll, 因为 ReadHttpRequest 中处理 Expect:100-continue 需要调用它
static bool SendAll(SOCKET client, const char* data, int len);

// 完整读取一个 HTTP 请求(headers + body)
static bool ReadHttpRequest(SOCKET client, HttpRequest& req) {
    // 收发超时 30 秒, 防止线程永久阻塞
    DWORD timeout = 30000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));

    std::vector<char> buf;
    std::vector<char> chunk(16384);
    int headerEnd = -1;

    // 先读到 \r\n\r\n
    while (headerEnd == -1) {
        int n = recv(client, chunk.data(), (int)chunk.size(), 0);
        if (n <= 0) return false;
        buf.insert(buf.end(), chunk.data(), chunk.data() + n);
        for (size_t i = 0; i + 3 < buf.size(); i++) {
            if (buf[i] == '\r' && buf[i + 1] == '\n' &&
                buf[i + 2] == '\r' && buf[i + 3] == '\n') {
                headerEnd = (int)(i + 4);
                break;
            }
        }
        if (buf.size() > (size_t)1024 * 1024) return false; // header 限制 1MB
    }

    // 解析请求行 + headers
    std::string headerStr(buf.data(), headerEnd);
    size_t pos = 0;
    size_t lineEnd = headerStr.find("\r\n");
    if (lineEnd == std::string::npos) return false;
    std::string requestLine = headerStr.substr(0, lineEnd);
    pos = lineEnd + 2;

    // 请求行: METHOD PATH HTTP/1.x
    {
        size_t sp1 = requestLine.find(' ');
        size_t sp2 = requestLine.rfind(' ');
        if (sp1 == std::string::npos || sp2 == std::string::npos || sp1 == sp2)
            return false;
        req.method = requestLine.substr(0, sp1);
        std::string fullPath = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
        size_t qpos = fullPath.find('?');
        if (qpos != std::string::npos) {
            req.path  = fullPath.substr(0, qpos);
            req.query = fullPath.substr(qpos + 1);
        } else {
            req.path = fullPath;
        }
    }

    // 逐行解析 header
    while (pos < headerStr.size()) {
        lineEnd = headerStr.find("\r\n", pos);
        if (lineEnd == std::string::npos) break;
        std::string line = headerStr.substr(pos, lineEnd - pos);
        pos = lineEnd + 2;
        if (line.empty()) break;
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string key = line.substr(0, colon);
            std::string val = line.substr(colon + 1);
            size_t s = val.find_first_not_of(" \t");
            if (s != std::string::npos) val = val.substr(s);
            //FIX: 去除 header 值末尾的 \r, 防止某些客户端发送 \r\n 导致值污染
            while (!val.empty() && (val.back() == '\r' || val.back() == '\n'))
                val.pop_back();
            req.headers[key] = val;
        }
    }

    //FIX: 处理 Expect: 100-continue, 必须在读取 body 前发送 100 Continue 响应
    //FIX: 否则支持此机制的客户端(如 curl 大 body 默认行为)会等待确认导致 body 读取超时
    std::string expectVal = GetHeaderCI(req, "Expect");
    if (_stricmp(expectVal.c_str(), "100-continue") == 0) {
        const char* continueResp = "HTTP/1.1 100 Continue\r\n\r\n";
        SendAll(client, continueResp, (int)strlen(continueResp));
    }

    // 读取 body(按 Content-Length)
    int contentLength = 0;
    std::string cl = GetHeaderCI(req, "Content-Length");
    if (!cl.empty()) contentLength = atoi(cl.c_str());

    int bodyHave = (int)buf.size() - headerEnd;
    if (bodyHave > 0) req.body.assign(buf.data() + headerEnd, bodyHave);

    // body 上限 2GB-1(int 最大值附近), 满足分片上传单分片最大 500MB 需求
    const int MAX_BODY = 2000 * 1024 * 1024;
    if (contentLength > MAX_BODY) return false;

    while (bodyHave < contentLength) {
        int n = recv(client, chunk.data(), (int)chunk.size(), 0);
        if (n <= 0) return false;
        req.body.append(chunk.data(), n);
        bodyHave += n;
        if (bodyHave > MAX_BODY) return false;
    }

    return true;
}

// 确保全部发送
static bool SendAll(SOCKET client, const char* data, int len) {
    int sent = 0;
    while (sent < len) {
        int n = send(client, data + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

// 发送通用 HTTP 响应
static void SendHttpResponse(SOCKET client, int status, const char* statusText,
                             const char* contentType, const char* body, int bodyLen) {
    char header[2048];
    int hlen = snprintf(header, sizeof(header),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"           //FIX: 补充允许的 HTTP 方法, 解决浏览器预检不通过
        "Access-Control-Allow-Headers: Content-Type, Content-Length, Range, X-Requested-With, Accept, Origin\r\n"  //FIX: 补充允许的请求头, 解决预检缺少 Allow-Headers 导致 404
        "Access-Control-Max-Age: 86400\r\n"                             //FIX: 预检缓存 24 小时, 减少重复 OPTIONS 请求
        "\r\n",
        status, statusText, contentType, bodyLen);
    SendAll(client, header, hlen);
    if (body && bodyLen > 0) SendAll(client, body, bodyLen);
}

//FIX: 新增 OPTIONS 预检请求响应函数
//FIX: 浏览器跨域 POST 会先发 OPTIONS 预检请求, 原代码未处理导致落入 404 分支
//FIX: 预检请求需要返回 204 No Content 和完整 CORS 头, 浏览器收到后才会发送实际 POST
static void SendOptions(SOCKET client) {
    const char* resp =
        "HTTP/1.1 204 No Content\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type, Content-Length, Range, X-Requested-With, Accept, Origin\r\n"
        "Access-Control-Max-Age: 86400\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n";
    SendAll(client, resp, (int)strlen(resp));
}

static void SendJson(SOCKET client, const char* json, int len) {
    SendHttpResponse(client, 200, "OK", "application/json; charset=utf-8", json, len);
}

static void Send404(SOCKET client) {
    const char* body = "{\"error\":\"Not Found\"}";
    SendHttpResponse(client, 404, "Not Found", "application/json", body, (int)strlen(body));
}

static void Send400(SOCKET client, const char* msg) {
    char buf[1024];
    int len = snprintf(buf, sizeof(buf), "{\"error\":\"%s\"}", msg);
    SendHttpResponse(client, 400, "Bad Request", "application/json; charset=utf-8", buf, len);
}

static void Send500(SOCKET client) {
    const char* body = "{\"error\":\"Internal Server Error\"}";
    SendHttpResponse(client, 500, "Internal Server Error", "application/json", body, (int)strlen(body));
}

//=====================================================================
// 【模块4】客户端请求处理线程
//=====================================================================
static ServerConfig g_config;

static DWORD WINAPI ClientThread(LPVOID param) {
    SOCKET client = (SOCKET)(INT_PTR)param;

    //【新增】记录设备连接事件日志
    {
        char ip[64];
        GetClientIp(client, ip, sizeof(ip));
        char line[160];
        snprintf(line, sizeof(line), u8"设备连接: %s", ip);
        AppendEventLog(line);
    }

    HttpRequest req;
    if (!ReadHttpRequest(client, req)) {
        DebugLog("[DISCONNECT] ReadHttpRequest failed, closing socket");  //FIX: 记录读取失败便于排查
        closesocket(client);
        return 1;
    }

    //FIX: 记录请求 Method+Path, 便于定位路由问题
    DebugLog("[%s] %s?%s (body=%d bytes)",
             req.method.c_str(), req.path.c_str(), req.query.c_str(),
             (int)req.body.size());

    //FIX: 新增 OPTIONS 预检请求路由, 必须在所有其他路由之前判断
    //FIX: 浏览器跨域 POST 会先发 OPTIONS, 原代码未处理导致落入 else 分支返回 404
    if (req.method == "OPTIONS") {
        SendOptions(client);
    }
    // 写指令闸: 宿主离线或等待收尾期间, 拒绝所有 POST 写操作; GET 只读照常开放
    else if (req.method == "POST" && (g_stopPending || !g_hostOnline)) {
        const char* body = "{\"ok\":false,\"err\":\"Host service not running, write operation rejected\"}";
        SendHttpResponse(client, 503, "Service Unavailable", "application/json; charset=utf-8", body, (int)strlen(body));
    }
    // ---- 路由: GET /api/status -> 宿主在线/收尾等待/加解密忙 状态(供前端置灰按钮) ----
    else if (req.method == "GET" && req.path == "/api/status") {
        int busy = g_fnCryptBusy ? g_fnCryptBusy() : 0;
        char buf[256];
        int len = snprintf(buf, sizeof(buf),
            "{\"ok\":true,\"online\":%s,\"stopping\":%s,\"busy\":%d}",
            g_hostOnline ? "true" : "false", g_stopPending ? "true" : "false", busy);
        SendJson(client, buf, len);
    }
    // ---- 路由: GET / 或 /index.html -> 渲染主页 ----
    else if (req.method == "GET" && (req.path == "/" || req.path == "/index.html")) {
        std::vector<char> pageBuf(262144); // 256KB 线程局部缓冲区
        int len = g_fnIndex(pageBuf.data(), (int)pageBuf.size());
        if (len > 0) {
            SendHttpResponse(client, 200, "OK", "text/html; charset=utf-8",
                             pageBuf.data(), len);
        } else {
            Send500(client);
        }
    }
    // ---- 路由: GET /Uploadqueue -> 上传队列页面(复用本端口, 不开放新端口) ----
    else if (req.method == "GET" && req.path == "/Uploadqueue") {
        if (!g_fnUqPage) { Send404(client); }
        else {
            std::vector<char> qbuf(524288); // 512KB
            int qlen = g_fnUqPage(qbuf.data(), (int)qbuf.size());
            if (qlen > 0) {
                SendHttpResponse(client, 200, "OK", "text/html; charset=utf-8",
                                 qbuf.data(), qlen);
            } else { Send500(client); }
        }
    }
    // ---- 路由: GET /Uploadqueue/data -> 上传队列 JSON 数据(页面轮询) ----
    else if (req.method == "GET" && req.path == "/Uploadqueue/data") {
        if (!g_fnUqData) { Send404(client); }
        else {
            std::vector<char> qbuf(1048576); // 1MB
            int qlen = g_fnUqData(qbuf.data(), (int)qbuf.size());
            if (qlen > 0) { SendJson(client, qbuf.data(), qlen); }
            else { Send500(client); }
        }
    }
    // ---- 路由: GET /Uploadqueue/deldata -> 删除任务 JSON 数据(上传列表页轮询) ----
    else if (req.method == "GET" && req.path == "/Uploadqueue/deldata") {
        if (!g_fnDeleteList) { Send404(client); }
        else {
            std::vector<char> qbuf(1048576); // 1MB
            int qlen = g_fnDeleteList(qbuf.data(), (int)qbuf.size());
            if (qlen > 0) { SendJson(client, qbuf.data(), qlen); }
            else { Send500(client); }
        }
    }
    // ---- 路由: GET /Uploadqueue/crypdata -> 加解密任务 JSON 数据(队列页轮询) ----
    else if (req.method == "GET" && req.path == "/Uploadqueue/crypdata") {
        if (!g_fnCryptList) { Send404(client); }
        else {
            std::vector<char> qbuf(1048576); // 1MB
            int qlen = g_fnCryptList(qbuf.data(), (int)qbuf.size());
            if (qlen > 0) { SendJson(client, qbuf.data(), qlen); }
            else { Send500(client); }
        }
    }
    // ---- 路由: GET /api/protect/list -> 删除保护名单自检(宿主 exe 内名单 vs FileApi.dll 实际名单) ----
    //   用途: 客户手改 Shared\BaiqinProtectedFiles.h 并重新编译后, 直接打开本地址即可确认
    //         "DLL 到底换没换、当前生效几项、指纹是否与源码一致", 不必真删文件去试。
    else if (req.method == "GET" && req.path == "/api/protect/list") {
        if (!g_fnProtList) {
            std::string j = "{\"ok\":false,\"err\":\"\x46\x69\x6c\x65\x41\x70\x69\x2e\x64\x6c\x6c\x20\xe7\x89\x88\xe6\x9c\xac\xe8\xbf\x87\xe6\x97\xa7\x3a\x20\xe7\xbc\xba\xe5\xb0\x91\x20\x41\x70\x69\x50\x72\x6f\x74\x65\x63\x74\x65\x64\x4c\x69\x73\x74\x20\xe5\xaf\xbc\xe5\x87\xba\x2c\x20\xe8\xaf\xb7\xe6\x8c\x89\x20\x52\x65\x6c\x65\x61\x73\x65\x7c\x78\x36\x34\x20\xe9\x87\x8d\xe6\x96\xb0\xe7\xbc\x96\xe8\xaf\x91\x20\x46\x69\x6c\x65\x41\x70\x69\x20\xe5\xb9\xb6\xe6\x9b\xbf\xe6\x8d\xa2\xe8\xaf\xa5\x20\x44\x4c\x4c\x20\xe5\x90\x8e\xe9\x87\x8d\xe5\x90\xaf\xe6\x9c\x8d\xe5\x8a\xa1\"}";
            SendJson(client, j.c_str(), (int)j.size());
        } else {
            std::vector<char> pbuf(131072); // 128KB: 名单最多几百项, 足够
            int plen = g_fnProtList(pbuf.data(), (int)pbuf.size());
            if (plen <= 0) { Send500(client); }
            else {
                unsigned int dllHash  = g_fnProtHash  ? g_fnProtHash()  : 0u;
                unsigned int hostHash = BqProtectListHash();
                int          dllCount = g_fnProtCount ? g_fnProtCount() : 0;
                bool consistent = (dllCount == BAIQIN_PROTECTED_COUNT) && (dllHash == hostHash);
                std::string j;
                j.reserve(2048);
                j += "{\"ok\":true,\"consistent\":";
                j += (consistent ? "true" : "false");
                j += ",\"hostCount\":";
                j += std::to_string(BAIQIN_PROTECTED_COUNT);
                j += ",\"hostHash\":";
                j += std::to_string(hostHash);
                j += ",\"dllCount\":";
                j += std::to_string(dllCount);
                j += ",\"dllHash\":";
                j += std::to_string(dllHash);
                j += ",\"hint\":\"";
                j += (consistent
                      ? "\xe5\xae\xbf\xe4\xb8\xbb\xe4\xb8\x8e\x20\x46\x69\x6c\x65\x41\x70\x69\x2e\x64\x6c\x6c\x20\xe5\x90\x8d\xe5\x8d\x95\xe4\xb8\x80\xe8\x87\xb4\x2c\x20\xe5\xbd\x93\xe5\x89\x8d\xe5\x90\x8d\xe5\x8d\x95\xe5\xb7\xb2\xe7\x94\x9f\xe6\x95\x88"
                      : "\xE4\xB8\x8D\xE4\xB8\x80\xE8\x87\xB4\x3A\x20\xE5\xA4\x9A\xE4\xB8\xBA\xE5\x8F\xAA\xE9\x87\x8D\xE7\xBC\x96\xE4\xBA\x86\x20\x46\x69\x6C\x65\x41\x70\x69\x2E\x64\x6C\x6C\x2C\x20\xE8\x80\x8C\x20\x4C\x41\x4E\x46\x69\x6C\x65\x53\x68\x61\x72\x65\x53\x76\x63\x20\xE4\xBB\x8D\xE6\x98\xAF\xE6\x97\xA7\xE5\x90\x8D\xE5\x8D\x95\x28\xE6\x8B\xA6\xE6\x88\xAA\xE6\x8C\x89\x20\x44\x4C\x4C\x20\xE7\x94\x9F\xE6\x95\x88\x2C\x20\xE5\xBB\xBA\xE8\xAE\xAE\xE4\xB8\x80\xE5\xB9\xB6\xE9\x87\x8D\xE7\xBC\x96\xE4\xBB\xA5\xE6\xB6\x88\xE9\x99\xA4\xE8\xAF\xA5\xE6\x8F\x90\xE7\xA4\xBA\x29\x3B\x20\xE8\x8B\xA5\xE6\x9C\xAA\xE6\x94\xB9\xE8\xBF\x87\xE5\x90\x8D\xE5\x8D\x95\x2C\x20\xE8\xAF\xB4\xE6\x98\x8E\x20\x46\x69\x6C\x65\x41\x70\x69\x2E\x64\x6C\x6C\x20\xE6\xB2\xA1\xE7\x9C\x9F\xE6\xAD\xA3\xE6\x9B\xBF\xE6\x8D\xA2\x2C\x20\xE8\xAF\xB7\xE9\x87\x8D\xE7\xBC\x96\x20\x52\x65\x6C\x65\x61\x73\x65\x7C\x78\x36\x34\x20\xE5\x90\x8E\xE8\xA6\x86\xE7\x9B\x96\xE3\x80\x82");
                j += "\",\"dll\":";
                j += pbuf.data();
                j += "}";
                SendJson(client, j.c_str(), (int)j.size());
            }
        }
    }
    // ---- 路由: GET /api/protect/check?name=xxx -> 单个文件名是否在保护名单内(支持直接传完整路径) ----
    else if (req.method == "GET" && req.path == "/api/protect/check") {
        std::string pname = UrlDecode(GetQueryParam(req.query, "name"));
        bool hit = (g_fnProtCheck && !pname.empty()) ? (g_fnProtCheck(pname.c_str()) != 0) : false;
        std::string j = "{\"ok\":true,\"name\":\"" + LastPathJsonEscape(pname)
                      + "\",\"protected\":" + (hit ? "true" : "false") + "}";
        SendJson(client, j.c_str(), (int)j.size());
    }
    // ---- 路由: GET /api/list -> 目录列表 ----
    else if (req.method == "GET" && req.path == "/api/list") {
        std::string path = UrlDecode(GetQueryParam(req.query, "path"));
        //【优化：搜索深度/最大结果数可配置】搜索模式下将配置值追加到query传给FileApi
        std::string fullQuery = req.query;
        if (!path.empty() && (unsigned char)path[0] == 0x01) {
            char searchParams[64];
            snprintf(searchParams, sizeof(searchParams), "%smaxDepth=%d&maxResults=%d",
                     (fullQuery.empty() ? "" : "&"),
                     g_config.search_max_depth, g_config.search_max_results);
            fullQuery += searchParams;
        }
        std::vector<char> jsonBuf(1048576); // 1MB
        int len = g_fnList(path.c_str(), fullQuery.c_str(), g_config.file_sort, jsonBuf.data(), (int)jsonBuf.size());
        if (len > 0) {
            SendJson(client, jsonBuf.data(), len);
            //---- 【新增】请求成功返回目录列表时, 保存当前 path 到 configB.ini 并更新缓存 ----
            //---- 仅当响应以 {"items" 开头(真正成功列目录)时才保存, 错误响应不保存 ----
            if (len >= 8 && strncmp(jsonBuf.data(), "{\"items\"", 8) == 0) {
                SaveLastBrowsePath(path.c_str());
            }
        } else {
            Send400(client, "\xe6\x97\xa0\xe6\xb3\x95\xe8\xaf\xbb\xe5\x8f\x96\xe7\x9b\xae\xe5\xbd\x95");
        }
    }
    //---- 【新增】路由: GET /api/lastpath -> 读取全局缓存返回上次浏览路径 JSON ----
    else if (req.method == "GET" && req.path == "/api/lastpath") {
        LastPathEnsureCsInit();
        std::string pathUtf8;
        EnterCriticalSection(&g_lastPathCs);
        pathUtf8 = g_lastBrowsePath;
        LeaveCriticalSection(&g_lastPathCs);
        // JSON 输出路径做转义, 防止反斜杠/中文/特殊符号破坏 JSON 结构
        std::string json = "{\"path\":\"" + LastPathJsonEscape(pathUtf8) + "\"}";
        SendJson(client, json.c_str(), (int)json.size());
    }
    // ---- 路由: GET /api/download -> 文件下载(DLL 直接写 socket) ----
    else if (req.method == "GET" && req.path == "/api/download") {
        std::string path  = UrlDecode(GetQueryParam(req.query, "path"));
        std::string range = GetHeaderCI(req, "Range");
        g_fnDownload(client, path.c_str(), range.c_str(), 0);
    }
    // ---- 路由: GET /api/preview -> 在线预览(inline, 浏览器直接渲染图片/视频/音频) ----
    else if (req.method == "GET" && req.path == "/api/preview") {
        std::string path  = UrlDecode(GetQueryParam(req.query, "path"));
        std::string range = GetHeaderCI(req, "Range");
        g_fnDownload(client, path.c_str(), range.c_str(), 1);
    }
    // ---- (旧 multipart 上传已被分片上传替代, 路由移除) ----
    // ====== 新增: 分片上传路由 ======
    // ---- 路由: POST /api/upload/init -> 分片上传初始化 ----
    else if (req.method == "POST" && req.path == "/api/upload/init") {
        if (!g_fnUploadInit) {
            Send500(client);
        } else {
            // 从 JSON body 解析参数
            std::string fileName = GetJsonStrValue(req.body, "fileName");
            {
                char uip[64]; GetClientIp(client, uip, sizeof(uip));
                char line[700];
                snprintf(line, sizeof(line), u8"文件上传: %s  %s", uip, fileName.c_str());
                AppendEventLog(line);
            }
            long long fileSize   = GetJsonInt64Value(req.body, "fileSize");
            std::string dirPath  = GetJsonStrValue(req.body, "dirPath");

            if (fileName.empty() || fileSize <= 0 || dirPath.empty()) {
                Send400(client, "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
            } else {
                int chunkSize = g_config.chunk_size_mb * 1024 * 1024;
                std::vector<char> jsonBuf(65536);
                // 【修复中文乱码】temp_upload_dir 从 ini 读出是 GBK, DLL 接口要求 UTF-8, 必须先转码
                std::string tempDirUtf8 = LastPathGbkToUtf8(g_config.temp_upload_dir);
                int len = g_fnUploadInit(
                    dirPath.c_str(), fileName.c_str(),
                    fileSize, chunkSize,
                    tempDirUtf8.c_str(),
                    jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, "\xe4\xb8\x8a\xe4\xbc\xa0\xe5\x88\x9d\xe5\xa7\x8b\xe5\x8c\x96\xe5\xa4\xb1\xe8\xb4\xa5");
                }
            }
        }
    }
    // ---- 路由: POST /api/upload/chunk -> 分片上传提交 ----
    else if (req.method == "POST" && req.path == "/api/upload/chunk") {
        if (!g_fnUploadChunk) {
            Send500(client);
        } else {
            // 从 query 获取 uploadId 和 chunkIndex, body 直接是分片二进制数据
            std::string uploadId   = GetQueryParam(req.query, "uploadId");
            std::string chunkIdxStr = GetQueryParam(req.query, "chunkIndex");
            int chunkIndex = atoi(chunkIdxStr.c_str());

            if (uploadId.empty() || chunkIdxStr.empty()) {
                Send400(client, "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
            } else if (req.body.empty()) {
                Send400(client, "\xe5\x88\x86\xe7\x89\x87\xe6\x95\xb0\xe6\x8d\xae\xe4\xb8\xba\xe7\xa9\xba");
            } else {
                std::vector<char> jsonBuf(65536);
                // 【修复中文乱码】temp_upload_dir GBK -> UTF-8 (DLL 接口约定)
                std::string tempDirUtf8 = LastPathGbkToUtf8(g_config.temp_upload_dir);
                int len = g_fnUploadChunk(
                    tempDirUtf8.c_str(), uploadId.c_str(),
                    chunkIndex,
                    req.body.data(), (int)req.body.size(),
                    g_config.upload_limit_kb,
                    jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, "\xe4\xb8\x8a\xe4\xbc\xa0\xe5\xa4\xb1\xe8\xb4\xa5");
                }
            }
        }
    }
    // ---- 路由: POST /api/upload/merge -> 分片上传合并 ----
    else if (req.method == "POST" && req.path == "/api/upload/merge") {
        if (!g_fnUploadMerge) {
            Send500(client);
        } else {
            // 从 JSON body 解析参数
            std::string fileName   = GetJsonStrValue(req.body, "fileName");
            {
                char uip[64]; GetClientIp(client, uip, sizeof(uip));
                char line[700];
                snprintf(line, sizeof(line), u8"上传完成: %s  %s", uip, fileName.c_str());
                AppendEventLog(line);
            }
            std::string dirPath    = GetJsonStrValue(req.body, "dirPath");
            std::string uploadId   = GetJsonStrValue(req.body, "uploadId");
            int totalChunks        = GetJsonIntValue(req.body, "totalChunks");
            long long expectedSize = GetJsonInt64Value(req.body, "expectedSize");

            if (fileName.empty() || dirPath.empty() || uploadId.empty() ||
                totalChunks <= 0 || expectedSize <= 0) {
                Send400(client, "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
            } else {
                std::vector<char> jsonBuf(65536);
                // 【修复中文乱码】temp_upload_dir GBK -> UTF-8 (DLL 接口约定)
                std::string tempDirUtf8 = LastPathGbkToUtf8(g_config.temp_upload_dir);
                int len = g_fnUploadMerge(
                    dirPath.c_str(), fileName.c_str(),
                    tempDirUtf8.c_str(), uploadId.c_str(),
                    totalChunks, expectedSize,
                    jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, "\xe5\x90\x88\xe5\xb9\xb6\xe5\xa4\xb1\xe8\xb4\xa5");
                }
            }
        }
    }
    // ---- 路由: POST /api/upload/cancel -> 取消上传(删除临时分片+队列标记已取消) ----
    else if (req.method == "POST" && req.path == "/api/upload/cancel") {
        if (!g_fnUploadCancel) { Send500(client); }
        else {
            std::string uploadId = GetQueryParam(req.query, "uploadId");
            if (uploadId.empty()) {
                Send400(client, "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
            } else {
                std::string tempDirUtf8 = LastPathGbkToUtf8(g_config.temp_upload_dir);
                std::vector<char> jsonBuf(65536);
                int len = g_fnUploadCancel(tempDirUtf8.c_str(), uploadId.c_str(),
                                           jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) { SendJson(client, jsonBuf.data(), len); }
                else { Send400(client, "\xe5\x8f\x96\xe6\xb6\x88\xe5\xa4\xb1\xe8\xb4\xa5"); }
            }
        }
    }
    // ---- 路由: POST /api/delete/async (别名 /delete/async) -> 异步删除/清空(立即返回 taskId) ----
    else if (req.method == "POST" && (req.path == "/api/delete/async" || req.path == "/delete/async")) {
        if (!g_fnDeleteAsync) {
            Send500(client);
        } else {
            std::string delPath = GetJsonStrValue(req.body, "path");
            if (delPath.empty()) delPath = UrlDecode(GetQueryParam(req.query, "path"));
            int kind = 0;
            std::string kindStr = GetJsonStrValue(req.body, "kind");
            if (kindStr.empty()) kindStr = GetQueryParam(req.query, "kind");
            if (!kindStr.empty()) kind = atoi(kindStr.c_str());
            if (kind != 0 && kind != 1) kind = 0;
            if (delPath.empty()) {
                const char* errParam = "{\"ok\":false,\"err\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                std::vector<char> jsonBuf(1024);
                int len = g_fnDeleteAsync(delPath.c_str(), kind, jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, "\xe5\x88\xa0\xe9\x99\xa4\xe5\xa4\xb1\xe8\xb4\xa5");
                }
            }
        }
    }
    // ---- 路由: POST /api/delete/progress -> 查询单个删除任务进度 ----
    else if (req.method == "POST" && req.path == "/api/delete/progress") {
        if (!g_fnDeleteProgress) {
            Send500(client);
        } else {
            std::string taskId = GetJsonStrValue(req.body, "taskId");
            if (taskId.empty()) taskId = UrlDecode(GetQueryParam(req.query, "taskId"));
            if (taskId.empty()) {
                const char* errParam = "{\"ok\":false,\"err\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                std::vector<char> jsonBuf(1024);
                int len = g_fnDeleteProgress(taskId.c_str(), jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send500(client);
                }
            }
        }
    }
    // ---- 路由: POST /api/delete/cancel (别名 /delete/cancel) -> 取消删除任务 ----
    else if (req.method == "POST" && (req.path == "/api/delete/cancel" || req.path == "/delete/cancel")) {
        if (!g_fnDeleteCancel) {
            Send500(client);
        } else {
            std::string taskId = GetJsonStrValue(req.body, "taskId");
            if (taskId.empty()) taskId = UrlDecode(GetQueryParam(req.query, "taskId"));
            if (taskId.empty()) {
                const char* errParam = "{\"ok\":false,\"err\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                std::vector<char> jsonBuf(512);
                int len = g_fnDeleteCancel(taskId.c_str(), jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send500(client);
                }
            }
        }
    }
    // ---- 路由: POST /api/delete (别名 /delete) -> 永久删除文件/文件夹 ----
    else if (req.method == "POST" && (req.path == "/api/delete" || req.path == "/delete")) {
        if (!g_fnDelete) {
            Send500(client);
        } else {
            std::string delPath = GetJsonStrValue(req.body, "path");
            if (delPath.empty()) delPath = UrlDecode(GetQueryParam(req.query, "path"));
            if (delPath.empty()) {
                const char* errParam = "{\"ok\":false,\"err\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                std::vector<char> jsonBuf(4096);
                int len = g_fnDelete(delPath.c_str(), jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, "\xe5\x88\xa0\xe9\x99\xa4\xe5\xa4\xb1\xe8\xb4\xa5");
                }
            }
        }
    }
    // ---- 路由: POST /api/clear (别名 /clear) -> 一键清空文件夹内所有文件与子文件夹 ----
    else if (req.method == "POST" && (req.path == "/api/clear" || req.path == "/clear")) {
        if (!g_fnClear) {
            Send500(client);
        } else {
            std::string clrPath = GetJsonStrValue(req.body, "path");
            if (clrPath.empty()) clrPath = UrlDecode(GetQueryParam(req.query, "path"));
            if (clrPath.empty()) {
                const char* errParam = "{\"ok\":false,\"err\":\"\xE5\x8F\x82\xE6\x95\xB0\xE6\x97\xA0\xE6\x95\x88\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                std::vector<char> jsonBuf(4096);
                int len = g_fnClear(clrPath.c_str(), jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, "\xE6\xB8\x85\xE7\xA9\xBA\xE5\xA4\xB1\xE8\xB4\xA5");
                }
            }
        }
    }
    // ---- 路由: POST /api/open (别名 /open) -> 打开文件或文件夹 ----
    else if (req.method == "POST" && (req.path == "/api/open" || req.path == "/open")) {
        if (!g_fnOpen) {
            Send500(client);
        } else {
            std::string openPath = GetJsonStrValue(req.body, "path");
            if (openPath.empty()) openPath = UrlDecode(GetQueryParam(req.query, "path"));
            if (openPath.empty()) {
                const char* errParam = "{\"ok\":false,\"err\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                std::vector<char> jsonBuf(4096);
                int len = g_fnOpen(openPath.c_str(), jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, "\xe6\x89\x93\xe5\xbc\x80\xe5\xa4\xb1\xe8\xb4\xa5");
                }
            }
        }
    }
    // ---- 路由: POST /api/encrypt (别名 /encrypt) -> 异步提交加密任务(进度见上传队列) ----
    else if (req.method == "POST" && (req.path == "/api/encrypt" || req.path == "/encrypt")) {
        if (!g_fnCryptAsync) {
            Send500(client);
        } else {
            std::string cryptPath = GetJsonStrValue(req.body, "path");
            if (cryptPath.empty()) cryptPath = UrlDecode(GetQueryParam(req.query, "path"));
            if (cryptPath.empty()) {
                const char* errParam = u8"{\"ok\":false,\"err\":\"参数无效\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                {
                    char uip[64]; GetClientIp(client, uip, sizeof(uip));
                    char line[700];
                    snprintf(line, sizeof(line), u8"提交加密任务: %s  %s", uip, cryptPath.c_str());
                    AppendEventLog(line);
                }
                std::vector<char> jsonBuf(4096);
                int len = g_fnCryptAsync(cryptPath.c_str(), 0, jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, u8"加密失败");
                }
            }
        }
    }
    // ---- 路由: POST /api/decrypt (别名 /decrypt) -> 异步提交解密任务(进度见上传队列) ----
    else if (req.method == "POST" && (req.path == "/api/decrypt" || req.path == "/decrypt")) {
        if (!g_fnCryptAsync) {
            Send500(client);
        } else {
            std::string cryptPath = GetJsonStrValue(req.body, "path");
            if (cryptPath.empty()) cryptPath = UrlDecode(GetQueryParam(req.query, "path"));
            if (cryptPath.empty()) {
                const char* errParam = u8"{\"ok\":false,\"err\":\"参数无效\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                {
                    char uip[64]; GetClientIp(client, uip, sizeof(uip));
                    char line[700];
                    snprintf(line, sizeof(line), u8"提交解密任务: %s  %s", uip, cryptPath.c_str());
                    AppendEventLog(line);
                }
                std::vector<char> jsonBuf(4096);
                int len = g_fnCryptAsync(cryptPath.c_str(), 1, jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, u8"解密失败");
                }
            }
        }
    }
    // ---- 路由: POST /api/crypt/batch -> 批量加解密(勾选文件/文件夹递归, 进度见上传队列) ----
    else if (req.method == "POST" && req.path == "/api/crypt/batch") {
        if (!g_fnCryptBatch) {
            Send500(client);
        } else {
            int kind = GetJsonIntValue(req.body, "kind");
            std::string paths = GetJsonArrayRawValue(req.body, "paths");
            if (paths.empty() || (kind != 0 && kind != 1)) {
                const char* errParam = u8"{\"ok\":false,\"err\":\"参数无效\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                {
                    char uip[64]; GetClientIp(client, uip, sizeof(uip));
                    char line[700];
                    snprintf(line, sizeof(line), u8"提交批量%s任务: %s",
                             (kind == 0) ? "加密" : "解密", uip);
                    AppendEventLog(line);
                }
                std::vector<char> jsonBuf(4096);
                int len = g_fnCryptBatch(paths.c_str(), kind, jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send400(client, (kind == 0) ? u8"批量加密失败" : u8"批量解密失败");
                }
            }
        }
    }
    // ---- 路由: GET /api/crypt/status?path= -> 只读探测是否为本站加密文件 ----
    else if (req.method == "GET" && req.path == "/api/crypt/status") {
        if (!g_fnCryptStatus) {
            Send500(client);
        } else {
            std::string cryptPath = UrlDecode(GetQueryParam(req.query, "path"));
            if (cryptPath.empty()) {
                const char* errParam = u8"{\"ok\":false,\"err\":\"参数无效\"}";
                SendJson(client, errParam, (int)strlen(errParam));
            } else {
                std::vector<char> jsonBuf(1024);
                int len = g_fnCryptStatus(cryptPath.c_str(), jsonBuf.data(), (int)jsonBuf.size());
                if (len > 0) {
                    SendJson(client, jsonBuf.data(), len);
                } else {
                    Send500(client);
                }
            }
        }
    }
    // ---- 其他 -> 404 ----
    else {
        DebugLog("[404] Method=%s Path=%s", req.method.c_str(), req.path.c_str());  //FIX: 记录 404 请求便于排查路由问题
        Send404(client);
    }

    closesocket(client);
    return 0;
}

//=====================================================================
// 【模块5】主函数
//=====================================================================
// 检测主服务 LANRemoteControlWebService.exe 是否在运行
static bool IsMainServiceRunning() {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return true; // 查询失败不退出
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool bFound = false;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"LANRemoteControlWebService.exe") == 0) {
                bFound = true; break;
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return bFound;
}

int main() {
    // ====== 依赖主服务: 启动时检测, 未运行则静默退出 ======
    if (!IsMainServiceRunning()) return 0;
    // ====== 新增: 单实例校验 (Windows 内核 Mutex, 不生成任何文件) ======
    g_hSingleInstanceMutex = CreateMutexA(NULL, TRUE, SINGLE_INSTANCE_MUTEX);
    if (g_hSingleInstanceMutex == NULL || GetLastError() == ERROR_ALREADY_EXISTS) {
        // 程序已在运行, 直接静默退出, 无弹窗无报错
        if (g_hSingleInstanceMutex) CloseHandle(g_hSingleInstanceMutex);
        return 0;
    }

    //====== 【新增】创建命名关闭事件(手动重置, 初始未触发) ======
    // GUI 管理器通过 OpenEvent+SetEvent 触发本事件, 主循环检测到后优雅退出
    g_hShutdownEvent = CreateEventA(NULL, TRUE, FALSE, SHUTDOWN_EVENT_NAME);
    if (!g_hShutdownEvent) {
        ReleaseMutex(g_hSingleInstanceMutex);
        CloseHandle(g_hSingleInstanceMutex);
        return 1;
    }

    // 纯后台运行:  detach 控制台, 无任何 GUI 窗口
    FreeConsole();

    // 加载配置(统一从 baiqin_config.ini 读取, 与主程序/托盘共用)
    LoadConfig(g_config);

    //【重构】向 WebRender 注入主远控端口, 供文件互传页"返回主远控"按钮跳转
    if (g_fnSetMainPort) {
        g_fnSetMainPort(g_config.main_port);
    }

    //---- 【新增】加载上次浏览路径到全局缓存(configB.ini) ----
    LoadLastBrowsePath();

    DebugLog("%s starting, port=%d, chunk_size=%dMB, temp_dir=%s",  //FIX: 启动日志 //【优化：程序展示名称调整】
             PRODUCT_DESCRIPTION, g_config.port, g_config.chunk_size_mb, g_config.temp_upload_dir);

    // 初始化 Winsock
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        if (g_hShutdownEvent) { CloseHandle(g_hShutdownEvent); g_hShutdownEvent = NULL; }
        ReleaseMutex(g_hSingleInstanceMutex);
        CloseHandle(g_hSingleInstanceMutex);
        return 1;
    }

    // 加载两个 DLL
    if (!LoadDlls()) {
        DebugLog("FATAL: LoadDlls() failed");  //FIX: DLL 加载失败日志
        WSACleanup();
        if (g_hShutdownEvent) { CloseHandle(g_hShutdownEvent); g_hShutdownEvent = NULL; }
        ReleaseMutex(g_hSingleInstanceMutex);
        CloseHandle(g_hSingleInstanceMutex);
        return 1;
    }
    DebugLog("DLLs loaded successfully");  //FIX: DLL 加载成功日志

    // [Multi-file upload] inject max files limit into FileApi.dll

    // [Upload queue] 向 BaiqinUploadqueue.dll 注入队列上限(同 max_upload_files)
    if (g_fnUqSetLimit) {
        g_fnUqSetLimit(g_config.max_upload_files);
    }
    if (g_fnSetCryptConcurrency) {
        g_fnSetCryptConcurrency(g_config.crypt_max_concurrent);
    }
    if (g_fnSetCryptPolicy) {
        g_fnSetCryptPolicy(g_config.crypt_policy);
    }
    if (g_fnSetUploadLimit) {
        g_fnSetUploadLimit(g_config.max_upload_files);
    }

    // 创建监听 socket
    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET) {
        UnloadDlls();
        WSACleanup();
        if (g_hShutdownEvent) { CloseHandle(g_hShutdownEvent); g_hShutdownEvent = NULL; }
        ReleaseMutex(g_hSingleInstanceMutex);
        CloseHandle(g_hSingleInstanceMutex);
        return 1;
    }

    // 允许地址复用
    BOOL reuse = TRUE;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR,
               (const char*)&reuse, sizeof(reuse));

    // 绑定 IP:Port
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((u_short)g_config.port);
    // 使用 inet_pton 替代已弃用的 inet_addr(C4996)
    if (inet_pton(AF_INET, g_config.ip, &addr.sin_addr) <= 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }

    if (bind(listenSock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(listenSock);
        UnloadDlls();
        WSACleanup();
        if (g_hShutdownEvent) { CloseHandle(g_hShutdownEvent); g_hShutdownEvent = NULL; }
        ReleaseMutex(g_hSingleInstanceMutex);
        CloseHandle(g_hSingleInstanceMutex);
        return 1;
    }

    // 开始监听
    if (listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(listenSock);
        UnloadDlls();
        WSACleanup();
        if (g_hShutdownEvent) { CloseHandle(g_hShutdownEvent); g_hShutdownEvent = NULL; }
        ReleaseMutex(g_hSingleInstanceMutex);
        CloseHandle(g_hSingleInstanceMutex);
        return 1;
    }

    DebugLog("Listening on %s:%d", g_config.ip, g_config.port);  //FIX: 监听就绪日志
    {
        char line[128];
        snprintf(line, sizeof(line), u8"服务已启动 (端口 %d)", g_config.port);
        AppendEventLog(line);
    }

    //====== 【改造】主循环: select 超时轮询 + 关闭事件检测 ======
    // 原阻塞 accept 改为 select(500ms超时), 每轮循环先检测命名关闭事件
    // 收到事件信号 -> break 跳出循环 -> 执行完整资源释放优雅退出
    int mainServiceCheckCounter = 0;  // 每4130ms(约8轮×500ms)检测一次主服务
    bool hostGoneLogged = false;      // 宿主已掉线且加解密收尾等待中(仅记一次日志)
    bool stopLogged = false;          // 退出等待日志(仅记一次)
    while (true) {
        // 1. 非阻塞检测关闭事件: 若仍有加解密在跑, 留循环等排空后再退出, 不卸载 DLL
        if (WaitForSingleObject(g_hShutdownEvent, 0) == WAIT_OBJECT_0) {
            g_stopPending = true;
            int cryptBusy = g_fnCryptBusy ? g_fnCryptBusy() : 0;
            if (cryptBusy == 1) {
                if (!stopLogged) {
                    DebugLog("Shutdown event signaled, crypt task running, stay alive until finish");
                    stopLogged = true;
                }
            } else {
                DebugLog("Shutdown event signaled, exiting main loop gracefully");
                break;
            }
        }
        // 2. select 超时轮询(替代阻塞 accept), 500ms 超时
        fd_set readSet = {};
        FD_ZERO(&readSet);
        FD_SET(listenSock, &readSet);
        timeval tv = {};
        tv.tv_sec  = 0;
        tv.tv_usec = 500000; // 500 毫秒
        int selRet = select(0, &readSet, NULL, NULL, &tv);
        if (selRet == SOCKET_ERROR) {
            // select 出错(极少), 短暂休眠避免 CPU 占满
            Sleep(100);
            continue;
        }
        // 3. 有新连接到达才调用 accept (等待收尾期间仍开放只读查看, 写指令由路由闸拦截)
        if (selRet > 0 && FD_ISSET(listenSock, &readSet)) {
            SOCKET client = accept(listenSock, NULL, NULL);
            if (client == INVALID_SOCKET) continue;

            HANDLE hThread = CreateThread(NULL, 0, ClientThread,
                                          (LPVOID)(INT_PTR)client, 0, NULL);
            if (hThread) {
                CloseHandle(hThread); // 关闭句柄, 线程继续独立运行
            } else {
                closesocket(client);
            }
        }
        // 4. 每4.13秒检测主服务是否还在运行
        mainServiceCheckCounter++;
        if (mainServiceCheckCounter >= 8) {  // 8*500ms ≈ 4000ms, 接近4.13秒
            mainServiceCheckCounter = 0;
            bool hostUp = IsMainServiceRunning();
            g_hostOnline = hostUp;
            if (!hostUp) {
                // 宿主退出/被强杀: 若仍有排队或进行中的加解密任务, 保留本服务等待收尾,
                // 后台任务跑完前不退出、不卸载 DLL; 加解密空闲(或忙状态接口缺失)才优雅退出
                int cryptBusy = g_fnCryptBusy ? g_fnCryptBusy() : 0;
                if (cryptBusy == 1) {
                    if (!hostGoneLogged) {
                        DebugLog("Main service exited, crypt task running, stay alive until finish");
                        hostGoneLogged = true;
                    }
                } else {
                    DebugLog("Main service not running, exiting silently");
                    break;
                }
            } else {
                hostGoneLogged = false;  // 宿主恢复运行, 复位等待标记
            }
        }
    }

    //====== 【真实执行】优雅退出: 完整资源释放流程 ======
    // 关闭监听 socket -> 卸载 DLL -> WSACleanup -> 关闭事件句柄 -> 释放 Mutex -> 关闭句柄
    AppendEventLog(u8"服务已停止 (优雅退出)");
    closesocket(listenSock);
    UnloadDlls();
    WSACleanup();
    if (g_hShutdownEvent) {
        CloseHandle(g_hShutdownEvent);
        g_hShutdownEvent = NULL;
    }
    ReleaseMutex(g_hSingleInstanceMutex);
    CloseHandle(g_hSingleInstanceMutex);
    return 0;
}
