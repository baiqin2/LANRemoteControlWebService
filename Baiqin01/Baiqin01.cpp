// Baiqin01.cpp — 防火墙规则自检前置启动器（纯后台、无窗口、不联网、不驻留）
// 链路：自检名单内 exe 出入站规则是否齐全（以注册表持久化键为权威口径）
//   ├─ 缺规则 → 三层通道逐个补入站+出站放行规则：COM → netsh → 注册表兜底
//   │           每条写入后按注册表口径回读校验，结果追加到 %TEMP%\Baiqin01_fw.log
//   ├─ 规则齐全 → 不补规则、不改动防火墙开关 → 直接拉起宿主 → 自身退出
// 收尾：拉起宿主前先检测宿主是否已在运行；已运行则跳过重复启动，直接退出。
// 说明：全程不读取/关闭/开启/还原防火墙开关，不生成任何 ini 缓存文件。
// 口径说明：第三方安全软件可能代理防火墙 COM 通道，Item 按名返回影子缓存条目，
//          其名称/路径/方向均可被回填，故 COM 集合不作为"规则已存在"的判定依据；
//          存在性与落盘校验一律以注册表持久化键 FirewallRules 为准。

#include <windows.h>
#include <netfw.h>
#include <oleauto.h>
#include <tlhelp32.h>
#include <stdarg.h>
#include "Baiqin01.h"   // 受保护文件清单（系统/隐藏属性保护，与 Master 共用单一数据源）

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "advapi32.lib")
// 显式指定窗口子系统与 wWinMain 入口：工程即使保持默认控制台设置，
// 也能正确链接（修复 LNK2001 无法解析 main），且不产生任何控制台窗口
#pragma comment(linker, "/SUBSYSTEM:WINDOWS")
#pragma comment(linker, "/ENTRY:wWinMainCRTStartup")
// 注：requireAdministrator manifest 由 rc 内嵌（RT_MANIFEST ID 1）。

// 目标主服务文件名（与 Baiqin01.exe 同目录部署，路径写死，不做多路径搜索）
static const WCHAR g_ServiceExeName[] = L"LANRemoteControlWebService.exe";

// ---- 防火墙规则托管: 产品清单（硬编码, 只写文件名; cpp 内不出现任何绝对路径,
//      运行时一律用"自身所在目录 + 文件名"拼接绝对路径） ----
static const WCHAR* g_ProductExeList[] =
{
    L"Baiqin01.exe",
    L"Baiqin03.exe",
    L"BaiqinDynamicImageLibrary.exe",
    L"BaiqinKeyboardLogger.exe",
    L"BaiqinLANRemoteControlMaster.exe",
    L"BaiqinLANRemoteControlMaster2.exe",
    L"BaiqinProcessManagement.exe",
    L"BaiqinSessionPopup.exe",
    L"BaiqinSessionPopup2.exe",
    L"LANFileShareSvc.exe",
    L"LANRemoteControlWebService.exe",
    L"LANRemoteWallpaperServer.exe"
};
static const int g_ProductExeCount =
    sizeof(g_ProductExeList) / sizeof(g_ProductExeList[0]);   // 12 项 → 入站+出站共 24 条

// 规则名前缀（与 BaiqinLANRemoteControlMaster.cpp 中的定义逐字一致, 否则 Master 删不掉）
// 最终规则名: Baiqin01_FW_In_<exe文件名> / Baiqin01_FW_Out_<exe文件名>
static const WCHAR g_FwRulePrefixIn[]  = L"Baiqin01_FW_In_";
static const WCHAR g_FwRulePrefixOut[] = L"Baiqin01_FW_Out_";

// 补规则后的等待时长：1.42 秒
static const DWORD g_DelayMs = 1420;

// 防火墙规则注册表持久化键（存在性判定与落盘校验的权威口径）
static const WCHAR g_FwRegKey[] =
    L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\FirewallRules";
// 运行日志文件名（位于 %TEMP%，仅记录自检/补规则/安全软件检测结果，不影响主流程）
static const WCHAR g_LogFileName[] = L"Baiqin01_fw.log";

