// ============================================================================
// BaiqinSessionPopup2.cpp
// 柏钦会话弹窗配置工具 (BaiqinSessionPopup2.exe)
// ----------------------------------------------------------------------------
// - 独立运行，不依赖 LANRemoteControlWebService.exe，不提供 Web 服务
// - 不启动 BaiqinSessionPopup.exe，预览由本程序自身分层窗口渲染
// - 纯 Win32 标准窗口边框（轻量化，无 MFC），窗口内部完全自绘(GDI+/GDI 双缓冲)
// - 不使用 Win32 原生控件(EDITTEXT/BUTTON 等)，不使用第三方 UI 库
// - 浅色美化风格，横向 1080x780 布局
// - 编译: VS2022, x64 Release(兼容 Win32), UTF-8 BOM, 无需 MFC(仅链接 gdiplus.lib)
// ============================================================================
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
// 注意: 不使用 WIN32_LEAN_AND_MEAN —— 该宏会精简 windows.h 的 OLE/GUID 基础头，
// 而真实 Windows SDK 的 <gdiplus.h> 依赖这些类型(GUID/ARGB/Color/FillMode 等)，
// 精简后会导致 gdiplusflat.h/gdiplusenums.h 内部 E0020 未定义标识符(2185 个连锁错误)。
#define _CRT_SECURE_NO_WARNINGS
// (纯 Win32 轻量化：无 MFC 头文件/库/入口依赖，仅需 gdiplus.lib；原静态 MFC 链接方案已整体移除)

#include <windows.h>
#include <objbase.h>      // GUID/HRESULT 基础(GDI+ 头强依赖, 显式包含确保解析完整)
#include <gdiplus.h>
#include <string>
#include <vector>
#include <cwchar>
#include <cstring>
#include <cstdlib>
#include "BaiqinSessionPopup2.h"
// 宏兜底：预览文字相关宏若 .h 缺失（IntelliSense 缓存过期/混合版本场景）则本地补全
#ifndef BAIQIN_CFG2_SEC_PREVIEW
#define BAIQIN_CFG2_SEC_PREVIEW     L"Preview"
#endif
#ifndef BAIQIN_CFG2_PREVIEW_KEY
#define BAIQIN_CFG2_PREVIEW_KEY     L"Text"
#endif
#ifndef BAIQIN_CFG2_PREVIEW_GAP
#define BAIQIN_CFG2_PREVIEW_GAP     12
#endif
#pragma execution_character_set("utf-8")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(linker, "/subsystem:windows")
// 轻量化：纯 Win32 窗口，无 MFC 依赖；入口为标准 wWinMain

using std::wstring;
using std::vector;

// ============================================================================
// 全局状态
// ============================================================================
static HINSTANCE g_hInst = NULL;
static ULONG_PTR g_gdiToken = 0;
static HWND g_hMainWnd = NULL;   // 主窗口句柄(纯 Win32)

// ---- 字段定义: INI 节 / 键 / 标签 / 类型 / 默认值 ----
enum FieldType { FT_TEXT, FT_INT };

struct FieldDef {
    const wchar_t* section;
    const wchar_t* key;
    const wchar_t* label;
    FieldType      type;
    const wchar_t* def;
};

enum FieldIdx {
    FI_FONT_NAME = 0, FI_FONT_SIZE, FI_FONT_WEIGHT, FI_TEXT_R, FI_TEXT_G, FI_TEXT_B,
    FI_RECT_LEFT, FI_RECT_TOP, FI_RECT_RIGHT, FI_RECT_BOTTOM,
    FI_SCROLL_THRESHOLD, FI_SCROLL_SPEED, FI_SCROLL_LEFT, FI_SCROLL_RIGHT,
    FI_K04_X, FI_K04_Y, FI_K04_W, FI_K04_H,
    FI_K05_X, FI_K05_Y, FI_K05_W, FI_K05_H,
    FI_COUNT
};

static const FieldDef g_fieldDefs[] = {
    { BAIQIN_CFG2_SEC_TEXTSTYLE,   L"FontName",       L"字体",     FT_TEXT, BAIQIN_CFG2_DEF_FONT_NAME },
    { BAIQIN_CFG2_SEC_TEXTSTYLE,   L"FontSize",       L"字号",     FT_INT,  L"22" },
    { BAIQIN_CFG2_SEC_TEXTSTYLE,   L"FontWeight",     L"粗细",     FT_TEXT, BAIQIN_CFG2_DEF_FONT_WEIGHT },
    { BAIQIN_CFG2_SEC_TEXTSTYLE,   L"TextColorR",     L"R",        FT_INT,  L"0" },
    { BAIQIN_CFG2_SEC_TEXTSTYLE,   L"TextColorG",     L"G",        FT_INT,  L"0" },
    { BAIQIN_CFG2_SEC_TEXTSTYLE,   L"TextColorB",     L"B",        FT_INT,  L"0" },

    { BAIQIN_CFG2_SEC_TEXTLAYOUT,  L"RectLeft",       L"Left",     FT_INT,  L"195" },
    { BAIQIN_CFG2_SEC_TEXTLAYOUT,  L"RectTop",        L"Top",      FT_INT,  L"50" },
    { BAIQIN_CFG2_SEC_TEXTLAYOUT,  L"RectRight",      L"Right",    FT_INT,  L"460" },
    { BAIQIN_CFG2_SEC_TEXTLAYOUT,  L"RectBottom",     L"Bottom",   FT_INT,  L"155" },

    { BAIQIN_CFG2_SEC_TEXTSCROLL,  L"ScrollThreshold",L"触发字数", FT_INT,  L"10" },
    { BAIQIN_CFG2_SEC_TEXTSCROLL,  L"ScrollSpeed",    L"速度",     FT_INT,  L"2" },
    { BAIQIN_CFG2_SEC_TEXTSCROLL,  L"ScrollLeft",     L"滚动左",   FT_INT,  L"210" },
    { BAIQIN_CFG2_SEC_TEXTSCROLL,  L"ScrollRight",    L"滚动右",   FT_INT,  L"445" },

    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K04X",           L"X",        FT_INT,  L"0" },
    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K04Y",           L"Y",        FT_INT,  L"10" },
    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K04W",           L"宽",       FT_INT,  L"180" },
    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K04H",           L"高",       FT_INT,  L"180" },
    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K05X",           L"X",        FT_INT,  L"180" },
    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K05Y",           L"Y",        FT_INT,  L"30" },
    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K05W",           L"宽",       FT_INT,  L"290" },
    { BAIQIN_CFG2_SEC_IMAGELAYOUT, L"K05H",           L"高",       FT_INT,  L"140" },
};
static const int g_fieldCount = (int)(sizeof(g_fieldDefs) / sizeof(g_fieldDefs[0]));
static_assert(g_fieldCount == FI_COUNT, "field table must match FieldIdx");

static vector<wstring> g_values;              // 当前编辑值
static int g_focus = -1;                      // 聚焦输入框索引(>=0=字段; -1=无; -2=预览文字输入框)
#define FOCUS_PVINPUT (-2)                    // 预览文字输入框焦点哨兵
static wstring g_pvEditText = BAIQIN_CFG2_PREVIEW_TEXT;  // 预览文字(仅写 Temp.ini, 不写 Config.ini)
static RECT g_pvInputRc = { 0, 0, 0, 0 };     // 预览文字输入框矩形
static bool g_caretOn = false;                // 光标闪烁状态
static wstring g_toast;                       // Toast 文本
static ULONGLONG g_toastTick = 0;             // Toast 显示时刻

// ---- 布局 ----
struct SlotRect { int field; RECT rc; };
struct CardRect { RECT rc = { 0, 0, 0, 0 }; const wchar_t* title = NULL; vector<SlotRect> slots; };
static vector<CardRect> g_cards;
static RECT g_actionsPanel = { 0, 0, 0, 0 };
static RECT g_btnEye = { 0, 0, 0, 0 };
static RECT g_btnSave = { 0, 0, 0, 0 };
static int g_clientW = BAIQIN_CFG2_WIN_W, g_clientH = BAIQIN_CFG2_WIN_H; // 客户区动态尺寸(缩放自适应)

enum BtnKind { BTN_NONE = -1, BTN_EYE = 0, BTN_SAVE };
static BtnKind g_hoverBtn = BTN_NONE;
static BtnKind g_pressedBtn = BTN_NONE;
static int g_selStart = -1, g_selEnd = -1;   // 输入框选区(字段级, -1=无选区)
static int g_caretPos = -1;                  // 光标插入位置(字符索引, -1=末尾)
static bool g_selecting = false;             // 拖动选择中
static int g_selAnchor = 0;                  // 拖动选择锚点
static Gdiplus::Font* g_pUiFont = NULL;      // 交互测量字体(PaintAll 首绘时创建)
static FLOAT g_dpiScale = 1.0f;               // 当前 DPI 缩放系数（96dpi=1.0）
static int  SC(int v)    { return (int)(v * g_dpiScale); }          // 布局尺寸按 DPI 缩放
static Gdiplus::REAL SCF(Gdiplus::REAL v) { return v * g_dpiScale; } // 字号按 DPI 缩放

// DPI 缩放系数刷新：GetDpiForWindow(动态加载) → GetDeviceCaps 兜底
static void UpdateDpiScale() {
    UINT dpi = 0;
    if (g_hMainWnd) {
        typedef UINT(*GetDpiFn)(HWND);  // 调用约定随平台（x64 无差异）
        HMODULE hU = ::GetModuleHandleW(L"user32.dll");
        GetDpiFn pFn = hU ? (GetDpiFn)::GetProcAddress(hU, "GetDpiForWindow") : NULL;
        if (pFn) dpi = pFn(g_hMainWnd);
    }
    if (dpi == 0) {
        HDC hdc = ::GetDC(NULL);
        dpi = (UINT)::GetDeviceCaps(hdc, LOGPIXELSX);
        ::ReleaseDC(NULL, hdc);
    }
    g_dpiScale = (dpi ? (FLOAT)dpi : 96.0f) / 96.0f;
}

// ---- 预览分层窗口 ----
static HWND g_previewHwnd = NULL;
static Gdiplus::Bitmap* g_pvK04 = NULL;
static Gdiplus::Bitmap* g_pvK05 = NULL;
static UINT g_pvFrame4 = 0, g_pvCount4 = 0;
static UINT g_pvFrame5 = 0, g_pvCount5 = 0;
static vector<UINT> g_pvDelays4, g_pvDelays5;
static wstring g_pvText;
static Gdiplus::REAL g_pvScrollX = 0, g_pvTextW = 0;
static bool g_pvNeedScroll = false;
static bool g_pvShown = false;    // 预览窗口可见标志(👁切换用)
static bool g_pvDrag = false;
static POINT g_pvDragScreen = { 0, 0 };
static int g_pvDragWinL = 0, g_pvDragWinT = 0;

