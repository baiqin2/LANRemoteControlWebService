//=====================================================================
// FileApi.cpp - 文件操作 DLL
// 编译(VS2022 Release): cl /EHsc /MT /O2 /LD FileApi.cpp /link ws2_32.lib
// 导出: ApiList / ApiDownload / ApiUploadInit / ApiUploadChunk / ApiUploadMerge / ApiDelete / ApiClearFolder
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

// 【关键】必须先包含 winsock2.h 再包含 windows.h
// 否则 windows.h 会先引入 winsock.h, 与 winsock2.h 冲突(C2011/C4005)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include "FileApi.h"   // 删除过滤名单配置区
#include "../Shared/BaiqinFileCrypt.h"
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <map>
#include <algorithm>

//=====================================================================
// 【上传队列 DLL】惰性加载 BaiqinUploadqueue.dll (与宿主 exe 同目录)
//   用于登记/更新上传队列与实时进度(供 /Uploadqueue 子网站查看)
//   加载失败时静默降级, 不影响上传功能
//=====================================================================
typedef void (*PFN_UQAdd)(const char* uploadId, const char* fileNameUtf8,
                          long long fileSize, int chunkSize);
typedef void (*PFN_UQUpdate)(const char* uploadId, long long uploadedBytes,
                             int currentChunk, int status);
typedef void (*PFN_UQRemove)(const char* uploadId, int finalStatus);
typedef int (*PFN_UQStatus)(const char* uploadId);
static HMODULE g_hUploadQueueDll = NULL;
static PFN_UQAdd    g_fnUQAdd    = NULL;
static PFN_UQUpdate g_fnUQUpdate = NULL;
static PFN_UQRemove g_fnUQRemove = NULL;
static PFN_UQStatus g_fnUQStatus = NULL;

static void BqUploadQueueLoad() {
    if (g_hUploadQueueDll) return;
    wchar_t exePath[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    std::wstring dir(exePath);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    std::wstring dllPath = dir.substr(0, slash + 1) + L"BaiqinUploadqueue.dll";
    g_hUploadQueueDll = LoadLibraryW(dllPath.c_str());
    if (!g_hUploadQueueDll) return;
    g_fnUQAdd    = (PFN_UQAdd)   GetProcAddress(g_hUploadQueueDll, "UploadQueueAdd");
    g_fnUQUpdate = (PFN_UQUpdate)GetProcAddress(g_hUploadQueueDll, "UploadQueueUpdate");
    g_fnUQRemove = (PFN_UQRemove)GetProcAddress(g_hUploadQueueDll, "UploadQueueRemove");
    g_fnUQStatus = (PFN_UQStatus)GetProcAddress(g_hUploadQueueDll, "UploadQueueStatus");
}

static void BqUploadQueueAddItem(const char* id, const char* name,
                                 long long size, int chunkSize) {
    BqUploadQueueLoad();
    if (g_fnUQAdd) g_fnUQAdd(id, name, size, chunkSize);
}
static void BqUploadQueueUpdateItem(const char* id, long long bytes,
                                    int chunk, int status) {
    BqUploadQueueLoad();
    if (g_fnUQUpdate) g_fnUQUpdate(id, bytes, chunk, status);
}
static void BqUploadQueueRemoveItem(const char* id, int finalStatus) {
    BqUploadQueueLoad();
    if (g_fnUQRemove) g_fnUQRemove(id, finalStatus);
}
static int BqUploadQueueQueryStatus(const char* id) {
    BqUploadQueueLoad();
    return g_fnUQStatus ? g_fnUQStatus(id) : -1;
}

#pragma comment(lib, "ws2_32.lib")

// ============================================================================
// 统一运行日志: 写入 LANRemoteexecution.log (宿主exe所在目录)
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
            if (!ReadFile(hRd, &old[0], sz, &rd, NULL))
                rd = 0;   // 读取失败则按空内容处理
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
        WriteFile(hWr, bom, 3, &wr, NULL);
        for (size_t i = 0; i < lines.size(); ++i) {
            WriteFile(hWr, lines[i].data(), (DWORD)lines[i].size(), &wr, NULL);
            WriteFile(hWr, "\r\n", 2, &wr, NULL);
        }
        CloseHandle(hWr);
        MoveFileExW(tmpPath.c_str(), logPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    LeaveCriticalSection(&s_cs);
}



//=====================================================================
// 【硬编码常量】单文件最大上传限制 —— 50GB
//   注意: 此数值不允许通过配置文件修改, 只能修改源码调整
//=====================================================================
static const long long MAX_UPLOAD_FILE_SIZE = 50LL * 1024 * 1024 * 1024;

//FIX: 新增分片序号最大值, 与 chunk_%06d 文件名格式匹配(6位最大 999999)
static const int MAX_CHUNK_INDEX = 999999;

//=====================================================================
// 【多文件批量上传】上传会话数量上限管理
//   上限值由 LANFileShareSvc.exe 启动时从 baiqin_config.ini [upload] max_upload_files
//   读取后通过 ApiSetUploadLimit 注入(默认 20)
//   内部跟踪活跃上传会话(确定性 uploadId 去重), 防止异常累积导致会话数超限
//=====================================================================
static CRITICAL_SECTION g_bqUploadCs;
static bool             g_bqUploadCsInit = false;
static int              g_bqMaxUploadFiles = 20;                // 单次批量上传文件数上限
static std::map<std::string, ULONGLONG> g_bqUploadSessions;     // uploadId -> 最后活动时间(GetTickCount64)

static void BqUploadCsEnsure() {
    if (!g_bqUploadCsInit) {
        InitializeCriticalSection(&g_bqUploadCs);
        g_bqUploadCsInit = true;
    }
}

// 惰性清理: 移除超过 60 分钟未活动的会话记录(仅计数层面; 分片目录由 merge 正常清理)
static void BqUploadSessionsPurgeExpired() {
    ULONGLONG now = GetTickCount64();
    for (auto it = g_bqUploadSessions.begin(); it != g_bqUploadSessions.end(); ) {
        if (now - it->second > 60ULL * 60 * 1000)
            it = g_bqUploadSessions.erase(it);
        else
            ++it;
    }
}

//=====================================================================
// 【导出接口】设置单次批量上传文件数量上限
//   调用方: LANFileShareSvc.exe (从 baiqin_config.ini [upload] max_upload_files 读取)
//=====================================================================
extern "C" __declspec(dllexport) void ApiSetUploadLimit(int maxFiles) {
    BqUploadCsEnsure();
    EnterCriticalSection(&g_bqUploadCs);
    if (maxFiles < 1) maxFiles = 1;
    if (maxFiles > 1000) maxFiles = 1000;
    g_bqMaxUploadFiles = maxFiles;
    LeaveCriticalSection(&g_bqUploadCs);
}

//=====================================================================
// 【工具0】GBK <-> UTF-8 编码转换
//   网站传输统一用 UTF-8, Windows ANSI API 用 GBK(CP_ACP),
//   中间通过 WideChar 作为桥梁互转
//=====================================================================
static std::string GbkToUtf8(const std::string& gbk) {
    if (gbk.empty()) return "";
    // GBK -> WideChar
    int wlen = MultiByteToWideChar(CP_ACP, 0, gbk.c_str(), (int)gbk.size(), NULL, 0);
    if (wlen <= 0) return gbk;
    std::wstring wstr(wlen, L'\0');
    MultiByteToWideChar(CP_ACP, 0, gbk.c_str(), (int)gbk.size(), &wstr[0], wlen);
    // WideChar -> UTF-8
    int ulen = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), NULL, 0, NULL, NULL);
    if (ulen <= 0) return gbk;
    std::string utf8(ulen, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), &utf8[0], ulen, NULL, NULL);
    return utf8;
}

static std::string Utf8ToGbk(const std::string& utf8) {
    if (utf8.empty()) return "";
    // UTF-8 -> WideChar
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), NULL, 0);
    if (wlen <= 0) return utf8;
    std::wstring wstr(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &wstr[0], wlen);
    // WideChar -> GBK
    int glen = WideCharToMultiByte(CP_ACP, 0, wstr.c_str(), (int)wstr.size(), NULL, 0, NULL, NULL);
    if (glen <= 0) return utf8;
    std::string gbk(glen, '\0');
    WideCharToMultiByte(CP_ACP, 0, wstr.c_str(), (int)wstr.size(), &gbk[0], glen, NULL, NULL);
    return gbk;
}

//=====================================================================
// 【工具0b】URL 编码(用于 filename*=UTF-8'' 场景)
//   RFC 5987 要求百分号编码非 ASCII 字符
//=====================================================================
static std::string UrlEncodeUtf8(const std::string& utf8) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(utf8.size() * 3);
    for (size_t i = 0; i < utf8.size(); i++) {
        unsigned char c = (unsigned char)utf8[i];
        // 保留未编码字符: 字母/数字 + -._~ 以及部分允许的字符
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '.' || c == '_' || c == '~' ||
            c == '!' || c == '$' || c == '&' || c == '+' ||
            c == '^' || c == '`' || c == '|' || c == '\'') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}

//=====================================================================
// 【工具1】内存查找(替代 GNU memmem, MSVC 无此函数)
//=====================================================================
static const char* MemFind(const char* haystack, int hayLen,
                           const char* needle, int needleLen) {
    if (needleLen <= 0 || needleLen > hayLen) return NULL;
    for (int i = 0; i <= hayLen - needleLen; i++) {
        if (memcmp(haystack + i, needle, needleLen) == 0)
            return haystack + i;
    }
    return NULL;
}

