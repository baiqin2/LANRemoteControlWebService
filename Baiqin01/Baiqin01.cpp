// Baiqin01.cpp — 防火墙自检前置启动器（纯后台、无窗口、不联网、不驻留）
// 新链路：先自检规则是否齐全，再按三态分流：
//   情况1 防火墙开启 + 缺规则：原始状态落盘 %temp%\BaiqinTemp.ini → 关闭防火墙
//          → 逐个补出入站规则 → 延迟 1.42 秒 → 按 ini 逐 profile 还原状态
//          → 直删 ini（跳过回收站）→ 拉起宿主 → 自身退出
//   情况2 防火墙原本关闭 + 缺规则：跳过记录/还原 → 幂等兜底关闭 → 补规则
//          → 延迟 1.42 秒 → 保持原关闭状态 → 拉起宿主 → 自身退出
//   情况3 规则已齐全（防火墙开关任意）：不写 ini、不关/不开防火墙、不加规则
//          → 保留原状态 → 拉起宿主 → 自身退出

#include <windows.h>
#include <netfw.h>
#include <oleauto.h>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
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

// 临时状态文件（仅情况1 生成）：%temp%\BaiqinTemp.ini
static const WCHAR g_TempIniName[] = L"BaiqinTemp.ini";
static const WCHAR g_IniSection[]  = L"Firewall";
static const WCHAR g_IniDomain[]   = L"Domain";
static const WCHAR g_IniPrivate[]  = L"Private";
static const WCHAR g_IniPublic[]   = L"Public";
static const WCHAR g_IniOverall[]  = L"Overall";
static const WCHAR g_IniTime[]     = L"Time";

// 补规则后的等待时长：1.42 秒
static const DWORD g_DelayMs = 1420;

// 三配置文件枚举与 ini 键名一一对应
static const NET_FW_PROFILE_TYPE2 g_Profiles[3] =
{
    NET_FW_PROFILE2_DOMAIN,
    NET_FW_PROFILE2_PRIVATE,
    NET_FW_PROFILE2_PUBLIC
};
static const WCHAR* g_ProfileKeys[3] =
{
    g_IniDomain,
    g_IniPrivate,
    g_IniPublic
};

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

// 拼出临时 ini 完整路径（%temp%\BaiqinTemp.ini），失败返回 FALSE
static BOOL GetTempIniPath(WCHAR szPath[MAX_PATH])
{
    DWORD n = GetTempPathW(MAX_PATH, szPath);
    if (n == 0 || n >= MAX_PATH)
        return FALSE;
    wsprintfW(&szPath[n], L"%s", g_TempIniName);
    return TRUE;
}

// 关闭防火墙（前向声明, RunFirewallWork 内调用）
static void DisableFirewall(void);

// 按规则名查询规则是否已存在（存在返回 TRUE; 查询失败按不存在处理, 允许重试添加）
static BOOL FwRuleExists(INetFwRules* pRules, const WCHAR* szName)
{
    BSTR bstrName = SysAllocString(szName);
    if (bstrName == NULL)
        return FALSE;

    BOOL fExists = FALSE;
    INetFwRule* pRule = NULL;
    if (SUCCEEDED(pRules->Item(bstrName, &pRule)) && pRule != NULL)
    {
        fExists = TRUE;
        pRule->Release();
    }
    SysFreeString(bstrName);
    return fExists;
}

// 添加一条放行规则（全部 Profile、TCP+UDP、Enabled）。任一设置失败返回 FALSE, 静默不弹窗。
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

// 读取三 profile 防火墙开关：states[i] 为各 profile 状态; *fOn 为任一开启即 TRUE
static void ReadFirewallStates(INetFwPolicy2* pPolicy, BOOL states[3], BOOL* fOn)
{
    *fOn = FALSE;
    for (int i = 0; i < 3; ++i)
    {
        states[i] = FALSE;
        VARIANT_BOOL vbEnabled = VARIANT_FALSE;
        if (SUCCEEDED(pPolicy->get_FirewallEnabled(g_Profiles[i], &vbEnabled)))
        {
            states[i] = (vbEnabled == VARIANT_TRUE);
            if (states[i])
                *fOn = TRUE;
        }
    }
}

