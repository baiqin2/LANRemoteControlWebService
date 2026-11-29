// ============================================================================
// Baiqin05.cpp
// ----------------------------------------------------------------------------
// H.264 视频采集 / 编码 / fMP4 分片 DLL 实现
//   - 采集: GDI BitBlt 32-bit DIB (BGRA), 与宿主现有采集方式一致
//   - 编码: 系统 Media Foundation H.264 编码器 MFT (不引入 FFmpeg/x264 等第三方)
//   - 封装: 手工组装 fMP4 初始化段 (ftyp+moov) 与媒体段 (moof+mdat), 供浏览器 MSE 消费
//   - 自适应帧率: 按运动量/编码耗时/队列积压在 [minFps,maxFps] 区间内浮动
//   - 保活自愈: 队列丢旧保新; 编码器连续失败自动重建; 新客户端接入主动关键帧
//
// 编译口径: Release|x64 / MT / /utf-8, Windows 子系统
// ============================================================================
#ifndef BAIQIN05_BUILD_DLL
#define BAIQIN05_BUILD_DLL
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <icodecapi.h>
#include <oleauto.h>

#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <atomic>
#include <thread>
#include <condition_variable>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>

#include "Baiqin05.h"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shcore.lib")

#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

// ============================================================================
// 一、运行日志 (写到 cfgDir\Baiqin05.log; 目录不可写时静默跳过)
// ============================================================================
static std::mutex g_logMtx;
static std::wstring g_logPath;

static void Bq05Log(const char* utf8Line) {
    if (utf8Line == NULL) return;
    std::lock_guard<std::mutex> lk(g_logMtx);
    if (g_logPath.empty()) return;
    HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, NULL, FILE_END);
    SYSTEMTIME st; GetLocalTime(&st);
    char head[32];
    int hl = snprintf(head, sizeof(head), "[%02d-%02d %02d:%02d:%02d] ",
        st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    DWORD wr = 0;
    if (hl > 0) WriteFile(h, head, (DWORD)hl, &wr, NULL);
    WriteFile(h, utf8Line, (DWORD)strlen(utf8Line), &wr, NULL);
    WriteFile(h, "\r\n", 2, &wr, NULL);
    CloseHandle(h);
}

// ============================================================================
// 二、内部状态
// ============================================================================
static HMODULE g_self = NULL;
static std::wstring g_cfgDir;

static bool g_comInit = false;
static bool g_mfReady = false;

static std::mutex g_mtx;
static std::condition_variable g_cv;
static std::thread g_worker;
static std::atomic<bool> g_running{false};
static std::atomic<bool> g_stopReq{false};

// 启动参数 (StartVideo 写入, 受 g_mtx 保护)
static int g_reqW = 0;
static int g_reqH = 0;
static int g_reqFps = 15;
static int g_bitrate = 1500;
static int g_minFps = 5;
static int g_maxFps = 25;
static int g_keyIntervalSec = 2;

// 实时统计
static std::atomic<int>    g_curFps{15};
static std::atomic<long>   g_queueDepth{0};
static std::atomic<long>   g_encodeMs{0};
static std::atomic<long>   g_keyFrames{0};

// 编码器实例
static IMFTransform* g_enc = NULL;
static int g_encW = 0;
static int g_encH = 0;

// 分片队列 (丢旧保新)
struct Chunk { std::vector<BYTE> data; bool key; };
static std::deque<Chunk> g_queue;
static const size_t MAX_QUEUE = 30;

// 初始化段常驻 (每个新连接先读 init segment, 不从队列弹出)
static std::vector<BYTE> g_initSegment;

// 编码参数提取
static std::vector<BYTE> g_sps;
static std::vector<BYTE> g_pps;
static bool g_haveCodec = false;

// 强制关键帧请求
static std::atomic<bool> g_forceKey{false};

// 运动检测上一帧缩略图
static std::vector<BYTE> g_prevThumb;

// 镜中镜遮罩: 自身客户端窗口矩形 (采集 BitBlt 后填充遮罩色)
struct Bq05MirrorRect { int x, y, w, h; };
static std::mutex g_mirrorMtx;
static std::vector<Bq05MirrorRect> g_mirrorRects;
static int g_mirrorR = 0, g_mirrorG = 0, g_mirrorB = 0;
static int g_mirrorEnable = 1;

// 解码器统计
static long long g_frameIndex = 0;      // 累计帧序号
static uint32_t  g_moofSeq = 0;
static long long g_decodeMs = 0;         // 累计解码时间戳 (ms, timescale 1000)

