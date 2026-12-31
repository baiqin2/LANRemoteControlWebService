/*
 * ============================================================================
 *  BaiqinStaticGuiShell.cpp
 *  柏钦软件工作室 · 自绘图形化窗口外壳 静态库（.lib，无第三方库）
 * ----------------------------------------------------------------------------
 *  说明：
 *    - 原生 Win32 + GDI+ 自绘无边框窗口，不采用 Win32 原生窗口边框样式；
 *    - 分层窗口（WS_EX_LAYERED + UpdateLayeredWindow）渲染 32bpp ARGB，
 *      外围自绘四周连续柔和阴影，面板内容全部由本地位图提交；
 *    - 标题栏多彩渐变自绘，左上角不绘制图标与标题文字；
 *    - Windows 11 面板自绘小圆角，Windows 10 及以下面板直角；
 *    - DPI 感知（Per-Monitor V2，逐级降级）；
 *    - 对外为 C ABI 接口（见 BaiqinStaticGuiShell.h），命名带 Static 前缀，
 *      与动态加载 DLL 版隔离：
 *      BaiqinStaticGuiInit / BaiqinStaticGuiCreateFrame /
 *      BaiqinStaticGuiShutdown / BaiqinStaticGuiSetCallback；
 *    - 工程配置：Release | x64 | 静态 MT 链接。
 * ============================================================================
 */

#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <cstring>
#include "BaiqinStaticGuiShell.h"

// 右键菜单命令 ID
#define IDM_ABOUT_SELECTALL  101
#define IDM_ABOUT_COPY       102

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")

using namespace Gdiplus;

/* ---------------------------------------------------------------------------
 *  外观常量（逻辑像素，绘制时按 DPI 缩放）
 * ------------------------------------------------------------------------ */
static const INT kTitleBarHeight = 40;   // 标题栏高度
static const INT kButtonWidth    = 46;   // 标题栏按钮宽度
static const INT kResizeBorder   = 6;    // 面板边缘缩放命中厚度
static const INT kMinPanelW      = 360;  // 面板（业务区）最小宽度
static const INT kMinPanelH      = 260;  // 面板（业务区）最小高度
static const INT kShadowMargin   = 24;  // 外围阴影边距
static const INT kShadowLayers   = 8;    // 阴影叠层数量
static const INT kShadowAlphaMax = 38;   // 阴影峰值不透明度
static const INT kWin11Radius    = 8;    // Win11 面板小圆角半径

// 冷彩配色（对齐参考图）：浅蓝 → 天蓝 → 柠檬黄绿 → 薄荷 → 青 → 蓝紫
static const Color kPalette[6] = {
    Color(166, 198, 242), Color(183, 216, 240), Color(230, 242, 154),
    Color(162, 232, 184), Color(143, 217, 210), Color(151, 169, 236)
};
static const INT kPaletteCount = 6;

/* ---------------------------------------------------------------------------
 *  标题栏按钮枚举
 * ------------------------------------------------------------------------ */
enum CaptionButton
{
    BtnNone = 0,
    BtnMin,
    BtnMax,
    BtnClose
};

/* ---------------------------------------------------------------------------
 *  信息行布局（供文本选择命中与高亮重绘，面板内坐标）
 * ------------------------------------------------------------------------ */
struct InfoRow
{
    std::wstring      text;
    RectF             rect;      // 值文本命中矩形（贴合文字实际宽）
    std::vector<REAL> prefixW;   // 前缀宽度：prefixW[k]=前 k 字符排版宽
    REAL              totalW;     // 整串实际排版宽（像素）
    REAL              x;
    REAL              y;
    REAL              h;
    INT               size;
    bool              isLink;
};

/* ---------------------------------------------------------------------------
 *  窗口附属数据（挂在 GWLP_USERDATA）
 * ------------------------------------------------------------------------ */
struct FrameData
{
    HWND          hWnd;
    INT           dpi;
    bool          maximized;
    bool          isWin11;
    CaptionButton hover;
    INT           margin;    // 阴影边距（像素）
    INT           panelW;     // 面板（业务内容区）宽度（像素）
    INT           panelH;     // 面板高度（像素）
    Rect          btnMin;
    Rect          btnMax;
    Rect          btnClose;
    Rect          linkBtn[2]; // 底部业务区跳转按钮（GitHub / Gitee），面板内坐标
    int           linkHover;  // 悬停的业务区按钮索引，-1 表示无

    std::vector<InfoRow> rows;      // 信息行布局表
    bool          selecting;         // 左键拖动选择中
    int           selRow;           // 选区所在行，-1 表示无
    int           selStart;          // 选区起点字符（小）
    int           selEnd;            // 选区终点字符（大，不含）
    int           selAnchor;         // 拖动锚点字符
    int           menuRow;           // 右键菜单关联行，-1 表示无
    bool          suppressDown;       // 菜单关闭后忽略一次左键按下（防穿透）
};

// 静态库专用窗口类名，与 DLL 版隔离，避免同进程重复注册
static const wchar_t kFrameClassName[] = L"BaiqinStaticFrameWindowClass";

/* ---------------------------------------------------------------------------
 *  库内运行状态（编译单元内 static，不对外暴露）
 * ------------------------------------------------------------------------ */
static HINSTANCE g_hModule  = nullptr;  // 宿主模块句柄（Init 传入）
static HICON     g_hIcon    = nullptr;  // 窗口图标（宿主加载，库内只持有不销毁）
static ULONG_PTR g_gdiToken = 0;        // GDI+ 令牌
static bool      g_inited   = false;
static HWND      g_hWnd     = nullptr;
static HCURSOR   g_handCursor = nullptr; // 业务区按钮悬停手型光标
static HCURSOR   g_beamCursor = nullptr; // 信息文本区 IBEAM 光标
static INT       g_panelW   = 720;      // 面板业务区默认宽（逻辑像素）
static INT       g_panelH   = 460;      // 面板业务区默认高（逻辑像素）

// 宿主事件回调（未注册时为 nullptr）及其私有回传指针
static PFN_BaiqinStaticGuiEventCallback g_eventCb       = nullptr;
static LPVOID                           g_eventUserData = nullptr;

// 关于窗口业务区内容（库内自存宽字符串，顺序与 BaiqinStaticAboutInfo 字段对应）
enum AboutField
{
    AB_PRODUCT = 0, AB_VERSION, AB_ORG, AB_AUTHOR, AB_QQ,
    AB_BILIBILI, AB_COPYRIGHT, AB_LICENSE, AB_REPO_GH, AB_REPO_GITEE,
    AB_TITLE, AB_FIELD_COUNT
};
static std::wstring g_about[AB_FIELD_COUNT];

