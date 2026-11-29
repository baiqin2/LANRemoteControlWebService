// ===========================================================================
// BaiqinProcessManagement.cpp
// 极简 HTTP Web 服务 —— 远程进程管理 (纯后台版)
// ---------------------------------------------------------------------------
// v2.0 (2026-10-24) 一键挂起系统进程保护:
//   - 新增系统进程自动保护规则 (会话0 / SYSTEM 账户进程自动跳过)
//   - 默认白名单扩充 Win10/Win11 系统核心进程 (见 BaiqinProcessManagementConfig.h)
//   - /api/suspendall 返回 protected 字段, 页面 toast 显示"受保护跳过=N"
// 开发环境: Visual Studio 2022 社区版 ("使用 C++ 的桌面开发" workload)
// 字符集:   Unicode
// 源码编码: UTF-8 (带 BOM)
// 子系统:   Windows (无控制台黑窗口、无托盘、无 GUI 窗口)
// 依赖库:   ws2_32.lib, shlwapi.lib (代码内 #pragma comment 自动链接)
//           ntdll 接口 (挂起/恢复/进程信息查询) 运行时动态解析, 无需 ntdll.lib
// 运行权限: 管理员 (代码内检测, 以确保能挂起/恢复/结束任意进程)
//
// [后台运行说明]
//   1. 编译为 Windows 子系统, 启动即纯后台, 无任何可见窗口
//   2. 关闭程序: 由主管理端 BaiqinLANRemoteControlMaster.exe 拉起/停止
//   3. 关键错误 (如权限不足) 通过 MessageBoxW 弹窗提示
//
// [依赖主服务说明]
//   1. 启动时检测 LANRemoteControlWebService.exe 是否在运行, 未运行则静默退出
//   2. 运行期间每 ~4.13 秒检测一次主服务, 主服务退出则本服务优雅退出
//   3. 双击本 exe 也遵循同一规则
//
// [端口]
//   默认 7279, 从 baiqin_config.ini [Server] ProcessMgmtPort 读取
//
// [进程列表过滤]
//   排除项 (不枚举到列表 + 一键挂起时过滤) 已统一迁移到配置头文件:
//           BaiqinProcessManagementConfig.h (与本文件同目录, 硬编码维护)
//   当前默认排除: 本进程 BaiqinProcessManagement.exe
//           LANRemoteControlWebService.exe
//           LANFileShareSvc.exe
//           LANRemoteWallpaperServer.exe
//           BaiqinKeyboardLogger.exe
//   允许显示: BaiqinLANRemoteControlMaster.exe (管理端窗口)
//
// [防重复挂起] (2026-09 新增)
//   1. 底层工具函数 IsProcessSuspended(pid):
//      调用 ntdll 进程信息查询接口 (NtQuerySystemInformation + SystemProcessInformation,
//      即 ntdll 对外的进程信息查询导出; ntdll 无 NtQueryProcessInformation 导出符号)
//      遍历目标进程全部线程, 任一线程 ThreadState=Waiting 且 WaitReason=WrSuspended
//      即判定该进程处于挂起状态
//   2. 单条挂起 /api/action?type=suspend: 已挂起 -> 不执行 NtSuspendProcess,
//      返回 {"ok":true,"isAlreadySuspended":true,"error":"该进程已经是挂起状态,无需重复操作"}
//      查询状态失败 (权限不足/进程刚销毁) 自动降级: 直接尝试挂起, 不阻断业务
//   3. 批量挂起 /api/suspendall: 已挂起的进程跳过 (不重复 NtSuspendProcess),
//      返回 {"ok":true,"success":N,"denied":M,"skipped":S}
//   4. 恢复 (单条/批量) 幂等: OpResumeFlush 至多 3 次 NtResumeProcess 把挂起计数
//      刷到 0, 解决"挂起计数 >=2 -> 恢复后仍冻结 -> 外壳被重启" (v2.6)
//
// [一键全部挂起/恢复] (2026-09 新增)
//   1. 页面顶部圆形emoji按钮: ⏸️=/api/suspendall, ▶=/api/resumeall, 🚫=/api/killall
//      (🚫 一键强行终止: 终止除 自身/宿主/Windows核心进程/终止白名单 外的所有进程;
//       终止白名单独立于挂起白名单, 见 [kill_protect])
//   2. 挂起全部: 跳过受保护名单进程 (BaiqinProcessManagementConfig.h 的 EXCLUDE_EXES,
//      不挂起/不计数/不弹错误toast, 计入 protected)
//   3. 恢复全部: 包含受保护名单进程在内全部执行 NtResumeProcess (原版行为)
//   4. 接口返回: {"ok":true,"success":成功个数,"denied":拒绝访问个数,"skipped":已挂起跳过个数}
//   5. toast复用 .bq-toast (1630ms, pointer-events:none)
//
// ===========================================================================

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>
#include <shlwapi.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <cstdint>
#include <string>
#include <sstream>
#include <vector>

// ---- 排除程序配置区 (硬编码维护, 详见该头文件说明) ----
// 作用: 1. 下列 exe 不枚举到进程列表  2. 一键挂起时过滤下列 exe
#include "BaiqinProcessManagementConfig.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shlwapi.lib")

#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup")

// ---- ntdll 接口 (挂起/恢复/进程信息查询, 运行时动态解析) ----
// 采用 GetProcAddress 动态解析 (ntdll.dll 在任何 Windows 进程中都必然已加载):
//   1. 无需 ntdll.lib 导入库, 简化工程配置
//   2. 避免 VS2022 新版 IntelliSense linter 的 "未找到函数定义" 误报
//   3. 解析失败 (理论极小概率) 时相关接口按失败降级, 不会崩溃
typedef NTSTATUS (NTAPI *BqFnNtSuspendProcess)(HANDLE ProcessHandle);
typedef NTSTATUS (NTAPI *BqFnNtResumeProcess)(HANDLE ProcessHandle);
typedef ULONG    (NTAPI *BqFnRtlNtStatusToDosError)(NTSTATUS Status);
typedef NTSTATUS (NTAPI *BqFnNtQuerySystemInformation)(
    ULONG  SystemInformationClass,      // 传 SystemProcessInformation(5)
    PVOID  SystemInformation,           // 输出缓冲区, 可为 nullptr 探测所需长度
    ULONG  SystemInformationLength,
    PULONG ReturnLength);

static BqFnNtSuspendProcess         g_pfnNtSuspendProcess         = nullptr;
static BqFnNtResumeProcess          g_pfnNtResumeProcess          = nullptr;
static BqFnRtlNtStatusToDosError    g_pfnRtlNtStatusToDosError    = nullptr;
static BqFnNtQuerySystemInformation g_pfnNtQuerySystemInformation = nullptr;

// 解析 ntdll 导出函数 (幂等; 在 wWinMain 启动时调用一次)
static void BqResolveNtdllApis() {
    if (g_pfnNtSuspendProcess) return;   // 已解析过
    HMODULE h = GetModuleHandleW(L"ntdll.dll");
    if (!h) return;
    g_pfnNtSuspendProcess =
        (BqFnNtSuspendProcess)(void*)GetProcAddress(h, "NtSuspendProcess");
    g_pfnNtResumeProcess =
        (BqFnNtResumeProcess)(void*)GetProcAddress(h, "NtResumeProcess");
    g_pfnRtlNtStatusToDosError =
        (BqFnRtlNtStatusToDosError)(void*)GetProcAddress(h, "RtlNtStatusToDosError");
    g_pfnNtQuerySystemInformation =
        (BqFnNtQuerySystemInformation)(void*)GetProcAddress(h, "NtQuerySystemInformation");
}

// ===========================================================================
// 全局配置
// ===========================================================================

static const wchar_t* INI_FILENAME = L"baiqin_config.ini";
static const wchar_t* SELF_EXE     = L"BaiqinProcessManagement.exe";
// EXCLUDE_EXES / EXCLUDE_COUNT 已迁移至 BaiqinProcessManagementConfig.h 配置区

static struct {
    wchar_t bindIP[64];
    int     listenPort;
    int     mainPort;       // 主远控端口 (返回按钮跳转用)
} g_cfg;

static const size_t MAX_HTTP_REQ_SIZE = 64 * 1024;

// ===========================================================================
// 编码转换
// ===========================================================================

static std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
        (int)utf8.size(), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w((size_t)len, 0);
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &w[0], len);
    return w;
}

static std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
        (int)wide.size(), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string s((size_t)len, 0);
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), (int)wide.size(), &s[0], len, nullptr, nullptr);
    return s;
}

// ===========================================================================
// 工具: 获取 exe 所在目录
// ===========================================================================

static std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    PathRemoveFileSpecW(buf);
    std::wstring d = buf;
    if (!d.empty() && d.back() != L'\\') d += L'\\';
    return d;
}

static std::wstring GetIniPath() {
    return GetExeDir() + INI_FILENAME;
}

// ===========================================================================
// 读取 ini 文件 (自动识别编码: UTF-16LE / UTF-16BE / UTF-8)
//   说明: Master 用 WritePrivateProfileStringW 写 baiqin_config.ini 时,
//         文件是 UTF-16LE(BOM FF FE); 旧实现按 UTF-8 直读会全部乱码,
//         导致 [suspend_protect] / [Server] 等段永远解析不到。
//         此处识别 BOM 后统一转成 UTF-8 文本返回, 下游解析器行为不变。
// ===========================================================================