// ============================================================================
// 三、fMP4 盒子写入辅助
// ============================================================================
static void PutU8(std::vector<BYTE>& d, unsigned char v) { d.push_back(v); }
static void PutU16(std::vector<BYTE>& d, unsigned short v) {
    d.push_back((unsigned char)((v >> 8) & 0xFF));
    d.push_back((unsigned char)(v & 0xFF));
}
static void PutU32(std::vector<BYTE>& d, unsigned int v) {
    d.push_back((unsigned char)((v >> 24) & 0xFF));
    d.push_back((unsigned char)((v >> 16) & 0xFF));
    d.push_back((unsigned char)((v >> 8) & 0xFF));
    d.push_back((unsigned char)(v & 0xFF));
}
static void PutU64(std::vector<BYTE>& d, unsigned long long v) {
    for (int i = 7; i >= 0; --i) d.push_back((unsigned char)((v >> (8 * i)) & 0xFF));
}
static void PutCC(std::vector<BYTE>& d, const char* t) {
    if (t == NULL) return;
    for (int i = 0; i < 4; ++i) d.push_back((unsigned char)t[i]);
}
// version(1 字节) + flags(24 位) 合并为单个 32 位大端字段
static void PutVersionFlags(std::vector<BYTE>& d, unsigned char ver, unsigned int flags) {
    PutU32(d, ((unsigned int)ver << 24) | (flags & 0x00FFFFFFu));
}
static void AppendBox(std::vector<BYTE>& out, const char* type,
                      const std::vector<BYTE>& payload) {
    PutU32(out, (unsigned int)payload.size() + 8u);
    PutCC(out, type);
    out.insert(out.end(), payload.begin(), payload.end());
}
static void PutIdentityMatrix(std::vector<BYTE>& d) {
    static const unsigned int m[9] = {
        0x00010000, 0x00000000, 0x00000000,
        0x00000000, 0x00010000, 0x00000000,
        0x00000000, 0x00000000, 0x40000000
    };
    for (int i = 0; i < 9; ++i) PutU32(d, m[i]);
}

// ============================================================================
// 四、H.264 NALU 解析 (Annex-B -> 分离 NALU)
// ============================================================================
static int NalType(const std::vector<BYTE>& nalu) {
    if (nalu.empty()) return -1;
    return nalu[0] & 0x1F;
}

static void SplitAnnexB(const BYTE* data, size_t len,
                        std::vector<std::vector<BYTE>>& nals) {
    nals.clear();
    if (data == NULL || len == 0) return;
    size_t i = 0;
    size_t start = 0;
    bool inNal = false;
    while (i + 2 < len) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            if (inNal) {
                nals.push_back(std::vector<BYTE>(data + start, data + i));
            }
            start = i + 3;
            inNal = true;
            i += 3;
            continue;
        }
        if (i + 3 < len && data[i] == 0 && data[i + 1] == 0 &&
            data[i + 2] == 0 && data[i + 3] == 1) {
            if (inNal) {
                nals.push_back(std::vector<BYTE>(data + start, data + i));
            }
            start = i + 4;
            inNal = true;
            i += 4;
            continue;
        }
        ++i;
    }
    if (inNal && start < len) {
        nals.push_back(std::vector<BYTE>(data + start, data + len));
    }
}

// ============================================================================
// 五、编码器创建 / 销毁
// ============================================================================
static void DestroyEncoder() {
    if (g_enc != NULL) {
        (void)g_enc->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, NULL);
        g_enc->Release();
        g_enc = NULL;
    }
    g_encW = 0;
    g_encH = 0;
}

