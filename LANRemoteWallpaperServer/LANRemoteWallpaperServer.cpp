// ===========================================================================
// LANRemoteWallpaperServer.cpp
// 极简 HTTP Web 服务 —— 远程更换桌面壁纸 (纯后台版)
// ---------------------------------------------------------------------------
// 开发环境: Visual Studio 2022 社区版 ("使用 C++ 的桌面开发" workload)
// 字符集:   Unicode
// 源码编码: UTF-8 (带 BOM)
// 子系统:   Windows (无控制台黑窗口、无托盘、无 GUI 窗口)
// 依赖库:   ws2_32.lib, shlwapi.lib (代码内 #pragma comment 自动链接)
// 运行权限: 管理员 (通过项目 manifest 强制要求, 代码内二次检测)
//
// [后台运行说明]
//   1. 编译为 Windows 子系统, 启动即纯后台, 无任何可见窗口
//   2. 运行时不留任何日志 (无文件、无调试器输出, 纯静默运行)
//   3. 关闭程序: 任务管理器结束进程, 或 taskkill /f /im LANRemoteWallpaperServer.exe
//   4. 关键错误 (如权限不足) 通过 MessageBoxW 弹窗提示
//
// [防重复启动说明]
//   1. 通过 Windows 内核互斥锁 (CreateMutexW) 实现单实例检测
//   2. 互斥锁名称带 baiqin 标记, 避免与其他程序冲突
//   3. 不生成本地锁文件, 纯内核对象, 进程退出后操作系统自动回收
//   4. 第二个实例启动时检测到已运行实例, 静默退出
//
// [TCP 稳定性修复]
//   1. 新增 TcpSendAll: 循环 send 直至全部数据发出, 解决 send 只写一次的问题
//   2. 限制最大 HTTP 请求 64KB (MAX_HTTP_REQ_SIZE), 防御恶意大请求
//   3. Content-Length 逐字符安全解析 (uint64_t), 不再使用不安全的 atol
//   4. 所有分支保证 closesocket, 消除句柄泄漏
//   5. 残缺/超时请求直接丢弃, 不进入业务逻辑
//
// [乱码修复说明]
//   1. HTML 页面: 全部改用 std::wostringstream + 宽字符串字面量(L"..."),
//      最后通过 WideToUtf8() 统一转为 UTF-8 字节流发送, 不依赖编译器 /utf-8 开关
//   2. INI 配置:  弃用 WritePrivateProfileStringW/GetPrivateProfileStringW
//      (它们使用系统 ANSI 编码), 改为手动 UTF-8 读写 INI 文件 (带 BOM)
//   3. HTTP 响应: 全部补充 Content-Length 头, 避免部分浏览器渲染不全
//
// [编译修复说明]
//   1. 将 Utf8ToWide/WideToUtf8 前移至 INI/日志函数之前, 修复前向引用编译错误
//   2. 不使用 u8R"(...)" 原始字符串字面量 (需要 C++17+ 且 /utf-8),
//      全部使用 L"..." 宽字符串字面量, 兼容性最佳
//   3. 通过 #pragma comment(linker) 强制 Windows 子系统 + wWinMain 入口点,
//      即使项目属性误设为 Console 子系统也不会报 LNK2001 链接错误
// ===========================================================================

#include <winsock2.h>    // Winsock2 核心 (须在 windows.h 之前包含, 避免宏冲突)
#include <ws2tcpip.h>    // Winsock2 扩展 (inet_pton / inet_ntop 等)
#include <windows.h>     // Windows API 核心
#include <shlwapi.h>
#include <tlhelp32.h>   // CreateToolhelp32Snapshot (检测主服务)     // Shell 轻量工具 (PathFileExistsW / PathRemoveFileSpecW 等)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <cstdint>        // uint64_t (Content-Length 安全解析)
#include <string>
#include <sstream>
#include <vector>

// ---------------------------------------------------------------------------
// 链接依赖库
// ---------------------------------------------------------------------------
#pragma comment(lib, "ws2_32.lib")    // Winsock2 库
#pragma comment(lib, "shlwapi.lib")   // Shell 轻量工具库

// 强制 Windows 子系统 + wWinMain 入口点
// 解决 LNK2001: 无法解析的外部符号 main (项目属性误设为 Console 子系统时)
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup")

// ===========================================================================
// 全局配置
// ===========================================================================

