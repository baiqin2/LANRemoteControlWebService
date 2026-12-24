#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <objidl.h>
#include <gdiplus.h>
#include <string>
#include <thread>
#include <vector>
#include "BaiqinSessionPopupConfig.h"
#pragma execution_character_set("utf-8")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(linker, "/subsystem:windows")

#define WM_USER_POPUP (WM_USER + 101)
#define TIMER_ANIM    3

static HMODULE g_hInst = NULL;
static HWND g_hPopup = NULL;
static ULONG_PTR g_gdiToken = 0;
static Gdiplus::Bitmap* g_k04 = NULL;
static Gdiplus::Bitmap* g_k05 = NULL;
static std::wstring g_popupText;
static int g_fade = 255;
static bool g_fading = false;
static DWORD g_mainThreadId = 0;
static UINT g_k04Frame = 0, g_k04Count = 0;
static UINT g_k05Frame = 0, g_k05Count = 0;
static std::vector<UINT> g_k04Delays, g_k05Delays;
static HANDLE g_hAppMutex = NULL;
static bool g_closeHover = false;

// ---- 运行时配置 (从INI读取，缺失则用默认值) ----
static std::wstring g_cfgFontName = BAIQIN_DEFAULT_FONT_NAME;
static int g_cfgFontSize = BAIQIN_DEFAULT_FONT_SIZE;
static int g_cfgFontWeight = BAIQIN_DEFAULT_FONT_WEIGHT;
static int g_cfgTextR = BAIQIN_DEFAULT_TEXT_R;
static int g_cfgTextG = BAIQIN_DEFAULT_TEXT_G;
static int g_cfgTextB = BAIQIN_DEFAULT_TEXT_B;
static int g_cfgRectLeft = BAIQIN_DEFAULT_RECT_LEFT;
static int g_cfgRectTop = BAIQIN_DEFAULT_RECT_TOP;
static int g_cfgRectRight = BAIQIN_DEFAULT_RECT_RIGHT;
static int g_cfgRectBottom = BAIQIN_DEFAULT_RECT_BOTTOM;
static int g_cfgScrollThreshold = BAIQIN_DEFAULT_SCROLL_THRESHOLD;
static int g_cfgScrollSpeed = BAIQIN_DEFAULT_SCROLL_SPEED;
static int g_cfgScrollLeft = BAIQIN_DEFAULT_SCROLL_LEFT;
static int g_cfgScrollRight = BAIQIN_DEFAULT_SCROLL_RIGHT;
static int g_cfgK04X = BAIQIN_DEFAULT_K04_X;
static int g_cfgK04Y = BAIQIN_DEFAULT_K04_Y;
static int g_cfgK04W = BAIQIN_DEFAULT_K04_W;
static int g_cfgK04H = BAIQIN_DEFAULT_K04_H;
static int g_cfgK05X = BAIQIN_DEFAULT_K05_X;
static int g_cfgK05Y = BAIQIN_DEFAULT_K05_Y;
static int g_cfgK05W = BAIQIN_DEFAULT_K05_W;
static int g_cfgK05H = BAIQIN_DEFAULT_K05_H;
static WCHAR g_cfgIniPath[MAX_PATH] = {0};

// ---------------------------------------------------------------------------
// 字体兜底：配置字体不存在（换电脑/精简系统未装该字体）时，
// 跟随当前 Windows 系统默认 UI 字体——当前操作系统是什么字体，显示就是什么字体
// 兜底链：配置字体 → 系统默认GUI字体(GetStockObject(DEFAULT_GUI_FONT)) → Microsoft YaHei UI
// ---------------------------------------------------------------------------
static std::wstring ResolveFontName(const wchar_t* configured) {
    // 1) 配置字体可用 → 原样使用（保持业务参数不变）
    if (configured && configured[0]) {
        Gdiplus::FontFamily ff(configured);
        if (ff.GetLastStatus() == Gdiplus::Ok) return configured;
    }
    // 2) 配置字体不存在 → 取当前系统默认 GUI 字体（跟随系统）
    //    用 GetStockObject(DEFAULT_GUI_FONT)，不依赖 _WIN32_WINNT/WINVER 版本宏，任何项目环境可编译
    HFONT hSys = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    LOGFONTW lf = { 0 };
    if (hSys && GetObjectW(hSys, sizeof(lf), &lf) && lf.lfFaceName[0])
        return std::wstring(lf.lfFaceName);
    // 3) 最终兜底：系统自带默认 UI 字体
    return L"Microsoft YaHei UI";
}