// ============================================================================
// 工具函数
// ============================================================================
static bool InRect(const RECT& r, const POINT& p) {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

// 圆形按钮命中：中心距 ≤ 半径+容差（边缘也可点击，消除"点到圆边缘无反应"）
static bool HitCircle(const RECT& r, const POINT& p, int tol) {
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    int dx = p.x - cx, dy = p.y - cy;
    int rad = (r.right - r.left) / 2 + tol;
    return (dx * dx + dy * dy) <= (rad * rad);
}

// ---------------------------------------------------------------------------
// 字体兜底：配置字体不存在（换电脑/精简系统未装该字体）时，
// 跟随当前 Windows 系统默认 GUI 字体——当前操作系统是什么字体，显示就是什么字体
// 兜底链：配置字体 → 系统默认GUI字体(GetStockObject(DEFAULT_GUI_FONT)) → Microsoft YaHei UI
// ---------------------------------------------------------------------------
static wstring ResolveFontName(const wchar_t* configured) {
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
        return wstring(lf.lfFaceName);
    // 3) 最终兜底：系统自带默认 UI 字体
    return L"Microsoft YaHei UI";
}

static bool WideEqualNoCase(const wstring& a, const wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = a[i], cb = b[i];
        if (ca >= L'A' && ca <= L'Z') ca += 32;
        if (cb >= L'A' && cb <= L'Z') cb += 32;
        if (ca != cb) return false;
    }
    return true;
}

static bool IsIntString(const wstring& s) {
    if (s.empty()) return false;
    size_t i = 0;
    if (s[0] == L'-' || s[0] == L'+') i = 1;
    if (i >= s.size()) return false;
    for (; i < s.size(); ++i)
        if (s[i] < L'0' || s[i] > L'9') return false;
    return true;
}

static int FInt(int idx) {
    if (idx < 0 || idx >= g_fieldCount) return 0;
    long v = wcstol(g_values[idx].c_str(), NULL, 10);
    return (int)v;
}

static const wstring& FStr(int idx) { return g_values[idx]; }

static void GetExeDirW(WCHAR* dir, int cch) {
    DWORD n = GetModuleFileNameW(NULL, dir, (DWORD)cch);
    WCHAR* p = wcsrchr(dir, L'\\');
    if (p) { p[1] = L'\0'; }                       // 正常：截到 exe 目录（含末尾反斜杠）
    else if (n == 0 || n >= (DWORD)(cch - 1)) {    // 失败/路径过长：兜底当前工作目录
        dir[0] = L'.'; dir[1] = L'\\'; dir[2] = L'\0';
    }
}

static void MakeIniPath(WCHAR* out, int cch, const wchar_t* iniName) {
    WCHAR dir[MAX_PATH] = { 0 };
    GetExeDirW(dir, MAX_PATH);
    swprintf(out, cch, L"%s%s", dir, iniName);
}

static void InitFieldValues() {
    g_values.clear();
    for (int i = 0; i < g_fieldCount; ++i) g_values.push_back(g_fieldDefs[i].def);
}

static void LoadFieldsFromIni(const wchar_t* iniName) {
    WCHAR path[MAX_PATH] = { 0 };
    MakeIniPath(path, MAX_PATH, iniName);
    for (int i = 0; i < g_fieldCount; ++i) {
        const FieldDef& fd = g_fieldDefs[i];
        if (fd.type == FT_INT) {
            int defv = (int)wcstol(fd.def, NULL, 10);
            int v = GetPrivateProfileIntW(fd.section, fd.key, defv, path);
            WCHAR tmp[32];
            swprintf(tmp, 32, L"%d", v);
            g_values[i] = tmp;
        } else {
            WCHAR buf[512] = { 0 };
            DWORD n = GetPrivateProfileStringW(fd.section, fd.key, fd.def, buf, 512, path);
            g_values[i] = (n > 0) ? buf : fd.def;
        }
    }
}

static bool WriteFieldsToIni(const wchar_t* iniName) {
    WCHAR path[MAX_PATH] = { 0 };
    MakeIniPath(path, MAX_PATH, iniName);
    bool ok = true;
    for (int i = 0; i < g_fieldCount; ++i) {
        const FieldDef& fd = g_fieldDefs[i];
        if (!WritePrivateProfileStringW(fd.section, fd.key, g_values[i].c_str(), path)) ok = false;
    }
    return ok;
}

// 预览文字仅写指定 ini（调用方仅传 Temp.ini；Config.ini 永不包含预览文字）
static bool WritePreviewTextToIni(const wchar_t* iniName) {
    WCHAR path[MAX_PATH] = { 0 };
    MakeIniPath(path, MAX_PATH, iniName);
    return WritePrivateProfileStringW(BAIQIN_CFG2_SEC_PREVIEW, BAIQIN_CFG2_PREVIEW_KEY,
        g_pvEditText.c_str(), path) != FALSE;
}

// 预览文字从 Temp.ini 恢复（仅预览参数；无则用默认预览文字）
static void LoadPreviewTextFromTemp() {
    WCHAR path[MAX_PATH] = { 0 };
    MakeIniPath(path, MAX_PATH, BAIQIN_CFG2_INI_TEMP);
    WCHAR buf[512] = { 0 };
    DWORD n = GetPrivateProfileStringW(BAIQIN_CFG2_SEC_PREVIEW, BAIQIN_CFG2_PREVIEW_KEY,
        BAIQIN_CFG2_PREVIEW_TEXT, buf, 512, path);
    g_pvEditText = (n > 0) ? buf : BAIQIN_CFG2_PREVIEW_TEXT;
}

// ============================================================================
// 布局计算（窗口客户区固定 1080x480，仅计算一次）
// ============================================================================
static const wchar_t* g_cardTitles[5] = {
    L"文字样式 TextStyle",
    L"文字布局 TextLayout",
    L"跑马灯 TextScroll",
    L"k04 角色 ImageLayout",
    L"k05 气泡 ImageLayout",
};
static const int g_cardStart[5] = { 0, 6, 10, 14, 18 };
static const int g_cardEnd[5]   = { 6, 10, 14, 18, 22 };

static bool IsRgbField(int i) { return i >= FI_TEXT_R && i <= FI_TEXT_B; }

static void LayoutCardSlots(CardRect& card, int start, int end, bool mergeLast3) {
    card.slots.clear();
    int n = end - start;
    int rows = mergeLast3 ? (n - 2) : n;
    int contentTop = card.rc.top + SC(BAIQIN_CFG2_CARD_PAD) + SC(24); // 内边距 + 标题 + 间距（随DPI）
    int contentH = card.rc.bottom - contentTop - SC(BAIQIN_CFG2_CARD_PAD);
    if (rows <= 0 || contentH <= 0) return;
    int rowH = contentH / rows;
    int fi = start;
    for (int r = 0; r < rows; ++r) {
        int y = contentTop + r * rowH;
        int ih = rowH - 6;
        if (ih > SC(BAIQIN_CFG2_INPUT_H)) ih = SC(BAIQIN_CFG2_INPUT_H);
        if (ih < SC(14)) ih = SC(14);
        int iy = y + (rowH - ih) / 2;
        if (mergeLast3 && r == rows - 1) {
            // 颜色 R/G/B 三个输入框并排一行
            int lw = SC(24), gap = SC(6);
            int avail = (card.rc.right - card.rc.left) - 2 * SC(BAIQIN_CFG2_CARD_PAD) - 3 * lw - 2 * gap;
            int iw = avail / 3;
            if (iw < SC(20)) iw = SC(20);
            int x = card.rc.left + SC(BAIQIN_CFG2_CARD_PAD);
            for (int k = 0; k < 3; ++k, ++fi) {
                SlotRect s = {};
                s.field = fi;
                s.rc.left = x + lw + gap;
                s.rc.top = iy;
                s.rc.right = s.rc.left + iw;
                s.rc.bottom = iy + ih;
                card.slots.push_back(s);
                x += lw + gap + iw;
            }
        } else {
            int iw = (card.rc.right - card.rc.left) - 2 * SC(BAIQIN_CFG2_CARD_PAD) - SC(BAIQIN_CFG2_LABEL_W) - SC(8);
            if (iw < SC(20)) iw = SC(20);
            SlotRect s = {};
            s.field = fi++;
            s.rc.left = card.rc.left + SC(BAIQIN_CFG2_CARD_PAD) + SC(BAIQIN_CFG2_LABEL_W) + SC(8);
            s.rc.top = iy;
            s.rc.right = s.rc.left + iw;
            s.rc.bottom = iy + ih;
            card.slots.push_back(s);
        }
    }
}

