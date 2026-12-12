// ============================================================================
// Baiqin06.cpp
// ----------------------------------------------------------------------------
// 局域网发现广播组件 DLL 实现
//   - 在固定 UDP 发现端口(7290)监听客户端探测包 BAIQIN_RC_PROBE;
//   - 收到探测后单播应答: BAIQIN_RC_REPLY|<主机名>|<主远控TCP端口>;
//   - 周期 Beacon 广播同报文, 供被动扫描的客户端发现;
//   - 不读写配置文件、不写日志, 不依赖任何绝对路径, 换电脑直接随 exe 目录部署。
//
// 编译口径: Release|x64 / MT / /utf-8, Windows 子系统
// ============================================================================
#ifndef BAIQIN06_BUILD_DLL
#define BAIQIN06_BUILD_DLL
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <string>
#include <atomic>
#include <mutex>
#include <thread>
#include <cstring>

#include "Baiqin06.h"

#pragma comment(lib, "ws2_32.lib")

#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

// ============================================================================
// 一、内部状态
// ============================================================================
static HMODULE              g_self = NULL;
static std::atomic<bool>    g_wsaReady(false);        // WSAStartup 已成功
static std::atomic<bool>    g_started(false);        // 应答/Beacon 线程已运行
static std::atomic<int>     g_tcpPort(0);           // 主远控 TCP 端口
static std::wstring         g_cfgDir;                // 配置基准目录(本组件不使用)
static std::string         g_hostUtf8;              // 本机主机名(UTF-8)

static HANDLE               g_stopEvent = NULL;     // 手动复位停止事件
static SOCKET               g_recvSocket = INVALID_SOCKET;
static SOCKET               g_bcSocket   = INVALID_SOCKET;
static std::thread          g_recvThread;
static std::thread          g_beaconThread;
static std::mutex          g_stateMtx;

// 探测与应答报文魔数 (与客户端 BaiqinLanRcWebSvc 保持一致)
static const char* kProbeMagic  = "BAIQIN_RC_PROBE";
static const char* kReplyMagic = "BAIQIN_RC_REPLY";
static const int   kBeaconMs    = 2000;             // Beacon 周期 2s

// ----------------------------------------------------------------------------
// 取本机主机名 (UTF-8), 失败回退为空串
// ----------------------------------------------------------------------------
static std::string ResolveHostUtf8(void) {
    wchar_t name[256] = { 0 };
    DWORD n = 256;
    if (!GetComputerNameW(name, &n)) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0, NULL, NULL);
    if (len <= 1) return std::string();
    std::string out;
    out.resize((size_t)len - 1);
    WideCharToMultiByte(CP_UTF8, 0, name, -1, &out[0], len, NULL, NULL);
    return out;
}

// ----------------------------------------------------------------------------
// 组装应答报文: BAIQIN_RC_REPLY|<主机名>|<端口>
// ----------------------------------------------------------------------------
static std::string BuildReplyPayload(void) {
    std::string payload = kReplyMagic;
    payload += "|";
    payload += g_hostUtf8;
    payload += "|";
    payload += std::to_string(g_tcpPort.load());
    return payload;
}

// ============================================================================
// 二、应答线程: 监听探测包, 收到后单播回复
// ============================================================================
static void RecvLoop(void) {
    while (!g_started.load()) { Sleep(1); }
    while (WaitForSingleObject(g_stopEvent, 0) != WAIT_OBJECT_0) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(g_recvSocket, &fds);
        timeval tv;
        tv.tv_sec  = 0;
        tv.tv_usec = 200000; // 200ms 轮询停止事件
        int r = select(0, &fds, NULL, NULL, &tv);
        if (r <= 0) continue;

        char buf[512] = { 0 };
        sockaddr_in from = { 0 };
        int fromLen = (int)sizeof(from);
        int got = recvfrom(g_recvSocket, buf, (int)sizeof(buf), 0,
                           (sockaddr*)&from, &fromLen);
        if (got <= 0) continue;

        // 仅响应携带探测魔数的报文
        if (got < (int)strlen(kProbeMagic) ||
            strncmp(buf, kProbeMagic, strlen(kProbeMagic)) != 0) continue;

        std::string payload = BuildReplyPayload();
        sendto(g_recvSocket, payload.c_str(), (int)payload.size(), 0,
               (sockaddr*)&from, fromLen);
    }
}

// ============================================================================
// 三、Beacon 线程: 周期广播同一应答报文, 供被动扫描
// ============================================================================
static void BeaconLoop(void) {
    while (!g_started.load()) { Sleep(1); }
    sockaddr_in bcAddr = { 0 };
    bcAddr.sin_family      = AF_INET;
    bcAddr.sin_port        = htons((u_short)BQ06_DISCOVERY_PORT);
    inet_pton(AF_INET, "255.255.255.255", &bcAddr.sin_addr);

    while (WaitForSingleObject(g_stopEvent, 0) != WAIT_OBJECT_0) {
        std::string payload = BuildReplyPayload();
        sendto(g_bcSocket, payload.c_str(), (int)payload.size(), 0,
               (sockaddr*)&bcAddr, (int)sizeof(bcAddr));
        // 分段等待, 便于及时响应停止事件
        for (int i = 0; i < kBeaconMs / 200; ++i) {
            if (WaitForSingleObject(g_stopEvent, 200) == WAIT_OBJECT_0) return;
        }
    }
}