struct Config {
    wchar_t bindIP[64];            // 监听 IP 地址
    int     listenPort;            // 监听端口
    int     mainPort;              // 主远控端口(返回按钮跳转用, 默认7281)
    wchar_t lastPath[MAX_PATH];    // 上次设置的壁纸完整路径
};

Config g_config;  // 全局配置实例

// baiqin 专属互斥锁名称 (避免与其他程序冲突)
static const wchar_t* g_baiqinMutexName = L"Global\\baiqin_LANRemoteWallpaperServer_SingleInstance";

// 最大 HTTP 请求大小 (64KB), 防御恶意大请求导致内存暴涨
static const size_t MAX_HTTP_REQ_SIZE = 64 * 1024;

// ===========================================================================
// 工具函数
// ===========================================================================

// 检查当前进程是否以管理员权限运行
static bool IsRunAsAdmin() {
    BOOL isAdmin = FALSE;
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID adminGroup = nullptr;

    if (AllocateAndInitializeSid(&authority, 2,
            SECURITY_BUILTIN_DOMAIN_RID,
            DOMAIN_ALIAS_RID_ADMINS,
            0, 0, 0, 0, 0, 0, &adminGroup)) {
        if (!CheckTokenMembership(nullptr, adminGroup, &isAdmin))
            isAdmin = FALSE;
        FreeSid(adminGroup);
    }
    return isAdmin != FALSE;
}

// 获取 exe 文件所在目录 (含末尾反斜杠)
static void GetExeDir(wchar_t* dir, size_t bufLen) {
    GetModuleFileNameW(nullptr, dir, (DWORD)bufLen);
    PathRemoveFileSpecW(dir);
    wcscat_s(dir, bufLen, L"\\");
}

// 获取 setting.ini 完整路径
static std::wstring GetIniPath() {
    wchar_t dir[MAX_PATH] = {0};
    GetExeDir(dir, MAX_PATH);
    return std::wstring(dir) + L"setting.ini";
}

// ===========================================================================
// 编码转换函数 (前移至此, 修复前向引用编译错误)
// ===========================================================================

// UTF-8 多字节字符串 -> 宽字符串
static std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
        static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring wide(static_cast<size_t>(len), 0);
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
        static_cast<int>(utf8.size()), &wide[0], len);
    return wide;
}

// 宽字符串 -> UTF-8 多字节字符串
static std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
        static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string utf8(static_cast<size_t>(len), 0);
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
        static_cast<int>(wide.size()), &utf8[0], len, nullptr, nullptr);
    return utf8;
}

// ===========================================================================
// 日志: 编译期空操作 (运行时不留任何日志, 无文件、无调试器输出)
// ===========================================================================

// Log() 编译为空语句, 所有调用在编译期被完全消除
#define Log(...) ((void)0)

// ===========================================================================
// 防重复启动 (baiqin 专属内核互斥锁, 不生成本地锁文件)
// ===========================================================================

// 防止程序重复启动; 返回 true = 首次启动, false = 已有实例在运行
static bool CheckSingleInstance() {
    // 创建 baiqin 专属全局命名互斥锁 (Global 前缀跨会话生效, 需要管理员权限)
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, g_baiqinMutexName);
    if (hMutex == nullptr) {
        Log(L"[错误] 创建 baiqin 互斥锁失败, 错误码: %lu", GetLastError());
        return false;
    }

    // 如果互斥锁已存在, 说明已有实例在运行
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        Log(L"[警告] baiqin 程序已在运行中, 当前实例将退出");
        CloseHandle(hMutex);
        return false;
    }

    // 互斥锁句柄保持打开, 进程退出时操作系统自动释放
    return true;
}

// ===========================================================================
// UTF-8 文件读写 (替代 PrivateProfile 系列, 彻底解决 INI 乱码)
// ===========================================================================

// 读取文件全部内容 (UTF-8, 自动跳过 BOM), 返回 UTF-8 字节流
static std::string ReadFileUtf8(const std::wstring& path) {
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path.c_str(), L"rb") != 0 || !fp)
        return "";

    std::string content;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
        content.append(buf, n);
    fclose(fp);

    // 跳过 UTF-8 BOM (EF BB BF)
    if (content.size() >= 3 &&
        (unsigned char)content[0] == 0xEF &&
        (unsigned char)content[1] == 0xBB &&
        (unsigned char)content[2] == 0xBF) {
        return content.substr(3);
    }
    return content;
}