static void LayoutAll() {
    int W = g_clientW, H = g_clientH;
    int bodyTop = 0;  // 无自绘标题条：内容从客户区顶部开始(标题栏由系统绘制)
    int bodyH = H - SC(BAIQIN_CFG2_STATUSBAR_H);

    // 右侧圆形按钮面板（全部尺寸随 DPI 缩放）
    g_actionsPanel.left   = W - SC(BAIQIN_CFG2_ACTIONS_W) - SC(BAIQIN_CFG2_PAD);
    g_actionsPanel.top    = bodyTop + SC(BAIQIN_CFG2_PAD);
    g_actionsPanel.right  = W - SC(BAIQIN_CFG2_PAD);
    g_actionsPanel.bottom = bodyTop + bodyH - SC(BAIQIN_CFG2_PAD);

    int cx0 = (g_actionsPanel.left + g_actionsPanel.right) / 2 - SC(BAIQIN_CFG2_BTN_D) / 2;
    int cy0 = (g_actionsPanel.top + g_actionsPanel.bottom) / 2 - SC(BAIQIN_CFG2_BTN_D) - SC(BAIQIN_CFG2_BTN_GAP) / 2;
    g_btnEye.left   = cx0; g_btnEye.top    = cy0;
    g_btnEye.right  = cx0 + SC(BAIQIN_CFG2_BTN_D); g_btnEye.bottom = cy0 + SC(BAIQIN_CFG2_BTN_D);
    g_btnSave.left  = cx0; g_btnSave.top   = cy0 + SC(BAIQIN_CFG2_BTN_D) + SC(BAIQIN_CFG2_BTN_GAP);
    g_btnSave.right = cx0 + SC(BAIQIN_CFG2_BTN_D); g_btnSave.bottom = cy0 + SC(BAIQIN_CFG2_BTN_D) + SC(BAIQIN_CFG2_BTN_GAP);


    // 左侧 5 卡片 2 列 x 3 行
    int aL = SC(BAIQIN_CFG2_PAD);
    int aT = bodyTop + SC(BAIQIN_CFG2_PAD);
    int aR = g_actionsPanel.left - SC(BAIQIN_CFG2_PAD);
    // 底部预留预览文字输入框（高 INPUT_H + 间距 PREVIEW_GAP），卡片区相应上移（随DPI）
    int aB = bodyTop + bodyH - SC(BAIQIN_CFG2_PAD) - SC(BAIQIN_CFG2_INPUT_H) - SC(BAIQIN_CFG2_PREVIEW_GAP);
    int colW = (aR - aL - SC(BAIQIN_CFG2_CARD_GAP)) / 2;
    int rowH = (aB - aT - 2 * SC(BAIQIN_CFG2_CARD_GAP)) / 3;

    RECT r[5] = {};
    r[0] = { aL, aT, aL + colW, aT + rowH };
    r[1] = { aL + colW + SC(BAIQIN_CFG2_CARD_GAP), aT, aL + 2 * colW + SC(BAIQIN_CFG2_CARD_GAP), aT + rowH };
    r[2] = { aL, aT + rowH + SC(BAIQIN_CFG2_CARD_GAP), aL + colW, aT + 2 * rowH + SC(BAIQIN_CFG2_CARD_GAP) };
    r[3] = { aL + colW + SC(BAIQIN_CFG2_CARD_GAP), aT + rowH + SC(BAIQIN_CFG2_CARD_GAP),
             aL + 2 * colW + SC(BAIQIN_CFG2_CARD_GAP), aT + 2 * rowH + SC(BAIQIN_CFG2_CARD_GAP) };
    r[4] = { aL, aT + 2 * rowH + 2 * SC(BAIQIN_CFG2_CARD_GAP), aL + colW, aT + 3 * rowH + 2 * SC(BAIQIN_CFG2_CARD_GAP) };

    // 预览文字输入框（仅预览用，不写 Config.ini）：横贯卡片区，位于状态栏上方
    g_pvInputRc.left   = aL;
    g_pvInputRc.right  = aR;
    g_pvInputRc.bottom = bodyTop + bodyH - SC(BAIQIN_CFG2_PAD);
    g_pvInputRc.top    = g_pvInputRc.bottom - SC(BAIQIN_CFG2_INPUT_H);

    g_cards.clear();
    for (int i = 0; i < 5; ++i) {
        CardRect c;
        c.rc = r[i];
        c.title = g_cardTitles[i];
        LayoutCardSlots(c, g_cardStart[i], g_cardEnd[i], i == 0);
        g_cards.push_back(c);
    }
}

// ============================================================================
// 自绘辅助（GDI+，双缓冲由 OnPaint 完成）
// ============================================================================
static void AddRoundRectPath(Gdiplus::GraphicsPath& p, Gdiplus::REAL x, Gdiplus::REAL y,
                             Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL r) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    Gdiplus::REAL d = r * 2;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}

static void FillRoundRect(Gdiplus::Graphics& g, Gdiplus::REAL x, Gdiplus::REAL y,
                          Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL r,
                          const Gdiplus::Brush* brush) {
    Gdiplus::GraphicsPath p;
    AddRoundRectPath(p, x, y, w, h, r);
    g.FillPath(brush, &p);
}

static void StrokeRoundRect(Gdiplus::Graphics& g, Gdiplus::REAL x, Gdiplus::REAL y,
                            Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL r,
                            const Gdiplus::Pen* pen) {
    Gdiplus::GraphicsPath p;
    AddRoundRectPath(p, x, y, w, h, r);
    g.DrawPath(pen, &p);
}

// 圆形按钮图标（矢量绘制，等价于 emoji 的 👁 与 💾）
static void DrawEyeIcon(Gdiplus::Graphics& g, Gdiplus::REAL cx, Gdiplus::REAL cy, bool inverted) {
    Gdiplus::Color col = inverted
        ? Gdiplus::Color(255, 255, 255, 255)
        : Gdiplus::Color(255, BAIQIN_CFG2_TITLE_TEXT_R, BAIQIN_CFG2_TITLE_TEXT_G, BAIQIN_CFG2_TITLE_TEXT_B);
    Gdiplus::Pen pen(col, 2.5f);
    Gdiplus::SolidBrush br(col);
    g.DrawEllipse(&pen, Gdiplus::RectF(cx - 16, cy - 10, 32, 20));
    g.FillEllipse(&br, Gdiplus::RectF(cx - 5, cy - 4, 10, 8));
}

static void DrawDiskIcon(Gdiplus::Graphics& g, Gdiplus::REAL cx, Gdiplus::REAL cy, bool inverted) {
    Gdiplus::Color col = inverted
        ? Gdiplus::Color(255, 255, 255, 255)
        : Gdiplus::Color(255, BAIQIN_CFG2_GREEN1_R, BAIQIN_CFG2_GREEN1_G, BAIQIN_CFG2_GREEN1_B);
    Gdiplus::SolidBrush br(col);
    FillRoundRect(g, cx - 17, cy - 13, 34, 26, 3, &br);
    Gdiplus::SolidBrush top(col);
    g.FillRectangle(&top, Gdiplus::RectF(cx - 17, cy - 13, 34, 6));
    Gdiplus::SolidBrush win(Gdiplus::Color(255, 255, 255, 255));
    g.FillRectangle(&win, Gdiplus::RectF(cx - 13, cy - 1, 26, 12));
}

typedef void (*IconDrawFn)(Gdiplus::Graphics&, Gdiplus::REAL, Gdiplus::REAL, bool);

static void DrawCircleButton(Gdiplus::Graphics& g, const RECT& r,
                             int c1r, int c1g, int c1b, int c2r, int c2g, int c2b,
                             bool hover, bool pressed, IconDrawFn icon) {
    Gdiplus::REAL cx = (Gdiplus::REAL)(r.left + r.right) / 2;
    Gdiplus::REAL cy = (Gdiplus::REAL)(r.top + r.bottom) / 2;
    Gdiplus::REAL d = (Gdiplus::REAL)(r.right - r.left);
    // 按压特效：按下时同心缩小 12%（物理按压感）+ 加深遮罩 + 白色高光环，松开恢复
    Gdiplus::REAL dd = pressed ? d * 0.88f : d;
    Gdiplus::LinearGradientBrush bg(Gdiplus::RectF(cx - dd / 2, cy - dd / 2, dd, dd),
        hover ? Gdiplus::Color(255, (BYTE)c2r, (BYTE)c2g, (BYTE)c2b) : Gdiplus::Color(255, (BYTE)c1r, (BYTE)c1g, (BYTE)c1b),
        hover ? Gdiplus::Color(255, (BYTE)c1r, (BYTE)c1g, (BYTE)c1b) : Gdiplus::Color(255, (BYTE)c2r, (BYTE)c2g, (BYTE)c2b),
        45.0f);
    g.FillEllipse(&bg, Gdiplus::RectF(cx - dd / 2, cy - dd / 2, dd, dd));
    Gdiplus::Pen border(hover ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(255, (BYTE)c2r, (BYTE)c2g, (BYTE)c2b), 2.0f);
    g.DrawEllipse(&border, Gdiplus::RectF(cx - dd / 2, cy - dd / 2, dd, dd));
    icon(g, cx, cy, hover);
    if (pressed) {
        Gdiplus::SolidBrush dim(Gdiplus::Color(115, 0, 0, 0));   // 加深按压遮罩
        g.FillEllipse(&dim, Gdiplus::RectF(cx - dd / 2, cy - dd / 2, dd, dd));
        Gdiplus::Pen ring(Gdiplus::Color(170, 255, 255, 255), 2.0f);  // 白色高光环(加粗)
        g.DrawEllipse(&ring, Gdiplus::RectF(cx - dd / 2, cy - dd / 2, dd, dd));
    }
}

// 当前焦点对应文本（字段 或 预览文字输入框）
static wstring& FocusText() {
    return (g_focus == FOCUS_PVINPUT) ? g_pvEditText : g_values[g_focus];
}

// 输入框内 x 像素 → 字符索引（与绘制同字体测量，标准编辑框点击/拖选定位）
static int CharIndexFromX(const Gdiplus::Font* font, const wstring& text, int textLeft, int x) {
    if (!font || text.empty()) return 0;
    if (x <= textLeft) return 0;
    Gdiplus::Bitmap bmp(1, 1, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&bmp);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    for (size_t i = 0; i <= text.size(); ++i) {
        Gdiplus::RectF r;
        g.MeasureString(text.substr(0, i).c_str(), -1, font, Gdiplus::PointF(0, 0), &r);
        if (textLeft + (int)r.Width >= x) return (int)i;
    }
    return (int)text.size();
}

// 剪贴板（Unicode 文本）
static bool SetClipText(const wstring& t) {
    if (!::OpenClipboard(NULL)) return false;
    ::EmptyClipboard();
    size_t bytes = (t.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = ::GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)bytes);
    if (!hg) { ::CloseClipboard(); return false; }
    void* p = ::GlobalLock(hg);
    if (p) { memcpy(p, t.c_str(), bytes); ::GlobalUnlock(hg); }
    ::SetClipboardData(CF_UNICODETEXT, hg);
    ::CloseClipboard();
    return true;
}

static wstring GetClipText() {
    wstring r;
    if (!::OpenClipboard(NULL)) return r;
    HANDLE h = ::GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* p = (const wchar_t*)::GlobalLock(h);
        if (p) { r = p; ::GlobalUnlock(h); }
    }
    ::CloseClipboard();
    return r;
}