// 自检：遍历名单，目录中存在的 exe 入站+出站规则是否齐全；任一缺失返回 TRUE
static BOOL SelfCheckNeedFix(INetFwRules* pRules, const WCHAR* szDir)
{
    BOOL fNeedFix = FALSE;
    WCHAR szAppPath[MAX_PATH];
    WCHAR szRuleName[MAX_PATH];

    for (int i = 0; i < g_ProductExeCount; ++i)
    {
        wsprintfW(szAppPath, L"%s%s", szDir, g_ProductExeList[i]);
        if (GetFileAttributesW(szAppPath) == INVALID_FILE_ATTRIBUTES)
            continue;   // exe 不在本目录 → 跳过, 不计入缺规则

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixIn, g_ProductExeList[i]);
        if (!FwRuleExists(pRules, szRuleName))
        {
            fNeedFix = TRUE;
            continue;
        }

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixOut, g_ProductExeList[i]);
        if (!FwRuleExists(pRules, szRuleName))
            fNeedFix = TRUE;
    }
    return fNeedFix;
}

// 仅补自检判定缺失的入站/出站规则；已存在跳过；单条失败静默继续，不中断整体流程
static void AddMissingRules(INetFwRules* pRules, const WCHAR* szDir)
{
    WCHAR szAppPath[MAX_PATH];
    WCHAR szRuleName[MAX_PATH];

    for (int i = 0; i < g_ProductExeCount; ++i)
    {
        wsprintfW(szAppPath, L"%s%s", szDir, g_ProductExeList[i]);
        if (GetFileAttributesW(szAppPath) == INVALID_FILE_ATTRIBUTES)
            continue;

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixIn, g_ProductExeList[i]);
        if (!FwRuleExists(pRules, szRuleName))
            FwAddRule(pRules, szRuleName, szAppPath, NET_FW_RULE_DIR_IN);

        wsprintfW(szRuleName, L"%s%s", g_FwRulePrefixOut, g_ProductExeList[i]);
        if (!FwRuleExists(pRules, szRuleName))
            FwAddRule(pRules, szRuleName, szAppPath, NET_FW_RULE_DIR_OUT);
    }
}

// 把三 profile 原始状态写入临时 ini（先清掉上一轮残留再写）；写入失败静默, 不阻断后续
static void SaveFirewallState(const WCHAR* szIniPath, const BOOL states[3], BOOL fOn)
{
    DeleteFileW(szIniPath);   // 清除可能残留的旧文件, 避免读到上一轮脏状态

    WCHAR szVal[8];
    for (int i = 0; i < 3; ++i)
    {
        wsprintfW(szVal, L"%d", states[i] ? 1 : 0);
        WritePrivateProfileStringW(g_IniSection, g_ProfileKeys[i], szVal, szIniPath);
    }

    wsprintfW(szVal, L"%d", fOn ? 1 : 0);
    WritePrivateProfileStringW(g_IniSection, g_IniOverall, szVal, szIniPath);

    SYSTEMTIME stLocal;
    GetLocalTime(&stLocal);
    WCHAR szTime[16];
    wsprintfW(szTime, L"%02d:%02d:%02d", stLocal.wHour, stLocal.wMinute, stLocal.wSecond);
    WritePrivateProfileStringW(g_IniSection, g_IniTime, szTime, szIniPath);
}

// 按 ini 逐 profile 还原防火墙状态；缺键/非法值按关闭处理（保守, 不意外打开防火墙）
static void RestoreFirewallState(INetFwPolicy2* pPolicy, const WCHAR* szIniPath)
{
    for (int i = 0; i < 3; ++i)
    {
        int nVal = GetPrivateProfileIntW(g_IniSection, g_ProfileKeys[i], 0, szIniPath);
        VARIANT_BOOL vb = (nVal == 1) ? VARIANT_TRUE : VARIANT_FALSE;
        pPolicy->put_FirewallEnabled(g_Profiles[i], vb);
    }
}