static HRESULT CreateEncoder(int w, int h, int fps, int bitrateKbps) {
    DestroyEncoder();

    MFT_REGISTER_TYPE_INFO outInfo;
    outInfo.guidMajorType = MFMediaType_Video;
    outInfo.guidSubtype = MFVideoFormat_H264;

    IMFActivate** ppAct = NULL;
    UINT32 nAct = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        NULL, &outInfo, &ppAct, &nAct);
    if (FAILED(hr) || nAct == 0) {
        Bq05Log("MFTEnumEx 未找到 H.264 编码器");
        return E_FAIL;
    }
    for (UINT32 i = 0; i < nAct; ++i) {
        IMFTransform* enc = NULL;
        HRESULT hrAct = ppAct[i]->ActivateObject(IID_IMFTransform, (void**)&enc);
        if (SUCCEEDED(hrAct) && enc != NULL) {
            g_enc = enc;
            break;
        }
    }
    for (UINT32 i = 0; i < nAct; ++i) ppAct[i]->Release();
    CoTaskMemFree(ppAct);
    if (g_enc == NULL) { Bq05Log("H.264 编码器实例创建失败"); return E_FAIL; }

    // ---- 输出类型: 必须先定输出, 输入类型才可用 ----
    IMFMediaType* pOut = NULL;
    for (UINT32 idx = 0; ; ++idx) {
        IMFMediaType* cand = NULL;
        hr = g_enc->GetOutputAvailableType(0, idx, &cand);
        if (FAILED(hr) || cand == NULL) break;
        GUID st = GUID_NULL;
        cand->GetGUID(MF_MT_SUBTYPE, &st);
        if (st == MFVideoFormat_H264) { pOut = cand; break; }
        cand->Release();
    }
    if (pOut == NULL) { DestroyEncoder(); Bq05Log("编码器无 H.264 输出类型"); return E_FAIL; }

    MFSetAttributeSize(pOut, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(pOut, MF_MT_FRAME_RATE, fps, 1);
    pOut->SetUINT32(MF_MT_AVG_BITRATE, (unsigned int)bitrateKbps * 1000u);
    pOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    pOut->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
    hr = g_enc->SetOutputType(0, pOut, 0);
    pOut->Release();
    if (FAILED(hr)) { DestroyEncoder(); Bq05Log("编码器输出类型设置失败"); return hr; }

    // ---- 输入类型: NV12 (采集 BGRA 在 EncodeFrame 内转换为 NV12) ----
    IMFMediaType* pIn = NULL;
    MFCreateMediaType(&pIn);
    pIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    pIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(pIn, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(pIn, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(pIn, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    pIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = g_enc->SetInputType(0, pIn, 0);
    pIn->Release();
    if (FAILED(hr)) { DestroyEncoder(); Bq05Log("编码器输入类型(NV12)设置失败"); return hr; }

    // ---- 编解码参数: GOP / 参考帧 / 低延迟 (失败不阻断) ----
    ICodecAPI* pCodec = NULL;
    if (SUCCEEDED(g_enc->QueryInterface(__uuidof(ICodecAPI), (void**)&pCodec))) {
        VARIANT v; VariantInit(&v);
        v.vt = VT_UI4;
        v.ulVal = (unsigned int)std::max(1, g_keyIntervalSec * fps);
        (void)pCodec->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
        v.ulVal = 1u;
        (void)pCodec->SetValue(&CODECAPI_AVEncVideoMaxNumRefFrame, &v);
        v.ulVal = 1u;
        (void)pCodec->SetValue(&CODECAPI_AVEncCommonLowLatency, &v);
        VariantClear(&v);
        pCodec->Release();
    }

    g_encW = w;
    g_encH = h;
    (void)g_enc->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, NULL);
    (void)g_enc->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, NULL);
    return S_OK;
}

// ============================================================================
// 六、采集一帧 BGRA (top-down DIB)
// ============================================================================
static bool CaptureBGRA(std::vector<BYTE>& bgra, int& w, int& h) {
    w = GetSystemMetrics(SM_CXSCREEN);
    h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return false;

    HDC hScr = GetDC(NULL);
    if (hScr == NULL) return false;
    HDC hMem = CreateCompatibleDC(hScr);
    if (hMem == NULL) { ReleaseDC(NULL, hScr); return false; }

    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* pBits = NULL;
    HBITMAP hBmp = CreateDIBSection(hMem, &bi, DIB_RGB_COLORS, &pBits, NULL, 0);
    if (hBmp == NULL || pBits == NULL) {
        DeleteDC(hMem); ReleaseDC(NULL, hScr);
        return false;
    }
    HGDIOBJ old = SelectObject(hMem, hBmp);
    BitBlt(hMem, 0, 0, w, h, hScr, 0, 0, SRCCOPY);

    // 镜中镜遮罩: 填充已登记的自身客户端窗口矩形 (与宿主 JPEG 采集同一口径)
    {
        std::lock_guard<std::mutex> lk(g_mirrorMtx);
        if (g_mirrorEnable && !g_mirrorRects.empty()) {
            HBRUSH br = CreateSolidBrush(RGB(g_mirrorR, g_mirrorG, g_mirrorB));
            for (const auto& m : g_mirrorRects) {
                RECT rc;
                rc.left = m.x; rc.top = m.y; rc.right = m.x + m.w; rc.bottom = m.y + m.h;
                if (rc.left < 0) rc.left = 0;
                if (rc.top < 0) rc.top = 0;
                if (rc.right > w) rc.right = w;
                if (rc.bottom > h) rc.bottom = h;
                if (rc.right > rc.left && rc.bottom > rc.top) FillRect(hMem, &rc, br);
            }
            DeleteObject(br);
        }
    }

    bgra.resize((size_t)w * h * 4u);
    memcpy(bgra.data(), pBits, bgra.size());

    SelectObject(hMem, old);
    DeleteObject(hBmp);
    DeleteDC(hMem);
    ReleaseDC(NULL, hScr);
    return true;
}

// ============================================================================
// 七、fMP4 初始化段组装 (ftyp + moov)
// ============================================================================
static void BuildInitSegment() {
    g_initSegment.clear();
    if (g_sps.empty() || g_pps.empty() || g_encW <= 0 || g_encH <= 0) return;

    // ---- ftyp ----
    {
        std::vector<BYTE> p;
        PutCC(p, "mp42"); PutU32(p, 0);
        PutCC(p, "mp42"); PutCC(p, "isom"); PutCC(p, "avc1");
        AppendBox(g_initSegment, "ftyp", p);
    }

    // ---- moov ----
    std::vector<BYTE> moov;

    // mvhd
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0);
        PutU32(p, 0); PutU32(p, 0);          // creation/modification
        PutU32(p, 1000);                     // timescale 1000 (ms)
        PutU32(p, 0);                        // duration
        PutU32(p, 0x00010000);               // rate 1.0
        PutU16(p, 0x0100);                   // volume 1.0
        PutU16(p, 0);                        // reserved
        PutU32(p, 0); PutU32(p, 0);          // reserved[2] (ISO mvhd 规范, 共 8 字节)
        PutIdentityMatrix(p);
        for (int i = 0; i < 6; ++i) PutU32(p, 0);  // pre_defined
        PutU32(p, 2);                        // next_track_id
        AppendBox(moov, "mvhd", p);
    }

    // ---- trak ----
    std::vector<BYTE> trak;

    // tkhd
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 3);            // enable + in_movie
        PutU32(p, 0); PutU32(p, 0);
        PutU32(p, 1);                        // track_id
        PutU32(p, 0);                        // reserved
        PutU32(p, 0);                        // duration
        PutU32(p, 0); PutU32(p, 0);          // reserved
        PutU16(p, 0); PutU16(p, 0);          // layer, alt_group
        PutU16(p, 0); PutU16(p, 0);          // volume, reserved
        PutIdentityMatrix(p);
        PutU32(p, (unsigned int)g_encW << 16);
        PutU32(p, (unsigned int)g_encH << 16);
        AppendBox(trak, "tkhd", p);
    }

    // mdia
    std::vector<BYTE> mdia;

    // mdhd
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0);
        PutU32(p, 0); PutU32(p, 0);
        PutU32(p, 1000);                     // timescale
        PutU32(p, 0);                        // duration
        PutU16(p, 0x55C4);                   // language "und"
        PutU16(p, 0);                        // pre_defined
        AppendBox(mdia, "mdhd", p);
    }

    // hdlr (video handler)
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0);
        PutU32(p, 0);                        // pre_defined
        PutCC(p, "vide");
        for (int i = 0; i < 3; ++i) PutU32(p, 0);  // reserved
        const char* name = "Video";
        for (const char* q = name; *q; ++q) p.push_back((unsigned char)*q);
        p.push_back(0);
        AppendBox(mdia, "hdlr", p);
    }

    // minf
    std::vector<BYTE> minf;

    // vmhd
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 1);
        PutU16(p, 0);                        // graphicsmode
        PutU16(p, 0); PutU16(p, 0); PutU16(p, 0);  // opcolor
        AppendBox(minf, "vmhd", p);
    }

    // dinf/dref: dinf 容器挂 dref 包装盒, dref 内为 url 数据入口
    {
        // url 入口: flags bit0=1 表示自包含, 不带 location 字符串
        std::vector<BYTE> urlPayload;
        PutVersionFlags(urlPayload, 0, 1);
        std::vector<BYTE> urlBox;
        AppendBox(urlBox, "url ", urlPayload);
        // dref 盒: version/flags + entry_count + url 入口
        std::vector<BYTE> drefPayload;
        PutVersionFlags(drefPayload, 0, 0);
        PutU32(drefPayload, 1);
        drefPayload.insert(drefPayload.end(), urlBox.begin(), urlBox.end());
        std::vector<BYTE> drefBox;
        AppendBox(drefBox, "dref", drefPayload);
        // dinf 容器: 仅挂 dref 子盒(自身不含 version/flags/entry_count)
        std::vector<BYTE> dinf;
        dinf.insert(dinf.end(), drefBox.begin(), drefBox.end());
        AppendBox(minf, "dinf", dinf);
    }

    // stbl
    std::vector<BYTE> stbl;

    // stsd -> avc1
    {
        std::vector<BYTE> avc1Payload;
        for (int i = 0; i < 6; ++i) PutU8(avc1Payload, 0);   // reserved
        PutU16(avc1Payload, 1);                          // data_reference_index
        PutU16(avc1Payload, 0); PutU16(avc1Payload, 0);         // pre_defined, reserved
        for (int i = 0; i < 3; ++i) PutU32(avc1Payload, 0); // pre_defined 3×32bit
        PutU16(avc1Payload, (unsigned short)g_encW);
        PutU16(avc1Payload, (unsigned short)g_encH);
        PutU32(avc1Payload, 0x00480000);                 // horizres 72dpi
        PutU32(avc1Payload, 0x00480000);                 // vertres 72dpi
        PutU32(avc1Payload, 0);                          // reserved
        PutU16(avc1Payload, 1);                          // frame_count
        // compressor name (32 bytes: length byte 0 + padding)
        avc1Payload.push_back(0);
        avc1Payload.insert(avc1Payload.end(), 31, 0);
        PutU16(avc1Payload, 0x0018);                     // depth 24
        PutU16(avc1Payload, 0xFFFF);                     // pre_defined (-1)

        // avcC
        std::vector<BYTE> avcC;
        avcC.push_back(1);
        avcC.push_back(g_sps.size() > 1 ? g_sps[1] : 0);
        avcC.push_back(g_sps.size() > 2 ? g_sps[2] : 0);
        avcC.push_back(g_sps.size() > 3 ? g_sps[3] : 0);
        avcC.push_back(0xFF);                     // lengthSizeMinusOne=3
        avcC.push_back(0xE1);                      // numOfSPS=1
        PutU16(avcC, (unsigned short)g_sps.size());
        avcC.insert(avcC.end(), g_sps.begin(), g_sps.end());
        avcC.push_back(1);                         // numOfPPS=1
        PutU16(avcC, (unsigned short)g_pps.size());
        avcC.insert(avcC.end(), g_pps.begin(), g_pps.end());
        AppendBox(avc1Payload, "avcC", avcC);

        std::vector<BYTE> avc1Box;
        AppendBox(avc1Box, "avc1", avc1Payload);

        std::vector<BYTE> stsd;
        PutVersionFlags(stsd, 0, 0);
        PutU32(stsd, 1);                          // entry_count
        stsd.insert(stsd.end(), avc1Box.begin(), avc1Box.end());
        AppendBox(stbl, "stsd", stsd);
    }

    // stts (空表, 片段内 trun 承载时长)
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0); PutU32(p, 0);
        AppendBox(stbl, "stts", p);
    }
    // stsz
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0); PutU32(p, 0); PutU32(p, 0);
        AppendBox(stbl, "stsz", p);
    }
    // stsc
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0); PutU32(p, 0);
        AppendBox(stbl, "stsc", p);
    }
    // stco
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0); PutU32(p, 0);
        AppendBox(stbl, "stco", p);
    }

    AppendBox(minf, "stbl", stbl);
    // minf 自身须作为包装盒挂入 mdia (mdia -> minf -> vmhd/dinf/stbl)
    std::vector<BYTE> minfBox;
    AppendBox(minfBox, "minf", minf);
    mdia.insert(mdia.end(), minfBox.begin(), minfBox.end());
    AppendBox(trak, "mdia", mdia);
    AppendBox(moov, "trak", trak);

    // mvex / trex : 分片默认样本描述 (fMP4 必备, 否则 MSE 拒收 moof 片段)
    {
        std::vector<BYTE> trex;
        PutVersionFlags(trex, 0, 0);
        PutU32(trex, 1);                 // track_id
        PutU32(trex, 1);                 // default_sample_description_index
        PutU32(trex, 0);                 // default_sample_duration (trun 承载)
        PutU32(trex, 0);                 // default_sample_size
        PutU32(trex, 0);                 // default_sample_flags
        std::vector<BYTE> mvex;
        AppendBox(mvex, "trex", trex);
        AppendBox(moov, "mvex", mvex);
    }

    AppendBox(g_initSegment, "moov", moov);

    g_haveCodec = true;
}