// 写入文件 (UTF-8, 自动添加 BOM)
static bool WriteFileUtf8(const std::wstring& path, const std::string& content) {
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path.c_str(), L"wb") != 0 || !fp)
        return false;

    unsigned char bom[] = {0xEF, 0xBB, 0xBF};
    fwrite(bom, 1, 3, fp);
    fwrite(content.data(), 1, content.size(), fp);
    fclose(fp);
    return true;
}

// 去除首尾空白
static std::wstring Trim(const std::wstring& s) {
    size_t start = s.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos) return L"";
    size_t end = s.find_last_not_of(L" \t\r\n");
    return s.substr(start, end - start + 1);
}

// 从 INI 宽文本内容中读取指定 section.key 的值
static std::wstring IniGetValue(const std::wstring& content,
        const std::wstring& section,
        const std::wstring& key,
        const std::wstring& defaultValue) {
    std::wistringstream iss(content);
    std::wstring line;
    bool inSection = false;

    while (std::getline(iss, line)) {
        std::wstring trimmed = Trim(line);
        if (trimmed.empty()) continue;

        // 匹配 [section]
        if (trimmed.front() == L'[' && trimmed.back() == L']') {
            std::wstring secName = trimmed.substr(1, trimmed.size() - 2);
            inSection = (Trim(secName) == section);
            continue;
        }

        if (!inSection) continue;

        // 匹配 key=value
        size_t eq = trimmed.find(L'=');
        if (eq == std::wstring::npos) continue;

        std::wstring k = Trim(trimmed.substr(0, eq));
        if (k == key) {
            return Trim(trimmed.substr(eq + 1));
        }
    }
    return defaultValue;
}

// 设置 INI 宽文本内容中指定 section.key 的值 (不存在则追加), 返回新内容
static std::wstring IniSetValue(std::wstring content,
        const std::wstring& section,
        const std::wstring& key,
        const std::wstring& value) {
    // 确保以换行结尾
    if (!content.empty() && content.back() != L'\n')
        content += L"\r\n";

    // 按行拆分
    std::vector<std::wstring> lines;
    {
        std::wistringstream iss(content);
        std::wstring line;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == L'\r')
                line.pop_back();
            lines.push_back(line);
        }
    }

    bool inSection = false;
    bool found = false;
    std::wostringstream result;

    for (size_t i = 0; i < lines.size(); i++) {
        std::wstring trimmed = Trim(lines[i]);
        if (trimmed.empty()) {
            result << L"\r\n";
            continue;
        }

        // 匹配 [section]
        if (trimmed.front() == L'[' && trimmed.back() == L']') {
            // 如果上一个 section 结束但仍未找到 key, 在此插入
            if (inSection && !found) {
                result << key << L"=" << value << L"\r\n";
                found = true;
            }
            std::wstring secName = Trim(trimmed.substr(1, trimmed.size() - 2));
            inSection = (secName == section);
            result << lines[i] << L"\r\n";
            continue;
        }

        if (inSection && !found) {
            size_t eq = trimmed.find(L'=');
            if (eq != std::wstring::npos) {
                std::wstring k = Trim(trimmed.substr(0, eq));
                if (k == key) {
                    // 替换该行的值
                    result << key << L"=" << value << L"\r\n";
                    found = true;
                    continue;
                }
            }
        }

        result << lines[i] << L"\r\n";
    }

    // section 存在但 key 不存在, 在末尾追加
    if (inSection && !found) {
        result << key << L"=" << value << L"\r\n";
        found = true;
    }

    // section 不存在, 追加新 section
    if (!found) {
        result << L"[" << section << L"]\r\n"
               << key << L"=" << value << L"\r\n";
    }

    return result.str();
}

// ===========================================================================
// 配置加载与保存 (使用 UTF-8 INI)
// ===========================================================================


// 检测主服务 LANRemoteControlWebService.exe 是否在运行
static bool IsMainServiceRunning() {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return true; // 查询失败时不误退
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"LANRemoteControlWebService.exe") == 0) {
                found = true; break;
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return found;
}

