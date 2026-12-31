/*
 * ============================================================================
 *  BaiqinAboutLanRcWebSvc.cpp
 *  柏钦软件工作室 · "关于"窗口宿主 exe（静态链接 BaiqinStaticGuiShell.lib）
 * ----------------------------------------------------------------------------
 *  外壳、业务区排版与按钮热区由静态库提供；本文件仅填充信息、注册回调、
 *  跑消息循环。链接跳转通过回调 LINK_CLICKED 拿到索引后 ShellExecuteW 打开。
 *  工程：Release | x64 | 静态 MT | Unicode | /utf-8
 * ============================================================================
 */

#include <windows.h>
#include "BaiqinStaticGuiShell.h"

#pragma comment(lib, "shell32.lib")

#ifndef IDI_APP_ICON
#define IDI_APP_ICON 101
#endif

namespace {

const WCHAR* kProductName = L"局域网远控神器";
const WCHAR* kTitle       = L"关于";   // 任务栏按钮 / 任务管理器显示的窗口标题
const WCHAR* kVersion     = L"V2.4.5.0";
const WCHAR* kOrg         = L"柏钦软件工作室";
const WCHAR* kAuthor      = L"詹毅";
const WCHAR* kQq          = L"3419542966";
const WCHAR* kBilibili    = L"柏钦软件工作室";
const WCHAR* kCopyright   = L"Copyright © 2026 柏钦软件工作室";
const WCHAR* kLicense     = L"Apache License 2.0";
const WCHAR* kRepoGithub   = L"https://github.com/baiqin2/LANRemoteControlWebService";
const WCHAR* kRepoGitee    = L"https://gitee.com/baiqin1/LANRemoteControlWebService";

// 单实例互斥体名（本程序专属，避免与其他程序撞名）
const WCHAR* kMutexName       = L"BaiqinAboutLanRcWebSvc_SingleInstance_Mutex";
// 静态库外壳窗口类名（与 BaiqinStaticGuiShell 内 kFrameClassName 保持一致），
// 供第二个实例 FindWindow 找回已有窗口；库未导出该常量，此处仅作查找标识。
const WCHAR* kFrameClassName  = L"BaiqinStaticFrameWindowClass";

// 把已有实例的窗口恢复并切到前台（最小化先还原，再绕前台锁前置）
static void FocusExistingWindow(HWND hWnd)
{
    if (hWnd == nullptr) return;
    if (IsIconic(hWnd)) ShowWindow(hWnd, SW_RESTORE);
    ShowWindow(hWnd, SW_SHOW);

    DWORD foreTid = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    DWORD curTid  = GetCurrentThreadId();
    BOOL attached = FALSE;
    if (foreTid != curTid) attached = AttachThreadInput(foreTid, curTid, TRUE);
    SetForegroundWindow(hWnd);
    BringWindowToTop(hWnd);
    if (attached) AttachThreadInput(foreTid, curTid, FALSE);
}

// 事件回调：业务区跳转按钮 -> 打开对应仓库地址；关闭等事件放行
int WINAPI AboutCallback(BaiqinStaticGuiEvent event, HWND /*hWnd*/, LPARAM lParam, LPVOID /*userData*/)
{
    if (event == BAIQIN_STATIC_EVENT_LINK_CLICKED)
    {
        const WCHAR* url = nullptr;
        switch (lParam)
        {
            case BAIQIN_STATIC_LINK_GITHUB: url = kRepoGithub; break;
            case BAIQIN_STATIC_LINK_GITEE:  url = kRepoGitee; break;
            default: break;
        }
        if (url != nullptr)
        {
            ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    return 0;
}

} // namespace

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR lpCmdLine, _In_ int nCmdShow)
{
    // 单实例：命名互斥体。已存在实例时，找回已有窗口并前置，本实例不重复开窗、直接退出。
    HANDLE hMutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (hMutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        FocusExistingWindow(FindWindowW(kFrameClassName, kTitle));
        CloseHandle(hMutex);
        return 0;
    }

    int rc = BaiqinStaticGuiInit(hInstance, lpCmdLine);
    if (rc != 0) return rc;

    BaiqinStaticAboutInfo info;
    ZeroMemory(&info, sizeof(info));
    info.product    = kProductName;
    info.version    = kVersion;
    info.org        = kOrg;
    info.author     = kAuthor;
    info.qq         = kQq;
    info.bilibili   = kBilibili;
    info.copyright  = kCopyright;
    info.license    = kLicense;
    info.repoGithub = kRepoGithub;
    info.repoGitee  = kRepoGitee;
    info.title      = kTitle;
    BaiqinStaticGuiSetAboutInfo(&info);

    // 加载 exe 内图标并注入窗口（任务栏 / 任务管理器 / 标题栏图标）
    HICON hAppIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    BaiqinStaticGuiSetWindowIcon(hAppIcon);

    BaiqinStaticGuiSetCallback(AboutCallback, nullptr);

    HWND hWnd = BaiqinStaticGuiCreateFrame(nCmdShow);
    if (hWnd == nullptr)
    {
        BaiqinStaticGuiShutdown();
        return 1;
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    BaiqinStaticGuiShutdown();
    return (int)msg.wParam;
}