static void PaintField(Gdiplus::Graphics& g, const CardRect& card, const SlotRect& s,
                       const Gdiplus::Font& font) {
    const FieldDef& fd = g_fieldDefs[s.field];
    bool rgb = IsRgbField(s.field);
    Gdiplus::REAL ix = (Gdiplus::REAL)s.rc.left, iy = (Gdiplus::REAL)s.rc.top;
    Gdiplus::REAL iw = (Gdiplus::REAL)(s.rc.right - s.rc.left);
    Gdiplus::REAL ih = (Gdiplus::REAL)(s.rc.bottom - s.rc.top);

    // 标签
    Gdiplus::SolidBrush labBrush(Gdiplus::Color(255, BAIQIN_CFG2_LABEL_R, BAIQIN_CFG2_LABEL_G, BAIQIN_CFG2_LABEL_B));
    Gdiplus::REAL lw = rgb ? SCF(24) : SCF((Gdiplus::REAL)BAIQIN_CFG2_LABEL_W);
    Gdiplus::RectF lr((Gdiplus::REAL)card.rc.left + SCF((Gdiplus::REAL)BAIQIN_CFG2_CARD_PAD), iy, lw, ih);
    Gdiplus::StringFormat lf;
    lf.SetAlignment(Gdiplus::StringAlignmentNear);
    lf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(fd.label, -1, &font, lr, &lf, &labBrush);

    // 输入框背景
    Gdiplus::SolidBrush inBg(Gdiplus::Color(255, BAIQIN_CFG2_INPUT_BG_R, BAIQIN_CFG2_INPUT_BG_G, BAIQIN_CFG2_INPUT_BG_B));
    FillRoundRect(g, ix, iy, iw, ih, 4, &inBg);

    // 输入框边框（聚焦紫色加粗）
    bool focused = (s.field == g_focus);
    Gdiplus::Color bdCol = focused
        ? Gdiplus::Color(255, BAIQIN_CFG2_FOCUS_R, BAIQIN_CFG2_FOCUS_G, BAIQIN_CFG2_FOCUS_B)
        : Gdiplus::Color(255, BAIQIN_CFG2_INPUT_BORDER_R, BAIQIN_CFG2_INPUT_BORDER_G, BAIQIN_CFG2_INPUT_BORDER_B);
    Gdiplus::Pen bd(bdCol, focused ? 2.0f : 1.0f);
    StrokeRoundRect(g, ix, iy, iw, ih, 4, &bd);

    // 值文字
    Gdiplus::RectF vr(ix + SCF((Gdiplus::REAL)BAIQIN_CFG2_INPUT_PAD_X), iy, iw - 2 * SCF((Gdiplus::REAL)BAIQIN_CFG2_INPUT_PAD_X), ih);
    Gdiplus::StringFormat vf;
    vf.SetAlignment(Gdiplus::StringAlignmentNear);
    vf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.SetClip(vr);
    // 选区高亮（半透明主题色，文字保持可见）
    if (focused && g_selStart >= 0 && g_selEnd > g_selStart) {
        Gdiplus::RectF sbAll, sbPre;
        g.MeasureString(g_values[s.field].c_str(), -1, &font, Gdiplus::PointF(0, 0), &sbAll);
        g.MeasureString(g_values[s.field].substr(0, g_selStart).c_str(), -1, &font, Gdiplus::PointF(0, 0), &sbPre);
        Gdiplus::SolidBrush selBg(Gdiplus::Color(130, BAIQIN_CFG2_FOCUS_R, BAIQIN_CFG2_FOCUS_G, BAIQIN_CFG2_FOCUS_B));
        g.FillRectangle(&selBg, Gdiplus::RectF(vr.X + sbPre.Width, iy + 2, sbAll.Width - sbPre.Width, ih - 4));
    }
    Gdiplus::SolidBrush valBrush(Gdiplus::Color(255, BAIQIN_CFG2_VALUE_R, BAIQIN_CFG2_VALUE_G, BAIQIN_CFG2_VALUE_B));
    g.DrawString(g_values[s.field].c_str(), -1, &font, vr, &vf, &valBrush);

    // 文本光标（插入位置 = g_caretPos；-1 时为末尾）
    if (focused && g_caretOn) {
        Gdiplus::RectF tb;
        int cp = (g_caretPos >= 0 && g_caretPos <= (int)g_values[s.field].size())
                 ? g_caretPos : (int)g_values[s.field].size();
        g.MeasureString(g_values[s.field].substr(0, cp).c_str(), -1, &font, Gdiplus::PointF(0, 0), &tb);
        Gdiplus::REAL cx2 = ix + SCF((Gdiplus::REAL)BAIQIN_CFG2_INPUT_PAD_X) + tb.Width + 1;
        if (cx2 < vr.X + vr.Width) {
            Gdiplus::Pen caretPen(Gdiplus::Color(255, BAIQIN_CFG2_FOCUS_R, BAIQIN_CFG2_FOCUS_G, BAIQIN_CFG2_FOCUS_B), 1.0f);
            g.DrawLine(&caretPen, cx2, iy + 3, cx2, iy + ih - 3);
        }
    }
    g.ResetClip();
}

// 预览文字输入框（独立槽位，仅写 Temp.ini；绘制风格与字段输入框完全一致）
static void PaintPreviewInput(Gdiplus::Graphics& g, const Gdiplus::Font& font) {
    Gdiplus::REAL ix = (Gdiplus::REAL)g_pvInputRc.left, iy = (Gdiplus::REAL)g_pvInputRc.top;
    Gdiplus::REAL iw = (Gdiplus::REAL)(g_pvInputRc.right - g_pvInputRc.left);
    Gdiplus::REAL ih = (Gdiplus::REAL)(g_pvInputRc.bottom - g_pvInputRc.top);

    // 标签
    Gdiplus::SolidBrush labBrush(Gdiplus::Color(255, BAIQIN_CFG2_LABEL_R, BAIQIN_CFG2_LABEL_G, BAIQIN_CFG2_LABEL_B));
    Gdiplus::RectF lr((Gdiplus::REAL)g_pvInputRc.left, iy, SCF((Gdiplus::REAL)BAIQIN_CFG2_LABEL_W), ih);
    Gdiplus::StringFormat lf;
    lf.SetAlignment(Gdiplus::StringAlignmentNear);
    lf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(L"预览文字", -1, &font, lr, &lf, &labBrush);

    // 输入框背景
    Gdiplus::SolidBrush inBg(Gdiplus::Color(255, BAIQIN_CFG2_INPUT_BG_R, BAIQIN_CFG2_INPUT_BG_G, BAIQIN_CFG2_INPUT_BG_B));
    FillRoundRect(g, ix, iy, iw, ih, 4, &inBg);

    // 输入框边框（聚焦紫色加粗）
    bool focused = (g_focus == FOCUS_PVINPUT);
    Gdiplus::Color bdCol = focused
        ? Gdiplus::Color(255, BAIQIN_CFG2_FOCUS_R, BAIQIN_CFG2_FOCUS_G, BAIQIN_CFG2_FOCUS_B)
        : Gdiplus::Color(255, BAIQIN_CFG2_INPUT_BORDER_R, BAIQIN_CFG2_INPUT_BORDER_G, BAIQIN_CFG2_INPUT_BORDER_B);
    Gdiplus::Pen bd(bdCol, focused ? 2.0f : 1.0f);
    StrokeRoundRect(g, ix, iy, iw, ih, 4, &bd);

    // 值文字
    Gdiplus::RectF vr(ix + SCF((Gdiplus::REAL)BAIQIN_CFG2_INPUT_PAD_X), iy, iw - 2 * SCF((Gdiplus::REAL)BAIQIN_CFG2_INPUT_PAD_X), ih);
    Gdiplus::StringFormat vf;
    vf.SetAlignment(Gdiplus::StringAlignmentNear);
    vf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.SetClip(vr);
    // 选区高亮（半透明主题色，文字保持可见）
    if (focused && g_selStart >= 0 && g_selEnd > g_selStart) {
        Gdiplus::RectF sbAll, sbPre;
        g.MeasureString(g_pvEditText.c_str(), -1, &font, Gdiplus::PointF(0, 0), &sbAll);
        g.MeasureString(g_pvEditText.substr(0, g_selStart).c_str(), -1, &font, Gdiplus::PointF(0, 0), &sbPre);
        Gdiplus::SolidBrush selBg(Gdiplus::Color(130, BAIQIN_CFG2_FOCUS_R, BAIQIN_CFG2_FOCUS_G, BAIQIN_CFG2_FOCUS_B));
        g.FillRectangle(&selBg, Gdiplus::RectF(vr.X + sbPre.Width, iy + 2, sbAll.Width - sbPre.Width, ih - 4));
    }
    Gdiplus::SolidBrush valBrush(Gdiplus::Color(255, BAIQIN_CFG2_VALUE_R, BAIQIN_CFG2_VALUE_G, BAIQIN_CFG2_VALUE_B));
    g.DrawString(g_pvEditText.c_str(), -1, &font, vr, &vf, &valBrush);

    // 文本光标（插入位置 = g_caretPos；-1 时为末尾）
    if (focused && g_caretOn) {
        Gdiplus::RectF tb;
        int cp = (g_caretPos >= 0 && g_caretPos <= (int)g_pvEditText.size())
                 ? g_caretPos : (int)g_pvEditText.size();
        g.MeasureString(g_pvEditText.substr(0, cp).c_str(), -1, &font, Gdiplus::PointF(0, 0), &tb);
        Gdiplus::REAL cx2 = ix + SCF((Gdiplus::REAL)BAIQIN_CFG2_INPUT_PAD_X) + tb.Width + 1;
        if (cx2 < vr.X + vr.Width) {
            Gdiplus::Pen caretPen(Gdiplus::Color(255, BAIQIN_CFG2_FOCUS_R, BAIQIN_CFG2_FOCUS_G, BAIQIN_CFG2_FOCUS_B), 1.0f);
            g.DrawLine(&caretPen, cx2, iy + 3, cx2, iy + ih - 3);
        }
    }
    g.ResetClip();
}

static void PaintCard(Gdiplus::Graphics& g, const CardRect& card, const Gdiplus::Font& font) {
    Gdiplus::REAL x = (Gdiplus::REAL)card.rc.left, y = (Gdiplus::REAL)card.rc.top;
    Gdiplus::REAL w = (Gdiplus::REAL)(card.rc.right - card.rc.left);
    Gdiplus::REAL h = (Gdiplus::REAL)(card.rc.bottom - card.rc.top);

    Gdiplus::SolidBrush bg(Gdiplus::Color(255, BAIQIN_CFG2_CARD_BG_R, BAIQIN_CFG2_CARD_BG_G, BAIQIN_CFG2_CARD_BG_B));
    FillRoundRect(g, x, y, w, h, 8, &bg);
    Gdiplus::Pen border(Gdiplus::Color(255, BAIQIN_CFG2_CARD_BORDER_R, BAIQIN_CFG2_CARD_BORDER_G, BAIQIN_CFG2_CARD_BORDER_B), 1.0f);
    StrokeRoundRect(g, x, y, w, h, 8, &border);

    Gdiplus::SolidBrush titleBrush(Gdiplus::Color(255, BAIQIN_CFG2_TITLE_TEXT_R, BAIQIN_CFG2_TITLE_TEXT_G, BAIQIN_CFG2_TITLE_TEXT_B));
    Gdiplus::RectF tr(x + SCF((Gdiplus::REAL)BAIQIN_CFG2_CARD_PAD), y + SCF(10), w - 2 * SCF((Gdiplus::REAL)BAIQIN_CFG2_CARD_PAD), SCF(18));
    Gdiplus::StringFormat tf;
    tf.SetAlignment(Gdiplus::StringAlignmentNear);
    tf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(card.title, -1, &font, tr, &tf, &titleBrush);

    Gdiplus::Pen line(Gdiplus::Color(255, 238, 240, 245), 1.0f);
    g.DrawLine(&line, x + SCF((Gdiplus::REAL)BAIQIN_CFG2_CARD_PAD), y + SCF(32), x + w - SCF((Gdiplus::REAL)BAIQIN_CFG2_CARD_PAD), y + SCF(32));

    for (size_t i = 0; i < card.slots.size(); ++i)
        PaintField(g, card, card.slots[i], font);
}