static std::string ReadFileUtf8(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "";
    DWORD size = GetFileSize(h, nullptr);
    if (size == INVALID_FILE_SIZE || size == 0) { CloseHandle(h); return ""; }
    std::string data(size, 0);
    DWORD read = 0;
    BOOL ok = ReadFile(h, &data[0], size, &read, nullptr);
    CloseHandle(h);
    if (!ok) return "";
    data.resize(read);

    // UTF-16LE (FF FE)
    if (data.size() >= 2 && (unsigned char)data[0]==0xFF &&
        (unsigned char)data[1]==0xFE) {
        std::wstring w((size_t)((data.size()-2)/2), 0);
        for (size_t i = 2, j = 0; i+1 < data.size(); i += 2, j++)
            w[j] = (wchar_t)((unsigned char)data[i] | ((unsigned char)data[i+1] << 8));
        return WideToUtf8(w);
    }
    // UTF-16BE (FE FF)
    if (data.size() >= 2 && (unsigned char)data[0]==0xFE &&
        (unsigned char)data[1]==0xFF) {
        std::wstring w((size_t)((data.size()-2)/2), 0);
        for (size_t i = 2, j = 0; i+1 < data.size(); i += 2, j++)
            w[j] = (wchar_t)(((unsigned char)data[i] << 8) | (unsigned char)data[i+1]);
        return WideToUtf8(w);
    }
    // UTF-8 BOM (EF BB BF)
    if (data.size() >= 3 && (unsigned char)data[0]==0xEF &&
        (unsigned char)data[1]==0xBB && (unsigned char)data[2]==0xBF) {
        data.erase(0, 3);
    }
    return data;
}

// ===========================================================================
// 解析 ini 中的 int / wstring 值 (手动解析, 支持 UTF-8)
// ===========================================================================

static std::wstring IniGetWide(const std::string& iniRaw,
        const std::wstring& section, const std::wstring& key,
        const std::wstring& def) {
    std::wstring all = Utf8ToWide(iniRaw);
    // 统一行尾
    for (auto& c : all) { if (c == L'\r') c = L'\n'; }
    size_t pos = 0;
    while (pos < all.size()) {
        size_t nl = all.find(L'\n', pos);
        if (nl == std::wstring::npos) nl = all.size();
        std::wstring line = all.substr(pos, nl - pos);
        // trim
        size_t a = line.find_first_not_of(L" \t");
        size_t b = line.find_last_not_of(L" \t");
        if (a != std::wstring::npos) line = line.substr(a, b - a + 1);
        else line.clear();

        if (!line.empty() && line[0] == L'[') {
            size_t rb = line.find(L']');
            if (rb != std::wstring::npos) {
                std::wstring sec = line.substr(1, rb - 1);
                if (_wcsicmp(sec.c_str(), section.c_str()) == 0) {
                    // 读取后续行直到下一个 [
                    size_t p2 = nl + 1;
                    while (p2 < all.size()) {
                        size_t nl2 = all.find(L'\n', p2);
                        if (nl2 == std::wstring::npos) nl2 = all.size();
                        std::wstring l2 = all.substr(p2, nl2 - p2);
                        size_t a2 = l2.find_first_not_of(L" \t");
                        size_t b2 = l2.find_last_not_of(L" \t");
                        if (a2 != std::wstring::npos) l2 = l2.substr(a2, b2 - a2 + 1);
                        else l2.clear();
                        if (!l2.empty() && l2[0] == L'[') break;
                        size_t eq = l2.find(L'=');
                        if (eq != std::wstring::npos) {
                            std::wstring k = l2.substr(0, eq);
                            std::wstring v = l2.substr(eq + 1);
                            // trim k
                            size_t ka = k.find_first_not_of(L" \t");
                            size_t kb = k.find_last_not_of(L" \t");
                            if (ka != std::wstring::npos) k = k.substr(ka, kb - ka + 1);
                            if (_wcsicmp(k.c_str(), key.c_str()) == 0) {
                                size_t va = v.find_first_not_of(L" \t");
                                size_t vb = v.find_last_not_of(L" \t");
                                if (va != std::wstring::npos) v = v.substr(va, vb - va + 1);
                                return v;
                            }
                        }
                        p2 = nl2 + 1;
                    }
                }
            }
        }
        pos = nl + 1;
    }
    return def;
}

static int IniGetInt(const std::string& iniRaw,
        const std::wstring& section, const std::wstring& key, int def) {
    std::wstring v = IniGetWide(iniRaw, section, key, L"");
    if (v.empty()) return def;
    return _wtoi(v.c_str());
}

// 判断 ini 文本中是否存在某段 (段头不区分大小写, 行首/行尾空白被忽略)
static bool IniHasSection(const std::string& iniRaw,
        const std::wstring& section) {
    std::wstring all = Utf8ToWide(iniRaw);
    for (auto& c : all) { if (c == L'\r') c = L'\n'; }
    size_t pos = 0;
    while (pos < all.size()) {
        size_t nl = all.find(L'\n', pos);
        if (nl == std::wstring::npos) nl = all.size();
        std::wstring line = all.substr(pos, nl - pos);
        size_t a = line.find_first_not_of(L" \t");
        size_t b = line.find_last_not_of(L" \t");
        if (a != std::wstring::npos) line = line.substr(a, b - a + 1);
        if (!line.empty() && line[0] == L'[') {
            size_t rb = line.find(L']');
            if (rb != std::wstring::npos &&
                _wcsicmp(line.substr(1, rb - 1).c_str(), section.c_str()) == 0) return true;
        }
        pos = nl + 1;
    }
    return false;
}

