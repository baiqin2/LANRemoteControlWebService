// ============================================================================
// BaiqinStreamGuard.cpp
// 强制窄字符串字面量以 UTF-8 编码输出 (MSVC 专用; MinGW 下自动跳过,
// 避免未知 pragma 警告)
#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif
// ----------------------------------------------------------------------------
// Baiqin 投屏+音频流 动态链接库 (DLL) —— 供其他 exe / DLL 程序加载调用
// (由原独立后台 exe 版本改造: 已移除全部端口监听 / HTTP / Web 服务功能)
//
// ★ 文件归属:
//   - 本文件只导入到 "BaiqinStreamGuard" DLL 项目
//     (与 BaiqinStreamGuardApi.h / BaiqinStreamGuardConfig.h 一起编译 DLL);
//   - 宿主 exe / 宿主 DLL 项目不要包含本文件,
//     宿主侧只需 BaiqinStreamGuardApi.h 获取接口声明。
//
// 功能定位:
//   1) 本 DLL 不监听任何端口、不提供任何网络服务, 纯后台无窗口、无弹窗;
//   2) 通过 BaiqinStreamGuardApi.h 声明的导出接口被宿主调用;
//   3) 基础接口(版本查询/宿主进程检测/运行日志)已实现;
//   4) ★ 本版本起通用业务接口已全部实现 (供 BaiqinMacroRecord 子站
//      网站的屏幕渲染与音频传输调用):
//        - BqsgStartScreenStream  : GDI BitBlt 全屏采集 + GDI+ JPEG 编码,
//                                   独立采集线程按配置间隔持续刷新最新帧;
//        - BqsgGetScreenJpegFrame : 取最近一帧 JPEG (buf=NULL 探测大小);
//        - BqsgStartAudioCapture  : WASAPI Loopback 采集系统回放音频,
//                                   重采样为 16bit 单声道写入环形缓冲;
//        - BqsgReadAudioPcm       : 读取一段已采集 PCM (MinSend/ForceFlush
//                                   攒包策略, buf=NULL 探测可读数据量);
//        - BqsgGetAudioFormat     : 查询音频采样率/声道/位深 (新增导出@13);
//        - BqsgStart / BqsgStop / BqsgIsRunning : 组合控制(投屏+音频)。
//   5) 宿主进程检测能力保留: 宿主 exe 可调用 BqsgIsHostProcessRunning()
//      按需完成监护逻辑 (轮询间隔等参数见 BaiqinStreamGuardConfig.h)。
//
// 编译方式 (双兼容, 导出函数公开可查):
//   - Visual Studio 2022 社区版:
//       新建"动态链接库(DLL)"项目(或空项目+配置类型改为 DLL),
//       加入 BaiqinStreamGuard.cpp / BaiqinStreamGuardConfig.h /
//       BaiqinStreamGuardApi.h / BaiqinStreamGuard.def 四个文件,
//       直接编译 (.def 由链接器自动识别为模块定义文件);
//       MSVC 下由 #pragma comment(lib) 自动挂接 gdiplus/ole32 等依赖。
//   - MinGW-w64 (g++):
//       g++ -shared -std=c++17 -O2 -Wall -Wextra
//           BaiqinStreamGuard.cpp BaiqinStreamGuard.def
//           -o BaiqinStreamGuard.dll -lgdiplus -lole32 -luuid
//   编译成品后可用 dumpbin /exports、objdump -p、Dependency Walker
//   等工具直接查看全部公开导出接口 (含固定序号)。
//
// 入口说明:
//   - DllMain 为 DLL 标准入口, 仅禁用线程附加通知并记录自身模块句柄,
//     不做任何耗时操作 (遵循加载器锁最佳实践);
// ============================================================================

// 在 DLL 编译单元内启用导出 (宿主 exe 包含 Api.h 时自动变为 dllimport)
#define BAIQIN_STREAM_GUARD_BUILD_DLL

#include <windows.h>
#include <tlhelp32.h>       // CreateToolhelp32Snapshot (宿主进程检测)
#include <objidl.h>         // IStream / CreateStreamOnHGlobal (JPEG编码输出)
#include <gdiplus.h>        // GDI+ Bitmap::Save (JPEG 编码)
#include <mmdeviceapi.h>    // WASAPI: IMMDeviceEnumerator
#include <audioclient.h>    // WASAPI: IAudioClient / IAudioCaptureClient
#include <functiondiscoverykeys_devpkey.h> // 设备枚举常量(兼容部分SDK)
#if defined(_MSC_VER)
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "ole32.lib")
#endif