// 加载配置文件; 不存在则自动生成默认配置
static void LoadOrCreateConfig() {
    std::wstring iniPath = GetIniPath();
    std::string iniRaw = ReadFileUtf8(iniPath);
    std::wstring iniContent = Utf8ToWide(iniRaw);

    // ---- 配置文件不存在或为空时生成默认配置 ----
    if (iniRaw.empty()) {
        iniContent =
            L"[Server]\r\n"
            L"BindIP=0.0.0.0\r\n"
            L"ListenPort=7285\r\n"
            L"MainPort=7281\r\n"
            L"\r\n"
            L"[Wallpaper]\r\n"
            L"LastPath=\r\n";
        WriteFileUtf8(iniPath, WideToUtf8(iniContent));
        Log(L"[配置] 已生成默认配置文件: %s", iniPath.c_str());
    }

    // ---- 读取配置项 ----
    std::wstring bindIP = IniGetValue(iniContent, L"Server", L"BindIP", L"0.0.0.0");
    wcscpy_s(g_config.bindIP, 64, bindIP.c_str());

    std::wstring portStr = IniGetValue(iniContent, L"Server", L"ListenPort", L"7285");
    g_config.listenPort = _wtoi(portStr.c_str());
    std::wstring mainPortStr = IniGetValue(iniContent, L"Server", L"MainPort", L"7281");
    g_config.mainPort = _wtoi(mainPortStr.c_str());

    std::wstring lastPath = IniGetValue(iniContent, L"Wallpaper", L"LastPath", L"");
    wcscpy_s(g_config.lastPath, MAX_PATH, lastPath.c_str());

    Log(L"[配置] 监听 %s:%d", g_config.bindIP, g_config.listenPort);
}

// 保存上次壁纸路径到 INI (UTF-8)
static void SaveLastPath(const std::wstring& path) {
    std::wstring iniPath = GetIniPath();
    std::string iniRaw = ReadFileUtf8(iniPath);
    std::wstring iniContent = Utf8ToWide(iniRaw);
    iniContent = IniSetValue(iniContent, L"Wallpaper", L"LastPath", path);
    WriteFileUtf8(iniPath, WideToUtf8(iniContent));
    wcscpy_s(g_config.lastPath, MAX_PATH, path.c_str());
}

// ===========================================================================
// HTTP 工具函数
// ===========================================================================