// 跑马灯运行时状态
static Gdiplus::REAL g_scrollX = 0;       // 当前文字绘制x坐标
static Gdiplus::REAL g_textWidth = 0;     // 文字实际宽度(像素)
static bool g_needScroll = false;         // 当前消息是否需要滚动

// ============================================================================
// 宿主进程检测与守护
// ============================================================================
static bool IsProcessRunningNamed(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe = { sizeof(pe) };
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

static bool IsHostProcessRunning() {
    return IsProcessRunningNamed(BAIQIN_HOST_PROCESS_NAME);
}

// ---- 全屏客户端在运行: 把消息交给它自己渲染, 本进程不弹窗(避免置顶层级冲突) ----
static bool IsBaiqin03Running() {
    return IsProcessRunningNamed(L"Baiqin03.exe");
}

static bool ForwardToBaiqin03(const char* utf8, DWORD len) {
    const wchar_t* kPipe = L"\\\\.\\pipe\\Baiqin03Popup";
    HANDLE pipe = CreateFileW(kPipe, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (WaitNamedPipeW(kPipe, 150))
            pipe = CreateFileW(kPipe, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (pipe == INVALID_HANDLE_VALUE) return false;

    DWORD wr = 0;
    BOOL ok = WriteFile(pipe, utf8, len, &wr, NULL);
    CloseHandle(pipe);
    return ok == TRUE;
}

static void HostWatchThread() {
    while (true) {
        Sleep(BAIQIN_HOST_CHECK_INTERVAL_MS);
        if (!IsHostProcessRunning()) {
            // 宿主已退出（正常退出或强杀），静默优雅退出
            ExitProcess(0);
        }
    }
}

static void GetExeDir(WCHAR* dir, int cchDir) {
    GetModuleFileNameW(NULL, dir, cchDir);
    if (wchar_t* p = wcsrchr(dir, L'\\')) p[1] = L'\0';
}

static void LoadAppConfig() {
    // 获取INI文件完整路径（与exe同目录）
    WCHAR dir[MAX_PATH] = {0};
    GetExeDir(dir, MAX_PATH);
    wsprintfW(g_cfgIniPath, L"%s%s", dir, BAIQIN_INI_FILENAME);

    // 如果INI不存在，自动创建一份默认配置
    if (GetFileAttributesW(g_cfgIniPath) == INVALID_FILE_ATTRIBUTES) {
        WritePrivateProfileStringW(L"TextStyle", L"FontName", BAIQIN_DEFAULT_FONT_NAME, g_cfgIniPath);
        WCHAR tmp[16];
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_FONT_SIZE);
        WritePrivateProfileStringW(L"TextStyle", L"FontSize", tmp, g_cfgIniPath);
        WritePrivateProfileStringW(L"TextStyle", L"FontWeight",
            BAIQIN_DEFAULT_FONT_WEIGHT == FW_BOLD ? L"bold" : L"normal", g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_TEXT_R);
        WritePrivateProfileStringW(L"TextStyle", L"TextColorR", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_TEXT_G);
        WritePrivateProfileStringW(L"TextStyle", L"TextColorG", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_TEXT_B);
        WritePrivateProfileStringW(L"TextStyle", L"TextColorB", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_RECT_LEFT);
        WritePrivateProfileStringW(L"TextLayout", L"RectLeft", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_RECT_TOP);
        WritePrivateProfileStringW(L"TextLayout", L"RectTop", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_RECT_RIGHT);
        WritePrivateProfileStringW(L"TextLayout", L"RectRight", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_RECT_BOTTOM);
        WritePrivateProfileStringW(L"TextLayout", L"RectBottom", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_SCROLL_THRESHOLD);
        WritePrivateProfileStringW(L"TextScroll", L"ScrollThreshold", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_SCROLL_SPEED);
        WritePrivateProfileStringW(L"TextScroll", L"ScrollSpeed", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_SCROLL_LEFT);
        WritePrivateProfileStringW(L"TextScroll", L"ScrollLeft", tmp, g_cfgIniPath);
        wsprintfW(tmp, L"%d", BAIQIN_DEFAULT_SCROLL_RIGHT);
        WritePrivateProfileStringW(L"TextScroll", L"ScrollRight", tmp, g_cfgIniPath);
    }

    // 读取字体名
    WCHAR buf[256] = {0};
    GetPrivateProfileStringW(L"TextStyle", L"FontName", BAIQIN_DEFAULT_FONT_NAME, buf, 256, g_cfgIniPath);
    g_cfgFontName = buf;

    // 读取字体大小
    g_cfgFontSize = GetPrivateProfileIntW(L"TextStyle", L"FontSize", BAIQIN_DEFAULT_FONT_SIZE, g_cfgIniPath);

    // 读取字体粗细
    GetPrivateProfileStringW(L"TextStyle", L"FontWeight", L"normal", buf, 256, g_cfgIniPath);
    g_cfgFontWeight = (_wcsicmp(buf, L"bold") == 0) ? FW_BOLD : FW_NORMAL;

    // 读取文字颜色
    g_cfgTextR = GetPrivateProfileIntW(L"TextStyle", L"TextColorR", BAIQIN_DEFAULT_TEXT_R, g_cfgIniPath);
    g_cfgTextG = GetPrivateProfileIntW(L"TextStyle", L"TextColorG", BAIQIN_DEFAULT_TEXT_G, g_cfgIniPath);
    g_cfgTextB = GetPrivateProfileIntW(L"TextStyle", L"TextColorB", BAIQIN_DEFAULT_TEXT_B, g_cfgIniPath);

    // 读取文字矩形
    g_cfgRectLeft = GetPrivateProfileIntW(L"TextLayout", L"RectLeft", BAIQIN_DEFAULT_RECT_LEFT, g_cfgIniPath);
    g_cfgRectTop = GetPrivateProfileIntW(L"TextLayout", L"RectTop", BAIQIN_DEFAULT_RECT_TOP, g_cfgIniPath);
    g_cfgRectRight = GetPrivateProfileIntW(L"TextLayout", L"RectRight", BAIQIN_DEFAULT_RECT_RIGHT, g_cfgIniPath);
    g_cfgRectBottom = GetPrivateProfileIntW(L"TextLayout", L"RectBottom", BAIQIN_DEFAULT_RECT_BOTTOM, g_cfgIniPath);

    // 读取跑马灯配置
    g_cfgScrollThreshold = GetPrivateProfileIntW(L"TextScroll", L"ScrollThreshold", BAIQIN_DEFAULT_SCROLL_THRESHOLD, g_cfgIniPath);
    g_cfgScrollSpeed = GetPrivateProfileIntW(L"TextScroll", L"ScrollSpeed", BAIQIN_DEFAULT_SCROLL_SPEED, g_cfgIniPath);
    g_cfgScrollLeft = GetPrivateProfileIntW(L"TextScroll", L"ScrollLeft", BAIQIN_DEFAULT_SCROLL_LEFT, g_cfgIniPath);
    g_cfgScrollRight = GetPrivateProfileIntW(L"TextScroll", L"ScrollRight", BAIQIN_DEFAULT_SCROLL_RIGHT, g_cfgIniPath);

    // 读取 k04/k05 图像坐标
    g_cfgK04X = GetPrivateProfileIntW(L"ImageLayout", L"K04X", BAIQIN_DEFAULT_K04_X, g_cfgIniPath);
    g_cfgK04Y = GetPrivateProfileIntW(L"ImageLayout", L"K04Y", BAIQIN_DEFAULT_K04_Y, g_cfgIniPath);
    g_cfgK04W = GetPrivateProfileIntW(L"ImageLayout", L"K04W", BAIQIN_DEFAULT_K04_W, g_cfgIniPath);
    g_cfgK04H = GetPrivateProfileIntW(L"ImageLayout", L"K04H", BAIQIN_DEFAULT_K04_H, g_cfgIniPath);
    g_cfgK05X = GetPrivateProfileIntW(L"ImageLayout", L"K05X", BAIQIN_DEFAULT_K05_X, g_cfgIniPath);
    g_cfgK05Y = GetPrivateProfileIntW(L"ImageLayout", L"K05Y", BAIQIN_DEFAULT_K05_Y, g_cfgIniPath);
    g_cfgK05W = GetPrivateProfileIntW(L"ImageLayout", L"K05W", BAIQIN_DEFAULT_K05_W, g_cfgIniPath);
    g_cfgK05H = GetPrivateProfileIntW(L"ImageLayout", L"K05H", BAIQIN_DEFAULT_K05_H, g_cfgIniPath);

    // ---- 自动补全INI：把所有配置项写回，旧INI缺失的参数自动补上，已有修改不覆盖 ----
    WCHAR wtmp[16];
    WritePrivateProfileStringW(L"TextStyle", L"FontName", g_cfgFontName.c_str(), g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgFontSize);
    WritePrivateProfileStringW(L"TextStyle", L"FontSize", wtmp, g_cfgIniPath);
    WritePrivateProfileStringW(L"TextStyle", L"FontWeight",
        g_cfgFontWeight == FW_BOLD ? L"bold" : L"normal", g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgTextR);
    WritePrivateProfileStringW(L"TextStyle", L"TextColorR", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgTextG);
    WritePrivateProfileStringW(L"TextStyle", L"TextColorG", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgTextB);
    WritePrivateProfileStringW(L"TextStyle", L"TextColorB", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgRectLeft);
    WritePrivateProfileStringW(L"TextLayout", L"RectLeft", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgRectTop);
    WritePrivateProfileStringW(L"TextLayout", L"RectTop", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgRectRight);
    WritePrivateProfileStringW(L"TextLayout", L"RectRight", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgRectBottom);
    WritePrivateProfileStringW(L"TextLayout", L"RectBottom", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgScrollThreshold);
    WritePrivateProfileStringW(L"TextScroll", L"ScrollThreshold", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgScrollSpeed);
    WritePrivateProfileStringW(L"TextScroll", L"ScrollSpeed", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgScrollLeft);
    WritePrivateProfileStringW(L"TextScroll", L"ScrollLeft", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgScrollRight);
    WritePrivateProfileStringW(L"TextScroll", L"ScrollRight", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK04X);
    WritePrivateProfileStringW(L"ImageLayout", L"K04X", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK04Y);
    WritePrivateProfileStringW(L"ImageLayout", L"K04Y", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK04W);
    WritePrivateProfileStringW(L"ImageLayout", L"K04W", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK04H);
    WritePrivateProfileStringW(L"ImageLayout", L"K04H", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK05X);
    WritePrivateProfileStringW(L"ImageLayout", L"K05X", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK05Y);
    WritePrivateProfileStringW(L"ImageLayout", L"K05Y", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK05W);
    WritePrivateProfileStringW(L"ImageLayout", L"K05W", wtmp, g_cfgIniPath);
    wsprintfW(wtmp, L"%d", g_cfgK05H);
    WritePrivateProfileStringW(L"ImageLayout", L"K05H", wtmp, g_cfgIniPath);
}

static void EnsureResourcesReleased() {
    WCHAR dir[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (wchar_t* p = wcsrchr(dir, L'\\')) p[1] = L'\0';
    WCHAR p4[MAX_PATH], p5[MAX_PATH], lib[MAX_PATH];
    wsprintfW(p4, L"%s%s", dir, BAIQIN_POPUP_K04_GIF);
    wsprintfW(p5, L"%s%s", dir, BAIQIN_POPUP_K05_GIF);
    bool needRelease = (GetFileAttributesW(p4) == INVALID_FILE_ATTRIBUTES)
                    || (GetFileAttributesW(p5) == INVALID_FILE_ATTRIBUTES);
    if (needRelease) {
        wsprintfW(lib, L"%sBaiqinDynamicImageLibrary.exe", dir);
        if (GetFileAttributesW(lib) != INVALID_FILE_ATTRIBUTES) {
            STARTUPINFOW si = {sizeof(si)}; PROCESS_INFORMATION pi = {0};
            if (CreateProcessW(lib, NULL, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
                WaitForSingleObject(pi.hProcess, 10000);
                CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            }
        }
    }
}

static void LoadGifAnimated(Gdiplus::Bitmap* bmp, UINT& frameCount, std::vector<UINT>& delays) {
    if (!bmp) { frameCount = 0; delays.clear(); return; }
    UINT dimCount = bmp->GetFrameDimensionsCount();
    if (dimCount == 0) { frameCount = 1; delays.push_back(100); return; }
    GUID dim;
    bmp->GetFrameDimensionsList(&dim, dimCount);
    UINT count = bmp->GetFrameCount(&dim);
    frameCount = count;
    delays.clear();
    for (UINT i = 0; i < count; ++i) delays.push_back(100);
}

static void LoadGifs() {
    EnsureResourcesReleased();
    WCHAR dir[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (wchar_t* p = wcsrchr(dir, L'\\')) p[1] = L'\0';
    WCHAR p4[MAX_PATH], p5[MAX_PATH];
    wsprintfW(p4, L"%s%s", dir, BAIQIN_POPUP_K04_GIF);
    wsprintfW(p5, L"%s%s", dir, BAIQIN_POPUP_K05_GIF);
    g_k04 = Gdiplus::Bitmap::FromFile(p4, FALSE);
    g_k05 = Gdiplus::Bitmap::FromFile(p5, FALSE);
    LoadGifAnimated(g_k04, g_k04Count, g_k04Delays);
    LoadGifAnimated(g_k05, g_k05Count, g_k05Delays);
}

// 气泡右上角的关闭按钮: 右边缘对齐 k05 气泡右边缘, 上沿探出气泡顶部
static Gdiplus::Rect PopupCloseBtnRect() {
    int x = g_cfgK05X + g_cfgK05W - BAIQIN_POPUP_CLOSE_BTN_SIZE;
    int y = g_cfgK05Y - BAIQIN_POPUP_CLOSE_BTN_SIZE / 2;
    return Gdiplus::Rect(x, y, BAIQIN_POPUP_CLOSE_BTN_SIZE, BAIQIN_POPUP_CLOSE_BTN_SIZE);
}

static bool PtInPopupCloseBtn(int x, int y) {
    Gdiplus::Rect rc = PopupCloseBtnRect();
    return x >= rc.X && x < rc.X + rc.Width && y >= rc.Y && y < rc.Y + rc.Height;
}

static void ClosePopupWindow(HWND h) {
    ShowWindow(h, SW_HIDE);   // 只隐藏窗口, 不退出进程
    g_fading = false;
    g_fade = 255;
    g_closeHover = false;
}

static void RenderPopup() {
    HDC screen = GetDC(NULL);
    RECT rc; GetClientRect(g_hPopup, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, W, H);
    HGDIOBJ old = SelectObject(mem, bmp);
    Gdiplus::Graphics g(mem);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));
    GUID dim;
    if (g_k04 && g_k04Count > 1) {
        g_k04->GetFrameDimensionsList(&dim, 1);
        g_k04->SelectActiveFrame(&dim, g_k04Frame);
    }
    if (g_k04) g.DrawImage(g_k04, g_cfgK04X, g_cfgK04Y, g_cfgK04W, g_cfgK04H);
    if (g_k05 && g_k05Count > 1) {
        g_k05->GetFrameDimensionsList(&dim, 1);
        g_k05->SelectActiveFrame(&dim, g_k05Frame);
    }
    if (g_k05) g.DrawImage(g_k05, g_cfgK05X, g_cfgK05Y, g_cfgK05W, g_cfgK05H);
    // 用 GDI+ 绘制文字（确保 alpha 通道正确写入，避免透明）
    {
        // 字体兜底：KaiTi 等配置字体缺失时自动跟随当前 Windows 系统字体
        Gdiplus::FontFamily fontFamily(ResolveFontName(g_cfgFontName.c_str()).c_str());
        Gdiplus::Font gdiFont(&fontFamily, (Gdiplus::REAL)g_cfgFontSize,
            g_cfgFontWeight == FW_BOLD ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
            Gdiplus::UnitPixel);
        Gdiplus::SolidBrush brush(Gdiplus::Color(255,
            (BYTE)g_cfgTextR, (BYTE)g_cfgTextG, (BYTE)g_cfgTextB));

        Gdiplus::RectF layoutRect(
            (Gdiplus::REAL)g_cfgRectLeft,
            (Gdiplus::REAL)g_cfgRectTop,
            (Gdiplus::REAL)(g_cfgRectRight - g_cfgRectLeft),
            (Gdiplus::REAL)(g_cfgRectBottom - g_cfgRectTop));

        // 测量文字实际宽度
        Gdiplus::RectF textBound;
        g.MeasureString(g_popupText.c_str(), -1, &gdiFont,
            Gdiplus::PointF(0, 0), &textBound);
        g_textWidth = textBound.Width;

        // 滚动区域宽度（直接由 ScrollLeft/Right 配置）
        Gdiplus::REAL scrollAreaWidth = (Gdiplus::REAL)(g_cfgScrollRight - g_cfgScrollLeft);

        // 判断是否需要跑马灯：字数超阈值 且 文字比滚动区域宽
        g_needScroll = (g_popupText.size() > (size_t)g_cfgScrollThreshold)
                    && (g_textWidth > scrollAreaWidth);

        if (g_needScroll) {
            // 跑马灯模式：裁剪到滚动边界框，文字从右往左滚动
            Gdiplus::RectF scrollClip(
                (Gdiplus::REAL)g_cfgScrollLeft,
                layoutRect.Y,
                scrollAreaWidth,
                layoutRect.Height);
            g.SetClip(scrollClip);
            Gdiplus::StringFormat scrollFormat;
            scrollFormat.SetAlignment(Gdiplus::StringAlignmentNear);
            scrollFormat.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::RectF textRect(
                g_scrollX,
                layoutRect.Y,
                g_textWidth,
                layoutRect.Height);
            g.DrawString(g_popupText.c_str(), -1, &gdiFont, textRect, &scrollFormat, &brush);
            g.ResetClip();
        } else {
            // 普通模式：居中静态显示
            Gdiplus::StringFormat centerFormat;
            centerFormat.SetAlignment(Gdiplus::StringAlignmentCenter);
            centerFormat.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            g.DrawString(g_popupText.c_str(), -1, &gdiFont, layoutRect, &centerFormat, &brush);
        }
    }
    // 气泡左上角 ❌ 关闭按钮(每帧重绘, 避免被 GIF 动画覆盖)
    {
        Gdiplus::Rect rc = PopupCloseBtnRect();
        Gdiplus::Color bg = g_closeHover
            ? Gdiplus::Color(255, 255, 96, 96)
            : Gdiplus::Color(255, 219, 55, 55);
        Gdiplus::SolidBrush bgBrush(bg);
        g.FillEllipse(&bgBrush, (Gdiplus::REAL)rc.X, (Gdiplus::REAL)rc.Y,
                      (Gdiplus::REAL)rc.Width, (Gdiplus::REAL)rc.Height);
        Gdiplus::Pen border(Gdiplus::Color(255, 150, 24, 24), 1.5f);
        g.DrawEllipse(&border, (Gdiplus::REAL)rc.X, (Gdiplus::REAL)rc.Y,
                      (Gdiplus::REAL)rc.Width, (Gdiplus::REAL)rc.Height);
        Gdiplus::Pen xPen(Gdiplus::Color(255, 255, 255, 255), 3.0f);
        int pad = 7;
        g.DrawLine(&xPen, (Gdiplus::REAL)(rc.X + pad), (Gdiplus::REAL)(rc.Y + pad),
                   (Gdiplus::REAL)(rc.X + rc.Width - pad), (Gdiplus::REAL)(rc.Y + rc.Height - pad));
        g.DrawLine(&xPen, (Gdiplus::REAL)(rc.X + rc.Width - pad), (Gdiplus::REAL)(rc.Y + pad),
                   (Gdiplus::REAL)(rc.X + pad), (Gdiplus::REAL)(rc.Y + rc.Height - pad));
    }
    POINT ptSrc = {0,0}; SIZE sz = {W, H}; POINT ptDst;
    RECT wr; GetWindowRect(g_hPopup, &wr);
    ptDst.x = wr.left; ptDst.y = wr.top;
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, (BYTE)g_fade, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_hPopup, screen, &ptDst, &sz, mem, &ptSrc, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteObject(bmp); DeleteDC(mem); ReleaseDC(NULL, screen);
}

static LRESULT CALLBACK PopupWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_TIMER:
        if (w == 1) {
            if (g_fading) {
                g_fade -= 15;
                if (g_fade <= 0) {
                    g_fade = 0; KillTimer(h, 1);
                    ShowWindow(h, SW_HIDE);
                    g_fading = false; g_fade = 255;
                }
                RenderPopup();
            }
        } else if (w == 2) {
            g_fading = true;
        } else if (w == TIMER_ANIM) {
            g_k04Frame = (g_k04Frame + 1) % g_k04Count;
            g_k05Frame = (g_k05Frame + 1) % g_k05Count;
            // 更新跑马灯滚动位置
            if (g_needScroll) {
                g_scrollX -= (Gdiplus::REAL)g_cfgScrollSpeed;
                // 文字完全滚出左边边界后，从右边边界位置重新开始
                if (g_scrollX + g_textWidth < (Gdiplus::REAL)g_cfgScrollLeft) {
                    g_scrollX = (Gdiplus::REAL)g_cfgScrollRight;
                }
            }
            if (IsWindowVisible(h)) RenderPopup();
        }
        return 0;
    case WM_CLOSE:
        ClosePopupWindow(h);
        return 0;
    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(h, &pt);
        return PtInPopupCloseBtn(pt.x, pt.y) ? HTCLIENT : HTCAPTION;
    }
    case WM_LBUTTONDOWN: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (PtInPopupCloseBtn(pt.x, pt.y)) ClosePopupWindow(h);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        bool hov = PtInPopupCloseBtn(pt.x, pt.y);
        if (hov != g_closeHover) {
            g_closeHover = hov;
            if (IsWindowVisible(h)) RenderPopup();
        }
        return 0;
    }
    case WM_SETCURSOR: {
        POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
        if (PtInPopupCloseBtn(pt.x, pt.y)) {
            SetCursor(LoadCursorW(NULL, IDC_HAND));
            return TRUE;
        }
        break;
    }
    case WM_DESTROY: KillTimer(h, 1); KillTimer(h, 2); KillTimer(h, TIMER_ANIM); return 0;
    }
    return DefWindowProc(h, m, w, l);
}