/* ---------------------------------------------------------------------------
 *  工具函数
 * ------------------------------------------------------------------------ */

// 逻辑像素按当前 DPI 缩放
static INT ScaleByDpi(INT value, INT dpi)
{
    return MulDiv(value, dpi, 96);
}

// 读取系统内部版本号（区分 Win11 / Win10），走 ntdll RtlGetVersion
static DWORD GetSystemBuildNumber()
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) return 0;

    typedef LONG(WINAPI * PFN_RtlGetVersion)(OSVERSIONINFOW*);
    PFN_RtlGetVersion pfn = (PFN_RtlGetVersion)GetProcAddress(ntdll, "RtlGetVersion");
    if (pfn == nullptr) return 0;

    OSVERSIONINFOW info;
    ZeroMemory(&info, sizeof(info));
    info.dwOSVersionInfoSize = sizeof(info);
    if (pfn(&info) == 0)
    {
        return info.dwBuildNumber;
    }
    return 0;
}

// 开启 DPI 感知：优先 Per-Monitor V2，逐级降级
static void EnableDpiAwareness()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != nullptr)
    {
        typedef BOOL(WINAPI * PFN_SetProcessDpiAwarenessContext)(DPI_AWARENESS_CONTEXT);
        PFN_SetProcessDpiAwarenessContext pfn =
            (PFN_SetProcessDpiAwarenessContext)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (pfn != nullptr && pfn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        {
            return;
        }
    }

    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore != nullptr)
    {
        typedef HRESULT(WINAPI * PFN_SetProcessDpiAwareness)(int);
        PFN_SetProcessDpiAwareness pfn =
            (PFN_SetProcessDpiAwareness)GetProcAddress(shcore, "SetProcessDpiAwareness");
        if (pfn != nullptr) pfn(2);
        FreeLibrary(shcore);
        return;
    }

    SetProcessDPIAware();
}

// 解析命令行中的 --width / --height（逻辑像素），越界或缺失时保留默认值
static void ParseCommandLine(LPCWSTR cmdLine)
{
    if (cmdLine == nullptr || *cmdLine == L'\0') return;

    WCHAR buf[1024];
    wcsncpy_s(buf, cmdLine, _TRUNCATE);

    LPWSTR argv[16] = { nullptr };
    int argc = 0;
    LPWSTR p = buf;
    while (*p != L'\0' && argc < 16)
    {
        while (*p == L' ' || *p == L'\t') ++p;
        if (*p == L'\0') break;
        argv[argc++] = p;
        while (*p != L'\0' && *p != L' ' && *p != L'\t') ++p;
        if (*p != L'\0') { *p = L'\0'; ++p; }
    }

    for (int i = 0; i < argc; ++i)
    {
        if (wcscmp(argv[i], L"--width") == 0 && i + 1 < argc)
        {
            int v = _wtoi(argv[i + 1]);
            if (v >= kMinPanelW) g_panelW = v;
            ++i;
        }
        else if (wcscmp(argv[i], L"--height") == 0 && i + 1 < argc)
        {
            int v = _wtoi(argv[i + 1]);
            if (v >= kMinPanelH) g_panelH = v;
            ++i;
        }
    }
}

// 向宿主回调通知事件；返回 0 放行，非 0 取消（仅关闭请求可取消）
static int GuiNotifyEvent(BaiqinStaticGuiEvent ev, HWND hWnd, LPARAM lParam)
{
    if (g_eventCb == nullptr) return 0;
    return g_eventCb(ev, hWnd, lParam, g_eventUserData);
}

// 计算标题栏三个按钮的命中矩形（面板内坐标，原点为面板左上角）
static void LayoutCaptionButtons(FrameData* data, INT panelWidth)
{
    INT btnW   = ScaleByDpi(kButtonWidth, data->dpi);
    INT titleH = ScaleByDpi(kTitleBarHeight, data->dpi);

    data->btnClose = Rect(panelWidth - btnW, 0, btnW, titleH);
    data->btnMin   = Rect(panelWidth - btnW * 2, 0, btnW, titleH);
    data->btnMax   = Rect(0, 0, 0, 0);   // 最大化按钮已移除, 矩形归零不参与命中/绘制
}

// 命中检测：返回鼠标所在的标题栏按钮（面板内坐标）
static CaptionButton HitTestButton(const FrameData* data, INT x, INT y)
{
    Point pt(x, y);
    if (data->btnClose.Contains(pt)) return BtnClose;
    if (data->btnMax.Contains(pt))    return BtnMax;
    if (data->btnMin.Contains(pt))    return BtnMin;
    return BtnNone;
}

// 向路径追加一个（可能直角的）圆角矩形
static void AddRoundedRectPath(GraphicsPath& path, const RectF& rect, REAL radius)
{
    if (radius <= 0.0f)
    {
        path.AddRectangle(rect);
        return;
    }

    REAL x = rect.X;
    REAL y = rect.Y;
    REAL w = rect.Width;
    REAL h = rect.Height;
    REAL r = radius;
    if (r > w / 2.0f) r = w / 2.0f;
    if (r > h / 2.0f) r = h / 2.0f;

    path.AddArc(x, y, r, r, 180.0f, 90.0f);
    path.AddArc(x + w - r, y, r, r, 270.0f, 90.0f);
    path.AddArc(x + w - r, y + h - r, r, r, 0.0f, 90.0f);
    path.AddArc(x, y + h - r, r, r, 90.0f, 90.0f);
    path.CloseFigure();
}

/* ---------------------------------------------------------------------------
 *  绘制：外围阴影（多层半透明黑圆角矩形叠加，模拟柔和扩散）
 * ------------------------------------------------------------------------ */
static void DrawShadow(Graphics& graphics, const RectF& panel, REAL radius, INT margin, REAL yOffset)
{
    for (INT i = kShadowLayers; i >= 1; --i)
    {
        REAL expand = (REAL)i / (REAL)kShadowLayers * (REAL)margin;
        INT alpha  = (INT)((REAL)kShadowAlphaMax * (1.0f - (REAL)i / (REAL)kShadowLayers));
        if (alpha < 4) alpha = 4;

        RectF sh = panel;
        sh.Inflate(expand, expand);
        sh.Y += yOffset; // 阴影整体略向下偏移，上淡下深更自然

        GraphicsPath path;
        AddRoundedRectPath(path, sh, radius + expand);

        SolidBrush shadowBrush(Color(alpha, 45, 45, 45));
        graphics.FillPath(&shadowBrush, &path);
    }
}

/* ---------------------------------------------------------------------------
 *  绘制：标题栏按钮图标
 * ------------------------------------------------------------------------ */