// 十六进制字符转数值
static int HexToDec(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// URL 解码 (百分号编码 -> 原始字节, + 转空格)
static std::string UrlDecode(const std::string& src) {
    std::string result;
    result.reserve(src.size());
    for (size_t i = 0; i < src.size(); i++) {
        if (src[i] == '+') {
            result += ' ';
        } else if (src[i] == '%' && i + 2 < src.size()) {
            int hi = HexToDec(src[i + 1]);
            int lo = HexToDec(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                result += static_cast<char>((hi << 4) | lo);
                i += 2;
            } else {
                result += src[i];
            }
        } else {
            result += src[i];
        }
    }
    return result;
}

// 从 POST body 中提取指定参数 (返回 URL 解码后的 UTF-8 字节流)
static std::string ExtractParam(const std::string& body, const std::string& paramName) {
    std::string key = paramName + "=";
    size_t pos = body.find(key);
    if (pos == std::string::npos) return "";
    pos += key.size();
    size_t end = body.find('&', pos);
    if (end == std::string::npos) end = body.size();
    return UrlDecode(body.substr(pos, end - pos));
}

// 在字符串中做大小写不敏感查找
static size_t CaseInsensitiveFind(const std::string& haystack, const std::string& needle) {
    std::string h = haystack, n = needle;
    for (size_t i = 0; i < h.size(); i++)
        h[i] = (char)toupper((unsigned char)h[i]);
    for (size_t i = 0; i < n.size(); i++)
        n[i] = (char)toupper((unsigned char)n[i]);
    return h.find(n);
}

// 循环发送全部 TCP 数据, 解决 send() 只写一次导致浏览器收不全响应的问题
static bool TcpSendAll(SOCKET sock, const char* data, int len) {
    int totalSent = 0;
    while (totalSent < len) {
        int sent = send(sock, data + totalSent, len - totalSent, 0);
        if (sent == SOCKET_ERROR) return false;
        totalSent += sent;
    }
    return true;
}

// ===========================================================================
// 壁纸设置
// ===========================================================================

// 设置桌面壁纸
static bool SetWallpaper(const std::wstring& filePath) {
    if (!PathFileExistsW(filePath.c_str())) {
        Log(L"[错误] 壁纸文件不存在: %s", filePath.c_str());
        return false;
    }

    // 调用 SystemParametersInfoW 设置壁纸
    BOOL result = SystemParametersInfoW(
        SPI_SETDESKWALLPAPER,
        0,
        (PVOID)filePath.c_str(),
        SPIF_UPDATEINIFILE | SPIF_SENDCHANGE
    );

    if (result) {
        Log(L"[成功] 壁纸已更换为: %s", filePath.c_str());
        SaveLastPath(filePath);
    } else {
        Log(L"[错误] 设置壁纸失败, 错误码: %lu", GetLastError());
    }
    return result != FALSE;
}

// ===========================================================================
// HTTP 响应构建 (宽字符串 -> UTF-8, 自动计算 Content-Length)
// ===========================================================================

// 构建 HTTP 响应: 宽字符串 body -> UTF-8, 拼接响应头
static std::string BuildHttpResponse(const std::wstring& body,
        const char* statusLine = "200 OK",
        const char* contentType = "text/html; charset=utf-8") {
    std::string bodyUtf8 = WideToUtf8(body);
    std::ostringstream resp;
    resp << "HTTP/1.1 " << statusLine << "\r\n"
         << "Content-Type: " << contentType << "\r\n"
         << "Content-Length: " << bodyUtf8.size() << "\r\n"
         << "Connection: close\r\n"
         << "\r\n"
         << bodyUtf8;
    return resp.str();
}

// ===========================================================================
// HTML 页面 (全部使用宽字符串字面量, 彻底避免编译器编码依赖)
// ===========================================================================

// 生成首页 HTML 表单页面
static std::string GetIndexPage() {
    // 提取上次壁纸文件名
    const wchar_t* lastFileW = PathFindFileNameW(g_config.lastPath);
    std::wstring lastFile = lastFileW ? lastFileW : L"";

    std::wostringstream html;
    html
    << L"<!DOCTYPE html>\n"
    << L"<html lang=\"zh-CN\">\n"
    << L"<head>\n"
    << L"<meta charset=\"UTF-8\">\n"
    << L"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
    << L"<title>LANRemoteWallpaperServer</title>\n"
    << L"<script>var MAIN_PORT=" << g_config.mainPort << L";</script>\n"
    << L"<style>\n"
    << L"  *{margin:0;padding:0;box-sizing:border-box}\n"
    << L"  body{font-family:'Segoe UI','Microsoft YaHei',sans-serif;"
       L"background:linear-gradient(135deg,#1a1a2e,#16213e,#0f3460);"
       L"min-height:100vh;display:flex;align-items:center;justify-content:center;"
       L"color:#eee}\n"
    << L"  .card{background:rgba(255,255,255,.08);border:1px solid rgba(255,255,255,.15);"
       L"border-radius:16px;padding:40px;width:90%;max-width:480px;"
       L"box-shadow:0 8px 32px rgba(0,0,0,.4)}\n"
    << L"  h1{text-align:center;margin-bottom:8px;font-size:1.6rem}\n"
    << L"  .sub{text-align:center;color:#aaa;margin-bottom:28px;font-size:.85rem}\n"
    << L"  label{display:block;margin-bottom:8px;font-size:.9rem;color:#ccc}\n"
    << L"  input[type=text]{width:100%;padding:12px 14px;"
       L"border:1px solid rgba(255,255,255,.2);border-radius:8px;"
       L"background:rgba(255,255,255,.05);color:#fff;font-size:.95rem;"
       L"margin-bottom:20px;transition:border-color .2s}\n"
    << L"  input[type=text]:focus{border-color:#4facfe;outline:none}\n"
    << L"  button{width:100%;padding:12px;border:none;border-radius:8px;"
       L"background:linear-gradient(135deg,#4facfe,#00f2fe);color:#1a1a2e;"
       L"font-size:1rem;font-weight:600;cursor:pointer;transition:opacity .2s}\n"
    << L"  button:hover{opacity:.85}\n"
    << L"  .info{margin-top:20px;text-align:center;font-size:.8rem;color:#777}\n"
    << L"  .last{margin-top:16px;padding:10px;background:rgba(0,0,0,.2);"
       L"border-radius:6px;font-size:.8rem;color:#999;text-align:center}\n"
    << L"</style>\n"
    << L"</head>\n"
    << L"<body>\n"
    << L"<div class=\"card\">\n"
    << L"  <h1>LANRemoteWallpaperServer</h1>\n"
    << L"  <p class=\"sub\">输入 exe 同目录下的壁纸文件名, 一键远程更换桌面壁纸</p>\n"
    << L"  <a href=\"javascript:backMain()\" style=\"display:block;text-align:center;margin-bottom:18px;text-decoration:none;color:#8fd3ff;font-size:.9rem\">← 返回远控主页</a>\n"
    << L"  <script>function backMain(){window.location.href='http://'+location.hostname+':' + (MAIN_PORT) + '/';}</script>\n"
    << L"  <form action=\"/setwp\" method=\"POST\">\n"
    << L"    <label for=\"filename\">壁纸文件名</label>\n"
    << L"    <input type=\"text\" id=\"filename\" name=\"filename\""
       L" placeholder=\"例如: wallpaper.jpg\" required>\n"
    << L"    <button type=\"submit\">更换壁纸</button>\n"
    << L"  </form>\n";

    if (!lastFile.empty()) {
        html << L"  <div class=\"last\">当前壁纸: " << lastFile << L"</div>\n";
    }

    html
    << L"  <div class=\"info\">LANRemoteWallpaperServer | Port " << g_config.listenPort
       << L"</div>\n"
    << L"</div>\n"
    << L"</body>\n"
    << L"</html>\n";

    return BuildHttpResponse(html.str());
}

// 生成壁纸更换结果页面
static std::string GetResultPage(bool success, const std::string& filename) {
    // 将 UTF-8 文件名转为宽字符串用于 HTML 显示
    std::wstring filenameW = Utf8ToWide(filename);

    std::wostringstream html;
    html
    << L"<!DOCTYPE html>\n"
    << L"<html lang=\"zh-CN\">\n"
    << L"<head>\n"
    << L"<meta charset=\"UTF-8\">\n"
    << L"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
    << L"<title>壁纸设置结果</title>\n"
    << L"<style>\n"
    << L"  *{margin:0;padding:0;box-sizing:border-box}\n"
    << L"  body{font-family:'Segoe UI','Microsoft YaHei',sans-serif;"
       L"background:linear-gradient(135deg,#1a1a2e,#16213e,#0f3460);"
       L"min-height:100vh;display:flex;align-items:center;justify-content:center;"
       L"color:#eee}\n"
    << L"  .card{background:rgba(255,255,255,.08);border:1px solid rgba(255,255,255,.15);"
       L"border-radius:16px;padding:40px;width:90%;max-width:400px;text-align:center;"
       L"box-shadow:0 8px 32px rgba(0,0,0,.4)}\n"
    << L"  h2{margin-bottom:16px;font-size:1.3rem}\n"
    << L"  p{margin-bottom:8px;color:#ccc;font-size:.9rem}\n"
    << L"  a{display:inline-block;margin-top:20px;padding:10px 24px;"
       L"background:linear-gradient(135deg,#4facfe,#00f2fe);color:#1a1a2e;"
       L"text-decoration:none;border-radius:8px;font-weight:600}\n"
    << L"  a:hover{opacity:.85}\n"
    << L"</style>\n"
    << L"</head>\n"
    << L"<body>\n"
    << L"<div class=\"card\">\n";

    if (success) {
        html << L"  <h2>壁纸更换成功</h2>\n"
             << L"  <p>已设置: " << filenameW << L"</p>\n";
    } else {
        html << L"  <h2>壁纸更换失败</h2>\n"
             << L"  <p>文件不存在或设置失败</p>\n"
             << L"  <p>请确认文件名正确且文件位于 exe 同目录下</p>\n";
    }

    html
    << L"  <a href=\"/\">返回首页</a>\n"
    << L"</div>\n"
    << L"</body>\n"
    << L"</html>\n";

    return BuildHttpResponse(html.str());
}

// 生成 404 页面
static std::string GetNotFoundPage() {
    std::wostringstream html;
    html
    << L"<!DOCTYPE html>\n"
    << L"<html lang=\"zh-CN\">\n"
    << L"<head><meta charset=\"UTF-8\"><title>404</title></head>\n"
    << L"<body><h2>404 Not Found</h2><a href=\"/\">返回首页</a></body>\n"
    << L"</html>\n";
    return BuildHttpResponse(html.str(), "404 Not Found");
}

// ===========================================================================
// HTTP 请求处理
// ===========================================================================

// 处理 HTTP 请求, 返回完整 HTTP 响应 (含响应头)
static std::string HandleRequest(const std::string& request) {
    // 解析请求方法
    size_t methodEnd = request.find(' ');
    if (methodEnd == std::string::npos) return GetNotFoundPage();
    std::string method = request.substr(0, methodEnd);

    // 解析路径
    size_t pathEnd = request.find(' ', methodEnd + 1);
    if (pathEnd == std::string::npos) return GetNotFoundPage();
    std::string path = request.substr(methodEnd + 1, pathEnd - methodEnd - 1);

    // ---- GET / : 返回首页表单 ----
    if (method == "GET" && path == "/") {
        return GetIndexPage();
    }

    // ---- GET /favicon.ico : 返回空内容, 避免日志噪音 ----
    if (method == "GET" && path == "/favicon.ico") {
        return "HTTP/1.1 204 No Content\r\n"
               "Content-Length: 0\r\n"
               "Connection: close\r\n"
               "\r\n";
    }

    // ---- POST /setwp : 接收 filename 参数, 执行壁纸更换 ----
    if (method == "POST" && path == "/setwp") {
        // 获取请求 body
        size_t bodyStart = request.find("\r\n\r\n");
        if (bodyStart == std::string::npos) return GetNotFoundPage();
        std::string body = request.substr(bodyStart + 4);

        // 提取 filename 参数 (URL 解码后的 UTF-8 字节流)
        std::string filenameUtf8 = ExtractParam(body, "filename");
        if (filenameUtf8.empty()) {
            Log(L"[请求] 缺少 filename 参数");
            return GetResultPage(false, "");
        }

        // UTF-8 转宽字符
        std::wstring filenameW = Utf8ToWide(filenameUtf8);

        // 构造完整路径 (exe 同目录 + 文件名)
        wchar_t exeDir[MAX_PATH] = {0};
        GetExeDir(exeDir, MAX_PATH);
        std::wstring fullPath = std::wstring(exeDir) + filenameW;

        Log(L"[请求] 收到壁纸更换请求: %s", filenameW.c_str());
        Log(L"[请求] 完整路径: %s", fullPath.c_str());

        // 执行壁纸更换
        bool success = SetWallpaper(fullPath);

        // 返回结果页面
        return GetResultPage(success, filenameUtf8);
    }

    // ---- 其他请求: 404 ----
    return GetNotFoundPage();
}

// ===========================================================================
// 主函数 (Windows 子系统入口, 纯后台无窗口)
// ===========================================================================

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // ---- 防止重复启动 (内核互斥锁, 不生成本地锁文件) ----
    if (!CheckSingleInstance()) {
        return 0;  // 已有实例在运行, 静默退出
    }

    // ---- 依赖主服务: 启动时检测, 主服务未运行则静默退出(双击同样生效) ----
    if (!IsMainServiceRunning()) {
        return 0;
    }

    // ---- 检查管理员权限 ----
    if (!IsRunAsAdmin()) {
        Log(L"[警告] 本程序需要管理员权限运行!");
        MessageBoxW(nullptr,
            L"程序需要管理员权限运行!\n请右键 -> 以管理员身份运行",
            L"权限不足", MB_ICONWARNING);
        return 1;
    }

    // ---- 启动横幅 ----
    Log(L"==========================================");
    Log(L"  LANRemoteWallpaperServer - 远程壁纸服务");
    Log(L"==========================================");

    // ---- 加载配置 ----
    LoadOrCreateConfig();

    // ---- 初始化 Winsock ----
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        Log(L"[错误] Winsock 初始化失败, 错误码: %d", WSAGetLastError());
        return 1;
    }

    // ---- 创建监听 socket ----
    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET) {
        Log(L"[错误] 创建 socket 失败, 错误码: %d", WSAGetLastError());
        WSACleanup();
        return 1;
    }

    // 允许端口复用 (避免 TIME_WAIT 导致 bind 失败)
    BOOL reuse = TRUE;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    // ---- 绑定地址 ----
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)g_config.listenPort);

    // 将 wchar_t IP 转为 char (inet_pton 需要 char*)
    char ipA[64] = {0};
    WideCharToMultiByte(CP_ACP, 0, g_config.bindIP, -1, ipA, 64, nullptr, nullptr);

    if (wcscmp(g_config.bindIP, L"0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        if (inet_pton(AF_INET, ipA, &addr.sin_addr) <= 0) {
            Log(L"[错误] 无效的 IP 地址: %s", g_config.bindIP);
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        }
    }

    if (bind(listenSock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        Log(L"[错误] 绑定地址失败, 错误码: %d", WSAGetLastError());
        closesocket(listenSock);
        WSACleanup();
        return 1;
    }

    // ---- 开始监听 ----
    if (listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
        Log(L"[错误] 监听失败, 错误码: %d", WSAGetLastError());
        closesocket(listenSock);
        WSACleanup();
        return 1;
    }

    Log(L"[服务] HTTP 服务已启动, 监听 %s:%d", g_config.bindIP, g_config.listenPort);
    Log(L"[服务] 浏览器访问 http://localhost:%d/ 更换壁纸", g_config.listenPort);
    Log(L"[服务] 关闭程序: 任务管理器结束 LANRemoteWallpaperServer.exe");

    // ---- 主循环: select 轮询接受连接, 每~4.13s检测主服务, 主服务退出则本服务优雅退出 ----
    int mainCheckTick = 0;
    bool shouldExit = false;
    while (!shouldExit) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(listenSock, &rfds);
        TIMEVAL tv;
        tv.tv_sec = 0;
        tv.tv_usec = 500000;  // 500ms 超时
        int sel = select(0, &rfds, NULL, NULL, &tv);
        if (sel == 0) {
            // 超时: 累计, 每8次(~4.13s)检测一次主服务
            if (++mainCheckTick >= 8) {
                mainCheckTick = 0;
                if (!IsMainServiceRunning()) {
                    Log(L"[退出] 检测到主服务已退出, 壁纸服务即将关闭");
                    shouldExit = true;
                }
            }
            continue;
        }
        if (sel == SOCKET_ERROR) continue;

        sockaddr_in clientAddr = {};
        int clientLen = sizeof(clientAddr);
        SOCKET clientSock = accept(listenSock, (sockaddr*)&clientAddr, &clientLen);

        if (clientSock == INVALID_SOCKET) {
            continue;
        }

        // 设置接收超时 (5 秒), 防止慢客户端阻塞服务
        DWORD timeout = 5000;
        setsockopt(clientSock, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));

        // 接收请求数据
        std::string requestData;
        char buffer[4096];
        bool requestComplete = false;

        while (true) {
            int bytesRecv = recv(clientSock, buffer, sizeof(buffer) - 1, 0);
            if (bytesRecv <= 0) break;  // 超时或连接断开, 丢弃请求

            buffer[bytesRecv] = '\0';
            requestData += buffer;

            // 防御恶意大请求: 超过 64KB 直接丢弃
            if (requestData.size() > MAX_HTTP_REQ_SIZE) break;

            // 检查是否已接收到完整 HTTP 请求头
            size_t headerEnd = requestData.find("\r\n\r\n");
            if (headerEnd == std::string::npos) continue;

            // 检查 Content-Length (POST 请求需要等待完整 body)
            size_t clPos = CaseInsensitiveFind(requestData, "Content-Length:");
            if (clPos != std::string::npos) {
                // 安全解析 Content-Length (逐字符, uint64_t, 避免数值溢出)
                size_t valStart = clPos + 15;  // strlen("Content-Length:")
                while (valStart < requestData.size() &&
                       (requestData[valStart] == ' ' || requestData[valStart] == '\t'))
                    valStart++;

                uint64_t contentLen = 0;
                bool clValid = true;
                for (size_t i = valStart; i < requestData.size(); i++) {
                    if (requestData[i] >= '0' && requestData[i] <= '9') {
                        contentLen = contentLen * 10 + (uint64_t)(requestData[i] - '0');
                        if (contentLen > MAX_HTTP_REQ_SIZE) {
                            clValid = false;
                            break;
                        }
                    } else {
                        break;
                    }
                }

                if (!clValid) break;  // Content-Length 过大, 丢弃请求

                // 计算已接收的 body 长度
                size_t bodyStart = headerEnd + 4;
                size_t bodyRecv = requestData.size() - bodyStart;

                // body 还没接收完, 继续接收
                if (bodyRecv < contentLen) continue;
            }
            requestComplete = true;
            break;  // 请求已完整
        }

        // 处理请求并发送响应 (仅处理完整请求, 残缺/超时/过大请求直接丢弃)
        if (requestComplete && !requestData.empty()) {
            std::string response = HandleRequest(requestData);
            TcpSendAll(clientSock, response.c_str(), (int)response.size());
        }

        // 关闭连接 (所有分支都保证 closesocket, 消除句柄泄漏)
        shutdown(clientSock, SD_BOTH);
        closesocket(clientSock);
    }

    // 清理 (理论上不会到达这里, 除非循环被中断)
    closesocket(listenSock);
    WSACleanup();
    return 0;
}