// 取自身所在目录（保留末尾反斜杠），失败返回 FALSE
static BOOL GetOwnDir(WCHAR szDir[MAX_PATH])
{
    DWORD dwLen = GetModuleFileNameW(NULL, szDir, MAX_PATH);
    if (dwLen == 0 || dwLen >= MAX_PATH)
        return FALSE;

    WCHAR* pSlash = NULL;
    for (WCHAR* p = szDir; *p != L'\0'; ++p)
    {
        if (*p == L'\\' || *p == L'/')
            pSlash = p;
    }
    if (pSlash == NULL)
        return FALSE;
    *(pSlash + 1) = L'\0';
    return TRUE;
}

// ---- 运行日志：追加写入 %TEMP%\Baiqin01_fw.log，任何失败静默忽略 ----
static void FwLog(const WCHAR* szFmt, ...)
{
    WCHAR szPath[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, szPath);
    if (n == 0 || n >= MAX_PATH)
        return;
    if (lstrlenW(szPath) + lstrlenW(g_LogFileName) >= MAX_PATH)
        return;
    lstrcatW(szPath, g_LogFileName);

    WCHAR szMsg[1024];
    va_list args;
    va_start(args, szFmt);
    wvsprintfW(szMsg, szFmt, args);
    va_end(args);

    SYSTEMTIME st;
    GetLocalTime(&st);
    WCHAR szLine[1280];
    wsprintfW(szLine, L"[%04d-%02d-%02d %02d:%02d:%02d] %s\r\n",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, szMsg);

    HANDLE hFile = CreateFileW(szPath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return;
    SetFilePointer(hFile, 0, NULL, FILE_END);
    DWORD dwWritten = 0;
    WriteFile(hFile, szLine, (DWORD)(lstrlenW(szLine) * sizeof(WCHAR)), &dwWritten, NULL);
    CloseHandle(hFile);
}

// 检测宿主进程是否已在运行（按映像名大小写不敏感匹配）。
// 快照失败按"未运行"处理返回 FALSE（照常拉起，避免漏启动）。
static BOOL IsHostRunning(void)
{
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE)
        return FALSE;

    BOOL fFound = FALSE;
    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);

    if (Process32FirstW(hSnap, &pe))
    {
        do
        {
            if (_wcsicmp(pe.szExeFile, g_ServiceExeName) == 0)
            {
                fFound = TRUE;
                break;
            }
        } while (Process32NextW(hSnap, &pe));
    }

    CloseHandle(hSnap);
    return fFound;
}

// 注册表口径：在持久化键值数据中精确匹配 Name=<规则名>| 段（权威存在性判定）
static BOOL RegRuleExists(const WCHAR* szName)
{
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, g_FwRegKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return FALSE;

    BOOL fFound = FALSE;
    WCHAR szField[260];
    wsprintfW(szField, L"Name=%s|", szName);

    DWORD dwIndex = 0;
    BYTE buf[16384];
    DWORD dwDataLen;
    WCHAR szValueName[256];
    DWORD dwNameLen;

    while (!fFound)
    {
        dwNameLen = _countof(szValueName);
        dwDataLen = sizeof(buf);
        LONG rc = RegEnumValueW(hKey, dwIndex, szValueName, &dwNameLen, NULL,
                                NULL, buf, &dwDataLen);
        if (rc != ERROR_SUCCESS)
            break;
        if (dwDataLen > 0 && dwDataLen < sizeof(buf))
        {
            buf[dwDataLen / sizeof(WCHAR)] = L'\0';
            if (wcsstr((const WCHAR*)buf, szField) != NULL)
                fFound = TRUE;
        }
        ++dwIndex;
    }

    RegCloseKey(hKey);
    return fFound;
}