static void PaintAll(Gdiplus::Graphics& g, int W, int H) {
    // 窗口背景
    Gdiplus::SolidBrush bg(Gdiplus::Color(255, BAIQIN_CFG2_BG_R, BAIQIN_CFG2_BG_G, BAIQIN_CFG2_BG_B));
    g.FillRectangle(&bg, Gdiplus::RectF(0, 0, (Gdiplus::REAL)W, (Gdiplus::REAL)H));

    // 窗口标题栏由系统(Win32)绘制，此处不再自绘，避免重复边框
    Gdiplus::FontFamily ff(L"Microsoft YaHei UI");
    Gdiplus::Font uiFont(&ff, SCF(12.0f), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    if (!g_pUiFont) g_pUiFont = new Gdiplus::Font(&ff, SCF(12.0f), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    // 右侧按钮面板
    Gdiplus::SolidBrush panelBg(Gdiplus::Color(255, BAIQIN_CFG2_CARD_BG_R, BAIQIN_CFG2_CARD_BG_G, BAIQIN_CFG2_CARD_BG_B));
    FillRoundRect(g, (Gdiplus::REAL)g_actionsPanel.left, (Gdiplus::REAL)g_actionsPanel.top,
        (Gdiplus::REAL)(g_actionsPanel.right - g_actionsPanel.left),
        (Gdiplus::REAL)(g_actionsPanel.bottom - g_actionsPanel.top), 8, &panelBg);
    Gdiplus::Pen pb(Gdiplus::Color(255, BAIQIN_CFG2_CARD_BORDER_R, BAIQIN_CFG2_CARD_BORDER_G, BAIQIN_CFG2_CARD_BORDER_B), 1.0f);
    StrokeRoundRect(g, (Gdiplus::REAL)g_actionsPanel.left, (Gdiplus::REAL)g_actionsPanel.top,
        (Gdiplus::REAL)(g_actionsPanel.right - g_actionsPanel.left),
        (Gdiplus::REAL)(g_actionsPanel.bottom - g_actionsPanel.top), 8, &pb);

    // 5 个分组卡片
    for (size_t i = 0; i < g_cards.size(); ++i) PaintCard(g, g_cards[i], uiFont);
    PaintPreviewInput(g, uiFont);   // 预览文字输入框（仅预览用）

    // 圆形按钮：👁 预览(紫) / 💾 保存(绿)
    DrawCircleButton(g, g_btnEye,
        BAIQIN_CFG2_TITLE_TEXT_R, BAIQIN_CFG2_TITLE_TEXT_G, BAIQIN_CFG2_TITLE_TEXT_B,
        BAIQIN_CFG2_TITLE_C2_R, BAIQIN_CFG2_TITLE_C2_G, BAIQIN_CFG2_TITLE_C2_B,
        g_hoverBtn == BTN_EYE, g_pressedBtn == BTN_EYE, DrawEyeIcon);
    DrawCircleButton(g, g_btnSave,
        BAIQIN_CFG2_GREEN1_R, BAIQIN_CFG2_GREEN1_G, BAIQIN_CFG2_GREEN1_B,
        BAIQIN_CFG2_GREEN2_R, BAIQIN_CFG2_GREEN2_G, BAIQIN_CFG2_GREEN2_B,
        g_hoverBtn == BTN_SAVE, g_pressedBtn == BTN_SAVE, DrawDiskIcon);

    // 状态栏
    int sbTop = H - SC(BAIQIN_CFG2_STATUSBAR_H);
    Gdiplus::SolidBrush sbBg(Gdiplus::Color(255, BAIQIN_CFG2_STATUS_BG_R, BAIQIN_CFG2_STATUS_BG_G, BAIQIN_CFG2_STATUS_BG_B));
    g.FillRectangle(&sbBg, Gdiplus::RectF(0, (Gdiplus::REAL)sbTop, (Gdiplus::REAL)W, (Gdiplus::REAL)SC(BAIQIN_CFG2_STATUSBAR_H)));
    Gdiplus::SolidBrush sbText(Gdiplus::Color(255, BAIQIN_CFG2_STATUS_TEXT_R, BAIQIN_CFG2_STATUS_TEXT_G, BAIQIN_CFG2_STATUS_TEXT_B));
    Gdiplus::RectF sr(SCF(18), (Gdiplus::REAL)sbTop, (Gdiplus::REAL)(W - SC(36)), (Gdiplus::REAL)SC(BAIQIN_CFG2_STATUSBAR_H));
    Gdiplus::StringFormat sf;
    sf.SetAlignment(Gdiplus::StringAlignmentNear);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(L"实时预览写入 Temp.ini · 保存写入 Config.ini · 独立运行，不依赖宿主 / WebService",
        -1, &uiFont, sr, &sf, &sbText);

    // Toast 提示（状态栏内部右侧；宽度自适应，超长省略，永不画出窗口）
    if (!g_toast.empty()) {
        wstring toastTxt = g_toast;
        Gdiplus::RectF tb;
        Gdiplus::REAL maxW = (Gdiplus::REAL)W * 0.60f;
        g.MeasureString(toastTxt.c_str(), -1, &uiFont, Gdiplus::PointF(0, 0), &tb);
        if (tb.Width + 34 > maxW) {
            // 超长（含完整路径）：截断为 3/4 上限 + 省略号，保证可见
            wstring cut = toastTxt;
            while (cut.size() > 8) {
                cut = cut.substr(0, cut.size() - 1);
                Gdiplus::RectF c2;
                g.MeasureString((cut + L"…").c_str(), -1, &uiFont, Gdiplus::PointF(0, 0), &c2);
                if (c2.Width + 34 <= maxW) { cut += L"…"; break; }
            }
            toastTxt = cut;
            g.MeasureString(toastTxt.c_str(), -1, &uiFont, Gdiplus::PointF(0, 0), &tb);
        }
        Gdiplus::REAL tw = tb.Width + 34;
        Gdiplus::REAL th = (Gdiplus::REAL)SC(BAIQIN_CFG2_STATUSBAR_H);
        Gdiplus::REAL tx = (Gdiplus::REAL)W - tw - 24;
        if (tx < 8) tx = 8;                    // 永不画到窗口外
        Gdiplus::REAL ty = (Gdiplus::REAL)sbTop;
        Gdiplus::SolidBrush tg(Gdiplus::Color(255, BAIQIN_CFG2_TOAST_BG_R, BAIQIN_CFG2_TOAST_BG_G, BAIQIN_CFG2_TOAST_BG_B));
        FillRoundRect(g, tx, ty, tw, th, 4, &tg);
        Gdiplus::Pen tp(Gdiplus::Color(255, BAIQIN_CFG2_TOAST_TEXT_R, BAIQIN_CFG2_TOAST_TEXT_G, BAIQIN_CFG2_TOAST_TEXT_B), 1.0f);
        StrokeRoundRect(g, tx, ty, tw, th, 4, &tp);
        Gdiplus::SolidBrush tt(Gdiplus::Color(255, BAIQIN_CFG2_TOAST_TEXT_R, BAIQIN_CFG2_TOAST_TEXT_G, BAIQIN_CFG2_TOAST_TEXT_B));
        Gdiplus::RectF ttr(tx, ty, tw, th);
        Gdiplus::StringFormat tfmt;
        tfmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        tfmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        g.DrawString(toastTxt.c_str(), -1, &uiFont, ttr, &tfmt, &tt);
    }
}

// ============================================================================
// 预览分层窗口（480x200，无背景无边框，与正式弹窗渲染一致）
// ============================================================================
static void LoadGifMeta(Gdiplus::Bitmap* bmp, UINT& count, vector<UINT>& delays) {
    count = 0;
    delays.clear();
    if (!bmp) return;
    UINT dims = bmp->GetFrameDimensionsCount();
    if (dims == 0) { count = 1; delays.push_back(BAIQIN_CFG2_ANIM_MS); return; }
    GUID dim;
    bmp->GetFrameDimensionsList(&dim, dims);
    UINT n = bmp->GetFrameCount(&dim);
    count = n;
    for (UINT i = 0; i < n; ++i) delays.push_back(BAIQIN_CFG2_ANIM_MS);
}

static void LoadPreviewGifs() {
    if (g_pvK04) { delete g_pvK04; g_pvK04 = NULL; }
    if (g_pvK05) { delete g_pvK05; g_pvK05 = NULL; }
    WCHAR path[MAX_PATH] = { 0 };
    WCHAR dir[MAX_PATH] = { 0 };
    GetExeDirW(dir, MAX_PATH);
    swprintf(path, MAX_PATH, L"%s%s", dir, BAIQIN_CFG2_GIF_K04);
    g_pvK04 = Gdiplus::Bitmap::FromFile(path, FALSE);
    swprintf(path, MAX_PATH, L"%s%s", dir, BAIQIN_CFG2_GIF_K05);
    g_pvK05 = Gdiplus::Bitmap::FromFile(path, FALSE);
    LoadGifMeta(g_pvK04, g_pvCount4, g_pvDelays4);
    LoadGifMeta(g_pvK05, g_pvCount5, g_pvDelays5);
}

static void RenderPreview() {
    if (!g_previewHwnd) return;
    HDC screen = GetDC(NULL);
    RECT rc;
    GetClientRect(g_previewHwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, W, H);
    HGDIOBJ old = SelectObject(mem, bmp);

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));

    // k04.gif（左侧角色，动画帧）
    GUID dim;
    if (g_pvK04 && g_pvCount4 > 1) {
        g_pvK04->GetFrameDimensionsList(&dim, 1);
        g_pvK04->SelectActiveFrame(&dim, g_pvFrame4);
    }
    if (g_pvK04) g.DrawImage(g_pvK04,
        (Gdiplus::REAL)FInt(FI_K04_X), (Gdiplus::REAL)FInt(FI_K04_Y),
        (Gdiplus::REAL)FInt(FI_K04_W), (Gdiplus::REAL)FInt(FI_K04_H));

    // k05.gif（右侧气泡背景）
    if (g_pvK05 && g_pvCount5 > 1) {
        g_pvK05->GetFrameDimensionsList(&dim, 1);
        g_pvK05->SelectActiveFrame(&dim, g_pvFrame5);
    }
    if (g_pvK05) g.DrawImage(g_pvK05,
        (Gdiplus::REAL)FInt(FI_K05_X), (Gdiplus::REAL)FInt(FI_K05_Y),
        (Gdiplus::REAL)FInt(FI_K05_W), (Gdiplus::REAL)FInt(FI_K05_H));

    // 测试文字（按 ini 参数渲染，支持跑马灯）
    {
        // 字体兜底：ResolveFontName 已保证字体可用；此处用指针构造（GDI+ FontFamily 无 operator=，
        // 避免 E0349「没有与这些操作数匹配的'='运算符」）；极端异常时退空家族（GDI+ 默认回退）
        wstring fname = ResolveFontName(FStr(FI_FONT_NAME).c_str());
        Gdiplus::FontFamily* famPtr = new Gdiplus::FontFamily(fname.c_str());
        if (famPtr->GetLastStatus() != Gdiplus::Ok) {
            delete famPtr;
            famPtr = new Gdiplus::FontFamily();   // 空家族 → GDI+ 内部默认字体
        }
        Gdiplus::Font f(famPtr, SCF((Gdiplus::REAL)FInt(FI_FONT_SIZE)),
            WideEqualNoCase(FStr(FI_FONT_WEIGHT), L"bold") ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
            Gdiplus::UnitPixel);
        delete famPtr;
        Gdiplus::SolidBrush tb(Gdiplus::Color(255, (BYTE)FInt(FI_TEXT_R), (BYTE)FInt(FI_TEXT_G), (BYTE)FInt(FI_TEXT_B)));
        Gdiplus::RectF layoutRect(
            (Gdiplus::REAL)FInt(FI_RECT_LEFT), (Gdiplus::REAL)FInt(FI_RECT_TOP),
            (Gdiplus::REAL)(FInt(FI_RECT_RIGHT) - FInt(FI_RECT_LEFT)),
            (Gdiplus::REAL)(FInt(FI_RECT_BOTTOM) - FInt(FI_RECT_TOP)));

        Gdiplus::RectF bound;
        g.MeasureString(g_pvText.c_str(), -1, &f, Gdiplus::PointF(0, 0), &bound);
        g_pvTextW = bound.Width;

        Gdiplus::REAL areaW = (Gdiplus::REAL)(FInt(FI_SCROLL_RIGHT) - FInt(FI_SCROLL_LEFT));
        g_pvNeedScroll = (g_pvText.size() > (size_t)FInt(FI_SCROLL_THRESHOLD)) && (g_pvTextW > areaW);

        if (g_pvNeedScroll) {
            Gdiplus::RectF clip((Gdiplus::REAL)FInt(FI_SCROLL_LEFT), layoutRect.Y, areaW, layoutRect.Height);
            g.SetClip(clip);
            Gdiplus::StringFormat sf;
            sf.SetAlignment(Gdiplus::StringAlignmentNear);
            sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::RectF textRect(g_pvScrollX, layoutRect.Y, g_pvTextW, layoutRect.Height);
            g.DrawString(g_pvText.c_str(), -1, &f, textRect, &sf, &tb);
            g.ResetClip();
        } else {
            Gdiplus::StringFormat cf;
            cf.SetAlignment(Gdiplus::StringAlignmentCenter);
            cf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            g.DrawString(g_pvText.c_str(), -1, &f, layoutRect, &cf, &tb);
        }
        // 跑马文字左右边界虚线（始终显示滚动区域边界，主题紫色 #6A5ACD）
        Gdiplus::Pen dp(Gdiplus::Color(220,
            BAIQIN_CFG2_TITLE_TEXT_R, BAIQIN_CFG2_TITLE_TEXT_G, BAIQIN_CFG2_TITLE_TEXT_B), 1.2f);
        dp.SetDashStyle(Gdiplus::DashStyleDash);
        Gdiplus::REAL blx = (Gdiplus::REAL)FInt(FI_SCROLL_LEFT);
        Gdiplus::REAL brx = (Gdiplus::REAL)FInt(FI_SCROLL_RIGHT);
        Gdiplus::REAL bty = layoutRect.Y, bby = layoutRect.Y + layoutRect.Height;
        g.DrawLine(&dp, blx, bty, blx, bby);
        g.DrawLine(&dp, brx, bty, brx, bby);
    }

    POINT ptSrc = { 0, 0 };
    SIZE sz = { W, H };
    POINT ptDst = {};
    RECT wr;
    GetWindowRect(g_previewHwnd, &wr);
    ptDst.x = wr.left; ptDst.y = wr.top;
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_previewHwnd, screen, &ptDst, &sz, mem, &ptSrc, 0, &bf, ULW_ALPHA);

    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
}