// ============================================================================
// 八、媒体段组装 (moof + mdat), 入队 (丢旧保新)
// ============================================================================
static void EmitSegment(const std::vector<BYTE>& avcc, bool key, unsigned int durMs) {
    if (avcc.empty()) return;

    std::vector<BYTE> moof;

    // mfhd
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0);
        PutU32(p, ++g_moofSeq);
        AppendBox(moof, "mfhd", p);
    }

    // traf
    std::vector<BYTE> traf;

    // tfhd (track_id, default-base-is-moof)
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0x020000);
        PutU32(p, 1);                        // track_id
        AppendBox(traf, "tfhd", p);
    }
    // tfdt (version 1, 64-bit decode time)
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 1, 0);
        PutU64(p, (unsigned long long)g_decodeMs);
        AppendBox(traf, "tfdt", p);
    }
    // trun (duration/size/flags per sample; 0x100=duration,0x200=size,0x400=flags)
    {
        std::vector<BYTE> p;
        PutVersionFlags(p, 0, 0x000700);
        PutU32(p, 1);                        // entry_count
        PutU32(p, durMs);                    // sample_duration
        PutU32(p, (unsigned int)avcc.size());  // sample_size
        PutU32(p, key ? 0x02000000u : 0x00010000u);  // sample_flags
        AppendBox(traf, "trun", p);
    }

    AppendBox(moof, "traf", traf);   // moof 内层 = mfhd + traf

    // 外层 moof 盒子 + mdat 盒子 (avcc 负载)
    std::vector<BYTE> moofBox;
    AppendBox(moofBox, "moof", moof);
    std::vector<BYTE> mdatBox;
    AppendBox(mdatBox, "mdat", avcc);

    Chunk ck;
    ck.data.reserve(moofBox.size() + mdatBox.size());
    ck.data.insert(ck.data.end(), moofBox.begin(), moofBox.end());
    ck.data.insert(ck.data.end(), mdatBox.begin(), mdatBox.end());
    ck.key = key;

    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_queue.push_back(std::move(ck));
        while (g_queue.size() > MAX_QUEUE) {
            // 丢弃最旧的非关键分片; 若队首即关键帧则保留并移除后续旧分片
            if (!g_queue.front().key) g_queue.pop_front();
            else {
                bool dropped = false;
                for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
                    if (!it->key) { g_queue.erase(it); dropped = true; break; }
                }
                if (!dropped) g_queue.pop_front();
            }
        }
        g_queueDepth.store((long)g_queue.size());
    }

    g_decodeMs += durMs;
    if (key) g_keyFrames.fetch_add(1);
}