// 通道 1：COM 添加一条放行规则（全部 Profile、ANY 协议、Enabled）。
// 任一设置失败返回 FALSE, 静默不弹窗。
static BOOL FwAddRule(INetFwRules* pRules, const WCHAR* szName,
                      const WCHAR* szAppPath, NET_FW_RULE_DIRECTION dir)
{
    HRESULT hr;
    INetFwRule* pRule = NULL;
    BOOL fOk = FALSE;

    hr = CoCreateInstance(CLSID_NetFwRule, NULL, CLSCTX_INPROC_SERVER,
                          IID_INetFwRule, (void**)&pRule);
    if (FAILED(hr) || pRule == NULL)
        return FALSE;

    BSTR bstrName = SysAllocString(szName);
    BSTR bstrApp  = SysAllocString(szAppPath);
    if (bstrName != NULL && bstrApp != NULL)
    {
        fOk = TRUE;
        if (FAILED(pRule->put_Name(bstrName)))            fOk = FALSE;
        if (FAILED(pRule->put_ApplicationName(bstrApp)))  fOk = FALSE;
        pRule->put_Protocol(NET_FW_IP_PROTOCOL_ANY);
        pRule->put_Direction(dir);
        pRule->put_Action(NET_FW_ACTION_ALLOW);
        pRule->put_Enabled(VARIANT_TRUE);
        pRule->put_Profiles(NET_FW_PROFILE2_ALL);
        if (FAILED(pRules->Add(pRule)))                   fOk = FALSE;
    }

    if (bstrName) SysFreeString(bstrName);
    if (bstrApp)  SysFreeString(bstrApp);
    pRule->Release();
    return fOk;
}

// 执行 netsh 命令（隐藏窗口，等待退出码；退出码 0 视为成功）
static BOOL RunNetsh(const WCHAR* szCmdLine)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    ZeroMemory(&pi, sizeof(pi));

    WCHAR szCmd[2048];
    lstrcpynW(szCmd, szCmdLine, _countof(szCmd));

    if (!CreateProcessW(L"netsh.exe", szCmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return FALSE;

    WaitForSingleObject(pi.hProcess, 10000);
    DWORD dwCode = 0;
    GetExitCodeProcess(pi.hProcess, &dwCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return dwCode == 0;
}

// 通道 2：netsh 兜底添加放行规则
static BOOL NetshAddRule(const WCHAR* szName, const WCHAR* szAppPath, BOOL fIn)
{
    WCHAR szCmd[2048];
    wsprintfW(szCmd,
        L"netsh.exe advfirewall firewall add rule name=\"%s\" dir=%s action=allow "
        L"program=\"%s\" enable=yes profile=any protocol=any",
        szName, fIn ? L"in" : L"out", szAppPath);
    return RunNetsh(szCmd);
}

// 通道 3：注册表兜底直写持久化键（需防火墙服务重载或重启后生效，仅作兜底）
static BOOL RegWriteRule(const WCHAR* szName, const WCHAR* szAppPath,
                         NET_FW_RULE_DIRECTION dir)
{
    HKEY hKey;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, g_FwRegKey, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &hKey, NULL) != ERROR_SUCCESS)
        return FALSE;

    GUID guid;
    if (CoCreateGuid(&guid) != S_OK)
    {
        RegCloseKey(hKey);
        return FALSE;
    }
    WCHAR szGuid[64];
    StringFromGUID2(guid, szGuid, _countof(szGuid));

    WCHAR szData[2048];
    wsprintfW(szData,
        L"v2.30|Action=Allow|Active=TRUE|Dir=%s|Protocol=255|"
        L"Profile=Domain|Profile=Private|Profile=Public|App=%s|Name=%s|",
        dir == NET_FW_RULE_DIR_IN ? L"In" : L"Out", szAppPath, szName);

    LSTATUS rc = RegSetValueExW(hKey, szGuid, 0, REG_SZ,
        (const BYTE*)szData,
        (DWORD)((lstrlenW(szData) + 1) * sizeof(WCHAR)));
    RegCloseKey(hKey);
    return rc == ERROR_SUCCESS;
}