static void ShowPopup(const std::wstring& text) {
    g_popupText = text;
    g_fading = false; g_fade = 255;
    g_closeHover = false;
    g_k04Frame = 0; g_k05Frame = 0;
    // 重置跑马灯位置：从右边边界处开始
    g_scrollX = (Gdiplus::REAL)g_cfgScrollRight;
    g_needScroll = false;
    if (!g_hPopup) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = PopupWndProc;
        wc.hInstance = g_hInst;
        wc.lpszClassName = L"BaiqinPopupCls";
        RegisterClassExW(&wc);
        int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
        g_hPopup = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"BaiqinPopupCls", L"通知", WS_POPUP,
            (sx - BAIQIN_POPUP_W) / 2, (sy - BAIQIN_POPUP_H) / 2,
            BAIQIN_POPUP_W, BAIQIN_POPUP_H,
            NULL, NULL, g_hInst, NULL);
    } else {
        int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
        SetWindowPos(g_hPopup, HWND_TOPMOST,
            (sx - BAIQIN_POPUP_W) / 2, (sy - BAIQIN_POPUP_H) / 2, 0, 0,
            SWP_NOSIZE | SWP_NOACTIVATE);
    }
    RenderPopup();
    ShowWindow(g_hPopup, SW_SHOWNOACTIVATE);
    KillTimer(g_hPopup, 1); KillTimer(g_hPopup, 2); KillTimer(g_hPopup, TIMER_ANIM);
    SetTimer(g_hPopup, 1, 30, NULL);
    // SetTimer(g_hPopup, 2, BAIQIN_POPUP_DISPLAY_MS, NULL);  // 不再自动淡出
    SetTimer(g_hPopup, TIMER_ANIM, 100, NULL);
}