//=====================================================================
// 【工具2】确保全部发送到 socket
//=====================================================================
static bool SocketSendAll(SOCKET s, const char* data, int len) {
    int sent = 0;
    while (sent < len) {
        int n = send(s, data + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

//=====================================================================
// 【工具3】JSON 字符串转义
//=====================================================================
static std::string JsonEscape(const std::string& s) {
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

//=====================================================================
// 【工具4】获取文件扩展名
//=====================================================================
static std::string GetFileExt(const std::string& name) {
    size_t pos = name.rfind('.');
    if (pos == std::string::npos) return "";
    return name.substr(pos + 1);
}

//=====================================================================
// 【工具5】根据扩展名获取 MIME 类型
//=====================================================================
static std::string GetMimeType(const std::string& ext) {
    std::string e = ext;
    for (size_t i = 0; i < e.size(); i++)
        e[i] = (char)tolower((unsigned char)e[i]);

    if (e == "html" || e == "htm") return "text/html; charset=utf-8";
    if (e == "css")  return "text/css";
    if (e == "js")   return "application/javascript";
    if (e == "json") return "application/json";
    if (e == "txt" || e == "log" || e == "ini" || e == "conf") return "text/plain; charset=utf-8";
    if (e == "xml")  return "application/xml";
    if (e == "pdf")  return "application/pdf";
    if (e == "zip")  return "application/zip";
    if (e == "rar")  return "application/x-rar-compressed";
    if (e == "7z")   return "application/x-7z-compressed";
    if (e == "tar")  return "application/x-tar";
    if (e == "gz")   return "application/gzip";
    if (e == "exe" || e == "dll" || e == "msi" || e == "bat" || e == "cmd")
        return "application/octet-stream";
    if (e == "apk")  return "application/vnd.android.package-archive";
    if (e == "jpg" || e == "jpeg") return "image/jpeg";
    if (e == "png")  return "image/png";
    if (e == "gif")  return "image/gif";
    if (e == "bmp")  return "image/bmp";
    if (e == "webp") return "image/webp";
    if (e == "svg")  return "image/svg+xml";
    if (e == "ico")  return "image/x-icon";
    if (e == "mp3")  return "audio/mpeg";
    if (e == "wav")  return "audio/wav";
    if (e == "ogg")  return "audio/ogg";
    if (e == "flac") return "audio/flac";
    if (e == "m4a")  return "audio/mp4";
    if (e == "mp4")  return "video/mp4";
    if (e == "avi")  return "video/x-msvideo";
    if (e == "mkv")  return "video/x-matroska";
    if (e == "mov")  return "video/quicktime";
    if (e == "wmv")  return "video/x-ms-wmv";
    if (e == "flv")  return "video/x-flv";
    if (e == "webm") return "video/webm";
    if (e == "doc")  return "application/msword";
    if (e == "docx") return "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
    if (e == "xls")  return "application/vnd.ms-excel";
    if (e == "xlsx") return "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet";
    if (e == "csv")  return "text/csv";
    if (e == "ppt")  return "application/vnd.ms-powerpoint";
    if (e == "pptx") return "application/vnd.openxmlformats-officedocument.presentationml.presentation";
    return "application/octet-stream";
}

//=====================================================================
// 【工具6】递归创建目录(GBK 路径)
//   逐级创建目录, 已存在则跳过
//=====================================================================
static bool CreateDirRecursiveA(const std::string& path) {
    if (path.empty()) return false;
    std::string p = path;
    // 统一反斜杠
    for (size_t i = 0; i < p.size(); i++)
        if (p[i] == '/') p[i] = '\\';
    // 去掉末尾反斜杠
    while (!p.empty() && p.back() == '\\') p.pop_back();
    if (p.empty()) return false;

    // 检查是否已存在
    DWORD attr = GetFileAttributesA(p.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
        return true;

    // 递归创建父目录
    size_t pos = p.rfind('\\');
    if (pos != std::string::npos && pos > 0) {
        std::string parent = p.substr(0, pos);
        // 跳过盘符根目录(如 C: )
        if (!(parent.size() == 2 && parent[1] == ':')) {
            if (!CreateDirRecursiveA(parent)) return false;
        }
    }

    if (!CreateDirectoryA(p.c_str(), NULL)) {
        // 可能并发创建, 再检查一次
        attr = GetFileAttributesA(p.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
            return true;
        return false;
    }
    return true;
}

//=====================================================================
// 【工具7】递归删除目录(GBK 路径)
//   删除目录及其下所有文件与子目录, 用于清理临时分片
//=====================================================================
static bool RemoveDirRecursiveA(const std::string& path) {
    if (path.empty()) return false;
    std::string p = path;
    for (size_t i = 0; i < p.size(); i++)
        if (p[i] == '/') p[i] = '\\';
    while (!p.empty() && p.back() == '\\') p.pop_back();
    if (p.empty()) return false;

    std::string searchPath = p + "\\*";
    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(searchPath.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        // 目录不存在也算删除成功
        DWORD attr = GetFileAttributesA(p.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return true;
        return false;
    }

    bool ok = true;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        std::string fullPath = p + "\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!RemoveDirRecursiveA(fullPath)) ok = false;
        } else {
            if (!DeleteFileA(fullPath.c_str())) ok = false;
        }
    } while (FindNextFileA(hFind, &fd));

    FindClose(hFind);
    if (ok) {
        if (!RemoveDirectoryA(p.c_str())) ok = false;
    }
    return ok;
}

//=====================================================================
// 【工具8】生成唯一上传会话ID
//   由 进程ID + 时间戳 + 随机数 组合, 确保唯一性
//=====================================================================
// 【断点续传】由 文件保存目录+文件名+大小+分片大小 生成确定性 uploadId
static std::string MakeResumeUploadId(const std::string& dirPath,
                                      const std::string& fileName,
                                      long long fileSize, int chunkSize) {
    std::string key = dirPath + "|" + fileName + "|" +
                      std::to_string(fileSize) + "|" + std::to_string(chunkSize);
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < key.size(); i++) {
        h ^= (unsigned char)key[i];
        h *= 1099511628211ULL;
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "r_%016llx", h);
    return std::string(buf);
}

// 【断点续传】扫描会话目录中已存在的 chunk_NNNNNN, 返回已完成分片序号列表(JSON数组)
static std::string ScanUploadedChunks(const std::string& sessionDirGbk) {
    std::string arr = "[";
    std::string pattern = sessionDirGbk + "\\chunk_*";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        bool first = true;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                const char* num = strchr(fd.cFileName, '_');
                if (num && *(num+1)) {
                    int idx = atoi(num + 1);
                    if (!first) arr += ",";
                    arr += std::to_string(idx);
                    first = false;
                }
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    arr += "]";
    return arr;
}

static std::string GenerateUploadId() {
    char buf[64];
    DWORD pid = GetCurrentProcessId();
    DWORD tick = (DWORD)GetTickCount64();   // C28159: 用64位计数避免49天回绕
    // 用系统时间作为种子生成随机数
    LARGE_INTEGER perf;
    QueryPerformanceCounter(&perf);
    unsigned int seed = (unsigned int)(perf.LowPart ^ pid ^ tick);
    //FIX: 修正随机数生成, 原代码计算了 seed 但未调用 srand, 导致 rand() 返回固定值
    //FIX: 改为将 seed 混入 perf.HighPart 避免多线程 rand() 竞争, 保证唯一性
    unsigned int r = seed ^ (unsigned int)(perf.HighPart * 2654435761u);
    snprintf(buf, sizeof(buf), "%08x%08x%08x", pid, (unsigned)tick, r);
    return std::string(buf);
}

//=====================================================================
// 【工具9】构造分片文件路径 (chunk_000000 ~ chunk_999999)
//=====================================================================
static std::string MakeChunkPath(const std::string& tempDirGbk, int chunkIndex) {
    char name[32];
    snprintf(name, sizeof(name), "chunk_%06d", chunkIndex);
    return tempDirGbk + "\\" + name;
}

//FIX: 新增路径安全校验, 防止路径遍历攻击(如 fileName="../../evil.exe")
//FIX: 检查路径中是否包含 ".." 组件, 若有则拒绝
static bool IsPathSafe(const char* path) {
    if (!path || !path[0]) return false;
    std::string p = path;
    // 检查 ".." 出现(作为独立路径组件)
    size_t pos = 0;
    while ((pos = p.find("..", pos)) != std::string::npos) {
        // 确认是路径组件而非文件名的一部分(如 "file..txt" 是安全的)
        bool prevSep = (pos == 0) || p[pos - 1] == '\\' || p[pos - 1] == '/';
        bool nextSep = (pos + 2 >= p.size()) || p[pos + 2] == '\\' || p[pos + 2] == '/';
        if (prevSep && nextSep) return false;
        pos += 2;
    }
    return true;
}

//=====================================================================
// 【搜索优化】搜索功能常量与工具函数集合
//   - 递归深度限制、最大返回条数防护
//   - GBK 字符串大小写不敏感模糊匹配(支持中英文/数字)
//   - 复用 IsPathSafe 做路径遍历防护
//=====================================================================

//【优化：搜索深度/最大结果数可配置】删除全局硬编码常量, 改为函数入参控制遍历限制
// 原: static const int SEARCH_MAX_DEPTH   = 10;
// 原: static const int SEARCH_MAX_RESULTS = 500;
// 现改为 ApiListSearchImpl 内部默认值, 可被 query 参数 maxDepth/maxResults 覆盖
//【优化：兼容性兜底】旧版configA.ini无[search]段时使用此默认值, 兼容旧配置
static const int SEARCH_DEFAULT_DEPTH  = 10;   // 默认最大递归深度(兼容旧配置)
static const int SEARCH_DEFAULT_RESULTS = 500;  // 默认最大返回条目数(兼容旧配置)

// 【搜索优化】GBK字符串转小写(仅ASCII字母转小写, GBK中文双字节原样跳过)
//   用于不区分大小写的文件名匹配
static std::string GbkToLower(const std::string& gbk) {
    std::string r = gbk;
    for (size_t i = 0; i < r.size(); i++) {
        unsigned char c = (unsigned char)r[i];
        if (c >= 'A' && c <= 'Z') {
            r[i] = (char)(c + 32);
        } else if (c >= 0x81 && i + 1 < r.size()) {
            // GBK 首字节范围 0x81-0xFE, 双字节字符, 跳过次字节避免误改
            i++;
        }
    }
    return r;
}

// 【搜索优化】模糊匹配: 判断 keyword 是否是 name 的子串(不区分大小写)
//   输入均为 GBK 编码, 支持中文/英文/数字混合模糊包含匹配
static bool FuzzyMatchName(const std::string& nameGbk, const std::string& keywordGbk) {
    if (keywordGbk.empty()) return true;
    std::string nameLow    = GbkToLower(nameGbk);
    std::string keywordLow = GbkToLower(keywordGbk);
    return nameLow.find(keywordLow) != std::string::npos;
}

// 【搜索优化】向JSON items字符串追加一条搜索结果项(内部工具)
static void AppendSearchItem(std::string& json, bool& first,
                             const char* type,
                             const std::string& utf8Name,
                             const std::string& utf8Path,
                             long long fileSize)
{
    if (!first) json += ",";
    first = false;
    json += "{\"type\":\"";
    json += type;
    json += "\",\"name\":\"";
    json += JsonEscape(utf8Name);
    json += "\",\"path\":\"";
    json += JsonEscape(utf8Path);
    json += "\"";
    if (fileSize >= 0) {
        char sizeBuf[32];
        snprintf(sizeBuf, sizeof(sizeBuf), "%lld", fileSize);
        json += ",\"size\":";
        json += sizeBuf;
    }
    json += "}";
}

// 【搜索优化】递归遍历目录, 收集文件名匹配关键词的文件和文件夹
//   每一层都调用 IsPathSafe 做路径安全校验, 防止遍历出界
//   达到最大深度或最大结果数时立即停止, 防止超大目录卡死服务
static void SearchRecursive(const std::string& dirGbk,
                            const std::string& keywordGbk,
                            int depth,
                            int maxDepth,
                            int maxResults,
                            int& resultCount,
                            std::string& jsonItems,
                            bool& firstItem)
{
    if (depth >= maxDepth || resultCount >= maxResults) return;
    if (!IsPathSafe(dirGbk.c_str())) return;

    std::string searchPath = dirGbk;
    char last = searchPath.empty() ? '\\' : searchPath.back();
    if (last != '\\' && last != '/') searchPath += "\\";
    searchPath += "*";

    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(searchPath.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        if (resultCount >= maxResults) break;

        // 拼接完整路径(GBK)
        std::string fullPathGbk = dirGbk;
        char dirLast = fullPathGbk.empty() ? '\\' : fullPathGbk.back();
        if (dirLast != '\\' && dirLast != '/') fullPathGbk += "\\";
        fullPathGbk += fd.cFileName;

        // 路径安全校验(防御性双重检查)
        if (!IsPathSafe(fullPathGbk.c_str())) continue;

        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

        //【优化：搜索匹配范围扩容】文件、文件夹名称均参与模糊匹配(不区分大小写)
        if (FuzzyMatchName(fd.cFileName, keywordGbk)) {
            std::string utf8Name = GbkToUtf8(fd.cFileName);
            std::string utf8Path = GbkToUtf8(fullPathGbk);

            long long fsize = -1;
            const char* type = "file";
            if (isDir) {
                type = "dir";
            } else {
                LARGE_INTEGER li{};
                li.LowPart  = fd.nFileSizeLow;
                li.HighPart = fd.nFileSizeHigh;
                fsize = li.QuadPart;
            }

            AppendSearchItem(jsonItems, firstItem, type,
                             utf8Name, utf8Path, fsize);
            resultCount++;
        }

        // 目录继续递归(无论当前目录名是否匹配, 子文件可能匹配)
        if (isDir) {
            SearchRecursive(fullPathGbk, keywordGbk, depth + 1,
                            maxDepth, maxResults, resultCount,
                            jsonItems, firstItem);
        }
    } while (FindNextFileA(hFind, &fd));

    FindClose(hFind);
}

// 【搜索优化】解析搜索模式 path 参数
//   约定格式: \x01S\x01<基础路径>\x01<关键词>  (UTF-8编码)
//   使用 SOH('\x01') 作为分隔符, 不可能出现在真实 Windows 路径中
//   返回 true 表示解析成功, basePath/keyword 为输出参数
static bool ParseSearchPath(const char* path,
                            std::string& basePath,
                            std::string& keyword)
{
    if (!path || (unsigned char)path[0] != 0x01 || path[1] != 'S' || (unsigned char)path[2] != 0x01)
        return false;
    const char* p = path + 3;
    const char* sep = strchr(p, '\x01');
    if (!sep) return false;
    basePath.assign(p, sep - p);
    keyword.assign(sep + 1);
    return !basePath.empty() && !keyword.empty();
}

//【优化：搜索深度/最大结果数可配置】增加query参数, 从中解析maxDepth/maxResults
//【优化：兼容性兜底】query无参数或数值越界均自动降级默认值
static int ApiListSearchImpl(const char* path, const char* query, char* outJson, int outJsonSize)
{
    std::string basePathUtf8, keywordUtf8;
    if (!ParseSearchPath(path, basePathUtf8, keywordUtf8)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x90\x9c\xe7\xb4\xa2\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}");
    }

    // UTF-8 -> GBK, 供 Windows API 使用
    std::string basePathGbk = Utf8ToGbk(basePathUtf8);
    std::string keywordGbk  = Utf8ToGbk(keywordUtf8);

    // 路径安全校验
    if (!IsPathSafe(basePathGbk.c_str())) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe8\xb7\xaf\xe5\xbe\x84\xe4\xb8\x8d\xe5\xae\x89\xe5\x85\xa8\"}");
    }

    // 检查起始目录存在且为目录
    DWORD attr = GetFileAttributesA(basePathGbk.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x90\x9c\xe7\xb4\xa2\xe8\xb5\xb7\xe5\xa7\x8b\xe7\x9b\xae\xe5\xbd\x95\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8\"}");
    }

    //【优化：搜索深度/最大结果数可配置】从query解析maxDepth/maxResults
    //【优化：兼容性兜底】query无参数或数值越界均自动降级默认值, 旧版配置可直接复用
    int maxDepth = SEARCH_DEFAULT_DEPTH;
    int maxResults = SEARCH_DEFAULT_RESULTS;
    if (query) {
        const char* pDepth = strstr(query, "maxDepth=");
        if (pDepth) {
            int v = atoi(pDepth + 8);
            if (v < 1) v = 1;
            if (v > 1000) v = 1000;
            maxDepth = v;
        }
        const char* pResults = strstr(query, "maxResults=");
        if (pResults) {
            int v = atoi(pResults + 11);
            if (v < 1) v = 1;
            if (v > 1000) v = 1000;
            maxResults = v;
        }
    }

    // 执行递归搜索
    std::string jsonItems;
    bool firstItem = true;
    int resultCount = 0;

    SearchRecursive(basePathGbk, keywordGbk,
                    0,                    // 起始深度 0
                    maxDepth,             //【优化：搜索深度可配置】最大递归深度
                    maxResults,           //【优化：最大结果数可配置】最大返回条数
                    resultCount, jsonItems, firstItem);

    // 拼装完整 JSON (isSearch 字段在前, 不触发主程序的 lastPath 保存逻辑)
    char countBuf[16];
    snprintf(countBuf, sizeof(countBuf), "%d", resultCount);

    std::string json = "{\"isSearch\":true,\"basePath\":\"" +
                       JsonEscape(basePathUtf8) +
                       "\",\"keyword\":\"" + JsonEscape(keywordUtf8) +
                       "\",\"total\":" + countBuf +
                       ",\"items\":[" + jsonItems + "]}";

    if ((int)json.size() >= outJsonSize) return -1;
    memcpy(outJson, json.c_str(), json.size());
    outJson[json.size()] = '\0';
    return (int)json.size();
}

//=====================================================================
// 【接口1】ApiList - 列出目录, 返回 JSON
//   格式: {"items":[{"type":"dir","name":"...","path":"..."},
//                   {"type":"file","name":"...","path":"...","size":123}]}
//=====================================================================
extern "C" __declspec(dllexport) int ApiList(const char* path,
                                             const char* query, int sortMode, char* outJson, int outJsonSize)
{
    if (!path || !path[0] || !outJson || outJsonSize < 128) return -1;

    // 【搜索优化】检测搜索模式: path 以 \x01S\x01 开头视为搜索请求
    //   搜索模式走独立实现, 不影响原有目录浏览逻辑
    if ((unsigned char)path[0] == 0x01) {
        //【优化：搜索深度/最大结果数可配置】将query传入搜索实现, 供解析maxDepth/maxResults
        return ApiListSearchImpl(path, query, outJson, outJsonSize);
    }

    // 前端传的 path 是 UTF-8, 转 GBK 供 Windows API 使用
    std::string pathGbk = Utf8ToGbk(path);
    const char* p = pathGbk.c_str();

    // 检查路径存在且为目录
    DWORD attr = GetFileAttributesA(p);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe8\xb7\xaf\xe5\xbe\x84\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8: %s\"}", JsonEscape(path).c_str());
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe4\xb8\x8d\xe6\x98\xaf\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9: %s\"}", JsonEscape(path).c_str());
    }

    // 构造搜索通配路径
    std::string searchPath = p;
    char last = searchPath.empty() ? '\\' : searchPath.back();
    if (last != '\\' && last != '/') searchPath += "\\";
    searchPath += "*";

    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(searchPath.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return snprintf(outJson, outJsonSize, "{\"error\":\"无法读取目录\"}");
    }

    // 【排序增强】收集条目: 名称/路径/类型/大小/修改时间(unix秒), 之后按配置排序
    struct ListEntry {
        std::string name, path;
        bool        isDir   = false;
        long long   size    = 0;
        long long   mtime   = 0;
    };
    std::vector<ListEntry> entries;
    entries.reserve(256);
    {
        std::string basePath = p;
        char baseLast = basePath.empty() ? '\\' : basePath.back();
        if (baseLast != '\\' && baseLast != '/') basePath += "\\";
        do {
            // 跳过 . 和 ..
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                continue;
            ListEntry e;
            e.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            LARGE_INTEGER sz{};
            sz.LowPart  = fd.nFileSizeLow;
            sz.HighPart = fd.nFileSizeHigh;
            e.size = sz.QuadPart;
            ULARGE_INTEGER ft{};
            ft.LowPart  = fd.ftLastWriteTime.dwLowDateTime;
            ft.HighPart = fd.ftLastWriteTime.dwHighDateTime;
            // FILETIME(100ns 自 1601) -> unix 秒
            e.mtime = (long long)(ft.QuadPart / 10000000ULL) - 11644473600LL;
            if (e.mtime < 0) e.mtime = 0;
            e.name = GbkToUtf8(fd.cFileName);
            e.path = GbkToUtf8(basePath + fd.cFileName);
            entries.push_back(e);
        } while (FindNextFileA(hFind, &fd));
    }
    FindClose(hFind);

    // 【排序增强】目录优先 + 按配置排序(sortMode: 0=名称 1=修改时间(新->旧) 2=文件大小(大->小))
    std::sort(entries.begin(), entries.end(),
        [sortMode](const ListEntry& a, const ListEntry& b) {
            if (a.isDir != b.isDir) return a.isDir;
            switch (sortMode) {
                case 1:  return a.mtime > b.mtime;
                case 2:  return a.size  > b.size;
                default: {
                    int c = _stricmp(a.name.c_str(), b.name.c_str());
                    if (c != 0) return c < 0;
                    return a.name < b.name;
                }
            }
        });

    // 拼装 JSON(带 mtime 时间线)
    std::string json = "{\"items\":[";
    bool first = true;
    for (size_t i = 0; i < entries.size(); ++i) {
        const ListEntry& e = entries[i];
        if (!first) json += ",";
        first = false;
        if (e.isDir) {
            json += "{\"type\":\"dir\",\"name\":\"" + JsonEscape(e.name) +
                    "\",\"path\":\"" + JsonEscape(e.path) +
                    "\",\"mtime\":" + std::to_string(e.mtime) + "}";
        } else {
            char sizeBuf[32];
            snprintf(sizeBuf, sizeof(sizeBuf), "%lld", e.size);
            json += "{\"type\":\"file\",\"name\":\"" + JsonEscape(e.name) +
                    "\",\"path\":\"" + JsonEscape(e.path) +
                    "\",\"size\":" + sizeBuf +
                    ",\"mtime\":" + std::to_string(e.mtime) + "}";
        }
    }
    json += "]}";

    if ((int)json.size() >= outJsonSize) return -1;
    memcpy(outJson, json.c_str(), json.size());
    outJson[json.size()] = '\0';
    return (int)json.size();
}