// ============================================================================
// 九、输出样本收集: 解析 NALU -> SPS/PPS/AVCC -> 组段入队
// ============================================================================
static void CollectOutput(IMFSample* pSample) {
    if (pSample == NULL) return;
    DWORD bufCount = 0;
    (void)pSample->GetBufferCount(&bufCount);
    std::vector<BYTE> raw;
    for (DWORD i = 0; i < bufCount; ++i) {
        IMFMediaBuffer* pBuf = NULL;
        if (FAILED(pSample->GetBufferByIndex(i, &pBuf)) || pBuf == NULL) continue;
        BYTE* pData = NULL;
        DWORD maxLen = 0, curLen = 0;
        if (SUCCEEDED(pBuf->Lock(&pData, &maxLen, &curLen))) {
            size_t off = raw.size();
            raw.resize(off + curLen);
            memcpy(raw.data() + off, pData, curLen);
            pBuf->Unlock();
        }
        pBuf->Release();
    }
    if (raw.empty()) return;

    std::vector<std::vector<BYTE>> nals;
    SplitAnnexB(raw.data(), raw.size(), nals);

    bool isKey = false;
    std::vector<BYTE> avcc;
    for (size_t i = 0; i < nals.size(); ++i) {
        int t = NalType(nals[i]);
        if (t == 7) g_sps = nals[i];
        else if (t == 8) g_pps = nals[i];
        else if (t == 5) isKey = true;
        if (t == 9 || t == 6) continue;   // AUD / SEI 不进分片
        if (t == 7 || t == 8 || t == 5 || t == 1) {
            PutU32(avcc, (unsigned int)nals[i].size());
            avcc.insert(avcc.end(), nals[i].begin(), nals[i].end());
        }
    }

    if (!g_haveCodec && !g_sps.empty() && !g_pps.empty()) {
        BuildInitSegment();
    }

    int fps = g_curFps.load();
    if (fps < 1) fps = g_reqFps;
    unsigned int durMs = (unsigned int)(1000 / std::max(1, fps));
    EmitSegment(avcc, isKey, durMs);
}

// ============================================================================
// 十、编码一帧 (BGRA -> NV12 送入编码器)
// ============================================================================
static inline BYTE BqClamp8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : (BYTE)v); }

