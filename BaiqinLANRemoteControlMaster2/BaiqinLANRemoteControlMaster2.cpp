// ============================================================================
// BaiqinLANRemoteControlMaster2.cpp  —  柏钦服务控制台(无窗口后台控制程序)
// ============================================================================
// 功能:
//   1) 纯后台运行: 无窗口、无图标、可独立运行, 不依赖宿主程序
//   2) 全局互斥体防重复启动: Global\BaiqinLANRemoteControlMaster2_Mutex_2024
//      (已有实例则 ExitProcess(0))
//   3) 读取 exe 同目录 baiqin_config.ini [Control] 配置:
//        Port=7299  /  Listen=0.0.0.0  /  WebServiceExe=LANRemoteControlWebService.exe
//      文件缺失时自动写默认值, 端口非法(非 1-65535)回退 7299
//   4) 内置 Winsock HTTP 服务(纯 C 实现, 不引第三方库), 多线程 accept,
//      单独启停同目录的 LANRemoteControlWebService.exe
//   5) 路由:
//        GET  /            -> 控制台 HTML(内嵌字符串, UTF-8)
//        GET  /api/status  -> {"running":true/false,"pid":1234}
//        POST /api/start   -> CreateProcessW 拉起 WebService.exe -> {"ok":true}
//        POST /api/stop    -> 设全局事件 Global\LANRemoteControlWebService_ExitEvent -> {"ok":true}
//        POST /api/restart -> 先 stop 再 start -> {"ok":true}
//   6) 状态检测: 互斥体 Global\LANRemoteControlWebService_baiqin_Mutex
//   7) 退出: 监听全局退出事件 Global\BaiqinLANRemoteControlMaster2_ExitEvent,
//      主控端"停止服务 -> 连带停止 Master2"时置位, 本程序收到后优雅退出(释放互斥体)
//      或进程快照(按进程名取 PID)双保险
// 编译: Visual Studio 2022 (x86/x64) 与 mingw-w64 g++ 双兼容
// 注意: 本程序不弹 MessageBox、不创建任何窗口
// 稳定性: 不写任何日志文件; 每连接 8 秒收发超时 + 并发上限 64,
//         设备断开后线程/套接字自动释放并计数回退, 长期运行不堆积
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <tlhelp32.h>

#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>

// VS2022: 无窗口 GUI 子系统 + wWinMain 入口(mingw g++ 忽略这两个 pragma)
#pragma comment(linker, "/subsystem:windows")
#pragma comment(linker, "/entry:wWinMainCRTStartup")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "kernel32.lib")
#pragma comment(lib, "user32.lib")
// 窄字符(中文)字面量统一按 UTF-8 输出, 与 WebService.cpp 一致, 消除中文乱码
#pragma execution_character_set("utf-8")

// ---------------------------------------------------------------- 常量
static const wchar_t* MASTER2_MUTEX_NAME = L"Global\\BaiqinLANRemoteControlMaster2_Mutex_2024";
static const wchar_t* WEBSVC_MUTEX_NAME  = L"Global\\LANRemoteControlWebService_baiqin_Mutex";
static const wchar_t* WEBSVC_EXIT_EVENT  = L"Global\\LANRemoteControlWebService_ExitEvent";
static const wchar_t* MASTER2_EXIT_EVENT_NAME = L"Global\\BaiqinLANRemoteControlMaster2_ExitEvent"; // 主控"停止服务-连带退出"时置位, 监听后优雅退出
static const wchar_t* WEBSVC_EXE_DEFAULT = L"LANRemoteControlWebService.exe";
static const wchar_t* CONFIG_FILE_NAME   = L"baiqin_config.ini";
static const int      DEFAULT_PORT       = 7299;
static const int      DEFAULT_MAIN_PORT  = 7281;  // 主控网站 [baiqin] Port 兜底值
static const int      MAX_CONN           = 64;    // 并发连接上限
static const int      RECV_BUF_SIZE      = 8192;
static const int       SOCK_TIMEOUT_MS    = 8000;             // socket 收发超时(ms): 防闲置连接长期占线程