//=====================================================================
// 【接口2】ApiDownload - 下载文件, 支持 Range 断点续传
//   直接写 client socket, 返回 0 成功, -1 失败
//=====================================================================
extern "C" __declspec(dllexport) int ApiDownload(SOCKET client,
                                                  const char* path,
                                                  const char* rangeHeader,
                                                  int inlineMode)
{
    if (!path || !path[0]) return -1;

    // 前端传的 path 是 UTF-8, Windows ANSI API 用 GBK, 先转一下
    // (纯 ASCII 路径转码后不变, 不影响)
    std::string pathGbk = Utf8ToGbk(path);
    const char* p = pathGbk.c_str();

    // 检查文件存在且非目录
    DWORD attr = GetFileAttributesA(p);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        const char* err = "{\"error\":\"\xe6\x96\x87\xe4\xbb\xb6\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8\"}";
        char hdr[512];
        int hl = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\n"
            "Content-Length: %d\r\nConnection: close\r\n\r\n", (int)strlen(err));
        SocketSendAll(client, hdr, hl);
        SocketSendAll(client, err, (int)strlen(err));
        return -1;
    }

    // 打开文件(共享读, 允许其他进程同时读)
    HANDLE hFile = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        const char* err = "{\"error\":\"\xe6\x97\xa0\xe6\xb3\x95\xe6\x89\x93\xe5\xbc\x80\xe6\x96\x87\xe4\xbb\xb6\"}";
        char hdr[512];
        int hl = snprintf(hdr, sizeof(hdr),
            "HTTP/1.1 403 Forbidden\r\nContent-Type: application/json\r\n"
            "Content-Length: %d\r\nConnection: close\r\n\r\n", (int)strlen(err));
        SocketSendAll(client, hdr, hl);
        SocketSendAll(client, err, (int)strlen(err));
        return -1;
    }

    // 获取文件大小
    LARGE_INTEGER fileSize = {};
    fileSize.QuadPart = 0;
    if (!GetFileSizeEx(hFile, &fileSize)) {
        CloseHandle(hFile);
        return -1;
    }

    // 解析 Range: bytes=start-end
    long long rangeStart = 0;
    long long rangeEnd   = fileSize.QuadPart - 1;
    bool partial = false;

    if (rangeHeader && strstr(rangeHeader, "bytes=")) {
        const char* p2 = strstr(rangeHeader, "bytes=") + 6;
        if (*p2 != '-') {
            rangeStart = _atoi64(p2);
            partial = true;
        }
        const char* dash = strchr(p2, '-');
        if (dash && *(dash + 1) != '\0' && *(dash + 1) != '\r' && *(dash + 1) != '\n') {
            rangeEnd = _atoi64(dash + 1);
            partial = true;
        }
        if (rangeStart < 0) rangeStart = 0;
        if (rangeEnd >= fileSize.QuadPart) rangeEnd = fileSize.QuadPart - 1;
        if (rangeStart > rangeEnd || rangeStart >= fileSize.QuadPart) {
            CloseHandle(hFile);
            const char* err = "{\"error\":\"Range \xe4\xb8\x8d\xe5\x90\x88\xe6\xb3\x95\"}";
            char hdr[512];
            int hl = snprintf(hdr, sizeof(hdr),
                "HTTP/1.1 416 Range Not Satisfiable\r\n"
                "Content-Range: bytes */%lld\r\nContent-Length: %d\r\n"
                "Connection: close\r\n\r\n",
                fileSize.QuadPart, (int)strlen(err));
            SocketSendAll(client, hdr, hl);
            SocketSendAll(client, err, (int)strlen(err));
            return -1;
        }
    }

    long long contentLength = rangeEnd - rangeStart + 1;

    // 提取文件名(用于 Content-Disposition), 从 GBK 路径中取
    const char* fileName = strrchr(p, '\\');
    if (!fileName) fileName = strrchr(p, '/');
    fileName = fileName ? fileName + 1 : p;

    std::string fileNameUtf8   = GbkToUtf8(fileName);       // 文件名 UTF-8 形式
    std::string fileNameUrlEnc = UrlEncodeUtf8(fileNameUtf8); // URL 编码后的 UTF-8 文件名

    // 统一日志: 记录下载来源IP与文件名
    {
        char ip[64] = "?";
        sockaddr_in saIp = {}; int saLen = sizeof(saIp);
        if (getpeername(client, (sockaddr*)&saIp, &saLen) == 0)
            inet_ntop(AF_INET, &saIp.sin_addr, ip, sizeof(ip));
        char lb[700];
        snprintf(lb, sizeof(lb), u8"文件下载: %s  %s", ip, fileNameUtf8.c_str());
        BqLog_Write(lb);
    }

    std::string ext  = GetFileExt(fileName);
    std::string mime = GetMimeType(ext);

    // 构造 Content-Disposition: 兼容写法
    //   filename="ascii_fallback" 用于老浏览器
    //   filename*=UTF-8''url_encoded  现代浏览器优先识别(RFC 5987)
    std::string disp;
    if (inlineMode) {
        disp = "Content-Disposition: inline; filename=\"" +
               fileNameUrlEnc + "\"; filename*=UTF-8''" +
               fileNameUrlEnc + "\r\n";
    } else {
        disp = "Content-Disposition: attachment; filename=\"" +
                       fileNameUrlEnc + "\"; filename*=UTF-8''" +
                       fileNameUrlEnc + "\r\n";
    }

    // 发送 HTTP 响应头(用 string 拼接避免 snprintf 缓冲区溢出)
    std::string hdr;
    char statusLine[256];
    if (partial) {
        snprintf(statusLine, sizeof(statusLine),
            "HTTP/1.1 206 Partial Content\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %lld\r\n"
            "Content-Range: bytes %lld-%lld/%lld\r\n",
            mime.c_str(), contentLength,
            rangeStart, rangeEnd, fileSize.QuadPart);
    } else {
        snprintf(statusLine, sizeof(statusLine),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %lld\r\n",
            mime.c_str(), contentLength);
    }
    hdr = statusLine + disp +
          "Accept-Ranges: bytes\r\n"
          "Connection: close\r\n"
          "\r\n";

    if (!SocketSendAll(client, hdr.c_str(), (int)hdr.size())) {
        CloseHandle(hFile);
        return -1;
    }

    // 移动文件指针到 rangeStart
    LARGE_INTEGER movePos = {};
    movePos.QuadPart = rangeStart;
    if (!SetFilePointerEx(hFile, movePos, NULL, FILE_BEGIN)) {
        CloseHandle(hFile);
        return -1;
    }

    // 分块读取并发送(64KB 缓冲)
    const int BUF_SIZE = 65536;
    char* buf = (char*)malloc(BUF_SIZE);
    if (!buf) {
        CloseHandle(hFile);
        return -1;
    }

    long long remaining = contentLength;
    bool ok = true;

    while (remaining > 0) {
        DWORD toRead = (remaining > BUF_SIZE) ? BUF_SIZE : (DWORD)remaining;
        DWORD read = 0;
        if (!ReadFile(hFile, buf, toRead, &read, NULL) || read == 0) {
            ok = false;
            break;
        }
        if (!SocketSendAll(client, buf, (int)read)) {
            ok = false;
            break;
        }
        remaining -= read;
    }

    free(buf);
    CloseHandle(hFile);
    return ok ? 0 : -1;
}

//=====================================================================
// 【接口3】ApiUploadInit - 分片上传初始化
//   校验文件大小是否超出 50GB 硬编码上限, 生成上传会话ID,
//   在临时目录下创建会话子目录用于存放分片文件
//   返回 JSON: {"success":true,"uploadId":"xxx","chunkSize":nnn}
//=====================================================================
extern "C" __declspec(dllexport) int ApiUploadInit(
    const char* dirPath,       // 目标保存目录 (UTF-8)
    const char* fileName,      // 文件名 (UTF-8)
    long long fileSize,        // 文件总大小(字节)
    int chunkSize,             // 单分片大小(字节)
    const char* tempDir,       // 临时分片根目录 (UTF-8)
    char* outJson, int outJsonSize)
{
    // 参数校验
    if (!dirPath || !dirPath[0] || !fileName || !fileName[0] ||
        !tempDir || !tempDir[0] || !outJson || outJsonSize < 128) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}");
    }
    //FIX: 路径遍历防护, 拒绝包含 ".." 的目录路径或文件名
    if (!IsPathSafe(dirPath) || !IsPathSafe(fileName)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe8\xb7\xaf\xe5\xbe\x84\xe5\x8c\x85\xe5\x90\xab\xe9\x9d\x9e\xe6\xb3\x95\xe5\xad\x97\xe7\xac\xa6\"}");
    }
    //FIX: 文件名校验, 拒绝包含路径分隔符的文件名(防止写入子目录)
    if (strchr(fileName, '\\') || strchr(fileName, '/') || strchr(fileName, ':')) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x96\x87\xe4\xbb\xb6\xe5\x90\x8d\xe5\x8c\x85\xe5\x90\xab\xe9\x9d\x9e\xe6\xb3\x95\xe5\xad\x97\xe7\xac\xa6\"}");
    }
    if (fileSize <= 0) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xa7\xe5\xb0\x8f\xe6\x97\xa0\xe6\x95\x88\"}");
    }
    // 【硬编码限制】单文件绝对上限 50GB, 超出直接拒绝
    if (fileSize > MAX_UPLOAD_FILE_SIZE) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x96\x87\xe4\xbb\xb6\xe8\xb6\x85\xe5\x87\xba\xe6\x9c\x80\xe5\xa4\xa7\xe4\xb8\x8a\xe4\xbc\xa0\xe9\x99\x90\xe5\x88\xb6\x20\x35\x30\x47\x42\"}");
    }
    if (chunkSize <= 0) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x88\x86\xe7\x89\x87\xe5\xa4\xa7\xe5\xb0\x8f\xe6\x97\xa0\xe6\x95\x88\"}");
    }

    // 检查目标目录存在
    std::string dirPathGbk = Utf8ToGbk(dirPath);
    DWORD attr = GetFileAttributesA(dirPathGbk.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe7\x9b\xae\xe6\xa0\x87\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8\"}");
    }

    // 【断点续传】按 目录+文件名+大小+分片大小 生成确定性 uploadId, 同文件重传命中同一会话
    std::string uploadId = MakeResumeUploadId(dirPath, fileName, fileSize, chunkSize);

    // 【多文件批量上传】检查当前活跃上传会话数是否超限, 并登记/刷新本会话
    //   重复 uploadId(断点续传)只刷新活动时间, 不重复计数
    BqUploadCsEnsure();
    EnterCriticalSection(&g_bqUploadCs);
    BqUploadSessionsPurgeExpired();
    if (g_bqUploadSessions.find(uploadId) == g_bqUploadSessions.end()) {
        if ((int)g_bqUploadSessions.size() >= g_bqMaxUploadFiles) {
            LeaveCriticalSection(&g_bqUploadCs);
            return snprintf(outJson, outJsonSize,
                "{\"error\":\"\xe5\xb7\xb2\xe8\xbe\xbe\xe5\x88\xb0\xe5\x8d\x95\xe6\xac\xa1\xe6\x9c\x80\xe5\xa4\xa7\xe4\xb8\x8a\xe4\xbc\xa0\xe6\x96\x87\xe4\xbb\xb6\xe6\x95\xb0\xe9\x99\x90\xe5\x88\xb6\"}");
        }
        g_bqUploadSessions[uploadId] = GetTickCount64();
    } else {
        g_bqUploadSessions[uploadId] = GetTickCount64();
    }
    LeaveCriticalSection(&g_bqUploadCs);

    // 临时分片目录: tempDir/uploadId/
    std::string tempDirGbk = Utf8ToGbk(tempDir);
    std::string sessionDir = tempDirGbk + "\\" + uploadId;

    if (!CreateDirRecursiveA(sessionDir)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x97\xa0\xe6\xb3\x95\xe5\x88\x9b\xe5\xbb\xba\xe4\xb8\xb4\xe6\x97\xb6\xe7\x9b\xae\xe5\xbd\x95\"}");
    }

    // [Upload queue] 登记本文件到上传队列(排队中)
    BqUploadQueueAddItem(uploadId.c_str(), fileName, fileSize, chunkSize);

    // 扫描已上传完成的分片, 返回给前端跳过
    std::string uploaded = ScanUploadedChunks(sessionDir);

    // [Upload queue] 若该文件正处于后端合并中(如网页刷新/重进/再次选择同一文件),
    //   返回 merging=true, 前端不再重复上传分片/触发合并, 引导查看 /Uploadqueue
    if (BqUploadQueueQueryStatus(uploadId.c_str()) == 2) {
        return snprintf(outJson, outJsonSize,
            "{\"success\":true,\"merging\":true,\"uploadId\":\"%s\",\"chunkSize\":%d,\"uploadedChunks\":%s}",
            uploadId.c_str(), chunkSize, uploaded.c_str());
    }
    // 返回 uploadId、chunkSize 和已完成分片列表
    return snprintf(outJson, outJsonSize,
        "{\"success\":true,\"uploadId\":\"%s\",\"chunkSize\":%d,\"uploadedChunks\":%s}",
        uploadId.c_str(), chunkSize, uploaded.c_str());
}

//=====================================================================
// 【接口4】ApiUploadChunk - 上传单个分片
//   接收单片二进制数据写入临时分片文件, 写入时执行限速休眠
//   返回 JSON: {"success":true,"chunkIndex":N,"size":nnn}
//=====================================================================
extern "C" __declspec(dllexport) int ApiUploadChunk(
    const char* tempDir,       // 临时分片根目录 (UTF-8)
    const char* uploadId,      // 上传会话ID
    int chunkIndex,            // 分片序号(从 0 开始)
    const char* chunkData,     // 分片二进制数据
    int chunkDataSize,         // 分片数据大小(字节)
    int uploadLimitKb,         // 上传限速 KB/s, 0 = 不限速
    char* outJson, int outJsonSize)
{
    if (!tempDir || !tempDir[0] || !uploadId || !uploadId[0] ||
        !chunkData || chunkDataSize <= 0 ||
        !outJson || outJsonSize < 64) {
        if (outJson && outJsonSize >= 64)
            return snprintf(outJson, outJsonSize,
                "{\"error\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}");
        return -1;
    }
    //FIX: 路径遍历防护, uploadId 不应包含路径分隔符或 ".."
    if (!IsPathSafe(uploadId) || strchr(uploadId, '\\') || strchr(uploadId, '/')) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe4\xb8\x8a\xe4\xbc\xa0\xe4\xbc\x9a\xe8\xaf\x9dID\xe9\x9d\x9e\xe6\xb3\x95\"}");
    }
    if (chunkIndex < 0) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x88\x86\xe7\x89\x87\xe5\xba\x8f\xe5\x8f\xb7\xe8\xb6\x85\xe5\x87\xba\xe8\x8c\x83\xe5\x9b\xb4\"}");
    }
    //FIX: 分片序号上限校验, 与 chunk_%06d 文件名格式匹配
    if (chunkIndex > MAX_CHUNK_INDEX) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x88\x86\xe7\x89\x87\xe5\xba\x8f\xe5\x8f\xb7\xe8\xb6\x85\xe5\x87\xba\xe6\x9c\x80\xe5\xa4\xa7\xe5\x80\xbc\"}");
    }

    // 检查上传会话目录是否存在
    std::string tempDirGbk = Utf8ToGbk(tempDir);
    std::string sessionDir = tempDirGbk + "\\" + uploadId;
    DWORD attr = GetFileAttributesA(sessionDir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe4\xb8\x8a\xe4\xbc\xa0\xe4\xbc\x9a\xe8\xaf\x9d\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8\xe6\x88\x96\xe5\xb7\xb2\xe8\xb6\x85\xe6\x97\xb6\"}");
    }

    // 构造分片文件路径
    std::string chunkPath = MakeChunkPath(sessionDir, chunkIndex);

    // 创建分片文件
    HANDLE hFile = CreateFileA(chunkPath.c_str(), GENERIC_WRITE, 0, NULL,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x97\xa0\xe6\xb3\x95\xe5\x88\x9b\xe5\xbb\xba\xe5\x88\x86\xe7\x89\x87\xe6\x96\x87\xe4\xbb\xb6\"}");
    }

    // 分块写入 + 限速
    int written = 0;
    bool ok = true;
    ULONGLONG startTick = GetTickCount64();
    const int CHUNK = 65536;

    while (written < chunkDataSize) {
        int toWrite = chunkDataSize - written;
        if (toWrite > CHUNK) toWrite = CHUNK;

        DWORD bytesWritten = 0;
        if (!WriteFile(hFile, chunkData + written, toWrite, &bytesWritten, NULL)) {
            ok = false;
            break;
        }
        written += (int)bytesWritten;

        // 限速: uploadLimitKb > 0 时控制写入速度
        if (uploadLimitKb > 0 && written < chunkDataSize) {
            int bytesPerSec = uploadLimitKb * 1024;
            if (bytesPerSec > 0) {
                int expectedMs = (written * 1000) / bytesPerSec;
                int elapsed = (int)(GetTickCount64() - startTick);
                if (expectedMs > elapsed && expectedMs - elapsed < 10000) {
                    Sleep(expectedMs - elapsed);
                }
            }
        }
    }

    CloseHandle(hFile);

    if (!ok) {
        // 上传失败, 清理该分片文件
        DeleteFileA(chunkPath.c_str());
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x86\x99\xe5\x85\xa5\xe5\x88\x86\xe7\x89\x87\xe5\xa4\xb1\xe8\xb4\xa5\"}");
    }

    // [Multi-file upload] refresh session last-active time on success
    BqUploadCsEnsure();
    EnterCriticalSection(&g_bqUploadCs);
    {
        auto it = g_bqUploadSessions.find(uploadId);
        if (it != g_bqUploadSessions.end()) it->second = GetTickCount64();
    }
    LeaveCriticalSection(&g_bqUploadCs);

    // [Upload queue] 更新实时进度(上传中)
    BqUploadQueueUpdateItem(uploadId, written, chunkIndex + 1, 1);

    return snprintf(outJson, outJsonSize,
        "{\"success\":true,\"chunkIndex\":%d,\"size\":%d}", chunkIndex, written);
}