// 首次运行自动补齐指定段:
//   - baiqin_config.ini 已存在但缺少该段 -> 在文件末尾自动追加该段及默认可选名单,
//     后续客户可自行增删;
//   - 该段已存在(即使为空) -> 不再写入, 尊重客户已有配置;
//   - 追加内容按原文件编码写入: UTF-16LE/BE 文件追加同编码, 其余追加 UTF-8/ASCII,
//     保证 Master/Master2(GetPrivateProfileStringW) 等组件读取不受影响;
//   - 文件不存在时以 UTF-16LE(BOM) 新建 (与 Master 写入格式一致)。
static void EnsureIniSection(const std::wstring& section, const char* text) {
    std::wstring path = GetIniPath();

    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool exists = (h != INVALID_HANDLE_VALUE);
    std::string raw;
    if (exists) {
        DWORD size = GetFileSize(h, nullptr);
        if (size != INVALID_FILE_SIZE && size > 0) {
            raw.resize(size);
            DWORD rd = 0;
            if (!ReadFile(h, &raw[0], size, &rd, nullptr)) {   // 读失败: 本次跳过自动补齐
                CloseHandle(h);
                return;
            }
            raw.resize(rd);
        }
        CloseHandle(h);
    }
    if (exists && IniHasSection(ReadFileUtf8(path), section)) return;
    (void)section;   // section 仅用于幂等判定, 追加文本由调用方提供
    // 追加文本 (ASCII, 所有编码下均安全)

    // 新文件 -> UTF-16LE + BOM; 既有文件 -> 按原编码追加 (不再写 BOM)
    bool utf16le = exists && raw.size() >= 2 && (unsigned char)raw[0]==0xFF && (unsigned char)raw[1]==0xFE;
    bool utf16be = exists && raw.size() >= 2 && (unsigned char)raw[0]==0xFE && (unsigned char)raw[1]==0xFF;
    std::string out;
    if (utf16le || utf16be || !exists) {
        // UTF-16 编码追加 (新文件带 BOM; 既有 UTF-16 文件不带 BOM)
        std::wstring w;
        for (const char* q = text; *q; q++) w += (wchar_t)(unsigned char)*q;
        if (!exists) { out += (char)0xFF; out += (char)0xFE; }   // BOM (仅新文件)
        for (const wchar_t& ch : w) {
            if (utf16be) { out += (char)((ch >> 8) & 0xFF); out += (char)(ch & 0xFF); }
            else         { out += (char)(ch & 0xFF);        out += (char)((ch >> 8) & 0xFF); }
        }
    } else {
        out = std::string(text);   // 既有 ANSI/UTF-8 文件: 直接追加原样
    }

    HANDLE hw = CreateFileW(path.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hw == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    if (!WriteFile(hw, out.data(), (DWORD)out.size(), &written, nullptr)) {
        CloseHandle(hw);   // 写失败: 保持原文件不变, 下次启动再试
        return;
    }
    CloseHandle(hw);
}

// 首次运行自动补齐 [suspend_protect] 段 (挂起白名单, 默认可选名单)
static void EnsureIniProtectSection() {
    static const char* text =
        "\r\n; [suspend_protect] one-click-suspend protected list (auto-added)\r\n"
        "; add more: press Enter for a new line, then ProtectN+1=xxx.exe\r\n"
        "[suspend_protect]\r\n"
        "Protect1=svchost.exe\r\n"
        "Protect2=explorer.exe\r\n"
        "Protect3=fontdrvhost.exe\r\n";
    EnsureIniSection(INI_PROTECT_SECTION, text);
}

// 首次运行自动补齐 [kill_protect] 段 (一键终止过滤名单, 独立于挂起白名单)
// 干净模板: 纯 ASCII 注释 (任何编码下都不会乱码) + 仅预填 3 个可选系统进程;
// 【不含柏钦宿主进程】宿主进程由头文件 KILL_EXCLUDE_EXES 硬编码锁死,
// 不进入 ini, 也不受 ini 增删影响; 客户在此段新增的进程为额外的一键终止过滤名单。
static void EnsureIniKillSection() {
    static const char* text =
        "\r\n; [kill_protect] force-kill filter list (optional, auto-added)\r\n"
        "; processes here are NOT terminated by the one-click FORCE-KILL\r\n"
        "; INDEPENDENT from [suspend_protect]. Host processes (Baiqin suite)\r\n"
        "; are hardcoded in KILL_EXCLUDE_EXES - NOT configurable here.\r\n"
        "; add more: press Enter for a new line, then ProtectN+1=xxx.exe\r\n"
        "[kill_protect]\r\n"
        "Protect1=svchost.exe\r\n"
        "Protect2=explorer.exe\r\n"
        "Protect3=fontdrvhost.exe\r\n"
        "Protect4=dllhost.exe\r\n";
    EnsureIniSection(INI_KILL_SECTION, text);
}

// ===========================================================================
// ini 可选保护名单 (baiqin_config.ini [suspend_protect] Protect1..N)
//   代码默认值为空: 不预填; 由交付包"配套默认 ini"提供初始内容;
//   客户新增一行 ProtectN+1=进程名.exe 即新增一个受保护进程 (每行一个, 以此类推);
//   每次一键挂起前重新读取, 改完保存即生效, 无需重启服务。
// ===========================================================================

static std::vector<std::wstring> g_iniProtected;   // ini 可选保护名单 (运行时)

static void LoadIniProtectedList() {
    g_iniProtected.clear();
    std::string iniRaw = ReadFileUtf8(GetIniPath());
    if (iniRaw.empty()) return;
    for (int i = 1; ; i++) {
        std::wstring key = std::wstring(INI_PROTECT_KEY_PREFIX) + std::to_wstring(i);
        std::wstring v = IniGetWide(iniRaw, INI_PROTECT_SECTION, key, L"");
        if (v.empty()) break;   // 编号连续, 读到空值即结束 (新增请追加到末尾)
        g_iniProtected.push_back(v);
    }
}

// ===========================================================================
// ini 终止过滤白名单 (baiqin_config.ini [kill_protect] Protect1..N)
//   与挂起白名单 [suspend_protect] 完全独立, 互不共用;
//   代码默认值为空; 每次一键终止前重新读取, 改完保存即生效, 无需重启服务。
// ===========================================================================

static std::vector<std::wstring> g_killProtected;   // ini 终止白名单 (运行时)

static void LoadKillProtectedList() {
    g_killProtected.clear();
    std::string iniRaw = ReadFileUtf8(GetIniPath());
    if (iniRaw.empty()) return;
    for (int i = 1; ; i++) {
        std::wstring key = std::wstring(INI_KILL_KEY_PREFIX) + std::to_wstring(i);
        std::wstring v = IniGetWide(iniRaw, INI_KILL_SECTION, key, L"");
        if (v.empty()) break;   // 编号连续, 读到空值即结束 (新增请追加到末尾)
        g_killProtected.push_back(v);
    }
}

// ===========================================================================
// 加载配置
// ===========================================================================

static void LoadConfig() {
    wcsncpy_s(g_cfg.bindIP, L"0.0.0.0", _TRUNCATE);
    g_cfg.listenPort = 7279;
    g_cfg.mainPort   = 7281;

    EnsureIniProtectSection();  // 首次运行自动补齐 [suspend_protect] 段 (幂等)
    EnsureIniKillSection();     // 首次运行自动补齐 [kill_protect] 段 (幂等)
    std::string iniRaw = ReadFileUtf8(GetIniPath());
    if (iniRaw.empty()) return;
    LoadIniProtectedList();     // 加载 ini 可选保护名单 (挂起前还会重读, 此处保证列表/显示同步)

    std::wstring ip = IniGetWide(iniRaw, L"Server", L"IP", L"");
    if (!ip.empty()) wcsncpy_s(g_cfg.bindIP, ip.c_str(), _TRUNCATE);

    g_cfg.listenPort = IniGetInt(iniRaw, L"Server", L"ProcessMgmtPort", 7279);
    g_cfg.mainPort   = IniGetInt(iniRaw, L"Server", L"Port", 7281);
}

// ===========================================================================
// 检测主服务
// ===========================================================================

static bool IsMainServiceRunning() {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return true;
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

// ===========================================================================
// 防重复启动
// ===========================================================================

static bool CheckSingleInstance() {
    HANDLE m = CreateMutexW(nullptr, FALSE, L"Global\\BaiqinProcessManagement_Single");
    if (m && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(m);
        return false;
    }
    return true;
}

// ===========================================================================
// 管理员权限
// ===========================================================================

static bool IsRunAsAdmin() {
    BOOL admin = FALSE;
    PSID ps = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
            DOMAIN_ALIAS_RID_ADMINS, 0,0,0,0,0,0, &ps)) {
        if (!CheckTokenMembership(nullptr, ps, &admin)) admin = FALSE;
        FreeSid(ps);
    }
    return admin == TRUE;
}

// ===========================================================================
// 进程列表枚举
// ===========================================================================

struct ProcItem {
    DWORD pid = 0;          // 默认初始化, 消除 C26495
    std::wstring name;
    std::wstring title;   // 占位
    bool suspended = false;
};

// 受保护名单判定 (显示过滤 + 一键挂起保护共用):
//   ① 硬编码业务名单 EXCLUDE_EXES
//   ② 硬编码共用白名单 SYSTEM_CORE_LOCKED (系统核心 + 桌面 Shell 依赖宿主;
//      挂起与终止双生效, 头文件手动添加即生效, 见 Config.h)
//   ③ ini 可选名单 g_iniProtected ([suspend_protect] Protect1..N)
// 命中任一条 => 不显示在列表 / 不参与一键挂起
static bool IsExcluded(const std::wstring& exe) {
    for (int i = 0; i < EXCLUDE_COUNT; i++) {
        if (_wcsicmp(exe.c_str(), EXCLUDE_EXES[i]) == 0) return true;
    }
    for (int i = 0; i < SYSTEM_CORE_COUNT; i++) {
        if (_wcsicmp(exe.c_str(), SYSTEM_CORE_LOCKED[i]) == 0) return true;
    }
    for (const std::wstring& p : g_iniProtected) {
        if (_wcsicmp(exe.c_str(), p.c_str()) == 0) return true;
    }
    return false;
}

// 一键挂起保护判定 (v2.0 新增"系统进程自动保护"):
//   ① 头文件白名单 (EXCLUDE_EXES) 命中 -> 受保护
//   ② 会话 0 (系统服务会话, Windows 核心进程几乎都在此) -> 自动受保护
//   ③ 以 SYSTEM 账户运行的进程 (S-1-5-18) -> 自动受保护
// 命中任一条即不挂起, 防止系统核心进程被挂起导致关机/注销卡转圈;
// ②③ 为自动规则, 无需维护名单, Win10/Win11 及未来新增系统进程自动覆盖
static bool IsProtectedProcess(DWORD pid, const std::wstring& name) {
    if (IsExcluded(name)) return true;                 // ① 白名单
    DWORD session = 0;
    if (ProcessIdToSessionId(pid, &session) && session == 0) return true;  // ② 会话0
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    BYTE buf[sizeof(TOKEN_USER) + 128] = { 0 };        // SID 可变长, 留 128 字节余量
    DWORD len = 0;
    bool sys = false;
    if (GetTokenInformation(h, TokenUser, buf, (DWORD)sizeof(buf), &len)) {
        TOKEN_USER* tu = (TOKEN_USER*)buf;
        if (tu->User.Sid && IsWellKnownSid(tu->User.Sid, WinLocalSystemSid)) sys = true; // ③ SYSTEM
    }
    CloseHandle(h);
    return sys;
}

static std::vector<ProcItem> EnumProcesses() {
    std::vector<ProcItem> list;
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return list;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            std::wstring exe = pe.szExeFile;
            if (IsExcluded(exe)) continue;
            ProcItem it;
            it.pid = pe.th32ProcessID;
            it.name = exe;
            it.suspended = false;
            list.push_back(it);
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return list;
}

// ===========================================================================
// 进程操作: 挂起 / 恢复 / 结束
// ===========================================================================

// 操作结果: ok=是否成功; err=失败原因(宽字符), 成功时为空
struct OpResult {
    bool ok;
    std::wstring err;
};

