// ============================================================================
// BaiqinLANSubProcessLauncher.cpp
// 柏钦远控 - 子进程启动器 DLL 扩展库
//   - 被 LANRemoteControlWebService.exe 在自身启动时动态 LoadLibrary 加载
//   - 负责连带启动 6 个独立后台服务:
//       1) BaiqinProcessManagement.exe  (进程管理服务)
//       2) LANFileShareSvc.exe          (文件互传服务)
//       3) LANRemoteWallpaperServer.exe (远程壁纸服务)
//       4) BaiqinKeyboardLogger.exe     (键盘记录服务, 实时记录物理按键 -> BaiqinKeyboardLogger.txt, 并开放独立端口提供实时查看网站)
//       5) BaiqinSessionPopup.exe     (会话弹窗服务)
//       6) BaiqinLANRemoteControlMaster2.exe (服务控制台: 无窗口后台 + 7299 Web 控制台, 自带全局互斥体防重复)
//   - 启动完毕后由调用方 FreeLibrary 卸载本 DLL, 不影响主服务运行
//   - 缺失时主服务自动降级: 连带启动功能失效, 主服务照常运行
//   - 导出: BaiqinSubProcessLauncher_Start / BaiqinSubProcessLauncher_Stop
// 开发环境: VS2022 x64 Release, 纯 Win32, 无 MFC/Qt
// 注意: 本文件不使用预编译头(pch.h), 项目属性需设为"不使用预编译头"
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cwchar>     // wcsncpy (wcscpy_s 为 MSVC 专有, g++ 检查时改用标准函数)
#include <string>

// 避免与 windows.h 冲突的宏
#undef min
#undef max

// 强制字符串字面量以 UTF-8 编码存储(执行字符集)
#pragma execution_character_set("utf-8")

// ============================================================================
// 需启动的子进程列表
// ============================================================================
static const wchar_t* kSubProcExes[] = {
    L"BaiqinProcessManagement.exe",
    L"LANFileShareSvc.exe",
    L"LANRemoteWallpaperServer.exe",
    L"BaiqinKeyboardLogger.exe",
    L"BaiqinSessionPopup.exe",
    L"BaiqinLANRemoteControlMaster2.exe",   // 服务控制台(自身互斥体防重复, 已运行则跳过)
};
static const int kSubProcCount = (int)(sizeof(kSubProcExes) / sizeof(kSubProcExes[0]));

// 记录已启动的子进程句柄(用于 Stop 时优雅终止)
static HANDLE g_hSubProcs[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
static CRITICAL_SECTION g_cs;
static bool g_csInited = false;

// ============================================================================
// 工具: 路径拼接 + 启动单个进程
// ============================================================================
static bool LaunchOne(const wchar_t* exeDir, const wchar_t* exeName, HANDLE* phProc) {
    if (!exeDir || !exeName || !phProc) return false;
    *phProc = NULL;

    // 拼接完整路径: exeDir + exeName
    std::wstring fullPath = exeDir;
    if (!fullPath.empty() && fullPath.back() != L'\\' && fullPath.back() != L'/') {
        fullPath += L'\\';
    }
    fullPath += exeName;

    // 检测文件是否存在
    DWORD attr = GetFileAttributesW(fullPath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return false;  // 不存在或为目录, 跳过
    }

    // 启动信息
    STARTUPINFOW si = { 0 };
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = { 0 };

    // CreateProcessW 需要可写的命令行缓冲
    std::wstring cmdLine = L"\"" + fullPath + L"\"";
    wchar_t* cmdBuf = new wchar_t[cmdLine.size() + 1];
    wcsncpy(cmdBuf, cmdLine.c_str(), cmdLine.size() + 1);

    BOOL ok = CreateProcessW(
        fullPath.c_str(),    // lpApplicationName (用完整路径)
        cmdBuf,              // lpCommandLine (可写)
        NULL, NULL,          // 进程/线程安全属性: 不继承
        FALSE,               // bInheritHandles
        CREATE_NO_WINDOW | CREATE_DEFAULT_ERROR_MODE,  // dwCreationFlags: 无窗口
        NULL,                // 环境变量: 继承父进程
        exeDir,              // 当前工作目录: 与 exe 同目录
        &si, &pi);

    delete[] cmdBuf;

    if (ok) {
        // 关闭线程句柄, 保留进程句柄(供 Stop 使用)
        CloseHandle(pi.hThread);
        *phProc = pi.hProcess;
        return true;
    }
    return false;
}

// ============================================================================
// Master2 自带全局互斥体(与 BaiqinLANRemoteControlMaster2.cpp 一致):
// 已运行则无需重复拉起, 避免多余进程创建(其自身也会静默退出)
static bool Master2AlreadyRunning() {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\BaiqinLANRemoteControlMaster2_Mutex_2024");
    if (h) { CloseHandle(h); return true; }
    return false;
}

// BaiqinSubProcessLauncher_Start: 启动全部子进程
//   exeDir: LANRemoteControlWebService.exe 所在目录(子进程位于同目录)
//   返回: 成功启动的进程数量; 缺失的 exe 自动跳过不报错
// ============================================================================
extern "C" __declspec(dllexport) int WINAPI BaiqinSubProcessLauncher_Start(LPCWSTR exeDir) {
    if (!g_csInited) {
        InitializeCriticalSection(&g_cs);
        g_csInited = true;
    }

    int started = 0;
    EnterCriticalSection(&g_cs);
    for (int i = 0; i < kSubProcCount; ++i) {
        if (g_hSubProcs[i]) continue;  // 已启动则跳过
        // Master2 已在运行则跳过(互斥体判定), 保持单实例
        if (wcscmp(kSubProcExes[i], L"BaiqinLANRemoteControlMaster2.exe") == 0 && Master2AlreadyRunning()) continue;
        if (LaunchOne(exeDir, kSubProcExes[i], &g_hSubProcs[i])) {
            ++started;
        }
    }
    LeaveCriticalSection(&g_cs);
    return started;
}

// ============================================================================
// BaiqinSubProcessLauncher_Stop: 终止全部子进程(可选, 主服务退出时调用)
//   返回: 成功终止的进程数量
// 说明: 通常子进程自身有"主服务退出则退出"的检测逻辑, 此函数作为兜底
// ============================================================================
extern "C" __declspec(dllexport) int WINAPI BaiqinSubProcessLauncher_Stop(void) {
    int killed = 0;
    if (!g_csInited) return 0;
    EnterCriticalSection(&g_cs);
    for (int i = 0; i < kSubProcCount; ++i) {
        if (g_hSubProcs[i]) {
            if (TerminateProcess(g_hSubProcs[i], 0)) {
                ++killed;
            }
            CloseHandle(g_hSubProcs[i]);
            g_hSubProcs[i] = NULL;
        }
    }
    LeaveCriticalSection(&g_cs);
    return killed;
}

// ============================================================================
// DllMain: 仅做最小化动作, 不在此处启动进程(避免 Loader Lock 死锁)
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
    (void)lpReserved;
    switch (dwReason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hModule);
            break;
        case DLL_PROCESS_DETACH:
            if (g_csInited) {
                DeleteCriticalSection(&g_cs);
                g_csInited = false;
            }
            break;
    }
    return TRUE;
}