//=====================================================================
// 【接口5】ApiUploadMerge - 合并分片
//   将所有分片按序号拼接成完整目标文件, 完成后清理临时分片
//   返回 JSON: {"success":true,"name":"xxx","size":nnn}
//=====================================================================
extern "C" __declspec(dllexport) int ApiUploadMerge(
    const char* dirPath,       // 目标保存目录 (UTF-8)
    const char* fileName,      // 文件名 (UTF-8)
    const char* tempDir,       // 临时分片根目录 (UTF-8)
    const char* uploadId,      // 上传会话ID
    int totalChunks,           // 总分片数
    long long expectedSize,    // 期望文件总大小
    char* outJson, int outJsonSize)
{
    if (!dirPath || !dirPath[0] || !fileName || !fileName[0] ||
        !tempDir || !tempDir[0] || !uploadId || !uploadId[0] ||
        totalChunks <= 0 || expectedSize <= 0 ||
        !outJson || outJsonSize < 128) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}");
    }
    //FIX: 路径遍历防护
    if (!IsPathSafe(dirPath) || !IsPathSafe(fileName) || !IsPathSafe(uploadId)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe8\xb7\xaf\xe5\xbe\x84\xe5\x8c\x85\xe5\x90\xab\xe9\x9d\x9e\xe6\xb3\x95\xe5\xad\x97\xe7\xac\xa6\"}");
    }
    //FIX: 文件名校验, 拒绝包含路径分隔符的文件名
    if (strchr(fileName, '\\') || strchr(fileName, '/') || strchr(fileName, ':')) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x96\x87\xe4\xbb\xb6\xe5\x90\x8d\xe5\x8c\x85\xe5\x90\xab\xe9\x9d\x9e\xe6\xb3\x95\xe5\xad\x97\xe7\xac\xa6\"}");
    }
    //FIX: uploadId 不应包含路径分隔符
    if (strchr(uploadId, '\\') || strchr(uploadId, '/')) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe4\xb8\x8a\xe4\xbc\xa0\xe4\xbc\x9a\xe8\xaf\x9dID\xe9\x9d\x9e\xe6\xb3\x95\"}");
    }
    //FIX: 分片总数上限校验, 防止恶意超大值导致循环卡死
    if (totalChunks > MAX_CHUNK_INDEX + 1) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x88\x86\xe7\x89\x87\xe6\x80\xbb\xe6\x95\xb0\xe8\xb6\x85\xe5\x87\xba\xe6\x9c\x80\xe5\xa4\xa7\xe5\x80\xbc\"}");
    }
    // 硬编码上限二次校验
    if (expectedSize > MAX_UPLOAD_FILE_SIZE) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xa7\xe5\xb0\x8f\xe8\xb6\x85\xe5\x87\xba\xe7\xa1\xac\xe7\xbc\x96\xe7\xa0\x81\xe9\x99\x90\xe5\x88\xb6\"}");
    }

    std::string tempDirGbk  = Utf8ToGbk(tempDir);
    std::string dirPathGbk  = Utf8ToGbk(dirPath);
    std::string fileNameGbk = Utf8ToGbk(fileName);
    std::string sessionDir  = tempDirGbk + "\\" + uploadId;

    // 检查会话目录
    DWORD attr = GetFileAttributesA(sessionDir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe4\xb8\x8a\xe4\xbc\xa0\xe4\xbc\x9a\xe8\xaf\x9d\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8\"}");
    }

    // 检查目标目录
    attr = GetFileAttributesA(dirPathGbk.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        RemoveDirRecursiveA(sessionDir); // 清理临时目录
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe7\x9b\xae\xe6\xa0\x87\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8\"}");
    }

    // 构造目标文件完整路径
    std::string savePath = dirPathGbk;
    char saveLast = savePath.empty() ? '\\' : savePath.back();
    if (saveLast != '\\' && saveLast != '/') savePath += "\\";
    savePath += fileNameGbk;

    // 创建目标文件
    HANDLE hTarget = CreateFileA(savePath.c_str(), GENERIC_WRITE, 0, NULL,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hTarget == INVALID_HANDLE_VALUE) {
        RemoveDirRecursiveA(sessionDir);
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe6\x97\xa0\xe6\xb3\x95\xe5\x88\x9b\xe5\xbb\xba\xe7\x9b\xae\xe6\xa0\x87\xe6\x96\x87\xe4\xbb\xb6\"}");
    }

    // [Upload queue] 标记为合并中
    BqUploadQueueUpdateItem(uploadId, 0, 0, 2);

    // 分配合并缓冲区(默认 1MB)
    const int MERGE_BUF = 1024 * 1024;
    char* mergeBuf = (char*)malloc(MERGE_BUF);
    if (!mergeBuf) {
        CloseHandle(hTarget);
        DeleteFileA(savePath.c_str());
        RemoveDirRecursiveA(sessionDir);
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x86\x85\xe5\xad\x98\xe5\x88\x86\xe9\x85\x8d\xe5\xa4\xb1\xe8\xb4\xa5\"}");
    }

    // 按序号逐个读取分片并追加写入目标文件
    long long totalWritten = 0;
    bool mergeOk = true;
    int failedChunk = -1;

    for (int i = 0; i < totalChunks; i++) {
        std::string chunkPath = MakeChunkPath(sessionDir, i);
        HANDLE hChunk = CreateFileA(chunkPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hChunk == INVALID_HANDLE_VALUE) {
            mergeOk = false;
            failedChunk = i;
            break;
        }

        // 逐个块读取分片并写入目标
        while (true) {
            DWORD read = 0;
            if (!ReadFile(hChunk, mergeBuf, MERGE_BUF, &read, NULL) || read == 0)
                break;
            DWORD written = 0;
            if (!WriteFile(hTarget, mergeBuf, read, &written, NULL) || written != read) {
                mergeOk = false;
                failedChunk = i;
                break;
            }
            totalWritten += written;
        }

        CloseHandle(hChunk);

        // 合并成功后立即删除已处理的分片, 节约磁盘空间
        if (mergeOk) {
            DeleteFileA(chunkPath.c_str());
        } else {
            break;
        }

        // [Upload queue] 合并进度上报(合并中 status=2, uploadedBytes=已合并绝对字节, currentChunk=当前合并分片)
        BqUploadQueueUpdateItem(uploadId, totalWritten, i + 1, 2);
    }

    free(mergeBuf);
    CloseHandle(hTarget);

    if (!mergeOk) {
        // 合并失败, 清理未完成目标文件和临时目录
        DeleteFileA(savePath.c_str());
        RemoveDirRecursiveA(sessionDir);
        // [Multi-file upload] remove failed session record
        BqUploadCsEnsure();
        EnterCriticalSection(&g_bqUploadCs);
        g_bqUploadSessions.erase(uploadId);
        LeaveCriticalSection(&g_bqUploadCs);
        // [Upload queue] 标记失败
        BqUploadQueueRemoveItem(uploadId, 4);
        if (failedChunk >= 0) {
            return snprintf(outJson, outJsonSize,
                "{\"error\":\"\xe5\x90\x88\xe5\xb9\xb6\xe5\xa4\xb1\xe8\xb4\xa5\x2c\x20\xe5\xa4\xb1\xe8\xb4\xa5\xe5\x9c\xa8\xe7\xac\xac\x20%d\x20\xe7\x89\x87\"}",
                failedChunk);
        }
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x90\x88\xe5\xb9\xb6\xe5\xa4\xb1\xe8\xb4\xa5\"}");
    }

    // 合并完成, 清理临时会话目录
    RemoveDirRecursiveA(sessionDir);

    // [Multi-file upload] remove completed session record
    BqUploadCsEnsure();
    EnterCriticalSection(&g_bqUploadCs);
    g_bqUploadSessions.erase(uploadId);
    LeaveCriticalSection(&g_bqUploadCs);
    // [Upload queue] 标记完成
    BqUploadQueueRemoveItem(uploadId, 3);

    return snprintf(outJson, outJsonSize,
        "{\"success\":true,\"name\":\"%s\",\"size\":%lld}",
        JsonEscape(fileName).c_str(), totalWritten);
}

//=====================================================================
// 【接口6】ApiUploadCancel - 取消上传
//   前端"取消"时调用: 移除会话记录 + 删除临时分片目录 + 队列标记"已取消"
//   返回 JSON: {"success":true}
//=====================================================================
extern "C" __declspec(dllexport) int ApiUploadCancel(
    const char* tempDir,       // 临时分片根目录 (UTF-8)
    const char* uploadId,      // 上传会话ID
    char* outJson, int outJsonSize)
{
    if (!tempDir || !tempDir[0] || !uploadId || !uploadId[0] ||
        !outJson || outJsonSize < 64) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88\"}");
    }
    //FIX: 路径遍历防护
    if (!IsPathSafe(uploadId) || strchr(uploadId, '\\') || strchr(uploadId, '/')) {
        return snprintf(outJson, outJsonSize,
            "{\"error\":\"\xe4\xb8\x8a\xe4\xbc\xa0\xe4\xbc\x9a\xe8\xaf\x9dID\xe6\x97\xa0\xe6\x95\x88\"}");
    }
    // 删除临时分片目录
    std::string tempDirGbk = Utf8ToGbk(tempDir);
    std::string sessionDir = tempDirGbk + "\\" + uploadId;
    RemoveDirRecursiveA(sessionDir);
    // 移除会话记录
    BqUploadCsEnsure();
    EnterCriticalSection(&g_bqUploadCs);
    g_bqUploadSessions.erase(uploadId);
    LeaveCriticalSection(&g_bqUploadCs);
    // [Upload queue] 队列标记为"已取消"
    BqUploadQueueRemoveItem(uploadId, 5);
    return snprintf(outJson, outJsonSize, "{\"success\":true}");
}

//=====================================================================
// DLL 入口
//=====================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    (void)hModule;
    (void)reason;
    (void)lpReserved;
    return TRUE;
}
//=====================================================================
// 删除保护: 防止误删宿主程序与运行库组件
//   【唯一配置区】../Shared/BaiqinProtectedFiles.h 的 BAIQIN_PROTECTED_FILE_NAMES
//   （相对本工程目录，随源码整体迁移，不含任何绝对路径）
//   只写纯文件名(不写路径/通配符), 一行一项, 比对时大小写不敏感、整串精确匹配
//   单文件删除: 文件名命中名单 -> 拒绝(返回 protected:true)
//   文件夹删除/清空: 跳过命中文件(计入 blocked), 其余文件照常删除
//     —— 目录仅因残留受保护文件而删不掉时, 仍返回成功, 由 blocked 计数体现
//   无关文件不受影响 —— 不采取一刀切
//   改完名单后: 重新编译 FileApi.dll(Release|x64) + 重启 LANFileShareSvc 才生效;
//   运行期可用 GET /api/protect/list 核对当前生效项数与指纹
//=====================================================================
static bool BqNameEqNoCase(const wchar_t* name, const wchar_t* entry, size_t len) {
    size_t i = 0;
    for (; i < len; ++i) {
        if (!name[i]) return false;
        wchar_t ca = name[i], cb = entry[i];
        if (ca >= L'a' && ca <= L'z') ca -= 32;
        if (cb >= L'a' && cb <= L'z') cb -= 32;
        if (ca != cb) return false;
    }
    return name[i] == L'\0';
}

// 文件名(仅文件名, 大小写不敏感)是否命中过滤名单(FileApi.h 每行一个)
static bool BqIsProtectedName(const wchar_t* name) {
    size_t n = sizeof(BAIQIN_PROTECTED_FILE_NAMES) / sizeof(BAIQIN_PROTECTED_FILE_NAMES[0]);
    for (size_t i = 0; i < n; ++i) {
        const wchar_t* entry = BAIQIN_PROTECTED_FILE_NAMES[i];
        size_t len = 0;
        while (entry[len]) ++len;
        if (len > 0 && BqNameEqNoCase(name, entry, len)) return true;
    }
    return false;
}


// 删除前清除 只读/系统/隐藏 属性(深度隐藏 +s+h 常同时带 +r, 不清属性 DeleteFileW 会拒绝)
// 使 🚯 清空/递归删除能把隐藏与深隐藏文件一并删除; 名单内文件仍跳过, 不受影响
static void BqMakeDeletableW(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) {
        SetFileAttributesW(path.c_str(), a & ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN));
    }
}

//=====================================================================
// 【接口】ApiDelete - 永久删除文件/文件夹(跳过回收站)
//   入参: path 为 UTF-8 绝对路径(与 ApiList/ApiSearch 返回的 path 一致)
//   返回: {"ok":true} 或 {"ok":false,"err":"中文原因"}
//   安全: 仅接受绝对路径; GetFullPathNameW 规范化; 拒绝盘符根目录与 .. 段
//   删除: 直接 DeleteFileW/RemoveDirectoryW, 不进回收站, 不弹任何对话框
//=====================================================================
static BOOL DeleteDirRecursiveW(const std::wstring& dir, int* pBlocked) {
    // 本层子树内受保护跳过的累计(递归时逐层上提, 用于区分"受保护残留"与"真实删除失败")
    int subBlocked = 0;
    std::wstring pattern = dir;
    if (pattern.empty() || (pattern.back() != L'\\' && pattern.back() != L'/'))
        pattern += L'\\';
    pattern += L'*';
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE)
        return RemoveDirectoryW(dir.c_str());
    BOOL ok = TRUE;
    do {
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'\0') continue;
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0') continue;
        std::wstring child = dir;
        if (child.empty() || (child.back() != L'\\' && child.back() != L'/'))
            child += L'\\';
        child += fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!DeleteDirRecursiveW(child, &subBlocked)) ok = FALSE;
        } else {
            if (BqIsProtectedName(fd.cFileName)) { ++subBlocked; continue; }
            BqMakeDeletableW(child);
            if (!DeleteFileW(child.c_str())) ok = FALSE;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    if (pBlocked) *pBlocked += subBlocked;
    // 目录本身: 若仅因受保护文件残留导致非空, 不视为失败(无关文件已全部删除); 其余失败如实上报
    if (ok) {
        BqMakeDeletableW(dir);
        if (!RemoveDirectoryW(dir.c_str())) {
            DWORD e = GetLastError();
            if (!(e == ERROR_DIR_NOT_EMPTY && subBlocked > 0)) ok = FALSE;
        }
    }
    return ok;
}

extern "C" __declspec(dllexport) int ApiDelete(const char* path, char* outJson, int outJsonSize)
{
    if (!path || !path[0] || !outJson || outJsonSize < 64) return -1;
    // 1) 仅接受绝对路径(盘符开头), 拒绝相对路径
    if (!((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) || path[1] != ':') {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
    }
    // 2) 拒绝路径中的 .. 段(防穿越; 前端正常操作不会产生)
    for (const char* q = path; *q; ++q) {
        if (q[0] == '.' && q[1] == '.') {
            char prev = (q == path) ? '\\' : q[-1];
            if (prev == '\\' || prev == '/') {
                return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
            }
        }
    }
    // 3) UTF-8 -> wide
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
    }
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &wpath[0], wlen);

    // 4) 规范化(解析 .\ ..\ 与混合分隔符)
    wchar_t canonBuf[MAX_PATH * 2];
    DWORD clen = GetFullPathNameW(wpath.c_str(), MAX_PATH * 2, canonBuf, NULL);
    if (clen == 0 || clen >= MAX_PATH * 2) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
    }
    std::wstring canon(canonBuf, clen);
    while (canon.size() > 3 && (canon.back() == L'\\' || canon.back() == L'/'))
        canon.pop_back();

    // 5) 禁止删除盘符根目录 (C:\ 等)
    if (canon.size() == 3 && canon[1] == L':' && (canon[2] == L'\\' || canon[2] == L'/')) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe6\xa0\xb9\xe7\x9b\xae\xe5\xbd\x95\xe4\xb8\x8d\xe8\x83\xbd\xe5\x88\xa0\xe9\x99\xa4");
    }

    // 6) 执行删除: 文件 DeleteFileW / 文件夹递归 RemoveDirectoryW
    DWORD attr = GetFileAttributesW(canon.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe6\x96\x87\xe4\xbb\xb6\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8");
    }
    // 6.5) 删除保护: 文件命中 FileApi.h 名单 -> 拒绝; 文件夹递归时名单内文件跳过不删, 其余照删
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        size_t pp = canon.find_last_of(L"\\/");
        const wchar_t* nm = (pp == std::wstring::npos) ? canon.c_str() : canon.c_str() + pp + 1;
        if (BqIsProtectedName(nm)) {
            return snprintf(outJson, outJsonSize, "{\"ok\":false,\"protected\":true,\"err\":\"%s\"}",
                            "\xe5\x8f\x97\xe4\xbf\x9d\xe6\x8a\xa4\xe6\x96\x87\xe4\xbb\xb6\xef\xbc\x8c\xe7\xa6\x81\xe6\xad\xa2\xe5\x88\xa0\xe9\x99\xa4");
        }
    }
    BOOL ok = FALSE;
    int nBlocked = 0;
    if (attr & FILE_ATTRIBUTE_DIRECTORY)
        ok = DeleteDirRecursiveW(canon, &nBlocked);
    else
        ok = DeleteFileW(canon.c_str());

    if (ok) {
        return snprintf(outJson, outJsonSize, "{\"ok\":true,\"blocked\":%d}", nBlocked);
    }
    DWORD err = GetLastError();
    const char* msg;
    switch (err) {
        case ERROR_ACCESS_DENIED:     msg = "\xe6\x8b\x92\xe7\xbb\x9d\xe8\xae\xbf\xe9\x97\xae"; break;
        case ERROR_FILE_NOT_FOUND:    msg = "\xe6\x96\x87\xe4\xbb\xb6\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8"; break;
        case ERROR_SHARING_VIOLATION: msg = "\xe6\x96\x87\xe4\xbb\xb6\xe8\xa2\xab\xe5\x8d\xa0\xe7\x94\xa8"; break;
        case ERROR_DIR_NOT_EMPTY:     msg = "\xe7\x9b\xae\xe5\xbd\x95\xe9\x9d\x9e\xe7\xa9\xba"; break;
        default:
            return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s(%lu)\"}",
                            "\xe5\x88\xa0\xe9\x99\xa4\xe5\xa4\xb1\xe8\xb4\xa5\x28\xe9\x94\x99\xe8\xaf\xaf\xe7\xa0\x81", (unsigned long)err);
    }
    return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", msg);
}
//=====================================================================
// 【接口】ApiOpen - 打开文件或文件夹(文件用默认程序, 文件夹用资源管理器)
//   入参: path 为 UTF-8 绝对路径(与 ApiList/ApiSearch 返回的 path 一致)
//   返回: {"ok":true} 或 {"ok":false,"err":"中文原因"}
//   安全: 仅接受绝对路径; GetFullPathNameW 规范化; 拒绝盘符根目录与 .. 段
//=====================================================================
extern "C" __declspec(dllexport) int ApiOpen(const char* path, char* outJson, int outJsonSize)
{
    if (!path || !path[0] || !outJson || outJsonSize < 64) return -1;
    // 1) 仅接受绝对路径(盘符开头), 拒绝相对路径
    if (!((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) || path[1] != ':') {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
    }
    // 2) 拒绝路径中的 .. 段(防穿越)
    for (const char* q = path; *q; ++q) {
        if (q[0] == '.' && q[1] == '.') {
            char prev = (q == path) ? '\\' : q[-1];
            if (prev == '\\' || prev == '/') {
                return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
            }
        }
    }
    // 3) UTF-8 -> wide
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
    }
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &wpath[0], wlen);
    // 4) 规范化(解析 .\ ..\ 与混合分隔符)
    wchar_t canonBuf[MAX_PATH * 2];
    DWORD clen = GetFullPathNameW(wpath.c_str(), MAX_PATH * 2, canonBuf, NULL);
    if (clen == 0 || clen >= MAX_PATH * 2) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
    }
    std::wstring canon(canonBuf, clen);
    while (canon.size() > 3 && (canon.back() == L'\\' || canon.back() == L'/'))
        canon.pop_back();
    // 5) 存在性检查
    DWORD attr = GetFileAttributesW(canon.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe6\x96\x87\xe4\xbb\xb6\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8");
    }
    // 6) 打开: 文件用系统默认程序, 文件夹用资源管理器
    HINSTANCE h = ShellExecuteW(NULL, L"open", canon.c_str(), NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)h > 32) {
        return snprintf(outJson, outJsonSize, "{\"ok\":true}");
    }
    return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s(%lu)\"}",
                    "\xe6\x89\x93\xe5\xbc\x80\xe5\xa4\xb1\xe8\xb4\xa5", (unsigned long)(INT_PTR)h);
}