// 三层通道补一条规则，回读以注册表口径为准。
// 返回通道：0=COM 落盘  1=netsh 落盘  2=注册表兜底落盘  -1=全部未落盘
static int AddRuleMultiChannel(INetFwRules* pRules, const WCHAR* szName,
                               const WCHAR* szAppPath, NET_FW_RULE_DIRECTION dir)
{
    BOOL fIn = (dir == NET_FW_RULE_DIR_IN);

    // 通道 1：COM
    if (FwAddRule(pRules, szName, szAppPath, dir))
    {
        if (RegRuleExists(szName))
        {
            FwLog(L"[OK-COM] %s", szName);
            return 0;
        }
        FwLog(L"[COM 写入后注册表未命中] %s, 转 netsh 兜底", szName);
    }
    else
    {
        FwLog(L"[COM 失败] %s, 转 netsh 兜底", szName);
    }

    // 通道 2：netsh
    if (NetshAddRule(szName, szAppPath, fIn))
    {
        if (RegRuleExists(szName))
        {
            FwLog(L"[OK-NETSH] %s", szName);
            return 1;
        }
        FwLog(L"[netsh 写入后注册表未命中] %s, 转注册表兜底", szName);
    }
    else
    {
        FwLog(L"[netsh 失败] %s, 转注册表兜底", szName);
    }

    // 通道 3：注册表兜底
    if (RegWriteRule(szName, szAppPath, dir))
    {
        FwLog(L"[OK-REG] %s (需防火墙重载/重启后生效)", szName);
        return 2;
    }

    FwLog(L"[REG 失败] %s 全部通道未落盘", szName);
    return -1;
}

// 检测本机 360 类安全软件（进程/服务/安装目录/内核驱动键），结果写入日志
static void DetectSecuritySoftware(void)
{
    BOOL fHit = FALSE;

    static const WCHAR* szProcNames[] =
    {
        L"360Safe.exe", L"360sd.exe", L"360tray.exe", L"ZhuDongFangYu.exe",
        L"360se.exe", L"360huabao.exe", L"sesvc.exe", L"SeAppService.exe"
    };
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap != INVALID_HANDLE_VALUE)
    {
        PROCESSENTRY32W pe;
        ZeroMemory(&pe, sizeof(pe));
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(hSnap, &pe))
        {
            do
            {
                for (int i = 0; i < _countof(szProcNames); ++i)
                {
                    if (_wcsicmp(pe.szExeFile, szProcNames[i]) == 0)
                    {
                        FwLog(L"[安全软件] 检测到进程: %s", pe.szExeFile);
                        fHit = TRUE;
                    }
                }
            } while (Process32NextW(hSnap, &pe));
        }
        CloseHandle(hSnap);
    }

    static const WCHAR* szSvcNames[] =
    {
        L"ZhuDongFangYu", L"Q360AMPPL", L"360sd", L"QHActiveDefense"
    };
    SC_HANDLE hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (hScm != NULL)
    {
        for (int i = 0; i < _countof(szSvcNames); ++i)
        {
            SC_HANDLE hSvc = OpenServiceW(hScm, szSvcNames[i], SERVICE_QUERY_STATUS);
            if (hSvc != NULL)
            {
                FwLog(L"[安全软件] 检测到服务: %s", szSvcNames[i]);
                fHit = TRUE;
                CloseServiceHandle(hSvc);
            }
        }
        CloseServiceHandle(hScm);
    }

    static const WCHAR* szDirs[] =
    {
        L"C:\\Program Files (x86)\\360",
        L"C:\\Program Files\\360"
    };
    for (int i = 0; i < _countof(szDirs); ++i)
    {
        if (GetFileAttributesW(szDirs[i]) != INVALID_FILE_ATTRIBUTES)
        {
            FwLog(L"[安全软件] 检测到安装目录: %s", szDirs[i]);
            fHit = TRUE;
        }
    }

    HKEY hKey;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS)
    {
        DWORD dwIndex = 0;
        WCHAR szSub[256];
        DWORD dwLen;
        while (TRUE)
        {
            dwLen = _countof(szSub);
            if (RegEnumKeyExW(hKey, dwIndex, szSub, &dwLen, NULL, NULL, NULL, NULL)
                != ERROR_SUCCESS)
                break;
            if (_wcsnicmp(szSub, L"360", 3) == 0)
            {
                FwLog(L"[安全软件] 检测到内核驱动: %s", szSub);
                fHit = TRUE;
            }
            ++dwIndex;
        }
        RegCloseKey(hKey);
    }

    if (fHit)
        FwLog(L"[安全软件] 本机存在第三方安全软件管控, 规则可能被拦截或未落盘");
    else
        FwLog(L"[安全软件] 未检测到 360 类安全软件");
}