static void BgraToNV12(const BYTE* bgra, int w, int h, std::vector<BYTE>& nv12) {
    nv12.resize((size_t)w * h * 3 / 2);
    BYTE* yPlane = nv12.data();
    BYTE* uvPlane = nv12.data() + (size_t)w * h;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            size_t i = ((size_t)y * w + x) * 4;
            int b = bgra[i], g = bgra[i + 1], r = bgra[i + 2];
            int yy = (299 * r + 587 * g + 114 * b) / 1000;
            yPlane[(size_t)y * w + x] = BqClamp8(yy);
        }
    }
    for (int y = 0; y < h; y += 2) {
        for (int x = 0; x < w; x += 2) {
            int rSum = 0, gSum = 0, bSum = 0;
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    size_t i = ((size_t)(y + dy) * w + (x + dx)) * 4;
                    bSum += bgra[i]; gSum += bgra[i + 1]; rSum += bgra[i + 2];
                }
            }
            int r = rSum / 4, g = gSum / 4, b = bSum / 4;
            int u = 128 + (-1479 * r - 2909 * g + 4392 * b) / 10000;
            int v = 128 + ( 4392 * r - 3678 * g -  714 * b) / 10000;
            size_t uv = ((size_t)(y / 2) * (w / 2) + (x / 2)) * 2;
            uvPlane[uv] = BqClamp8(u); uvPlane[uv + 1] = BqClamp8(v);
        }
    }
}

static HRESULT EncodeFrame(const BYTE* bgra, int w, int h, bool forceKey) {
    if (g_enc == NULL) return E_FAIL;

    ICodecAPI* pCodec = NULL;
    if (forceKey && SUCCEEDED(g_enc->QueryInterface(__uuidof(ICodecAPI), (void**)&pCodec))) {
        VARIANT v; VariantInit(&v);
        v.vt = VT_UI4; v.ulVal = 1u;
        (void)pCodec->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
        VariantClear(&v);
        pCodec->Release();
    }

    std::vector<BYTE> nv12;
    BgraToNV12(bgra, w, h, nv12);

    IMFMediaBuffer* pBuf = NULL;
    DWORD byteLen = (DWORD)nv12.size();
    HRESULT hr = MFCreateMemoryBuffer(byteLen, &pBuf);
    if (FAILED(hr)) return hr;
    BYTE* pData = NULL;
    DWORD maxLen = 0, curLen = 0;
    hr = pBuf->Lock(&pData, &maxLen, &curLen);
    if (SUCCEEDED(hr)) {
        memcpy(pData, nv12.data(), byteLen);
        pBuf->SetCurrentLength(byteLen);
        pBuf->Unlock();
    }

    IMFSample* pSample = NULL;
    MFCreateSample(&pSample);
    pSample->AddBuffer(pBuf);
    pBuf->Release();

    int fps = std::max(1, g_curFps.load());
    LONGLONG ticks = g_frameIndex * (LONGLONG)(10000000ll / fps);
    LONGLONG durTicks = 10000000ll / fps;
    pSample->SetSampleTime(ticks);
    pSample->SetSampleDuration(durTicks);

    hr = g_enc->ProcessInput(0, pSample, 0);
    pSample->Release();
    if (FAILED(hr)) return hr;

    for (;;) {
        IMFSample* pOS = NULL;
        MFCreateSample(&pOS);
        // 输出样本需预置编码缓冲, 否则编码器 ProcessOutput 返回 E_INVALIDARG
        IMFMediaBuffer* pOutBuf = NULL;
        MFCreateMemoryBuffer(4u * 1024 * 1024, &pOutBuf);
        if (pOutBuf != NULL) { pOS->AddBuffer(pOutBuf); pOutBuf->Release(); }
        MFT_OUTPUT_DATA_BUFFER odb[1];
        memset(odb, 0, sizeof(odb));
        odb[0].pSample = pOS;
        DWORD status = 0;
        hr = g_enc->ProcessOutput(0, 1, odb, &status);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            pOS->Release();
            break;
        }
        if (FAILED(hr)) {
            if (odb[0].pSample) odb[0].pSample->Release();
            else pOS->Release();
            return hr;
        }
        if (odb[0].pSample != NULL) CollectOutput(odb[0].pSample);
        pOS->Release();
    }
    ++g_frameIndex;
    return S_OK;
}

// ============================================================================
// 十一、运动检测 (1/4 缩略图灰度差分)
// ============================================================================
static double MotionRatio(const std::vector<BYTE>& bgra, int w, int h) {
    int tw = std::max(1, w / 4);
    int th = std::max(1, h / 4);
    std::vector<BYTE> cur((size_t)tw * th);
    for (int y = 0; y < th; ++y) {
        for (int x = 0; x < tw; ++x) {
            int sx = x * 4;
            int sy = y * 4;
            size_t idx = ((size_t)sy * w + sx) * 4u;
            if (idx + 2 >= bgra.size()) { cur[(size_t)y * tw + x] = 0; continue; }
            unsigned int r = bgra[idx + 2];
            unsigned int g = bgra[idx + 1];
            unsigned int b = bgra[idx];
            cur[(size_t)y * tw + x] = (BYTE)((r * 30u + g * 59u + b * 11u) / 100u);
        }
    }
    if (g_prevThumb.size() != cur.size()) { g_prevThumb = cur; return 0.5; }
    size_t diff = 0;
    for (size_t i = 0; i < cur.size(); ++i) {
        int d = (int)cur[i] - (int)g_prevThumb[i];
        if (d < 0) d = -d;
        if (d > 18) ++diff;
    }
    g_prevThumb = cur;
    return (double)diff / (double)cur.size();
}