// 防火墙工作段：一次 COM 会话内完成自检与三态分流。
// COM / Policy2 创建失败 → 视为自检不可用：不碰防火墙、不加规则, 直接返回由主流程拉起宿主。
static void RunFirewallWork(const WCHAR* szDir)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    BOOL fComInit = SUCCEEDED(hr) ? TRUE : FALSE;

    INetFwPolicy2* pPolicy = NULL;
    hr = CoCreateInstance(CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                          IID_INetFwPolicy2, (void**)&pPolicy);
    if (FAILED(hr) || pPolicy == NULL)
    {
        if (fComInit)
            CoUninitialize();
        return;
    }

    // 读取三 profile 原始状态
    BOOL states[3];
    BOOL fFirewallOn = FALSE;
    ReadFirewallStates(pPolicy, states, &fFirewallOn);

    // 取规则集并自检是否存在缺规则
    INetFwRules* pRules = NULL;
    BOOL fNeedFix = FALSE;
    if (SUCCEEDED(pPolicy->get_Rules(&pRules)) && pRules != NULL)
        fNeedFix = SelfCheckNeedFix(pRules, szDir);

    // 清理上一轮异常中断残留的临时 ini（情况1 随后会重新生成；情况2/3 不留脏文件）
    WCHAR szIniPath[MAX_PATH];
    BOOL fIniAvail = GetTempIniPath(szIniPath);
    if (fIniAvail)
        DeleteFileW(szIniPath);

    if (fNeedFix && pRules != NULL)
    {
        if (fFirewallOn)
        {
            // ---- 情况1：防火墙开启 + 缺规则 ----
            if (fIniAvail)
            {
                SaveFirewallState(szIniPath, states, fFirewallOn);   // [1] 落盘原始状态
                DisableFirewall();                                  // [2] 关闭防火墙
                AddMissingRules(pRules, szDir);                     // [3] 逐个补规则
                Sleep(g_DelayMs);                                   // [4] 延迟 1.42 秒
                RestoreFirewallState(pPolicy, szIniPath);          // [5] 按 ini 还原状态
                DeleteFileW(szIniPath);                             // [6] 直删 ini, 不进回收站
            }
            else
            {
                // ini 路径不可用：保守关闭后补规则, 不做还原（保持关闭）
                DisableFirewall();
                AddMissingRules(pRules, szDir);
                Sleep(g_DelayMs);
            }
        }
        else
        {
            // ---- 情况2：防火墙原本关闭 + 缺规则 ----
            DisableFirewall();          // 幂等兜底确保关闭（本已关闭, 不改变原状态）
            AddMissingRules(pRules, szDir);
            Sleep(g_DelayMs);           // 延迟 1.42 秒; 之后保持原关闭, 不写/不删 ini
        }
    }
    // ---- 情况3：规则已齐全（fNeedFix = FALSE）：不碰防火墙, 直接落到收尾 ----

    if (pRules != NULL)
    {
        pRules->Release();
        pRules = NULL;
    }
    pPolicy->Release();
    pPolicy = NULL;

    if (fComInit)
        CoUninitialize();
}

// 关闭防火墙（方式一，简单幂等）：netsh advfirewall set allprofiles state off
// 等待 netsh 结束（超时 15 秒）。失败静默继续，不影响后续流程。
static void DisableFirewall(void)
{
    WCHAR szCmd[128];
    wsprintfW(szCmd, L"netsh advfirewall set allprofiles state off");

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    // CREATE_NO_WINDOW：不闪现控制台窗口
    if (!CreateProcessW(NULL, szCmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return;

    WaitForSingleObject(pi.hProcess, 15000);

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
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
        return 0;

    // Step 2：防火墙自检与三态分流（一次 COM 会话内完成）
    RunFirewallWork(szDir);

    // Step 3：拉起主控服务（工作目录设为自身目录，保证能找到同目录资源）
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
        return 0;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    // Step 4：短暂等待子进程完成初始化后自身退出（不计入 1.42 秒延迟）
    Sleep(200);
    return 0;
}