// 自检：遍历名单，目录中存在的 exe 入站+出站规则是否齐全（注册表口径）；任一缺失返回 TRUE
static BOOL SelfCheckNeedFix(INetFwRules* pRules, const WCHAR* szDir)
{
    UNREFERENCED_PARAMETER(pRules);
    BOOL fNeedFix = FALSE;
    WCHAR szAppPath[MAX_PATH];
    WCHAR szRuleName[MAX_PATH];

    for (int i = 0; i < g_ProductExeCount; ++i)
    {
        wsprintfW(szAppPath, L"%s%s", szDir, g_ProductExeList[i]);
        if (GetFileAttributesW(szAppPath) == INVALID_FILE_ATTRIBUTES)
            continue;   // exe 不在本目录 → 跳过, 不计入缺规则

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixIn, g_ProductExeList[i]);
        if (!RegRuleExists(szRuleName))
        {
            fNeedFix = TRUE;
            continue;
        }

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixOut, g_ProductExeList[i]);
        if (!RegRuleExists(szRuleName))
            fNeedFix = TRUE;
    }
    return fNeedFix;
}

// 仅补自检判定缺失的入站/出站规则；已存在跳过；单条失败静默继续，不中断整体流程
static void AddMissingRules(INetFwRules* pRules, const WCHAR* szDir)
{
    WCHAR szAppPath[MAX_PATH];
    WCHAR szRuleName[MAX_PATH];
    int nCom = 0, nNetsh = 0, nReg = 0, nFail = 0;

    for (int i = 0; i < g_ProductExeCount; ++i)
    {
        wsprintfW(szAppPath, L"%s%s", szDir, g_ProductExeList[i]);
        if (GetFileAttributesW(szAppPath) == INVALID_FILE_ATTRIBUTES)
            continue;

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixIn, g_ProductExeList[i]);
        if (!RegRuleExists(szRuleName))
        {
            int ch = AddRuleMultiChannel(pRules, szRuleName, szAppPath, NET_FW_RULE_DIR_IN);
            if (ch == 0) ++nCom; else if (ch == 1) ++nNetsh;
            else if (ch == 2) ++nReg; else ++nFail;
        }

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixOut, g_ProductExeList[i]);
        if (!RegRuleExists(szRuleName))
        {
            int ch = AddRuleMultiChannel(pRules, szRuleName, szAppPath, NET_FW_RULE_DIR_OUT);
            if (ch == 0) ++nCom; else if (ch == 1) ++nNetsh;
            else if (ch == 2) ++nReg; else ++nFail;
        }
    }

    FwLog(L"[汇总] COM 落盘 %d, netsh 兜底落盘 %d, 注册表兜底落盘 %d, 未落盘 %d",
          nCom, nNetsh, nReg, nFail);
}

// 给清单内、本目录存在的文件叠加 系统+隐藏 属性；已带该属性则跳过；保留原有其他属性。
// 幂等：重复执行不重复叠加；写失败静默记日志，不阻塞启动链路。
static void ApplyProtectedAttributes(const WCHAR* szDir)
{
    const DWORD dwProtect = FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN;
    WCHAR szPath[MAX_PATH];
    int nApplied = 0, nSkip = 0, nMissing = 0;

    for (int i = 0; i < BQ_PROTECTED_ATTR_FILE_COUNT; ++i)
    {
        wsprintfW(szPath, L"%s%s", szDir, BQ_PROTECTED_ATTR_FILES[i]);
        DWORD dwAttr = GetFileAttributesW(szPath);
        if (dwAttr == INVALID_FILE_ATTRIBUTES)
        {
            ++nMissing;
            continue;   // 不在本目录 → 跳过
        }
        if ((dwAttr & dwProtect) == dwProtect)
        {
            ++nSkip;    // 已带系统+隐藏 → 跳过
            continue;
        }
        if (SetFileAttributesW(szPath, dwAttr | dwProtect))
            ++nApplied;
        else
            FwLog(L"[属性] 叠加系统/隐藏失败: %s (err=%d)", BQ_PROTECTED_ATTR_FILES[i], GetLastError());
    }
    FwLog(L"[属性] 叠加完成: 新增 %d, 已存在跳过 %d, 目录缺失 %d", nApplied, nSkip, nMissing);
}