// ============================================================================
// 十二、采集/编码工作线程
// ============================================================================
static void WorkerProc() {
    HRESULT hr = CreateEncoder(g_reqW, g_reqH, g_reqFps, g_bitrate);
    if (FAILED(hr)) {
        Bq05Log("编码器创建失败, 视频通道不可用");
        g_running.store(false);
        return;
    }

    int failStreak = 0;
    auto lastAdj = std::chrono::steady_clock::now();

    while (!g_stopReq.load()) {
        int fps = std::max(1, g_curFps.load());
        auto budget = std::chrono::milliseconds(1000 / fps);

        std::vector<BYTE> bgra;
        int w = 0, h = 0;
        if (!CaptureBGRA(bgra, w, h)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        // 分辨率变化 -> 重建编码器
        if (w != g_encW || h != g_encH) {
            Bq05Log("检测到分辨率变化, 重建编码器");
            g_initSegment.clear();
            g_haveCodec = false;
            g_sps.clear(); g_pps.clear();
            hr = CreateEncoder(w, h, fps, g_bitrate);
            if (FAILED(hr)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
        }

        auto t0 = std::chrono::steady_clock::now();
        bool force = g_forceKey.exchange(false);
        hr = EncodeFrame(bgra.data(), w, h, force);
        auto t1 = std::chrono::steady_clock::now();
        long ems = (long)std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        g_encodeMs.store(ems);

        if (FAILED(hr)) {
            ++failStreak;
            if (failStreak >= 3) {
                Bq05Log("编码器连续失败, 自愈重建");
                g_initSegment.clear();
                g_haveCodec = false;
                g_sps.clear(); g_pps.clear();
                DestroyEncoder();
                hr = CreateEncoder(w, h, fps, g_bitrate);
                failStreak = 0;
            }
        } else {
            failStreak = 0;
        }

        // 自适应帧率 (每 500ms 评估一次)
        auto now = std::chrono::steady_clock::now();
        if (now - lastAdj >= std::chrono::milliseconds(500)) {
            double motion = MotionRatio(bgra, w, h);
            long q = g_queueDepth.load();
            int target = g_curFps.load();
            if (motion > 0.08 && q < (long)(MAX_QUEUE * 0.6) && ems < (long)budget.count() * 8 / 10) {
                target = std::min(g_maxFps, target + 1);
            } else if (motion < 0.02 || q > (long)(MAX_QUEUE * 0.8) || ems > (long)budget.count()) {
                target = std::max(g_minFps, target - 1);
            }
            g_curFps.store(target);
            lastAdj = now;
        }

        // 节拍 pacing
        auto elapsed = std::chrono::steady_clock::now() - t0;
        auto remain = budget - elapsed;
        if (remain.count() > 0) std::this_thread::sleep_for(remain);
    }

    DestroyEncoder();
    g_running.store(false);
}

// ============================================================================
// 十三、对外导出接口
// ============================================================================
BQ05_API const char* WINAPI Baiqin05_GetVersion(void) {
    return "Baiqin05/2.40.0.0";
}

BQ05_API int WINAPI Baiqin05_Init(LPCWSTR cfgDir) {
    if (g_mfReady) return BQ05_OK;

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    g_comInit = SUCCEEDED(hr);

    hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        Bq05Log("MFStartup 失败");
        if (g_comInit) { CoUninitialize(); g_comInit = false; }
        return BQ05_ERR_FAILED;
    }
    g_mfReady = true;

    if (cfgDir != NULL) {
        g_cfgDir = cfgDir;
        if (!g_cfgDir.empty() && g_cfgDir.back() != L'\\') g_cfgDir += L'\\';
        g_logPath = g_cfgDir + L"Baiqin05.log";
    }
    Bq05Log("Baiqin05 初始化完成");
    return BQ05_OK;
}

BQ05_API int WINAPI Baiqin05_StartVideo(int width, int height, int fps, int bitrateKbps) {
    if (!g_mfReady) return BQ05_ERR_UNAVAILABLE;
    if (width <= 0 || height <= 0 || fps <= 0) return BQ05_ERR_PARAM;
    if (bitrateKbps <= 0) bitrateKbps = g_bitrate;

    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_running.load()) return BQ05_OK;
        g_reqW = width;
        g_reqH = height;
        g_reqFps = fps;
        g_bitrate = bitrateKbps;
        g_curFps.store(fps);
        g_stopReq.store(false);
        g_frameIndex = 0;
        g_decodeMs = 0;
        g_moofSeq = 0;
        g_queue.clear();
        g_queueDepth.store(0);
    }

    g_running.store(true);
    g_worker = std::thread(WorkerProc);
    return BQ05_OK;
}

BQ05_API void WINAPI Baiqin05_StopVideo(void) {
    g_stopReq.store(true);
    g_cv.notify_all();
    if (g_worker.joinable()) g_worker.join();
    std::lock_guard<std::mutex> lk(g_mtx);
    g_queue.clear();
    g_queueDepth.store(0);
}

BQ05_API int WINAPI Baiqin05_IsRunning(void) {
    return g_running.load() ? 1 : 0;
}