//=====================================================================
// 【接口】ApiClearFolder - 一键清空文件夹(删除其中所有文件与子文件夹, 保留文件夹本身)
//   入参: path 为 UTF-8 绝对路径(与 ApiList/ApiSearch 返回的 path 一致)
//   返回: {"ok":true} 或 {"ok":false,"err":"中文原因"}
//   安全: 仅接受绝对路径; GetFullPathNameW 规范化; 拒绝盘符根目录与 .. 段
//   删除: 枚举子项逐个 DeleteFileW / 递归删除子文件夹, 不进回收站, 不弹任何对话框
//=====================================================================
static BOOL ClearDirContentsW(const std::wstring& dir, DWORD* perr, int* pDeleted, int* pFailed, int* pBlocked) {
    std::wstring pattern = dir;
    if (pattern.empty() || (pattern.back() != L'\\' && pattern.back() != L'/'))
        pattern += L'\\';
    pattern += L'*';
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        return (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND); // 空目录视为成功
    }
    BOOL ok = TRUE;
    do {
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'\0') continue;
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0') continue;
        std::wstring child = dir;
        if (child.empty() || (child.back() != L'\\' && child.back() != L'/'))
            child += L'\\';
        child += fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (DeleteDirRecursiveW(child, pBlocked)) { if (pDeleted) ++*pDeleted; }
            else { ok = FALSE; if (pFailed) ++*pFailed; if (perr) *perr = GetLastError(); }
        } else {
            if (BqIsProtectedName(fd.cFileName)) { if (pBlocked) ++*pBlocked; continue; }
            BqMakeDeletableW(child);
            if (DeleteFileW(child.c_str())) { if (pDeleted) ++*pDeleted; }
            else { ok = FALSE; if (pFailed) ++*pFailed; if (perr) *perr = GetLastError(); }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return ok;
}

extern "C" __declspec(dllexport) int ApiClearFolder(const char* path, char* outJson, int outJsonSize)
{
    if (!path || !path[0] || !outJson || outJsonSize < 64) return -1;
    // 1) 仅接受绝对路径(盘符开头), 拒绝相对路径
    if (!((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) || path[1] != ':') {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xE8\xB7\xAF\xE5\xBE\x84\xE6\x97\xA0\xE6\x95\x88");
    }
    // 2) 拒绝路径中的 .. 段(防穿越; 前端正常操作不会产生)
    for (const char* q = path; *q; ++q) {
        if (q[0] == '.' && q[1] == '.') {
            char prev = (q == path) ? '\\' : q[-1];
            if (prev == '\\' || prev == '/') {
                return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xE8\xB7\xAF\xE5\xBE\x84\xE6\x97\xA0\xE6\x95\x88");
            }
        }
    }
    // 3) UTF-8 -> wide
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xE5\x8F\x82\xE6\x95\xB0\xE6\x97\xA0\xE6\x95\x88");
    }
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &wpath[0], wlen);

    // 4) 规范化(解析 .\ ..\ 与混合分隔符)
    wchar_t canonBuf[MAX_PATH * 2];
    DWORD clen = GetFullPathNameW(wpath.c_str(), MAX_PATH * 2, canonBuf, NULL);
    if (clen == 0 || clen >= MAX_PATH * 2) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xE8\xB7\xAF\xE5\xBE\x84\xE6\x97\xA0\xE6\x95\x88");
    }
    std::wstring canon(canonBuf, clen);
    while (canon.size() > 3 && (canon.back() == L'\\' || canon.back() == L'/'))
        canon.pop_back();

    // 5) 禁止清空盘符根目录 (C:\ 等)
    if (canon.size() == 3 && canon[1] == L':' && (canon[2] == L'\\' || canon[2] == L'/')) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xE6\xA0\xB9\xE7\x9B\xAE\xE5\xBD\x95\xE4\xB8\x8D\xE8\x83\xBD\xE6\xB8\x85\xE7\xA9\xBA");
    }

    // 6) 目标必须是文件夹
    DWORD attr = GetFileAttributesW(canon.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xE6\x96\x87\xE4\xBB\xB6\xE4\xB8\x8D\xE5\xAD\x98\xE5\x9C\xA8");
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xE8\xAF\xA5\xE8\xB7\xAF\xE5\xBE\x84\xE4\xB8\x8D\xE6\x98\xAF\xE6\x96\x87\xE4\xBB\xB6\xE5\xA4\xB9");
    }

    // 7) 清空: 删除子项, 保留文件夹本身; 名单内文件跳过不删, 其余照删
    DWORD lastErr = ERROR_SUCCESS;
    int  nDeleted = 0, nFailed = 0, nBlocked = 0;
    BOOL ok = ClearDirContentsW(canon, &lastErr, &nDeleted, &nFailed, &nBlocked);
    // 执行完成(全部成功/部分成功/全部失败/受保护跳过): 返回计数供前端气泡展示(成功X个/失败Y个/受保护跳过Z个)
    if (ok || nDeleted > 0 || nFailed > 0 || nBlocked > 0) {
        return snprintf(outJson, outJsonSize, "{\"ok\":true,\"deleted\":%d,\"failed\":%d,\"blocked\":%d}", nDeleted, nFailed, nBlocked);
    }
    // 枚举失败且零计数(如拒绝访问): 落入错误映射
    DWORD err = (lastErr != ERROR_SUCCESS) ? lastErr : GetLastError();
    const char* msg;
    switch (err) {
        case ERROR_ACCESS_DENIED:     msg = "\xE6\x8B\x92\xE7\xBB\x9D\xE8\xAE\xBF\xE9\x97\xAE"; break;
        case ERROR_FILE_NOT_FOUND:    msg = "\xE6\x96\x87\xE4\xBB\xB6\xE4\xB8\x8D\xE5\xAD\x98\xE5\x9C\xA8"; break;
        case ERROR_SHARING_VIOLATION: msg = "\xE6\x96\x87\xE4\xBB\xB6\xE8\xA2\xAB\xE5\x8D\xA0\xE7\x94\xA8"; break;
        case ERROR_DIR_NOT_EMPTY:     msg = "\xE7\x9B\xAE\xE5\xBD\x95\xE9\x9D\x9E\xE7\xA9\xBA"; break;
        default:
            return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s(%lu)\"}",
                            "\xE6\xB8\x85\xE7\xA9\xBA\xE5\xA4\xB1\xE8\xB4\xA5\x28\xE9\x94\x99\xE8\xAF\xAF\xE7\xA0\x81", (unsigned long)err);
    }
    return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", msg);
}

//=====================================================================
// 【异步删除任务】(v21) - 后端硬盘文件删除过程进度
//   背景: 原 ApiDelete/ApiClearFolder 在 HTTP 请求线程内同步递归删除,
//         大目录删除期间请求阻塞且无进度可查
//   方案: 新增删除任务表(进程内内存, CRITICAL_SECTION 保护),
//         发起删除立即返回 taskId, 独立工作线程逐项删除,
//         每处理一项更新 done/blocked/failed, 上传列表页轮询查看
//         刷新不丢: 进度全部在服务端内存, 页面刷新后重新轮询即恢复
//   删除规则与同步版完全一致: 绝对路径校验/禁根目录/禁 .. 段/
//         名单内文件跳过不删、其余无关文件正常删除
//=====================================================================
struct BqDeleteTask {
    char       taskId[96];         // 任务ID (B + 8位hex时间 + 4位seq)
    wchar_t    target[MAX_PATH*2]; // 目标绝对路径
    int        kind;               // 0=删除目标(文件或文件夹) 1=清空文件夹内容
    int        status;             // 0=排队 1=删除中 2=已完成 3=失败 4=已取消
    long long  totalItems;         // 预扫描统计(含受保护; -1=尚未扫描)
    long long  doneItems;          // 已处理条目数(成功+跳过+失败)
    int        blocked;            // 受保护文件跳过数
    int        failed;             // 删除失败数
    ULONGLONG  addTick;            // 入队时间
    ULONGLONG  lastTick;           // 最后活动时间(过期清理)
    int        seq;                // 入队序号
};
static CRITICAL_SECTION           g_bqDelCs;
static bool                       g_bqDelCsInit = false;
static std::vector<BqDeleteTask*> g_bqDelTasks;   // 指针列表(元素地址稳定, 工作线程可安全持有)
static int                        g_bqDelSeq = 0;

static void BqDelCsEnsure() {
    if (!g_bqDelCsInit) { InitializeCriticalSection(&g_bqDelCs); g_bqDelCsInit = true; }
}

static BqDeleteTask* BqDelFind(const char* taskId) {
    for (size_t i = 0; i < g_bqDelTasks.size(); ++i)
        if (strcmp(g_bqDelTasks[i]->taskId, taskId) == 0) return g_bqDelTasks[i];
    return NULL;
}

// 惰性清理: 终态(2/3/4)任务保留 60 秒供页面查看后移除
static void BqDelPurgeExpired() {
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_bqDelTasks.size(); ) {
        if (g_bqDelTasks[i]->status >= 2 && now - g_bqDelTasks[i]->lastTick > 60000ULL) {
            delete g_bqDelTasks[i];
            g_bqDelTasks.erase(g_bqDelTasks.begin() + i);
        } else {
            ++i;
        }
    }
}

// 目标显示名(UTF-8, 取路径最后一段)
static std::string BqDelTargetName(const BqDeleteTask* t) {
    std::wstring w(t->target);
    size_t p = w.find_last_of(L"\\/");
    std::wstring name = (p == std::wstring::npos) ? w : w.substr(p + 1);
    int ulen = WideCharToMultiByte(CP_UTF8, 0, name.c_str(), (int)name.size(), NULL, 0, NULL, NULL);
    if (ulen <= 0) return "";
    std::string u(ulen, '\0');
    WideCharToMultiByte(CP_UTF8, 0, name.c_str(), (int)name.size(), &u[0], ulen, NULL, NULL);
    return u;
}

// 预扫描: 统计目录树内将被处理的条目总数(含受保护文件)
static void BqDelCountRecursive(const std::wstring& dir, long long* total) {
    std::wstring pattern = dir;
    if (pattern.empty() || (pattern.back() != L'\\' && pattern.back() != L'/')) pattern += L'\\';
    pattern += L'*';
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'\0') continue;
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0') continue;
        ++(*total);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring child = dir;
            if (child.empty() || (child.back() != L'\\' && child.back() != L'/')) child += L'\\';
            child += fd.cFileName;
            BqDelCountRecursive(child, total);
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

// 递归删除(带进度): 删除 dir 内所有条目(跳过受保护名单), 每处理一项更新任务计数
//   计数规则: 每个文件 +1; 每个子目录内容递归计数后, 子目录本身 +1
//   pSubBlocked: 本层子树内受保护跳过的累计(递归时逐层上提, 与同步版行为一致:
//                ERROR_DIR_NOT_EMPTY 且子树确有跳过时, 目录残留不算失败)
static BOOL BqDelRecursive(const std::wstring& dir, BqDeleteTask* t, int* pSubBlocked) {
    int subBlocked = 0;
    std::wstring pattern = dir;
    if (pattern.empty() || (pattern.back() != L'\\' && pattern.back() != L'/')) pattern += L'\\';
    pattern += L'*';
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE)
        return RemoveDirectoryW(dir.c_str());
    BOOL ok = TRUE;
    do {
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'\0') continue;
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0') continue;
        // 取消检查: 已取消则停止后续删除(已删不回滚)
        EnterCriticalSection(&g_bqDelCs);
        bool cancelled = (t->status == 4);
        LeaveCriticalSection(&g_bqDelCs);
        if (cancelled) { ok = FALSE; break; }
        std::wstring child = dir;
        if (child.empty() || (child.back() != L'\\' && child.back() != L'/')) child += L'\\';
        child += fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!BqDelRecursive(child, t, &subBlocked)) ok = FALSE;   // 子目录内计数已由递归完成
        } else {
            if (BqIsProtectedName(fd.cFileName)) {
                EnterCriticalSection(&g_bqDelCs);
                ++t->blocked; ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
                ++subBlocked;
                continue;
            }
            BqMakeDeletableW(child);
            if (DeleteFileW(child.c_str())) {
                EnterCriticalSection(&g_bqDelCs);
                ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
            } else {
                EnterCriticalSection(&g_bqDelCs);
                ++t->failed; ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
                ok = FALSE;
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    // 目录本身: 若仅因受保护文件残留导致非空, 不视为失败(无关文件已全部删除)
    if (ok) {
        BqMakeDeletableW(dir);
        if (!RemoveDirectoryW(dir.c_str())) {
            DWORD e = GetLastError();
            if (!(e == ERROR_DIR_NOT_EMPTY && subBlocked > 0)) {
                EnterCriticalSection(&g_bqDelCs);
                ++t->failed; ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
                ok = FALSE;
            } else {
                // 受保护残留: 目录本身未能删除, 但该目录已作为一个处理项
                EnterCriticalSection(&g_bqDelCs);
                ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
            }
        } else {
            EnterCriticalSection(&g_bqDelCs);
            ++t->doneItems; t->lastTick = GetTickCount64();
            LeaveCriticalSection(&g_bqDelCs);
        }
    }
    if (pSubBlocked) *pSubBlocked += subBlocked;
    return ok;
}

// 清空文件夹(带进度): 删除子项保留文件夹本身; 计数: 文件 +1, 子目录内容+本身由递归完成
static BOOL BqDelClearContents(const std::wstring& dir, BqDeleteTask* t) {
    std::wstring pattern = dir;
    if (pattern.empty() || (pattern.back() != L'\\' && pattern.back() != L'/')) pattern += L'\\';
    pattern += L'*';
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return TRUE;   // 空目录视为成功
    BOOL ok = TRUE;
    do {
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'\0') continue;
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0') continue;
        EnterCriticalSection(&g_bqDelCs);
        bool cancelled = (t->status == 4);
        LeaveCriticalSection(&g_bqDelCs);
        if (cancelled) { ok = FALSE; break; }
        std::wstring child = dir;
        if (child.empty() || (child.back() != L'\\' && child.back() != L'/')) child += L'\\';
        child += fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!BqDelRecursive(child, t, NULL)) ok = FALSE;   // 计数已由递归完成
        } else {
            if (BqIsProtectedName(fd.cFileName)) {
                EnterCriticalSection(&g_bqDelCs);
                ++t->blocked; ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
                continue;
            }
            BqMakeDeletableW(child);
            if (DeleteFileW(child.c_str())) {
                EnterCriticalSection(&g_bqDelCs);
                ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
            } else {
                EnterCriticalSection(&g_bqDelCs);
                ++t->failed; ++t->doneItems; t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqDelCs);
                ok = FALSE;
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return ok;
}

// 工作线程: 预扫描 -> 逐项删除 -> 置终态
static DWORD WINAPI BqDelWorker(LPVOID param) {
    BqDeleteTask* t = (BqDeleteTask*)param;
    BqDelCsEnsure();
    EnterCriticalSection(&g_bqDelCs);
    t->status = 1;                      // 删除中
    LeaveCriticalSection(&g_bqDelCs);

    DWORD attr = GetFileAttributesW(t->target);
    long long total = 0;
    BOOL ok = FALSE;
    if (attr != INVALID_FILE_ATTRIBUTES) {
        // 预扫描 totalItems
        if (t->kind == 1) BqDelCountRecursive(t->target, &total);
        else if (attr & FILE_ATTRIBUTE_DIRECTORY) BqDelCountRecursive(t->target, &total);
        else total = 1;
        EnterCriticalSection(&g_bqDelCs);
        t->totalItems = total;
        LeaveCriticalSection(&g_bqDelCs);
        // 执行删除
        if (t->kind == 1) ok = BqDelClearContents(t->target, t);
        else if (attr & FILE_ATTRIBUTE_DIRECTORY) ok = BqDelRecursive(t->target, t, NULL);
        else ok = DeleteFileW(t->target);
    } else {
        EnterCriticalSection(&g_bqDelCs);
        t->totalItems = 0;
        LeaveCriticalSection(&g_bqDelCs);
    }
    // 置终态
    EnterCriticalSection(&g_bqDelCs);
    if (t->status != 4) t->status = ok ? 2 : 3;
    if (t->status == 2 && t->doneItems < t->totalItems) t->doneItems = t->totalItems;
    t->lastTick = GetTickCount64();
    LeaveCriticalSection(&g_bqDelCs);
    return 0;
}

// 校验并规范化目标路径(与 ApiDelete/ApiClearFolder 相同安全策略)
// 返回 0=成功(canon 输出); 非0=失败(outJson 已填错误)
static int BqDelResolvePath(const char* path, int kind, std::wstring* canon, char* outJson, int outJsonSize) {
    if (!path || !path[0]) {
        snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
        return -1;
    }
    // 1) 仅接受绝对路径(盘符开头), 拒绝相对路径
    if (!((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) || path[1] != ':') {
        snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
        return -1;
    }
    // 2) 拒绝路径中的 .. 段(防穿越)
    for (const char* q = path; *q; ++q) {
        if (q[0] == '.' && q[1] == '.') {
            char prev = (q == path) ? '\\' : q[-1];
            if (prev == '\\' || prev == '/') {
                snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
                return -1;
            }
        }
    }
    // 3) UTF-8 -> wide
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) {
        snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
        return -1;
    }
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &wpath[0], wlen);
    // 4) 规范化(解析 .\ ..\ 与混合分隔符)
    wchar_t canonBuf[MAX_PATH * 2];
    DWORD clen = GetFullPathNameW(wpath.c_str(), MAX_PATH * 2, canonBuf, NULL);
    if (clen == 0 || clen >= MAX_PATH * 2) {
        snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xb7\xaf\xe5\xbe\x84\xe6\x97\xa0\xe6\x95\x88");
        return -1;
    }
    *canon = std::wstring(canonBuf, clen);
    while (canon->size() > 3 && (canon->back() == L'\\' || canon->back() == L'/'))
        canon->pop_back();
    // 5) 禁止删除/清空盘符根目录 (C:\ 等)
    if (canon->size() == 3 && (*canon)[1] == L':' && ((*canon)[2] == L'\\' || (*canon)[2] == L'/')) {
        snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}",
                 kind == 1 ? "\xe6\xa0\xb9\xe7\x9b\xae\xe5\xbd\x95\xe4\xb8\x8d\xe8\x83\xbd\xe6\xb8\x85\xe7\xa9\xba"
                           : "\xe6\xa0\xb9\xe7\x9b\xae\xe5\xbd\x95\xe4\xb8\x8d\xe8\x83\xbd\xe5\x88\xa0\xe9\x99\xa4");
        return -1;
    }
    return 0;
}