#include <cstdio>           // snprintf
#include <cstring>
#include <cwchar>           // _wcsicmp / wcslen
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#include <chrono>

#include "BaiqinStreamGuardApi.h"
#include "BaiqinStreamGuardConfig.h"

// ============================================================================
// 一、DLL 自身模块句柄 (运行日志定位到 DLL 所在目录, 而非宿主 exe 目录)
// ============================================================================
static HMODULE g_bqsg_SelfModule = NULL;

// ============================================================================
// 二、运行日志 (线程安全, 共用宿主 LANRemoteexecution.log, 超过 100 行截尾)
//  v2.2 调整: 不再单独写 BaiqinStreamGuard.log;
//  - 日志文件 = 宿主 exe 目录的 LANRemoteexecution.log (与主程序共用一份);
//  - 跨进程命名 Mutex "BaiqinLanLogMutex" 与主程序 BqLog_Write 串行化,
//    双方均基于"当前完整文件"追加+截断+原子替换, 不会互相覆盖丢行;
//  - 保留 100 行截断 (共用文件也不无限增长) 与 .tmp+MoveFileEx 原子替换。
// ============================================================================
static void bqsg_Log_Write(const char* utf8Line) {
    static CRITICAL_SECTION s_cs;
    static bool s_init = false;
    if (!s_init) { InitializeCriticalSection(&s_cs); s_init = true; }
    EnterCriticalSection(&s_cs);

    // 日志路径: 宿主 exe 所在目录 + LANRemoteexecution.log
    wchar_t exePath[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    std::wstring dir(exePath);
    size_t slash = dir.find_last_of(L"\\/");
    std::wstring logPath = (slash != std::wstring::npos ? dir.substr(0, slash + 1) : L"")
                         + L"LANRemoteexecution.log";

    // 跨进程互斥: 与主程序 BqLog_Write 共用同一日志文件的串行化锁
    HANDLE hMutex = CreateMutexW(NULL, FALSE, L"BaiqinLanLogMutex");
    if (hMutex) {
        DWORD wm = WaitForSingleObject(hMutex, 5000);   // 5s 超时防死锁
        if (wm != WAIT_OBJECT_0) {                      // 拿不到锁则放弃本次写入
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);
            LeaveCriticalSection(&s_cs);
            return;
        }
    }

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
        if (sz > 0 && sz < (DWORD)(1 << 20)) {           // 上限 1MB, 防异常膨胀
            old.resize(sz);
            DWORD rd = 0;
            if (!ReadFile(hRd, &old[0], sz, &rd, NULL)) rd = 0;   // C6031: 检查返回值
            old.resize(rd);
        }
        CloseHandle(hRd);
    }
    if (old.size() >= 3 && (unsigned char)old[0] == 0xEF &&
        (unsigned char)old[1] == 0xBB && (unsigned char)old[2] == 0xBF)
        old.erase(0, 3);                                  // 去掉 UTF-8 BOM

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

    const size_t BQSG_LOG_MAX = 100;
    if (lines.size() > BQSG_LOG_MAX)
        lines.erase(lines.begin(), lines.begin() + (lines.size() - BQSG_LOG_MAX));

    std::wstring tmpPath = logPath + L".tmp";
    HANDLE hWr = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, NULL,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hWr != INVALID_HANDLE_VALUE) {
        unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD wr = 0;
        (void)WriteFile(hWr, bom, 3, &wr, NULL);          // C6031: 显式有意忽略
        for (size_t i = 0; i < lines.size(); ++i) {
            (void)WriteFile(hWr, lines[i].data(), (DWORD)lines[i].size(), &wr, NULL);
            (void)WriteFile(hWr, "\r\n", 2, &wr, NULL);
        }
        CloseHandle(hWr);
        MoveFileExW(tmpPath.c_str(), logPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    if (hMutex) { ReleaseMutex(hMutex); CloseHandle(hMutex); }
    LeaveCriticalSection(&s_cs);
}

// ============================================================================
// 三、宿主进程检测 (硬编码配置见 BaiqinStreamGuardConfig.h)
// ============================================================================
// 按"完整 exe 文件名、大小写不敏感"匹配宿主进程是否存在
static bool bqsg_HostProcessRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = {};            // 零初始化, 消除分析器"未初始化"提示
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, BaiqinStreamGuardConfig::HostProcessExeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// ============================================================================
// 四、导出接口实现 —— 基础接口 (已实现)
// ============================================================================
BQSG_API const char* BQSG_CALL BqsgGetVersion(void) {
    return "BaiqinStreamGuard DLL 2.2 (no-listen, screen+audio, shared log)";
}

BQSG_API int BQSG_CALL BqsgIsHostProcessRunning(void) {
    return bqsg_HostProcessRunning() ? 1 : 0;
}

BQSG_API int BQSG_CALL BqsgWriteLog(const char* utf8Line) {
    if (utf8Line == NULL || utf8Line[0] == '\0') return 0;
    bqsg_Log_Write(utf8Line);
    return 1;
}

// ============================================================================
// 五、屏幕 MJPEG 采集 (GDI BitBlt + GDI+ JPEG 编码)
// ============================================================================
namespace bqsg_screen {

static std::atomic<bool>  s_Run(false);          // 采集线程运行标志
static std::thread        s_Thread;              // 采集线程
static std::mutex         s_FrameMtx;            // 最新帧互斥锁
static std::vector<unsigned char> s_Frame;       // 最近一帧 JPEG
static unsigned long long s_Seq = 0;             // 帧序号(单调递增)
static std::atomic<bool>  s_GdiReady(false);     // GDI+ 初始化完成
static ULONG_PTR          s_GdiToken = 0;
static CLSID              s_JpgClsid = {};       // JPEG 编码器 CLSID

// GDI+ 启动 + JPEG 编码器 CLSID 查找 (仅执行一次, 采集线程内调用)
static void InitGdiPlus() {
    if (s_GdiReady.load()) return;
    Gdiplus::GdiplusStartupInput si;
    if (Gdiplus::GdiplusStartup(&s_GdiToken, &si, NULL) != Gdiplus::Ok) return;
    UINT num = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) return;
    Gdiplus::ImageCodecInfo* p = (Gdiplus::ImageCodecInfo*)malloc(size);
    if (!p) return;
    bool found = false;
    if (Gdiplus::GetImageEncoders(num, size, p) == Gdiplus::Ok) {
        for (UINT i = 0; i < num; ++i) {
            if (wcscmp(p[i].MimeType, L"image/jpeg") == 0) {
                s_JpgClsid = p[i].Clsid;
                found = true;
                break;
            }
        }
    }
    free(p);
    s_GdiReady.store(found);
    if (!found) bqsg_Log_Write("Screen: JPEG encoder not found");
}

// 抓取一帧屏幕并编码为 JPEG
static bool CaptureJpeg(std::vector<unsigned char>& out) {
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return false;
    HDC hScreen = GetDC(NULL);
    if (!hScreen) return false;
    HDC hMem = CreateCompatibleDC(hScreen);
    HBITMAP hBmp = CreateCompatibleBitmap(hScreen, w, h);
    bool ok = false;
    if (hMem && hBmp) {
        HGDIOBJ old = SelectObject(hMem, hBmp);
        BitBlt(hMem, 0, 0, w, h, hScreen, 0, 0, SRCCOPY);
        SelectObject(hMem, old);
        if (s_GdiReady.load()) {
            Gdiplus::Bitmap bmp(hBmp, (HPALETTE)NULL);
            IStream* stm = NULL;
            if (CreateStreamOnHGlobal(NULL, TRUE, &stm) == S_OK) {
                // JPEG 质量(1-100, 来自 BaiqinStreamGuardConfig.h)
                Gdiplus::EncoderParameters ep;
                memset(&ep, 0, sizeof(ep));
                ep.Count = 1;
                ep.Parameter[0].Guid = Gdiplus::EncoderQuality;
                ep.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
                ep.Parameter[0].NumberOfValues = 1;
                unsigned long q = (unsigned long)BaiqinStreamGuardConfig::JpegQuality;
                ep.Parameter[0].Value = &q;
                if (bmp.Save(stm, &s_JpgClsid, &ep) == Gdiplus::Ok) {
                    STATSTG stg;
                    memset(&stg, 0, sizeof(stg));
                    if (stm->Stat(&stg, STATFLAG_NONAME) == S_OK &&
                        stg.cbSize.QuadPart > 0 &&
                        stg.cbSize.QuadPart <= (unsigned long long)BaiqinStreamGuardConfig::ScreenMaxFrameBytes) {
                        LARGE_INTEGER zero;
                        zero.QuadPart = 0;
                        if (stm->Seek(zero, STREAM_SEEK_SET, NULL) == S_OK) {
                            unsigned long toRead = (unsigned long)stg.cbSize.QuadPart;
                            out.resize(toRead);
                            unsigned long rd = 0;
                            if (stm->Read(out.data(), (ULONG)toRead, &rd) == S_OK && rd > 0) {
                                out.resize(rd);
                                ok = true;
                            }
                        }
                    } else if (stg.cbSize.QuadPart > (unsigned long long)BaiqinStreamGuardConfig::ScreenMaxFrameBytes) {
                        bqsg_Log_Write("Screen: JPEG frame too large, skipped");
                    }
                }
                stm->Release();
            }
        }
    }
    if (hBmp) DeleteObject(hBmp);
    if (hMem) DeleteDC(hMem);
    if (hScreen) ReleaseDC(NULL, hScreen);
    return ok;
}

// 采集线程: 按配置间隔持续刷新最新帧
static void CaptureThread() {
    InitGdiPlus();
    int interval = BaiqinStreamGuardConfig::FrameIntervalMs;
    if (interval < 15) interval = 15;
    while (s_Run.load()) {
        std::vector<unsigned char> jpg;
        if (CaptureJpeg(jpg) && !jpg.empty()) {
            {
                std::lock_guard<std::mutex> lk(s_FrameMtx);
                s_Frame.swap(jpg);
                ++s_Seq;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(interval));
    }
}

// 启动采集线程 (幂等)
static bool Start() {
    if (s_Run.load()) return true;
    s_Run.store(true);
    try {
        s_Thread = std::thread(CaptureThread);
    } catch (...) {
        s_Run.store(false);
        bqsg_Log_Write("Screen: capture thread create failed");
        return false;
    }
    bqsg_Log_Write("Screen capture started");
    return true;
}

// 停止采集线程 (幂等, 等待线程退出)
static void Stop() {
    if (!s_Run.load()) return;
    s_Run.store(false);
    if (s_Thread.joinable()) s_Thread.join();
    bqsg_Log_Write("Screen capture stopped");
}

} // namespace bqsg_screen

// ============================================================================
// 六、WASAPI Loopback 音频采集 (系统回放音频 -> 16bit 单声道 PCM 环形缓冲)
// ============================================================================
namespace bqsg_audio {

// 本地定义 COM GUID (避免对 uuid 库/ __uuidof 的依赖, MSVC 与 MinGW 通吃)
static const CLSID s_CLSID_MMDeviceEnumerator =
    { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const IID s_IID_IMMDeviceEnumerator =
    { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const IID s_IID_IAudioClient =
    { 0x1CB9AD4C, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 } };
static const IID s_IID_IAudioCaptureClient =
    { 0xC8ADBD64, 0xE71E, 0x48A0, { 0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17 } };

static std::atomic<bool>   s_Run(false);
static std::thread         s_Thread;
static std::atomic<int>    s_SampleRate(48000);
static std::atomic<int>    s_Channels(1);
static std::atomic<int>    s_BitsPerSample(16);
static std::atomic<bool>   s_AudioReady(false);

// 环形缓冲 (与主服务 /audio 端点同款策略: 攒够 MinSend 才可供读,
// 超过 ForceFlush 间隔不足 MinSend 也放行, 保证低延迟)
static std::mutex          s_RingMtx;
static std::condition_variable s_RingCV;
static std::vector<unsigned char> s_Ring;
static size_t              s_WritePos = 0;
static unsigned long long  s_TotalWritten = 0;
static unsigned long long  s_TotalRead = 0;

// 单帧音频写入环形缓冲 (覆盖最旧数据)
static void RingPush(const unsigned char* data, size_t bytes) {
    if (bytes == 0 || data == NULL) return;
    if (s_Ring.empty()) return;
    std::lock_guard<std::mutex> lk(s_RingMtx);
    const size_t cap = s_Ring.size();
    if (bytes >= cap) {
        // 单帧异常巨大: 仅保留尾部
        memcpy(s_Ring.data(), data + (bytes - cap), cap);
        s_WritePos = 0;
        s_TotalWritten += bytes;
    } else {
        size_t tail = cap - s_WritePos;
        if (bytes <= tail) {
            memcpy(s_Ring.data() + s_WritePos, data, bytes);
        } else {
            memcpy(s_Ring.data() + s_WritePos, data, tail);
            memcpy(s_Ring.data(), data + tail, bytes - tail);
        }
        s_WritePos = (s_WritePos + bytes) % cap;
        s_TotalWritten += bytes;
    }
    s_RingCV.notify_all();
}

// 把 WASAPI 采样帧(任意声道/32bit浮点或16bit整型)转换为 16bit 单声道后入队
static void ConvertAndPush(const BYTE* data, UINT32 frames, int srcCh, bool isFloat) {
    if (!data || frames == 0 || srcCh <= 0) return;
    static std::vector<short> mono;
    if ((size_t)frames > mono.size()) mono.resize(frames);
    for (UINT32 i = 0; i < frames; ++i) {
        double acc = 0.0;
        for (int c = 0; c < srcCh; ++c) {
            double v = 0.0;
            if (isFloat) {
                const float* f = (const float*)(data + ((size_t)i * srcCh + c) * sizeof(float));
                v = (double)(*f);
            } else {
                const short* s = (const short*)(data + ((size_t)i * srcCh + c) * sizeof(short));
                v = (double)(*s) / 32768.0;
            }
            acc += v;
        }
        double m = acc / (double)srcCh;
        if (m > 1.0) m = 1.0;
        if (m < -1.0) m = -1.0;
        mono[i] = (short)(m * 32767.0);
    }
    RingPush((const unsigned char*)mono.data(), (size_t)frames * sizeof(short));
}

// 采集线程: WASAPI Loopback (监听默认输出设备)
static void CaptureThread() {
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool comInit = SUCCEEDED(hr);
    IMMDeviceEnumerator* enumr = NULL;
    IAudioClient* client = NULL;
    IAudioCaptureClient* cap = NULL;
    WAVEFORMATEX* wfx = NULL;

    do {
        hr = CoCreateInstance(s_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                              s_IID_IMMDeviceEnumerator, (void**)&enumr);
        if (FAILED(hr) || !enumr) break;
        IMMDevice* dev = NULL;
        hr = enumr->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        if (FAILED(hr) || !dev) break;
        hr = dev->Activate(s_IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&client);
        dev->Release();
        if (FAILED(hr) || !client) break;
        hr = client->GetMixFormat(&wfx);
        if (FAILED(hr) || !wfx) break;

        int srcCh = (int)wfx->nChannels;
        bool isFloat = (wfx->wBitsPerSample == 32);
        if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22) {
            const WAVEFORMATEXTENSIBLE* ex = (const WAVEFORMATEXTENSIBLE*)wfx;
            if (ex->SubFormat.Data1 == 3 && ex->SubFormat.Data2 == 0) isFloat = true;
            else if (ex->SubFormat.Data1 == 1 && ex->SubFormat.Data2 == 0) isFloat = false;
        }
        if (wfx->wBitsPerSample != 32 && wfx->wBitsPerSample != 16) {
            bqsg_Log_Write("Audio: unsupported mix format bits");
            break;
        }

        // 循环采集 0.2 秒缓冲窗口 (100ns 单位 => 2000000)
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_LOOPBACK,
                                2000000, 0, wfx, NULL);
        if (FAILED(hr)) break;
        hr = client->GetService(s_IID_IAudioCaptureClient, (void**)&cap);
        if (FAILED(hr) || !cap) break;

        s_SampleRate.store((int)wfx->nSamplesPerSec);
        s_Channels.store(1);
        s_BitsPerSample.store(16);
        {
            std::lock_guard<std::mutex> lk(s_RingMtx);
            if (s_Ring.size() != BaiqinStreamGuardConfig::AudioRingCapacity) {
                s_Ring.assign(BaiqinStreamGuardConfig::AudioRingCapacity, 0);
                s_WritePos = 0;
                s_TotalWritten = 0;
                s_TotalRead = 0;
            }
        }
        hr = client->Start();
        if (FAILED(hr)) break;
        s_AudioReady.store(true);
        {
            char lb[128];
            snprintf(lb, sizeof(lb), "Audio capture started: %d Hz, mono 16bit (src %dch %dbit %s)",
                     (int)wfx->nSamplesPerSec, srcCh, (int)wfx->wBitsPerSample, isFloat ? "float" : "pcm");
            bqsg_Log_Write(lb);
        }

        const int waitMs = BaiqinStreamGuardConfig::AudioWaitMs;
        while (s_Run.load()) {
            UINT32 packet = 0;
            while (s_Run.load() && cap->GetNextPacketSize(&packet) == S_OK && packet > 0) {
                BYTE* data = NULL;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 devPos = 0, qpcPos = 0;
                if (cap->GetBuffer(&data, &frames, &flags, &devPos, &qpcPos) != S_OK) break;
                if (data && frames > 0) {
                    // 静音包直接补零, 维持时间轴连续
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                        static std::vector<short> zeros;
                        if ((size_t)frames > zeros.size()) zeros.resize(frames);
                        memset(zeros.data(), 0, (size_t)frames * sizeof(short));
                        RingPush((const unsigned char*)zeros.data(), (size_t)frames * sizeof(short));
                    } else {
                        ConvertAndPush(data, frames, srcCh, isFloat);
                    }
                }
                cap->ReleaseBuffer(frames);
                packet = 0;
            }
            Sleep((DWORD)waitMs);
        }

        client->Stop();
        s_AudioReady.store(false);
    } while (false);

    if (wfx) CoTaskMemFree(wfx);
    if (cap) cap->Release();
    if (client) client->Release();
    if (enumr) enumr->Release();
    if (comInit) CoUninitialize();
    bqsg_Log_Write("Audio capture thread exit");
}