static void DrawCaptionIcon(Graphics& graphics, const Rect& rect, CaptionButton button,
                            CaptionButton hover, INT dpi)
{
    bool isClose = (button == BtnClose);
    bool hot     = (hover == button);

    if (hot)
    {
        Color hotColor = isClose ? Color(232, 17, 35) : Color(255, 255, 255, 90);
        SolidBrush hotBrush(hotColor);
        graphics.FillRectangle(&hotBrush, rect);
    }

    Color iconColor = (isClose && hot) ? Color(255, 255, 255) : Color(58, 63, 77);
    Pen iconPen(iconColor, 1.2f);
    iconPen.SetLineCap(LineCapFlat, LineCapFlat, DashCapFlat);

    INT cx = rect.GetLeft() + rect.Width / 2;
    INT cy = rect.GetTop() + rect.Height / 2;
    INT len = ScaleByDpi(10, dpi);
    INT half = len / 2;

    switch (button)
    {
        case BtnMin:
            graphics.DrawLine(&iconPen, cx - half, cy, cx + half, cy);
            break;
        case BtnMax:
            graphics.DrawRectangle(&iconPen, cx - half, cy - half, len, len);
            break;
        case BtnClose:
            graphics.DrawLine(&iconPen, cx - half, cy - half, cx + half, cy + half);
            graphics.DrawLine(&iconPen, cx + half, cy - half, cx - half, cy + half);
            break;
        default:
            break;
    }
}

/* ---------------------------------------------------------------------------
 *  文本 / 业务区按钮绘制辅助
 * ------------------------------------------------------------------------ */

// 系统默认 UI 字体（跟随系统字体）；取消息框字体，失败回退通用无衬线
static const FontFamily* GetSystemFontFamily()
{
    static FontFamily* family = nullptr;
    static bool tried = false;
    if (tried) return family;
    tried = true;

    NONCLIENTMETRICSW ncm;
    ZeroMemory(&ncm, sizeof(ncm));
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
    {
        FontFamily* f = new FontFamily(ncm.lfMessageFont.lfFaceName);
        if (f->GetLastStatus() == Ok)
        {
            family = f;
        }
        else
        {
            delete f;
            family = nullptr;
        }
    }
    if (family == nullptr) family = (FontFamily*)FontFamily::GenericSansSerif();
    return family;
}

// 彩虹调色板（逐字循环取色）
static const Color kRainbow[8] = {
    Color(220, 38, 38),   // 红
    Color(234, 88, 12),   // 橙
    Color(202, 138, 4),   // 黄
    Color(22, 163, 74),   // 绿
    Color(8, 145, 178),   // 青
    Color(37, 99, 235),   // 蓝
    Color(124, 58, 237),  // 紫
    Color(190, 24, 93)    // 品红
};

static void DrawText(Graphics& graphics, const WCHAR* text, REAL x, REAL y, REAL w, REAL h,
                     INT size, bool bold, const Color& color, StringAlignment align)
{
    if (text == nullptr || text[0] == L'\0' || w <= 0.0f || h <= 0.0f) return;

    const FontFamily* family = GetSystemFontFamily();
    Font font(family, (REAL)size, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
    SolidBrush brush(color);
    StringFormat fmt;
    fmt.SetAlignment(align);
    fmt.SetLineAlignment(StringAlignmentCenter);
    graphics.DrawString(text, -1, &font, RectF(x, y, w, h), &fmt, &brush);
}

// 逐字彩虹标题：整串按总宽水平居中，每个字轮换调色板颜色
static void DrawRainbowTitle(Graphics& graphics, const WCHAR* text, REAL centerX,
                             REAL y, REAL h, INT size, bool bold)
{
    if (text == nullptr || text[0] == L'\0') return;

    const FontFamily* family = GetSystemFontFamily();
    Font font(family, (REAL)size, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentCenter);

    RectF measureBox(0.0f, 0.0f, 10000.0f, 1000.0f);
    REAL total = 0.0f;
    for (const WCHAR* p = text; *p != L'\0'; ++p)
    {
        RectF box;
        graphics.MeasureString(p, 1, &font, measureBox, &box);
        total += box.Width;
    }

    REAL x = centerX - total / 2.0f;
    int idx = 0;
    for (const WCHAR* p = text; *p != L'\0'; ++p, ++idx)
    {
        RectF box;
        graphics.MeasureString(p, 1, &font, measureBox, &box);
        SolidBrush brush(kRainbow[idx % 8]);
        graphics.DrawString(p, 1, &font, RectF(x, y, box.Width, h), &fmt, &brush);
        x += box.Width;
    }
}

// 绘制业务区跳转按钮（圆角 + 主色底 + 白字居中）
static void DrawLinkButton(Graphics& graphics, const RectF& rect, const WCHAR* text, bool hot)
{
    Color bg = hot ? Color(29, 78, 216) : Color(37, 99, 235);
    GraphicsPath path;
    AddRoundedRectPath(path, rect, 6.0f);
    SolidBrush brush(bg);
    graphics.FillPath(&brush, &path);
    DrawText(graphics, text, rect.X, rect.Y, rect.Width, rect.Height, 12, true,
             Color(255, 255, 255), StringAlignmentCenter);
}

// 业务区按钮命中：返回 0=GitHub, 1=Gitee，-1=无
static int HitTestLink(const FrameData* data, INT x, INT y)
{
    Point pt(x, y);
    if (data->linkBtn[1].Contains(pt)) return 1;
    if (data->linkBtn[0].Contains(pt)) return 0;
    return -1;
}

// 信息行命中：返回行索引，-1=无
static int HitTestInfoRow(const FrameData* data, INT x, INT y)
{
    for (size_t i = 0; i < data->rows.size(); ++i)
    {
        const InfoRow& r = data->rows[i];
        if (x >= r.rect.X && x <= r.rect.X + r.rect.Width &&
            y >= r.rect.Y && y <= r.rect.Y + r.rect.Height)
        {
            return (int)i;
        }
    }
    return -1;
}

// 命中某行时，按 x 定位字符索引（前缀宽度累积，与整串排版一致）
static int CharIndexAt(const InfoRow& r, INT x)
{
    int n = (int)r.prefixW.size() - 1;
    if (n <= 0) return 0;
    REAL rel = (REAL)x - r.x;
    if (rel <= 0.0f) return 0;
    for (int i = 0; i < n; ++i)
    {
        if (rel < r.prefixW[i + 1]) return i;
    }
    return n - 1;
}

// 把宽字符串写入剪贴板（CF_UNICODETEXT）
static bool CopyToClipboard(HWND hWnd, const std::wstring& text)
{
    if (text.empty()) return false;
    if (!OpenClipboard(hWnd)) return false;

    EmptyClipboard();
    SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem == nullptr)
    {
        CloseClipboard();
        return false;
    }
    LPWSTR p = (LPWSTR)GlobalLock(hMem);
    if (p != nullptr)
    {
        std::memcpy(p, text.c_str(), bytes);
        GlobalUnlock(hMem);
    }
    SetClipboardData(CF_UNICODETEXT, hMem);
    CloseClipboard();
    return true;
}