BQ05_API int WINAPI Baiqin05_ReadChunk(unsigned char* buf, int bufSize,
                                       int* outSize, int* outIsKeyFrame) {
    if (outSize == NULL) return BQ05_ERR_PARAM;
    *outSize = 0;
    if (outIsKeyFrame != NULL) *outIsKeyFrame = 0;

    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_queue.empty()) {
        // 媒体分片为空: 不重复下发常驻 init 段 (init 段走 ReadInitSegment 单独补发)
        return BQ05_OK;
    }

    const Chunk& ck = g_queue.front();
    if (buf == NULL) {
        *outSize = (int)ck.data.size();
        return BQ05_OK;
    }
    if (bufSize < (int)ck.data.size()) {
        *outSize = (int)ck.data.size();
        return BQ05_ERR_PARAM;
    }
    memcpy(buf, ck.data.data(), ck.data.size());
    *outSize = (int)ck.data.size();
    if (outIsKeyFrame != NULL) *outIsKeyFrame = ck.key ? 1 : 0;
    g_queue.pop_front();
    g_queueDepth.store((long)g_queue.size());
    return BQ05_OK;
}

BQ05_API const char* WINAPI Baiqin05_GetMimeType(void) {
    return "video/mp4; codecs=\"avc1.42E01E\"";
}

BQ05_API int WINAPI Baiqin05_ReadInitSegment(unsigned char* buf, int bufSize, int* outSize) {
    if (outSize == NULL) return BQ05_ERR_PARAM;
    *outSize = 0;
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_initSegment.empty()) return BQ05_OK;
    if (buf != NULL) {
        if (bufSize < (int)g_initSegment.size()) return BQ05_ERR_PARAM;
        memcpy(buf, g_initSegment.data(), g_initSegment.size());
    }
    *outSize = (int)g_initSegment.size();
    return BQ05_OK;
}

BQ05_API int WINAPI Baiqin05_SetKeyFrameInterval(int seconds) {
    if (seconds < 1 || seconds > 30) return BQ05_ERR_PARAM;
    g_keyIntervalSec = seconds;
    return BQ05_OK;
}

BQ05_API void WINAPI Baiqin05_SetMirrorEnabled(int enable) {
    std::lock_guard<std::mutex> lk(g_mirrorMtx);
    g_mirrorEnable = enable ? 1 : 0;
}

BQ05_API void WINAPI Baiqin05_SetMirrorColor(int r, int g, int b) {
    std::lock_guard<std::mutex> lk(g_mirrorMtx);
    g_mirrorR = r < 0 ? 0 : (r > 255 ? 255 : r);
    g_mirrorG = g < 0 ? 0 : (g > 255 ? 255 : g);
    g_mirrorB = b < 0 ? 0 : (b > 255 ? 255 : b);
}

BQ05_API void WINAPI Baiqin05_AddMirrorRect(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    std::lock_guard<std::mutex> lk(g_mirrorMtx);
    for (const auto& m : g_mirrorRects) {
        if (m.x == x && m.y == y && m.w == w && m.h == h) return;
    }
    g_mirrorRects.push_back({ x, y, w, h });
    if (g_mirrorRects.size() > 16) g_mirrorRects.erase(g_mirrorRects.begin());
}

BQ05_API void WINAPI Baiqin05_ClearMirrorRects(void) {
    std::lock_guard<std::mutex> lk(g_mirrorMtx);
    g_mirrorRects.clear();
}

BQ05_API int WINAPI Baiqin05_GetVideoSize(int* outW, int* outH) {
    if (outW != NULL) *outW = g_encW;
    if (outH != NULL) *outH = g_encH;
    return BQ05_OK;
}

BQ05_API int WINAPI Baiqin05_SetFpsRange(int minFps, int maxFps) {
    if (minFps < 1 || maxFps < 1 || minFps > maxFps) return BQ05_ERR_PARAM;
    g_minFps = minFps;
    g_maxFps = maxFps;
    g_curFps.store(std::max(minFps, std::min(maxFps, g_curFps.load())));
    return BQ05_OK;
}

BQ05_API int WINAPI Baiqin05_SetBitrate(int bitrateKbps) {
    if (bitrateKbps <= 0) return BQ05_ERR_PARAM;
    g_bitrate = bitrateKbps;
    ICodecAPI* pCodec = NULL;
    if (g_enc != NULL && SUCCEEDED(g_enc->QueryInterface(__uuidof(ICodecAPI), (void**)&pCodec))) {
        VARIANT v; VariantInit(&v);
        v.vt = VT_UI4; v.ulVal = (unsigned int)bitrateKbps * 1000u;
        (void)pCodec->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
        VariantClear(&v);
        pCodec->Release();
    }
    return BQ05_OK;
}

BQ05_API void WINAPI Baiqin05_RequestKeyFrame(void) {
    g_forceKey.store(true);
}

BQ05_API int WINAPI Baiqin05_GetStats(int* outFps, int* outQueueDepth,
                                      int* outEncodeMs, int* outKeyFrames) {
    if (outFps != NULL) *outFps = g_curFps.load();
    if (outQueueDepth != NULL) *outQueueDepth = (int)g_queueDepth.load();
    if (outEncodeMs != NULL) *outEncodeMs = (int)g_encodeMs.load();
    if (outKeyFrames != NULL) *outKeyFrames = (int)g_keyFrames.load();
    return BQ05_OK;
}

BQ05_API void WINAPI Baiqin05_Release(void) {
    Baiqin05_StopVideo();
    DestroyEncoder();
    if (g_mfReady) {
        MFShutdown();
        g_mfReady = false;
    }
    if (g_comInit) { CoUninitialize(); g_comInit = false; }
    std::lock_guard<std::mutex> lk(g_mtx);
    g_initSegment.clear();
    g_sps.clear();
    g_pps.clear();
    g_haveCodec = false;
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