// 启动采集线程 (幂等)
static bool Start() {
    if (s_Run.load()) return true;
    s_Run.store(true);
    try {
        s_Thread = std::thread(CaptureThread);
    } catch (...) {
        s_Run.store(false);
        bqsg_Log_Write("Audio: capture thread create failed");
        return false;
    }
    return true;
}

// 停止采集线程 (幂等, 等待线程退出)
static void Stop() {
    if (!s_Run.load()) return;
    s_Run.store(false);
    if (s_Thread.joinable()) s_Thread.join();
}

} // namespace bqsg_audio

// ============================================================================
// 七、导出接口实现 —— 通用业务接口 (本版本起全部实现)
// ============================================================================

// 启动流服务(投屏 + 音频)
BQSG_API int BQSG_CALL BqsgStart(void) {
    bool okS = bqsg_screen::Start();
    bool okA = bqsg_audio::Start();
    return (okS || okA) ? BQSG_OK : BQSG_ERR_FAILED;
}

// 停止流服务并释放资源 (不销毁 GDI+ 会话, 便于快速重启)
BQSG_API void BQSG_CALL BqsgStop(void) {
    bqsg_screen::Stop();
    bqsg_audio::Stop();
}

// 查询流服务运行状态: 1 = 投屏或音频至少一项在运行
BQSG_API int BQSG_CALL BqsgIsRunning(void) {
    return (bqsg_screen::s_Run.load() || bqsg_audio::s_Run.load()) ? 1 : 0;
}