/* ---------------------------------------------------------------------------
 *  绘制：关于窗口业务区（标题栏标题 + 信息行 + 底部跳转按钮）
 * ------------------------------------------------------------------------ */
// 绘制一段子串（整串自然排版，Near 对齐，段内字距与整串一致）
static void DrawSegment(Graphics& graphics, const Font& font, const StringFormat& fmt,
                        const std::wstring& text, int a, int b, REAL x, REAL y,
                        REAL h, const Color& color)
{
    if (b <= a || a >= (int)text.size()) return;
    std::wstring seg = text.substr(a, b - a);
    SolidBrush brush(color);
    RectF box(x, y, 10000.0f, h);
    graphics.DrawString(seg.c_str(), -1, &font, box, &fmt, &brush);
}

// 绘制信息行值文本：选区高亮蓝底白字，未选部分保持原色（分段整串排版，避免拉长）
static void DrawInfoRowValue(Graphics& graphics, const InfoRow& row,
                             int selStart, int selEnd)
{
    const FontFamily* family = GetSystemFontFamily();
    Font font(family, (REAL)row.size, FontStyleRegular, UnitPixel);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentCenter);

    Color base = row.isLink ? Color(37, 99, 235) : Color(58, 63, 77);
    int n = (int)row.text.size();

    bool hasSel = selEnd > selStart && selStart >= 0 && selEnd <= n &&
                  (int)row.prefixW.size() == n + 1;
    if (!hasSel)
    {
        SolidBrush brush(base);
        graphics.DrawString(row.text.c_str(), -1, &font, row.rect, &fmt, &brush);
        return;
    }

    // 选中段连续高亮背景（按前缀宽度区间）
    REAL sx = row.x + row.prefixW[selStart];
    REAL sw = row.prefixW[selEnd] - row.prefixW[selStart];
    SolidBrush bg(Color(37, 99, 235));
    graphics.FillRectangle(&bg, RectF(sx, row.y, sw, row.h));

    // 三段：未选前缀 / 选中段(白字) / 未选后缀
    DrawSegment(graphics, font, fmt, row.text, 0, selStart, row.x, row.y, row.h, base);
    DrawSegment(graphics, font, fmt, row.text, selStart, selEnd,
                row.x + row.prefixW[selStart], row.y, row.h, Color(255, 255, 255));
    DrawSegment(graphics, font, fmt, row.text, selEnd, n,
                row.x + row.prefixW[selEnd], row.y, row.h, base);
}

static void DrawAboutContent(Graphics& graphics, const RectF& panel, FrameData* data)
{
    INT dpi     = data->dpi;
    REAL padX   = (REAL)ScaleByDpi(28, dpi);
    REAL titleH = (REAL)ScaleByDpi(kTitleBarHeight, dpi);
    REAL panelW = panel.Width;
    REAL panelH = panel.Height;

    REAL y = titleH + (REAL)ScaleByDpi(20, dpi);

    // 大标题产品名（逐字彩虹，水平居中）
    if (!g_about[AB_PRODUCT].empty())
    {
        DrawRainbowTitle(graphics, g_about[AB_PRODUCT].c_str(), panelW / 2.0f, y,
                         (REAL)ScaleByDpi(28, dpi), 16, true);
        y += (REAL)ScaleByDpi(30, dpi);
    }

    // 版本号（水平居中）
    if (!g_about[AB_VERSION].empty())
    {
        DrawText(graphics, g_about[AB_VERSION].c_str(), padX, y, panelW - 2.0f * padX,
                 (REAL)ScaleByDpi(22, dpi), 12, false, Color(110, 116, 130), StringAlignmentCenter);
        y += (REAL)ScaleByDpi(28, dpi);
    }

    // 分隔线
    Pen linePen(Color(228, 231, 238), 1.0f);
    graphics.DrawLine(&linePen, padX, y, panelW - padX, y);
    y += (REAL)ScaleByDpi(16, dpi);

    // 信息行
    struct Row { const WCHAR* label; int field; };
    Row rows[] = {
        { L"主体",   AB_ORG },
        { L"作者",   AB_AUTHOR },
        { L"QQ",     AB_QQ },
        { L"B站",    AB_BILIBILI },
        { L"版权",   AB_COPYRIGHT },
        { L"协议",   AB_LICENSE },
        { L"GitHub", AB_REPO_GH },
        { L"Gitee",  AB_REPO_GITEE }
    };
    REAL labelW = (REAL)ScaleByDpi(72, dpi);
    REAL rowH   = (REAL)ScaleByDpi(27, dpi);
    const FontFamily* family = GetSystemFontFamily();
    Font rowFont(family, 12.0f, FontStyleRegular, UnitPixel);
    RectF measureBox(0.0f, 0.0f, 10000.0f, 1000.0f);

    data->rows.clear();
    for (int i = 0; i < _countof(rows); ++i)
    {
        const std::wstring& val = g_about[rows[i].field];
        if (val.empty()) continue;
        DrawText(graphics, rows[i].label, padX, y, labelW, rowH, 12, false,
                 Color(130, 136, 150), StringAlignmentNear);

        bool isLink = (rows[i].field == AB_REPO_GH || rows[i].field == AB_REPO_GITEE);
        REAL vx = padX + labelW;
        REAL vw = panelW - 2.0f * padX - labelW;

        InfoRow ir;
        ir.text  = val;
        ir.x     = vx;
        ir.y     = y;
        ir.h     = rowH;
        ir.size  = 12;
        ir.isLink= isLink;

        // 整串实际排版宽，命中区贴合文字（超出行宽时截断）
        RectF fullBox;
        graphics.MeasureString(val.c_str(), -1, &rowFont, measureBox, &fullBox);
        ir.totalW = fullBox.Width;
        REAL hitW = (ir.totalW < vw) ? ir.totalW : vw;
        ir.rect  = RectF(vx, y, hitW, rowH);

        // 前缀宽度累积（与整串排版一致），用于字符级定位与选区边界
        ir.prefixW.push_back(0.0f);
        for (size_t k = 1; k <= val.size(); ++k)
        {
            RectF pb;
            graphics.MeasureString(val.substr(0, (int)k).c_str(), -1, &rowFont,
                                   measureBox, &pb);
            ir.prefixW.push_back(pb.Width);
        }

        int rowIdx = (int)data->rows.size();
        data->rows.push_back(ir);

        int selStart = 0, selEnd = 0;
        if (data->selRow == rowIdx)
        {
            selStart = data->selStart;
            selEnd   = data->selEnd;
        }
        DrawInfoRowValue(graphics, data->rows[rowIdx], selStart, selEnd);
        y += rowH;
    }

    // 底部跳转按钮（右对齐；linkBtn[0]=GitHub, linkBtn[1]=Gitee）
    REAL btnW = (REAL)ScaleByDpi(128, dpi);
    REAL btnH = (REAL)ScaleByDpi(34, dpi);
    REAL gap  = (REAL)ScaleByDpi(12, dpi);
    REAL by   = panelH - (REAL)ScaleByDpi(24, dpi) - btnH;

    bool hasGh    = !g_about[AB_REPO_GH].empty();
    bool hasGitee = !g_about[AB_REPO_GITEE].empty();

    REAL bx = panelW - padX - btnW;
    if (hasGitee)
    {
        RectF r(bx, by, btnW, btnH);
        data->linkBtn[1] = Rect((INT)r.X, (INT)r.Y, (INT)r.Width, (INT)r.Height);
        DrawLinkButton(graphics, r, L"Gitee 镜像", data->linkHover == 1);
        bx -= btnW + gap;
    }
    else
    {
        data->linkBtn[1] = Rect(0, 0, 0, 0);
    }
    if (hasGh)
    {
        RectF r(bx, by, btnW, btnH);
        data->linkBtn[0] = Rect((INT)r.X, (INT)r.Y, (INT)r.Width, (INT)r.Height);
        DrawLinkButton(graphics, r, L"GitHub 仓库", data->linkHover == 0);
    }
    else
    {
        data->linkBtn[0] = Rect(0, 0, 0, 0);
    }
}