//=====================================================================
// 【导出】ApiDeleteAsync - 异步删除/清空(立即返回 taskId, 后台工作线程执行)
//   入参: path 为 UTF-8 绝对路径; kind 0=删除目标 1=清空文件夹内容
//   返回: {"ok":true,"taskId":"Bxxxx","kind":0|1}
//         或 {"ok":false,"err":"中文原因"} / {"ok":false,"protected":true,...}
//=====================================================================
extern "C" __declspec(dllexport) int ApiDeleteAsync(const char* path, int kind, char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    if (kind != 0 && kind != 1) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe5\x8f\x82\xe6\x95\xb0\xe6\x97\xa0\xe6\x95\x88");
    }
    std::wstring canon;
    if (BqDelResolvePath(path, kind, &canon, outJson, outJsonSize) != 0) return 0;
    DWORD attr = GetFileAttributesW(canon.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe6\x96\x87\xe4\xbb\xb6\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8");
    }
    // 与同步版一致: kind=1 目标必须是文件夹; kind=0 单文件命中名单直接拒绝
    if (kind == 1 && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe8\xaf\xa5\xe8\xb7\xaf\xe5\xbe\x84\xe4\xb8\x8d\xe6\x98\xaf\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9");
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        size_t pp = canon.find_last_of(L"\\/");
        const wchar_t* nm = (pp == std::wstring::npos) ? canon.c_str() : canon.c_str() + pp + 1;
        if (BqIsProtectedName(nm)) {
            return snprintf(outJson, outJsonSize, "{\"ok\":false,\"protected\":true,\"err\":\"%s\"}",
                            "\xe5\x8f\x97\xe4\xbf\x9d\xe6\x8a\xa4\xe6\x96\x87\xe4\xbb\xb6\xef\xbc\x8c\xe7\xa6\x81\xe6\xad\xa2\xe5\x88\xa0\xe9\x99\xa4");
        }
    }
    // 建任务
    BqDelCsEnsure();
    EnterCriticalSection(&g_bqDelCs);
    BqDelPurgeExpired();
    BqDeleteTask* t = new BqDeleteTask;
    memset(t, 0, sizeof(*t));
    unsigned now = (unsigned)(GetTickCount64() & 0xFFFFFFFF);
    snprintf(t->taskId, sizeof(t->taskId), "B%08X%04d", now, ++g_bqDelSeq);
    wcsncpy(t->target, canon.c_str(), MAX_PATH * 2 - 1);
    t->target[MAX_PATH * 2 - 1] = L'\0';
    t->kind = kind;
    t->status = 0;
    t->totalItems = -1;                 // 尚未预扫描
    t->addTick = GetTickCount64();
    t->lastTick = t->addTick;
    t->seq = g_bqDelSeq;
    g_bqDelTasks.push_back(t);
    LeaveCriticalSection(&g_bqDelCs);
    // 启动工作线程(调用方立即关闭句柄, 线程继续在后台运行)
    HANDLE h = CreateThread(NULL, 0, BqDelWorker, t, 0, NULL);
    if (!h) {
        EnterCriticalSection(&g_bqDelCs);
        g_bqDelTasks.erase(std::remove(g_bqDelTasks.begin(), g_bqDelTasks.end(), t), g_bqDelTasks.end());
        delete t;
        LeaveCriticalSection(&g_bqDelCs);
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe5\x88\x9b\xe5\xbb\xba\xe5\x88\xa0\xe9\x99\xa4\xe7\xba\xbf\xe7\xa8\x8b\xe5\xa4\xb1\xe8\xb4\xa5");
    }
    CloseHandle(h);
    return snprintf(outJson, outJsonSize, "{\"ok\":true,\"taskId\":\"%s\",\"kind\":%d}", t->taskId, kind);
}

//=====================================================================
// 【导出】ApiDeleteProgress - 查询单个删除任务进度
//   返回: {"ok":true,"taskId":"...","name":"...","kind":0|1,"status":0..4,
//          "total":N,"done":M,"blocked":K,"failed":F,"percent":P}
//=====================================================================
extern "C" __declspec(dllexport) int ApiDeleteProgress(const char* taskId, char* outJson, int outJsonSize)
{
    if (!taskId || !taskId[0] || !outJson || outJsonSize < 256) return -1;
    BqDelCsEnsure();
    EnterCriticalSection(&g_bqDelCs);
    BqDelPurgeExpired();
    BqDeleteTask* t = BqDelFind(taskId);
    if (!t) {
        LeaveCriticalSection(&g_bqDelCs);
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe4\xbb\xbb\xe5\x8a\xa1\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8");
    }
    long long pct = 0;
    if (t->totalItems > 0) pct = t->doneItems * 100 / t->totalItems;
    if (pct > 100) pct = 100;
    if (t->status == 2) pct = 100;
    std::string name = BqDelTargetName(t);
    char buf[700];
    snprintf(buf, sizeof(buf),
        "{\"ok\":true,\"taskId\":\"%s\",\"name\":\"%s\",\"kind\":%d,\"status\":%d,"
        "\"total\":%lld,\"done\":%lld,\"blocked\":%d,\"failed\":%d,\"percent\":%lld}",
        t->taskId, JsonEscape(name).c_str(), t->kind, t->status,
        t->totalItems, t->doneItems, t->blocked, t->failed, pct);
    LeaveCriticalSection(&g_bqDelCs);
    if ((int)strlen(buf) >= outJsonSize) return -1;
    strcpy(outJson, buf);
    return (int)strlen(buf);
}

//=====================================================================
// 【导出】ApiDeleteList - 全部删除任务列表(供 /Uploadqueue/deldata 轮询)
//   返回: {"ok":true,"tasks":[{seq,taskId,name,kind,status,total,done,blocked,failed,percent},...]}
//=====================================================================
extern "C" __declspec(dllexport) int ApiDeleteList(char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    BqDelCsEnsure();
    EnterCriticalSection(&g_bqDelCs);
    BqDelPurgeExpired();
    std::string out;
    out.reserve(16384);
    out += "{\"ok\":true,\"tasks\":[";
    for (size_t i = 0; i < g_bqDelTasks.size(); ++i) {
        BqDeleteTask* t = g_bqDelTasks[i];
        long long pct = 0;
        if (t->totalItems > 0) pct = t->doneItems * 100 / t->totalItems;
        if (pct > 100) pct = 100;
        if (t->status == 2) pct = 100;
        std::string name = BqDelTargetName(t);
        char buf[600];
        snprintf(buf, sizeof(buf),
            "%s{\"seq\":%d,\"taskId\":\"%s\",\"name\":\"%s\",\"kind\":%d,\"status\":%d,"
            "\"total\":%lld,\"done\":%lld,\"blocked\":%d,\"failed\":%d,\"percent\":%lld}",
            (i > 0 ? "," : ""),
            t->seq, t->taskId, JsonEscape(name).c_str(),
            t->kind, t->status, t->totalItems, t->doneItems, t->blocked, t->failed, pct);
        out += buf;
    }
    out += "]}";
    LeaveCriticalSection(&g_bqDelCs);
    if ((int)out.size() >= outJsonSize) return -1;
    memcpy(outJson, out.data(), out.size());
    outJson[out.size()] = '\0';
    return (int)out.size();
}

//=====================================================================
// 【导出】ApiDeleteCancel - 取消删除任务(仅排队/删除中可取消, 已删不回滚)
//=====================================================================
extern "C" __declspec(dllexport) int ApiDeleteCancel(const char* taskId, char* outJson, int outJsonSize)
{
    if (!taskId || !taskId[0] || !outJson || outJsonSize < 128) return -1;
    BqDelCsEnsure();
    EnterCriticalSection(&g_bqDelCs);
    BqDeleteTask* t = BqDelFind(taskId);
    if (!t) {
        LeaveCriticalSection(&g_bqDelCs);
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", "\xe4\xbb\xbb\xe5\x8a\xa1\xe4\xb8\x8d\xe5\xad\x98\xe5\x9c\xa8");
    }
    if (t->status == 0 || t->status == 1) {
        t->status = 4;
        t->lastTick = GetTickCount64();
    }
    LeaveCriticalSection(&g_bqDelCs);
    return snprintf(outJson, outJsonSize, "{\"ok\":true}");
}

//=====================================================================
// 【导出】删除保护名单自检接口（只读, 不改变任何删除行为）
//   背景: 名单是编译期常量 —— 客户改完 Shared\BaiqinProtectedFiles.h
//         必须重新编译 FileApi.dll 才会生效; 以前没有任何办法确认
//         "到底生效没有", 只能真删一个文件去试。
//   现提供 4 个只读导出, 供网页端与运维直接核对:
//     ApiProtectedCount()          -> 当前 DLL 内名单项数
//     ApiProtectedHash()           -> 名单指纹(与宿主 exe 内名单比对是否一致)
//     ApiProtectedList(out,size)   -> 完整名单 JSON(项数/指纹/构建时间/架构/规则)
//     ApiIsProtectedName(utf8Name) -> 单个文件名(可传完整路径)是否受保护, 返回 1/0
//=====================================================================
static void BqAppendWideUtf8(const wchar_t* s, std::string& out) {
    if (!s || !s[0]) return;
    int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (len <= 1) return;                        // 只含结尾 '\0'
    std::string buf((size_t)len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, &buf[0], len, NULL, NULL);
    out += buf;
}

extern "C" __declspec(dllexport) int ApiProtectedCount(void) {
    return BAIQIN_PROTECTED_COUNT;
}

extern "C" __declspec(dllexport) unsigned int ApiProtectedHash(void) {
    return BqProtectListHash();
}

extern "C" __declspec(dllexport) int ApiIsProtectedName(const char* utf8Name) {
    if (!utf8Name || !utf8Name[0]) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8Name, -1, NULL, 0);
    if (wlen <= 0) return 0;
    std::wstring w(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Name, -1, &w[0], wlen);
    // 允许直接传完整路径: 只取最后一段文件名参与比较
    size_t pp = w.find_last_of(L"\\/");
    const wchar_t* nm = (pp == std::wstring::npos) ? w.c_str() : w.c_str() + pp + 1;
    return BqIsProtectedName(nm) ? 1 : 0;
}

extern "C" __declspec(dllexport) int ApiProtectedList(char* outJson, int outJsonSize) {
    if (!outJson || outJsonSize < 128) return -1;
    std::string out;
    out.reserve(4096);
    out += "{\"ok\":true,\"count\":";
    out += std::to_string(BAIQIN_PROTECTED_COUNT);
    out += ",\"hash\":";
    out += std::to_string(BqProtectListHash());
    out += ",\"arch\":\"";
#ifdef _WIN64
    out += "x64";
#else
    out += "x86";
#endif
    out += "\",\"built\":\"" __DATE__ " " __TIME__ "\"";
    out += ",\"rules\":\"\xe4\xbb\x85\xe6\xaf\x94\xe8\xbe\x83\xe6\x96\x87\xe4\xbb\xb6\xe5\x90\x8d\x2f\xe5\xa4\xa7\xe5\xb0\x8f\xe5\x86\x99\xe4\xb8\x8d\xe6\x95\x8f\xe6\x84\x9f\x2f\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9\xe5\x88\xa0\xe9\x99\xa4\xe4\xb8\x8e\xe6\xb8\x85\xe7\xa9\xba\xe6\x97\xb6\xe8\xb7\xb3\xe8\xbf\x87\xe5\x91\xbd\xe4\xb8\xad\xe6\x96\x87\xe4\xbb\xb6\",\"names\":[";
    for (int i = 0; i < BAIQIN_PROTECTED_COUNT; ++i) {
        if (i) out += ',';
        out += '"';
        BqAppendWideUtf8(BAIQIN_PROTECTED_FILE_NAMES[i], out);
        out += '"';
    }
    out += "]}";
    if ((int)out.size() >= outJsonSize) return -1;
    memcpy(outJson, out.data(), out.size());
    outJson[out.size()] = '\0';
    return (int)out.size();
}

//=====================================================================
// 【文件对称加解密】AES-256-CBC 就地加解密（.enc）
//   加密: 原名 -> 原名.enc（原明文被替换消耗, 目录内不保留明文副本）
//   解密: 原名.enc -> 原名（.enc 密文被删除, 不残留密文副本）
//   安全: 与 ApiDelete/ApiOpen 同一套路径校验; 保护名单内文件禁止加解密
//=====================================================================
static const size_t BQ_CRYPT_BUF_SIZE = 4 * 1024 * 1024; // 4MB 流式缓冲

static std::string BqWideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return "";
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

static bool BqHasEncSuffixW(const std::wstring& name) {
    if (name.size() < 4) return false;
    return _wcsicmp(name.c_str() + name.size() - 4, L".enc") == 0;
}

static std::wstring BqStripEncSuffixW(const std::wstring& name) {
    if (BqHasEncSuffixW(name)) return name.substr(0, name.size() - 4);
    return name;
}

//=====================================================================
// 加解密任务注册表(后台线程执行, 供 /Uploadqueue/crypdata 轮询进度)
//   kind: 0=加密 1=解密; status: 0=排队 1=进行中 2=已完成 3=失败 4=已取消
//=====================================================================
struct BqCryptTask {
    char       taskId[96];
    wchar_t    target[MAX_PATH * 2];
    int        kind;
    int        status;
    long long  totalBytes;
    long long  doneBytes;
    char       errUtf8[512];
    ULONGLONG  addTick;
    ULONGLONG  lastTick;
    int        seq;
    int        batch;                 // 0=单文件 1=批量发起
    long long  size;                  // 排序用文件大小(字节)
    std::vector<std::wstring> files;  // 保留(兼容旧结构, 逐条任务不使用)
};

static CRITICAL_SECTION           g_bqCryptCs;
static bool                       g_bqCryptCsInit = false;
static std::vector<BqCryptTask*>  g_bqCryptTasks;    // 全部登记(排队/运行/保留失败)
static std::vector<BqCryptTask*>  g_bqCryptPending;  // 待调度队列
static int                        g_bqCryptRunning = 0;
static int                        g_bqCryptSeq = 0;
static int                        g_cryptConcurrency = 3;
static int                        g_cryptPolicy = 0;   // 落地策略: 0=strict 严格(不留副本) 1=fallback 降级(允许残留并告警)
static HANDLE                     g_dispatchEvent = NULL;
static HANDLE                     g_dispatchThread = NULL;

// 加解密单文件落地结果返回码
#define BQ_CRYPT_OK      0   // 完全成功
#define BQ_CRYPT_PARTIAL 1   // 产物已落地, 原文件/密文残留(警告, 非纯失败)
#define BQ_CRYPT_FAIL   (-1) // 失败

static void BqCryptCsEnsure() {
    if (!g_bqCryptCsInit) { InitializeCriticalSection(&g_bqCryptCs); g_bqCryptCsInit = true; }
}

static BqCryptTask* BqCryptFind(const char* taskId) {
    for (size_t i = 0; i < g_bqCryptTasks.size(); ++i)
        if (strcmp(g_bqCryptTasks[i]->taskId, taskId) == 0) return g_bqCryptTasks[i];
    return NULL;
}

// 完成(2)由工作线程结束时立即移除, 不在队列页持久化残留;
// 失败/取消(3/4)保留 60 秒供页面查看原因后清理
static void BqCryptPurgeExpired() {
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_bqCryptTasks.size(); ) {
        int st = g_bqCryptTasks[i]->status;
        if ((st == 3 || st == 4 || st == 5) && now - g_bqCryptTasks[i]->lastTick > 60000ULL) {
            delete g_bqCryptTasks[i];
            g_bqCryptTasks.erase(g_bqCryptTasks.begin() + i);
        } else {
            ++i;
        }
    }
}

static std::string BqCryptTargetName(const BqCryptTask* t) {
    std::wstring w(t->target);
    size_t p = w.find_last_of(L"\\/");
    std::wstring name = (p == std::wstring::npos) ? w : w.substr(p + 1);
    return BqWideToUtf8(name);
}

static void BqCryptTaskAddDone(BqCryptTask* t, long long delta) {
    if (!t) return;
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    t->doneBytes += delta;
    if (t->totalBytes > 0 && t->doneBytes > t->totalBytes) t->doneBytes = t->totalBytes;
    t->lastTick = GetTickCount64();
    LeaveCriticalSection(&g_bqCryptCs);
}

static long long BqCryptFileSize(const std::wstring& canon) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(canon.c_str(), GetFileExInfoStandard, &fad))
        return ((long long)fad.nFileSizeHigh << 32) | (long long)fad.nFileSizeLow;
    return 0;
}

static DWORD WINAPI BqCryptDispatcher(LPVOID param);
static DWORD WINAPI BqCryptWorker(LPVOID param);

// 惰性启动调度线程: 统一按并发上限从待处理队列分发加解密任务
static void BqCryptEnsureDispatcher() {
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    if (!g_dispatchEvent) g_dispatchEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!g_dispatchThread)
        g_dispatchThread = CreateThread(NULL, 0, BqCryptDispatcher, NULL, 0, NULL);
    LeaveCriticalSection(&g_bqCryptCs);
}

// 任务入待调度队列(排队中); 失败类冲突条目直接进注册表, 不经过队列
static void BqCryptEnqueue(BqCryptTask* t) {
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    g_bqCryptTasks.push_back(t);
    g_bqCryptPending.push_back(t);
    LeaveCriticalSection(&g_bqCryptCs);
    BqCryptEnsureDispatcher();
    if (g_dispatchEvent) SetEvent(g_dispatchEvent);
}