// ---------------------------------------------------------------- 全局
static std::atomic<bool>  g_httpUp(false);
static volatile LONG      g_connCount = 0;
static SOCKET             g_listenSock = INVALID_SOCKET;

struct CtrlConfig {
    int          port     = DEFAULT_PORT;
    int          mainPort = DEFAULT_MAIN_PORT;   // 主控网站端口(跳转"返回主控"用)
    std::wstring listen   = L"0.0.0.0";
    std::wstring webExe   = WEBSVC_EXE_DEFAULT;  // 仅文件名, 实际路径固定为 exe 同目录
    std::wstring exeDir;                          // 本程序所在目录(带尾斜杠)
    std::wstring iniPath;                         // exeDir + baiqin_config.ini
};
static CtrlConfig g_cfg;

// ---------------------------------------------------------------- 目录/配置
static void GetExeDir() {
    WCHAR buf[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(NULL, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        WCHAR* p = wcsrchr(buf, L'\\');
        if (p) p[1] = L'\0';
        g_cfg.exeDir = buf;
    }
    if (g_cfg.exeDir.empty()) {
        WCHAR cwd[MAX_PATH] = {0};
        if (GetCurrentDirectoryW(MAX_PATH, cwd) > 0) g_cfg.exeDir = cwd;
    }
    if (!g_cfg.exeDir.empty() && g_cfg.exeDir[g_cfg.exeDir.size() - 1] != L'\\') {
        g_cfg.exeDir += L'\\';
    }
}

static void WriteDefaultConfig() {
    WritePrivateProfileStringW(L"Control", L"Port", L"7299", g_cfg.iniPath.c_str());
    WritePrivateProfileStringW(L"Control", L"Listen", L"0.0.0.0", g_cfg.iniPath.c_str());
    WritePrivateProfileStringW(L"Control", L"WebServiceExe", WEBSVC_EXE_DEFAULT, g_cfg.iniPath.c_str());
}

static void LoadConfig() {
    GetExeDir();
    g_cfg.iniPath = g_cfg.exeDir + CONFIG_FILE_NAME;

    // 端口: 非法(非 1-65535)回退 7299
    int port = (int)GetPrivateProfileIntW(L"Control", L"Port", DEFAULT_PORT, g_cfg.iniPath.c_str());
    if (port < 1 || port > 65535) port = DEFAULT_PORT;
    g_cfg.port = port;

    WCHAR buf[64] = {0};
    GetPrivateProfileStringW(L"Control", L"Listen", L"0.0.0.0", buf, 64, g_cfg.iniPath.c_str());
    g_cfg.listen = buf;
    if (g_cfg.listen.empty()) g_cfg.listen = L"0.0.0.0";

    // 路径安全: WebServiceExe 仅取文件名, 目录固定为 exe 同目录(禁止目录穿越)
    WCHAR exeBuf[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"Control", L"WebServiceExe", WEBSVC_EXE_DEFAULT, exeBuf, MAX_PATH, g_cfg.iniPath.c_str());
    WCHAR* bs = wcsrchr(exeBuf, L'\\');
    WCHAR* fs = wcsrchr(exeBuf, L'/');
    WCHAR* last = (bs && (!fs || bs > fs)) ? bs : fs;
    if (last) g_cfg.webExe = last + 1;
    else      g_cfg.webExe = exeBuf;
    if (g_cfg.webExe.empty()) g_cfg.webExe = WEBSVC_EXE_DEFAULT;

    // 主控网站端口(供控制台页"返回主控"跳转), 缺省 7281
    g_cfg.mainPort = (int)GetPrivateProfileIntW(L"baiqin", L"Port", DEFAULT_MAIN_PORT, g_cfg.iniPath.c_str());
    if (g_cfg.mainPort < 1 || g_cfg.mainPort > 65535) g_cfg.mainPort = DEFAULT_MAIN_PORT;

    // 配置文件缺失 或 [Control] 键缺失 -> 自动写默认值(幂等, 不覆盖用户已有值)
    bool needWrite = (GetFileAttributesW(g_cfg.iniPath.c_str()) == INVALID_FILE_ATTRIBUTES);
    if (!needWrite) {
        WCHAR probe[16] = {0};
        GetPrivateProfileStringW(L"Control", L"Port", L"", probe, 16, g_cfg.iniPath.c_str());
        if (probe[0] == L'\0') needWrite = true;
        else {
            probe[0] = L'\0';
            GetPrivateProfileStringW(L"Control", L"Listen", L"", probe, 16, g_cfg.iniPath.c_str());
            if (probe[0] == L'\0') needWrite = true;
            else {
                probe[0] = L'\0';
                GetPrivateProfileStringW(L"Control", L"WebServiceExe", L"", probe, 16, g_cfg.iniPath.c_str());
                if (probe[0] == L'\0') needWrite = true;
            }
        }
    }
    if (needWrite) WriteDefaultConfig();
}

// ---------------------------------------------------------------- WebService 状态/启停
// 互斥体存在 或 进程快照能按名找到进程 => 视为运行中; 顺带取 PID
static bool WebSvcRunning(DWORD* outPid) {
    DWORD pid = 0;
    bool run = false;
    HANDLE hMtx = OpenMutexW(SYNCHRONIZE, FALSE, WEBSVC_MUTEX_NAME);
    if (hMtx) {
        run = true;
        CloseHandle(hMtx);
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        ZeroMemory(&pe, sizeof(pe));   // 显式清零, 消除 IntelliSense"未初始化局部变量"提示
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (lstrcmpiW(pe.szExeFile, g_cfg.webExe.c_str()) == 0) {
                    pid = pe.th32ProcessID;
                    run = true;
                    break;
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    if (outPid) *outPid = pid;
    return run;
}

// 最多等待 maxWaitMs 毫秒直到服务进入运行态
static bool WebSvcWaitRunning(int maxWaitMs) {
    for (int waited = 0; waited < maxWaitMs; waited += 100) {
        if (WebSvcRunning(NULL)) return true;
        Sleep(100);
    }
    return WebSvcRunning(NULL);
}

// 启动: CreateProcessW + CREATE_NO_WINDOW, 工作目录为 exe 同目录(已在运行则幂等)
static bool WebSvcStart() {
    if (WebSvcRunning(NULL)) return true;
    std::wstring full = g_cfg.exeDir + g_cfg.webExe;
    if (GetFileAttributesW(full.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(full.c_str(), NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, g_cfg.exeDir.c_str(), &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// 停止: 设置全局退出事件 Global\LANRemoteControlWebService_ExitEvent(未运行则幂等)
static bool WebSvcStop() {
    if (!WebSvcRunning(NULL)) return true;
    HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, WEBSVC_EXIT_EVENT);
    if (!hEvt) {
        return false;
    }
    BOOL ok = SetEvent(hEvt);
    CloseHandle(hEvt);
    return ok != FALSE;
}

// 重启: 先 stop, 最多等 5 秒进程退出, 再 start
static bool WebSvcRestart() {
    WebSvcStop();
    for (int i = 0; i < 50; i++) {
        if (!WebSvcRunning(NULL)) break;
        Sleep(100);
    }
    return WebSvcStart();
}

// ---------------------------------------------------------------- JSON
static std::string JsonStatus() {
    DWORD pid = 0;
    bool run = WebSvcRunning(&pid);
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"running\":%s,\"pid\":%lu}",
             run ? "true" : "false", (unsigned long)pid);
    return std::string(buf);
}

// ---------------------------------------------------------------- HTTP
static bool SendAll(SOCKET s, const char* data, int len) {
    int sent = 0;
    while (sent < len) {
        int n = send(s, data + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

static void SendResponse(SOCKET s, int code, const char* contentType, const std::string& body) {
    char head[512];
    int hlen = snprintf(head, sizeof(head),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n"
        "\r\n",
        code, (code == 200 ? "OK" : "Not Found"), contentType, body.size());
    SendAll(s, head, hlen);
    SendAll(s, body.data(), (int)body.size());
}

// 收发超时(Windows Winsock: SO_RCVTIMEO/SO_SNDTIMEO 参数为 DWORD 毫秒, 非 POSIX timeval)
// 设备断开后 recv/send 最多阻塞 8 秒即返回错误, 线程与套接字随即释放, 防止连接堆积
static void SetSocketTimeouts(SOCKET s) {
    DWORD ms = (DWORD)SOCK_TIMEOUT_MS;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, sizeof(ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&ms, sizeof(ms));
}

// 全量替换子串(模板占位符注入, 避免固定缓冲截断损坏 UTF-8 中文)
static void StrReplaceAll(std::string& s, const char* from, const std::string& to) {
    size_t p = 0;
    size_t flen = strlen(from);
    while ((p = s.find(from, p)) != std::string::npos) {
        s.replace(p, flen, to);
        p += to.size();
    }
}

// 控制台页面(内嵌, 浅色美化, 移动端适配) —— 用 @PORT@/@LISTEN@/@MAINPORT@ 占位注入运行时值
static std::string BuildConsolePage() {
    // 监听地址转 UTF-8 用于页面展示
    std::string listenUtf8;
    int len = WideCharToMultiByte(CP_UTF8, 0, g_cfg.listen.c_str(), -1, NULL, 0, NULL, NULL);
    if (len > 1) {
        listenUtf8.resize((size_t)len - 1);
        WideCharToMultiByte(CP_UTF8, 0, g_cfg.listen.c_str(), -1, &listenUtf8[0], len, NULL, NULL);
    }
    static const char* TPL =
        "<!DOCTYPE html>\r\n"
        "<html lang=\"zh-CN\">\r\n"
        "<head>\r\n"
        "<meta charset=\"UTF-8\">\r\n"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1.0,maximum-scale=1.0,user-scalable=no\">\r\n"
        "<title>柏钦服务控制台</title>\r\n"
        "<style>\r\n"
        "*{margin:0;padding:0;box-sizing:border-box;font-family:\"Microsoft YaHei\",system-ui,sans-serif;}\r\n"
        "body{background:linear-gradient(135deg,#eef1f8,#f7f8fc);min-height:100vh;display:flex;align-items:center;justify-content:center;padding:24px;}\r\n"
        ".card{width:100%;max-width:420px;background:#fff;border-radius:24px;box-shadow:0 12px 40px rgba(30,40,90,.16);border:1px solid #e2e6f0;overflow:hidden;}\r\n"
        ".appbar{display:flex;align-items:center;gap:10px;padding:18px 20px 12px;}\r\n"
        ".back{width:36px;height:36px;border-radius:50%;background:#f0f2f8;display:flex;align-items:center;justify-content:center;text-decoration:none;font-size:18px;color:#3f51b5;}\r\n"
        "h1{font-size:17px;color:#1a2340;font-weight:600;flex:1;}\r\n"
        ".menu{font-size:20px;color:#3f51b5;}\r\n"
        ".body{padding:4px 16px 24px;}\r\n"
        ".status-card{background:linear-gradient(135deg,#eef7ff,#f5faff);border:1px solid #cfe6ff;border-radius:16px;padding:22px;text-align:center;margin-bottom:16px;}\r\n"
        ".dot{width:14px;height:14px;border-radius:50%;background:#9e9e9e;display:inline-block;margin-right:6px;vertical-align:middle;}\r\n"
        ".dot.run{background:#27ae60;box-shadow:0 0 0 5px rgba(39,174,96,.15);}\r\n"
        ".dot.stop{background:#e53935;box-shadow:0 0 0 5px rgba(229,57,53,.12);}\r\n"
        ".status-title{font-size:15px;color:#333;margin-bottom:6px;}\r\n"
        ".status-sub{font-size:12px;color:#888;}\r\n"
        ".port-row{background:#fafbfe;border:1px solid #e8ebf3;border-radius:12px;padding:12px 16px;display:flex;align-items:center;gap:10px;margin-bottom:18px;}\r\n"
        ".port-row label{font-size:12px;color:#888;width:56px;flex:0 0 auto;}\r\n"
        ".port-row input{flex:1;border:1px solid #d5dae6;border-radius:8px;padding:8px 10px;font-size:13px;outline:none;background:#fff;text-align:center;color:#333;}\r\n"
        ".port-row .hint{font-size:11px;color:#bbb;flex:0 0 auto;}\r\n"
        ".btns{display:flex;gap:12px;}\r\n"
        ".btn{flex:1;height:52px;border-radius:14px;border:none;font-size:16px;font-weight:600;cursor:pointer;transition:transform .12s;display:flex;align-items:center;justify-content:center;gap:6px;}\r\n"
        ".btn:active{transform:scale(.96);}\r\n"
        ".btn.start{background:linear-gradient(135deg,#27ae60,#2ecc71);color:#fff;box-shadow:0 4px 14px rgba(46,204,113,.3);}\r\n"
        ".btn.stop{background:linear-gradient(135deg,#e53935,#ef5350);color:#fff;box-shadow:0 4px 14px rgba(229,57,53,.25);}\r\n"
        ".btn.restart{background:#f0f2f8;color:#3f51b5;}\r\n"
        ".link-main{display:inline-block;margin-top:14px;font-size:12px;color:#3f51b5;text-decoration:none;}\r\n"
        ".footer{padding:12px 16px 20px;font-size:11px;color:#bbb;text-align:center;}\r\n"
        "</style>\r\n"
        "</head>\r\n"
        "<body>\r\n"
        "<div class=\"card\">\r\n"
        "  <div class=\"appbar\">\r\n"
        "    <a class=\"back\" href=\"javascript:history.back();\">&#8592;</a>\r\n"
        "    <h1>柏钦服务控制台</h1>\r\n"
        "    <div class=\"menu\">&#8943;</div>\r\n"
        "  </div>\r\n"
        "  <div class=\"body\">\r\n"
        "    <div class=\"status-card\">\r\n"
        "      <div><span class=\"dot\" id=\"dot\"></span></div>\r\n"
        "      <div class=\"status-title\" id=\"stTitle\">检测中...</div>\r\n"
        "      <div class=\"status-sub\" id=\"stSub\"></div>\r\n"
        "    </div>\r\n"
        "    <div class=\"port-row\">\r\n"
        "      <label>监听端口</label>\r\n"
        "      <input value=\"@PORT@\" readonly>\r\n"
        "      <span class=\"hint\">@LISTEN@</span>\r\n"
        "    </div>\r\n"
        "    <div class=\"btns\">\r\n"
        "      <button class=\"btn start\" id=\"btnStart\">&#9654; 启动</button>\r\n"
        "      <button class=\"btn stop\" id=\"btnStop\">&#9209; 停止</button>\r\n"
        "    </div>\r\n"
        "    <div style=\"margin-top:10px;\"><button class=\"btn restart\" id=\"btnRestart\">&#8635; 重启服务</button></div>\r\n"
        "    <a class=\"link-main\" href=\"#\" onclick=\"goMain();return false;\">&#8592; 返回主控网站</a>\r\n"
        "  </div>\r\n"
        "  <div class=\"footer\">BaiqinLANRemoteControlMaster2 &#183; 无窗口后台 &#183; 独立运行 &#183; 配置 baiqin_config.ini</div>\r\n"
        "</div>\r\n"
        "<script>\r\n"
        "var MAIN_PORT=@MAINPORT@;\r\n"
        "var dot=document.getElementById('dot'),stTitle=document.getElementById('stTitle'),stSub=document.getElementById('stSub');\r\n"
        "function post(p){return fetch(p,{method:'POST',cache:'no-store'});}\r\n"
        "function goMain(){window.location.href='http://'+location.hostname+':'+MAIN_PORT+'/';}\r\n"
        "function refresh(){\r\n"
        "  fetch('/api/status',{cache:'no-store'}).then(function(r){return r.json();}).then(function(d){\r\n"
        "    if(d.running){\r\n"
        "      dot.className='dot run';\r\n"
        "      stTitle.textContent='LANRemoteControlWebService.exe 运行中';\r\n"
        "      stSub.textContent='PID '+(d.pid||'?');\r\n"
        "    }else{\r\n"
        "      dot.className='dot stop';\r\n"
        "      stTitle.textContent='LANRemoteControlWebService.exe 已停止';\r\n"
        "      stSub.textContent='PID -';\r\n"
        "    }\r\n"
        "  }).catch(function(){\r\n"
        "    dot.className='dot stop';\r\n"
        "    stTitle.textContent='控制台连接异常';\r\n"
        "    stSub.textContent='请确认 Master2 已运行';\r\n"
        "  });\r\n"
        "}\r\n"
        "function act(u){\r\n"
        "  post(u).then(function(r){return r.json();}).then(function(d){\r\n"
        "    if(!d.ok){stSub.textContent='操作失败';}\r\n"
        "    setTimeout(refresh,600);\r\n"
        "  }).catch(function(){stSub.textContent='请求失败';});\r\n"
        "}\r\n"
        "document.getElementById('btnStart').onclick=function(){stSub.textContent='启动中...';act('/api/start');};\r\n"
        "document.getElementById('btnStop').onclick=function(){stSub.textContent='停止中...';act('/api/stop');};\r\n"
        "document.getElementById('btnRestart').onclick=function(){stSub.textContent='重启中...';act('/api/restart');};\r\n"
        "refresh();\r\n"
        "setInterval(refresh,3000);\r\n"
        "</script>\r\n"
        "</body>\r\n"
        "</html>\r\n";
    // std::string 拼接, 无固定缓冲截断风险(UTF-8 中文多字节字符不会被拦腰截断)
    std::string page(TPL);
    StrReplaceAll(page, "@PORT@",     std::to_string(g_cfg.port));
    StrReplaceAll(page, "@LISTEN@",   listenUtf8);
    StrReplaceAll(page, "@MAINPORT@", std::to_string(g_cfg.mainPort));
    return page;
}

static DWORD WINAPI ClientThread(LPVOID param) {
    SOCKET s = (SOCKET)(UINT_PTR)param;
    char req[RECV_BUF_SIZE + 1] = {0};
    int total = 0;
    while (total < RECV_BUF_SIZE) {
        int n = recv(s, req + total, RECV_BUF_SIZE - total, 0);
        if (n <= 0) break;
        total += n;
        if (strstr(req, "\r\n\r\n")) break;   // 请求头已收完
    }
    req[total] = '\0';

    char method[16] = {0};
    char path[256]  = {0};
#ifdef _MSC_VER
    if (sscanf_s(req, "%15s %255s", method, (unsigned)sizeof(method), path, (unsigned)sizeof(path)) == 2) {  // 消除 C4996
#else
    if (sscanf(req, "%15s %255s", method, path) == 2) {   // GCC: 无 _s 系列
#endif
        if (strcmp(method, "GET") == 0 && strcmp(path, "/") == 0) {
            SendResponse(s, 200, "text/html; charset=utf-8", BuildConsolePage());
        }
        else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
            SendResponse(s, 200, "application/json; charset=utf-8", JsonStatus());
        }
        else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/start") == 0) {
            bool ok = WebSvcStart();
            if (ok) {
                WebSvcWaitRunning(2000);
                ok = WebSvcRunning(NULL);
            }
            SendResponse(s, 200, "application/json; charset=utf-8",
                         ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"start failed\"}");
        }
        else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/stop") == 0) {
            bool ok = WebSvcStop();
            SendResponse(s, 200, "application/json; charset=utf-8",
                         ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"stop failed\"}");
        }
        else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/restart") == 0) {
            bool ok = WebSvcRestart();
            if (ok) {
                WebSvcWaitRunning(2000);
                ok = WebSvcRunning(NULL);
            }
            SendResponse(s, 200, "application/json; charset=utf-8",
                         ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"restart failed\"}");
        }
        else {
            SendResponse(s, 404, "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"not found\"}");
        }
    } else {
        SendResponse(s, 400, "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"bad request\"}");
    }

    shutdown(s, SD_BOTH);   // 主动半关闭, 半开/僵尸连接资源立即释放
    closesocket(s);
    InterlockedDecrement(&g_connCount);   // 计数回退, 并发槽位释放
    return 0;
}

// ---------------------------------------------------------------- 接受循环
static DWORD WINAPI AcceptLoop(LPVOID param) {
    (void)param;
    while (g_httpUp.load()) {
        SOCKET c = accept(g_listenSock, NULL, NULL);
        if (c == INVALID_SOCKET) {
            int err = WSAGetLastError();
            if (err == WSAEINTR) continue;
            Sleep(200);
            continue;
        }
        SetSocketTimeouts(c);   // 先设收发超时, 防闲置连接长期占用线程
        if (InterlockedIncrement(&g_connCount) > MAX_CONN) {
            InterlockedDecrement(&g_connCount);
            closesocket(c);
            continue;
        }
        HANDLE hThr = CreateThread(NULL, 0, ClientThread, (LPVOID)(UINT_PTR)c, 0, NULL);
        if (!hThr) {
            InterlockedDecrement(&g_connCount);
            closesocket(c);
        } else {
            CloseHandle(hThr);
        }
    }
    return 0;
}

// ---------------------------------------------------------------- HTTP 服务启动
static int StartHttpServer() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;

    struct addrinfo hints;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags    = AI_PASSIVE;

    std::string portStr = std::to_string(g_cfg.port);
    const char* host = NULL;
    std::string hostUtf8;
    if (g_cfg.listen != L"0.0.0.0" && g_cfg.listen != L"::") {
        int len = WideCharToMultiByte(CP_UTF8, 0, g_cfg.listen.c_str(), -1, NULL, 0, NULL, NULL);
        if (len > 1) {
            hostUtf8.resize((size_t)len - 1);
            WideCharToMultiByte(CP_UTF8, 0, g_cfg.listen.c_str(), -1, &hostUtf8[0], len, NULL, NULL);
        }
        host = hostUtf8.c_str();
    }

    struct addrinfo* result = NULL;
    int rc = getaddrinfo(host, portStr.c_str(), &hints, &result);
    if (rc != 0) {
        WSACleanup();
        return 2;
    }

    SOCKET s = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(result);
        WSACleanup();
        return 3;
    }
    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));

    if (bind(s, result->ai_addr, (int)result->ai_addrlen) == SOCKET_ERROR) {
        closesocket(s);
        freeaddrinfo(result);
        WSACleanup();
        return 4;
    }
    if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(s);
        freeaddrinfo(result);
        WSACleanup();
        return 5;
    }
    freeaddrinfo(result);
    g_listenSock = s;
    g_httpUp.store(true);

    HANDLE hThr = CreateThread(NULL, 0, AcceptLoop, NULL, 0, NULL);
    if (hThr) CloseHandle(hThr);
    return 0;
}