/* ---------------------------------------------------------------------------
 *  绘制：面板主体（面板内坐标，原点 0,0）
 * ------------------------------------------------------------------------ */
static void FillPanel(Graphics& graphics, const RectF& panel, REAL radius, FrameData* data)
{
    GraphicsPath body;
    AddRoundedRectPath(body, panel, radius);

    // 面板白底
    SolidBrush clientBg(Color(255, 255, 255, 255));
    graphics.FillPath(&clientBg, &body);

    // 裁剪到面板形状后绘制标题栏与内容，避免越出圆角
    graphics.SetClip(&body);

    INT titleH = ScaleByDpi(kTitleBarHeight, data->dpi);

    // 标题栏：多段水平冷彩渐变
    RectF titleRect(0.0f, 0.0f, panel.Width, (REAL)titleH);
    LinearGradientBrush titleBrush(titleRect, kPalette[0], kPalette[kPaletteCount - 1],
                                   LinearGradientModeHorizontal);
    REAL positions[kPaletteCount];
    for (INT i = 0; i < kPaletteCount; ++i)
    {
        positions[i] = (REAL)i / (REAL)(kPaletteCount - 1);
    }
    titleBrush.SetInterpolationColors(kPalette, positions, kPaletteCount);
    graphics.FillRectangle(&titleBrush, titleRect);

    // 标题栏底部高光细线
    Pen highlightPen(Color(255, 255, 255, 120), 1.0f);
    graphics.DrawLine(&highlightPen, 0.0f, (REAL)(titleH - 1), panel.Width, (REAL)(titleH - 1));

    // 标题栏按钮（最大化已移除, 仅保留最小化 / 关闭）
    DrawCaptionIcon(graphics, data->btnMin,   BtnMin,   data->hover, data->dpi);
    DrawCaptionIcon(graphics, data->btnClose,  BtnClose,  data->hover, data->dpi);

    // 业务区（标题栏标题 + 信息行 + 底部跳转按钮），仍在面板裁剪范围内
    DrawAboutContent(graphics, panel, data);

    graphics.ResetClip();
}

/* ---------------------------------------------------------------------------
 *  分层窗口渲染：32bpp ARGB 位图 → UpdateLayeredWindow 一次提交
 * ------------------------------------------------------------------------ */
static void RenderLayered(HWND hWnd, FrameData* data)
{
    RECT rc;
    GetClientRect(hWnd, &rc);
    INT totalW = rc.right  - rc.left;
    INT totalH = rc.bottom - rc.top;
    if (totalW <= 0 || totalH <= 0) return;

    INT margin = data->maximized ? 0 : data->margin;
    INT panelW = totalW - 2 * margin;
    INT panelH = totalH - 2 * margin;
    bool panelValid = (panelW > 0 && panelH > 0);
    if (panelValid)
    {
        data->panelW = panelW;
        data->panelH = panelH;
    }

    HDC screen = GetDC(hWnd);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = totalW;
    bmi.bmiHeader.biHeight      = -totalH; // 自上而下
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hBmp == nullptr) { ReleaseDC(hWnd, screen); return; }

    HDC memDc = CreateCompatibleDC(screen);
    HBITMAP oldBmp = (HBITMAP)SelectObject(memDc, hBmp);
    if (bits != nullptr) ZeroMemory(bits, (SIZE_T)totalW * totalH * 4);

    Graphics graphics(memDc);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    REAL radius = data->isWin11 ? (REAL)ScaleByDpi(kWin11Radius, data->dpi) : 0.0f;

    if (panelValid)
    {
        RectF panel((REAL)margin, (REAL)margin, (REAL)panelW, (REAL)panelH);

        // 先画外围阴影，再平移到面板原点画主体
        if (!data->maximized)
        {
            REAL yOffset = (REAL)ScaleByDpi(3, data->dpi);
            DrawShadow(graphics, panel, radius, margin, yOffset);
        }

        graphics.TranslateTransform(panel.X, panel.Y);
        RectF panelLocal(0.0f, 0.0f, panel.Width, panel.Height);
        FillPanel(graphics, panelLocal, radius, data);
        graphics.ResetTransform();
    }
    // 面板无效时位图保持全透明并照常提交，覆盖掉上一帧残留
    graphics.Flush();

    SIZE  sz  = { totalW, totalH };
    POINT src = { 0, 0 };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    // pptDst 传 nullptr：渲染只提交位图，不改变窗口当前屏幕位置
    UpdateLayeredWindow(hWnd, screen, nullptr, &sz, memDc, &src, 0, &blend, ULW_ALPHA);

    SelectObject(memDc, oldBmp);
    DeleteObject(hBmp);
    DeleteDC(memDc);
    ReleaseDC(hWnd, screen);
}

