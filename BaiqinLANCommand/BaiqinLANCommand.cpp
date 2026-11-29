// ============================================================================
// BaiqinLANCommand.cpp
// 柏钦远控 - CMD 远程命令执行 DLL 扩展库
//   - 被 LANRemoteControlWebService.exe 动态 LoadLibrary 加载
//   - 缺失时主服务自动降级: CMD按钮置灰, 不影响主服务运行
//   - 导出: Command_Init / Command_Execute
//   - 静默执行 cmd /c <命令>, 捕获 stdout+stderr 返回网页端
// 开发环境: VS2022 x64 Release, 纯 Win32, 无 MFC/Qt
// ============================================================================

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// 避免与 windows.h 冲突的宏
#undef min
#undef max

// ============================================================================
// DLL 入口
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
    (void)hModule; (void)dwReason; (void)lpReserved;
    return TRUE;
}

// ============================================================================
// Command_Init: 初始化(预留, 接收配置目录)
//   返回 TRUE 表示 DLL 可用
// ============================================================================
extern "C" __declspec(dllexport) BOOL Command_Init(LPCWSTR cfgDir) {
    (void)cfgDir;
    return TRUE;
}

// ============================================================================
// Command_Execute: 静默执行 cmd 命令并捕获输出
//   cmdUtf8:  UTF-8 编码的命令行(如 "dir C:\\ /b")
//   out:      输出缓冲区(UTF-8)
//   outSize:  缓冲区大小(字节)
//   返回: 写入 out 的字节数; <0 表示错误
// ============================================================================
extern "C" __declspec(dllexport) int Command_Execute(const char* cmdUtf8, char* out, int outSize) {
    if (!cmdUtf8 || !out || outSize <= 0) return -1;
    if (strlen(cmdUtf8) == 0) {
        snprintf(out, outSize, "(empty command)");
        return (int)strlen(out);
    }
    // 安全限制: 命令长度上限 4096
    if (strlen(cmdUtf8) > (size_t)4096) {
        snprintf(out, outSize, "ERROR: 命令过长");
        return (int)strlen(out);
    }

    // UTF-8 -> UTF-16
    int wlen = MultiByteToWideChar(CP_UTF8, 0, cmdUtf8, -1, NULL, 0);
    if (wlen <= 0) { snprintf(out, outSize, "ERROR: UTF-8 decode"); return -1; }
    wchar_t* wcmd = (wchar_t*)malloc(wlen * sizeof(wchar_t));
    if (!wcmd) return -1;
    MultiByteToWideChar(CP_UTF8, 0, cmdUtf8, -1, wcmd, wlen);

    // 构造命令行: cmd /c <用户命令>
    wchar_t fullCmd[4608];
    swprintf_s(fullCmd, 4608, L"cmd.exe /c %s", wcmd);
    free(wcmd);

    // 创建匿名管道捕获输出
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        snprintf(out, outSize, "ERROR: CreatePipe failed");
        return -1;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = hWrite;
    si.hStdError  = hWrite;
    si.wShowWindow = SW_HIDE;   // 静默无窗口
    PROCESS_INFORMATION pi = {};

    BOOL ok = CreateProcessW(NULL, fullCmd, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(hWrite);  // 父进程关闭写端, 否则读不到 EOF

    if (!ok) {
        CloseHandle(hRead);
        snprintf(out, outSize, "ERROR: CreateProcess failed (%lu)", GetLastError());
        return (int)strlen(out);
    }

    // 读输出到本地缓冲区(子进程输出是控制台OEM码页, 中文Windows通常为936/GBK)
    char raw[16384];
    int rawLen = 0;
    char buf[4096];
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD n = 0;
    while (rawLen < (int)sizeof(raw) - 1) {
        BOOL r = ReadFile(hRead, buf, sizeof(buf), &n, NULL);
        if (!r || n == 0) break;
        int copy = (n < (DWORD)(sizeof(raw) - 1 - rawLen)) ? (int)n : (int)(sizeof(raw) - 1 - rawLen);
        memcpy(raw + rawLen, buf, copy);
        rawLen += copy;
        if (copy < (int)n) break;
    }
    raw[rawLen] = 0;

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(hRead);

    // 空输出
    if (rawLen == 0) {
        const char* done = u8"(命令已执行, 无输出)";
        strncpy_s(out, outSize, done, _TRUNCATE);
        return (int)strlen(out);
    }

    // 控制台码页(OEM) -> UTF-16 -> UTF-8
    UINT cp = GetConsoleOutputCP();   // 中文Windows=936
    int outWlen = MultiByteToWideChar(cp, 0, raw, rawLen, NULL, 0);
    if (outWlen <= 0) {
        strncpy_s(out, outSize, raw, _TRUNCATE);
        return (int)strlen(out);
    }
    wchar_t* wout = (wchar_t*)malloc((outWlen + 1) * sizeof(wchar_t));
    if (!wout) { strncpy_s(out, outSize, raw, _TRUNCATE); return (int)strlen(out); }
    MultiByteToWideChar(cp, 0, raw, rawLen, wout, outWlen);
    wout[outWlen] = 0;
    int u8len = WideCharToMultiByte(CP_UTF8, 0, wout, outWlen, NULL, 0, NULL, NULL);
    if (u8len <= 0 || u8len >= outSize) {
        free(wout);
        strncpy_s(out, outSize, raw, _TRUNCATE);
        return (int)strlen(out);
    }
    WideCharToMultiByte(CP_UTF8, 0, wout, outWlen, out, outSize, NULL, NULL);
    free(wout);
    out[u8len] = 0;
    return u8len;
}