// Win32 错误码 -> 可读文案
static std::wstring WinErrText(DWORD code) {
    LPWSTR p = nullptr;
    DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPWSTR)&p, 0, nullptr);
    std::wstring s;
    if (n && p) {
        s.assign(p, n);
        while (!s.empty() && (s.back()==L'\r'||s.back()==L'\n'||
                             s.back()==L' '||s.back()==L'\t')) s.pop_back();
    }
    if (p) LocalFree(p);
    if (s.empty()) {
        wchar_t b[64] = {0};
        swprintf_s(b, 64, L"错误代码 %lu", (unsigned long)code);
        s = b;
    }
    return s;
}

// deniedOut(可选): 失败时输出是否为"拒绝访问"(ERROR_ACCESS_DENIED),
//                   供一键全部挂起/恢复统计使用; 传 nullptr 时行为与原版完全一致
static OpResult OpSuspend(DWORD pid, bool* deniedOut = nullptr) {
    if (deniedOut) *deniedOut = false;
    if (!g_pfnNtSuspendProcess) return { false, L"ntdll 接口不可用" };
    HANDLE h = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, pid);
    if (!h) {
        DWORD e = GetLastError();
        if (deniedOut) *deniedOut = (e == ERROR_ACCESS_DENIED);
        return { false, WinErrText(e) };
    }
    NTSTATUS st = g_pfnNtSuspendProcess(h);
    CloseHandle(h);
    if (st < 0) {
        ULONG w32 = g_pfnRtlNtStatusToDosError
            ? g_pfnRtlNtStatusToDosError((NTSTATUS)st) : 0;
        if (!w32) w32 = ERROR_ACCESS_DENIED;
        if (deniedOut) *deniedOut = (w32 == ERROR_ACCESS_DENIED);
        return { false, WinErrText(w32) };
    }
    return { true, L"" };
}

// 幂等恢复: 连续 NtResumeProcess 至多 3 次, 把挂起计数刷到 0。
// 背景: NtSuspendProcess 每调一次计数 +1, 若某进程被挂起多次 (重复挂起/
// 上次残留/查询降级叠加), 单次 NtResumeProcess 后计数仍 >=1 -> 进程持续冻结;
// 冻结的外壳 (explorer) 会被系统视为无响应而重启。对计数为 0 的进程重复
// NtResumeProcess 属安全无操作 (计数不会变负), 因此"多刷几次"是安全的。
static OpResult OpResumeFlush(DWORD pid, bool* deniedOut = nullptr) {
    if (deniedOut) *deniedOut = false;
    if (!g_pfnNtResumeProcess) return { false, L"ntdll 接口不可用" };
    HANDLE h = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, pid);
    if (!h) {
        DWORD e = GetLastError();
        if (deniedOut) *deniedOut = (e == ERROR_ACCESS_DENIED);
        return { false, WinErrText(e) };
    }
    bool anyOk = false;
    bool denied = false;
    for (int i = 0; i < 3; i++) {   // 至多 3 次, 覆盖挂起计数 1~3
        NTSTATUS st = g_pfnNtResumeProcess(h);
        if (st < 0) {
            ULONG w32 = g_pfnRtlNtStatusToDosError
                ? g_pfnRtlNtStatusToDosError((NTSTATUS)st) : 0;
            if (!w32) w32 = ERROR_ACCESS_DENIED;
            if (w32 == ERROR_ACCESS_DENIED) denied = true;
            break;                  // 调用失败即停止
        }
        anyOk = true;
    }
    CloseHandle(h);
    if (!anyOk) {
        if (deniedOut) *deniedOut = denied;
        return { false, denied ? L"拒绝访问" : L"恢复失败" };
    }
    return { true, L"" };
}

static OpResult OpKill(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!h) return { false, WinErrText(GetLastError()) };
    BOOL ok = TerminateProcess(h, 0);
    DWORD ec = GetLastError();
    CloseHandle(h);
    if (!ok) return { false, WinErrText(ec) };
    return { true, L"" };
}

// ===========================================================================
// 防重复挂起: 查询指定 PID 进程是否已处于挂起状态 (2026-09 新增)
// ===========================================================================

// 防重复挂起相关常量 (constexpr 常量替代宏, 消除 VCR001 "宏可以转换为 constexpr")
static constexpr ULONG    BQ_SystemProcessInformation  = 5;  // SYSTEM_INFORMATION_CLASS
static constexpr NTSTATUS BQ_StatusInfoLengthMismatch  = (NTSTATUS)0xC0000004L;
static constexpr ULONG    BQ_ThreadStateWaiting        = 5;  // 线程状态: 等待中
static constexpr ULONG    BQ_WaitReasonSuspended       = 5;  // 等待原因: WrSuspended (被挂起)

// ---- 内部类型定义 (不依赖 winternl.h) ----
// 说明: windows.h 不导出 UNICODE_STRING / CLIENT_ID / KPRIORITY (在 winternl.h 中),
//       为避免引入 winternl.h 与其他头文件的冲突, 这里自定义内部等价类型。
//       字段布局与 Windows x64 的 NT 内核定义完全一致。
typedef long BQ_KPRIORITY;

typedef struct _BQ_UNICODE_STRING {
    unsigned short Length;              // 字节数 (不含结尾 0)
    unsigned short MaximumLength;
    PWSTR          Buffer;
} BQ_UNICODE_STRING;

typedef struct _BQ_CLIENT_ID {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
} BQ_CLIENT_ID;

// 线程信息 (仅防重复挂起所需字段, 布局与 ntdll SYSTEM_THREAD_INFORMATION 一致)
typedef struct _BQ_SYS_THREAD_INFO {
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER CreateTime;
    ULONG         WaitTime;
    PVOID         StartAddress;
    BQ_CLIENT_ID  ClientId;
    BQ_KPRIORITY  Priority;
    BQ_KPRIORITY  BasePriority;
    ULONG         ContextSwitches;
    ULONG         ThreadState;
    ULONG         WaitReason;
} BQ_SYS_THREAD_INFO;

// 进程信息 (仅防重复挂起所需字段, 布局与 ntdll SYSTEM_PROCESS_INFORMATION 一致)
typedef struct _BQ_SYS_PROCESS_INFO {
    ULONG             NextEntryOffset;
    ULONG             NumberOfThreads;
    LARGE_INTEGER     WorkingSetPrivateSize;
    ULONG             HardFaultCount;
    ULONG             NumberOfThreadsHighWatermark;
    ULONGLONG         CycleTime;
    LARGE_INTEGER     CreateTime;
    LARGE_INTEGER     UserTime;
    LARGE_INTEGER     KernelTime;
    BQ_UNICODE_STRING ImageName;
    BQ_KPRIORITY      BasePriority;
    HANDLE            UniqueProcessId;
    HANDLE            InheritedFromUniqueProcessId;
    ULONG             HandleCount;
    ULONG             SessionId;
    ULONG_PTR         UniqueProcessKey;
    SIZE_T            PeakVirtualSize;
    SIZE_T            VirtualSize;
    ULONG             PageFaultCount;
    SIZE_T            PeakWorkingSetSize;
    SIZE_T            WorkingSetSize;
    SIZE_T            QuotaPeakPagedPoolUsage;
    SIZE_T            QuotaPagedPoolUsage;
    SIZE_T            QuotaPeakNonPagedPoolUsage;
    SIZE_T            QuotaNonPagedPoolUsage;
    SIZE_T            PagefileUsage;
    SIZE_T            PeakPagefileUsage;
    SIZE_T            PrivatePageCount;
    LARGE_INTEGER     ReadOperationCount;
    LARGE_INTEGER     WriteOperationCount;
    LARGE_INTEGER     OtherOperationCount;
    LARGE_INTEGER     ReadTransferCount;
    LARGE_INTEGER     WriteTransferCount;
    LARGE_INTEGER     OtherTransferCount;
    BQ_SYS_THREAD_INFO Threads[1];
} BQ_SYS_PROCESS_INFO;

