// ============================================================================
// 【高危安全警告】
// ============================================================================
// 本DLL(ProcessKillHelper.dll)提供从网页按进程名强制结束本地EXE进程的能力。
// 【强制要求】仅限局域网内网使用，严禁将主机端口暴露到公网！
// 【强制结束】本功能使用 TerminateProcess 强制结束进程，被结束进程无法
//             优雅退出，未保存的数据会丢失，请谨慎使用。
// 【内置保护】拒绝结束主服务自身(LANRemoteControlWebService.exe)以及系统
//             关键进程(smss/csrss/wininit/winlogon/services/lsass/svchost)，
//             避免误操作导致远程失联或系统蓝屏。
//             如需调整保护名单，请修改下方 IsProtectedName 函数后重新编译。
// 【隔离设计】本DLL独立编译，主程序通过LoadLibrary动态加载。
//   若DLL缺失，/killproc功能自动禁用，投屏/音频/远控等原有功能全部正常运行。
// 【合规声明】远程操控他人电脑需获得明确书面授权，本工具仅供个人设备使用。
// ============================================================================
// 文件     : ProcessKillHelper.cpp
// 项目     : ProcessKillHelper (独立DLL项目, 参考 RunExeHelper 独立子项目)
// 开发环境 : Visual Studio 2022 社区版 (C++ 桌面开发 / Win32 DLL)
// 功能     : 局域网远控程序按进程名强制结束进程(自动补 .exe 后缀)
// 依赖     : 仅Windows原生API (kernel32.lib + tlhelp32)，无任何第三方库
// 导出函数 :
//   KillProc_Init(LPCWSTR configDir) -> BOOL     初始化DLL(预留, 返回TRUE)
//   KillProc_KillByName(LPCWSTR, LPWSTR, int) -> BOOL
//       按进程名强制结束(自动补.exe后缀, 大小写不敏感, 结束全部同名进程)
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <tlhelp32.h>   // CreateToolhelp32Snapshot / PROCESSENTRY32W
#include <wctype.h>     // towlower / wint_t
#include <string>
#include <vector>
#pragma comment(lib, "kernel32.lib")
#pragma comment(lib, "user32.lib")
// 强制UTF-8执行字符集（与主程序一致）
#pragma execution_character_set("utf-8")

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
            ReadFile(hRd, &old[0], sz, &rd, NULL);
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


static std::string BqW2U(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string r(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &r[0], n, NULL, NULL);
    return r;
}


// ============================================================================
// 全局变量（DLL内部使用，不导出）
// ============================================================================
static bool g_inited = false;

// ============================================================================
// 内部函数：去除首尾空白
// ============================================================================
static std::wstring TrimStr(const std::wstring& s) {
    size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return L"";
    size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

// ============================================================================
// 内部函数：从完整路径中提取文件名部分(去掉目录前缀)
// 例如 C:\Program Files\Test\demo.exe -> demo.exe
// ============================================================================
static std::wstring ExtractFileName(const std::wstring& s) {
    size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? s : s.substr(pos + 1);
}

// ============================================================================
// 内部函数：转小写(用于大小写不敏感比较)
// ============================================================================
static std::wstring ToLowerStr(const std::wstring& s) {
    std::wstring out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = (wchar_t)towlower((wint_t)out[i]);
    }
    return out;
}

// ============================================================================
// 内部函数：进程名规范化
//   1. 去除首尾空白
//   2. 去掉路径前缀, 只保留文件名
//   3. 若不以 .exe 结尾则自动补 .exe
// 例如: "notepad" -> "notepad.exe"; "C:\a\b\QQ" -> "QQ.exe"
// ============================================================================
static std::wstring NormalizeProcName(const std::wstring& raw) {
    std::wstring n = TrimStr(raw);
    if (n.empty()) return n;
    n = ExtractFileName(n);
    std::wstring low = ToLowerStr(n);
    size_t len = low.size();
    if (len < 4 || low.substr(len - 4) != L".exe") {
        n += L".exe";
    }
    return n;
}

// ============================================================================
// 内部函数：受保护进程判断(输入需已转小写且含.exe后缀)
// 系统关键进程一旦被强制结束, 会导致系统蓝屏或远程失联, 必须拒绝。
// ============================================================================
static bool IsProtectedName(const std::wstring& lowName) {
    static const wchar_t* protectList[] = {
        L"smss.exe",     // 会话管理器子系统
        L"csrss.exe",    // 客户端/服务器运行时子系统
        L"wininit.exe",  // Windows启动初始化
        L"winlogon.exe", // Windows登录
        L"services.exe", // 服务控制管理器
        L"lsass.exe",    // 本地安全认证子系统
        L"svchost.exe",  // 服务宿主(承载大量系统服务)
        NULL
    };
    for (int i = 0; protectList[i]; ++i) {
        if (lowName == protectList[i]) return true;
    }
    return false;
}