/* ---------------------------------------------------------------------------
 *  窗口过程
 * ------------------------------------------------------------------------ */
static LRESULT CALLBACK FrameWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    FrameData* data = (FrameData*)GetWindowLongPtrW(hWnd, GWLP_USERDATA);

    switch (message)
    {
        case WM_CREATE:
        {
            FrameData* self = new FrameData();
            self->hWnd      = hWnd;
            self->dpi       = (INT)GetDpiForWindow(hWnd);
            self->maximized = false;
            self->isWin11   = (GetSystemBuildNumber() >= 22000);
            self->hover     = BtnNone;
            self->linkHover = -1;
            self->margin    = ScaleByDpi(kShadowMargin, self->dpi);
            self->panelW    = 0;
            self->panelH    = 0;
            self->selecting = false;
            self->selRow    = -1;
            self->selStart  = 0;
            self->selEnd    = 0;
            self->selAnchor = 0;
            self->menuRow   = -1;
            self->suppressDown = false;
            SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)self);

            RECT rc;
            GetClientRect(hWnd, &rc);
            LayoutCaptionButtons(self, rc.right - rc.left - 2 * self->margin);
            return 0;
        }

        case WM_DPICHANGED:
        {
            if (data != nullptr)
            {
                data->dpi    = (INT)LOWORD(wParam);
                data->margin = ScaleByDpi(kShadowMargin, data->dpi);
                RECT rc;
                GetClientRect(hWnd, &rc);
                LayoutCaptionButtons(data, (rc.right - rc.left) - 2 * data->margin);
                RenderLayered(hWnd, data);
            }
            return 0;
        }

        case WM_SIZE:
        {
            if (data != nullptr)
            {
                data->maximized = (wParam == SIZE_MAXIMIZED);
                RECT rc;
                GetClientRect(hWnd, &rc);
                INT m = data->maximized ? 0 : data->margin;
                LayoutCaptionButtons(data, (rc.right - rc.left) - 2 * m);
                RenderLayered(hWnd, data);
            }
            return 0;
        }

        case WM_GETMINMAXINFO:
        {
            if (data != nullptr)
            {
                PMINMAXINFO mmi = (PMINMAXINFO)lParam;
                INT minW = ScaleByDpi(kMinPanelW, data->dpi) + 2 * data->margin;
                INT minH = ScaleByDpi(kMinPanelH, data->dpi) + 2 * data->margin;
                mmi->ptMinTrackSize.x = minW;
                mmi->ptMinTrackSize.y = minH;
            }
            return 0;
        }

        case WM_NCLBUTTONDOWN:
        {
            // 仅标题栏由此处发起拖动；边框缩放命中（HTTOP/LEFT/...）交默认过程处理
            if (data != nullptr && wParam == HTCAPTION)
            {
                ReleaseCapture();
                DefWindowProcW(hWnd, WM_NCLBUTTONDOWN, HTCAPTION, lParam);
                return 0;
            }
            break;
        }

        case WM_NCCALCSIZE:
        {
            // 移除原生非客户区，整窗交给自绘
            return 0;
        }

        case WM_NCHITTEST:
        {
            if (data == nullptr) break;

            POINT pt;
            pt.x = GET_X_LPARAM(lParam);
            pt.y = GET_Y_LPARAM(lParam);
            ScreenToClient(hWnd, &pt);

            INT margin = data->maximized ? 0 : data->margin;
            pt.x -= margin;
            pt.y -= margin;

            // 阴影边距区域：鼠标穿透，不参与拖动 / 缩放 / 命中
            if (pt.x < 0 || pt.y < 0 || pt.x >= data->panelW || pt.y >= data->panelH)
            {
                return HTTRANSPARENT;
            }

            INT thickness = ScaleByDpi(kResizeBorder, data->dpi);

            if (!data->maximized)
            {
                if (pt.x < thickness && pt.y < thickness)             return HTTOPLEFT;
                if (pt.x > data->panelW - thickness && pt.y < thickness) return HTTOPRIGHT;
                if (pt.x < thickness && pt.y > data->panelH - thickness) return HTBOTTOMLEFT;
                if (pt.x > data->panelW - thickness && pt.y > data->panelH - thickness) return HTBOTTOMRIGHT;
                if (pt.x < thickness)                                  return HTLEFT;
                if (pt.x > data->panelW - thickness)                   return HTRIGHT;
                if (pt.y < thickness)                                  return HTTOP;
                if (pt.y > data->panelH - thickness)                   return HTBOTTOM;
            }

            INT titleH = ScaleByDpi(kTitleBarHeight, data->dpi);
            if (pt.y < titleH)
            {
                if (HitTestButton(data, pt.x, pt.y) != BtnNone) return HTCLIENT;
                return HTCAPTION; // 标题栏拖动移动窗口
            }
            return HTCLIENT;
        }

        case WM_SETCURSOR:
        {
            if (data != nullptr)
            {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hWnd, &pt);
                INT margin = data->maximized ? 0 : data->margin;
                pt.x -= margin;
                pt.y -= margin;
                if (HitTestLink(data, pt.x, pt.y) >= 0)
                {
                    if (g_handCursor != nullptr) SetCursor(g_handCursor);
                    return TRUE;
                }
                if (HitTestInfoRow(data, pt.x, pt.y) >= 0)
                {
                    if (g_beamCursor != nullptr) SetCursor(g_beamCursor);
                    return TRUE;
                }
            }
            return DefWindowProcW(hWnd, message, wParam, lParam);
        }

        case WM_MOUSEMOVE:
        {
            if (data == nullptr) break;
            INT margin = data->maximized ? 0 : data->margin;
            INT x = GET_X_LPARAM(lParam) - margin;
            INT y = GET_Y_LPARAM(lParam) - margin;
            CaptionButton hit  = HitTestButton(data, x, y);
            int link           = HitTestLink(data, x, y);

            bool changed = (hit != data->hover) || (link != data->linkHover);
            data->hover     = hit;
            data->linkHover = link;
            if (changed) RenderLayered(hWnd, data);

            if (data->selecting && data->selRow >= 0)
            {
                int row = HitTestInfoRow(data, x, y);
                if (row == data->selRow && row < (int)data->rows.size())
                {
                    int idx = CharIndexAt(data->rows[row], x);
                    if (idx < data->selAnchor)
                    {
                        // 反向（从右往左）拖选：右端锚点字符也要纳入选区，边界取 anchor+1（右开）
                        data->selStart = idx;
                        data->selEnd   = data->selAnchor + 1;
                    }
                    else
                    {
                        data->selStart = data->selAnchor;
                        data->selEnd   = idx + 1;
                    }
                    RenderLayered(hWnd, data);
                }
            }

            TRACKMOUSEEVENT track;
            track.cbSize    = sizeof(TRACKMOUSEEVENT);
            track.dwFlags   = TME_LEAVE;
            track.hwndTrack = hWnd;
            TrackMouseEvent(&track);
            return 0;
        }

        case WM_MOUSELEAVE:
        {
            if (data != nullptr && (data->hover != BtnNone || data->linkHover != -1))
            {
                data->hover     = BtnNone;
                data->linkHover = -1;
                RenderLayered(hWnd, data);
            }
            return 0;
        }

        case WM_LBUTTONDOWN:
        {
            if (data == nullptr) break;
            if (data->suppressDown)
            {
                data->suppressDown = false;
                return 0;
            }
            INT margin = data->maximized ? 0 : data->margin;
            INT x = GET_X_LPARAM(lParam) - margin;
            INT y = GET_Y_LPARAM(lParam) - margin;
            CaptionButton hit = HitTestButton(data, x, y);
            switch (hit)
            {
                case BtnMin:
                    GuiNotifyEvent(BAIQIN_STATIC_EVENT_MINIMIZE, hWnd, 0);
                    ShowWindow(hWnd, SW_MINIMIZE);
                    return 0;
                case BtnMax:
                    if (data->maximized)
                    {
                        GuiNotifyEvent(BAIQIN_STATIC_EVENT_RESTORE, hWnd, 0);
                        ShowWindow(hWnd, SW_RESTORE);
                    }
                    else
                    {
                        GuiNotifyEvent(BAIQIN_STATIC_EVENT_MAXIMIZE, hWnd, 0);
                        ShowWindow(hWnd, SW_MAXIMIZE);
                    }
                    return 0;
                case BtnClose:
                    if (GuiNotifyEvent(BAIQIN_STATIC_EVENT_CLOSE_REQUEST, hWnd, 0) == 0)
                    {
                        DestroyWindow(hWnd);
                    }
                    return 0;
                default:
                    break;
            }

            // 业务区跳转按钮：命中后把链接索引进 lParam 回传宿主
            int link = HitTestLink(data, x, y);
            if (link >= 0)
            {
                GuiNotifyEvent(BAIQIN_STATIC_EVENT_LINK_CLICKED, hWnd, (LPARAM)link);
                return 0;
            }

            // 信息行：左键按下开始文本选择
            int row = HitTestInfoRow(data, x, y);
            if (row >= 0 && row < (int)data->rows.size())
            {
                int idx = CharIndexAt(data->rows[row], x);
                data->selecting = true;
                data->selRow    = row;
                data->selAnchor = idx;
                data->selStart  = idx;
                data->selEnd    = idx + 1;
                SetCapture(hWnd);
                RenderLayered(hWnd, data);
            }
            else if (data->selecting || data->selEnd > data->selStart)
            {
                // 点击落在文字命中区之外（标签列、值右侧空白、行间空隙等）：
                // 取消当前选择，清除已有高亮选区并刷新绘制
                data->selecting = false;
                data->selRow    = -1;
                data->selStart  = 0;
                data->selEnd    = 0;
                data->selAnchor = 0;
                if (GetCapture() == hWnd) ReleaseCapture();
                RenderLayered(hWnd, data);
            }
            // 标题栏拖动由 WM_NCLBUTTONDOWN / HTCAPTION 路径处理，此处只识别按钮
            break;
        }

        case WM_LBUTTONUP:
        {
            if (data == nullptr) break;
            if (data->selecting)
            {
                data->selecting = false;
                ReleaseCapture();
            }
            return 0;
        }

        case WM_RBUTTONUP:
        {
            if (data == nullptr) break;
            INT margin = data->maximized ? 0 : data->margin;
            INT x = GET_X_LPARAM(lParam) - margin;
            INT y = GET_Y_LPARAM(lParam) - margin;
            int row = HitTestInfoRow(data, x, y);
            if (row < 0) break;

            data->menuRow = row;
            bool hasSel = (data->selRow == row && data->selEnd > data->selStart);

            HMENU hMenu = CreatePopupMenu();
            AppendMenuW(hMenu, MF_STRING, IDM_ABOUT_SELECTALL, L"全选");
            AppendMenuW(hMenu, MF_STRING | (hasSel ? 0 : MF_GRAYED), IDM_ABOUT_COPY, L"复制");

            POINT pt;
            GetCursorPos(&pt);
            TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_TOPALIGN | TPM_LEFTALIGN,
                           pt.x, pt.y, 0, hWnd, nullptr);
            DestroyMenu(hMenu);
            data->suppressDown = true;
            return 0;
        }

        case WM_COMMAND:
        {
            if (data == nullptr) break;
            if (HIWORD(wParam) != 0) break; // 仅处理菜单命令
            int id = LOWORD(wParam);
            if (id == IDM_ABOUT_SELECTALL)
            {
                if (data->menuRow >= 0 && data->menuRow < (int)data->rows.size())
                {
                    const InfoRow& r = data->rows[data->menuRow];
                    data->selRow    = data->menuRow;
                    data->selAnchor = 0;
                    data->selStart  = 0;
                    data->selEnd    = (int)r.text.size();
                    RenderLayered(hWnd, data);
                }
            }
            else if (id == IDM_ABOUT_COPY)
            {
                if (data->selRow >= 0 && data->selRow < (int)data->rows.size() &&
                    data->selEnd > data->selStart)
                {
                    const InfoRow& r = data->rows[data->selRow];
                    std::wstring t = r.text.substr(data->selStart, data->selEnd - data->selStart);
                    CopyToClipboard(hWnd, t);
                }
            }
            return 0;
        }

        case WM_PAINT:
        {
            if (data != nullptr)
            {
                PAINTSTRUCT ps;
                BeginPaint(hWnd, &ps);
                RenderLayered(hWnd, data);
                EndPaint(hWnd, &ps);
            }
            return 0;
        }

        case WM_ERASEBKGND:
        {
            return 1;
        }

        case WM_DESTROY:
        {
            GuiNotifyEvent(BAIQIN_STATIC_EVENT_CLOSED, hWnd, 0);
            PostQuitMessage(0);
            return 0;
        }

        case WM_NCDESTROY:
        {
            FrameData* self = (FrameData*)GetWindowLongPtrW(hWnd, GWLP_USERDATA);
            delete self;
            SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)nullptr);
            return 0;
        }

        default:
            break;
    }

    return DefWindowProcW(hWnd, message, wParam, lParam);
}