// 查询指定 PID 进程当前是否处于挂起状态 (底层工具函数)
// 返回值: 1 = 已挂起 (存在 WaitReason=WrSuspended 的线程)
//         0 = 未挂起
//        -1 = 查询失败/无法判定 (权限不足、进程已销毁、内存不足等), 调用方须降级处理
// 全程只读查询, 任何失败都不会抛异常/崩溃
static int IsProcessSuspended(DWORD pid) {
    if (!g_pfnNtQuerySystemInformation) return -1;   // 接口未解析, 走降级
    ULONG len = 0;
    NTSTATUS st = g_pfnNtQuerySystemInformation(BQ_SystemProcessInformation,
        nullptr, 0, &len);
    if (st != BQ_StatusInfoLengthMismatch && st < 0) return -1;
    if (len == 0) len = 1024 * 1024;

    for (int attempt = 0; attempt < 8; attempt++) {
        // 进程数量在两次调用之间可能增长, 缓冲区再放宽一些
        std::vector<unsigned char> buf((size_t)len + 64 * 1024);
        ULONG retLen = 0;
        st = g_pfnNtQuerySystemInformation(BQ_SystemProcessInformation,
            buf.data(), (ULONG)buf.size(), &retLen);
        if (st == BQ_StatusInfoLengthMismatch) {
            len = (retLen > len) ? retLen : len * 2;
            continue;   // 缓冲区不够, 加大后重试
        }
        if (st < 0 || retLen == 0) return -1;

        // 遍历 SYSTEM_PROCESS_INFORMATION 链表
        ULONG offset = 0;
        while (offset + sizeof(BQ_SYS_PROCESS_INFO) <= retLen) {
            const BQ_SYS_PROCESS_INFO* pi =
                (const BQ_SYS_PROCESS_INFO*)(buf.data() + offset);
            if ((ULONG_PTR)pi->UniqueProcessId == (ULONG_PTR)pid) {
                // 线程数组越界保护 (缓冲区实际可用长度)
                ULONG_PTR thBase = offset + sizeof(BQ_SYS_PROCESS_INFO);
                ULONG_PTR thAvail =
                    (retLen > thBase) ? (retLen - thBase) : 0;
                ULONG nTh = pi->NumberOfThreads;
                ULONG thMax = (ULONG)(thAvail / sizeof(BQ_SYS_THREAD_INFO));
                if (nTh > thMax) nTh = thMax;

                for (ULONG t = 0; t < nTh; t++) {
                    const BQ_SYS_THREAD_INFO* ti =
                        (const BQ_SYS_THREAD_INFO*)(buf.data() + thBase) + t;
                    if (ti->ThreadState == BQ_ThreadStateWaiting &&
                        ti->WaitReason == BQ_WaitReasonSuspended) {
                        return 1;   // 任一线程被挂起 => 进程处于挂起状态
                    }
                }
                return 0;   // 找到进程但无线程挂起 => 未挂起
            }
            if (pi->NextEntryOffset == 0) break;
            offset += pi->NextEntryOffset;
        }
        return -1;   // 链表中无此 PID => 进程在枚举后瞬间退出, 无法判定
    }
    return -1;       // 多次重试仍缓冲区不足, 降级
}

// 单条挂起 (带防重复校验):
//   - 进程已挂起  -> 不执行 NtSuspendProcess, alreadyOut=true, err 返回提示文案
//   - 查询状态失败 (权限不足/进程已销毁) -> 降级, 直接尝试执行挂起, 不阻断业务
//   - 进程未挂起  -> 正常执行挂起
static OpResult OpSuspendOnce(DWORD pid, bool* deniedOut = nullptr,
                              bool* alreadyOut = nullptr) {
    if (deniedOut) *deniedOut = false;
    if (alreadyOut) *alreadyOut = false;

    int susp = IsProcessSuspended(pid);
    if (susp == 1) {
        if (alreadyOut) *alreadyOut = true;
        return { true, L"该进程已经是挂起状态，无需重复操作" };
    }
    // susp == 0 (未挂起) 或 -1 (查询失败降级): 都直接尝试挂起
    return OpSuspend(pid, deniedOut);
}

// ===========================================================================
// 一键全部挂起 / 一键全部恢复
//   - 挂起: 受保护名单 (EXCLUDE_EXES, 配置在 BaiqinProcessManagementConfig.h)
//           的进程一律不挂起/不计数/不弹错误toast, 计入 protected 字段;
//           保护在【挂起动作点】强制判定 (枚举全部进程后在挂起点过滤),
//           不依赖枚举层过滤, 确保受保护名单进程绝不被一键挂起影响
//           同时跳过【已经处于挂起状态】的进程 (不重复 NtSuspendProcess), 计入 skipped
//           挂起状态查询失败 (权限不足/进程刚退出) 时降级: 直接尝试挂起
//   - 恢复: 遍历当前枚举到的所有进程 PID, 包含受保护名单进程一起恢复 (原版行为)
//           不做防重复校验 (对运行中进程重复 NtResumeProcess 属安全操作)
//   - 统计: success=成功个数; denied=拒绝访问(ERROR_ACCESS_DENIED)个数;
//           skipped=因已挂起而被跳过的个数 (仅挂起用);
//           protected=受保护名单进程被跳过的个数 (仅挂起用)
//           其他瞬时失败 (如进程刚好退出) 不计入统计
// ===========================================================================

struct BulkResult {
    int success;
    int denied;
    int skipped;
    int protectedSkipped;
    int stillSuspended;   // 恢复后复查仍处于挂起状态的进程数 (v2.6 新增)
};

// 进程标识: PID + 进程名 (szExeFile)
struct ProcId {
    DWORD       pid = 0;   // 默认初始化, 消除 C26495
    std::wstring name;
};

// 枚举当前所有进程 (PID + 名称); includeProtected=false 时跳过受保护名单进程
// 注: 一键挂起不依赖本函数过滤, 在挂起动作点二次判定, 见 SuspendAllProcesses
static std::vector<ProcId> EnumAllPids(bool includeProtected) {
    std::vector<ProcId> list;
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return list;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (pe.th32ProcessID <= 4) continue;   // 跳过 System Idle(0)/System(4)
            ProcId it;
            it.pid  = pe.th32ProcessID;
            it.name = pe.szExeFile;
            if (!includeProtected && IsExcluded(it.name)) continue;
            list.push_back(it);
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return list;
}

// 一键全部挂起: 在挂起动作点按受保护名单过滤 + 跳过已挂起进程
// protected 字段返回受保护名单进程的被跳过个数 (用户可在页面 toast 直接看到)
static BulkResult SuspendAllProcesses() {
    BulkResult r = { 0, 0, 0, 0, 0 };
    LoadIniProtectedList();   // 每次挂起前重读 ini 可选名单: 改完保存即生效, 无需重启
    // 第一批: 先挂桌面外壳 explorer (最早睡) —— 冻结时其余依赖进程仍在运行,
    // 挂起瞬间不会产生 IPC 断连; 恢复时 explorer 最后醒, 见 ResumeAllProcesses
    for (const ProcId& it : EnumAllPids(true)) {
        if (_wcsicmp(it.name.c_str(), L"explorer.exe") != 0) continue;
        bool denied = false;
        OpResult op = OpSuspend(it.pid, &denied);
        if (op.ok) r.success++;
        else if (denied) r.denied++;
    }
    // 第二批: 其余全部进程 (含受保护名单, 挂起点过滤)
    for (const ProcId& it : EnumAllPids(true)) {   // 枚举全部(含受保护), 挂起点过滤
        if (_wcsicmp(it.name.c_str(), L"explorer.exe") == 0) continue;
        if (IsProtectedProcess(it.pid, it.name)) { // 白名单 + 系统进程(会话0/SYSTEM): 一律不挂起
            r.protectedSkipped++;
            continue;
        }
        int susp = IsProcessSuspended(it.pid);
        if (susp == 1) {            // 已经挂起 -> 跳过, 不重复 NtSuspendProcess
            r.skipped++;
            continue;
        }
        // susp == 0 (未挂起) 或 -1 (查询失败降级): 直接尝试挂起, 不阻断
        bool denied = false;
        OpResult op = OpSuspend(it.pid, &denied);
        if (op.ok) r.success++;
        else if (denied) r.denied++;
    }
    return r;
}

static BulkResult ResumeAllProcesses() {
    BulkResult r = { 0, 0, 0, 0, 0 };
    // 第一批: 先恢复其余全部进程 (含受保护名单进程, 恢复无名单限制),
    // 让 explorer 的依赖进程先苏醒就绪
    for (const ProcId& it : EnumAllPids(true)) {
        if (_wcsicmp(it.name.c_str(), L"explorer.exe") == 0) continue;
        bool denied = false;
        OpResult op = OpResumeFlush(it.pid, &denied);   // 幂等: 挂起计数刷到 0
        if (op.ok) r.success++;
        else if (denied) r.denied++;
    }
    // 短暂等待, 让依赖进程完成恢复初始化
    Sleep(150);
    // 第二批: 最后恢复桌面外壳 explorer (最晚醒) —— 醒来时依赖进程已就绪,
    // 避免"explorer 先醒 -> IPC 调用仍在冻结的依赖进程 -> 阻塞崩溃 -> 桌面重启黑屏闪"
    for (const ProcId& it : EnumAllPids(true)) {
        if (_wcsicmp(it.name.c_str(), L"explorer.exe") != 0) continue;
        bool denied = false;
        OpResult op = OpResumeFlush(it.pid, &denied);
        if (op.ok) r.success++;
        else if (denied) r.denied++;
    }
    // 复查: 仍处于挂起状态的进程再补一轮, 仍挂起才计入 stillSuspended
    int still = 0;
    for (const ProcId& it : EnumAllPids(true)) {
        if (IsProcessSuspended(it.pid) == 1) {
            bool denied = false;
            OpResumeFlush(it.pid, &denied);
            if (IsProcessSuspended(it.pid) == 1) still++;
        }
    }
    r.stillSuspended = still;
    return r;
}

// ===========================================================================
// 宿主保护: 自身 + 父进程链 (一键强行终止时宿主不受影响)
// ===========================================================================
static std::vector<DWORD> g_hostChain;   // 运行时计算: 本服务父进程链

static bool VecContainsPid(const std::vector<DWORD>& v, DWORD pid) {
    for (DWORD p : v) if (p == pid) return true;
    return false;
}