// ---------------------------------------------------------------- 入口
// SAL 批注与 winbase.h 的 wWinMain 声明一致, 消除 VS2022 C28251 警告
int WINAPI wWinMain(_In_ HINSTANCE hInst, _In_opt_ HINSTANCE hPrev, _In_ LPWSTR lpCmdLine, _In_ int nCmdShow) {
    (void)hInst; (void)hPrev; (void)lpCmdLine; (void)nCmdShow;

    // 1) 全局互斥体防重复启动
    HANDLE hMutex = CreateMutexW(NULL, TRUE, MASTER2_MUTEX_NAME);
    if (!hMutex) return 2;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        return 0;   // 已有实例, 静默退出
    }

    // 2) 加载配置
    LoadConfig();

    // 3) 启动内置 HTTP 控制台
    int rc = StartHttpServer();
    if (rc != 0) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
        return rc;
    }

    // 4) 常驻: 无窗口后台循环; 监听退出事件(主控"停止服务-连带退出"时置位)
    HANDLE hExitEvt = OpenEventW(SYNCHRONIZE, FALSE, MASTER2_EXIT_EVENT_NAME);
    if (!hExitEvt) hExitEvt = CreateEventW(NULL, FALSE, FALSE, MASTER2_EXIT_EVENT_NAME);
    while (g_httpUp.load()) {
        if (hExitEvt) {
            if (WaitForSingleObject(hExitEvt, 1000) == WAIT_OBJECT_0) break;   // 收到退出事件 -> 优雅退出
        } else {
            Sleep(1000);
        }
    }
    if (hExitEvt) CloseHandle(hExitEvt);

    ReleaseMutex(hMutex);
    CloseHandle(hMutex);
    return 0;
}