// 调度线程: 运行数低于并发上限时, 从队首取任务分发
static DWORD WINAPI BqCryptDispatcher(LPVOID param) {
    (void)param;
    for (;;) {
        if (g_dispatchEvent) WaitForSingleObject(g_dispatchEvent, 1000);
        else Sleep(1000);
        BqCryptCsEnsure();
        EnterCriticalSection(&g_bqCryptCs);
        BqCryptPurgeExpired();
        while (g_bqCryptRunning < g_cryptConcurrency && !g_bqCryptPending.empty()) {
            BqCryptTask* t = g_bqCryptPending.front();
            g_bqCryptPending.erase(g_bqCryptPending.begin());
            t->status = 1;
            g_bqCryptRunning++;
            LeaveCriticalSection(&g_bqCryptCs);

            HANDLE h = CreateThread(NULL, 0, BqCryptWorker, t, 0, NULL);
            if (!h) {
                BqCryptCsEnsure();
                EnterCriticalSection(&g_bqCryptCs);
                g_bqCryptRunning--;
                t->status = 3;
                strncpy(t->errUtf8, "创建加解密线程失败", sizeof(t->errUtf8) - 1);
                t->errUtf8[sizeof(t->errUtf8) - 1] = '\0';
                t->lastTick = GetTickCount64();
                LeaveCriticalSection(&g_bqCryptCs);
            } else {
                CloseHandle(h);
            }
            BqCryptCsEnsure();
            EnterCriticalSection(&g_bqCryptCs);
        }
        LeaveCriticalSection(&g_bqCryptCs);
    }
}

// 批量根路径规范化: 仅做绝对路径/..段/根目录校验, 不做名单与后缀判断
static int BqCryptResolveRoot(const std::string& path, std::wstring& canon, std::string& err) {
    if (path.empty()) { err = "参数无效"; return -1; }
    if (!((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) || path[1] != ':') {
        err = "路径无效"; return -1;
    }
    for (const char* q = path.c_str(); *q; ++q) {
        if (q[0] == '.' && q[1] == '.') {
            char prev = (q == path.c_str()) ? '\\' : q[-1];
            if (prev == '\\' || prev == '/') { err = "路径无效"; return -1; }
        }
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, NULL, 0);
    if (wlen <= 0) { err = "参数无效"; return -1; }
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wpath[0], wlen);
    wchar_t canonBuf[MAX_PATH * 2];
    DWORD clen = GetFullPathNameW(wpath.c_str(), MAX_PATH * 2, canonBuf, NULL);
    if (clen == 0 || clen >= MAX_PATH * 2) { err = "路径无效"; return -1; }
    canon.assign(canonBuf, clen);
    while (canon.size() > 3 && (canon.back() == L'\\' || canon.back() == L'/')) canon.pop_back();
    if (canon.size() == 3 && canon[1] == L':' && (canon[2] == L'\\' || canon[2] == L'/')) {
        err = "根目录不能操作"; return -1;
    }
    return 0;
}

// 递归收集目录内所有文件(含嵌套子文件夹), 文件夹本身不入清单
static void BqCryptCollectFiles(const std::wstring& dir, std::vector<std::wstring>& out) {
    std::wstring pattern = dir;
    if (pattern.empty() || (pattern.back() != L'\\' && pattern.back() != L'/')) pattern += L'\\';
    pattern += L'*';
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'\0') continue;
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0') continue;
        std::wstring child = dir;
        if (child.empty() || (child.back() != L'\\' && child.back() != L'/')) child += L'\\';
        child += fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) BqCryptCollectFiles(child, out);
        else out.push_back(child);
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

// 解析 JSON 字符串数组(如 ["a","b"]), 提取其中每个 UTF-8 字符串
static int BqCryptParsePathArray(const std::string& json, std::vector<std::string>& out) {
    size_t lb = json.find('[');
    if (lb == std::string::npos) return -1;
    size_t i = lb + 1;
    while (i < json.size()) {
        while (i < json.size() && (json[i] == ' ' || json[i] == '\t' ||
               json[i] == '\r' || json[i] == '\n' || json[i] == ',')) ++i;
        if (i >= json.size() || json[i] == ']') break;
        if (json[i] != '"') { ++i; continue; }
        ++i;
        std::string s;
        while (i < json.size() && json[i] != '"') {
            if (json[i] == '\\' && i + 1 < json.size()) {
                char c = json[i + 1];
                switch (c) {
                    case '"': s += '"'; break;
                    case '\\': s += '\\'; break;
                    case '/': s += '/'; break;
                    case 'n': s += '\n'; break;
                    case 't': s += '\t'; break;
                    case 'r': s += '\r'; break;
                    default:  s += c; break;
                }
                i += 2;
            } else {
                s += json[i]; ++i;
            }
        }
        if (i < json.size()) ++i;   // 收尾引号
        if (!s.empty()) out.push_back(s);
    }
    return 0;
}

// SHA256(口令) -> 32 字节 AES-256 密钥
static bool BqCryptDeriveKey(unsigned char key32[32], std::string& err) {
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (st != 0) { err = "哈希算法初始化失败"; return false; }
    st = BCryptCreateHash(hAlg, &hHash, NULL, 0, NULL, 0, 0);
    if (st != 0) { BCryptCloseAlgorithmProvider(hAlg, 0); err = "哈希创建失败"; return false; }
    st = BCryptHashData(hHash, (PUCHAR)BQ_CRYPT_PASSPHRASE,
                         (ULONG)strlen(BQ_CRYPT_PASSPHRASE), 0);
    if (st == 0) st = BCryptFinishHash(hHash, key32, 32, 0);
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (st != 0) { err = "密钥派生失败"; return false; }
    return true;
}

static bool BqCryptAesInit(BCRYPT_ALG_HANDLE& hAlg, BCRYPT_KEY_HANDLE& hKey,
                           const unsigned char key32[32], std::string& err) {
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, NULL, 0);
    if (st != 0) { err = "AES 算法初始化失败"; return false; }
    st = BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC,
                           (ULONG)sizeof(BCRYPT_CHAIN_MODE_CBC), 0);
    if (st != 0) { BCryptCloseAlgorithmProvider(hAlg, 0); err = "设置 CBC 模式失败"; return false; }
    st = BCryptGenerateSymmetricKey(hAlg, &hKey, NULL, 0, (PUCHAR)key32, 32, 0);
    if (st != 0) { BCryptCloseAlgorithmProvider(hAlg, 0); err = "密钥导入失败"; return false; }
    return true;
}

// 路径校验: 返回 0 成功; -1 路径/文件无效; -2 受保护文件
static int BqCryptValidate(const char* path, std::wstring& wcanon, std::wstring& wname,
                           bool decryptMode, std::string& err) {
    if (!path || !path[0]) { err = "参数无效"; return -1; }
    if (!((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) ||
        path[1] != ':') { err = "路径无效"; return -1; }
    for (const char* q = path; *q; ++q) {
        if (q[0] == '.' && q[1] == '.') {
            char prev = (q == path) ? '\\' : q[-1];
            if (prev == '\\' || prev == '/') { err = "路径无效"; return -1; }
        }
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) { err = "参数无效"; return -1; }
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &wpath[0], wlen);
    wchar_t canonBuf[MAX_PATH * 2];
    DWORD clen = GetFullPathNameW(wpath.c_str(), MAX_PATH * 2, canonBuf, NULL);
    if (clen == 0 || clen >= MAX_PATH * 2) { err = "路径无效"; return -1; }
    wcanon.assign(canonBuf, clen);
    while (wcanon.size() > 3 && (wcanon.back() == L'\\' || wcanon.back() == L'/'))
        wcanon.pop_back();
    DWORD attr = GetFileAttributesW(wcanon.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) { err = "文件不存在"; return -1; }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) { err = "不支持文件夹加解密"; return -1; }
    size_t pp = wcanon.find_last_of(L"\\/");
    wname = (pp == std::wstring::npos) ? wcanon : wcanon.substr(pp + 1);
    std::wstring checkName = decryptMode ? BqStripEncSuffixW(wname) : wname;
    if (BqIsProtectedName(checkName.c_str())) { err = "受保护文件，禁止加解密"; return -2; }
    return 0;
}

static bool BqCryptWriteHeader(HANDLE hDst, const unsigned char iv[16]) {
    unsigned char hdr[4 + 1 + 16];
    memcpy(hdr, BQ_CRYPT_MAGIC, 4);
    hdr[4] = BQ_CRYPT_VERSION;
    memcpy(hdr + 5, iv, 16);
    DWORD wr = 0;
    return WriteFile(hDst, hdr, sizeof(hdr), &wr, NULL) && wr == sizeof(hdr);
}

static bool BqCryptReadHeader(HANDLE hSrc, unsigned char iv[16], std::string& err) {
    unsigned char hdr[4 + 1 + 16];
    DWORD rd = 0;
    if (!ReadFile(hSrc, hdr, sizeof(hdr), &rd, NULL) || rd != sizeof(hdr)) {
        err = "密文头部不完整"; return false;
    }
    if (memcmp(hdr, BQ_CRYPT_MAGIC, 4) != 0) { err = "魔数校验失败，非本站加密文件"; return false; }
    if (hdr[4] != BQ_CRYPT_VERSION) { err = "加密版本不兼容"; return false; }
    memcpy(iv, hdr + 5, 16);
    return true;
}

static std::wstring BqCryptTempPath(const std::wstring& canon) {
    static volatile LONG g_bqCryptSeq = 0;
    size_t pp = canon.find_last_of(L"\\/");
    std::wstring dir = (pp == std::wstring::npos) ? L"" : canon.substr(0, pp + 1);
    wchar_t pidBuf[48];
    swprintf_s(pidBuf, 48, L"%lu-%lu", GetCurrentProcessId(), InterlockedIncrement(&g_bqCryptSeq));
    return dir + L".bqcrypt-" + pidBuf + L".tmp";
}

// 单块 AES 加/解密: finalBlock=true 时最后一块加/去 PKCS7 填充
static bool BqCryptChunk(BCRYPT_KEY_HANDLE hKey, bool encrypt,
                        const std::vector<unsigned char>& data, bool finalBlock,
                        unsigned char* pIv, std::vector<unsigned char>& out,
                        HANDLE hDst, std::string& err) {
    ULONG flags = finalBlock ? BCRYPT_BLOCK_PADDING : 0;
    ULONG cbResult = 0;
    NTSTATUS st;
    if (encrypt) {
        st = BCryptEncrypt(hKey, (PUCHAR)data.data(), (ULONG)data.size(), NULL, pIv,
                           BQ_CRYPT_IV_LEN, NULL, 0, &cbResult, flags);
    } else {
        st = BCryptDecrypt(hKey, (PUCHAR)data.data(), (ULONG)data.size(), NULL, pIv,
                           BQ_CRYPT_IV_LEN, NULL, 0, &cbResult, flags);
    }
    if (st != 0) {
        err = encrypt ? "加密计算失败" : "解密校验失败（非本站加密文件或密钥不匹配）";
        return false;
    }
    if ((ULONG)out.size() < cbResult) out.resize(cbResult);
    if (encrypt) {
        st = BCryptEncrypt(hKey, (PUCHAR)data.data(), (ULONG)data.size(), NULL, pIv,
                           BQ_CRYPT_IV_LEN, out.data(), (ULONG)out.size(), &cbResult, flags);
    } else {
        st = BCryptDecrypt(hKey, (PUCHAR)data.data(), (ULONG)data.size(), NULL, pIv,
                           BQ_CRYPT_IV_LEN, out.data(), (ULONG)out.size(), &cbResult, flags);
    }
    if (st != 0) {
        err = encrypt ? "加密计算失败" : "解密校验失败（非本站加密文件或密钥不匹配）";
        return false;
    }
    DWORD wr = 0;
    if (!WriteFile(hDst, out.data(), cbResult, &wr, NULL) || wr != cbResult) {
        err = "写入临时文件失败"; return false;
    }
    return true;
}

// 加密: 缓存上一块, 仅最后一块加填充; 非最终块保持 16 字节对齐
static bool BqCryptEncryptStream(HANDLE hSrc, HANDLE hDst, const unsigned char key32[32],
                                 unsigned char iv[16], BqCryptTask* task, std::string& err) {
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    if (!BqCryptAesInit(hAlg, hKey, key32, err)) return false;

    std::vector<unsigned char> buf(BQ_CRYPT_BUF_SIZE);
    std::vector<unsigned char> out(BQ_CRYPT_BUF_SIZE + 16);
    std::vector<unsigned char> pending;
    unsigned char* pIv = iv;
    bool failed = false;
    for (;;) {
        DWORD rd = 0;
        if (!ReadFile(hSrc, buf.data(), (DWORD)buf.size(), &rd, NULL)) { err = "读取原文件失败"; failed = true; break; }
        if (rd == 0) break;
        BqCryptTaskAddDone(task, (long long)rd);
        std::vector<unsigned char> cur(buf.data(), buf.data() + rd);
        if (!pending.empty()) {
            if (!BqCryptChunk(hKey, true, pending, false, pIv, out, hDst, err)) { failed = true; break; }
            pIv = NULL;
        }
        pending.swap(cur);
    }
    if (!failed && !pending.empty()) {
        if (!BqCryptChunk(hKey, true, pending, true, pIv, out, hDst, err)) failed = true;
    }
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return !failed;
}

// 解密: 缓存上一块, 仅最后一块去填充
static bool BqCryptDecryptStream(HANDLE hSrc, HANDLE hDst, const unsigned char key32[32],
                                 const unsigned char iv[16], BqCryptTask* task, std::string& err) {
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    if (!BqCryptAesInit(hAlg, hKey, key32, err)) return false;

    std::vector<unsigned char> buf(BQ_CRYPT_BUF_SIZE + 16);
    std::vector<unsigned char> out(BQ_CRYPT_BUF_SIZE + 16);
    std::vector<unsigned char> pending;
    const unsigned char* pIv = iv;
    bool failed = false;
    for (;;) {
        DWORD rd = 0;
        if (!ReadFile(hSrc, buf.data(), (DWORD)buf.size(), &rd, NULL)) { err = "读取密文失败"; failed = true; break; }
        if (rd == 0) break;
        BqCryptTaskAddDone(task, (long long)rd);
        std::vector<unsigned char> cur(buf.data(), buf.data() + rd);
        if (!pending.empty()) {
            if (!BqCryptChunk(hKey, false, pending, false, (unsigned char*)pIv, out, hDst, err)) { failed = true; break; }
            pIv = NULL;
        }
        pending.swap(cur);
    }
    if (!failed && !pending.empty()) {
        if (!BqCryptChunk(hKey, false, pending, true, (unsigned char*)pIv, out, hDst, err)) failed = true;
    }
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return !failed;
}

static int BqCryptFailJson(char* outJson, int outJsonSize, const std::string& err, bool protectedFile) {
    // 源码窄字面量按 CP_ACP(GBK) 编译, 统一转 UTF-8 后再写入 JSON(网站传输统一 UTF-8)
    std::string errUtf8 = GbkToUtf8(err);
    if (protectedFile)
        return snprintf(outJson, outJsonSize, "{\"ok\":false,\"protected\":true,\"err\":\"%s\"}",
                        JsonEscape(errUtf8).c_str());
    return snprintf(outJson, outJsonSize, "{\"ok\":false,\"err\":\"%s\"}", JsonEscape(errUtf8).c_str());
}

// 删除加解密原文件/密文: 先清只读/系统/隐藏属性, 再退避重试(3次, 间隔150ms), 覆盖杀软/索引短暂占用
static bool BqDeleteCryptTargetRetry(const std::wstring& path) {
    BqMakeDeletableW(path);
    for (int i = 0; i < 3; ++i) {
        if (DeleteFileW(path.c_str())) return true;
        if (i < 2) Sleep(150);
    }
    return false;
}

// 内部执行: 单文件就地加密为 原名.enc（不保留明文副本）; task 为进度登记项(可为 NULL)
static int BqCryptRunEncrypt(const std::wstring& canon, BqCryptTask* task, std::string& err)
{
    std::wstring target = canon + L".enc";
    if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) {
        err = "目标加密文件已存在"; return BQ_CRYPT_FAIL;
    }

    unsigned char key32[32];
    if (!BqCryptDeriveKey(key32, err)) return BQ_CRYPT_FAIL;
    unsigned char iv[16];
    BCryptGenRandom(NULL, iv, BQ_CRYPT_IV_LEN, BCRYPT_USE_SYSTEM_PREFERRED_RNG);

    std::wstring tmp = BqCryptTempPath(canon);
    HANDLE hSrc = CreateFileW(canon.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hSrc == INVALID_HANDLE_VALUE) { err = "打开原文件失败"; return BQ_CRYPT_FAIL; }
    HANDLE hDst = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (hDst == INVALID_HANDLE_VALUE) {
        CloseHandle(hSrc);
        err = "创建临时文件失败"; return BQ_CRYPT_FAIL;
    }

    bool ok = BqCryptWriteHeader(hDst, iv) &&
              BqCryptEncryptStream(hSrc, hDst, key32, iv, task, err);
    CloseHandle(hSrc);
    CloseHandle(hDst);

    if (!ok) { DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL; }

    // 删除原明文(清属性+重试); 成功则临时文件落地为 .enc
    if (BqDeleteCryptTargetRetry(canon)) {
        if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            err = "加密文件落地失败"; DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL;
        }
        return BQ_CRYPT_OK;
    }

    // 原明文删除失败: 严格模式回滚不留副本; 降级模式先保证密文落地, 残留明文记部分完成
    if (g_cryptPolicy == 0) {
        err = "删除原文件失败"; DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL;
    }
    if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        err = "加密文件落地失败"; DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL;
    }
    if (GetFileAttributesW(canon.c_str()) != INVALID_FILE_ATTRIBUTES) {
        err = "密文已生成，明文副本残留，需人工清理";
        return BQ_CRYPT_PARTIAL;
    }
    return BQ_CRYPT_OK;
}