// ============================================================================
// 导出函数 1: 初始化DLL(预留)
// 参数 : configDir - 配置目录(暂不使用, 保留接口兼容后续扩展)
// 返回 : TRUE 成功, FALSE 失败
// 说明 : 与 RunExe_Init 保持相同的调用约定, 便于主程序统一加载流程。
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI KillProc_Init(LPCWSTR configDir) {
    (void)configDir;  // 预留: 后续可在此读取"额外保护名单"等配置
    g_inited = true;
    return TRUE;
}

// ============================================================================
// 导出函数 2: 按进程名强制结束进程
// 参数 : name     - 进程名(如 "notepad" / "notepad.exe" / "C:\a\QQ.exe",
//                    自动补.exe后缀, 大小写不敏感, 结束全部同名进程)
//        outMsg   - 输出结果消息缓冲区
//        outMsgLen- outMsg缓冲区大小(字符数)
// 返回 : TRUE 成功(至少结束1个进程), FALSE 失败(详见outMsg)
// 说明 :
//   - 使用 CreateToolhelp32Snapshot 枚举进程, 按 szExeFile 大小写不敏感匹配
//   - 使用 OpenProcess(PROCESS_TERMINATE) + TerminateProcess 强制结束
//   - 拒绝结束主服务自身与系统关键进程(见 IsProtectedName)
//   - 跳过 PID 0(System Idle) 与 PID 4(System), 这两个进程无法被结束
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI KillProc_KillByName(
    LPCWSTR name, LPWSTR outMsg, int outMsgLen)
{
    if (!g_inited) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"DLL未初始化");
        return FALSE;
    }
    if (!name || wcslen(name) == 0) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"进程名为空");
        return FALSE;
    }
    if (wcslen(name) > 256) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"进程名称过长");
        return FALSE;
    }
    // ---- 1. 规范化进程名(去空白/去路径/自动补.exe) ----
    std::wstring procName = NormalizeProcName(name);
    if (procName.empty()) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"进程名为空");
        return FALSE;
    }
    std::wstring lowName = ToLowerStr(procName);

    // ---- 2. 内置保护: 系统关键进程 ----
    if (IsProtectedName(lowName)) {
        if (outMsg && outMsgLen > 0) {
            wcscpy_s(outMsg, (size_t)outMsgLen, L"该进程为系统关键进程, 已禁止强制结束");
        }
        return FALSE;
    }

    // ---- 3. 内置保护: 主服务自身(被结束会导致远程失联) ----
    wchar_t selfExe[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, selfExe, MAX_PATH);
    std::wstring selfName = ExtractFileName(selfExe);
    if (_wcsicmp(procName.c_str(), selfName.c_str()) == 0) {
        if (outMsg && outMsgLen > 0) {
            wcscpy_s(outMsg, (size_t)outMsgLen, L"不能结束主服务自身进程");
        }
        return FALSE;
    }

    // ---- 4. 枚举进程并匹配 ----
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"进程快照失败");
        return FALSE;
    }
    DWORD selfPid = GetCurrentProcessId();
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    int killed = 0;
    int denied = 0;
    bool foundAny = false;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, procName.c_str()) != 0) continue;  // 大小写不敏感匹配
            foundAny = true;
            // 跳过无法结束的系统进程与自身
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4) continue;
            if (pe.th32ProcessID == selfPid) continue;
            // 打开进程并强制结束
            HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
            if (!hProc) {
                denied++;
                continue;
            }
            BOOL ok = TerminateProcess(hProc, 1);
            CloseHandle(hProc);
            if (ok) killed++;
            else denied++;
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);

    // ---- 5. 汇总结果 ----
    if (!foundAny) {
        std::wstring msg = L"未找到进程: " + procName;
        if (outMsg && outMsgLen > 0) {
            wcsncpy_s(outMsg, (size_t)outMsgLen, msg.c_str(), _TRUNCATE);
        }
        return FALSE;
    }
    if (killed > 0) {
        std::wstring msg = L"已强制结束 " + std::to_wstring(killed) + L" 个进程: " + procName;
        if (denied > 0) {
            msg += L" (其中 " + std::to_wstring(denied) + L" 个拒绝访问)";
        }
        if (outMsg && outMsgLen > 0) {
            wcsncpy_s(outMsg, (size_t)outMsgLen, msg.c_str(), _TRUNCATE);
        }
        // 统一日志
        {
            char lb[300];
            std::string un = BqW2U(procName);
            snprintf(lb, sizeof(lb), u8"强杀进程: %s (结束%d个)", un.c_str(), killed);
            BqLog_Write(lb);
        }
        return TRUE;
    }
    std::wstring msg = L"无法结束进程(拒绝访问): " + procName;
    if (denied > 0) {
        msg += L", 共 " + std::to_wstring(denied) + L" 个";
    }
    if (outMsg && outMsgLen > 0) {
        wcsncpy_s(outMsg, (size_t)outMsgLen, msg.c_str(), _TRUNCATE);
    }
    return FALSE;
}

// ============================================================================
// DllMain: DLL入口函数
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    (void)lpReserved;
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);  // 禁用DLL线程通知以减少开销
        break;
    case DLL_PROCESS_DETACH:
        g_inited = false;
        break;
    }
    return TRUE;
}