static void PipeServer() {
    while (true) {
        HANDLE pipe = CreateNamedPipeW(BAIQIN_PIPE_NAME,
            PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            1, 8192, 8192, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE) return;
        BOOL ok = ConnectNamedPipe(pipe, NULL) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (ok) {
            char buf[4096] = {0};
            DWORD rd = 0;
            if (ReadFile(pipe, buf, sizeof(buf)-1, &rd, NULL) && rd > 0) {
                buf[rd] = 0;
                // 03 在运行: 转发给 03 自己画, 本进程不弹窗(否则窗口会被全屏置顶盖住)
                if (IsBaiqin03Running() && ForwardToBaiqin03(buf, rd)) {
                    DisconnectNamedPipe(pipe);
                    CloseHandle(pipe);
                    continue;
                }
                int wlen = MultiByteToWideChar(CP_UTF8, 0, buf, (int)rd, NULL, 0);
                std::wstring* pw = new std::wstring(wlen, 0);
                MultiByteToWideChar(CP_UTF8, 0, buf, (int)rd, &(*pw)[0], wlen);
                PostThreadMessageW(g_mainThreadId, WM_USER_POPUP, 0, (LPARAM)pw);
            }
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }
}

#pragma warning(disable: 28251)
int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
                     _In_opt_ HINSTANCE hPrevInstance,
                     _In_ LPWSTR    lpCmdLine,
                     _In_ int       nCmdShow) {
    // ---- 1. 防重复启动互斥体 (系统命名对象，不落地文件) ----
    g_hAppMutex = CreateMutexW(NULL, FALSE, BAIQIN_APP_MUTEX_NAME);
    if (g_hAppMutex == NULL || GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已有实例在运行，静默退出
        if (g_hAppMutex) { CloseHandle(g_hAppMutex); g_hAppMutex = NULL; }
        return 0;
    }

    // ---- 2. 启动时检测宿主进程，未运行则静默退出 ----
    if (!IsHostProcessRunning()) {
        CloseHandle(g_hAppMutex); g_hAppMutex = NULL;
        return 0;
    }

    g_hInst = hInstance;
    g_mainThreadId = GetCurrentThreadId();
    LoadAppConfig();
    Gdiplus::GdiplusStartupInput in;
    Gdiplus::GdiplusStartup(&g_gdiToken, &in, NULL);
    LoadGifs();
    std::thread(PipeServer).detach();

    // ---- 3. 启动宿主守护线程，每 4.23 秒检测一次 ----
    std::thread(HostWatchThread).detach();

    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (msg.message == WM_USER_POPUP) {
            std::wstring* pw = (std::wstring*)msg.lParam;
            if (pw) { ShowPopup(*pw); delete pw; }
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    Gdiplus::GdiplusShutdown(g_gdiToken);

    // 释放互斥体
    if (g_hAppMutex) { CloseHandle(g_hAppMutex); g_hAppMutex = NULL; }
    return 0;
}