// 启动屏幕 MJPEG 投屏采集
BQSG_API int BQSG_CALL BqsgStartScreenStream(void) {
    return bqsg_screen::Start() ? BQSG_OK : BQSG_ERR_FAILED;
}

// 停止屏幕投屏采集
BQSG_API void BQSG_CALL BqsgStopScreenStream(void) {
    bqsg_screen::Stop();
}

// 获取最近一帧 JPEG 图像(二进制数据)
//   - buf 传 NULL 时仅通过 *outSize 返回当前帧大小 (探测缓冲);
//   - buf 非空且 bufSize 足够: 拷贝帧数据, *outSize=帧大小, 返回 BQSG_OK;
//   - bufSize 不足: *outSize=所需大小, 返回 BQSG_ERR_INVALID_PARAM;
//   - 尚无帧: *outSize=0, 返回 BQSG_ERR_FAILED。
BQSG_API int BQSG_CALL BqsgGetScreenJpegFrame(unsigned char* buf,
                                              unsigned int bufSize,
                                              unsigned int* outSize) {
    if (outSize == NULL) return BQSG_ERR_INVALID_PARAM;
    std::lock_guard<std::mutex> lk(bqsg_screen::s_FrameMtx);
    const unsigned int n = (unsigned int)bqsg_screen::s_Frame.size();
    *outSize = n;
    if (n == 0) return BQSG_ERR_FAILED;
    if (buf == NULL) return BQSG_OK;                 // 仅探测大小
    if (bufSize < n) return BQSG_ERR_INVALID_PARAM;  // 缓冲不足, 已给出所需大小
    memcpy(buf, bqsg_screen::s_Frame.data(), n);
    return BQSG_OK;
}