// 沿父进程链向上收集 (最多 32 跳, 遇 0/自身/成环即停)
static void BuildHostChain() {
    g_hostChain.clear();
    DWORD cur = GetCurrentProcessId();
    for (int hop = 0; hop < 32; hop++) {
        DWORD parent = 0;
        HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (hSnap == INVALID_HANDLE_VALUE) break;
        PROCESSENTRY32W pe = {};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(hSnap, &pe)) {
            do {
                if (pe.th32ProcessID == cur) { parent = pe.th32ParentProcessID; break; }
            } while (Process32NextW(hSnap, &pe));
        }
        CloseHandle(hSnap);
        if (parent == 0 || parent == cur) break;
        if (VecContainsPid(g_hostChain, parent)) break;   // 防环
        g_hostChain.push_back(parent);
        cur = parent;
    }
}

// 一键终止保护判定 (独立于挂起白名单, 不共用 EXCLUDE_EXES / [suspend_protect]):
//   ① 自身  ② PID<=4  ③ 宿主(父进程链)
//   ④ 硬编码共用白名单 SYSTEM_CORE_LOCKED (系统核心 + 桌面 Shell 依赖宿主;
//      挂起与终止双生效, 头文件手动添加即生效, 见 Config.h)
//   ⑤ 硬编码终止白名单 KILL_EXCLUDE_EXES (头文件单独配置项, 后续新增实时生效)
//   ⑥ ini 终止白名单 g_killProtected ([kill_protect])
//   ⑦ 会话0 / SYSTEM 账户自动保护
// 命中任一条 => 不终止
static bool IsKillProtected(DWORD pid, const std::wstring& name) {
    if (pid == GetCurrentProcessId()) return true;   // 自身 (双保险)
    if (pid <= 4) return true;                       // System Idle / System
    if (VecContainsPid(g_hostChain, pid)) return true;   // 宿主(父进程链)
    for (int i = 0; i < SYSTEM_CORE_COUNT; i++) {
        if (_wcsicmp(name.c_str(), SYSTEM_CORE_LOCKED[i]) == 0) return true;
    }
    for (int i = 0; i < KILL_EXCLUDE_COUNT; i++) {
        if (_wcsicmp(name.c_str(), KILL_EXCLUDE_EXES[i]) == 0) return true;
    }
    for (const std::wstring& p : g_killProtected) {
        if (_wcsicmp(name.c_str(), p.c_str()) == 0) return true;
    }
    DWORD session = 0;
    if (ProcessIdToSessionId(pid, &session) && session == 0) return true;  // 会话0
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    BYTE buf[sizeof(TOKEN_USER) + 128] = { 0 };
    DWORD len = 0;
    bool sys = false;
    if (GetTokenInformation(h, TokenUser, buf, (DWORD)sizeof(buf), &len)) {
        TOKEN_USER* tu = (TOKEN_USER*)buf;
        if (tu->User.Sid && IsWellKnownSid(tu->User.Sid, WinLocalSystemSid)) sys = true;
    }
    CloseHandle(h);
    return sys;
}

// 一键强行终止 (🚫 /api/killall): 强行终止除 自身/宿主/Windows核心/终止白名单 外的所有进程
// 终止白名单在【终止动作点】强制过滤, 返回 killProtected 字段 (页面 toast 可验证);
// 注: 与挂起白名单 [suspend_protect] 独立, 挂起白名单内进程仍可能被终止 (除非也加入 kill 白名单)
static BulkResult KillAllProcesses() {
    BulkResult r = { 0, 0, 0, 0, 0 };
    LoadKillProtectedList();   // 每次终止前重读 ini 终止白名单: 改完保存即生效, 无需重启
    BuildHostChain();          // 每次终止前重建宿主(父进程链)保护
    for (const ProcId& it : EnumAllPids(true)) {
        if (IsKillProtected(it.pid, it.name)) {
            r.protectedSkipped++;
            continue;
        }
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, it.pid);
        if (!h) { r.denied++; continue; }
        BOOL ok = TerminateProcess(h, 1);
        CloseHandle(h);
        if (ok) r.success++; else r.denied++;
    }
    return r;
}

// ===========================================================================
// HTTP 工具
// ===========================================================================

static bool TcpSendAll(SOCKET sock, const char* data, int len) {
    int total = 0;
    while (total < len) {
        int s = send(sock, data + total, len - total, 0);
        if (s == SOCKET_ERROR) return false;
        total += s;
    }
    return true;
}

static std::string BuildHttp(const std::wstring& body,
        const char* status = "200 OK",
        const char* ct = "text/html; charset=utf-8") {
    std::string b = WideToUtf8(body);
    std::ostringstream r;
    r << "HTTP/1.1 " << status << "\r\n"
      << "Content-Type: " << ct << "\r\n"
      << "Content-Length: " << b.size() << "\r\n"
      << "Access-Control-Allow-Origin: *\r\n"
      << "Connection: close\r\n"
      << "\r\n" << b;
    return r.str();
}

static std::string BuildJson(const std::string& json) {
    std::ostringstream r;
    r << "HTTP/1.1 200 OK\r\n"
      << "Content-Type: application/json; charset=utf-8\r\n"
      << "Content-Length: " << json.size() << "\r\n"
      << "Access-Control-Allow-Origin: *\r\n"
      << "Connection: close\r\n"
      << "\r\n" << json;
    return r.str();
}

static size_t FindCI(const std::string& s, const std::string& pat) {
    std::string ls = s, lp = pat;
    for (auto& c : ls) c = (char)tolower((unsigned char)c);
    for (auto& c : lp) c = (char)tolower((unsigned char)c);
    return ls.find(lp);
}

// ===========================================================================
// HTML 页面
// ===========================================================================

static std::wstring HtmlEscape(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) {
        switch (c) {
            case L'&': o += L"&amp;"; break;
            case L'<': o += L"&lt;"; break;
            case L'>': o += L"&gt;"; break;
            case L'"': o += L"&quot;"; break;
            case L'\'': o += L"&#39;"; break;
            default: o += c;
        }
    }
    return o;
}