static LRESULT CALLBACK PreviewWndProc(HWND h, UINT m, WPARAM w, LPARAM l);

static void ShowPreviewWindow(const wstring& text) {
    if (!g_previewHwnd) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PreviewWndProc;
        wc.hInstance = g_hInst;
        wc.lpszClassName = BAIQIN_CFG2_POPUP_CLASS;
        RegisterClassExW(&wc);
        int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
        int pw = SC(BAIQIN_CFG2_POPUP_W), ph = SC(BAIQIN_CFG2_POPUP_H);
        g_previewHwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            BAIQIN_CFG2_POPUP_CLASS, L"预览", WS_POPUP,
            (sx - pw) / 2, (sy - ph) / 2,
            pw, ph,
            NULL, NULL, g_hInst, NULL);
    }
    if (!g_previewHwnd) return;

    LoadPreviewGifs();
    g_pvText = text;
    g_pvFrame4 = 0; g_pvFrame5 = 0;
    g_pvScrollX = (Gdiplus::REAL)FInt(FI_SCROLL_RIGHT);
    g_pvNeedScroll = false;

    int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    SetWindowPos(g_previewHwnd, HWND_TOPMOST,
        (sx - SC(BAIQIN_CFG2_POPUP_W)) / 2, (sy - SC(BAIQIN_CFG2_POPUP_H)) / 2, 0, 0,
        SWP_NOSIZE | SWP_NOACTIVATE);
    RenderPreview();
    ShowWindow(g_previewHwnd, SW_SHOWNOACTIVATE);
    g_pvShown = true;   // 预览已显示
    SetTimer(g_previewHwnd, 1, BAIQIN_CFG2_ANIM_MS, NULL);
}

static void PreviewClose() {
    if (g_previewHwnd) { ShowWindow(g_previewHwnd, SW_HIDE); g_pvShown = false; }
}

static LRESULT CALLBACK PreviewWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        SetTimer(h, 1, BAIQIN_CFG2_ANIM_MS, NULL);
        return 0;
    case WM_TIMER:
        if (g_pvCount4 > 0) g_pvFrame4 = (g_pvFrame4 + 1) % g_pvCount4;
        if (g_pvCount5 > 0) g_pvFrame5 = (g_pvFrame5 + 1) % g_pvCount5;
        if (g_pvNeedScroll) {
            g_pvScrollX -= (Gdiplus::REAL)FInt(FI_SCROLL_SPEED);
            if (g_pvScrollX + g_pvTextW < (Gdiplus::REAL)FInt(FI_SCROLL_LEFT))
                g_pvScrollX = (Gdiplus::REAL)FInt(FI_SCROLL_RIGHT);
        }
        RenderPreview();
        return 0;
    case WM_LBUTTONDOWN: {
        POINT pt = { (int)(short)LOWORD(l), (int)(short)HIWORD(l) };
        g_pvDrag = true;
        g_pvDragScreen.x = pt.x; g_pvDragScreen.y = pt.y;
        ClientToScreen(h, &g_pvDragScreen);
        RECT wr;
        GetWindowRect(h, &wr);
        g_pvDragWinL = wr.left; g_pvDragWinT = wr.top;
        SetCapture(h);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { (int)(short)LOWORD(l), (int)(short)HIWORD(l) };
        if (g_pvDrag) {
            POINT sp = { pt.x, pt.y };
            ClientToScreen(h, &sp);
            MoveWindow(h, g_pvDragWinL + (sp.x - g_pvDragScreen.x),
                g_pvDragWinT + (sp.y - g_pvDragScreen.y),
                SC(BAIQIN_CFG2_POPUP_W), SC(BAIQIN_CFG2_POPUP_H), TRUE);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        g_pvDrag = false;
        ::ReleaseCapture();
        return 0;
    case WM_CLOSE:
        PreviewClose();
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        return 0;
    }
    return DefWindowProc(h, m, w, l);
}

// ============================================================================
// 动作
// ============================================================================
static void DoPreview() {
    // 再次按下👁：若已处于预览状态则取消预览（关闭弹窗）
    if (g_pvShown) { PreviewClose(); return; }
    WriteFieldsToIni(BAIQIN_CFG2_INI_TEMP);
    WritePreviewTextToIni(BAIQIN_CFG2_INI_TEMP);  // 预览文字仅写 Temp.ini（Config.ini 不写）
    ShowPreviewWindow(g_pvEditText);              // 以界面输入的预览文字显示
}