// 内部执行: 单文件就地解密 原名.enc -> 原名（不残留密文副本）; task 为进度登记项(可为 NULL)
static int BqCryptRunDecrypt(const std::wstring& canon, BqCryptTask* task, std::string& err)
{
    std::wstring plain = BqStripEncSuffixW(canon);
    if (GetFileAttributesW(plain.c_str()) != INVALID_FILE_ATTRIBUTES) {
        err = "还原后的原文件已存在"; return BQ_CRYPT_FAIL;
    }

    unsigned char key32[32];
    if (!BqCryptDeriveKey(key32, err)) return BQ_CRYPT_FAIL;

    std::wstring tmp = BqCryptTempPath(canon);
    HANDLE hSrc = CreateFileW(canon.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hSrc == INVALID_HANDLE_VALUE) { err = "打开密文失败"; return BQ_CRYPT_FAIL; }
    unsigned char iv[16];
    if (!BqCryptReadHeader(hSrc, iv, err)) {
        CloseHandle(hSrc); return BQ_CRYPT_FAIL;
    }
    HANDLE hDst = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (hDst == INVALID_HANDLE_VALUE) {
        CloseHandle(hSrc);
        err = "创建临时文件失败"; return BQ_CRYPT_FAIL;
    }

    bool ok = BqCryptDecryptStream(hSrc, hDst, key32, iv, task, err);
    CloseHandle(hSrc);
    CloseHandle(hDst);

    if (!ok) { DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL; }

    // 删除 .enc 密文(清属性+重试); 成功则临时文件落地为原文件名
    if (BqDeleteCryptTargetRetry(canon)) {
        if (!MoveFileExW(tmp.c_str(), plain.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            err = "还原文件落地失败"; DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL;
        }
        return BQ_CRYPT_OK;
    }

    // 密文删除失败: 严格模式回滚不留副本; 降级模式先保证明文落地, 残留密文记部分完成
    if (g_cryptPolicy == 0) {
        err = "删除密文失败"; DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL;
    }
    if (!MoveFileExW(tmp.c_str(), plain.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        err = "还原文件落地失败"; DeleteFileW(tmp.c_str()); return BQ_CRYPT_FAIL;
    }
    if (GetFileAttributesW(canon.c_str()) != INVALID_FILE_ATTRIBUTES) {
        err = "明文已还原，密文副本残留，需人工清理";
        return BQ_CRYPT_PARTIAL;
    }
    return BQ_CRYPT_OK;
}

// 【导出】ApiEncryptFile - 同步单文件就地加密(保留旧接口; 网页端走 ApiCryptAsync 异步进度)
extern "C" __declspec(dllexport) int ApiEncryptFile(const char* path, char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    std::string err;
    std::wstring canon, name;
    int v = BqCryptValidate(path, canon, name, false, err);
    if (v == -2) return BqCryptFailJson(outJson, outJsonSize, err, true);
    if (v != 0) return BqCryptFailJson(outJson, outJsonSize, err, false);
    if (BqHasEncSuffixW(name))
        return BqCryptFailJson(outJson, outJsonSize, "该文件已是加密文件", false);

    if (BqCryptRunEncrypt(canon, NULL, err) == BQ_CRYPT_FAIL)
        return BqCryptFailJson(outJson, outJsonSize, err, false);

    std::string targetName = BqWideToUtf8(name + L".enc");
    return snprintf(outJson, outJsonSize, "{\"ok\":true,\"encrypted\":true,\"name\":\"%s\"}",
                    JsonEscape(targetName).c_str());
}

// 【导出】ApiDecryptFile - 同步单文件就地解密(保留旧接口; 网页端走 ApiCryptAsync 异步进度)
extern "C" __declspec(dllexport) int ApiDecryptFile(const char* path, char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    std::string err;
    std::wstring canon, name;
    int v = BqCryptValidate(path, canon, name, true, err);
    if (v == -2) return BqCryptFailJson(outJson, outJsonSize, err, true);
    if (v != 0) return BqCryptFailJson(outJson, outJsonSize, err, false);
    if (!BqHasEncSuffixW(name))
        return BqCryptFailJson(outJson, outJsonSize, "该文件不是 .enc 加密文件", false);

    if (BqCryptRunDecrypt(canon, NULL, err) == BQ_CRYPT_FAIL)
        return BqCryptFailJson(outJson, outJsonSize, err, false);

    return snprintf(outJson, outJsonSize, "{\"ok\":true,\"encrypted\":false}");
}

// 构造单条加解密任务(排队态), 不登记入表
static BqCryptTask* BqCryptMakeTask(const std::wstring& canon, int kind,
                                    int batchFlag, long long size)
{
    BqCryptTask* t = new BqCryptTask;
    memset(t, 0, sizeof(*t));
    unsigned now = (unsigned)(GetTickCount64() & 0xFFFFFFFF);
    snprintf(t->taskId, sizeof(t->taskId), "C%08X%04d", now, ++g_bqCryptSeq);
    wcsncpy(t->target, canon.c_str(), MAX_PATH * 2 - 1);
    t->target[MAX_PATH * 2 - 1] = L'\0';
    t->kind = kind;
    t->batch = batchFlag;
    t->size = size;
    t->totalBytes = size;
    t->status = 0;
    t->addTick = GetTickCount64();
    t->lastTick = t->addTick;
    t->seq = g_bqCryptSeq;
    return t;
}

// 登记一条保留态失败条目(不进入待调度队列), 供队列页查看原因 60 秒
static void BqCryptAddFailed(const std::wstring& canon, int kind, const std::string& err)
{
    BqCryptTask* t = BqCryptMakeTask(canon, kind, 1, 0);
    t->status = 3;
    std::string e = GbkToUtf8(err);
    strncpy(t->errUtf8, e.c_str(), sizeof(t->errUtf8) - 1);
    t->errUtf8[sizeof(t->errUtf8) - 1] = '\0';
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    g_bqCryptTasks.push_back(t);
    LeaveCriticalSection(&g_bqCryptCs);
}

// 工作线程: 执行单文件加解密, 完成即清除, 失败保留 60 秒
static DWORD WINAPI BqCryptWorker(LPVOID param)
{
    BqCryptTask* t = (BqCryptTask*)param;
    std::string err;
    int rc = (t->kind == 1) ? BqCryptRunDecrypt(t->target, t, err)
                            : BqCryptRunEncrypt(t->target, t, err);
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    g_bqCryptRunning--;
    if (rc == BQ_CRYPT_OK) {
        // 完成即清除: 不在队列页持久化残留(注册表是唯一持有该条目指针的地方)
        g_bqCryptTasks.erase(std::remove(g_bqCryptTasks.begin(), g_bqCryptTasks.end(), t),
                             g_bqCryptTasks.end());
        delete t;
    } else {
        // 失败(3)/部分完成(5): 保留条目以便页面显示原因, 60 秒后由 BqCryptPurgeExpired 清理
        t->status = (rc == BQ_CRYPT_PARTIAL) ? 5 : 3;
        std::string e = GbkToUtf8(err);
        strncpy(t->errUtf8, e.c_str(), sizeof(t->errUtf8) - 1);
        t->errUtf8[sizeof(t->errUtf8) - 1] = '\0';
        t->lastTick = GetTickCount64();
    }
    LeaveCriticalSection(&g_bqCryptCs);
    if (g_dispatchEvent) SetEvent(g_dispatchEvent);
    return 0;
}

// 【导出】ApiSetCryptConcurrency - 设置同时在跑的加解密文件数(默认3, 钳制 1~16)
//   调用方: LANFileShareSvc.exe (从 baiqin_config.ini [crypt] max_concurrent 读取)
extern "C" __declspec(dllexport) void ApiSetCryptConcurrency(int n)
{
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    if (n < 1) n = 1;
    if (n > 16) n = 16;
    g_cryptConcurrency = n;
    LeaveCriticalSection(&g_bqCryptCs);
    if (g_dispatchEvent) SetEvent(g_dispatchEvent);
}

// 【导出】ApiSetCryptPolicy - 设置落地策略: 0=strict 严格(不留副本) 1=fallback 降级(允许残留并告警)
//   调用方: LANFileShareSvc.exe (从 baiqin_config.ini [crypt] fallback_policy 读取)
extern "C" __declspec(dllexport) void ApiSetCryptPolicy(int policy)
{
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    g_cryptPolicy = (policy == 1) ? 1 : 0;
    LeaveCriticalSection(&g_bqCryptCs);
}

// 【导出】ApiCryptAsync - 异步加解密(入待调度队列, 由调度器按并发上限分发)
//   kind: 0=加密 1=解密; 返回 {"ok":true,"taskId":"Cxxxx","kind":0|1} 或失败 JSON
extern "C" __declspec(dllexport) int ApiCryptAsync(const char* path, int kind,
                                                   char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    if (kind != 0 && kind != 1)
        return BqCryptFailJson(outJson, outJsonSize, "参数无效", false);

    std::string err;
    std::wstring canon, name;
    int v = BqCryptValidate(path, canon, name, kind == 1, err);
    if (v == -2) return BqCryptFailJson(outJson, outJsonSize, err, true);
    if (v != 0) return BqCryptFailJson(outJson, outJsonSize, err, false);

    if (kind == 0) {
        if (BqHasEncSuffixW(name))
            return BqCryptFailJson(outJson, outJsonSize, "该文件已是加密文件", false);
        std::wstring target = canon + L".enc";
        if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
            return BqCryptFailJson(outJson, outJsonSize, "目标加密文件已存在", false);
    } else {
        if (!BqHasEncSuffixW(name))
            return BqCryptFailJson(outJson, outJsonSize, "该文件不是 .enc 加密文件", false);
        std::wstring plain = BqStripEncSuffixW(canon);
        if (GetFileAttributesW(plain.c_str()) != INVALID_FILE_ATTRIBUTES)
            return BqCryptFailJson(outJson, outJsonSize, "还原后的原文件已存在", false);
    }

    long long totalBytes = BqCryptFileSize(canon);
    BqCryptTask* t = BqCryptMakeTask(canon, kind, 0, totalBytes);
    BqCryptEnqueue(t);
    return snprintf(outJson, outJsonSize, "{\"ok\":true,\"taskId\":\"%s\",\"kind\":%d}",
                    t->taskId, kind);
}

// 批量待处理条目(排序用)
struct BqCryptItem {
    std::wstring canon;
    long long    size;
};

// 【导出】ApiCryptBatchAsync - 批量异步加解密(勾选文件/文件夹递归, 逐条入队)
//   pathsJson: UTF-8 绝对路径 JSON 数组; kind: 0=加密 1=解密
//   前置过滤: 保护名单/已是 .enc/明文 直接不建条目、不计数; 目标冲突登记为失败条目
//   排序: 加密按文件升序(小优先), 解密按文件降序(大优先); 返回 {"ok":true,"total":N}
extern "C" __declspec(dllexport) int ApiCryptBatchAsync(const char* pathsJson, int kind,
                                                        char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    if (kind != 0 && kind != 1)
        return BqCryptFailJson(outJson, outJsonSize, "参数无效", false);
    if (!pathsJson || !pathsJson[0])
        return BqCryptFailJson(outJson, outJsonSize, "参数无效", false);

    std::vector<std::string> paths;
    if (BqCryptParsePathArray(pathsJson, paths) != 0 || paths.empty())
        return BqCryptFailJson(outJson, outJsonSize, "参数无效", false);

    std::vector<std::wstring> collected;
    for (size_t i = 0; i < paths.size(); ++i) {
        std::string err;
        std::wstring canon;
        if (BqCryptResolveRoot(paths[i], canon, err) != 0) continue;
        DWORD attr = GetFileAttributesW(canon.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) continue;
        if (attr & FILE_ATTRIBUTE_DIRECTORY) BqCryptCollectFiles(canon, collected);
        else collected.push_back(canon);
    }

    std::vector<BqCryptItem> eligible;
    for (size_t i = 0; i < collected.size(); ++i) {
        const std::wstring& canon = collected[i];
        DWORD attr = GetFileAttributesW(canon.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        size_t pp = canon.find_last_of(L"\\/");
        std::wstring name = (pp == std::wstring::npos) ? canon : canon.substr(pp + 1);
        std::wstring checkName = (kind == 1) ? BqStripEncSuffixW(name) : name;
        if (BqIsProtectedName(checkName.c_str())) continue;   // 受保护: 不显示、不计数

        if (kind == 0) {
            if (BqHasEncSuffixW(name)) continue;              // 已加密: 跳过, 不显示
            std::wstring target = canon + L".enc";
            if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) {
                BqCryptAddFailed(canon, kind, "目标加密文件已存在");
                continue;
            }
        } else {
            if (!BqHasEncSuffixW(name)) continue;             // 明文: 跳过, 不显示
            std::wstring plain = BqStripEncSuffixW(canon);
            if (GetFileAttributesW(plain.c_str()) != INVALID_FILE_ATTRIBUTES) {
                BqCryptAddFailed(canon, kind, "还原后的原文件已存在");
                continue;
            }
        }
        BqCryptItem item;
        item.canon = canon;
        item.size = BqCryptFileSize(canon);
        eligible.push_back(item);
    }

    if (eligible.empty())
        return BqCryptFailJson(outJson, outJsonSize, "没有可处理的文件", false);

    // 加密升序(小优先), 解密降序(大优先); 同大小保持原顺序(stable_sort)
    if (kind == 0) {
        std::stable_sort(eligible.begin(), eligible.end(),
            [](const BqCryptItem& a, const BqCryptItem& b) { return a.size < b.size; });
    } else {
        std::stable_sort(eligible.begin(), eligible.end(),
            [](const BqCryptItem& a, const BqCryptItem& b) { return a.size > b.size; });
    }

    for (size_t i = 0; i < eligible.size(); ++i) {
        BqCryptTask* t = BqCryptMakeTask(eligible[i].canon, kind, 1, eligible[i].size);
        BqCryptEnqueue(t);
    }
    return snprintf(outJson, outJsonSize, "{\"ok\":true,\"kind\":%d,\"total\":%lld}",
                    kind, (long long)eligible.size());
}

// 【导出】ApiCryptList - 全部加解密任务列表(供 /Uploadqueue/crypdata 轮询)
//   返回 {"ok":true,"tasks":[{seq,taskId,name,kind,status,total,done,percent,err},...]}
extern "C" __declspec(dllexport) int ApiCryptList(char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    BqCryptPurgeExpired();

    std::string out;
    out.reserve(16384);
    out += "{\"ok\":true,\"tasks\":[";
    for (size_t i = 0; i < g_bqCryptTasks.size(); ++i) {
        BqCryptTask* t = g_bqCryptTasks[i];
        long long pct = 0;
        if (t->totalBytes > 0) pct = t->doneBytes * 100 / t->totalBytes;
        if (pct > 100) pct = 100;
        if (t->status == 2) pct = 100;
        std::string name = BqCryptTargetName(t);
        char buf[900];
        snprintf(buf, sizeof(buf),
            "%s{\"seq\":%d,\"taskId\":\"%s\",\"name\":\"%s\",\"kind\":%d,\"status\":%d,"
            "\"batch\":%d,\"total\":%lld,\"done\":%lld,\"percent\":%lld,\"err\":\"%s\"}",
            (i > 0 ? "," : ""),
            t->seq, t->taskId, JsonEscape(name).c_str(), t->kind, t->status,
            t->batch, t->totalBytes, t->doneBytes, pct,
            JsonEscape(t->errUtf8).c_str());
        out += buf;
    }
    out += "]}";
    LeaveCriticalSection(&g_bqCryptCs);

    if ((int)out.size() >= outJsonSize) return -1;
    memcpy(outJson, out.data(), out.size());
    outJson[out.size()] = '\0';
    return (int)out.size();
}

// 【导出】ApiCryptStatus - 只读探测文件是否为本站加密文件（不改变文件）
extern "C" __declspec(dllexport) int ApiCryptStatus(const char* path, char* outJson, int outJsonSize)
{
    if (!outJson || outJsonSize < 128) return -1;
    if (!path || !path[0])
        return BqCryptFailJson(outJson, outJsonSize, "参数无效", false);

    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) return BqCryptFailJson(outJson, outJsonSize, "参数无效", false);
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &wpath[0], wlen);
    wchar_t canonBuf[MAX_PATH * 2];
    DWORD clen = GetFullPathNameW(wpath.c_str(), MAX_PATH * 2, canonBuf, NULL);
    if (clen == 0 || clen >= MAX_PATH * 2)
        return BqCryptFailJson(outJson, outJsonSize, "路径无效", false);
    std::wstring canon(canonBuf, clen);

    HANDLE hSrc = CreateFileW(canon.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hSrc == INVALID_HANDLE_VALUE)
        return BqCryptFailJson(outJson, outJsonSize, "文件不存在", false);
    unsigned char hdr[4 + 1 + 16];
    DWORD rd = 0;
    BOOL readOk = ReadFile(hSrc, hdr, sizeof(hdr), &rd, NULL);
    CloseHandle(hSrc);
    bool encrypted = readOk && rd == sizeof(hdr) &&
                     memcmp(hdr, BQ_CRYPT_MAGIC, 4) == 0 && hdr[4] == BQ_CRYPT_VERSION;
    return snprintf(outJson, outJsonSize, "{\"ok\":true,\"encrypted\":%s}",
                    encrypted ? "true" : "false");
}

// 【导出】ApiCryptIsBusy - 当前是否有排队中/进行中的加解密任务(1=忙, 0=空闲)
//   供宿主掉线时判断: 忙则后台任务继续跑完再由服务收尾退出, 空闲方可优雅退出
extern "C" __declspec(dllexport) int ApiCryptIsBusy(void)
{
    BqCryptCsEnsure();
    EnterCriticalSection(&g_bqCryptCs);
    int busy = (g_bqCryptRunning > 0 || !g_bqCryptPending.empty()) ? 1 : 0;
    LeaveCriticalSection(&g_bqCryptCs);
    return busy;
}