// 规则自检与补规则段：一次 COM 会话内完成。
// 不读取/不改动防火墙开关；COM / Policy2 创建失败 → 仅跳过 COM 通道,
// netsh / 注册表兜底与后续拉起宿主照常进行（不阻塞启动）。
static void RunFirewallWork(const WCHAR* szDir)
{
    FwLog(L"==== Baiqin01 防火墙自检开始 ====");
    FwLog(L"程序目录: %s", szDir);
    DetectSecuritySoftware();

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    BOOL fComInit = SUCCEEDED(hr) ? TRUE : FALSE;

    INetFwPolicy2* pPolicy = NULL;
    hr = CoCreateInstance(CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                          IID_INetFwPolicy2, (void**)&pPolicy);
    if (FAILED(hr) || pPolicy == NULL)
    {
        FwLog(L"[COM] 防火墙策略对象创建失败, COM 通道跳过");
        if (fComInit)
            CoUninitialize();
        return;
    }

    INetFwRules* pRules = NULL;
    if (SUCCEEDED(pPolicy->get_Rules(&pRules)) && pRules != NULL)
    {
        if (SelfCheckNeedFix(pRules, szDir))
        {
            AddMissingRules(pRules, szDir);   // 三层通道补缺失的入站/出站规则
            Sleep(g_DelayMs);                 // 延迟 1.42 秒, 等待规则生效
        }
        else
        {
            FwLog(L"规则已齐全, 跳过补规则");
        }
        // 规则齐全：不补规则、不改动任何防火墙开关
        pRules->Release();
        pRules = NULL;
    }
    else
    {
        FwLog(L"[COM] 获取规则集合失败, COM 通道跳过");
    }

    pPolicy->Release();
    pPolicy = NULL;

    if (fComInit)
        CoUninitialize();

    // 防火墙规则处理完成后，幂等叠加清单文件的 系统+隐藏 属性（已带则跳过）
    ApplyProtectedAttributes(szDir);
}

// SAL 批注与 winbase.h 中 wWinMain 原型保持一致，消除 C28251 批注不一致警告
int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
                      _In_opt_ HINSTANCE hPrevInstance,
                      _In_ LPWSTR lpCmdLine,
                      _In_ int nCmdShow)
{
    UNREFERENCED_PARAMETER(hInstance);
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    UNREFERENCED_PARAMETER(nCmdShow);

    WCHAR szDir[MAX_PATH];
    if (!GetOwnDir(szDir))
        return 0;

    // Step 1：拼出主服务完整路径，不存在则静默退出
    WCHAR szExePath[MAX_PATH];
    wsprintfW(szExePath, L"%s%s", szDir, g_ServiceExeName);

    if (GetFileAttributesW(szExePath) == INVALID_FILE_ATTRIBUTES)
    {
        FwLog(L"[启动] 宿主 %s 不存在, 退出", g_ServiceExeName);
        return 0;
    }

    // Step 2：规则自检；缺规则则三层通道补出入站规则并等待 1.42 秒（不改动防火墙开关）
    RunFirewallWork(szDir);

    // Step 3：宿主已在运行 → 跳过重复启动，直接退出（不重复拉起实例）
    if (IsHostRunning())
    {
        FwLog(L"[启动] 宿主已在运行, 跳过重复启动");
        return 0;
    }

    // Step 4：拉起主控服务（工作目录设为自身目录，保证能找到同目录资源）
    WCHAR szCmdLine[MAX_PATH];
    wsprintfW(szCmdLine, L"\"%s\"", szExePath);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessW(szExePath, szCmdLine, NULL, NULL, FALSE,
                        0, NULL, szDir, &si, &pi))
    {
        FwLog(L"[启动] 拉起宿主失败: %s", szExePath);
        return 0;
    }

    FwLog(L"[启动] 宿主已拉起: %s", szExePath);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    // Step 5：短暂等待子进程完成初始化后自身退出（不计入 1.42 秒延迟）
    Sleep(200);
    return 0;
}