static void DoSave() {
    bool bad = false;
    for (int i = 0; i < g_fieldCount; ++i) {
        if (g_fieldDefs[i].type == FT_INT && !IsIntString(g_values[i])) {
            g_values[i] = g_fieldDefs[i].def;
            bad = true;
        }
    }
    bool okCfg = WriteFieldsToIni(BAIQIN_CFG2_INI_CONFIG);
    if (!okCfg) {
        // exe 目录不可写时兜底当前工作目录（确保保存不落空）
        WCHAR cur[MAX_PATH] = { 0 };
        GetCurrentDirectoryW(MAX_PATH, cur);
        wstring alt = cur;
        alt += L"\\";
        alt += BAIQIN_CFG2_INI_CONFIG;
        bool okAlt = true;
        for (int i = 0; i < g_fieldCount; ++i) {
            const FieldDef& fd = g_fieldDefs[i];
            if (!WritePrivateProfileStringW(fd.section, fd.key, g_values[i].c_str(), alt.c_str())) okAlt = false;
        }
        if (okAlt) okCfg = true;
    }
    WriteFieldsToIni(BAIQIN_CFG2_INI_TEMP);
    WritePreviewTextToIni(BAIQIN_CFG2_INI_TEMP);  // 保持 Temp.ini 预览一致性（Config.ini 不含预览文字）
    WCHAR cfgPath[MAX_PATH] = { 0 };
    MakeIniPath(cfgPath, MAX_PATH, BAIQIN_CFG2_INI_CONFIG);
    if (okCfg) {
        g_toast = bad
            ? L"已保存（含无效数字，已重置为默认）→ Config.ini/Temp.ini 已写入 exe 目录"
            : L"已保存 → Config.ini/Temp.ini 已写入 exe 目录: ";
        g_toast += cfgPath;
    } else {
        g_toast = L"保存失败: 无法写入 ";
        g_toast += cfgPath;
        g_toast += L"（请检查该文件是否只读/目录权限，并关闭旧进程后重试）";
    }
    g_toastTick = GetTickCount64();
    if (g_previewHwnd) RenderPreview(); // 保持 Temp.ini 预览一致性
}

// ============================================================================
// 主窗口逻辑（纯 Win32 标准窗口边框 + 全自绘，内部控件绘制不变）
// ============================================================================
// 主窗口消息处理：纯 Win32 静态函数（窗口框架轻量化，自绘/业务逻辑不变）
static void MainInitUI() {
    RECT rc;
    ::GetClientRect(g_hMainWnd, &rc);
    g_clientW = rc.right - rc.left; g_clientH = rc.bottom - rc.top;
    InitFieldValues();
    LayoutAll();
    LoadFieldsFromIni(BAIQIN_CFG2_INI_CONFIG);
    LoadPreviewTextFromTemp();             // 预览文字从 Temp.ini 恢复（仅预览参数）
    ::SetTimer(g_hMainWnd, 1, 500, NULL);  // 光标闪烁
    ::SetTimer(g_hMainWnd, 2, 100, NULL);  // Toast 超时检查
}

static void OnPaint(HDC hdc) {
    RECT rc;
    ::GetClientRect(g_hMainWnd, &rc);
    int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
    if (g_clientW != cw || g_clientH != ch) {
        g_clientW = cw; g_clientH = ch;
        LayoutAll();  // 窗口缩放后自适应重排
    }
    HDC screen = hdc;
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, rc.right - rc.left, rc.bottom - rc.top);
    HGDIOBJ old = SelectObject(mem, bmp);

    Gdiplus::Graphics g(mem);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    PaintAll(g, rc.right - rc.left, rc.bottom - rc.top);

    BitBlt(screen, 0, 0, rc.right - rc.left, rc.bottom - rc.top, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}


static void OnLButtonDown(UINT nFlags, POINT point) {
    (void)nFlags;
    // 按钮命中：圆形判定（中心距 ≤ 半径+6px 容差），按下即捕获鼠标保证释放必达
    if (HitCircle(g_btnEye, point, 6))  { g_pressedBtn = BTN_EYE;  ::SetCapture(g_hMainWnd); ::InvalidateRect(g_hMainWnd, NULL, FALSE); return; }
    if (HitCircle(g_btnSave, point, 6)) { g_pressedBtn = BTN_SAVE; ::SetCapture(g_hMainWnd); ::InvalidateRect(g_hMainWnd, NULL, FALSE); return; }

    // 预览文字输入框聚焦
    if (InRect(g_pvInputRc, point)) {
        g_focus = FOCUS_PVINPUT;
        g_selStart = g_selEnd = -1;
        g_caretPos = CharIndexFromX(g_pUiFont, g_pvEditText,
            g_pvInputRc.left + SC(BAIQIN_CFG2_INPUT_PAD_X), point.x);
        g_selAnchor = g_caretPos;
        g_selecting = true;
        ::SetCapture(g_hMainWnd);
        ::SetFocus(g_hMainWnd);
        ::InvalidateRect(g_hMainWnd, NULL, FALSE);
        return;
    }

    // 输入框聚焦
    for (size_t i = 0; i < g_cards.size(); ++i) {
        const vector<SlotRect>& slots = g_cards[i].slots;
        for (size_t k = 0; k < slots.size(); ++k) {
            if (InRect(slots[k].rc, point)) {
                g_focus = slots[k].field;
                g_selStart = g_selEnd = -1;
                // 点击定位光标（标准输入框行为），并进入拖动选择
                g_caretPos = CharIndexFromX(g_pUiFont, g_values[g_focus],
                    slots[k].rc.left + SC(BAIQIN_CFG2_INPUT_PAD_X), point.x);
                g_selAnchor = g_caretPos;
                g_selecting = true;
                ::SetCapture(g_hMainWnd);
                ::SetFocus(g_hMainWnd);
                ::InvalidateRect(g_hMainWnd, NULL, FALSE);
                return;
            }
        }
    }

    // 空白处点击取消聚焦（窗口移动由系统标题栏处理）
    g_focus = -1;
    g_caretPos = -1;
    g_selecting = false;
    ::InvalidateRect(g_hMainWnd, NULL, FALSE);
}

static void OnLButtonUp(UINT nFlags, POINT point) {
    (void)nFlags; (void)point;
    if (g_selecting) {
        g_selecting = false;
        ReleaseCapture();
    }
    if (g_pressedBtn != BTN_NONE) {
        ::ReleaseCapture();   // 按钮按下时的鼠标捕获
        // 标准按钮语义：按下即记录、释放即触发（释放点不再要求仍在按钮内）
        BtnKind btn = g_pressedBtn;
        g_pressedBtn = BTN_NONE;
        switch (btn) {
        case BTN_EYE:   DoPreview();  break;
        case BTN_SAVE:  DoSave();     break;
        default: break;
        }
        ::InvalidateRect(g_hMainWnd, NULL, FALSE);
    }
}

static void OnMouseMove(UINT nFlags, POINT point) {
    (void)nFlags;
    BtnKind hover = BTN_NONE;
    if (InRect(g_btnEye, point))  hover = BTN_EYE;
    else if (InRect(g_btnSave, point)) hover = BTN_SAVE;
    if (hover != g_hoverBtn) {
        g_hoverBtn = hover;
        ::InvalidateRect(g_hMainWnd, NULL, FALSE);
    }
    // 长按左键拖动选择文字（标准输入框行为，实时生效）
    if (g_selecting && (nFlags & MK_LBUTTON)) {
        if (g_focus == FOCUS_PVINPUT) {
            int idx = CharIndexFromX(g_pUiFont, g_pvEditText,
                g_pvInputRc.left + SC(BAIQIN_CFG2_INPUT_PAD_X), point.x);
            int sa = g_selAnchor < idx ? g_selAnchor : idx;
            int sb = g_selAnchor > idx ? g_selAnchor : idx;
            if (sa != g_selStart || sb != g_selEnd) {
                g_selStart = sa; g_selEnd = sb;
                g_caretPos = idx;
                ::InvalidateRect(g_hMainWnd, NULL, FALSE);
            }
        } else if (g_focus >= 0) {
            for (size_t i = 0; i < g_cards.size(); ++i) {
                const vector<SlotRect>& slots = g_cards[i].slots;
                for (size_t k = 0; k < slots.size(); ++k) {
                    if (slots[k].field == g_focus) {
                        int idx = CharIndexFromX(g_pUiFont, g_values[g_focus],
                            slots[k].rc.left + SC(BAIQIN_CFG2_INPUT_PAD_X), point.x);
                        int sa = g_selAnchor < idx ? g_selAnchor : idx;
                        int sb = g_selAnchor > idx ? g_selAnchor : idx;
                        if (sa != g_selStart || sb != g_selEnd) {
                            g_selStart = sa; g_selEnd = sb;
                            g_caretPos = idx;
                            ::InvalidateRect(g_hMainWnd, NULL, FALSE);
                        }
                        break;
                    }
                }
            }
        }
    }
}

static void OnKeyDown(UINT nChar, UINT nRepCnt, UINT nFlags) {
    (void)nRepCnt; (void)nFlags;
    if (nChar == VK_TAB && g_focus >= 0) {
        g_focus = (g_focus + 1) % g_fieldCount;
        g_selStart = g_selEnd = -1;
        g_caretPos = -1;
        g_selecting = false;
        ::InvalidateRect(g_hMainWnd, NULL, FALSE);
        return;
    }
    if (g_focus < 0 && g_focus != FOCUS_PVINPUT) return;
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (!ctrl) return;
    wstring& v = FocusText();
    bool hasSel = (g_selStart >= 0 && g_selEnd > g_selStart);
    switch (nChar) {
    case 'A': // 全选
        g_selStart = 0; g_selEnd = (int)v.size();
        g_caretPos = (int)v.size();
        ::InvalidateRect(g_hMainWnd, NULL, FALSE);
        break;
    case 'C': // 复制（无选区时复制整行）
        SetClipText(hasSel ? v.substr(g_selStart, (size_t)g_selEnd - (size_t)g_selStart) : v);
        break;
    case 'X': // 剪切（选区或整行，光标同步）
        SetClipText(hasSel ? v.substr(g_selStart, (size_t)g_selEnd - (size_t)g_selStart) : v);
        if (hasSel) {
            v.erase(g_selStart, (size_t)(g_selEnd - g_selStart));
            g_caretPos = g_selStart;
        } else {
            v.clear();
            g_caretPos = 0;
        }
        g_selStart = g_selEnd = -1;
        ::InvalidateRect(g_hMainWnd, NULL, FALSE);
        break;
    case 'V': { // 粘贴（光标处插入，标准输入框行为）
        wstring clip = GetClipText();
        if (!clip.empty()) {
            if (hasSel) {
                v.replace(g_selStart, (size_t)(g_selEnd - g_selStart), clip);
                g_caretPos = g_selStart + (int)clip.size();
            } else if (g_caretPos >= 0 && g_caretPos <= (int)v.size()) {
                v.insert(g_caretPos, clip);
                g_caretPos += (int)clip.size();
            } else {
                v += clip;
            }
            g_selStart = g_selEnd = -1;
            ::InvalidateRect(g_hMainWnd, NULL, FALSE);
        }
        break;
    }
    default: break;
    }
}