/* ---------------------------------------------------------------------------
 *  复用接口：注册外壳窗口类
 * ------------------------------------------------------------------------ */
static BOOL BaiqinRegisterFrameClass(HINSTANCE hInstance)
{
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = 0;
    wc.lpfnWndProc   = FrameWndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kFrameClassName;
    // 窗口图标由宿主经 SetWindowIcon 注入；为空时保持无系统图标（旧行为）
    wc.hIcon    = g_hIcon;
    wc.hIconSm  = g_hIcon;

    return RegisterClassExW(&wc) != 0;
}

/* ---------------------------------------------------------------------------
 *  复用接口：创建外壳窗口（width / height 为面板业务内容尺寸）
 * ------------------------------------------------------------------------ */
static HWND BaiqinCreateFrameWindow(HINSTANCE hInstance, INT width, INT height, int nCmdShow)
{
    INT dpi    = GetDpiForSystem();
    INT margin = ScaleByDpi(kShadowMargin, dpi);
    INT winW   = width  + 2 * margin;
    INT winH   = height + 2 * margin;

    // 按主屏工作区（扣除任务栏等区域）居中
    RECT rcWork;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
    INT workW = rcWork.right  - rcWork.left;
    INT workH = rcWork.bottom - rcWork.top;
    INT x = rcWork.left + (workW - winW)  / 2;
    INT y = rcWork.top  + (workH - winH) / 2;
    if (x < rcWork.left) x = rcWork.left;
    if (y < rcWork.top)  y = rcWork.top;

    HWND hWnd = CreateWindowExW(
        WS_EX_LAYERED,
        kFrameClassName,
        g_about[AB_TITLE].c_str(),       // 任务栏按钮 / 任务管理器显示的窗口标题（自绘标题栏不使用它）
        WS_POPUP | WS_MINIMIZEBOX,
        x, y, winW, winH,
        nullptr, nullptr, hInstance, nullptr);

    if (hWnd != nullptr)
    {
        // 双保险：把注入的图标同时下发给窗口（类图标之外的 BIG/SMALL 图标）
        if (g_hIcon != nullptr)
        {
            SendMessageW(hWnd, WM_SETICON, ICON_BIG,   (LPARAM)g_hIcon);
            SendMessageW(hWnd, WM_SETICON, ICON_SMALL, (LPARAM)g_hIcon);
        }
        // 先在隐藏状态下定位到居中位置，再显示，避免默认原点闪现
        SetWindowPos(hWnd, nullptr, x, y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
        ShowWindow(hWnd, nCmdShow);
        UpdateWindow(hWnd);
    }
    return hWnd;
}

/* ---------------------------------------------------------------------------
 *  对外 C ABI 接口（静态链接进宿主 exe）
 * ------------------------------------------------------------------------ */
extern "C" {

// 初始化外壳库：记录宿主模块句柄、解析命令行、DPI 感知、启动 GDI+、注册窗口类。
// 返回 0 表示成功；非 0 为错误码。
int WINAPI BaiqinStaticGuiInit(HINSTANCE hInstance, LPCWSTR cmdLine)
{
    g_hModule = hInstance;
    if (g_inited) return 0;

    ParseCommandLine(cmdLine);
    EnableDpiAwareness();

    GdiplusStartupInput gdiInput;
    if (GdiplusStartup(&g_gdiToken, &gdiInput, nullptr) != Ok)
    {
        return 1;
    }

    if (!BaiqinRegisterFrameClass(g_hModule))
    {
        GdiplusShutdown(g_gdiToken);
        g_gdiToken = 0;
        return 2;
    }

    g_handCursor = LoadCursorW(nullptr, IDC_HAND);
    g_beamCursor = LoadCursorW(nullptr, IDC_IBEAM);

    g_inited = true;
    return 0;
}

// 创建并显示外壳窗口，返回窗口句柄；失败返回 nullptr。
HWND WINAPI BaiqinStaticGuiCreateFrame(int nCmdShow)
{
    if (!g_inited) return nullptr;
    g_hWnd = BaiqinCreateFrameWindow(g_hModule, g_panelW, g_panelH, nCmdShow);
    return g_hWnd;
}

// 关闭窗口并释放库内资源；可重复调用。
void WINAPI BaiqinStaticGuiShutdown(void)
{
    if (g_hWnd != nullptr)
    {
        DestroyWindow(g_hWnd);
        g_hWnd = nullptr;
    }
    if (g_gdiToken != 0)
    {
        GdiplusShutdown(g_gdiToken);
        g_gdiToken = 0;
    }
    g_inited = false;
}

// 注册/注销宿主事件回调；callback 传 nullptr 表示注销
void WINAPI BaiqinStaticGuiSetCallback(PFN_BaiqinStaticGuiEventCallback callback, LPVOID userData)
{
    g_eventCb        = callback;
    g_eventUserData  = userData;
}

// 填充关于窗口业务区信息：库内拷贝宽字符串，不持有宿主指针
void WINAPI BaiqinStaticGuiSetAboutInfo(const BaiqinStaticAboutInfo* info)
{
    if (info == nullptr)
    {
        for (int i = 0; i < AB_FIELD_COUNT; ++i) g_about[i].clear();
        return;
    }
    g_about[AB_PRODUCT]    = info->product    ? info->product    : L"";
    g_about[AB_VERSION]    = info->version    ? info->version    : L"";
    g_about[AB_ORG]        = info->org        ? info->org        : L"";
    g_about[AB_AUTHOR]     = info->author     ? info->author     : L"";
    g_about[AB_QQ]         = info->qq         ? info->qq         : L"";
    g_about[AB_BILIBILI]   = info->bilibili   ? info->bilibili   : L"";
    g_about[AB_COPYRIGHT]  = info->copyright  ? info->copyright  : L"";
    g_about[AB_LICENSE]    = info->license    ? info->license    : L"";
    g_about[AB_REPO_GH]    = info->repoGithub ? info->repoGithub : L"";
    g_about[AB_REPO_GITEE] = info->repoGitee  ? info->repoGitee  : L"";
    g_about[AB_TITLE]      = info->title      ? info->title      : L"";
}

// 保存窗口图标（宿主加载，库内不销毁）；若窗口已创建，同步下发 WM_SETICON
void WINAPI BaiqinStaticGuiSetWindowIcon(HICON hIcon)
{
    g_hIcon = hIcon;
    if (g_hWnd != nullptr)
    {
        SendMessageW(g_hWnd, WM_SETICON, ICON_BIG,   (LPARAM)hIcon);
        SendMessageW(g_hWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);
    }
}

} // extern "C"