static std::string GetIndexPage() {
    std::wostringstream h;
    h << L"<!DOCTYPE html>\n"
      << L"<html lang=\"zh-CN\">\n<head>\n"
      << L"<meta charset=\"UTF-8\">\n"
      << L"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
      << L"<title>远程进程管理</title>\n"
      << L"<style>\n"
      << L"*{box-sizing:border-box;margin:0;padding:0}\n"
      << L"body{font-family:-apple-system,\"Segoe UI\",Roboto,sans-serif;"
      << L"background:#f4f6f9;color:#222;padding:12px;}\n"
      << L".bar{display:flex;align-items:center;justify-content:space-between;"
      << L"margin-bottom:12px;}\n"
      << L".bar h1{font-size:18px;font-weight:600;}\n"
      << L".btn{display:inline-block;padding:8px 14px;border-radius:8px;"
      << L"text-decoration:none;font-size:14px;cursor:pointer;border:none;}\n"
      << L".btn-back{background:#2c3e50;color:#fff;}\n"
      << L".btn-refresh{background:#3498db;color:#fff;}\n"
      << L"/* 一键全部挂起/恢复: 圆形emoji图标按钮 (无文字) */\n"
      << L".btn-round{width:38px;height:38px;border-radius:50%;padding:0;"
      << L"font-size:17px;line-height:1;display:inline-flex;align-items:center;"
      << L"justify-content:center;vertical-align:middle;margin-left:8px;"
      << L"user-select:none;-webkit-user-select:none;}\n"
      << L".btn-round:active{filter:brightness(.88);}\n"
      << L".btn-suspendall{background:#f39c12;}\n"
      << L".btn-resumeall{background:#27ae60;}\n"
      << L".btn-killall{background:#e74c3c;}\n"
      << L".card{background:#fff;border-radius:10px;box-shadow:0 1px 3px rgba(0,0,0,.08);"
      << L"overflow:hidden;}\n"
      << L".row{display:flex;align-items:center;padding:10px 12px;border-bottom:1px solid #eef0f3;"
      << L"font-size:14px;gap:8px;}\n"
      << L".row:last-child{border-bottom:none;}\n"
      << L".name{flex:1;word-break:break-all;}\n"
      << L".pid{color:#888;font-size:12px;width:70px;text-align:right;}\n"
      << L".op{padding:4px 10px;border-radius:6px;border:none;font-size:12px;cursor:pointer;color:#fff;}\n"
      << L".op-s{background:#f39c12;}\n"
      << L".op-r{background:#27ae60;}\n"
      << L".op-k{background:#e74c3c;}\n"
      << L".empty{padding:30px;text-align:center;color:#999;}\n"
      << L".status{font-size:12px;color:#888;margin-left:6px;}\n"
      << L".search{margin-bottom:10px;}\n"
      << L".search input{width:100%;padding:9px 12px;border:1px solid #dde1e6;border-radius:8px;"
      << L"font-size:14px;outline:none;box-sizing:border-box;}\n"
      << L".search input:focus{border-color:#3498db;}\n"
      << L"#toastWrap{position:fixed;top:24px;left:50%;transform:translateX(-50%);"
      << L"z-index:9999;display:flex;flex-direction:column;align-items:center;gap:8px;"
      << L"pointer-events:none;max-width:90vw;}\n"
      << L".bq-toast{background:#fff;color:#1c1c1e;border-radius:16px;"
      << L"padding:12px 20px;font-size:15px;line-height:1.4;"
      << L"box-shadow:0 8px 30px rgba(0,0,0,.16),0 2px 8px rgba(0,0,0,.08);"
      << L"opacity:0;transform:translateY(-10px) scale(.96);"
      << L"transition:opacity .28s ease,transform .28s ease;"
      << L"max-width:100%;word-break:break-word;text-align:center;"
      << L"-webkit-font-smoothing:antialiased;pointer-events:none;user-select:none;}\n"
      << L".bq-toast.show{opacity:1;transform:translateY(0) scale(1);}\n"
      << L"</style>\n</head>\n<body>\n"
      << L"<div class=\"bar\">\n"
      << L"  <h1>远程进程管理</h1>\n"
      << L"  <div>\n"
      << L"    <button class=\"btn btn-round btn-suspendall\" title=\"一键全部挂起\" onclick=\"suspendAll()\">⏸️</button>\n"
      << L"    <button class=\"btn btn-round btn-resumeall\" title=\"一键全部恢复\" onclick=\"resumeAll()\">▶</button>\n"
      << L"    <button class=\"btn btn-round btn-killall\" title=\"一键强行终止(除受保护外)\" onclick=\"killAll()\">🚫</button>\n"
      << L"    <button class=\"btn btn-round btn-refresh\" title=\"刷新\" onclick=\"loadList()\">⟳</button>\n"
      << L"    <a class=\"btn btn-round btn-back\" title=\"返回远控\" href=\"#\" onclick=\"goBack();return false;\">←</a>\n"
      << L"  </div>\n</div>\n"
      << L"<div class=\"search\"><input id=\"q\" type=\"text\" placeholder=\"搜索进程名...\" oninput=\"renderList()\"></div>\n"
      << L"<div class=\"card\" id=\"list\"><div class=\"empty\">加载中...</div></div>\n"
      << L"<script>\n"
      << L"function goBack(){location.href='http://'+location.hostname+':" << g_cfg.mainPort << L"/';}\n"
      << L"let gAll=[];\n"
      << L"async function loadList(){\n"
      << L"  document.getElementById('list').innerHTML='<div class=empty>加载中...</div>';\n"
      << L"  try{\n"
      << L"    let r=await fetch('/api/processes');let d=await r.json();\n"
      << L"    gAll=(d.list||[]);\n"
      << L"    renderList();\n"
      << L"  }catch(e){document.getElementById('list').innerHTML='<div class=empty>加载失败</div>';}\n"
      << L"}\n"
      << L"function hasCJK(s){return /[\\u4e00-\\u9fff\\u3400-\\u4dbf]/.test(s);}\n"
      << L"function sortList(a,b){\n"
      << L"  let ac=hasCJK(a.name), bc=hasCJK(b.name);\n"
      << L"  if(ac!==bc) return ac?1:-1;\n"
      << L"  return a.name.toLowerCase().localeCompare(b.name.toLowerCase());\n"
      << L"}\n"
      << L"function renderList(){\n"
      << L"  let q=(document.getElementById('q').value||'').toLowerCase().trim();\n"
      << L"  let arr=gAll.slice();\n"
      << L"  if(q) arr=arr.filter(p=>p.name.toLowerCase().indexOf(q)>=0);\n"
      << L"  arr.sort(sortList);\n"
      << L"  if(arr.length===0){document.getElementById('list').innerHTML='<div class=empty>无匹配进程</div>';return;}\n"
      << L"  let h='';\n"
      << L"  for(let p of arr){\n"
      << L"    h+='<div class=row><span class=name>'+esc(p.name)+'<span class=status>'+(p.suspended?'(已挂起)':'')+'</span></span>'\n"
      << L"      +'<span class=pid>PID '+p.pid+'</span>'\n"
      << L"      +'<button class=\"op op-s\" onclick=\"act(\\'suspend\\','+p.pid+')\">挂起</button>'\n"
      << L"      +'<button class=\"op op-r\" onclick=\"act(\\'resume\\','+p.pid+')\">恢复</button>'\n"
      << L"      +'<button class=\"op op-k\" onclick=\"act(\\'kill\\','+p.pid+')\">结束</button></div>';\n"
      << L"  }\n"
      << L"  document.getElementById('list').innerHTML=h;\n"
      << L"}\n"
      << L"function esc(s){return s.replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'}[c]));}\n"
      << L"// ===== iOS 风格 toast 气泡 (持续1.63s, 不阻挡点击, 透明渐变消失) =====\n"
      << L"(function(){\n"
      << L"  var w=document.getElementById('toastWrap');\n"
      << L"  if(!w){w=document.createElement('div');w.id='toastWrap';document.body.appendChild(w);}\n"
      << L"})();\n"
      << L"window.showToast=function(msg){\n"
      << L"  var wrap=document.getElementById('toastWrap');\n"
      << L"  if(!wrap)return;\n"
      << L"  var t=document.createElement('div');t.className='bq-toast';t.textContent=msg;\n"
      << L"  wrap.appendChild(t);\n"
      << L"  requestAnimationFrame(function(){requestAnimationFrame(function(){t.classList.add('show');});});\n"
      << L"  setTimeout(function(){\n"
      << L"    t.classList.remove('show');\n"
      << L"    setTimeout(function(){if(t.parentNode)t.parentNode.removeChild(t);},320);\n"
      << L"  },1630);\n"
      << L"};\n"
      << L"async function act(a,pid){\n"
      << L"  if(a==='kill'&&!confirm('确认结束进程 PID '+pid+'?'))return;\n"
      << L"  try{\n"
      << L"    let r=await fetch('/api/action?type='+a+'&pid='+pid);\n"
      << L"    let d=await r.json().catch(function(){return {ok:false};});\n"
      << L"    if(a==='suspend'&&d&&d.isAlreadySuspended){\n"
      << L"      showToast('该进程已经是挂起状态，无需重复操作');\n"
      << L"    }else if(d&&d.ok){\n"
      << L"      if(a==='suspend') showToast('已挂起进程 PID '+pid);\n"
      << L"      else if(a==='resume') showToast('已恢复进程 PID '+pid);\n"
      << L"      else if(a==='kill') showToast('已结束进程 PID '+pid);\n"
      << L"    }else{\n"
      << L"      let m=(d&&d.error)?d.error:'操作失败';\n"
      << L"      if(a==='suspend') showToast('挂起失败: '+m);\n"
      << L"      else if(a==='resume') showToast('恢复失败: '+m);\n"
      << L"      else showToast('结束失败: '+m);\n"
      << L"    }\n"
      << L"  }catch(e){showToast('网络请求失败');}\n"
      << L"  // 挂起/恢复不刷新; 仅结束后自动刷新\n"
      << L"  if(a==='kill') loadList();\n"
      << L"}\n"
      << L"// ===== 一键全部挂起/恢复 (统计toast, 复用 .bq-toast, 1630ms) =====\n"
      << L"async function suspendAll(){\n"
      << L"  try{\n"
      << L"    let r=await fetch('/api/suspendall');\n"
      << L"    let d=await r.json().catch(function(){return null;});\n"
      << L"    if(d&&d.ok){\n"
      << L"      let s=d.success||0, n=d.denied||0, k=d.skipped||0, p=d.protected||0;\n"
      << L"      showToast('全部挂起完成：成功='+s+'，拒绝访问='+n+'，已挂起跳过='+k+'，受保护跳过='+p);\n"
      << L"    }else{\n"
      << L"      showToast('全部挂起失败');\n"
      << L"    }\n"
      << L"  }catch(e){showToast('网络请求失败');}\n"
      << L"}\n"
      << L"async function resumeAll(){\n"
      << L"  try{\n"
      << L"    let r=await fetch('/api/resumeall');\n"
      << L"    let d=await r.json().catch(function(){return null;});\n"
      << L"    if(d&&d.ok){\n"
      << L"      let s=d.success||0, n=d.denied||0, st=d.stillSuspended||0;\n"
      << L"      if(s>0){\n"
      << L"        let m='全部恢复成功：成功'+s+'个程序';\n"
      << L"        if(n>0)m+='，拒绝访问：'+n;\n"
      << L"        if(st>0)m+='，仍挂起：'+st;\n"
      << L"        showToast(m);\n"
      << L"      }else if(n>0){\n"
      << L"        showToast('全部恢复失败：拒绝访问：'+n);\n"
      << L"      }else{\n"
      << L"        showToast('全部恢复失败');\n"
      << L"      }\n"
      << L"    }else{\n"
      << L"      showToast('全部恢复失败');\n"
      << L"    }\n"
      << L"  }catch(e){showToast('网络请求失败');}\n"
      << L"}\n"
      << L"// ===== 一键强行终止 (🚫 /api/killall, 独立终止白名单 [kill_protect]) =====\n"
      << L"async function killAll(){\n"
      << L"  if(!confirm('确认强行终止除受保护进程外的所有进程吗?'))return;\n"
      << L"  try{\n"
      << L"    let r=await fetch('/api/killall');\n"
      << L"    let d=await r.json().catch(function(){return null;});\n"
      << L"    if(d&&d.ok){\n"
      << L"      let s=d.success||0, n=d.denied||0, p=d.protected||0;\n"
      << L"      showToast('全部终止完成：成功='+s+'，拒绝访问='+n+'，保护跳过='+p);\n"
      << L"    }else{\n"
      << L"      showToast('全部终止失败');\n"
      << L"    }\n"
      << L"  }catch(e){showToast('网络请求失败');}\n"
      << L"  loadList();\n"
      << L"}\n"
      << L"loadList();\n"
      << L"</script>\n</body></html>";

    return WideToUtf8(h.str());
}