static void OnChar(UINT nChar, UINT nRepCnt, UINT nFlags) {
    (void)nRepCnt; (void)nFlags;
    if (g_focus < 0 && g_focus != FOCUS_PVINPUT) return;
    wstring& v = FocusText();
    bool hasSel = (g_selStart >= 0 && g_selEnd > g_selStart);
    if (nChar == 8) {
        if (hasSel) {
            v.erase(g_selStart, (size_t)(g_selEnd - g_selStart));
            g_caretPos = g_selStart;
        } else if (!v.empty()) {
            if (g_caretPos > 0 && g_caretPos <= (int)v.size()) {
                v.erase((size_t)g_caretPos - 1, 1);
                g_caretPos--;
            } else {
                v.erase(v.size() - 1);
            }
        }
    } else if (nChar >= 32 && nChar != 127) {
        if (hasSel) {
            v.replace(g_selStart, (size_t)(g_selEnd - g_selStart), 1, (wchar_t)nChar);
            g_caretPos = g_selStart + 1;
        } else if (g_caretPos >= 0 && g_caretPos <= (int)v.size()) {
            v.insert(g_caretPos, 1, (wchar_t)nChar);
            g_caretPos++;
        } else {
            v.push_back((wchar_t)nChar);
        }
    }
    g_selStart = g_selEnd = -1;
    ::InvalidateRect(g_hMainWnd, NULL, FALSE);
}

static void OnImeChar(UINT wParam) {
    // IME 中文输入：WM_IME_CHAR 每字符进入一次，在光标处插入（兼容传统输入法）
    if ((g_focus >= 0 || g_focus == FOCUS_PVINPUT) && wParam >= 32) {
        wstring& v = FocusText();
        if (g_selStart >= 0 && g_selEnd > g_selStart) {
            v.replace(g_selStart, (size_t)(g_selEnd - g_selStart), 1, (wchar_t)wParam);
            g_caretPos = g_selStart + 1;
        } else if (g_caretPos >= 0 && g_caretPos <= (int)v.size()) {
            v.insert(g_caretPos, 1, (wchar_t)wParam);
            g_caretPos++;
        } else {
            v.push_back((wchar_t)wParam);
        }
        g_selStart = g_selEnd = -1;
        ::InvalidateRect(g_hMainWnd, NULL, FALSE);
    }
}

static void OnTimer(UINT_PTR nIDEvent) {
    if (nIDEvent == 1) {
        g_caretOn = !g_caretOn;
        if (g_focus >= 0) ::InvalidateRect(g_hMainWnd, NULL, FALSE);
    } else if (nIDEvent == 2) {
        if (!g_toast.empty() && (GetTickCount64() - g_toastTick) > 1900) {
            g_toast.clear();
            ::InvalidateRect(g_hMainWnd, NULL, FALSE);
        }
    }
}

static void OnKillFocus() {
    g_focus = -1;
    g_selStart = g_selEnd = -1;
    g_caretPos = -1;
    g_selecting = false;
    g_caretOn = false;
    ::InvalidateRect(g_hMainWnd, NULL, FALSE);
}

static BOOL OnSetCursor(UINT nHitTest) {
    // 窗口边框缩放区 → 系统标准双向箭头（修复缩放环节光标样式不变化）
    switch (nHitTest) {
    case HTLEFT: case HTRIGHT:
        ::SetCursor(::LoadCursor(NULL, IDC_SIZEWE)); return TRUE;
    case HTTOP: case HTBOTTOM:
        ::SetCursor(::LoadCursor(NULL, IDC_SIZENS)); return TRUE;
    case HTTOPLEFT: case HTBOTTOMRIGHT:
        ::SetCursor(::LoadCursor(NULL, IDC_SIZENWSE)); return TRUE;
    case HTTOPRIGHT: case HTBOTTOMLEFT:
        ::SetCursor(::LoadCursor(NULL, IDC_SIZENESW)); return TRUE;
    default: break;
    }
    if (nHitTest == HTCLIENT) {
        POINT pt;
        ::GetCursorPos(&pt);
        ::ScreenToClient(g_hMainWnd, &pt);
        if (InRect(g_pvInputRc, pt)) { ::SetCursor(::LoadCursor(NULL, IDC_IBEAM)); return TRUE; }
        for (size_t i = 0; i < g_cards.size(); ++i) {
            const vector<SlotRect>& slots = g_cards[i].slots;
            for (size_t k = 0; k < slots.size(); ++k) {
                if (InRect(slots[k].rc, pt)) {
                    ::SetCursor(::LoadCursor(NULL, IDC_IBEAM));  // 标准文本光标
                    return TRUE;
                }
            }
        }
    }
    ::SetCursor(::LoadCursor(NULL, IDC_ARROW));  // 默认箭头
    return TRUE;
}

static void OnGetMinMaxInfo(MINMAXINFO* lpMMI) {
    // 最小窗口尺寸 = 内容完整所需基准 1080×480；可自由放大缩放
    lpMMI->ptMinTrackSize.x = SC(BAIQIN_CFG2_WIN_W);
    lpMMI->ptMinTrackSize.y = SC(BAIQIN_CFG2_WIN_H);
}


static void OnDestroy() {
    ::KillTimer(g_hMainWnd, 1);
    ::KillTimer(g_hMainWnd, 2);
    if (g_previewHwnd) {
        ::KillTimer(g_previewHwnd, 1);
        ::DestroyWindow(g_previewHwnd);
        g_previewHwnd = NULL;
    }
    ::PostQuitMessage(0);
}

// ============================================================================
// 主窗口窗口过程 + Win32 入口
// ============================================================================
static LRESULT CALLBACK MainWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = ::BeginPaint(hWnd, &ps);
        OnPaint(hdc);
        ::EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;  // 双缓冲自绘，不擦背景防闪烁
    case WM_LBUTTONDOWN: {
        POINT pt = { (int)(short)LOWORD(lParam), (int)(short)HIWORD(lParam) };
        OnLButtonDown((UINT)wParam, pt);
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT pt = { (int)(short)LOWORD(lParam), (int)(short)HIWORD(lParam) };
        OnLButtonUp((UINT)wParam, pt);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { (int)(short)LOWORD(lParam), (int)(short)HIWORD(lParam) };
        OnMouseMove((UINT)wParam, pt);
        return 0;
    }
    case WM_KEYDOWN:
        OnKeyDown((UINT)wParam, (UINT)(lParam & 0xFFFF), (UINT)((lParam >> 16) & 0xFFFF));
        return 0;
    case WM_CHAR:
        OnChar((UINT)wParam, 1, 0);
        return 0;
    case WM_IME_CHAR:
        OnImeChar((UINT)wParam);
        return 0;
    case WM_TIMER:
        OnTimer((UINT_PTR)wParam);
        return 0;
    case WM_KILLFOCUS:
        OnKillFocus();
        return 0;
    case WM_SETCURSOR:
        if (OnSetCursor((UINT)(LOWORD(lParam)))) return 0;  // 自绘输入框 IBeam
        break;
    case 0x02E0: {  // WM_DPICHANGED：DPI 动态切换时按系统建议矩形调整并重排
        UpdateDpiScale();
        RECT* pr = (RECT*)lParam;
        ::SetWindowPos(hWnd, NULL, pr->left, pr->top,
            pr->right - pr->left, pr->bottom - pr->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO:
        OnGetMinMaxInfo((MINMAXINFO*)lParam);
        return 0;
    case WM_DESTROY:
        OnDestroy();
        return 0;
    default:
        break;
    }
    return ::DefWindowProc(hWnd, msg, wParam, lParam);
}

// 窗口屏幕居中
static void CenterWindowOnScreen(HWND hWnd) {
    RECT wr;
    ::GetWindowRect(hWnd, &wr);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    int sx = ::GetSystemMetrics(SM_CXSCREEN), sy = ::GetSystemMetrics(SM_CYSCREEN);
    ::SetWindowPos(hWnd, NULL, (sx - w) / 2, (sy - h) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

// SAL 注解与 winbase.h 系统声明一致（消除 C28251 批注不一致警告）
int APIENTRY wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance,
                      _In_ LPWSTR lpCmdLine, _In_ int nCmdShow) {
    (void)hPrevInstance; (void)lpCmdLine;
    g_hInst = hInstance;

    // DPI 感知：高分辨率/换电脑多分辨率兼容——窗口与全部自绘控件随 DPI 清晰缩放
    ::SetProcessDPIAware();
    UpdateDpiScale();

    // 防重复启动：命名互斥体（非本地文件锁；同会话内仅允许一个实例）
    // 首个实例创建互斥体成功；后续实例 GetLastError()==ERROR_ALREADY_EXISTS 提示后退出
    HANDLE hSingle = CreateMutexW(NULL, TRUE, L"Local\\BaiqinSessionPopup2_SingleInstance");
    if (hSingle && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, L"柏钦会话弹窗配置工具已在运行！", L"提示", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    Gdiplus::GdiplusStartupInput in;
    Gdiplus::GdiplusStartup(&g_gdiToken, &in, NULL);

    // 注册主窗口类（k06 图标经 wc.hIcon/hIconSm 直接生效：桌面/任务栏/左上角）
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.hIcon = ::LoadIconW(hInstance, MAKEINTRESOURCE(IDI_ICON1));
    wc.hIconSm = ::LoadIconW(hInstance, MAKEINTRESOURCE(IDI_ICON1));
    wc.hCursor = ::LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = BAIQIN_CFG2_WND_CLASS;
    if (!RegisterClassExW(&wc)) {
        Gdiplus::GdiplusShutdown(g_gdiToken);
        g_gdiToken = 0;
        return 0;
    }

    // 标准 Win32 窗口边框：标题栏(图标+最小化+关闭) + 可自由缩放(WS_THICKFRAME)；无最大化
    g_hMainWnd = CreateWindowExW(0, BAIQIN_CFG2_WND_CLASS, BAIQIN_CFG2_WND_TITLE,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_THICKFRAME,
        CW_USEDEFAULT, CW_USEDEFAULT,
        SC(BAIQIN_CFG2_WIN_W), SC(BAIQIN_CFG2_WIN_H),
        NULL, NULL, hInstance, NULL);
    if (!g_hMainWnd) {
        Gdiplus::GdiplusShutdown(g_gdiToken);
        g_gdiToken = 0;
        return 0;
    }

    MainInitUI();
    CenterWindowOnScreen(g_hMainWnd);
    ::ShowWindow(g_hMainWnd, nCmdShow == SW_HIDE ? SW_HIDE : SW_SHOW);
    ::UpdateWindow(g_hMainWnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_gdiToken) {
        Gdiplus::GdiplusShutdown(g_gdiToken);
        g_gdiToken = 0;
    }
    return (int)msg.wParam;
}