// 启动 WASAPI Loopback 音频采集
BQSG_API int BQSG_CALL BqsgStartAudioCapture(void) {
    return bqsg_audio::Start() ? BQSG_OK : BQSG_ERR_FAILED;
}

// 停止音频采集
BQSG_API void BQSG_CALL BqsgStopAudioCapture(void) {
    bqsg_audio::Stop();
}

// 查询音频格式 (宿主转发给网页端用于 WebAudio 播放)
// 任一指针可传 NULL 忽略; 返回 BQSG_OK; 采集未就绪返回 BQSG_ERR_FAILED
BQSG_API int BQSG_CALL BqsgGetAudioFormat(int* outSampleRate,
                                          int* outChannels,
                                          int* outBitsPerSample) {
    if (!bqsg_audio::s_AudioReady.load()) return BQSG_ERR_FAILED;
    if (outSampleRate)    *outSampleRate    = bqsg_audio::s_SampleRate.load();
    if (outChannels)      *outChannels      = bqsg_audio::s_Channels.load();
    if (outBitsPerSample) *outBitsPerSample = bqsg_audio::s_BitsPerSample.load();
    return BQSG_OK;
}

// 读取一段已采集的 16bit 单声道 PCM 音频数据
//   - buf 传 NULL 时仅通过 *outSize 返回当前可读数据量 (探测);
//   - 攒包策略: 可读数据 < AudioMinSend 时最多等待 AudioForceFlushMs;
//   - 无更多数据: *outSize=0, 返回 BQSG_OK (宿主可稍后再读)。
BQSG_API int BQSG_CALL BqsgReadAudioPcm(unsigned char* buf,
                                        unsigned int bufSize,
                                        unsigned int* outSize) {
    if (outSize == NULL) return BQSG_ERR_INVALID_PARAM;
    *outSize = 0;
    std::unique_lock<std::mutex> lk(bqsg_audio::s_RingMtx);
    const size_t cap = bqsg_audio::s_Ring.size();
    if (cap == 0) return BQSG_ERR_FAILED;

    unsigned long long avail = bqsg_audio::s_TotalWritten - bqsg_audio::s_TotalRead;
    // 攒包: 不足 MinSend 时短暂等待, 降低小包频率
    if (avail < (unsigned long long)BaiqinStreamGuardConfig::AudioMinSend) {
        const int flushMs = BaiqinStreamGuardConfig::AudioForceFlushMs;
        if (flushMs > 0) {
            bqsg_audio::s_RingCV.wait_for(lk, std::chrono::milliseconds(flushMs));
        }
        avail = bqsg_audio::s_TotalWritten - bqsg_audio::s_TotalRead;
    }
    if (avail == 0) return BQSG_OK;

    // 宿主探测: 返回当前可读数据量
    if (buf == NULL) {
        *outSize = (unsigned int)avail;
        return BQSG_OK;
    }
    unsigned int toRead = (unsigned int)avail;
    if (bufSize < toRead) toRead = bufSize;          // 不足则读满缓冲
    if (toRead == 0) return BQSG_OK;

    const size_t rpos = (size_t)(bqsg_audio::s_TotalRead % cap);
    size_t tail = cap - rpos;
    if ((size_t)toRead <= tail) {
        memcpy(buf, bqsg_audio::s_Ring.data() + rpos, toRead);
    } else {
        memcpy(buf, bqsg_audio::s_Ring.data() + rpos, tail);
        memcpy(buf + tail, bqsg_audio::s_Ring.data(), toRead - tail);
    }
    bqsg_audio::s_TotalRead += toRead;
    *outSize = toRead;
    return BQSG_OK;
}

// ============================================================================
// 八、DLL 标准入口 (无任何耗时操作, 遵循加载器锁最佳实践)
// ============================================================================
BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hinstDLL);   // 线程附加/脱离不再通知, 减开销
        g_bqsg_SelfModule = (HMODULE)hinstDLL; // 记录自身模块, 日志定位用
        break;
    case DLL_PROCESS_DETACH:
        g_bqsg_SelfModule = NULL;
        break;
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
    default:
        break;
    }
    return TRUE;
}