// ============================================================================
// 四、导出接口实现
// ============================================================================
BQ06_API const char* WINAPI Baiqin06_GetVersion(void) {
    return "2.41.0.0";
}

// 返回值遵循宿主 BOOL 约定: 成功=TRUE(1), 失败=FALSE(0); 主程序以非零判定成功
BQ06_API BOOL WINAPI Baiqin06_Init(LPCWSTR cfgDir) {
    std::lock_guard<std::mutex> lk(g_stateMtx);
    if (g_wsaReady.load()) return TRUE;

    WSADATA wsa = { 0 };
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return FALSE;
    }
    g_wsaReady.store(true);
    g_cfgDir = (cfgDir != NULL) ? cfgDir : L"";
    g_hostUtf8 = ResolveHostUtf8();
    g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    return TRUE;
}

BQ06_API BOOL WINAPI Baiqin06_StartAnnounce(int tcpPort) {
    if (tcpPort < 1 || tcpPort > 65535) return FALSE;
    if (!g_wsaReady.load()) return FALSE;

    std::lock_guard<std::mutex> lk(g_stateMtx);
    if (g_started.load()) return TRUE;

    g_tcpPort.store(tcpPort);
    if (g_hostUtf8.empty()) g_hostUtf8 = ResolveHostUtf8();

    BOOL yes = TRUE;

    // 应答监听套接字: 绑定 0.0.0.0:7290
    g_recvSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_recvSocket == INVALID_SOCKET) return FALSE;
    setsockopt(g_recvSocket, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
    sockaddr_in bindAddr = { 0 };
    bindAddr.sin_family      = AF_INET;
    bindAddr.sin_port        = htons((u_short)BQ06_DISCOVERY_PORT);
    bindAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_recvSocket, (sockaddr*)&bindAddr, (int)sizeof(bindAddr)) == SOCKET_ERROR) {
        closesocket(g_recvSocket);
        g_recvSocket = INVALID_SOCKET;
        return FALSE;
    }

    // 广播套接字: 开启 SO_BROADCAST
    g_bcSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_bcSocket == INVALID_SOCKET) {
        closesocket(g_recvSocket);
        g_recvSocket = INVALID_SOCKET;
        return FALSE;
    }
    setsockopt(g_bcSocket, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof(yes));

    ResetEvent(g_stopEvent);
    g_started.store(true);
    g_recvThread   = std::thread(RecvLoop);
    g_beaconThread = std::thread(BeaconLoop);
    return TRUE;
}

BQ06_API void WINAPI Baiqin06_StopAnnounce(void) {
    std::lock_guard<std::mutex> lk(g_stateMtx);
    if (!g_started.load()) return;

    if (g_stopEvent != NULL) SetEvent(g_stopEvent);
    if (g_recvThread.joinable()) g_recvThread.join();
    if (g_beaconThread.joinable()) g_beaconThread.join();

    if (g_recvSocket != INVALID_SOCKET) { closesocket(g_recvSocket); g_recvSocket = INVALID_SOCKET; }
    if (g_bcSocket != INVALID_SOCKET)   { closesocket(g_bcSocket);   g_bcSocket = INVALID_SOCKET; }

    g_started.store(false);
    g_tcpPort.store(0);
}

BQ06_API void WINAPI Baiqin06_Release(void) {
    std::lock_guard<std::mutex> lk(g_stateMtx);
    if (g_started.load()) {
        if (g_stopEvent != NULL) SetEvent(g_stopEvent);
        if (g_recvThread.joinable()) g_recvThread.join();
        if (g_beaconThread.joinable()) g_beaconThread.join();
        if (g_recvSocket != INVALID_SOCKET) { closesocket(g_recvSocket); g_recvSocket = INVALID_SOCKET; }
        if (g_bcSocket != INVALID_SOCKET)   { closesocket(g_bcSocket);   g_bcSocket = INVALID_SOCKET; }
        g_started.store(false);
    }
    if (g_stopEvent != NULL) { CloseHandle(g_stopEvent); g_stopEvent = NULL; }
    if (g_wsaReady.load()) {
        WSACleanup();
        g_wsaReady.store(false);
    }
    g_hostUtf8.clear();
    g_cfgDir.clear();
}

// ============================================================================
// DllMain: 仅禁用线程附加通知, 不做耗时操作
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
    (void)lpReserved;
    if (dwReason == DLL_PROCESS_ATTACH) {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