// ===========================================================================
// JSON 构建
// ===========================================================================

static std::wstring JsonEscape(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) {
        switch (c) {
            case L'"': o += L"\\\""; break;
            case L'\\': o += L"\\\\"; break;
            case L'\n': o += L"\\n"; break;
            case L'\r': o += L"\\r"; break;
            case L'\t': o += L"\\t"; break;
            default:
                if (c < 0x20) {
                    wchar_t buf[8];
                    swprintf_s(buf, 8, L"\\u%04x", (unsigned)c);
                    o += buf;
                } else o += c;
        }
    }
    return o;
}

static std::string GetProcessListJson() {
    auto list = EnumProcesses();
    std::wostringstream j;
    j << L"{\"list\":[";
    for (size_t i = 0; i < list.size(); i++) {
        if (i) j << L",";
        j << L"{\"pid\":" << list[i].pid
          << L",\"name\":\"" << JsonEscape(list[i].name) << L"\""
          << L",\"suspended\":" << (list[i].suspended ? L"true" : L"false")
          << L"}";
    }
    j << L"]}";
    return WideToUtf8(j.str());
}

// ===========================================================================
// 请求路由
// ===========================================================================

static std::string HandleRequest(const std::string& req) {
    // 解析请求行
    size_t sp1 = req.find(' ');
    if (sp1 == std::string::npos) return BuildHttp(L"Bad Request", "400 Bad Request", "text/plain; charset=utf-8");
    size_t sp2 = req.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) return BuildHttp(L"Bad Request", "400 Bad Request", "text/plain; charset=utf-8");
    std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);

    // 去掉 query 拆分
    std::string query;
    size_t qm = path.find('?');
    if (qm != std::string::npos) {
        query = path.substr(qm + 1);
        path = path.substr(0, qm);
    }

    if (path == "/" || path == "/index.html") {
        return BuildHttp(Utf8ToWide(GetIndexPage()));
    }

    if (path == "/api/processes") {
        return BuildJson(GetProcessListJson());
    }

    if (path == "/api/action") {
        // 解析 query: type=suspend|resume|kill, pid=1234
        std::string type, pidStr;
        size_t tp = query.find("type=");
        if (tp != std::string::npos) {
            size_t v1 = tp + 5;
            size_t v2 = query.find('&', v1);
            type = query.substr(v1, v2 == std::string::npos ? v2 : v2 - v1);
        }
        size_t pp = query.find("pid=");
        if (pp != std::string::npos) {
            size_t v1 = pp + 4;
            size_t v2 = query.find('&', v1);
            pidStr = query.substr(v1, v2 == std::string::npos ? v2 : v2 - v1);
        }
        DWORD pid = (DWORD)strtoul(pidStr.c_str(), nullptr, 10);
        OpResult r = { false, L"未知操作" };
        bool alreadySuspended = false;
        if (type == "suspend") r = OpSuspendOnce(pid, nullptr, &alreadySuspended);
        else if (type == "resume") r = OpResumeFlush(pid);   // 幂等: 挂起计数刷到 0 (v2.6)
        else if (type == "kill") r = OpKill(pid);
        std::string resp = std::string("{\"ok\":") + (r.ok ? "true" : "false") +
            ",\"isAlreadySuspended\":" + (alreadySuspended ? "true" : "false") +
            ",\"error\":\"" + WideToUtf8(JsonEscape(r.err)) + "\"}";
        return BuildJson(resp);
    }

    // 一键全部挂起: 跳过受保护名单进程(protected); 跳过已挂起进程(skipped)
    // 返回 {"ok":true,"success":N,"denied":M,"skipped":S}
    if (path == "/api/suspendall") {
        BulkResult r = SuspendAllProcesses();
        return BuildJson(std::string("{\"ok\":true,\"success\":") +
            std::to_string(r.success) + ",\"denied\":" +
            std::to_string(r.denied) + ",\"skipped\":" +
            std::to_string(r.skipped) + ",\"protected\":" +
            std::to_string(r.protectedSkipped) + "}");
    }

    // 一键全部恢复: 包含受保护名单进程, 返回 {"ok":true,"success":N,"denied":M}
    if (path == "/api/resumeall") {
        BulkResult r = ResumeAllProcesses();
        return BuildJson(std::string("{\"ok\":true,\"success\":") +
            std::to_string(r.success) + ",\"denied\":" +
            std::to_string(r.denied) + ",\"stillSuspended\":" +
            std::to_string(r.stillSuspended) + "}");
    }

    // 一键强行终止: 独立终止白名单, 返回 {"ok":true,"success":N,"denied":M,"protected":P}
    if (path == "/api/killall") {
        BulkResult r = KillAllProcesses();
        return BuildJson(std::string("{\"ok\":true,\"success\":") +
            std::to_string(r.success) + ",\"denied\":" +
            std::to_string(r.denied) + ",\"protected\":" +
            std::to_string(r.protectedSkipped) + "}");
    }

    return BuildHttp(L"404 Not Found", "404 Not Found", "text/plain; charset=utf-8");
}

// ===========================================================================
// 主入口
// ===========================================================================

// SAL 批注与 winbase.h 中 wWinMain 声明保持一致, 消除 C28251
int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    if (!CheckSingleInstance()) return 0;

    // 启动时检测主服务
    if (!IsMainServiceRunning()) return 0;

    if (!IsRunAsAdmin()) {
        MessageBoxW(nullptr,
            L"进程管理服务需要管理员权限运行!\n请右键 -> 以管理员身份运行",
            L"权限不足", MB_ICONWARNING);
        return 1;
    }

    LoadConfig();
    BqResolveNtdllApis();   // 动态解析 ntdll 接口 (挂起/恢复/进程信息查询)

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;

    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET) { WSACleanup(); return 1; }

    BOOL reuse = TRUE;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)g_cfg.listenPort);
    if (wcscmp(g_cfg.bindIP, L"0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        char ipA[64] = {0};
        WideCharToMultiByte(CP_ACP, 0, g_cfg.bindIP, -1, ipA, 64, nullptr, nullptr);
        if (inet_pton(AF_INET, ipA, &addr.sin_addr) <= 0) {
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        }
    }

    if (bind(listenSock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(listenSock);
        WSACleanup();
        return 1;
    }
    if (listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(listenSock);
        WSACleanup();
        return 1;
    }

    int tick = 0;
    bool shouldExit = false;
    while (!shouldExit) {
        fd_set rfds = {};       // 零初始化, 消除 IntelliSense 未初始化提示
        FD_ZERO(&rfds);
        FD_SET(listenSock, &rfds);
        TIMEVAL tv = { 0, 500000 };
        int sel = select(0, &rfds, nullptr, nullptr, &tv);
        if (sel == 0) {
            if (++tick >= 8) {  // ~4.13s
                tick = 0;
                if (!IsMainServiceRunning()) shouldExit = true;
            }
            continue;
        }
        if (sel == SOCKET_ERROR) continue;

        sockaddr_in cli = {};
        int cl = sizeof(cli);
        SOCKET cs = accept(listenSock, (sockaddr*)&cli, &cl);
        if (cs == INVALID_SOCKET) continue;

        DWORD timeout = 5000;
        setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));

        std::string req;
        char buf[4096];
        bool complete = false;
        while (true) {
            int n = recv(cs, buf, sizeof(buf) - 1, 0);
            if (n <= 0) break;
            buf[n] = '\0';
            req += buf;
            if (req.size() > MAX_HTTP_REQ_SIZE) break;
            if (req.find("\r\n\r\n") == std::string::npos) continue;

            size_t clPos = FindCI(req, "Content-Length:");
            if (clPos != std::string::npos) {
                size_t vs = clPos + 15;
                while (vs < req.size() && (req[vs]==' '||req[vs]=='\t')) vs++;
                uint64_t clen = 0;
                bool ok = true;
                for (size_t i = vs; i < req.size(); i++) {
                    if (req[i]>='0'&&req[i]<='9') {
                        clen = clen*10 + (uint64_t)(req[i]-'0');
                        if (clen > MAX_HTTP_REQ_SIZE) { ok=false; break; }
                    } else break;
                }
                if (!ok) break;
                size_t hs = req.find("\r\n\r\n") + 4;
                if (req.size() - hs < clen) continue;
            }
            complete = true;
            break;
        }

        if (complete && !req.empty()) {
            std::string resp = HandleRequest(req);
            TcpSendAll(cs, resp.c_str(), (int)resp.size());
        }
        shutdown(cs, SD_BOTH);
        closesocket(cs);
    }

    closesocket(listenSock);
    WSACleanup();
    return 0;
}
