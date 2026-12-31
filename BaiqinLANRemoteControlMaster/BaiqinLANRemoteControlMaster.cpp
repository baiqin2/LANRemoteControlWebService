// ============================================================================
// BaiqinLANRemoteControlMaster.cpp
// 局域网远控神器 - GUI 管理程序 (一体化浅色界面重构版)
// ============================================================================
// 开发环境 : Visual Studio 2022 (C++ / 纯原生 Win32 API, 无 MFC / 无 QT)
// 字符集   : UTF-8 BOM + 全部 W 后缀宽字符 API, x86 / x64 双平台兼容
//
// 重构说明 (相对旧版):
//   1. 主窗口与设置界面合并为一个窗口, 浅色美化, 无独立模态设置对话框
//   2. 移除: 运行日志列表 / 取消按钮 / 设置按钮 / 独立设置对话框 101
//   3. 保留: 保存并停止按钮 (4019) / 启动服务 / 停止服务(含停止方式下拉)
//      / 状态指示灯 + 远控状态 / 全部服务启停与子进程联动业务逻辑
//   4. 保留 k02.gif 机甲动漫动态插画: 磁盘加载 + GDI+ 多帧渲染 + 随窗口缩放
//   5. baiqin_config.ini 全部段映射到主窗口配置区, 共用字段各段同步写回
//      运行 RunExe 卡片空白区承载 [Baiqin03] ExitHotkey / ExitHotkey2
//      (全屏客户端退出快捷键; 留空 = 不注册该键)
// ============================================================================

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define NOMINMAX

#include <windows.h>
#include <windowsx.h>
// 本机 IPv4 地址获取 (状态胶囊运行中文案展示用):
// WIN32_LEAN_AND_MEAN 已阻止 windows.h 引入 winsock1, winsock2 可安全包含
#include <winsock2.h>
#include <ws2tcpip.h>
// 注意: 新版 Windows SDK (10.0.26100+) 已移除 msimg32.h 头文件,
//       GradientFill 在此文件内采用运行时动态加载 (见 [10a]), 不再依赖任何 SDK 头文件。
#include "BaiqinLANRemoteControlMaster.h"
#include "../Baiqin01/Baiqin01.h"   // 受保护文件清单（与 Baiqin01 共用单一数据源）
#include <tlhelp32.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shlwapi.h>
#include <commdlg.h>     // ChooseColorW: 全屏背景色取色对话框 (comdlg32)
#include <dwmapi.h>      // DwmSetWindowAttribute: 主窗口四角圆角化 (Win11)
#include <netfw.h>       // INetFwPolicy2/INetFwRules: 防火墙规则移除 (与 Baiqin01 同一套 COM 接口)
#include <oleauto.h>     // BSTR/SysAllocString/SysFreeString
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "kernel32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")    // CoInitializeEx/CoCreateInstance: 防火墙规则移除
#pragma comment(lib, "oleaut32.lib") // SysAllocString/SysFreeString
#pragma comment(lib, "advapi32.lib") // RegOpenKeyExW/RegEnumValueW: 防火墙规则注册表口径校验
#pragma comment(linker, "/subsystem:windows")
#pragma comment(linker, "/entry:wWinMainCRTStartup")
#pragma execution_character_set("utf-8")
#endif

// ---- GDI+ 状态 (k02.gif 多帧动画) ----
static ULONG_PTR           g_gdiplusToken = 0;
static Gdiplus::Bitmap*    g_gifBitmap    = nullptr;
static UINT                g_gifFrameCount = 0;
static UINT                g_gifCurrFrame  = 0;
static RECT                g_gifRect      = {610, 20, 800, 210}; // 默认右上角插画区, 随窗口缩放重排

// ---- 拖动/缩放状态 (缓冲区特性: 拖动中冻结重绘) ----
// 拖动时系统对整窗内容做位块搬移, 此时任何重绘都会因与搬移不同步而闪白/残影;
// 置 true 期间: WM_PAINT 直接验证更新区跳过绘制, GIF 动画定时器暂停, 拖动结束统一恢复
static bool                g_inSizeMove   = false;

// ---- 控件 ID 兜底: 若 resource.h 未定义则自动补充, 避免编译失败 ----
// 原 4001-4024 原样保留, 新增段 4300 起
#ifndef IDI_K01_ICON
#define IDI_K01_ICON                    100
#endif
#ifndef IDC_EDIT_IP
#define IDC_EDIT_IP                     4001
#endif
#ifndef IDC_EDIT_PORT
#define IDC_EDIT_PORT                   4002
#endif
#ifndef IDC_EDIT_FILESHAREPORT
#define IDC_EDIT_FILESHAREPORT          4003
#endif
#ifndef IDC_EDIT_UPLOADLIMIT
#define IDC_EDIT_UPLOADLIMIT            4004
#endif
#ifndef IDC_EDIT_CHUNKSIZE
#define IDC_EDIT_CHUNKSIZE              4005
#endif
#ifndef IDC_EDIT_SEARCHDEPTH
#define IDC_EDIT_SEARCHDEPTH            4006
#endif
#ifndef IDC_EDIT_SEARCHMAX
#define IDC_EDIT_SEARCHMAX              4007
#endif
#ifndef IDC_EDIT_COLORINTERVAL
#define IDC_EDIT_COLORINTERVAL          4008
#endif
#ifndef IDC_EDIT_SITENAME
#define IDC_EDIT_SITENAME               4009
#endif
#ifndef IDC_EDIT_JPEGQUALITY
#define IDC_EDIT_JPEGQUALITY            4010
#endif
#ifndef IDC_EDIT_FRAMEINTERVAL
#define IDC_EDIT_FRAMEINTERVAL          4011
#endif
#ifndef IDC_EDIT_ARROWSTEP
#define IDC_EDIT_ARROWSTEP              4012
#endif
#ifndef IDC_EDIT_SCROLLSTEP
#define IDC_EDIT_SCROLLSTEP             4013
#endif
#ifndef IDC_EDIT_DOTSIZE
#define IDC_EDIT_DOTSIZE                4014
#endif
#ifndef IDC_EDIT_RUNEXESCANTIMEOUT
#define IDC_EDIT_RUNEXESCANTIMEOUT      4015
#endif
#ifndef IDC_CHK_RUNEXEWHITELIST
#define IDC_CHK_RUNEXEWHITELIST         4016
#endif
#ifndef IDC_CHK_RUNEXESKIPHIDDEN
#define IDC_CHK_RUNEXESKIPHIDDEN        4017
#endif
#ifndef IDC_CHK_RUNEXEFUZZYMATCH
#define IDC_CHK_RUNEXEFUZZYMATCH        4018
#endif
#ifndef IDC_BTN_SAVERESTART
#define IDC_BTN_SAVERESTART             4019
#endif
#ifndef IDC_EDIT_MAXFILES
#define IDC_EDIT_MAXFILES               4021
#endif
#ifndef IDC_COMBO_FILESORT
#define IDC_COMBO_FILESORT              4022
#endif
#ifndef IDC_EDIT_CRYPTCONC
#define IDC_EDIT_CRYPTCONC              4023
#endif
#ifndef IDC_COMBO_CRYPPOLICY
#define IDC_COMBO_CRYPPOLICY            4024
#endif
// 新增控件 (4300 起)
#ifndef IDC_CHK_KEYLOG
#define IDC_CHK_KEYLOG                  4301
#endif
#ifndef IDC_COMBO_STOPMODE
#define IDC_COMBO_STOPMODE              4302
#endif
#ifndef IDC_COMBO_STARTMODE
#define IDC_COMBO_STARTMODE             4310
#endif
#ifndef IDC_EDIT_CTRLPORT
#define IDC_EDIT_CTRLPORT               4305
#endif
#ifndef IDC_EDIT_CTRLLISTEN
#define IDC_EDIT_CTRLLISTEN             4306
#endif
#ifndef IDC_EDIT_CTRLEXE
#define IDC_EDIT_CTRLEXE                4307
#endif
#ifndef IDC_EDIT_SUSPENDLIST
#define IDC_EDIT_SUSPENDLIST            4308
#endif
#ifndef IDC_EDIT_KILLLIST
#define IDC_EDIT_KILLLIST               4309
#endif
// 运行 RunExe 卡片空白区新增: [Baiqin03] 全屏客户端退出快捷键 (留空 = 不注册该快捷键)
#ifndef IDC_EDIT_EXITHOTKEY
#define IDC_EDIT_EXITHOTKEY             4311
#endif
#ifndef IDC_EDIT_EXITHOTKEY2
#define IDC_EDIT_EXITHOTKEY2            4312
#endif
// 全屏客户端背景色: 色块按钮(点击取色) + 十六进制输入框 ([Baiqin03] BackgroundColor)
#ifndef IDC_BTN_BGCOLOR
#define IDC_BTN_BGCOLOR                 4313
#endif
#ifndef IDC_EDIT_BGCOLOR
#define IDC_EDIT_BGCOLOR                4314
#endif
// 视频/镜像 Video 卡片 (WebService 读取, 落 [baiqin])
#ifndef IDC_EDIT_PMPORT
#define IDC_EDIT_PMPORT                4315
#endif
#ifndef IDC_COMBO_VIDEOMODE
#define IDC_COMBO_VIDEOMODE             4316
#endif
#ifndef IDC_EDIT_VIDEOFPS
#define IDC_EDIT_VIDEOFPS               4317
#endif
#ifndef IDC_EDIT_VIDEOBITRATE
#define IDC_EDIT_VIDEOBITRATE           4318
#endif
#ifndef IDC_EDIT_VIDEOMINFPS
#define IDC_EDIT_VIDEOMINFPS            4319
#endif
#ifndef IDC_EDIT_VIDEOMAXFPS
#define IDC_EDIT_VIDEOMAXFPS            4320
#endif
#ifndef IDC_EDIT_KEYFRAME
#define IDC_EDIT_KEYFRAME               4321
#endif
#ifndef IDC_EDIT_VIDEOSCALE
#define IDC_EDIT_VIDEOSCALE             4322
#endif
#ifndef IDC_CHK_MIRRORSELF
#define IDC_CHK_MIRRORSELF              4323
#endif
#ifndef IDC_BTN_MASKCOLOR
#define IDC_BTN_MASKCOLOR               4324
#endif
#ifndef IDC_EDIT_MASKCOLOR
#define IDC_EDIT_MASKCOLOR              4325
#endif
// 全屏客户端 Baiqin03 卡片 (Baiqin03 读取, 落 [Baiqin03])
#ifndef IDC_COMBO_COVERMON
#define IDC_COMBO_COVERMON              4326
#endif
#ifndef IDC_EDIT_REASSERTMS
#define IDC_EDIT_REASSERTMS             4327
#endif
#ifndef IDC_EDIT_WATCHDOG
#define IDC_EDIT_WATCHDOG               4328
#endif
#ifndef IDC_CHK_HIDECURSOR
#define IDC_CHK_HIDECURSOR              4329
#endif
#ifndef IDC_CHK_STRICTMODE
#define IDC_CHK_STRICTMODE              4330
#endif
#ifndef IDC_CHK_REMOTESTOP
#define IDC_CHK_REMOTESTOP              4331
#endif

// ============================================================================
// [01] 常量定义
// ============================================================================
static const wchar_t* MAIN_EXE_NAME   = L"LANRemoteControlWebService.exe";
static const wchar_t* MAIN_MUTEX_NAME  = L"Global\\LANRemoteControlWebService_baiqin_Mutex";
static const wchar_t* EXIT_EVENT_NAME  = L"Global\\LANRemoteControlWebService_ExitEvent";
static const wchar_t* FS_EXE_NAME       = L"LANFileShareSvc.exe";                 // 文件互传后台服务
static const wchar_t* FS_SHUTDOWN_EVENT = L"LANFileShareSvc_Shutdown_Event_2026"; // 文件互传服务优雅退出事件
static const wchar_t* WP_EXE_NAME       = L"LANRemoteWallpaperServer.exe";     // 壁纸后台服务
static const wchar_t* PM_EXE_NAME       = L"BaiqinProcessManagement.exe";   // 进程管理后台服务
static const wchar_t* MASTER2_EXIT_EVENT = L"Global\\BaiqinLANRemoteControlMaster2_ExitEvent"; // Master2 优雅退出事件(连带停止时置位)
static const wchar_t* BAIQIN01_EXE_NAME = L"Baiqin01.exe";   // 启动来源 B: 由 Baiqin01 关闭防火墙并延迟 1.43 秒后拉起主服务
static const wchar_t* ABOUT_EXE_NAME    = L"BaiqinAboutLanRcWebSvc.exe";  // "关于"弹窗独立程序
static const wchar_t* INI_FILENAME     = L"baiqin_config.ini";
static const wchar_t* WINDOW_CLASS     = L"BaiqinLANRemoteControlMasterWnd";
static const UINT     TIMER_STATUS     = 1001;
static const UINT     TIMER_GIF        = 1002;

// ---- 防火墙规则托管: 产品清单与规则名前缀 (与 Baiqin01.cpp 逐字一致, 否则删不掉对应规则) ----
// 最终规则名: Baiqin01_FW_In_<exe文件名> / Baiqin01_FW_Out_<exe文件名>
// 只写文件名, 删除按规则名进行, 不涉及路径 (cpp 内不出现任何绝对路径)
static const WCHAR* g_ProductExeList[] =
{
    L"Baiqin01.exe",
    L"Baiqin03.exe",
    L"BaiqinDynamicImageLibrary.exe",
    L"BaiqinKeyboardLogger.exe",
    L"BaiqinLANRemoteControlMaster.exe",
    L"BaiqinLANRemoteControlMaster2.exe",
    L"BaiqinProcessManagement.exe",
    L"BaiqinSessionPopup.exe",
    L"BaiqinSessionPopup2.exe",
    L"LANFileShareSvc.exe",
    L"LANRemoteControlWebService.exe",
    L"LANRemoteWallpaperServer.exe"
};
static const int g_ProductExeCount =
    sizeof(g_ProductExeList) / sizeof(g_ProductExeList[0]);
static const WCHAR g_FwRulePrefixIn[]  = L"Baiqin01_FW_In_";
static const WCHAR g_FwRulePrefixOut[] = L"Baiqin01_FW_Out_";
// 防火墙规则注册表持久化键: 加入结果回读校验的权威口径 (COM 集合可能被安全软件代理遮蔽, 不作判定依据)
static const WCHAR g_FwRegKey[] =
    L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\FirewallRules";

// ============================================================================
// [02] 浅色主题配色 (禁止夜间效果)
// ============================================================================
#define COLOR_BG          RGB(255, 255, 255)   // 窗口背景: 纯白
#define COLOR_PANEL       RGB(246, 248, 252)   // 底部/面板: 浅蓝灰
#define COLOR_CARD_BORDER RGB(227, 232, 241)   // 分组卡片边框
#define COLOR_CARD_TITLE  RGB(47, 111, 179)    // 分组卡片标题: 蓝
#define COLOR_TEXT_MAIN   RGB(51, 51, 51)      // 正文
#define COLOR_TEXT_DIM    RGB(102, 102, 102)   // 标签文字
#define COLOR_TEXT_HINT   RGB(160, 166, 178)   // 底部提示文字
#define COLOR_INPUT_BG    RGB(250, 251, 253)   // 输入框背景
#define COLOR_INPUT_BORDER RGB(213, 219, 230)  // 输入框常规边框
#define COLOR_TOP_BAR     RGB(248, 250, 253)   // 顶部条背景
#define COLOR_TOP_BORDER  RGB(226, 231, 240)   // 顶/底部条分隔线
// 自绘垂直滑块: 轨道 / thumb 常态 / 悬停 / 按下拖动
#define COLOR_SCROLL_TRACK RGB(236, 239, 244)
#define COLOR_SCROLL_THUMB   RGB(190, 199, 212)
#define COLOR_SCROLL_THUMB_H RGB(160, 174, 192)
#define COLOR_SCROLL_THUMB_D RGB(120, 138, 165)
// 标题栏蓝渐变
#define COLOR_TITLE_A     RGB(47, 111, 179)
#define COLOR_TITLE_B     RGB(74, 143, 214)
// 启动按钮绿渐变
#define COLOR_START_A     RGB(47, 158, 95)
#define COLOR_START_B     RGB(63, 191, 123)
// 停止按钮红渐变
#define COLOR_STOP_A      RGB(217, 83, 79)
#define COLOR_STOP_B      RGB(224, 123, 119)
// 保存按钮蓝渐变
#define COLOR_SAVE_A      RGB(47, 111, 179)
#define COLOR_SAVE_B      RGB(74, 143, 214)
// 状态灯
#define COLOR_LED_ON      RGB(53, 196, 107)
#define COLOR_LED_OFF     RGB(255, 107, 94)

// ============================================================================
// [03] 自绘控件状态
// ============================================================================
struct UIControl {
    RECT rect;
    bool hover;
    bool pressed;
    bool enabled;
};
static UIControl g_btnStart = {};
static UIControl g_btnStartArrow = {};  // 启动按钮右侧 ▼ 箭头(展开启动来源选择)
static UIControl g_btnStop = {};
static UIControl g_btnStopArrow = {};   // 停止按钮右侧 ▼ 箭头(展开停止方式选择)
static UIControl g_btnSave = {};
static UIControl g_btnFwClean = {};     // 底部条圆形按钮: 移除 Baiqin01 托管添加的全部防火墙规则
static UIControl g_btnAbout = {};       // 底部条圆形 ⓘ 按钮: 打开"关于"弹窗
static UIControl g_capMin = {};         // 标题栏最小化按钮
static UIControl g_capMax = {};         // 标题栏最大化/还原按钮
static UIControl g_capClose = {};       // 标题栏关闭按钮

// 悬停按钮时使用的手型光标 (标题栏最小化/关闭仍保持系统箭头)
static HCURSOR g_hCursorHand = NULL;

static RECT g_titleBarRect = {};
static RECT g_topBarRect = {};
static RECT g_footerRect = {};
static RECT g_statusPillRect = {};
static int  g_cxClient = 0;
static int  g_cyClient = 0;

// 配置区垂直滚动状态 (卡片固定堆叠, 内容超出视口时可上下滚动)
static int  g_scrollY   = 0;   // 当前纵向滚动偏移(像素), 0 = 顶部
static int  g_contentH   = 0;   // 配置区内容总高(固定堆叠, 不含视口裁剪)
static int  g_viewH      = 0;   // 配置区可视高度(顶部条底 ~ 底部条顶)
static int  g_maxScroll  = 0;   // 最大可滚动像素 = max(0, contentH - viewH)

// 自绘垂直滑块状态 (系统滚动条已被 WM_NCCALCSIZE 全裁, 轨道/thumb 均在客户区自绘)
static RECT g_scrollTrack   = {};   // 滑块轨道(客户区坐标)
static RECT g_thumbRect     = {};   // thumb 可拖动块
static bool g_thumbDragging = false; // thumb 正在拖动
static int  g_thumbDragOff  = 0;    // 按下点在 thumb 内的纵向偏移
static bool g_thumbHover    = false; // thumb 悬停态

// 配置区 8 张分组卡片
static RECT g_cardServer = {};    // 服务器 Server
static RECT g_cardRun = {};       // 运行 RunExe
static RECT g_cardScreen = {};    // 屏幕 Screen
static RECT g_cardInput = {};     // 输入 Input
static RECT g_cardUpSearch = {};  // 上传与搜索
static RECT g_cardWebCtrl = {};   // 网站与主控
static RECT g_cardSuspend = {};   // 挂起保护名单 (只读)
static RECT g_cardKill = {};      // 结束保护名单 (只读)
static RECT g_cardVideo = {};     // 视频/镜像 Video
static RECT g_cardBq03 = {};     // 全屏客户端 Baiqin03

// 字体与画刷
static HFONT g_hFontCtl = NULL;      // 原生控件字体 (输入框/下拉/复选框)
static HFONT g_hFontLabel = NULL;    // 字段标签
static HFONT g_hFontTitle = NULL;    // 分组卡片标题
static HFONT g_hFontTitleBar = NULL; // 标题栏标题
static HFONT g_hFontStatus = NULL;   // 状态文字
static HFONT g_hFontBtn = NULL;      // 按钮文字
static HFONT g_hFontHint = NULL;     // 底部提示
static HFONT g_hFontAbout = NULL;    // 底部圆形"关于"按钮 ⓘ 图标(大号)
static HBRUSH g_hBrushInput = NULL;  // 输入框背景画刷

// ============================================================================
// [04] 配置结构体 (对应 baiqin_config.ini 全部段)
// ============================================================================
struct MgrConfig {
    std::wstring ip             = L"0.0.0.0";
    int          port           = 7281;
    int          stopWithMaster2 = 0;    // 停止服务方式: 0=仅停止WebService; 1=连带停止Master2(持久化到ini)
    int          startTarget   = 0;      // 启动来源: 0=直接启动WebService; 1=经Baiqin01启动(持久化到ini)
    int          jpegQuality    = 80;
    int          frameIntervalMs = 50;
    int          arrowStep      = 15;
    int          scrollStep     = 3;
    int          dotSize        = 5;
    std::wstring siteName       = L"LAN Remote Control";
    int          runexeWhitelist    = 0;
    int          runexeScanTimeout  = 30000;
    int          runexeSkipHidden   = 0;
    int          runexeFuzzyMatch   = 0;
    int          filesharePort      = 7283;   // 文件互传网站端口(默认7283)
    int          uploadLimitKb      = 0;       // 上传限速(KB/s, 0=不限) [server]
    int          chunkSizeMb        = 5;      // 单分片大小(MB) [upload]
    int          searchMaxDepth    = 10;      // 搜索最大递归深度 [search]
    int          searchMaxResults   = 500;     // 搜索最大返回条目数 [search]
    int          colorIntervalMs    = 500;      // 界面刷新间隔(ms) [ui]
    int          maxUploadFiles      = 20;      // 单次批量上传文件数上限 [upload]
    int          cryptMaxConcurrent  = 3;        // 同时在跑的加解密文件数 [crypt] max_concurrent
    int          cryptPolicy         = 0;        // 加解密落地策略: 0=strict 严格 1=fallback 降级 [crypt] fallback_policy
    int          fileSort            = 0;       // 网站文件列表排序: 0=名称 1=修改时间 2=文件大小 [web]
    int          keyLogEnabled       = 0;       // 启用键盘记录 [baiqin]/[Server]
    int          controlPort         = 7299;    // 主控端口 [Control]
    std::wstring controlListen       = L"0.0.0.0";   // 主控监听地址 [Control]
    std::wstring controlWebServiceExe = L"LANRemoteControlWebService.exe"; // 主服务程序 [Control]
    // 全屏客户端退出快捷键 [Baiqin03] (留空 = 不注册该键, 仅可远程停止/看门狗退出)
    std::wstring exitHotkey     = L"Ctrl+Alt+Shift+F12";   // 主退出快捷键
    std::wstring exitHotkey2    = L"";                     // 备用退出快捷键
    std::wstring bgColor        = L"000000";               // 全屏窗口背景色 RRGGBB [Baiqin03]
    // ---- 视频/镜像 [baiqin] (WebService 读取) ----
    int          processMgmtPort  = 7279;   // 进程管理服务端口
    int          videoMode        = 2;      // 0=纯JPEG 1=纯H.264 2=混合
    int          videoFps         = 15;     // 目标帧率
    int          videoBitrateKbps = 1500;   // 目标码率 kbps
    int          videoMinFps      = 5;      // 自适应帧率下限
    int          videoMaxFps      = 25;     // 自适应帧率上限
    int          keyFrameIntervalSec = 2;   // 关键帧间隔(秒)
    int          videoScale       = 100;    // 编码分辨率缩放百分比 50-100
    int          mirrorExcludeSelf = 1;     // 镜中镜: 采集层遮罩自身客户端窗口
    std::wstring mirrorMaskColor  = L"000000"; // 遮罩颜色 RRGGBB
    // ---- 全屏客户端 [Baiqin03] ----
    std::wstring coverMonitors    = L"all"; // all=全部显示器 / primary=仅主屏
    int          reassertMs       = 200;    // 全屏窗口重绘间隔 ms (下限 100)
    int          watchdogMinutes  = 0;      // 看门狗分钟 (0=关闭)
    int          hideCursor       = 1;      // 隐藏光标
    int          strictMode       = 0;      // 严格模式
    int          allowRemoteStop  = 1;      // 允许远程停止
    // 保护名单 (只读展示, 不写回)
    std::wstring suspendProtect = L"";
    std::wstring killProtect    = L"";
};

static MgrConfig g_cfg;
static COLORREF  g_bgColorPreview = RGB(0, 0, 0);   // 背景色色块按钮当前显示色
static COLORREF  g_maskColorPreview = RGB(0, 0, 0); // 镜中镜遮罩色块按钮当前显示色
static bool       g_serviceRunning = false;
static HINSTANCE  g_hInst = NULL;
static HWND       g_hWnd = NULL;
static std::wstring g_iniPath;
static std::wstring g_tempIniFile;

// 前向声明
static std::wstring Mgr_GetExeDir();
static void Mgr_StopMainService();
static bool Mgr_StartMainService();
static void Mgr_StopFileShareService();
static void Mgr_StopWallpaperService();
static void Mgr_StopProcessMgmtService();
static void Mgr_StartAllServices();
static void Mgr_StopAllServices();
static void Mgr_UpdateStatus();
static void Mgr_CalcLayout(int cx, int cy);
static void Mgr_PopupStopMenu(HWND hWnd);
static void Mgr_PopupStartMenu(HWND hWnd);
static bool Mgr_StartViaBaiqin01();
static void Mgr_ShowSaveToast(HWND hOwner, const wchar_t* toastText, int toastKind);
static BOOL Mgr_VerifyFirewallRules(int* outExpected, int* outHit);
static int Mgr_CountProtectedAttributes(void);

// ============================================================================
// [05] 工具函数
// ============================================================================
static std::wstring Mgr_GetExePath() {
    wchar_t buf[MAX_PATH] = { 0 };
    DWORD n = GetModuleFileNameW(NULL, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(buf, n);
    return L"";
}

static std::wstring Mgr_GetExeDir() {
    std::wstring p = Mgr_GetExePath();
    size_t pos = p.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? p.substr(0, pos + 1) : L"";
}

static std::wstring Mgr_GetAppDataDir() {
    wchar_t appData[MAX_PATH] = { 0 };
    if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH) > 0) {
        std::wstring dir = appData;
        dir += L"\\LANRemoteControlWebService\\";
        CreateDirectoryW(dir.c_str(), NULL);
        return dir;
    }
    return L"";
}

static bool Mgr_IsDirWritable(const std::wstring& dir) {
    if (dir.empty()) return false;
    std::wstring tmp = dir + L"bqmgr_wtest_" + std::to_wstring((unsigned long)GetCurrentProcessId()) + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

static std::wstring Mgr_ConfigBaseDir() {
    std::wstring exe = Mgr_GetExeDir();
    if (!exe.empty() && Mgr_IsDirWritable(exe)) return exe;
    std::wstring appdata = Mgr_GetAppDataDir();
    if (!appdata.empty()) return appdata;
    return exe;
}

// ============================================================================
// [06] ini 编码兼容: UTF-8/GBK -> UTF-16 LE 临时文件
// ============================================================================
static std::wstring Mgr_ResolveIniPath(const std::wstring& iniFile) {
    HANDLE hFile = CreateFileW(iniFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return iniFile;

    BYTE bom[3] = { 0 };
    DWORD read = 0;
    if (!ReadFile(hFile, bom, 3, &read, NULL) || read < 2) {
        CloseHandle(hFile);
        return iniFile;
    }
    if (bom[0] == 0xFF && bom[1] == 0xFE) {
        CloseHandle(hFile);
        return iniFile;
    }
    bool isUtf8 = (read >= 3 && bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF);
    UINT codePage = isUtf8 ? CP_UTF8 : CP_ACP;
    int dataOffset = isUtf8 ? 3 : 0;

    DWORD fileSize = GetFileSize(hFile, NULL);
    if (fileSize == INVALID_FILE_SIZE || fileSize <= (DWORD)dataOffset) {
        CloseHandle(hFile);
        return iniFile;
    }
    std::vector<BYTE> fileData(fileSize);
    SetFilePointer(hFile, 0, NULL, FILE_BEGIN);
    if (!ReadFile(hFile, fileData.data(), fileSize, &read, NULL)) {
        CloseHandle(hFile);
        return iniFile;
    }
    CloseHandle(hFile);

    int wlen = MultiByteToWideChar(codePage, 0,
        (LPCSTR)(fileData.data() + dataOffset), (int)(fileSize - dataOffset), NULL, 0);
    if (wlen <= 0) return iniFile;
    std::vector<wchar_t> wbuf(wlen);
    MultiByteToWideChar(codePage, 0,
        (LPCSTR)(fileData.data() + dataOffset), (int)(fileSize - dataOffset), wbuf.data(), wlen);

    wchar_t tempDir[MAX_PATH] = { 0 };
    GetTempPathW(MAX_PATH, tempDir);
    wchar_t tempFile[MAX_PATH] = { 0 };
    GetTempFileNameW(tempDir, L"bqt", 0, tempFile);
    HANDLE hOut = CreateFileW(tempFile, GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) return iniFile;
    WORD utf16Bom = 0xFEFF;
    WriteFile(hOut, &utf16Bom, 2, &read, NULL);
    WriteFile(hOut, wbuf.data(), wlen * 2, &read, NULL);
    CloseHandle(hOut);

    if (!g_tempIniFile.empty()) DeleteFileW(g_tempIniFile.c_str());
    g_tempIniFile = tempFile;
    return tempFile;
}

// 确保 ini 文件以 UTF-16 LE (FF FE) 落盘:
//   - 文件不存在: 直接创建并写 UTF-16 LE BOM;
//   - 已是 UTF-16 LE: 原样不动;
//   - 否则(ANSI/GBK/UTF-8 无 BOM): 按对应代码页解码后重写为 UTF-16 LE, 避免后续
//     WritePrivateProfileStringW 继承 ANSI 编码导致站点名称等中文回读乱码。
// 返回 true = 文件已是(或已规范为) UTF-16 LE; false = 规范化失败(沿用原文件)。
static bool Mgr_EnsureIniUtf16Le(const std::wstring& iniFile) {
    if (iniFile.empty()) return false;
    HANDLE hFile = CreateFileW(iniFile.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        // 不存在: 创建空 UTF-16 LE 文件 (仅 BOM)
        HANDLE hNew = CreateFileW(iniFile.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
        if (hNew == INVALID_HANDLE_VALUE) return false;
        WORD bom = 0xFEFF;
        DWORD wr = 0;
        WriteFile(hNew, &bom, 2, &wr, NULL);
        CloseHandle(hNew);
        return true;
    }
    BYTE bom[3] = { 0 };
    DWORD read = 0;
    if (!ReadFile(hFile, bom, 3, &read, NULL) || read < 2) {
        CloseHandle(hFile);
        return false;
    }
    if (bom[0] == 0xFF && bom[1] == 0xFE) { CloseHandle(hFile); return true; }

    DWORD fileSize = GetFileSize(hFile, NULL);
    std::vector<BYTE> fileData;
    UINT codePage = CP_ACP;
    int dataOffset = 0;
    if (fileSize != INVALID_FILE_SIZE && fileSize > (DWORD)3) {
        bool isUtf8 = (read >= 3 && bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF);
        codePage = isUtf8 ? CP_UTF8 : CP_ACP;
        dataOffset = isUtf8 ? 3 : 0;
        fileData.resize(fileSize);
        SetFilePointer(hFile, 0, NULL, FILE_BEGIN);
        if (!ReadFile(hFile, fileData.data(), fileSize, &read, NULL)) {
            CloseHandle(hFile);
            return false;
        }
    }
    CloseHandle(hFile);

    int wlen = 0;
    std::vector<wchar_t> wbuf;
    if (fileSize > (DWORD)dataOffset) {
        wlen = MultiByteToWideChar(codePage, 0, (LPCSTR)(fileData.data() + dataOffset),
                                   (int)(fileSize - dataOffset), NULL, 0);
        if (wlen <= 0) return false;
        wbuf.resize(wlen);
        MultiByteToWideChar(codePage, 0, (LPCSTR)(fileData.data() + dataOffset),
                            (int)(fileSize - dataOffset), wbuf.data(), wlen);
    }

    HANDLE hOut = CreateFileW(iniFile.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) return false;
    WORD utf16Bom = 0xFEFF;
    DWORD wr = 0;
    WriteFile(hOut, &utf16Bom, 2, &wr, NULL);
    if (wlen > 0) WriteFile(hOut, wbuf.data(), wlen * (DWORD)sizeof(wchar_t), &wr, NULL);
    CloseHandle(hOut);
    return true;
}

// 读取某段 Protect1..N 名单 (只读展示用)
static std::wstring Mgr_ReadProtectSection(const wchar_t* section, const std::wstring& iniPath) {
    std::wstring out;
    for (int i = 1; i <= 64; ++i) {
        wchar_t key[32] = { 0 };
        wsprintfW(key, L"Protect%d", i);
        wchar_t val[512] = { 0 };
        DWORD n = GetPrivateProfileStringW(section, key, L"", val, 512, iniPath.c_str());
        if (n == 0) break;
        if (!out.empty()) out += L"\r\n";
        out += val;
    }
    return out;
}

// ----------------------------------------------------------------------------
// 音乐模块配置段 [baiqin_config]：只补缺失的键，绝不覆盖用户已改的值。
//   段不存在时 WritePrivateProfileStringW 会自动把该段追加到文件最下方，
//   所以首次运行就能在 baiqin_config.ini 末尾看到播放模式与下载直链。
// ----------------------------------------------------------------------------
static void Mgr_EnsureIniKeyIfMissing(const wchar_t* sec, const wchar_t* key,
                                      const wchar_t* defVal, const std::wstring& iniPath) {
    wchar_t buf[2048] = { 0 };
    // 哨兵值 \x01 用来区分"键不存在"和"键存在但值为空"
    GetPrivateProfileStringW(sec, key, L"\x01", buf, 2048, iniPath.c_str());
    if (buf[0] != L'\x01') return;              // 已存在 -> 一个字节都不动
    WritePrivateProfileStringW(sec, key, defVal, iniPath.c_str());
}

static void Mgr_EnsureMusicSection(const std::wstring& iniPath) {
    if (iniPath.empty()) return;
    static const wchar_t* kUrls =
        L"https://github.com/baiqin2/baiqinffmpeg/releases/download/v1.0.0/ffmpeg.zip"
        L"|https://gitee.com/baiqin1/baiqinffmpeg/releases/download/v1.0.0/ffmpeg.zip";
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"decoder", L"auto", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"url_list", kUrls, iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"auto_download", L"1", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"sha256",
        L"6DE2D9FB127C42DC7383A1C6C487724F43FD03D8F528019F01C8282225A2A8BD", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"size", L"76232840", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"connect_timeout_ms", L"5000", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"first_byte_timeout_ms", L"5000", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"stall_timeout_ms", L"5000", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"early_speed_check_sec", L"10", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"early_speed_min_kb", L"60", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"retry_github", L"1", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"retry_gitee", L"2", iniPath);
    // 7-Zip 便携安装包（解压兜底：tar / PowerShell 都不在时用）
    static const wchar_t* kSzUrls =
        L"https://github.com/baiqin2/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe"
        L"|https://gitee.com/baiqin1/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe";
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"sevenzip_url_list", kSzUrls, iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"sevenzip_sha256",
        L"67CB9D3452C9DD974B04F4A5FD842DBCBA8184F2344FF72E3662D7CDB68B099B", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"sevenzip_size", L"1624144", iniPath);
    Mgr_EnsureIniKeyIfMissing(L"baiqin_config", L"sevenzip_force_install", L"0", iniPath);
}

// ============================================================================
// [06b] 颜色工具: 十六进制 RRGGBB <-> COLORREF (与 Baiqin03 解析口径一致, 允许前导 '#')
// ============================================================================
static bool Mgr_TryParseHex6(const std::wstring& text, COLORREF* out) {
    std::wstring s = text;
    size_t b = s.find_first_not_of(L" \t");
    if (b == std::wstring::npos) return false;
    size_t e = s.find_last_not_of(L" \t");
    s = s.substr(b, e - b + 1);
    if (s.empty()) return false;
    if (s[0] == L'#') s = s.substr(1);
    if (s.size() != 6) return false;
    unsigned int v = 0;
    for (size_t i = 0; i < 6; ++i) {
        wchar_t c = s[i];
        unsigned int d;
        if (c >= L'0' && c <= L'9')      d = (unsigned int)(c - L'0');
        else if (c >= L'a' && c <= L'f') d = (unsigned int)(c - L'a' + 10);
        else if (c >= L'A' && c <= L'F') d = (unsigned int)(c - L'A' + 10);
        else return false;
        v = (v << 4) | d;
    }
    if (out) *out = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return true;
}

static std::wstring Mgr_HexFromColor(COLORREF c) {
    wchar_t buf[8] = { 0 };
    _snwprintf_s(buf, 8, _TRUNCATE, L"%02X%02X%02X",
                 (int)GetRValue(c), (int)GetGValue(c), (int)GetBValue(c));
    return std::wstring(buf);
}

// 规范化为 6 位大写十六进制(去 '#' 与空白); 非法时原样返回, 由保存前校验拦截
static std::wstring Mgr_NormalizeHex(const std::wstring& text) {
    COLORREF c = RGB(0, 0, 0);
    if (Mgr_TryParseHex6(text, &c)) return Mgr_HexFromColor(c);
    return text;
}

// ============================================================================
// [07] 配置读取 / 写入 (共用字段各段同步)
// ============================================================================
static void Mgr_LoadConfig() {
    std::wstring baseDir = Mgr_ConfigBaseDir();
    g_iniPath = baseDir + INI_FILENAME;
    Mgr_EnsureMusicSection(g_iniPath);   // 首次运行把音乐配置段补到文件最下方(已有键不动)
    BOOL ok = TRUE;   // 逐项写入结果汇总 (任一项失败即为 FALSE)
    std::wstring useIni = Mgr_ResolveIniPath(g_iniPath);

    wchar_t bufIP[64] = { 0 };
    wchar_t bufPort[16] = { 0 };
    wchar_t bufArrow[16] = { 0 };
    wchar_t bufStopM2[16] = { 0 };
    wchar_t bufStartT[16] = { 0 };
    wchar_t bufScroll[16] = { 0 };
    wchar_t bufDot[16] = { 0 };
    wchar_t bufJpeg[16] = { 0 };
    wchar_t bufFrame[16] = { 0 };
    wchar_t bufSite[128] = { 0 };
    wchar_t bufWl[16] = { 0 };
    wchar_t bufScan[16] = { 0 };
    wchar_t bufSkip[16] = { 0 };
    wchar_t bufFuzzy[16] = { 0 };
    wchar_t bufFsPort[16] = { 0 };
    wchar_t bufUpLimit[16] = { 0 };
    wchar_t bufChunk[16] = { 0 };
    wchar_t bufDepth[16] = { 0 };
    wchar_t bufMaxRes[16] = { 0 };
    wchar_t bufColorInt[16] = { 0 };
    wchar_t bufMaxFiles[16] = { 0 };
    wchar_t bufCryptConc[16] = { 0 };
    wchar_t bufCryPolicy[16] = { 0 };
    wchar_t bufFileSort[16] = { 0 };
    wchar_t bufKeyLog[16] = { 0 };
    wchar_t bufCtrlPort[16] = { 0 };
    wchar_t bufCtrlListen[64] = { 0 };
    wchar_t bufCtrlExe[128] = { 0 };
    wchar_t bufExitHk[64] = { 0 };
    wchar_t bufExitHk2[64] = { 0 };
    wchar_t bufBgColor[32] = { 0 };
    wchar_t bufPmPort[16] = { 0 };
    wchar_t bufVidMode[16] = { 0 };
    wchar_t bufVidFps[16] = { 0 };
    wchar_t bufVidBitrate[16] = { 0 };
    wchar_t bufVidMinFps[16] = { 0 };
    wchar_t bufVidMaxFps[16] = { 0 };
    wchar_t bufKeyInt[16] = { 0 };
    wchar_t bufVidScale[16] = { 0 };
    wchar_t bufMirrorExcl[16] = { 0 };
    wchar_t bufMaskColor[32] = { 0 };
    wchar_t bufCoverMon[32] = { 0 };
    wchar_t bufReassert[16] = { 0 };
    wchar_t bufWatchdog[16] = { 0 };
    wchar_t bufHideCursor[16] = { 0 };
    wchar_t bufStrict[16] = { 0 };
    wchar_t bufRemoteStop[16] = { 0 };

    GetPrivateProfileStringW(L"baiqin", L"IP", L"0.0.0.0", bufIP, 64, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"Port", L"7281", bufPort, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"SiteName", L"LAN Remote Control", bufSite, 128, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"JpegQuality", L"80", bufJpeg, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"FrameIntervalMs", L"50", bufFrame, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"ArrowStep", L"15", bufArrow, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"StopWithMaster2", L"0", bufStopM2, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"StartTarget", L"0", bufStartT, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"ScrollStep", L"3", bufScroll, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"DotSize", L"5", bufDot, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeWhitelist", L"0", bufWl, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeScanTimeout", L"30000", bufScan, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeSkipHidden", L"0", bufSkip, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"RunExeFuzzyMatch", L"0", bufFuzzy, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"FileSharePort", L"7283", bufFsPort, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"KeyLogEnabled", L"0", bufKeyLog, 16, useIni.c_str());
    GetPrivateProfileStringW(L"server", L"upload_limit_kb", L"0", bufUpLimit, 16, useIni.c_str());
    GetPrivateProfileStringW(L"upload", L"chunk_size_mb", L"5", bufChunk, 16, useIni.c_str());
    GetPrivateProfileStringW(L"search", L"max_depth", L"10", bufDepth, 16, useIni.c_str());
    GetPrivateProfileStringW(L"search", L"max_results", L"500", bufMaxRes, 16, useIni.c_str());
    GetPrivateProfileStringW(L"ui", L"color_interval_ms", L"500", bufColorInt, 16, useIni.c_str());
    GetPrivateProfileStringW(L"upload", L"max_upload_files", L"20", bufMaxFiles, 16, useIni.c_str());
    GetPrivateProfileStringW(L"crypt", L"max_concurrent", L"3", bufCryptConc, 16, useIni.c_str());
    GetPrivateProfileStringW(L"crypt", L"fallback_policy", L"strict", bufCryPolicy, 16, useIni.c_str());
    GetPrivateProfileStringW(L"web", L"file_sort", L"name", bufFileSort, 16, useIni.c_str());
    GetPrivateProfileStringW(L"Control", L"Port", L"7299", bufCtrlPort, 16, useIni.c_str());
    GetPrivateProfileStringW(L"Control", L"Listen", L"0.0.0.0", bufCtrlListen, 64, useIni.c_str());
    GetPrivateProfileStringW(L"Control", L"WebServiceExe", L"LANRemoteControlWebService.exe", bufCtrlExe, 128, useIni.c_str());
    // [Baiqin03] 全屏客户端: 键存在但值为空即"不使用该快捷键", 故默认值仅在键缺失时生效
    GetPrivateProfileStringW(L"Baiqin03", L"ExitHotkey", L"Ctrl+Alt+Shift+F12", bufExitHk, 64, useIni.c_str());
    GetPrivateProfileStringW(L"Baiqin03", L"ExitHotkey2", L"", bufExitHk2, 64, useIni.c_str());
    GetPrivateProfileStringW(L"Baiqin03", L"BackgroundColor", L"000000", bufBgColor, 32, useIni.c_str());
    // 视频/镜像 [baiqin]
    GetPrivateProfileStringW(L"baiqin", L"ProcessMgmtPort", L"7279", bufPmPort, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoMode", L"2", bufVidMode, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoFps", L"15", bufVidFps, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoBitrateKbps", L"1500", bufVidBitrate, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoMinFps", L"5", bufVidMinFps, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoMaxFps", L"25", bufVidMaxFps, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"KeyFrameIntervalSec", L"2", bufKeyInt, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"VideoScale", L"100", bufVidScale, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"MirrorExcludeSelf", L"1", bufMirrorExcl, 16, useIni.c_str());
    GetPrivateProfileStringW(L"baiqin", L"MirrorMaskColor", L"000000", bufMaskColor, 32, useIni.c_str());
    // 全屏客户端 [Baiqin03]
    GetPrivateProfileStringW(L"Baiqin03", L"CoverMonitors", L"all", bufCoverMon, 32, useIni.c_str());
    GetPrivateProfileStringW(L"Baiqin03", L"ReassertMs", L"200", bufReassert, 16, useIni.c_str());
    GetPrivateProfileStringW(L"Baiqin03", L"WatchdogMinutes", L"0", bufWatchdog, 16, useIni.c_str());
    GetPrivateProfileStringW(L"Baiqin03", L"HideCursor", L"1", bufHideCursor, 16, useIni.c_str());
    GetPrivateProfileStringW(L"Baiqin03", L"StrictMode", L"0", bufStrict, 16, useIni.c_str());
    GetPrivateProfileStringW(L"Baiqin03", L"AllowRemoteStop", L"1", bufRemoteStop, 16, useIni.c_str());

    g_cfg.ip = bufIP;
    g_cfg.port = _wtoi(bufPort);
    g_cfg.siteName = bufSite;
    g_cfg.jpegQuality = _wtoi(bufJpeg);
    g_cfg.frameIntervalMs = _wtoi(bufFrame);
    g_cfg.arrowStep = _wtoi(bufArrow);
    g_cfg.stopWithMaster2 = _wtoi(bufStopM2);
    if (g_cfg.stopWithMaster2 != 0 && g_cfg.stopWithMaster2 != 1) g_cfg.stopWithMaster2 = 0;
    g_cfg.startTarget = _wtoi(bufStartT);   // ini 缺键时 GetPrivateProfileStringW 已给默认 "0"
    if (g_cfg.startTarget != 0 && g_cfg.startTarget != 1) g_cfg.startTarget = 0;
    g_cfg.scrollStep = _wtoi(bufScroll);
    g_cfg.dotSize = _wtoi(bufDot);
    g_cfg.runexeWhitelist = _wtoi(bufWl);
    g_cfg.runexeScanTimeout = _wtoi(bufScan);
    g_cfg.runexeSkipHidden = _wtoi(bufSkip);
    g_cfg.runexeFuzzyMatch = _wtoi(bufFuzzy);
    g_cfg.filesharePort = _wtoi(bufFsPort);
    if (g_cfg.filesharePort <= 0 || g_cfg.filesharePort > 65535) g_cfg.filesharePort = 7283;
    g_cfg.keyLogEnabled = _wtoi(bufKeyLog);
    if (g_cfg.keyLogEnabled != 0 && g_cfg.keyLogEnabled != 1) g_cfg.keyLogEnabled = 0;

    g_cfg.uploadLimitKb = _wtoi(bufUpLimit);
    g_cfg.chunkSizeMb = _wtoi(bufChunk);
    g_cfg.searchMaxDepth = _wtoi(bufDepth);
    g_cfg.searchMaxResults = _wtoi(bufMaxRes);
    g_cfg.colorIntervalMs = _wtoi(bufColorInt);
    g_cfg.maxUploadFiles = _wtoi(bufMaxFiles);
    g_cfg.cryptMaxConcurrent = _wtoi(bufCryptConc);
    if (g_cfg.cryptMaxConcurrent < 1) g_cfg.cryptMaxConcurrent = 1;
    if (g_cfg.cryptMaxConcurrent > 16) g_cfg.cryptMaxConcurrent = 16;
    g_cfg.cryptPolicy = (lstrcmpiW(bufCryPolicy, L"fallback") == 0) ? 1 : 0;
    if (lstrcmpiW(bufFileSort, L"time") == 0)      g_cfg.fileSort = 1;
    else if (lstrcmpiW(bufFileSort, L"size") == 0) g_cfg.fileSort = 2;
    else                                          g_cfg.fileSort = 0;

    g_cfg.controlPort = _wtoi(bufCtrlPort);
    if (g_cfg.controlPort <= 0 || g_cfg.controlPort > 65535) g_cfg.controlPort = 7299;
    g_cfg.controlListen = bufCtrlListen;
    g_cfg.controlWebServiceExe = bufCtrlExe;
    g_cfg.exitHotkey  = bufExitHk;
    g_cfg.exitHotkey2 = bufExitHk2;
    g_cfg.bgColor     = Mgr_NormalizeHex(bufBgColor);

    // 视频/镜像 [baiqin]
    g_cfg.processMgmtPort = _wtoi(bufPmPort);
    if (g_cfg.processMgmtPort <= 0 || g_cfg.processMgmtPort > 65535) g_cfg.processMgmtPort = 7279;
    g_cfg.videoMode = _wtoi(bufVidMode);
    if (g_cfg.videoMode < 0 || g_cfg.videoMode > 2) g_cfg.videoMode = 2;
    g_cfg.videoFps = _wtoi(bufVidFps);
    if (g_cfg.videoFps < 1) g_cfg.videoFps = 15;
    g_cfg.videoBitrateKbps = _wtoi(bufVidBitrate);
    if (g_cfg.videoBitrateKbps < 1) g_cfg.videoBitrateKbps = 1500;
    g_cfg.videoMinFps = _wtoi(bufVidMinFps);
    if (g_cfg.videoMinFps < 1) g_cfg.videoMinFps = 5;
    g_cfg.videoMaxFps = _wtoi(bufVidMaxFps);
    if (g_cfg.videoMaxFps < g_cfg.videoMinFps) g_cfg.videoMaxFps = g_cfg.videoMinFps;
    g_cfg.keyFrameIntervalSec = _wtoi(bufKeyInt);
    if (g_cfg.keyFrameIntervalSec < 1) g_cfg.keyFrameIntervalSec = 2;
    g_cfg.videoScale = _wtoi(bufVidScale);
    if (g_cfg.videoScale < 50) g_cfg.videoScale = 50;
    if (g_cfg.videoScale > 100) g_cfg.videoScale = 100;
    g_cfg.mirrorExcludeSelf = (_wtoi(bufMirrorExcl) != 0) ? 1 : 0;
    g_cfg.mirrorMaskColor = Mgr_NormalizeHex(bufMaskColor);

    // 全屏客户端 [Baiqin03]
    g_cfg.coverMonitors = (_wcsicmp(bufCoverMon, L"primary") == 0) ? L"primary" : L"all";
    g_cfg.reassertMs = _wtoi(bufReassert);
    if (g_cfg.reassertMs < 100) g_cfg.reassertMs = 100;
    g_cfg.watchdogMinutes = _wtoi(bufWatchdog);
    if (g_cfg.watchdogMinutes < 0) g_cfg.watchdogMinutes = 0;
    g_cfg.hideCursor    = (_wtoi(bufHideCursor) != 0) ? 1 : 0;
    g_cfg.strictMode    = (_wtoi(bufStrict) != 0) ? 1 : 0;
    g_cfg.allowRemoteStop = (_wtoi(bufRemoteStop) != 0) ? 1 : 0;

    // 保护名单只读展示
    g_cfg.suspendProtect = Mgr_ReadProtectSection(L"suspend_protect", useIni);
    g_cfg.killProtect    = Mgr_ReadProtectSection(L"kill_protect", useIni);
}

static bool Mgr_SaveConfig() {   // 返回值: 全部配置项均写入成功返回 true, 任一项失败返回 false
    std::wstring baseDir = Mgr_ConfigBaseDir();
    g_iniPath = baseDir + INI_FILENAME;
    // 落盘前先把 ini 规范为 UTF-16 LE (FF FE), 后续 WritePrivateProfileStringW 继承该编码,
    // 避免中文站点名称等在 ANSI 文件上被写成乱码; 规范化失败不阻断原有写入流程。
    Mgr_EnsureIniUtf16Le(g_iniPath);
    BOOL ok = TRUE;   // 逐项写入结果汇总 (任一项失败即为 FALSE)

    // [baiqin] 主段
    ok &= WritePrivateProfileStringW(L"baiqin", L"IP", g_cfg.ip.c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"Port", std::to_wstring(g_cfg.port).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"SiteName", g_cfg.siteName.c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"FileSharePort", std::to_wstring(g_cfg.filesharePort).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"upload_limit_kb", std::to_wstring(g_cfg.uploadLimitKb).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"JpegQuality", std::to_wstring(g_cfg.jpegQuality).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"FrameIntervalMs", std::to_wstring(g_cfg.frameIntervalMs).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"ArrowStep", std::to_wstring(g_cfg.arrowStep).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"ScrollStep", std::to_wstring(g_cfg.scrollStep).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"DotSize", std::to_wstring(g_cfg.dotSize).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"RunExeWhitelist", std::to_wstring(g_cfg.runexeWhitelist).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"RunExeScanTimeout", std::to_wstring(g_cfg.runexeScanTimeout).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"RunExeSkipHidden", std::to_wstring(g_cfg.runexeSkipHidden).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"RunExeFuzzyMatch", std::to_wstring(g_cfg.runexeFuzzyMatch).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"StopWithMaster2", std::to_wstring(g_cfg.stopWithMaster2).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"StartTarget", std::to_wstring(g_cfg.startTarget).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"KeyLogEnabled", std::to_wstring(g_cfg.keyLogEnabled).c_str(), g_iniPath.c_str());

    // [Server] 共用字段同步
    ok &= WritePrivateProfileStringW(L"Server", L"IP", g_cfg.ip.c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Server", L"Port", std::to_wstring(g_cfg.port).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Server", L"SiteName", g_cfg.siteName.c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Server", L"upload_limit_kb", std::to_wstring(g_cfg.uploadLimitKb).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Server", L"KeyLogEnabled", std::to_wstring(g_cfg.keyLogEnabled).c_str(), g_iniPath.c_str());

    // [Screen] 共用字段同步
    ok &= WritePrivateProfileStringW(L"Screen", L"JpegQuality", std::to_wstring(g_cfg.jpegQuality).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Screen", L"FrameIntervalMs", std::to_wstring(g_cfg.frameIntervalMs).c_str(), g_iniPath.c_str());

    // [Input] 共用字段同步
    ok &= WritePrivateProfileStringW(L"Input", L"ArrowStep", std::to_wstring(g_cfg.arrowStep).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Input", L"ScrollStep", std::to_wstring(g_cfg.scrollStep).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Input", L"DotSize", std::to_wstring(g_cfg.dotSize).c_str(), g_iniPath.c_str());

    // [RunExe] 共用字段同步
    ok &= WritePrivateProfileStringW(L"RunExe", L"Whitelist", std::to_wstring(g_cfg.runexeWhitelist).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"RunExe", L"ScanTimeoutMs", std::to_wstring(g_cfg.runexeScanTimeout).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"RunExe", L"SkipHidden", std::to_wstring(g_cfg.runexeSkipHidden).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"RunExe", L"FuzzyMatch", std::to_wstring(g_cfg.runexeFuzzyMatch).c_str(), g_iniPath.c_str());

    // 独立段
    ok &= WritePrivateProfileStringW(L"upload", L"chunk_size_mb", std::to_wstring(g_cfg.chunkSizeMb).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"upload", L"max_upload_files", std::to_wstring(g_cfg.maxUploadFiles).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"crypt", L"max_concurrent", std::to_wstring(g_cfg.cryptMaxConcurrent).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"crypt", L"fallback_policy",
        g_cfg.cryptPolicy == 1 ? L"fallback" : L"strict", g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"search", L"max_depth", std::to_wstring(g_cfg.searchMaxDepth).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"search", L"max_results", std::to_wstring(g_cfg.searchMaxResults).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"ui", L"color_interval_ms", std::to_wstring(g_cfg.colorIntervalMs).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"web", L"file_sort",
        g_cfg.fileSort == 1 ? L"time" : (g_cfg.fileSort == 2 ? L"size" : L"name"),
        g_iniPath.c_str());

    // [Control] 主控段
    ok &= WritePrivateProfileStringW(L"Control", L"Port", std::to_wstring(g_cfg.controlPort).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Control", L"Listen", g_cfg.controlListen.c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Control", L"WebServiceExe", g_cfg.controlWebServiceExe.c_str(), g_iniPath.c_str());

    // [Baiqin03] 全屏客户端退出快捷键: 写入空串即保留 "ExitHotkey=" 空值形式 (Baiqin03 视为不注册该键)
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"ExitHotkey", g_cfg.exitHotkey.c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"ExitHotkey2", g_cfg.exitHotkey2.c_str(), g_iniPath.c_str());
    // 背景色: 统一写 6 位大写十六进制 (Baiqin03 侧允许前导 '#', 这里输出不带 '#' 的规范形式)
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"BackgroundColor",
        Mgr_NormalizeHex(g_cfg.bgColor).c_str(), g_iniPath.c_str());

    // 视频/镜像 [baiqin] (ProcessMgmtPort 同步一份到 [Server], 与 WebService 写回口径一致)
    ok &= WritePrivateProfileStringW(L"baiqin", L"ProcessMgmtPort", std::to_wstring(g_cfg.processMgmtPort).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Server", L"ProcessMgmtPort", std::to_wstring(g_cfg.processMgmtPort).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"VideoMode", std::to_wstring(g_cfg.videoMode).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"VideoFps", std::to_wstring(g_cfg.videoFps).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"VideoBitrateKbps", std::to_wstring(g_cfg.videoBitrateKbps).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"VideoMinFps", std::to_wstring(g_cfg.videoMinFps).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"VideoMaxFps", std::to_wstring(g_cfg.videoMaxFps).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"KeyFrameIntervalSec", std::to_wstring(g_cfg.keyFrameIntervalSec).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"VideoScale", std::to_wstring(g_cfg.videoScale).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"MirrorExcludeSelf", std::to_wstring(g_cfg.mirrorExcludeSelf).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"baiqin", L"MirrorMaskColor", Mgr_NormalizeHex(g_cfg.mirrorMaskColor).c_str(), g_iniPath.c_str());

    // 全屏客户端 [Baiqin03]
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"CoverMonitors", g_cfg.coverMonitors.c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"ReassertMs", std::to_wstring(g_cfg.reassertMs).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"WatchdogMinutes", std::to_wstring(g_cfg.watchdogMinutes).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"HideCursor", std::to_wstring(g_cfg.hideCursor).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"StrictMode", std::to_wstring(g_cfg.strictMode).c_str(), g_iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Baiqin03", L"AllowRemoteStop", std::to_wstring(g_cfg.allowRemoteStop).c_str(), g_iniPath.c_str());

    return ok != FALSE;
}

// ============================================================================
// [08] 主服务进程控制 (启动 / 停止 / 状态检测)
// ============================================================================
static bool Mgr_CheckProcessRunning(const wchar_t* exeName) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return found;
}

static bool Mgr_IsMainServiceRunning() {
    // 双保险: 先查互斥体, 再查进程快照
    HANDLE hMutex = OpenMutexW(SYNCHRONIZE, FALSE, MAIN_MUTEX_NAME);
    if (hMutex) {
        CloseHandle(hMutex);
        return true;
    }
    return Mgr_CheckProcessRunning(MAIN_EXE_NAME);
}

static void Mgr_StopMainService() {
    HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, EXIT_EVENT_NAME);
    if (hEvent) {
        SetEvent(hEvent);
        CloseHandle(hEvent);
    }
}

static bool Mgr_StartMainService() {
    std::wstring exePath = Mgr_GetExeDir() + MAIN_EXE_NAME;
    if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_hWnd, L"同目录未找到 LANRemoteControlWebService.exe", L"提示",
                    MB_OK | MB_ICONINFORMATION);
        return false;
    }
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::wstring workDir = Mgr_GetExeDir();
    BOOL ok = CreateProcessW(exePath.c_str(), NULL, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, workDir.c_str(), &si, &pi);
    if (ok) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        // 等待进程完全初始化后重试检测 (最多3次, 每次300ms)
        for (int i = 0; i < 3; i++) {
            Sleep(300);
            if (Mgr_CheckProcessRunning(MAIN_EXE_NAME)) break;
        }
        return true;
    } else {
        std::wstring msg = L"启动主服务失败 (错误码: " +
            std::to_wstring((unsigned long)GetLastError()) + L")";
        MessageBoxW(g_hWnd, msg.c_str(), L"提示", MB_OK | MB_ICONERROR);
        return false;
    }
}

// 打开"关于"弹窗: 拉起同目录独立程序 BaiqinAboutLanRcWebSvc.exe, 窗口可见、不等待退出
static void Mgr_ShowAbout() {
    std::wstring exePath = Mgr_GetExeDir() + ABOUT_EXE_NAME;
    if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_hWnd, L"同目录未找到关于程序 BaiqinAboutLanRcWebSvc.exe", L"提示",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi = {};
    std::wstring workDir = Mgr_GetExeDir();
    BOOL ok = CreateProcessW(exePath.c_str(), NULL, NULL, NULL, FALSE,
                             0, NULL, workDir.c_str(), &si, &pi);
    if (ok) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    } else {
        std::wstring msg = L"打开关于弹窗失败 (错误码: " +
            std::to_wstring((unsigned long)GetLastError()) + L")";
        MessageBoxW(g_hWnd, msg.c_str(), L"提示", MB_OK | MB_ICONERROR);
    }
}

// 启动来源 B: 经 Baiqin01.exe 启动主服务。
// Baiqin01 内部流程: 检测防火墙 → 若开启则 netsh 关闭全部 profile → Sleep(1430)
// → 拉起 LANRemoteControlWebService.exe → Sleep(200) → 自身退出; 防火墙未开启
// 时无延迟直接拉起。Master 此处只负责启动 Baiqin01.exe, 不得再自行拉起主服务,
// 避免两路重复启动; 也不等待其退出 (它是短命进程, 会自行退出)。
// 轮询仅用于状态灯刷新判断: 上限放宽到 5 秒 (17 x 300ms), 兼容 1.43 秒延迟 + netsh 耗时。
static bool Mgr_StartViaBaiqin01() {
    std::wstring exePath = Mgr_GetExeDir() + BAIQIN01_EXE_NAME;
    if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_hWnd, L"同目录未找到 Baiqin01.exe, 已改为直接启动主服务", L"提示",
                    MB_OK | MB_ICONINFORMATION);
        Mgr_StartMainService();   // 兜底回退: 缺 Baiqin01.exe 时不静默失败
        return false;
    }
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::wstring workDir = Mgr_GetExeDir();
    BOOL ok = CreateProcessW(exePath.c_str(), NULL, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, workDir.c_str(), &si, &pi);
    if (!ok) {
        std::wstring msg = L"启动 Baiqin01.exe 失败 (错误码: " +
            std::to_wstring((unsigned long)GetLastError()) + L")";
        MessageBoxW(g_hWnd, msg.c_str(), L"提示", MB_OK | MB_ICONERROR);
        return false;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    // 等待主服务就绪: Baiqin01 内部可能有 1.43 秒延迟 + netsh 耗时,
    // 轮询上限放宽到 5 秒 (每 300ms 检测一次), 只用于状态灯刷新判断
    for (int i = 0; i < 17; i++) {
        Sleep(300);
        if (Mgr_IsMainServiceRunning()) break;
    }

    // 规则写入宽限: Baiqin01 先补规则再延迟拉起宿主, 轮询到主服务后再留一段落盘时间,
    // 随后回读注册表权威口径校验加入结果; 判定一律以注册表真实命中为准, 不预设成功
    Sleep(1200);
    int expected = 0, hit = 0;
    BOOL readOk = Mgr_VerifyFirewallRules(&expected, &hit);
    int protCount = Mgr_CountProtectedAttributes();
    if (!readOk) {
        Mgr_ShowSaveToast(g_hWnd, L"无法读取防火墙规则，请以管理员身份运行", 2);
    } else if (expected == 0) {
        // 目录中未发现名单内程序, 无规则可校验, 不弹加入提示
    } else if (hit == 0) {
        Mgr_ShowSaveToast(g_hWnd, L"防火墙规则未加入，可能被安全软件拦截", 2);
    } else if (hit < expected) {
        WCHAR szTip[160];
        wsprintfW(szTip, L"防火墙规则部分加入：成功 %d 条，缺失 %d 条，文件属性：%d 项", hit, expected - hit, protCount);
        Mgr_ShowSaveToast(g_hWnd, szTip, 2);
    } else {
        WCHAR szTip[160];
        wsprintfW(szTip, L"已加入防火墙规则：%d 条，文件属性：%d 项", hit, protCount);
        Mgr_ShowSaveToast(g_hWnd, szTip, 0);
    }
    return true;
}

static void Mgr_StopFileShareService() {
    // 通过命名事件优雅退出(与主服务退出机制一致)
    HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, FS_SHUTDOWN_EVENT);
    if (hEvent) {
        SetEvent(hEvent);
        CloseHandle(hEvent);
        // 等待进程退出(最多约2秒)
        for (int i = 0; i < 10; i++) {
            if (!Mgr_CheckProcessRunning(FS_EXE_NAME)) break;
            Sleep(200);
        }
    }
}

// 停止壁纸服务: 按进程名找到PID并结束(壁纸服务无命名事件, 直接终止)
static void Mgr_StopWallpaperService() {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    BOOL found = FALSE;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, WP_EXE_NAME) == 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hProc) { TerminateProcess(hProc, 0); CloseHandle(hProc); found = TRUE; }
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    (void)found;
}

// 停止进程管理服务: 按进程名找到PID并结束
static void Mgr_StopProcessMgmtService() {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    BOOL found = FALSE;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, PM_EXE_NAME) == 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hProc) { TerminateProcess(hProc, 0); CloseHandle(hProc); found = TRUE; }
            }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    (void)found;
}

// 一键启动: 按"启动来源"二选一
//   0=直接启动 LANRemoteControlWebService.exe (默认, 与原版行为一致)
//   1=经 Baiqin01.exe 启动 (由 Baiqin01 关闭防火墙并延迟 1.43 秒后拉起主服务,
//     此分支代码中不存在任何再启动 LANRemoteControlWebService.exe 的调用)
//   3 个子进程 (BaiqinProcessManagement / LANFileShareSvc / LANRemoteWallpaperServer)
//   已由 BaiqinLANSubProcessLauncher.dll 在主服务启动时连带拉起, 此处不再重复启动
static void Mgr_StartAllServices() {
    if (Mgr_IsMainServiceRunning()) {
        return;   // 已在运行: 无论选 A 还是 B 都不做任何动作
    }
    if (g_cfg.startTarget == 1) {
        Mgr_StartViaBaiqin01();
        return;   // 走 Baiqin01 分支后直接返回, 不再自行启动主服务
    }
    Mgr_StartMainService();
}

// 停止 Master2 服务控制台: 置全局退出事件(仅 Master2 运行时事件才存在, 未运行则跳过)
static void Mgr_StopMaster2Console() {
    HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, MASTER2_EXIT_EVENT);
    if (hEvt) {
        SetEvent(hEvt);
        CloseHandle(hEvt);
    }
}

// 启动来源选择下拉菜单(点击"启动服务"右侧 ▼ 展开), 选择结果持久化到 baiqin_config.ini [baiqin] StartTarget
// 交互与 Mgr_PopupStopMenu 完全对称: 选中即写 ini (启动方式配置区下拉已移除, 无需同步)
static void Mgr_PopupStartMenu(HWND hWnd) {
    const UINT ID_START_DIRECT  = 1;   // 直接启动 WebService
    const UINT ID_START_VIA_B01 = 2;   // 经 Baiqin01 启动
    HMENU hMenu = CreatePopupMenu();
    AppendMenuW(hMenu, MF_STRING, ID_START_DIRECT,  L"直接启动 WebService");
    AppendMenuW(hMenu, MF_STRING, ID_START_VIA_B01, L"经 Baiqin01 启动（关闭防火墙后拉起）");
    CheckMenuItem(hMenu, g_cfg.startTarget ? ID_START_VIA_B01 : ID_START_DIRECT, MF_BYCOMMAND | MF_CHECKED);
    POINT pt = { g_btnStartArrow.rect.left, g_btnStartArrow.rect.bottom };
    ClientToScreen(hWnd, &pt);
    UINT sel = (UINT)TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_NONOTIFY,
                                    pt.x, pt.y, 0, hWnd, NULL);
    DestroyMenu(hMenu);
    if (sel == ID_START_DIRECT || sel == ID_START_VIA_B01) {
        int newVal = (sel == ID_START_VIA_B01) ? 1 : 0;
        if (newVal != g_cfg.startTarget) {
            g_cfg.startTarget = newVal;
            if (!Mgr_SaveConfig()) {
                MessageBoxW(hWnd, L"配置写入失败: 无法保存到 ini 文件", L"错误", MB_OK | MB_ICONERROR);
            }
        }
    }
}

// 停止方式选择下拉菜单(点击"停止服务"右侧 ▼ 展开), 选择结果持久化到 baiqin_config.ini [baiqin] StopWithMaster2
static void Mgr_PopupStopMenu(HWND hWnd) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;
    const UINT ID_STOP_ONLY    = 1;   // 仅停止 WebService
    const UINT ID_STOP_WITH_M2 = 2;   // 停止 WebService + 连带停止 Master2
    AppendMenuW(hMenu, MF_STRING, ID_STOP_ONLY,  L"仅停止 WebService（Master2 保留运行）");
    AppendMenuW(hMenu, MF_STRING, ID_STOP_WITH_M2, L"停止 WebService 并连带停止 Master2");
    CheckMenuItem(hMenu, g_cfg.stopWithMaster2 ? ID_STOP_WITH_M2 : ID_STOP_ONLY, MF_BYCOMMAND | MF_CHECKED);
    POINT pt = { g_btnStopArrow.rect.left, g_btnStopArrow.rect.bottom };
    ClientToScreen(hWnd, &pt);
    UINT sel = (UINT)TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_NONOTIFY,
                                    pt.x, pt.y, 0, hWnd, NULL);
    DestroyMenu(hMenu);
    if (sel == ID_STOP_ONLY || sel == ID_STOP_WITH_M2) {
        int newVal = (sel == ID_STOP_WITH_M2) ? 1 : 0;
        if (newVal != g_cfg.stopWithMaster2) {
            g_cfg.stopWithMaster2 = newVal;
            if (!Mgr_SaveConfig()) {
                MessageBoxW(hWnd, L"配置写入失败: 无法保存到 ini 文件", L"错误", MB_OK | MB_ICONERROR);
            }
        }
        // 同步配置区"停止方式"下拉
        SendDlgItemMessageW(hWnd, IDC_COMBO_STOPMODE, CB_SETCURSEL, (WPARAM)g_cfg.stopWithMaster2, 0);
    }
}

// 一键停止: 同时优雅退出主服务 + 文件互传服务
static void Mgr_StopAllServices() {
    if (Mgr_IsMainServiceRunning()) {
        Mgr_StopMainService();
        Sleep(800);
    }
    // 按"停止方式"选择: 0=仅停止WebService  1=连带停止Master2
    if (g_cfg.stopWithMaster2) {
        Mgr_StopMaster2Console();
    }
    if (Mgr_CheckProcessRunning(FS_EXE_NAME)) {
        Mgr_StopFileShareService();
    }
    if (Mgr_CheckProcessRunning(WP_EXE_NAME)) {
        Mgr_StopWallpaperService();
    }
    if (Mgr_CheckProcessRunning(PM_EXE_NAME)) {
        Mgr_StopProcessMgmtService();
    }
}

static void Mgr_UpdateStatus() {
    bool running = Mgr_IsMainServiceRunning();
    static bool s_lastRunning = false;
    g_serviceRunning = running;
    // 仅在运行状态发生变化时才整窗重绘; 状态不变时定时器轮询不刷窗,
    // 避免周期性整窗 WM_PAINT 与滚动重排叠加成闪烁/残影。
    if (running != s_lastRunning) {
        s_lastRunning = running;
        if (g_hWnd && IsWindow(g_hWnd)) {
            InvalidateRect(g_hWnd, NULL, FALSE);
        }
    }
}

// ============================================================================
// [08b] 本机 IPv4 地址 (状态胶囊运行中文案展示用)
// ============================================================================
static bool g_wsaInited = false;

// 获取本机 IPv4 地址: 优先取非回环地址; 失败时回退 127.0.0.1
static void Mgr_GetLocalIPv4(wchar_t* out, int cch) {
    if (!out || cch <= 0) return;
    // 默认回退地址 (检查 lstrcpynW 返回值, 修复静态分析警告 C6031 "返回值被忽略")
    if (!lstrcpynW(out, L"127.0.0.1", cch)) return;
    if (!g_wsaInited) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
        g_wsaInited = true;
    }
    char host[256] = {0};
    if (gethostname(host, (int)sizeof(host)) != 0) return;
    ADDRINFOA hints = {};
    hints.ai_family   = AF_INET;       // 仅取 IPv4
    hints.ai_socktype = SOCK_STREAM;
    ADDRINFOA* res = nullptr;
    if (getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) return;
    for (ADDRINFOA* p = res; p; p = p->ai_next) {
        if (p->ai_family != AF_INET || !p->ai_addr) continue;
        sockaddr_in* sa = (sockaddr_in*)p->ai_addr;
        char ip[64] = {0};
        if (inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof(ip))) {
            MultiByteToWideChar(CP_UTF8, 0, ip, -1, out, cch);
            if (lstrcmpW(out, L"127.0.0.1") != 0) break;   // 跳过回环, 优先真实网卡地址
        }
    }
    freeaddrinfo(res);
}

// ============================================================================
// [09] k02.gif 动态插画 (保留原有加载与多帧渲染逻辑)
// ============================================================================
// 确保 k02.gif 存在: 缺失时由 BaiqinDynamicImageLibrary.exe 释放
static bool Mgr_EnsureGifFile() {
    WCHAR szExeDir[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, szExeDir, MAX_PATH);
    LPWSTR p = wcsrchr(szExeDir, L'\\');
    if (p) p[1] = L'\0';
    WCHAR szGif[MAX_PATH] = {0};
    wsprintfW(szGif, L"%sk02.gif", szExeDir);
    if (GetFileAttributesW(szGif) != INVALID_FILE_ATTRIBUTES) return true;
    WCHAR szDynExe[MAX_PATH] = {0};
    wsprintfW(szDynExe, L"%sBaiqinDynamicImageLibrary.exe", szExeDir);
    if (GetFileAttributesW(szDynExe) == INVALID_FILE_ATTRIBUTES) return false;
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(szDynExe, NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, szExeDir, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 3000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return GetFileAttributesW(szGif) != INVALID_FILE_ATTRIBUTES;
}

// 从磁盘加载 k02.gif (由 BaiqinDynamicImageLibrary.exe 释放)
static bool Mgr_LoadGifFromFile() {
    WCHAR szExeDir[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, szExeDir, MAX_PATH);
    LPWSTR p = wcsrchr(szExeDir, L'\\');
    if (p) p[1] = L'\0';
    WCHAR szGif[MAX_PATH] = {0};
    wsprintfW(szGif, L"%sk02.gif", szExeDir);
    g_gifBitmap = Gdiplus::Bitmap::FromFile(szGif, FALSE);
    if (!g_gifBitmap || g_gifBitmap->GetLastStatus() != Gdiplus::Ok) {
        if (g_gifBitmap) { delete g_gifBitmap; g_gifBitmap = nullptr; }
        return false;
    }
    GUID guidDimension = Gdiplus::FrameDimensionTime;
    g_gifFrameCount = g_gifBitmap->GetFrameCount(&guidDimension);
    g_gifCurrFrame = 0;
    return g_gifFrameCount > 1;
}

// GDI+ 多帧动画渲染 (FrameDimensionTime 逐帧)
static void Mgr_DrawGifFrame(HDC hdc, RECT rcDst) {
    if (!g_gifBitmap) return;
    Gdiplus::Graphics g(hdc);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
    GUID guidDimension = Gdiplus::FrameDimensionTime;
    g_gifBitmap->SelectActiveFrame(&guidDimension, g_gifCurrFrame);
    g.DrawImage(g_gifBitmap,
                (INT)rcDst.left, (INT)rcDst.top,
                (INT)(rcDst.right - rcDst.left),
                (INT)(rcDst.bottom - rcDst.top));
}

// ============================================================================
// [10] 自绘辅助函数 (浅色主题)
// ============================================================================
static COLORREF LerpColor(COLORREF c1, COLORREF c2, float t) {
    int r = (int)(GetRValue(c1) + (GetRValue(c2) - GetRValue(c1)) * t);
    int g = (int)(GetGValue(c1) + (GetGValue(c2) - GetGValue(c1)) * t);
    int b = (int)(GetBValue(c1) + (GetBValue(c2) - GetBValue(c1)) * t);
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    return RGB(r, g, b);
}

// ============================================================================
// [10a] 线性渐变 (纯 GDI 实现)
// 实测发现部分精简版 Windows 的 msimg32.dll GradientFill 为空实现
// (返回成功但不绘制), 导致标题栏/按钮渐变全部渲染成背景白色。
// 改用纯 GDI 逐像素插值, 不依赖任何 DLL, 任意 Windows 机器 (含 B 客户机)
// 与任意新旧 SDK 均可编译/运行, 效果平滑 (渐变行数为矩形边长, 毫秒级)。
// ============================================================================

// 线性渐变填充矩形
static void DrawGradientRect(HDC hdc, const RECT& rc, COLORREF c1, COLORREF c2, bool horizontal) {
    int x0 = rc.left, y0 = rc.top;
    int x1 = rc.right, y1 = rc.bottom;
    if (x1 <= x0 || y1 <= y0) return;
    int len = horizontal ? (x1 - x0) : (y1 - y0);
    if (len < 1) return;
    int span = len - 1;
    for (int i = 0; i < len; i++) {
        float t = (float)i / (float)span;
        COLORREF c = LerpColor(c1, c2, t);
        HBRUSH hb = CreateSolidBrush(c);
        if (horizontal) {
            RECT r = { x0 + i, y0, x0 + i + 1, y1 };
            FillRect(hdc, &r, hb);
        } else {
            RECT r = { x0, y0 + i, x1, y0 + i + 1 };
            FillRect(hdc, &r, hb);
        }
        DeleteObject(hb);
    }
}

// 圆角矩形 + 渐变填充
static void DrawRoundGradientRect(HDC hdc, const RECT& rc, int radius, COLORREF c1, COLORREF c2, bool horizontal) {
    HRGN rgn = CreateRoundRectRgn(rc.left, rc.top, rc.right + 1, rc.bottom + 1, radius, radius);
    int saved = SaveDC(hdc);
    SelectClipRgn(hdc, rgn);
    DrawGradientRect(hdc, rc, c1, c2, horizontal);
    RestoreDC(hdc, saved);
    DeleteObject(rgn);
}

// 圆角矩形纯色填充
static void DrawRoundSolidRect(HDC hdc, const RECT& rc, int radius, COLORREF fill) {
    HBRUSH hBrush = CreateSolidBrush(fill);
    HPEN hPen = CreatePen(PS_NULL, 0, 0);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, hBrush);
    HPEN oldPen = (HPEN)SelectObject(hdc, hPen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(hBrush);
    DeleteObject(hPen);
}

// 圆角矩形描边
static void DrawRoundRectBorder(HDC hdc, const RECT& rc, int radius, COLORREF border, int width) {
    HPEN hPen = CreatePen(PS_SOLID, width, border);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    HPEN oldPen = (HPEN)SelectObject(hdc, hPen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(hPen);
}

// 渐变操作按钮 (启动/停止/保存)
static void DrawActionButton(HDC hdc, const UIControl& btn, const wchar_t* text,
                             COLORREF c1, COLORREF c2, bool withArrow) {
    if (!btn.enabled) {
        c1 = RGB(176, 176, 176);
        c2 = RGB(192, 192, 192);
    } else if (btn.hover) {
        c1 = LerpColor(c1, RGB(255, 255, 255), 0.12f);
        c2 = LerpColor(c2, RGB(255, 255, 255), 0.12f);
    }
    if (btn.pressed) {
        c1 = LerpColor(c1, RGB(0, 0, 0), 0.12f);
        c2 = LerpColor(c2, RGB(0, 0, 0), 0.12f);
    }
    int radius = 9;
    int btnH = btn.rect.bottom - btn.rect.top;
    if (radius > btnH / 2) radius = btnH / 2;
    DrawRoundGradientRect(hdc, btn.rect, radius, c1, c2, false);
    DrawRoundRectBorder(hdc, btn.rect, radius,
                        btn.hover ? RGB(255, 255, 255) : LerpColor(c1, RGB(0, 0, 0), 0.28f), 1);

    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontBtn);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    RECT textRc = btn.rect;
    if (withArrow) textRc.right -= 32;
    InflateRect(&textRc, -8, 0);
    DrawTextW(hdc, text, -1, &textRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (withArrow) {
        RECT arrowRc = { btn.rect.right - 30, btn.rect.top, btn.rect.right - 4, btn.rect.bottom };
        DrawTextW(hdc, L"\u25BC", -1, &arrowRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(hdc, oldFont);
}

// 启动按钮右侧 ▼ 箭头区绘制: 仅绘制向下三角, 颜色继承按钮文字色(白),
// 与停止按钮箭头视觉一致 (按钮禁用时由 DrawActionButton 整体变灰, 此处直接跳过)。
// 按需求调整: 已移除分隔竖线与光标悬停/按下时的高亮特效
static void Mgr_DrawStartArrowZone(HDC hdc) {
    if (!g_btnStart.enabled) return;
    const RECT& rc = g_btnStartArrow.rect;
    // 向下三角 (与停止按钮箭头同一字体同一字形)
    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontBtn);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    RECT arrowRc = { rc.right - 30, rc.top, rc.right - 4, rc.bottom };
    DrawTextW(hdc, L"\u25BC", -1, &arrowRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, oldFont);
}

// 底部条圆形"防火墙规则移除"按钮: 圆环 + 内部红色 45° 斜杠 (视觉等同 🚳, 不依赖 emoji 字体)
// 悬停: 圆环变红 + 底色淡红; 按下: 底色加深; 禁用: 整体变灰
static void DrawFwCleanButton(HDC hdc) {
    const UIControl& btn = g_btnFwClean;
    COLORREF border = RGB(208, 213, 223);
    COLORREF fill   = RGB(250, 251, 253);
    if (!btn.enabled) { border = RGB(176, 176, 176); fill = RGB(240, 240, 240); }
    else if (btn.hover) { border = RGB(224, 75, 75); fill = RGB(255, 245, 245); }
    if (btn.pressed) fill = RGB(255, 232, 232);
    HBRUSH hBr = CreateSolidBrush(fill);
    HPEN hPen = CreatePen(PS_SOLID, 2, border);
    HGDIOBJ oldBr = SelectObject(hdc, hBr);
    HGDIOBJ oldPen = SelectObject(hdc, hPen);
    Ellipse(hdc, btn.rect.left, btn.rect.top, btn.rect.right, btn.rect.bottom);
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBr);
    DeleteObject(hPen);
    DeleteObject(hBr);
    if (btn.enabled) {
        // 内部斜杠: 左下 → 右上 45° 红色 3px, 两端各留 8px 内边距 (6px 留白 + 2px 圆环描边)
        HPEN hRed = CreatePen(PS_SOLID, 3, RGB(224, 75, 75));
        HGDIOBJ oldPen2 = SelectObject(hdc, hRed);
        int pad = 8;
        int cx = (btn.rect.left + btn.rect.right) / 2;
        int cy = (btn.rect.top + btn.rect.bottom) / 2;
        int half = (btn.rect.right - btn.rect.left) / 2 - pad;
        MoveToEx(hdc, cx - half, cy + half, NULL);
        LineTo(hdc, cx + half, cy - half);
        SelectObject(hdc, oldPen2);
        DeleteObject(hRed);
    }
}

// 底部条圆形"关于"按钮: 圆环 + 内部 ⓘ (信息) 符号; 悬停变蓝, 按下加深, 禁用变灰
static void DrawAboutButton(HDC hdc) {
    const UIControl& btn = g_btnAbout;
    COLORREF border = RGB(208, 213, 223);
    COLORREF fill   = RGB(250, 251, 253);
    COLORREF mark   = RGB(47, 111, 179);
    if (!btn.enabled) { border = RGB(176, 176, 176); fill = RGB(240, 240, 240); mark = RGB(150, 150, 150); }
    else if (btn.hover) { border = RGB(47, 111, 179); fill = RGB(235, 242, 251); }
    if (btn.pressed) fill = RGB(214, 229, 245);
    HBRUSH hBr = CreateSolidBrush(fill);
    HPEN hPen = CreatePen(PS_SOLID, 2, border);
    HGDIOBJ oldBr = SelectObject(hdc, hBr);
    HGDIOBJ oldPen = SelectObject(hdc, hPen);
    Ellipse(hdc, btn.rect.left, btn.rect.top, btn.rect.right, btn.rect.bottom);
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBr);
    DeleteObject(hPen);
    DeleteObject(hBr);
    if (btn.enabled) {
        HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontAbout);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, mark);
        RECT markRc = btn.rect;
        INT side = btn.rect.right - btn.rect.left;
        INT pad = (INT)(side * 0.10 + 0.5);   // 图标与圆形边框四周留 10% 间隙
        InflateRect(&markRc, -pad, -pad);
        DrawTextW(hdc, L"\u24D8", -1, &markRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldFont);
    }
}

// 标题栏 (蓝渐变 + 标题 + 最小化/最大化/关闭按钮)
static void DrawCaptionGlyph(HDC hdc, const RECT& rc, int kind) {
    int cx = (rc.left + rc.right) / 2;
    int cy = (rc.top + rc.bottom) / 2;
    HPEN hPen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
    HPEN oldPen = (HPEN)SelectObject(hdc, hPen);
    if (kind == 0) {          // 最小化: 居中短横线
        MoveToEx(hdc, cx - 9, cy + 6, NULL);
        LineTo(hdc, cx + 9, cy + 6);
    } else if (kind == 1) {   // 最大化: 居中圆角方框 + 顶部两条凸起竖线 (Windows11 风格)
        HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
        RoundRect(hdc, cx - 8, cy - 6, cx + 8, cy + 7, 3, 3);
        MoveToEx(hdc, cx - 8, cy - 6, NULL);
        LineTo(hdc, cx - 8, cy - 9);
        MoveToEx(hdc, cx - 3, cy - 6, NULL);
        LineTo(hdc, cx - 3, cy - 9);
        SelectObject(hdc, oldBrush);
    } else if (kind == 2) {   // 还原: 双层圆角方框 (居中)
        HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
        RoundRect(hdc, cx - 6, cy - 4, cx + 9, cy + 7, 3, 3);
        RoundRect(hdc, cx - 9, cy - 7, cx + 5, cy + 4, 3, 3);
        SelectObject(hdc, oldBrush);
    } else {                  // 关闭: X 居中
        MoveToEx(hdc, cx - 8, cy - 8, NULL);
        LineTo(hdc, cx + 8, cy + 8);
        MoveToEx(hdc, cx + 8, cy - 8, NULL);
        LineTo(hdc, cx - 8, cy + 8);
    }
    SelectObject(hdc, oldPen);
    DeleteObject(hPen);
}

static void DrawCaptionButton(HDC hdc, const UIControl& btn, bool isClose) {
    // 现代风格: 悬停/按下显示圆角背景, 关闭按钮悬停红色
    RECT bgRc = btn.rect;
    bgRc.left += 3; bgRc.top += 4; bgRc.right -= 3; bgRc.bottom -= 4;
    if (btn.hover || btn.pressed) {
        COLORREF bg;
        if (isClose) bg = btn.pressed ? RGB(168, 6, 28) : RGB(224, 34, 60);
        else         bg = btn.pressed ? LerpColor(RGB(74, 143, 214), RGB(255, 255, 255), 0.08f)
                                      : LerpColor(RGB(74, 143, 214), RGB(255, 255, 255), 0.22f);
        HBRUSH h = CreateSolidBrush(bg);
        HPEN p = CreatePen(PS_SOLID, 1, bg);
        HGDIOBJ ob = SelectObject(hdc, h);
        HGDIOBJ op = SelectObject(hdc, p);
        RoundRect(hdc, bgRc.left, bgRc.top, bgRc.right, bgRc.bottom, 8, 8);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(p);
        DeleteObject(h);
    }
    int kind = isClose ? 3 : (&btn == &g_capMin ? 0 : (IsZoomed(g_hWnd) ? 2 : 1));
    DrawCaptionGlyph(hdc, btn.rect, kind);
}

static void DrawTitleBar(HDC hdc) {
    DrawGradientRect(hdc, g_titleBarRect, COLOR_TITLE_A, COLOR_TITLE_B, true);
    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontTitleBar);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    RECT textRc = { 18, 0, g_titleBarRect.right - 160, g_titleBarRect.bottom };
    if (BAIQIN_MASTER_WINDOW_TITLE[0]) {   // 标题宏置空时跳过绘制, 不显示标题文字
        DrawTextW(hdc, BAIQIN_MASTER_WINDOW_TITLE, -1, &textRc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    SelectObject(hdc, oldFont);
    DrawCaptionButton(hdc, g_capMin, false);
    DrawCaptionButton(hdc, g_capClose, true);
}

// 顶部条
static void DrawTopBar(HDC hdc) {
    HBRUSH h = CreateSolidBrush(COLOR_TOP_BAR);
    FillRect(hdc, &g_topBarRect, h);
    DeleteObject(h);
    HPEN hLine = CreatePen(PS_SOLID, 1, COLOR_TOP_BORDER);
    HPEN oldPen = (HPEN)SelectObject(hdc, hLine);
    MoveToEx(hdc, 0, g_topBarRect.bottom - 1, NULL);
    LineTo(hdc, g_topBarRect.right, g_topBarRect.bottom - 1);
    SelectObject(hdc, oldPen);
    DeleteObject(hLine);
}

// 状态指示器 (外圈 + 内圆) + 文字
static void DrawStatusPill(HDC hdc) {
    DrawRoundSolidRect(hdc, g_statusPillRect, (g_statusPillRect.bottom - g_statusPillRect.top) / 2, RGB(255, 255, 255));
    DrawRoundRectBorder(hdc, g_statusPillRect, (g_statusPillRect.bottom - g_statusPillRect.top) / 2, COLOR_CARD_BORDER, 1);

    int dotCx = g_statusPillRect.left + 26;
    int dotCy = (g_statusPillRect.top + g_statusPillRect.bottom) / 2;
    COLORREF dotColor = g_serviceRunning ? COLOR_LED_ON : COLOR_LED_OFF;
    HBRUSH hRing = CreateSolidBrush(g_serviceRunning ? RGB(213, 244, 226) : RGB(255, 226, 222));
    HPEN hNoPen = (HPEN)GetStockObject(NULL_PEN);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, hRing);
    HPEN oldPen = (HPEN)SelectObject(hdc, hNoPen);
    Ellipse(hdc, dotCx - 11, dotCy - 11, dotCx + 11, dotCy + 11);
    SelectObject(hdc, oldBrush);
    HBRUSH hDot = CreateSolidBrush(dotColor);
    SelectObject(hdc, hDot);
    Ellipse(hdc, dotCx - 6, dotCy - 6, dotCx + 6, dotCy + 6);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(hRing);
    DeleteObject(hDot);

    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontStatus);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COLOR_TEXT_MAIN);
    // 状态文字: "远控状态：" 前缀固定不变 (见 .h: BAIQIN_MASTER_STATUS_PREFIX)
    // 运行中 = 前缀 + 连接提示 (本机 IPv4 + 服务端口) / 停止 = 前缀 + OFF
    wchar_t statusText[256];
    if (g_serviceRunning) {
        wchar_t localIp[64] = L"";
        Mgr_GetLocalIPv4(localIp, 64);
        wsprintfW(statusText, BAIQIN_MASTER_STATUS_PREFIX BAIQIN_MASTER_STATUS_RUNNING_FMT,
                  localIp, g_cfg.port);
    } else {
        wsprintfW(statusText, L"%s%s", BAIQIN_MASTER_STATUS_PREFIX, BAIQIN_MASTER_STATUS_STOPPED);
    }
    RECT textRc = { g_statusPillRect.left + 42, g_statusPillRect.top,
                    g_statusPillRect.right - 10, g_statusPillRect.bottom };
    DrawTextW(hdc, statusText, -1, &textRc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(hdc, oldFont);
}

// k02.gif 插画区 (带浅色边框; 缺失时灰色占位, 不显示文字)
static void DrawGifBox(HDC hdc) {
    DrawRoundSolidRect(hdc, g_gifRect, 8, RGB(238, 242, 248));
    DrawRoundRectBorder(hdc, g_gifRect, 8, COLOR_CARD_BORDER, 1);
    if (g_gifBitmap) {
        RECT inner = g_gifRect;
        InflateRect(&inner, -2, -2);
        Mgr_DrawGifFrame(hdc, inner);
    }
}

// 分组卡片 (白底 + 边框 + 标题 + 分隔线)
static void DrawCard(HDC hdc, const RECT& rc, const wchar_t* title) {
    DrawRoundSolidRect(hdc, rc, 8, RGB(255, 255, 255));
    DrawRoundRectBorder(hdc, rc, 8, COLOR_CARD_BORDER, 1);
    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontTitle);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COLOR_CARD_TITLE);
    RECT titleRc = { rc.left + 12, rc.top + 6, rc.right - 12, rc.top + 24 };
    DrawTextW(hdc, title, -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(hdc, oldFont);
    HPEN hLine = CreatePen(PS_SOLID, 1, RGB(238, 242, 248));
    HPEN oldPen = (HPEN)SelectObject(hdc, hLine);
    MoveToEx(hdc, rc.left + 12, rc.top + 30, NULL);
    LineTo(hdc, rc.right - 12, rc.top + 30);
    SelectObject(hdc, oldPen);
    DeleteObject(hLine);
}

// 字段标签 (rowGap 必须与 Mgr_FieldRect 的行距一致, 保证标签与输入框对齐)
static void DrawFieldLabel(HDC hdc, const RECT& card, int row, int col, const wchar_t* text, int rowGap = 28) {
    int rowTop = card.top + 28 + row * rowGap;
    int innerW = (card.right - card.left) - 28;
    int labelW = 106;
    int fw = (innerW - labelW * 2 - 10 * 2 - 12) / 2;
    int x = card.left + 14;
    if (col == 1) x += labelW + 10 + fw + 12;   // col1 标签紧邻输入框左侧(间距10), 与 Mgr_FieldRect 的 col1 输入框对齐
    RECT lr = { x, rowTop, x + labelW, rowTop + 25 };
    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontLabel);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COLOR_TEXT_DIM);
    DrawTextW(hdc, text, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(hdc, oldFont);
}

static void DrawFieldLabelWide(HDC hdc, const RECT& card, int row, const wchar_t* text, int rowGap = 28) {
    int rowTop = card.top + 28 + row * rowGap;
    RECT lr = { card.left + 14, rowTop, card.left + 14 + 106, rowTop + 25 };
    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontLabel);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COLOR_TEXT_DIM);
    DrawTextW(hdc, text, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(hdc, oldFont);
}

// 底部条
static void DrawFooter(HDC hdc) {
    HBRUSH h = CreateSolidBrush(COLOR_PANEL);
    FillRect(hdc, &g_footerRect, h);
    DeleteObject(h);
    HPEN hLine = CreatePen(PS_SOLID, 1, COLOR_TOP_BORDER);
    HPEN oldPen = (HPEN)SelectObject(hdc, hLine);
    MoveToEx(hdc, 0, g_footerRect.top, NULL);
    LineTo(hdc, g_footerRect.right, g_footerRect.top);
    SelectObject(hdc, oldPen);
    DeleteObject(hLine);

    HFONT oldFont = (HFONT)SelectObject(hdc, g_hFontHint);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COLOR_TEXT_HINT);
    RECT hintRc = { 18, g_footerRect.top, g_btnFwClean.rect.left - 12, g_footerRect.bottom };
    DrawTextW(hdc, L"配置保存后立即生效", -1, &hintRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(hdc, oldFont);

    DrawFwCleanButton(hdc);
    DrawAboutButton(hdc);
    DrawActionButton(hdc, g_btnSave, L"保存并停止", COLOR_SAVE_A, COLOR_SAVE_B, false);
}

// ============================================================================
// [11] 布局计算 (950x700 默认, 随窗口缩放重排; 原生控件同步移动)
// ============================================================================
static RECT Mgr_FieldRect(const RECT& card, int row, int col, int rowGap = 28) {
    int rowTop = card.top + 28 + row * rowGap;   // 行距 28px, 输入框上下略微隔开; 行数少的卡可传更大行距
    int innerW = (card.right - card.left) - 28;
    int labelW = 106;
    int fw = (innerW - labelW * 2 - 10 * 2 - 12) / 2;
    RECT r = {};
    int x = card.left + 14 + labelW + 10;
    if (col == 1) x += fw + 12 + labelW + 10;
    r.left = x;
    r.top = rowTop + 1;
    r.right = x + fw;
    r.bottom = rowTop + 26;   // 字段高 25px, 行距 28 -> 行间空隙 2px
    return r;
}

static RECT Mgr_FieldWideRect(const RECT& card, int row) {
    int rowTop = card.top + 28 + row * 28;
    int x = card.left + 14 + 106 + 10;
    RECT r = {};
    r.left = x;
    r.top = rowTop + 1;
    r.right = card.right - 14;
    r.bottom = rowTop + 26;
    return r;
}

// 停止方式行: 下拉(左58%) + 启用键盘记录复选框(右) 共用一整行, 避免两列都放长内容时截断
static RECT Mgr_FieldStopRow(const RECT& card, int row, bool right) {
    int rowTop = card.top + 28 + row * 28;
    int x0 = card.left + 14 + 106 + 10;
    int wideEnd = card.right - 14;
    int total = wideEnd - x0;
    int comboW = total * 58 / 100;
    RECT r = {};
    if (right) {
        r.left = x0 + comboW + 14;
        r.top = rowTop + 1;
        r.right = wideEnd;
    } else {
        r.left = x0;
        r.top = rowTop + 1;
        r.right = x0 + comboW;
    }
    r.bottom = rowTop + 26;
    return r;
}

// 复选框整行: 两个复选框各占半行, 窄窗口下文字也不截断
static RECT Mgr_FieldChkRow(const RECT& card, int row, bool right) {
    int rowTop = card.top + 28 + row * 28;
    int x0 = card.left + 14 + 106 + 10;
    int wideEnd = card.right - 14;
    int total = (wideEnd - x0 - 14) / 2;
    RECT r = {};
    if (right) {
        r.left = x0 + total + 14;
        r.right = wideEnd;
    } else {
        r.left = x0;
        r.right = x0 + total;
    }
    r.top = rowTop + 1;
    r.bottom = rowTop + 26;
    return r;
}

// 滚动重排: 冻结整窗后再批量移动原生控件, 解锁后一次性双缓冲重绘, 避免子控件
// 逐个擦除/位移造成的上下滚动闪烁。LockWindowUpdate 失败(最小化/跨会话)不阻断流程。
static void Mgr_RelayoutLocked(HWND hWnd) {
    LockWindowUpdate(hWnd);
    Mgr_CalcLayout(g_cxClient, g_cyClient);
    LockWindowUpdate(NULL);
    // 仅刷新配置视口区, 不整窗擦除重绘顶部条/GIF/底部条, 减少滚动连带闪白
    RECT rcView = { 0, 240, g_cxClient, g_footerRect.top };
    InvalidateRect(hWnd, &rcView, FALSE);
}

// 按给定像素偏移滚动配置区; 越界自动钳制, 变动后重排控件并整窗重绘
static void Mgr_ScrollBy(HWND hWnd, int delta) {
    int old = g_scrollY;
    g_scrollY += delta;
    if (g_scrollY < 0) g_scrollY = 0;
    if (g_scrollY > g_maxScroll) g_scrollY = g_maxScroll;
    if (g_scrollY != old) {
        Mgr_RelayoutLocked(hWnd);   // 重算卡片偏移并同步原生控件位置, 加锁消闪
    }
}

// 按当前滚动偏移计算自绘滑块轨道与 thumb 几何(客户区坐标)
static void Mgr_LayoutScrollBar() {
    const int barW = 14;
    const int trackRightMargin = 10;
    int top = 240;
    int bottom = g_footerRect.top - 16;
    if (bottom <= top) bottom = top + g_viewH;
    SetRect(&g_scrollTrack, g_cxClient - trackRightMargin - barW, top, g_cxClient - trackRightMargin, bottom);
    int thumbH = g_viewH;
    if (g_contentH > 0) {
        thumbH = (int)((long long)g_viewH * g_viewH / g_contentH);
        if (thumbH < 28) thumbH = 28;
        if (thumbH > g_viewH) thumbH = g_viewH;
    }
    int thumbY = top;
    if (g_maxScroll > 0 && g_viewH > thumbH) {
        int travel = g_viewH - thumbH;
        thumbY = top + (int)((long long)g_scrollY * travel / g_maxScroll);
    }
    SetRect(&g_thumbRect, g_scrollTrack.left, thumbY, g_scrollTrack.right, thumbY + thumbH);
}

// thumb 被拖到目标 y 时, 反算滚动偏移并钳制, 重排控件并重绘
static void Mgr_SetThumbFromY(HWND hWnd, int thumbTargetY) {
    int top = g_scrollTrack.top;
    int thumbH = g_thumbRect.bottom - g_thumbRect.top;
    int travel = g_viewH - thumbH;
    if (travel <= 0) {
        g_scrollY = 0;
    } else {
        int rel = thumbTargetY - top;
        if (rel < 0) rel = 0;
        if (rel > travel) rel = travel;
        g_scrollY = (int)((long long)rel * g_maxScroll / travel);
    }
    Mgr_RelayoutLocked(hWnd);
}

static void Mgr_PositionControl(int id, const RECT& rc) {
    HWND hCtrl = GetDlgItem(g_hWnd, id);
    if (!hCtrl) return;
    // 控件整体落在配置视口 [240, 底部条顶] 内才显示; 露头/越界到底部条的控件隐藏,
    // 避免初始帧或滚动时半截叠在保存按钮/底部条上。
    bool inside = (rc.top >= 240) && (rc.bottom <= g_footerRect.top);
    bool outside = !inside;
    bool wantShow = !outside;
    // 用控件自身 WS_VISIBLE 位判断当前可见态: 不能用 IsWindowVisible, 它会随父窗
    // 可见性变化, 初始布局(父窗尚未 ShowWindow)时恒为 false, 会导致露头控件被漏隐藏。
    bool curShow = (GetWindowLongPtrW(hCtrl, GWL_STYLE) & WS_VISIBLE) != 0;
    if (curShow != wantShow) {
        ShowWindow(hCtrl, wantShow ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    const UINT moveFlags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS;
    // CBS_DROPDOWNLIST: 保持创建时的列表区高度, 只调整位置与宽度
    wchar_t cls[16] = { 0 };
    GetClassNameW(hCtrl, cls, 16);
    if (wcscmp(cls, L"ComboBox") == 0) {
        SetWindowPos(hCtrl, NULL, rc.left, rc.top, w, 200, moveFlags);
        return;
    }
    SetWindowPos(hCtrl, NULL, rc.left, rc.top, w, h, moveFlags);
}

static void Mgr_PositionFields() {
    // 服务器 Server
    Mgr_PositionControl(IDC_EDIT_IP, Mgr_FieldRect(g_cardServer, 0, 0));
    Mgr_PositionControl(IDC_EDIT_PORT, Mgr_FieldRect(g_cardServer, 0, 1));
    Mgr_PositionControl(IDC_EDIT_SITENAME, Mgr_FieldWideRect(g_cardServer, 1));
    Mgr_PositionControl(IDC_EDIT_UPLOADLIMIT, Mgr_FieldRect(g_cardServer, 2, 0));
    Mgr_PositionControl(IDC_EDIT_FILESHAREPORT, Mgr_FieldRect(g_cardServer, 2, 1));
    Mgr_PositionControl(IDC_COMBO_STOPMODE, Mgr_FieldStopRow(g_cardServer, 3, false));
    Mgr_PositionControl(IDC_CHK_KEYLOG, Mgr_FieldStopRow(g_cardServer, 3, true));

    // 屏幕 Screen
    Mgr_PositionControl(IDC_EDIT_JPEGQUALITY, Mgr_FieldRect(g_cardScreen, 0, 0));
    Mgr_PositionControl(IDC_EDIT_FRAMEINTERVAL, Mgr_FieldRect(g_cardScreen, 0, 1));
    Mgr_PositionControl(IDC_EDIT_COLORINTERVAL, Mgr_FieldRect(g_cardScreen, 1, 0));
    // 右半行: 色块(26px) + 十六进制输入框, 与"颜色间隔ms"同一行
    {
        RECT slot = Mgr_FieldRect(g_cardScreen, 1, 1);
        RECT sw = { slot.left, slot.top, slot.left + 26, slot.bottom };
        RECT ed = { sw.right + 4, slot.top, slot.right, slot.bottom };
        Mgr_PositionControl(IDC_BTN_BGCOLOR, sw);
        Mgr_PositionControl(IDC_EDIT_BGCOLOR, ed);
    }

    // 输入 Input
    Mgr_PositionControl(IDC_EDIT_ARROWSTEP, Mgr_FieldRect(g_cardInput, 0, 0));
    Mgr_PositionControl(IDC_EDIT_SCROLLSTEP, Mgr_FieldRect(g_cardInput, 0, 1));
    Mgr_PositionControl(IDC_EDIT_DOTSIZE, Mgr_FieldRect(g_cardInput, 1, 0));

    // 运行 RunExe
    Mgr_PositionControl(IDC_CHK_RUNEXEWHITELIST, Mgr_FieldChkRow(g_cardRun, 0, false));
    Mgr_PositionControl(IDC_CHK_RUNEXESKIPHIDDEN, Mgr_FieldChkRow(g_cardRun, 0, true));
    Mgr_PositionControl(IDC_CHK_RUNEXEFUZZYMATCH, Mgr_FieldRect(g_cardRun, 1, 0));
    Mgr_PositionControl(IDC_EDIT_RUNEXESCANTIMEOUT, Mgr_FieldRect(g_cardRun, 1, 1));
    // 卡片空白区 (原第 2/3 行空置): 全屏客户端退出快捷键, 各占整行容纳 "Ctrl+Alt+Shift+F12"
    Mgr_PositionControl(IDC_EDIT_EXITHOTKEY, Mgr_FieldWideRect(g_cardRun, 2));
    Mgr_PositionControl(IDC_EDIT_EXITHOTKEY2, Mgr_FieldWideRect(g_cardRun, 3));

    // 上传与搜索
    Mgr_PositionControl(IDC_EDIT_CHUNKSIZE, Mgr_FieldRect(g_cardUpSearch, 0, 0, 42));
    Mgr_PositionControl(IDC_EDIT_MAXFILES, Mgr_FieldRect(g_cardUpSearch, 0, 1, 42));
    Mgr_PositionControl(IDC_EDIT_SEARCHDEPTH, Mgr_FieldRect(g_cardUpSearch, 1, 0, 42));
    Mgr_PositionControl(IDC_EDIT_SEARCHMAX, Mgr_FieldRect(g_cardUpSearch, 1, 1, 42));
    Mgr_PositionControl(IDC_EDIT_CRYPTCONC, Mgr_FieldRect(g_cardUpSearch, 2, 0, 42));
    Mgr_PositionControl(IDC_COMBO_CRYPPOLICY, Mgr_FieldRect(g_cardUpSearch, 2, 1, 42));

    // 网站与主控 (3 行: 文件排序/控制台端口 + 监听地址/主服务程序各占整行)
    Mgr_PositionControl(IDC_COMBO_FILESORT, Mgr_FieldRect(g_cardWebCtrl, 0, 0));
    Mgr_PositionControl(IDC_EDIT_CTRLPORT, Mgr_FieldRect(g_cardWebCtrl, 0, 1));
    Mgr_PositionControl(IDC_EDIT_CTRLLISTEN, Mgr_FieldWideRect(g_cardWebCtrl, 1));
    Mgr_PositionControl(IDC_EDIT_CTRLEXE, Mgr_FieldWideRect(g_cardWebCtrl, 2));

    // 挂起保护名单 / 结束保护名单 (可编辑; EDIT 内缩 1px 露出主窗口虚线圆角框)
    RECT susp = { g_cardSuspend.left + 11, g_cardSuspend.top + 33,
                  g_cardSuspend.right - 11, g_cardSuspend.bottom - 9 };
    RECT kill = { g_cardKill.left + 11, g_cardKill.top + 33,
                  g_cardKill.right - 11, g_cardKill.bottom - 9 };
    Mgr_PositionControl(IDC_EDIT_SUSPENDLIST, susp);
    Mgr_PositionControl(IDC_EDIT_KILLLIST, kill);

    // 视频/镜像 Video 卡片
    Mgr_PositionControl(IDC_EDIT_PMPORT, Mgr_FieldRect(g_cardVideo, 0, 0));
    Mgr_PositionControl(IDC_COMBO_VIDEOMODE, Mgr_FieldRect(g_cardVideo, 0, 1));
    Mgr_PositionControl(IDC_EDIT_VIDEOFPS, Mgr_FieldRect(g_cardVideo, 1, 0));
    Mgr_PositionControl(IDC_EDIT_VIDEOBITRATE, Mgr_FieldRect(g_cardVideo, 1, 1));
    Mgr_PositionControl(IDC_EDIT_VIDEOMINFPS, Mgr_FieldRect(g_cardVideo, 2, 0));
    Mgr_PositionControl(IDC_EDIT_VIDEOMAXFPS, Mgr_FieldRect(g_cardVideo, 2, 1));
    Mgr_PositionControl(IDC_EDIT_KEYFRAME, Mgr_FieldRect(g_cardVideo, 3, 0));
    Mgr_PositionControl(IDC_EDIT_VIDEOSCALE, Mgr_FieldRect(g_cardVideo, 3, 1));
    Mgr_PositionControl(IDC_CHK_MIRRORSELF, Mgr_FieldChkRow(g_cardVideo, 4, false));
    {
        // 遮罩颜色: 色块(26px) + 十六进制输入框, 与"全屏背景色"同一行布局
        RECT slot = Mgr_FieldRect(g_cardVideo, 4, 1);
        RECT sw = { slot.left, slot.top, slot.left + 26, slot.bottom };
        RECT ed = { sw.right + 4, slot.top, slot.right, slot.bottom };
        Mgr_PositionControl(IDC_BTN_MASKCOLOR, sw);
        Mgr_PositionControl(IDC_EDIT_MASKCOLOR, ed);
    }

    // 全屏客户端 Baiqin03 卡片
    Mgr_PositionControl(IDC_COMBO_COVERMON, Mgr_FieldRect(g_cardBq03, 0, 0));
    Mgr_PositionControl(IDC_EDIT_REASSERTMS, Mgr_FieldRect(g_cardBq03, 0, 1));
    Mgr_PositionControl(IDC_EDIT_WATCHDOG, Mgr_FieldRect(g_cardBq03, 1, 0));
    Mgr_PositionControl(IDC_CHK_HIDECURSOR, Mgr_FieldChkRow(g_cardBq03, 1, true));
    Mgr_PositionControl(IDC_CHK_STRICTMODE, Mgr_FieldChkRow(g_cardBq03, 2, false));
    Mgr_PositionControl(IDC_CHK_REMOTESTOP, Mgr_FieldChkRow(g_cardBq03, 2, true));
}

static void Mgr_CalcLayout(int cx, int cy) {
    g_cxClient = cx;
    g_cyClient = cy;

    // 标题栏 + 标题栏按钮
    SetRect(&g_titleBarRect, 0, 0, cx, 44);
    SetRect(&g_capClose.rect, cx - 42, 0, cx, 44);
    SetRect(&g_capMin.rect, cx - 84, 0, cx - 42, 44);
    SetRect(&g_capMax.rect, 0, 0, 0, 0);   // 最大化按钮已移除, 矩形归零不参与任何命中/绘制
    g_capMin.enabled = g_capClose.enabled = true;
    g_capMax.enabled = false;

    // 顶部条 (状态 + 启停按钮 + GIF 插画)
    SetRect(&g_topBarRect, 0, 44, cx, 44 + 180);

    // 启动/停止按钮 (启动/停止按钮右侧 ▼ 各为启动来源/停止方式选择, 顶部条垂直居中)
    // 按运行截图左移: 状态胶囊已下移至按钮行下方, 按钮不再为胶囊预留 166px, 左对齐 x=18
    int btnTop = 44 + (180 - 40) / 2;
    SetRect(&g_btnStart.rect, 18, btnTop, 18 + 170, btnTop + 40);
    SetRect(&g_btnStartArrow.rect, g_btnStart.rect.right - 42, g_btnStart.rect.top,
            g_btnStart.rect.right, g_btnStart.rect.bottom);
    SetRect(&g_btnStop.rect, g_btnStart.rect.right + 12, btnTop,
            g_btnStart.rect.right + 12 + 170, btnTop + 40);
    SetRect(&g_btnStopArrow.rect, g_btnStop.rect.right - 42, g_btnStop.rect.top,
            g_btnStop.rect.right, g_btnStop.rect.bottom);
    g_btnStart.enabled = g_btnStartArrow.enabled = true;
    g_btnStop.enabled = g_btnStopArrow.enabled = true;

    // k02.gif 插画区 (右上角, 随窗口宽度等比缩放)
    double k = (double)cx / 950.0;
    int gifSz = (int)(180 * k);
    if (gifSz < 100) gifSz = 100;
    if (gifSz > 210) gifSz = 210;
    int gifTop = 44 + (180 - gifSz) / 2;
    SetRect(&g_gifRect, cx - 16 - gifSz, gifTop, cx - 16, gifTop + gifSz);

    // 状态胶囊: 按运行截图调整到启停按钮行下方 (原与按钮同行), 底部留 16px 间距
    // 边框按 .h 配置加长 (BAIQIN_MASTER_STATUS_PILL_WIDTH), 以容纳运行中的连接提示文案;
    // 右缘不超过 k02.gif 插画区 (留 12px 间距)
    int pillTop = 44 + 180 - 34 - 16;
    int pillRight = 18 + BAIQIN_MASTER_STATUS_PILL_WIDTH;
    if (pillRight > g_gifRect.left - 12) pillRight = g_gifRect.left - 12;
    SetRect(&g_statusPillRect, 18, pillTop, pillRight, pillTop + 34);

    // 底部条
    SetRect(&g_footerRect, 0, cy - 58, cx, cy);
    SetRect(&g_btnSave.rect, cx - 18 - 160, cy - 58 + 8, cx - 18, cy - 58 + 8 + 44);
    g_btnSave.enabled = true;
    // 圆形防火墙规则移除按钮: "保存并停止"左侧 12px, 同高 44px 圆形
    SetRect(&g_btnFwClean.rect, g_btnSave.rect.left - 12 - 44, g_btnSave.rect.top,
            g_btnSave.rect.left - 12, g_btnSave.rect.bottom);
    g_btnFwClean.enabled = true;
    // 圆形"关于"按钮: 防火墙按钮再左侧 12px, 同高 44px 圆形
    SetRect(&g_btnAbout.rect, g_btnFwClean.rect.left - 12 - 44, g_btnFwClean.rect.top,
            g_btnFwClean.rect.left - 12, g_btnFwClean.rect.bottom);
    g_btnAbout.enabled = true;

    // 配置区 2 列分组卡片: 卡片按固定最小行高纵向堆叠, 内容总高超出视口时可上下滚动
    const int barW = 14;   // 自绘滑块宽度, 卡片右缘为其让位
    const int trackRightMargin = 10;   // 滑块轨道右缘距窗口右边距 (避免贴边)
    const int trackGap = 8;            // 卡片右缘与滑块轨道之间的间隙
    const int bx = 18;
    const int cardRightMargin = trackRightMargin + barW + trackGap;
    const int bw = (cx - bx - cardRightMargin - 20) / 2;
    const int gridTop = 44 + 180 + 16;
    const int gap = 10;
    int footerTop = cy - 58;
    // 固定行高(最小需求): 142 Server 4行 / 88 Screen 2行 / 154 上传与搜索3行 / 113 保护名单 / 178 视频镜像 5行
    const int r1 = 142, r2 = 88, r3 = 154, r4 = 113, r5 = 178;
    int y1 = gridTop;
    int y2 = y1 + r1 + gap;
    int y3 = y2 + r2 + gap;
    int y4 = y3 + r3 + gap;
    int y5 = y4 + r4 + gap;
    g_contentH  = (y5 + r5) - gridTop;              // 内容总高(固定堆叠)
    g_viewH     = footerTop - gridTop - 16;        // 可视高度(顶部条底 ~ 底部条顶)
    g_maxScroll = (g_contentH > g_viewH) ? (g_contentH - g_viewH) : 0;
    if (g_scrollY < 0) g_scrollY = 0;
    if (g_scrollY > g_maxScroll) g_scrollY = g_maxScroll;
    // 屏幕坐标 = 内容坐标 - 当前滚动偏移
    int o = g_scrollY;
    SetRect(&g_cardServer, bx, y1 - o, bx + bw, y1 + r1 - o);
    SetRect(&g_cardRun, bx + bw + 20, y1 - o, bx + bw + 20 + bw, y1 + r1 - o);
    SetRect(&g_cardScreen, bx, y2 - o, bx + bw, y2 + r2 - o);
    SetRect(&g_cardInput, bx + bw + 20, y2 - o, bx + bw + 20 + bw, y2 + r2 - o);
    SetRect(&g_cardUpSearch, bx, y3 - o, bx + bw, y3 + r3 - o);
    SetRect(&g_cardWebCtrl, bx + bw + 20, y3 - o, bx + bw + 20 + bw, y3 + r3 - o);
    SetRect(&g_cardSuspend, bx, y4 - o, bx + bw, y4 + r4 - o);
    SetRect(&g_cardKill, bx + bw + 20, y4 - o, bx + bw + 20 + bw, y4 + r4 - o);
    SetRect(&g_cardVideo, bx, y5 - o, bx + bw, y5 + r5 - o);
    SetRect(&g_cardBq03, bx + bw + 20, y5 - o, bx + bw + 20 + bw, y5 + r5 - o);

    Mgr_LayoutScrollBar();
    Mgr_PositionFields();
}

// ============================================================================
// [11b] 自绘控件: 复选框 / 下拉框 / 保护名单列表 (美化, 业务逻辑不动)
// 复选框与下拉框走 BS_OWNERDRAW / CBS_OWNERDRAWFIXED, 交互与取值
// (BN_CLICKED / IsDlgButtonChecked / CB_GETCURSEL) 完全由系统维持;
// 保护名单只读 EDIT 隐藏, 改由主窗口 WM_PAINT 自绘虚线圆角列表。
// ============================================================================
static void DrawCheckItem(HDC hdc, const DRAWITEMSTRUCT* dis) {
    RECT rc = dis->rcItem;
    // owner-draw 契约: WM_DRAWITEM 必须绘制整个控件矩形, 否则未绘制区域是
    // 未初始化窗口表面(显示为黑色)。先用卡片白底填满, 顺带覆盖系统默认
    // COLOR_BTNFACE 灰色擦除底, 去掉灰底长方形的同时杜绝黑块
    {
        HBRUSH hBg = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(hdc, &rc, hBg);
        DeleteObject(hBg);
    }
    int box = 16;
    int boxX = rc.left;
    int boxY = rc.top + (rc.bottom - rc.top - box) / 2;
    bool checked = (Button_GetCheck(dis->hwndItem) == BST_CHECKED);
    bool hot = (dis->itemState & ODS_SELECTED) != 0;
    RECT boxRc = { boxX, boxY, boxX + box, boxY + box };
    if (checked) {
        DrawRoundSolidRect(hdc, boxRc, 4, COLOR_TITLE_A);
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
        HPEN oldPen = (HPEN)SelectObject(hdc, pen);
        MoveToEx(hdc, boxX + 4, boxY + 8, NULL);
        LineTo(hdc, boxX + 7, boxY + 11);
        LineTo(hdc, boxX + 12, boxY + 4);
        SelectObject(hdc, oldPen);
        DeleteObject(pen);
    } else {
        DrawRoundSolidRect(hdc, boxRc, 4, RGB(255, 255, 255));
        DrawRoundRectBorder(hdc, boxRc, 4, hot ? COLOR_TITLE_A : COLOR_INPUT_BORDER, 1);
    }
    RECT trc = { boxX + box + 6, rc.top, rc.right, rc.bottom };
    wchar_t txt[256] = { 0 };
    GetWindowTextW(dis->hwndItem, txt, 256);
    SetTextColor(hdc, COLOR_TEXT_MAIN);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, txt, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

// 色块按钮 (BS_OWNERDRAW): 内嵌当前颜色 + 圆角边框, 点击弹出系统取色对话框
static void DrawColorSwatch(HDC hdc, const DRAWITEMSTRUCT* dis, COLORREF fill) {
    RECT rc = dis->rcItem;
    HBRUSH hBg = CreateSolidBrush(RGB(255, 255, 255));
    FillRect(hdc, &rc, hBg);
    DeleteObject(hBg);
    RECT inner = { rc.left + 3, rc.top + 3, rc.right - 3, rc.bottom - 3 };
    HBRUSH hFill = CreateSolidBrush(fill);
    FillRect(hdc, &inner, hFill);
    DeleteObject(hFill);
    RECT brc = { rc.left, rc.top, rc.right - 1, rc.bottom - 1 };
    DrawRoundRectBorder(hdc, brc, 4,
                        (dis->itemState & ODS_SELECTED) ? COLOR_TITLE_A : COLOR_INPUT_BORDER, 1);
}

// 通用取色: 读入框当前 hex -> 系统取色框 -> 回写输入框与预览色块
static void Mgr_PickColorInto(int editId, int swatchId, COLORREF& preview) {
    COLORREF cur = preview;
    wchar_t buf[32] = { 0 };
    GetDlgItemTextW(g_hWnd, editId, buf, 32);
    COLORREF parsed = cur;
    if (Mgr_TryParseHex6(std::wstring(buf), &parsed)) cur = parsed;

    CHOOSECOLORW cc = {};
    COLORREF custom[16] = { 0 };
    cc.lStructSize = sizeof(cc);
    cc.hwndOwner = g_hWnd;
    cc.lpCustColors = custom;
    cc.rgbResult = cur;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (!ChooseColorW(&cc)) return;   // 用户取消: 保持原值

    preview = cc.rgbResult;
    SetDlgItemTextW(g_hWnd, editId, Mgr_HexFromColor(cc.rgbResult).c_str());
    HWND hSw = GetDlgItem(g_hWnd, swatchId);
    if (hSw) InvalidateRect(hSw, NULL, FALSE);
}

static void Mgr_PickBgColor(void) {
    Mgr_PickColorInto(IDC_EDIT_BGCOLOR, IDC_BTN_BGCOLOR, g_bgColorPreview);
}

static void Mgr_PickMaskColor(void) {
    Mgr_PickColorInto(IDC_EDIT_MASKCOLOR, IDC_BTN_MASKCOLOR, g_maskColorPreview);
}

// 自绘下拉框本体 (圆角浅底 + 当前项文本 + 灰色下箭头)
// combo 控件本体隐藏, 由主窗口 WM_PAINT 直接呈现
static void DrawComboFace(HDC hdc, const RECT& rc, int comboId) {
    DrawRoundSolidRect(hdc, rc, 6, COLOR_INPUT_BG);
    DrawRoundRectBorder(hdc, rc, 6, COLOR_INPUT_BORDER, 1);
    int cur = (int)SendDlgItemMessageW(g_hWnd, comboId, CB_GETCURSEL, 0, 0);
    wchar_t txt[256] = { 0 };
    if (cur >= 0) SendDlgItemMessageW(g_hWnd, comboId, CB_GETLBTEXT, (WPARAM)cur, (LPARAM)txt);
    RECT trc = { rc.left + 9, rc.top, rc.right - 22, rc.bottom };
    SetTextColor(hdc, COLOR_TEXT_MAIN);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, txt, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    // 下拉箭头
    int ax = rc.right - 13;
    int ay = rc.top + (rc.bottom - rc.top) / 2;
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(150, 158, 172));
    HBRUSH br = CreateSolidBrush(RGB(150, 158, 172));
    HPEN oldPen = (HPEN)SelectObject(hdc, pen);
    HBRUSH oldBr = (HBRUSH)SelectObject(hdc, br);
    POINT tri[3] = { { ax - 4, ay - 2 }, { ax + 4, ay - 2 }, { ax, ay + 3 } };
    Polygon(hdc, tri, 3);
    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(br);
    DeleteObject(pen);
}

// 下拉菜单项 (选中蓝底白字 / 未选中浅底)
static void DrawMenuComboItem(HDC hdc, const RECT& rc, const wchar_t* txt, bool sel) {
    if (sel) {
        HBRUSH hTitle = CreateSolidBrush(COLOR_TITLE_A);
        FillRect(hdc, &rc, hTitle);
        DeleteObject(hTitle);
        SetTextColor(hdc, RGB(255, 255, 255));
    } else {
        FillRect(hdc, &rc, g_hBrushInput);
        SetTextColor(hdc, COLOR_TEXT_MAIN);
    }
    RECT trc = { rc.left + 9, rc.top, rc.right - 4, rc.bottom };
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, txt, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

// 弹出自绘下拉菜单, 选中后 CB_SETCURSEL 写回 combo (业务取值路径不变)
static int g_menuComboId = 0;
static void Mgr_ShowComboMenu(int comboId) {
    int count = (int)SendDlgItemMessageW(g_hWnd, comboId, CB_GETCOUNT, 0, 0);
    if (count <= 0) return;
    g_menuComboId = comboId;
    HMENU menu = CreatePopupMenu();
    for (int i = 0; i < count; i++) {
        // 先按 8 字节宽类型运算再传参, 避免子表达式溢出的 Int-to-bool 提示
        AppendMenuW(menu, MF_OWNERDRAW, (UINT_PTR)1000 + (UINT_PTR)i, (LPCWSTR)(INT_PTR)i);
    }
    POINT pt;
    GetCursorPos(&pt);
    int ret = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                  pt.x, pt.y, 0, g_hWnd, NULL);
    DestroyMenu(menu);
    g_menuComboId = 0;
    if (ret >= 1000) {
        int idx = ret - 1000;
        SendDlgItemMessageW(g_hWnd, comboId, CB_SETCURSEL, (WPARAM)idx, 0);
        InvalidateRect(g_hWnd, NULL, FALSE);
    }
}

// 保护名单: 虚线圆角列表框 (设计图 .protect-list)
static void DrawProtectListBox(HDC hdc, const RECT& cardRc) {
    RECT rc = { cardRc.left + 10, cardRc.top + 32, cardRc.right - 10, cardRc.bottom - 8 };
    DrawRoundSolidRect(hdc, rc, 6, RGB(250, 251, 253));
    HPEN hPen = CreatePen(PS_DASH, 1, RGB(223, 228, 238));
    HBRUSH oldBr = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    HPEN oldPen = (HPEN)SelectObject(hdc, hPen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 6, 6);
    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(hPen);
}

// ============================================================================
// [12] 输入框子类化: 常规浅灰边框 / 聚焦蓝色边框
// ============================================================================
static const wchar_t* EDIT_PROP_OLDWNDPROC = L"BQEditOldWndProc";

static LRESULT CALLBACK Mgr_EditSubclassProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WNDPROC oldProc = (WNDPROC)GetPropW(hWnd, EDIT_PROP_OLDWNDPROC);
    switch (msg) {
    case WM_NCDESTROY:
        RemovePropW(hWnd, EDIT_PROP_OLDWNDPROC);
        break;
    case WM_KEYDOWN:
        // 输入框聚焦时把 ↑/↓ 转发父窗口滚动配置区, 避免方向键被编辑框截获
        if (wParam == VK_UP || wParam == VK_DOWN) {
            HWND hParent = GetParent(hWnd);
            if (hParent) SendMessageW(hParent, WM_KEYDOWN, wParam, lParam);
            return 0;
        }
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hWnd, NULL, FALSE);
        break;
    case WM_PAINT: {
        LRESULT ret = CallWindowProcW(oldProc, hWnd, msg, wParam, lParam);
        HDC hdc = GetDC(hWnd);
        RECT rc;
        GetClientRect(hWnd, &rc);
        bool focused = (GetFocus() == hWnd);
        HPEN hPen = CreatePen(PS_SOLID, focused ? 2 : 1,
                              focused ? COLOR_TITLE_A : COLOR_INPUT_BORDER);
        HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
        HPEN oldPen = (HPEN)SelectObject(hdc, hPen);
        if (focused) {
            Rectangle(hdc, 1, 1, rc.right - 1, rc.bottom - 1);
        } else {
            Rectangle(hdc, 0, 0, rc.right, rc.bottom);
        }
        SelectObject(hdc, oldBrush);
        SelectObject(hdc, oldPen);
        DeleteObject(hPen);
        ReleaseDC(hWnd, hdc);
        return ret;
    }
    default:
        break;
    }
    return CallWindowProcW(oldProc, hWnd, msg, wParam, lParam);
}

static void Mgr_SubclassEdit(HWND hEdit) {
    if (!hEdit) return;
    LONG_PTR oldProc = GetWindowLongPtrW(hEdit, GWLP_WNDPROC);
    SetPropW(hEdit, EDIT_PROP_OLDWNDPROC, (HANDLE)oldProc);
    SetWindowLongPtrW(hEdit, GWLP_WNDPROC, (LONG_PTR)Mgr_EditSubclassProc);
    // 设置文本边距, 避免自绘边框与文字重叠
    SendMessageW(hEdit, EM_SETMARGINS, (WPARAM)(EC_LEFTMARGIN | EC_RIGHTMARGIN), MAKELPARAM(3, 3));
}

// ============================================================================
// [13] 控件创建
// ============================================================================
static HWND Mgr_CreateEdit(HWND hParent, int id, bool multilineReadonly) {
    DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL;
    if (multilineReadonly) {
        // 多行编辑框: 可编辑、无系统边框 (边框由主窗口自绘虚线圆角框呈现)
        style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL |
                WS_VSCROLL | ES_LEFT;
    }
    HWND hEdit = CreateWindowExW(0, L"EDIT", L"", style, 0, 0, 10, 10, hParent,
                                 (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (hEdit) {
        SendMessageW(hEdit, WM_SETFONT, (WPARAM)g_hFontCtl, TRUE);
        if (!multilineReadonly) Mgr_SubclassEdit(hEdit);
    }
    return hEdit;
}

static HWND Mgr_CreateCombo(HWND hParent, int id) {
    HWND hCombo = CreateWindowExW(0, L"COMBOBOX", L"",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                  CBS_DROPDOWNLIST | WS_VSCROLL | CBS_HASSTRINGS,
                                  0, 0, 10, 200, hParent, (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (hCombo) SendMessageW(hCombo, WM_SETFONT, (WPARAM)g_hFontCtl, TRUE);
    return hCombo;
}

// owner-draw 复选框: BS_AUTOCHECKBOX|BS_OWNERDRAW 组合后类型位被 BS_OWNERDRAW(0x0B)
// 覆盖, BUTTON 类不再维护勾选状态, BM_GETCHECK/BM_SETCHECK 全部失效。
// 改为子类自维护状态表, 拦截 BM_GETCHECK/BM_SETCHECK/点击/空格并模拟 BN_CLICKED,
// 业务读取(IsDlgButtonChecked)与自绘(Button_GetCheck)均走 BM_GETCHECK 自动命中子类。
static WNDPROC g_oldCheckProc = NULL;
static std::map<HWND, bool> g_checkState;
static bool Mgr_CheckGet(HWND h) {
    std::map<HWND, bool>::iterator it = g_checkState.find(h);
    return it != g_checkState.end() && it->second;
}
static void Mgr_CheckSet(HWND h, bool v) {
    g_checkState[h] = v;
    InvalidateRect(h, NULL, FALSE);
}
static LRESULT CALLBACK Mgr_CheckSubclass(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // 注: 不拦截 WM_ERASEBKGND —— 上一版吞掉擦除后控件矩形内未被 WM_DRAWITEM
    // 覆盖的区域成为未初始化表面, 运行时显示为黑色; 现改由 DrawCheckItem
    // 完整重绘整个控件矩形 + 父窗口 WM_CTLCOLORBTN 白底擦除双保险
    if (msg == WM_SETCURSOR) {
        if (g_hCursorHand) SetCursor(g_hCursorHand);
        return TRUE;
    }
    if (msg == BM_GETCHECK) return Mgr_CheckGet(hWnd) ? BST_CHECKED : BST_UNCHECKED;
    if (msg == BM_SETCHECK) { Mgr_CheckSet(hWnd, wParam == BST_CHECKED); return 0; }
    if (msg == WM_LBUTTONUP) {
        // 必须先释放 BUTTON 在 WM_LBUTTONDOWN 时设置的鼠标捕获:
        // 否则释放逻辑被本子类拦截吞掉, 之后所有鼠标点击(光标任意位置)
        // 都会路由到本复选框, 导致勾选反复翻转。
        ReleaseCapture();
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        RECT rc;
        GetClientRect(hWnd, &rc);
        if (PtInRect(&rc, pt)) {   // 仅点击位置在本控件内才翻转
            Mgr_CheckSet(hWnd, !Mgr_CheckGet(hWnd));
            HWND hParent = GetParent(hWnd);
            if (hParent) SendMessageW(hParent, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(hWnd), BN_CLICKED), (LPARAM)hWnd);
        }
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == VK_SPACE) {
        Mgr_CheckSet(hWnd, !Mgr_CheckGet(hWnd));
        HWND hParent = GetParent(hWnd);
        if (hParent) SendMessageW(hParent, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(hWnd), BN_CLICKED), (LPARAM)hWnd);
        return 0;
    }
    return CallWindowProcW(g_oldCheckProc, hWnd, msg, wParam, lParam);
}

static HWND Mgr_CreateCheck(HWND hParent, int id, const wchar_t* text) {
    HWND hChk = CreateWindowExW(0, L"BUTTON", text,
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                BS_AUTOCHECKBOX | BS_OWNERDRAW,
                                0, 0, 10, 10, hParent, (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (hChk) {
        SendMessageW(hChk, WM_SETFONT, (WPARAM)g_hFontCtl, TRUE);
        WNDPROC oldProc = (WNDPROC)SetWindowLongPtrW(hChk, GWLP_WNDPROC, (LONG_PTR)Mgr_CheckSubclass);
        if (!g_oldCheckProc) g_oldCheckProc = oldProc;
    }
    return hChk;
}

// 取色块按钮 (背景色/遮罩色): 仅补手型光标, 其余行为沿用系统 BUTTON
static WNDPROC g_oldColorBtnProc = NULL;
static LRESULT CALLBACK Mgr_ColorBtnSubclass(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_SETCURSOR) {
        if (g_hCursorHand) SetCursor(g_hCursorHand);
        return TRUE;
    }
    return CallWindowProcW(g_oldColorBtnProc, hWnd, msg, wParam, lParam);
}
static HWND Mgr_CreateColorBtn(HWND hParent, int id) {
    HWND hBtn = CreateWindowExW(0, L"BUTTON", L"",
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                0, 0, 10, 10, hParent, (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (hBtn) {
        WNDPROC oldProc = (WNDPROC)SetWindowLongPtrW(hBtn, GWLP_WNDPROC, (LONG_PTR)Mgr_ColorBtnSubclass);
        if (!g_oldColorBtnProc) g_oldColorBtnProc = oldProc;
    }
    return hBtn;
}

static void Mgr_CreateControls(HWND hParent) {
    // 编辑框
    Mgr_CreateEdit(hParent, IDC_EDIT_IP, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_PORT, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_SITENAME, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_UPLOADLIMIT, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_FILESHAREPORT, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_JPEGQUALITY, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_FRAMEINTERVAL, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_COLORINTERVAL, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_ARROWSTEP, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_SCROLLSTEP, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_DOTSIZE, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_RUNEXESCANTIMEOUT, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_CHUNKSIZE, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_MAXFILES, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_SEARCHDEPTH, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_SEARCHMAX, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_CRYPTCONC, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_CTRLPORT, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_CTRLLISTEN, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_CTRLEXE, false);
    // 运行 RunExe 卡片空白区: 全屏客户端退出快捷键 ([Baiqin03] ExitHotkey / ExitHotkey2)
    // 空值即"无快捷键", 用 cue banner 提示语义, 不额外占标签宽度
    HWND hHk = Mgr_CreateEdit(hParent, IDC_EDIT_EXITHOTKEY, false);
    if (hHk) SendMessageW(hHk, EM_SETCUEBANNER, TRUE, (LPARAM)L"留空=无快捷键");
    HWND hHk2 = Mgr_CreateEdit(hParent, IDC_EDIT_EXITHOTKEY2, false);
    if (hHk2) SendMessageW(hHk2, EM_SETCUEBANNER, TRUE, (LPARAM)L"留空=不启用备用键");
    // 屏幕 Screen 卡片空槽: 全屏背景色 = 色块按钮(点开系统取色) + 十六进制输入框
    HWND hBg = Mgr_CreateEdit(hParent, IDC_EDIT_BGCOLOR, false);
    if (hBg) {
        SendMessageW(hBg, EM_SETLIMITTEXT, 7, 0);                    // "RRGGBB" 或 "#RRGGBB"
        SendMessageW(hBg, EM_SETCUEBANNER, TRUE, (LPARAM)L"RRGGBB");
    }
    Mgr_CreateColorBtn(hParent, IDC_BTN_BGCOLOR);
    // 保护名单 (可编辑多行, 可见; 虚线圆角边框由主窗口自绘)
    Mgr_CreateEdit(hParent, IDC_EDIT_SUSPENDLIST, true);
    Mgr_CreateEdit(hParent, IDC_EDIT_KILLLIST, true);

    // 视频/镜像 Video 卡片
    Mgr_CreateEdit(hParent, IDC_EDIT_PMPORT, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_VIDEOFPS, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_VIDEOBITRATE, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_VIDEOMINFPS, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_VIDEOMAXFPS, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_KEYFRAME, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_VIDEOSCALE, false);
    HWND hMask = Mgr_CreateEdit(hParent, IDC_EDIT_MASKCOLOR, false);
    if (hMask) {
        SendMessageW(hMask, EM_SETLIMITTEXT, 7, 0);
        SendMessageW(hMask, EM_SETCUEBANNER, TRUE, (LPARAM)L"RRGGBB");
    }
    Mgr_CreateColorBtn(hParent, IDC_BTN_MASKCOLOR);
    // 全屏客户端 Baiqin03 卡片
    Mgr_CreateEdit(hParent, IDC_EDIT_REASSERTMS, false);
    Mgr_CreateEdit(hParent, IDC_EDIT_WATCHDOG, false);

    // 下拉框
    HWND hSort = Mgr_CreateCombo(hParent, IDC_COMBO_FILESORT);
    SendMessageW(hSort, CB_ADDSTRING, 0, (LPARAM)L"名称");
    SendMessageW(hSort, CB_ADDSTRING, 0, (LPARAM)L"修改时间");
    SendMessageW(hSort, CB_ADDSTRING, 0, (LPARAM)L"文件大小");

    HWND hCryPolicy = Mgr_CreateCombo(hParent, IDC_COMBO_CRYPPOLICY);
    SendMessageW(hCryPolicy, CB_ADDSTRING, 0, (LPARAM)L"严格");
    SendMessageW(hCryPolicy, CB_ADDSTRING, 0, (LPARAM)L"降级");

    HWND hStopMode = Mgr_CreateCombo(hParent, IDC_COMBO_STOPMODE);
    SendMessageW(hStopMode, CB_ADDSTRING, 0, (LPARAM)L"仅停止WebService");
    SendMessageW(hStopMode, CB_ADDSTRING, 0, (LPARAM)L"连带停止M2");

    // 视频模式: 0=纯JPEG 1=纯H.264 2=混合(默认)
    HWND hVideoMode = Mgr_CreateCombo(hParent, IDC_COMBO_VIDEOMODE);
    SendMessageW(hVideoMode, CB_ADDSTRING, 0, (LPARAM)L"纯JPEG");
    SendMessageW(hVideoMode, CB_ADDSTRING, 0, (LPARAM)L"纯H.264");
    SendMessageW(hVideoMode, CB_ADDSTRING, 0, (LPARAM)L"混合");
    // 覆盖显示器: all=全部 / primary=仅主屏
    HWND hCoverMon = Mgr_CreateCombo(hParent, IDC_COMBO_COVERMON);
    SendMessageW(hCoverMon, CB_ADDSTRING, 0, (LPARAM)L"全部显示器");
    SendMessageW(hCoverMon, CB_ADDSTRING, 0, (LPARAM)L"仅主屏");

    // 启动方式下拉已按需求移除, 启动来源仅通过"启动服务"右侧 ▼ 菜单选择
    // (StartTarget 持久化逻辑不变)

    // 本体隐藏: 下拉框外观与交互全部由主窗口自绘接管
    // (系统 ComboBox 在本机精简环境无法展开列表, 自绘弹层方案替代)
    if (hSort) ShowWindow(hSort, SW_HIDE);
    if (hStopMode) ShowWindow(hStopMode, SW_HIDE);
    if (hVideoMode) ShowWindow(hVideoMode, SW_HIDE);
    if (hCoverMon) ShowWindow(hCoverMon, SW_HIDE);

    // 复选框
    Mgr_CreateCheck(hParent, IDC_CHK_RUNEXEWHITELIST, L"白名单模式");
    Mgr_CreateCheck(hParent, IDC_CHK_RUNEXESKIPHIDDEN, L"跳过隐藏程序");
    Mgr_CreateCheck(hParent, IDC_CHK_RUNEXEFUZZYMATCH, L"模糊匹配");
    Mgr_CreateCheck(hParent, IDC_CHK_KEYLOG, L"启用键盘记录");
    Mgr_CreateCheck(hParent, IDC_CHK_MIRRORSELF, L"遮罩自身窗口");
    Mgr_CreateCheck(hParent, IDC_CHK_HIDECURSOR, L"隐藏光标");
    Mgr_CreateCheck(hParent, IDC_CHK_STRICTMODE, L"严格模式");
    Mgr_CreateCheck(hParent, IDC_CHK_REMOTESTOP, L"允许远程停止");
}

// 配置 -> 控件
static void Mgr_ApplyConfigToControls() {
    SetDlgItemTextW(g_hWnd, IDC_EDIT_IP, g_cfg.ip.c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_PORT, std::to_wstring(g_cfg.port).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_SITENAME, g_cfg.siteName.c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_UPLOADLIMIT, std::to_wstring(g_cfg.uploadLimitKb).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_FILESHAREPORT, std::to_wstring(g_cfg.filesharePort).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_JPEGQUALITY, std::to_wstring(g_cfg.jpegQuality).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_FRAMEINTERVAL, std::to_wstring(g_cfg.frameIntervalMs).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_COLORINTERVAL, std::to_wstring(g_cfg.colorIntervalMs).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_ARROWSTEP, std::to_wstring(g_cfg.arrowStep).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_SCROLLSTEP, std::to_wstring(g_cfg.scrollStep).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_DOTSIZE, std::to_wstring(g_cfg.dotSize).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_RUNEXESCANTIMEOUT, std::to_wstring(g_cfg.runexeScanTimeout).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_CHUNKSIZE, std::to_wstring(g_cfg.chunkSizeMb).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_MAXFILES, std::to_wstring(g_cfg.maxUploadFiles).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_SEARCHDEPTH, std::to_wstring(g_cfg.searchMaxDepth).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_SEARCHMAX, std::to_wstring(g_cfg.searchMaxResults).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_CRYPTCONC, std::to_wstring(g_cfg.cryptMaxConcurrent).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_CTRLPORT, std::to_wstring(g_cfg.controlPort).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_CTRLLISTEN, g_cfg.controlListen.c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_CTRLEXE, g_cfg.controlWebServiceExe.c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_EXITHOTKEY, g_cfg.exitHotkey.c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_EXITHOTKEY2, g_cfg.exitHotkey2.c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_BGCOLOR, g_cfg.bgColor.c_str());
    {
        COLORREF c = RGB(0, 0, 0);
        if (Mgr_TryParseHex6(g_cfg.bgColor, &c)) g_bgColorPreview = c;
        HWND hSw = GetDlgItem(g_hWnd, IDC_BTN_BGCOLOR);
        if (hSw) InvalidateRect(hSw, NULL, FALSE);
    }

    // 视频/镜像 Video 回填
    SetDlgItemTextW(g_hWnd, IDC_EDIT_PMPORT, std::to_wstring(g_cfg.processMgmtPort).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOFPS, std::to_wstring(g_cfg.videoFps).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOBITRATE, std::to_wstring(g_cfg.videoBitrateKbps).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOMINFPS, std::to_wstring(g_cfg.videoMinFps).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOMAXFPS, std::to_wstring(g_cfg.videoMaxFps).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_KEYFRAME, std::to_wstring(g_cfg.keyFrameIntervalSec).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOSCALE, std::to_wstring(g_cfg.videoScale).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_MASKCOLOR, g_cfg.mirrorMaskColor.c_str());
    {
        COLORREF mc = RGB(0, 0, 0);
        if (Mgr_TryParseHex6(g_cfg.mirrorMaskColor, &mc)) g_maskColorPreview = mc;
        HWND hMsw = GetDlgItem(g_hWnd, IDC_BTN_MASKCOLOR);
        if (hMsw) InvalidateRect(hMsw, NULL, FALSE);
    }
    // 全屏客户端 Baiqin03 回填
    SetDlgItemTextW(g_hWnd, IDC_EDIT_REASSERTMS, std::to_wstring(g_cfg.reassertMs).c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_WATCHDOG, std::to_wstring(g_cfg.watchdogMinutes).c_str());

    SendDlgItemMessageW(g_hWnd, IDC_COMBO_FILESORT, CB_SETCURSEL, (WPARAM)g_cfg.fileSort, 0);
    SendDlgItemMessageW(g_hWnd, IDC_COMBO_CRYPPOLICY, CB_SETCURSEL, (WPARAM)g_cfg.cryptPolicy, 0);
    SendDlgItemMessageW(g_hWnd, IDC_COMBO_STOPMODE, CB_SETCURSEL, (WPARAM)g_cfg.stopWithMaster2, 0);
    SendDlgItemMessageW(g_hWnd, IDC_COMBO_VIDEOMODE, CB_SETCURSEL, (WPARAM)g_cfg.videoMode, 0);
    SendDlgItemMessageW(g_hWnd, IDC_COMBO_COVERMON, CB_SETCURSEL,
        (WPARAM)(_wcsicmp(g_cfg.coverMonitors.c_str(), L"primary") == 0 ? 1 : 0), 0);

    CheckDlgButton(g_hWnd, IDC_CHK_RUNEXEWHITELIST, g_cfg.runexeWhitelist ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_hWnd, IDC_CHK_RUNEXESKIPHIDDEN, g_cfg.runexeSkipHidden ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_hWnd, IDC_CHK_RUNEXEFUZZYMATCH, g_cfg.runexeFuzzyMatch ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_hWnd, IDC_CHK_KEYLOG, g_cfg.keyLogEnabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_hWnd, IDC_CHK_MIRRORSELF, g_cfg.mirrorExcludeSelf ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_hWnd, IDC_CHK_HIDECURSOR, g_cfg.hideCursor ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_hWnd, IDC_CHK_STRICTMODE, g_cfg.strictMode ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_hWnd, IDC_CHK_REMOTESTOP, g_cfg.allowRemoteStop ? BST_CHECKED : BST_UNCHECKED);

    SetDlgItemTextW(g_hWnd, IDC_EDIT_SUSPENDLIST, g_cfg.suspendProtect.c_str());
    SetDlgItemTextW(g_hWnd, IDC_EDIT_KILLLIST, g_cfg.killProtect.c_str());
}

// 控件 -> 配置
static void Mgr_ReadControlsToConfig(MgrConfig& tmp) {
    wchar_t buf[512] = { 0 };
    GetDlgItemTextW(g_hWnd, IDC_EDIT_IP, buf, 256); tmp.ip = buf;
    GetDlgItemTextW(g_hWnd, IDC_EDIT_PORT, buf, 64); tmp.port = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_SITENAME, buf, 256); tmp.siteName = buf;
    GetDlgItemTextW(g_hWnd, IDC_EDIT_UPLOADLIMIT, buf, 64); tmp.uploadLimitKb = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_FILESHAREPORT, buf, 64); tmp.filesharePort = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_JPEGQUALITY, buf, 64); tmp.jpegQuality = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_FRAMEINTERVAL, buf, 64); tmp.frameIntervalMs = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_COLORINTERVAL, buf, 64); tmp.colorIntervalMs = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_ARROWSTEP, buf, 64); tmp.arrowStep = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_SCROLLSTEP, buf, 64); tmp.scrollStep = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_DOTSIZE, buf, 64); tmp.dotSize = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_RUNEXESCANTIMEOUT, buf, 64); tmp.runexeScanTimeout = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_CHUNKSIZE, buf, 64); tmp.chunkSizeMb = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_MAXFILES, buf, 64); tmp.maxUploadFiles = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_SEARCHDEPTH, buf, 64); tmp.searchMaxDepth = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_SEARCHMAX, buf, 64); tmp.searchMaxResults = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_CRYPTCONC, buf, 64); tmp.cryptMaxConcurrent = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_CTRLPORT, buf, 64); tmp.controlPort = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_CTRLLISTEN, buf, 256); tmp.controlListen = buf;
    GetDlgItemTextW(g_hWnd, IDC_EDIT_CTRLEXE, buf, 256); tmp.controlWebServiceExe = buf;
    GetDlgItemTextW(g_hWnd, IDC_EDIT_EXITHOTKEY, buf, 64);
    {   // 两端空白裁掉: 只剩空白也按空值处理 (= 无快捷键), 与 Baiqin03 的解析口径一致
        std::wstring hk = buf;
        size_t b = hk.find_first_not_of(L" \t");
        if (b == std::wstring::npos) hk.clear();
        else {
            size_t e = hk.find_last_not_of(L" \t");
            hk = hk.substr(b, e - b + 1);
        }
        tmp.exitHotkey = hk;
    }
    GetDlgItemTextW(g_hWnd, IDC_EDIT_EXITHOTKEY2, buf, 64);
    {
        std::wstring hk = buf;
        size_t b = hk.find_first_not_of(L" \t");
        if (b == std::wstring::npos) hk.clear();
        else {
            size_t e = hk.find_last_not_of(L" \t");
            hk = hk.substr(b, e - b + 1);
        }
        tmp.exitHotkey2 = hk;
    }
    GetDlgItemTextW(g_hWnd, IDC_EDIT_BGCOLOR, buf, 64);
    tmp.bgColor = Mgr_NormalizeHex(buf);   // 非法值原样保留, 由"保存并停止"前校验拦截

    // 视频/镜像 Video 读回
    GetDlgItemTextW(g_hWnd, IDC_EDIT_PMPORT, buf, 64); tmp.processMgmtPort = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOFPS, buf, 64); tmp.videoFps = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOBITRATE, buf, 64); tmp.videoBitrateKbps = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOMINFPS, buf, 64); tmp.videoMinFps = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOMAXFPS, buf, 64); tmp.videoMaxFps = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_KEYFRAME, buf, 64); tmp.keyFrameIntervalSec = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_VIDEOSCALE, buf, 64); tmp.videoScale = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_MASKCOLOR, buf, 64); tmp.mirrorMaskColor = Mgr_NormalizeHex(buf);
    // 全屏客户端 Baiqin03 读回
    GetDlgItemTextW(g_hWnd, IDC_EDIT_REASSERTMS, buf, 64); tmp.reassertMs = _wtoi(buf);
    GetDlgItemTextW(g_hWnd, IDC_EDIT_WATCHDOG, buf, 64); tmp.watchdogMinutes = _wtoi(buf);

    int sel = (int)SendDlgItemMessageW(g_hWnd, IDC_COMBO_FILESORT, CB_GETCURSEL, 0, 0);
    tmp.fileSort = (sel < 0) ? 0 : sel;
    int selCryPol = (int)SendDlgItemMessageW(g_hWnd, IDC_COMBO_CRYPPOLICY, CB_GETCURSEL, 0, 0);
    tmp.cryptPolicy = (selCryPol == 1) ? 1 : 0;
    int selStop = (int)SendDlgItemMessageW(g_hWnd, IDC_COMBO_STOPMODE, CB_GETCURSEL, 0, 0);
    if (selStop == 0 || selStop == 1) tmp.stopWithMaster2 = selStop;
    int selMode = (int)SendDlgItemMessageW(g_hWnd, IDC_COMBO_VIDEOMODE, CB_GETCURSEL, 0, 0);
    tmp.videoMode = (selMode < 0) ? 2 : selMode;
    int selCover = (int)SendDlgItemMessageW(g_hWnd, IDC_COMBO_COVERMON, CB_GETCURSEL, 0, 0);
    tmp.coverMonitors = (selCover == 1) ? L"primary" : L"all";

    tmp.runexeWhitelist = (IsDlgButtonChecked(g_hWnd, IDC_CHK_RUNEXEWHITELIST) == BST_CHECKED) ? 1 : 0;
    tmp.runexeSkipHidden = (IsDlgButtonChecked(g_hWnd, IDC_CHK_RUNEXESKIPHIDDEN) == BST_CHECKED) ? 1 : 0;
    tmp.runexeFuzzyMatch = (IsDlgButtonChecked(g_hWnd, IDC_CHK_RUNEXEFUZZYMATCH) == BST_CHECKED) ? 1 : 0;
    tmp.keyLogEnabled = (IsDlgButtonChecked(g_hWnd, IDC_CHK_KEYLOG) == BST_CHECKED) ? 1 : 0;
    tmp.mirrorExcludeSelf = (IsDlgButtonChecked(g_hWnd, IDC_CHK_MIRRORSELF) == BST_CHECKED) ? 1 : 0;
    tmp.hideCursor    = (IsDlgButtonChecked(g_hWnd, IDC_CHK_HIDECURSOR) == BST_CHECKED) ? 1 : 0;
    tmp.strictMode    = (IsDlgButtonChecked(g_hWnd, IDC_CHK_STRICTMODE) == BST_CHECKED) ? 1 : 0;
    tmp.allowRemoteStop = (IsDlgButtonChecked(g_hWnd, IDC_CHK_REMOTESTOP) == BST_CHECKED) ? 1 : 0;
}

// ============================================================================
// [XXb] 保存成功轻提示弹窗 (Toast)
// 深色圆角浮层 + 绿色对勾 + 白色文字, 风格同参考效果图; 停留 1.5 秒后整体
// 透明度逐步下降至 0, 最后自动销毁窗口 (WS_EX_LAYERED + SetLayeredWindowAttributes)
// ============================================================================
#define TOAST_TIMER_LINGER   1                     // 停留计时器: 到时开始渐隐
#define TOAST_TIMER_FADE     2                     // 渐隐计时器: 每步降低透明度

static HWND  g_hWndToast  = NULL;                  // 当前 Toast 窗口 (同一时间仅一个)
static HFONT g_hFontToast = NULL;                  // Toast 文本字体
static BYTE  g_toastAlpha = 255;                   // 当前整体透明度 (渐隐用)
static int   g_toastKind  = 0;                     // Toast 图标类型: 0=成功(绿勾) 1=信息(蓝i) 2=警告(橙!)
static std::wstring g_toastText;                   // 当前 Toast 文案 (WM_PAINT 绘制用, 修复 E0020:
                                                   // toastText 是 Mgr_ShowSaveToast 参数, 窗口过程
                                                   // Toast_WndProc 内不可见, 需经模块级变量传递)

static void Mgr_ApplyRoundedCorners(HWND hWnd);    // 前向声明: 定义于 [XXa] 主窗口圆角化段

// Toast 窗口过程: 自绘深色圆角浮层; WM_TIMER 驱动 1.5s 停留 + 渐隐销毁
static LRESULT CALLBACK Toast_WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        RECT rc; GetClientRect(hWnd, &rc);
        int w = rc.right, h = rc.bottom;
        HBRUSH hBg    = CreateSolidBrush(RGB(0x2B, 0x2B, 0x2B));   // 深色底 (同参考图风格)
        COLORREF iconBg = RGB(0x2E, 0xA0, 0x43);                   // 默认: 成功绿
        if (g_toastKind == 1) iconBg = RGB(0x1E, 0x88, 0xE5);     // 信息蓝
        else if (g_toastKind == 2) iconBg = RGB(0xE0, 0x9A, 0x2B); // 警告橙
        HBRUSH hChk   = CreateSolidBrush(iconBg);                  // 图标圆标(按类型着色)
        HPEN   hNone  = CreatePen(PS_NULL, 0, 0);
        HBRUSH oldBr  = (HBRUSH)SelectObject(hdc, hBg);
        HPEN   oldPen = (HPEN)SelectObject(hdc, hNone);
        RoundRect(hdc, 0, 0, w, h, 28, 28);                        // 圆角半径 14
        int cx = 26, cy = h / 2, r = 9;
        SelectObject(hdc, hChk);
        Ellipse(hdc, cx - r, cy - r, cx + r, cy + r);              // 绿色圆
        HPEN hW = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
        SelectObject(hdc, hW);
        if (g_toastKind == 0) {   // 成功: 白色对勾 (三段折线)
            POINT pts[3] = { { cx - 4, cy + 0 }, { cx - 1, cy + 3 }, { cx + 5, cy - 4 } };
            MoveToEx(hdc, pts[0].x, pts[0].y, NULL);
            LineTo(hdc, pts[1].x, pts[1].y);
            LineTo(hdc, pts[2].x, pts[2].y);
        } else {   // 信息/警告: 白色 i 或 !
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(255, 255, 255));
            RECT ir = { cx - r, cy - r, cx + r, cy + r };
            DrawTextW(hdc, (g_toastKind == 1) ? L"i" : L"!", -1, &ir,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        SelectObject(hdc, oldBr);
        SelectObject(hdc, oldPen);
        if (g_hFontToast) SelectObject(hdc, g_hFontToast);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));
        RECT rt = { 44, 0, w - 16, h };
        DrawTextW(hdc, g_toastText.c_str(), -1, &rt, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        EndPaint(hWnd, &ps);
        DeleteObject(hBg); DeleteObject(hChk);
        DeleteObject(hNone); DeleteObject(hW);
        return 0;
    }
    case WM_TIMER:
        if (wParam == TOAST_TIMER_LINGER) {
            // 停留期结束: 切换为渐隐计时器
            KillTimer(hWnd, TOAST_TIMER_LINGER);
            SetTimer(hWnd, TOAST_TIMER_FADE, BAIQIN_MASTER_TOAST_FADE_STEP_MS, NULL);
        } else if (wParam == TOAST_TIMER_FADE) {
            // 每步降低整体透明度, 降为 0 后销毁窗口
            g_toastAlpha = (g_toastAlpha > BAIQIN_MASTER_TOAST_FADE_STEP)
                               ? (BYTE)(g_toastAlpha - BAIQIN_MASTER_TOAST_FADE_STEP) : 0;
            SetLayeredWindowAttributes(hWnd, 0, g_toastAlpha, LWA_ALPHA);
            if (g_toastAlpha == 0) {
                KillTimer(hWnd, TOAST_TIMER_FADE);
                DestroyWindow(hWnd);
            }
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hWnd, TOAST_TIMER_LINGER);
        KillTimer(hWnd, TOAST_TIMER_FADE);
        if (hWnd == g_hWndToast) g_hWndToast = NULL;
        return 0;
    case WM_NCHITTEST:
        return HTTRANSPARENT;   // 鼠标穿透: Toast 不拦截主界面点击
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// 显示保存成功 Toast: 深色圆角浮层, 居中于主窗口 (垂直略偏上), 不抢焦点
// toastText: 提示文案 (按主控服务状态由调用方传入, 左侧绿色对勾 logo 两种提示均保留)
static void Mgr_ShowSaveToast(HWND hOwner, const wchar_t* toastText, int toastKind = 0) {
    if (g_hWndToast && IsWindow(g_hWndToast)) {
        DestroyWindow(g_hWndToast);   // 上一个 Toast 还在则先销毁
    }
    g_toastText = toastText;   // 文案存入模块级变量供 Toast_WndProc 的 WM_PAINT 绘制
    g_toastKind = toastKind;   // 图标类型: 0=成功 1=信息 2=警告
    static bool s_classReady = false;
    if (!s_classReady) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = Toast_WndProc;
        wc.hInstance     = g_hInst;
        wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.hbrBackground = NULL;
        wc.lpszClassName = L"BaiqinMasterToast";
        if (!RegisterClassExW(&wc)) return;
        s_classReady = true;
    }
    if (!g_hFontToast) {
        g_hFontToast = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
    }
    // 量取文案宽度定窗口尺寸 (左侧预留绿色对勾圆标区域)
    HDC hdc = GetDC(hOwner);
    SIZE sz = { 0, 0 };
    HFONT oldF = (HFONT)SelectObject(hdc, g_hFontToast);
    GetTextExtentPoint32W(hdc, toastText, (int)wcslen(toastText), &sz);
    SelectObject(hdc, oldF);
    ReleaseDC(hOwner, hdc);
    int w = 52 + sz.cx + 24;
    if (w < 180) w = 180;
    int h = 52;
    RECT rw; GetWindowRect(hOwner, &rw);
    int x = rw.left + ((rw.right - rw.left) - w) / 2;
    int y = rw.top + ((rw.bottom - rw.top) - h) / 2 - 60;   // 垂直略偏上, 视觉更接近参考效果
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    g_hWndToast = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"BaiqinMasterToast", NULL, WS_POPUP,
        x, y, w, h, hOwner, NULL, g_hInst, NULL);
    if (!g_hWndToast) return;

    Mgr_ApplyRoundedCorners(g_hWndToast);   // 四角圆角化 (Win11, 复用主窗口同一接口)
    g_toastAlpha = 255;
    SetLayeredWindowAttributes(g_hWndToast, 0, g_toastAlpha, LWA_ALPHA);
    ShowWindow(g_hWndToast, SW_SHOWNOACTIVATE);
    InvalidateRect(g_hWndToast, NULL, TRUE);
    SetTimer(g_hWndToast, TOAST_TIMER_LINGER, BAIQIN_MASTER_TOAST_LINGER_MS, NULL);
}

// 保存并停止: 全部控件写回 ini -> 执行停止流程 -> (按 .h 开关) 界面保持打开
// 行为开关 BAIQIN_MASTER_SAVESTOP_KEEP_UI 定义于 BaiqinLANRemoteControlMaster.h
static void Mgr_OnSaveAndStop(HWND hWnd) {
    MgrConfig tmp = g_cfg;
    Mgr_ReadControlsToConfig(tmp);

    if (tmp.port <= 0 || tmp.port > 65535) {
        MessageBoxW(hWnd, L"端口必须在 1-65535 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.filesharePort <= 0 || tmp.filesharePort > 65535) {
        MessageBoxW(hWnd, L"文件互传端口必须在 1-65535 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.controlPort <= 0 || tmp.controlPort > 65535) {
        MessageBoxW(hWnd, L"控制台端口必须在 1-65535 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.maxUploadFiles < 1 || tmp.maxUploadFiles > 1000) {
        MessageBoxW(hWnd, L"单次最大上传文件数必须在 1-1000 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.cryptMaxConcurrent < 1 || tmp.cryptMaxConcurrent > 16) {
        MessageBoxW(hWnd, L"加解密同时执行数量必须在 1-16 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.jpegQuality <= 0 || tmp.jpegQuality > 100) {
        MessageBoxW(hWnd, L"JPEG质量必须在 1-100 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    {
        // 全屏背景色: 允许 6 位十六进制或带 '#' 前缀, 保存前统一规范化为 RRGGBB 大写
        COLORREF bg = RGB(0, 0, 0);
        if (!Mgr_TryParseHex6(tmp.bgColor, &bg)) {
            MessageBoxW(hWnd, L"全屏背景色必须是 6 位十六进制（如 000000 / FFFFFF）",
                        L"输入错误", MB_OK | MB_ICONERROR);
            return;
        }
        tmp.bgColor = Mgr_HexFromColor(bg);
    }
    if (tmp.processMgmtPort <= 0 || tmp.processMgmtPort > 65535) {
        MessageBoxW(hWnd, L"进程管理端口必须在 1-65535 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.videoScale < 50 || tmp.videoScale > 100) {
        MessageBoxW(hWnd, L"分辨率缩放必须在 50-100 之间", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.videoMinFps < 1 || tmp.videoMaxFps < tmp.videoMinFps) {
        MessageBoxW(hWnd, L"帧率下限必须 ≥1，且帧率上限不能小于下限", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.reassertMs < 100) {
        MessageBoxW(hWnd, L"重绘间隔不能小于 100ms", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    if (tmp.watchdogMinutes < 0) {
        MessageBoxW(hWnd, L"看门狗分钟不能为负数", L"输入错误", MB_OK | MB_ICONERROR);
        return;
    }
    {
        // 遮罩颜色: 同背景色口径, 6 位十六进制, 保存前规范化
        COLORREF mc = RGB(0, 0, 0);
        if (!Mgr_TryParseHex6(tmp.mirrorMaskColor, &mc)) {
            MessageBoxW(hWnd, L"遮罩颜色必须是 6 位十六进制（如 000000 / FFFFFF）",
                        L"输入错误", MB_OK | MB_ICONERROR);
            return;
        }
        tmp.mirrorMaskColor = Mgr_HexFromColor(mc);
    }

    g_cfg = tmp;
    bool wasRunning = Mgr_IsMainServiceRunning();   // 停止前判断主控服务 (LANRemoteControlWebService.exe) 是否运行中
    bool savedOk = Mgr_SaveConfig();   // ini 写入结果决定是否弹成功提示
    Mgr_StopAllServices();
    Mgr_UpdateStatus();
#if BAIQIN_MASTER_SAVESTOP_KEEP_UI
    if (savedOk) {
        // ini 保存成功: 显示轻提示弹窗, 停留 1.5 秒后渐隐销毁 (时长/渐隐见 .h 宏)
        // 文案按主控服务状态区分: 未运行 -> "设置已保存!"; 运行中 -> "设置已保存, 远控服务已停止!"
        Mgr_ShowSaveToast(hWnd, wasRunning ? BAIQIN_MASTER_TOAST_TEXT_SAVED_STOPPED
                                           : BAIQIN_MASTER_TOAST_TEXT_SAVED);
    } else {
        MessageBoxW(hWnd, L"配置保存失败: 无法写入 ini 文件", L"错误", MB_OK | MB_ICONERROR);
    }
#else
    // 原有行为: 保存并停止后关闭界面
    (void)savedOk;   // 关闭界面前无需提示
    DestroyWindow(hWnd);
#endif
}

// ============================================================================
// [13b] 防火墙规则移除 (Baiqin01 托管规则: Baiqin01_FW_In_* / Baiqin01_FW_Out_*)
// ============================================================================
// netsh 删除兜底：COM Remove 找不到规则（如被安全软件截留的运行时条目）时，命令行再删一次
static BOOL Mgr_NetshDeleteRule(const WCHAR* szName) {
    WCHAR szCmd[1024];
    wsprintfW(szCmd, L"netsh.exe advfirewall firewall delete rule name=\"%s\"", szName);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessW(L"netsh.exe", szCmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return FALSE;

    WaitForSingleObject(pi.hProcess, 10000);
    DWORD dwCode = 0;
    GetExitCodeProcess(pi.hProcess, &dwCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return dwCode == 0;
}

// 按规则名逐个移除 Baiqin01 托管添加的全部防火墙规则 (命名与 Baiqin01.cpp 逐字一致)
// 幂等: 规则不存在时 Remove 返回失败, 直接忽略不计入条数; 只按规则名删除, 不校验路径
// COM Remove 失败时补一道 netsh delete 兜底; 返回: 实际删除成功条数 (-1 = COM 创建失败/权限不足)
static int Mgr_RemoveFirewallRulesCore(void) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    BOOL fComInit = SUCCEEDED(hr) ? TRUE : FALSE;
    int removed = -1;

    INetFwPolicy2* pPolicy = NULL;
    hr = CoCreateInstance(CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                          IID_INetFwPolicy2, (void**)&pPolicy);
    if (SUCCEEDED(hr) && pPolicy != NULL) {
        INetFwRules* pRules = NULL;
        if (SUCCEEDED(pPolicy->get_Rules(&pRules)) && pRules != NULL) {
            removed = 0;
            WCHAR szName[MAX_PATH];
            for (int i = 0; i < g_ProductExeCount; ++i) {
                // 入站规则
                wsprintfW(szName, L"%s%s", g_FwRulePrefixIn, g_ProductExeList[i]);
                BSTR bIn = SysAllocString(szName);
                if (bIn) {
                    if (SUCCEEDED(pRules->Remove(bIn))) {
                        removed++;
                    } else if (Mgr_NetshDeleteRule(szName)) {
                        removed++;   // COM 未命中, netsh 兜底删除成功
                    }
                    SysFreeString(bIn);
                }
                // 出站规则
                wsprintfW(szName, L"%s%s", g_FwRulePrefixOut, g_ProductExeList[i]);
                BSTR bOut = SysAllocString(szName);
                if (bOut) {
                    if (SUCCEEDED(pRules->Remove(bOut))) {
                        removed++;
                    } else if (Mgr_NetshDeleteRule(szName)) {
                        removed++;   // COM 未命中, netsh 兜底删除成功
                    }
                    SysFreeString(bOut);
                }
            }
            pRules->Release();
        }
        pPolicy->Release();
    }

    if (fComInit) CoUninitialize();
    return removed;
}

// 移除清单文件的 系统+隐藏 属性（保留只读等其余属性）；不存在/本无该属性跳过。
// 返回成功清除系统/隐藏属性的文件项数。
static int Mgr_ClearProtectedAttributes(void) {
    const DWORD dwProtect = FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN;
    std::wstring dir = Mgr_GetExeDir();
    int nCleared = 0;

    for (int i = 0; i < BQ_PROTECTED_ATTR_FILE_COUNT; ++i) {
        std::wstring path = dir + BQ_PROTECTED_ATTR_FILES[i];
        DWORD dwAttr = GetFileAttributesW(path.c_str());
        if (dwAttr == INVALID_FILE_ATTRIBUTES) continue;
        if ((dwAttr & dwProtect) == 0) continue;   // 本就没有系统/隐藏 → 跳过
        if (SetFileAttributesW(path.c_str(), dwAttr & ~dwProtect)) ++nCleared;
    }
    return nCleared;
}

// 统计清单文件中当前已叠加 系统+隐藏 属性的文件项数（文件不存在则不计入）。
// 叠加动作仍由 Baiqin01 前置启动器完成，此处仅只读统计，用于加入规则成功提示回显。
static int Mgr_CountProtectedAttributes(void) {
    const DWORD dwProtect = FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN;
    std::wstring dir = Mgr_GetExeDir();
    int nProtected = 0;

    for (int i = 0; i < BQ_PROTECTED_ATTR_FILE_COUNT; ++i) {
        std::wstring path = dir + BQ_PROTECTED_ATTR_FILES[i];
        DWORD dwAttr = GetFileAttributesW(path.c_str());
        if (dwAttr == INVALID_FILE_ATTRIBUTES) continue;
        if ((dwAttr & dwProtect) == dwProtect) ++nProtected;
    }
    return nProtected;
}

// 统计 Baiqin01 托管的防火墙规则条数 (入站 + 出站, 按规则名前缀匹配)
// 返回: 匹配条数; -1 = COM 创建失败 / 权限不足
static int Mgr_CountFirewallRules(void) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    BOOL fComInit = SUCCEEDED(hr) ? TRUE : FALSE;
    int count = -1;

    INetFwPolicy2* pPolicy = NULL;
    hr = CoCreateInstance(CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                          IID_INetFwPolicy2, (void**)&pPolicy);
    if (SUCCEEDED(hr) && pPolicy != NULL) {
        INetFwRules* pRules = NULL;
        if (SUCCEEDED(pPolicy->get_Rules(&pRules)) && pRules != NULL) {
            count = 0;
            IUnknown* pUnk = NULL;
            if (SUCCEEDED(pRules->get__NewEnum(&pUnk)) && pUnk != NULL) {
                IEnumVARIANT* pEnum = NULL;
                if (SUCCEEDED(pUnk->QueryInterface(IID_IEnumVARIANT, (void**)&pEnum)) && pEnum != NULL) {
                    VARIANT var;
                    VariantInit(&var);
                    while (pEnum->Next(1, &var, NULL) == S_OK) {
                        if (var.vt == VT_DISPATCH && var.pdispVal != NULL) {
                            INetFwRule* pRule = NULL;
                            if (SUCCEEDED(var.pdispVal->QueryInterface(IID_INetFwRule, (void**)&pRule)) && pRule != NULL) {
                                BSTR bName = NULL;
                                if (SUCCEEDED(pRule->get_Name(&bName)) && bName != NULL) {
                                    if (wcsncmp(bName, g_FwRulePrefixIn, wcslen(g_FwRulePrefixIn)) == 0 ||
                                        wcsncmp(bName, g_FwRulePrefixOut, wcslen(g_FwRulePrefixOut)) == 0) {
                                        count++;
                                    }
                                    SysFreeString(bName);
                                }
                                pRule->Release();
                            }
                        }
                        VariantClear(&var);
                    }
                    pEnum->Release();
                }
                pUnk->Release();
            }
            pRules->Release();
        }
        pPolicy->Release();
    }

    if (fComInit) CoUninitialize();
    return count;
}

// 注册表口径: 在持久化键值数据中精确匹配 Name=<规则名>| 段 (权威存在性判定)
// 不依赖 COM 集合, 避免安全软件代理返回影子缓存条目造成误判、谎报
static BOOL Mgr_RegRuleExists(HKEY hKey, const WCHAR* szName) {
    WCHAR szField[260];
    wsprintfW(szField, L"Name=%s|", szName);

    DWORD dwIndex = 0;
    BYTE buf[16384];
    DWORD dwDataLen;
    WCHAR szValueName[256];
    DWORD dwNameLen;

    while (TRUE) {
        dwNameLen = _countof(szValueName);
        dwDataLen = sizeof(buf);
        LONG rc = RegEnumValueW(hKey, dwIndex, szValueName, &dwNameLen, NULL,
                                NULL, buf, &dwDataLen);
        if (rc != ERROR_SUCCESS) break;
        if (dwDataLen > 0 && dwDataLen < sizeof(buf)) {
            buf[dwDataLen / sizeof(WCHAR)] = L'\0';
            if (wcsstr((const WCHAR*)buf, szField) != NULL) return TRUE;
        }
        ++dwIndex;
    }
    return FALSE;
}

// 经 Baiqin01 启动后回读注册表权威口径校验规则加入结果。
// 期望基准: 名单中自身目录下存在的 exe, 各需入站 + 出站一条 (与 Baiqin01 补规则口径一致);
// 目录中不存在的程序不计入期望, 也不计缺失。
// 出参: outExpected=期望条数, outHit=注册表实际命中条数;
// 返回 TRUE=读取成功; FALSE=注册表键打不开 (权限不足/异常), 调用方应如实报读取失败, 不得按成功处理。
static BOOL Mgr_VerifyFirewallRules(int* outExpected, int* outHit) {
    *outExpected = 0;
    *outHit = 0;

    HKEY hKey;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, g_FwRegKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return FALSE;

    std::wstring dir = Mgr_GetExeDir();
    for (int i = 0; i < g_ProductExeCount; ++i) {
        std::wstring exePath = dir + g_ProductExeList[i];
        if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES)
            continue;   // 目录中不存在的程序不计入期望

        WCHAR szIn[MAX_PATH], szOut[MAX_PATH];
        wsprintfW(szIn,  L"%s%s", g_FwRulePrefixIn,  g_ProductExeList[i]);
        wsprintfW(szOut, L"%s%s", g_FwRulePrefixOut, g_ProductExeList[i]);
        *outExpected += 2;
        if (Mgr_RegRuleExists(hKey, szIn))  ++*outHit;
        if (Mgr_RegRuleExists(hKey, szOut)) ++*outHit;
    }
    RegCloseKey(hKey);
    return TRUE;
}

// 点击圆形按钮入口: 删除托管防火墙规则 + 清除清单文件的系统/隐藏属性 (两件事独立处理)
// 结果统一走 Toast 弹窗 (成功绿勾 / 信息蓝 i / 警告橙 !)
static void Mgr_RemoveFirewallRules(HWND hWnd) {
    int existing = Mgr_CountFirewallRules();
    if (existing < 0) {
        Mgr_ShowSaveToast(hWnd, L"无法读取防火墙规则，请以管理员身份运行", 2);
        return;
    }

    int removed = Mgr_RemoveFirewallRulesCore();
    int cleared = Mgr_ClearProtectedAttributes();
    if (removed < 0) {
        Mgr_ShowSaveToast(hWnd, L"移除失败：需要以管理员身份运行", 2);
    } else if (removed == 0 && cleared == 0) {
        Mgr_ShowSaveToast(hWnd, L"未找到防火墙规则或受保护文件，无需移除", 1);
    } else {
        wchar_t szTip[160];
        if (cleared > 0)
            wsprintfW(szTip, L"已移除防火墙规则：%d 条，文件属性：%d 项", removed, cleared);
        else
            wsprintfW(szTip, L"已移除防火墙规则：%d 条", removed);
        Mgr_ShowSaveToast(hWnd, szTip, 0);
    }
    InvalidateRect(hWnd, NULL, FALSE);
}

// ============================================================================
// [14] 主窗口过程 (一体化浅色界面)
// ============================================================================
// ============================================================================
// [XXa] 主窗口四角圆角化 (Windows 11 DWM 特性; Win10 及以下自动忽略保持直角)
// ============================================================================
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33   // 旧 SDK 无此常量, 手动补定义
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2                      // 圆角偏好值: 四角均为圆角
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34                // 窗口描边颜色属性 (Win11 21H2+ 支持)
#endif
#ifndef DWMWA_COLOR_DEFAULT
#define DWMWA_COLOR_DEFAULT 0xFFFFFFFF       // 描边颜色: 使用系统默认
#endif
static void Mgr_ApplyRoundedCorners(HWND hWnd) {
    // 用 INT 传参而非 DWM_WINDOW_CORNER_PREFERENCE 枚举, 兼容旧版 Windows SDK
    INT pref = (INT)DWMWCP_ROUND;
    HRESULT hr = DwmSetWindowAttribute(hWnd, DWMWA_WINDOW_CORNER_PREFERENCE,
                                       &pref, sizeof(pref));
    UNREFERENCED_PARAMETER(hr);   // Win10 等不支持时返回错误码, 忽略即可 (保持直角)
}

// 显式开启 DWM 非客户区渲染, 让系统为窗口绘制标准外投影 (与资源管理器同款阴影);
// 同时把窗口描边色恢复系统默认, 避免补上 CAPTION/THICKFRAME 后出现异色细描边
static void Mgr_ApplyDwmShadowFrame(HWND hWnd) {
    DWORD policy = (DWORD)DWMNCRP_ENABLED;
    DwmSetWindowAttribute(hWnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
    DWORD borderColor = (DWORD)DWMWA_COLOR_DEFAULT;
    DwmSetWindowAttribute(hWnd, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));
}

static LRESULT CALLBACK Mgr_WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hWnd = hWnd;
        // 四角圆角化 (Win11 生效, Win10 自动降级为直角)
        Mgr_ApplyRoundedCorners(hWnd);
        // 开启 DWM 外投影 (资源管理器同款阴影)
        Mgr_ApplyDwmShadowFrame(hWnd);
        HICON hIconSm = (HICON)LoadImageW(g_hInst, MAKEINTRESOURCEW(IDI_K01_ICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
        HICON hIconBig = (HICON)LoadImageW(g_hInst, MAKEINTRESOURCEW(IDI_K01_ICON), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR);
        if (hIconSm) SendMessageW(hWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSm);
        if (hIconBig) SendMessageW(hWnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig);

        // 字体
        g_hFontCtl = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hFontLabel = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hFontTitle = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hFontTitleBar = CreateFontW(-15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hFontStatus = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hFontBtn = CreateFontW(-14, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hFontHint = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hFontAbout = CreateFontW(-26, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
        g_hBrushInput = CreateSolidBrush(COLOR_INPUT_BG);
        g_hCursorHand = LoadCursorW(NULL, IDC_HAND);

        // 原生子控件 (编辑框/下拉/复选框/只读多行)
        Mgr_CreateControls(hWnd);

        // 读配置 -> 填充控件
        Mgr_LoadConfig();
        Mgr_ApplyConfigToControls();

        // 状态轮询定时器 500ms
        SetTimer(hWnd, TIMER_STATUS, 500, NULL);

        // k02.gif 动态插画: 缺失时自动拉起释放程序
        Mgr_EnsureGifFile();
        if (Mgr_LoadGifFromFile()) {
            SetTimer(hWnd, TIMER_GIF, 66, NULL);
        }

        // 初始化布局
        RECT rcInit;
        GetClientRect(hWnd, &rcInit);
        if (rcInit.right > 100 && rcInit.bottom > 100) {
            Mgr_CalcLayout(rcInit.right, rcInit.bottom);
        }
        Mgr_UpdateStatus();
        return 0;
    }
    case WM_COMMAND: {
        // 背景色 / 遮罩色块按钮: 点击即弹出系统取色对话框 (复选框的 BN_CLICKED 走默认分支, 不受影响)
        if (HIWORD(wParam) == BN_CLICKED && LOWORD(wParam) == IDC_BTN_BGCOLOR) {
            Mgr_PickBgColor();
            return 0;
        }
        if (HIWORD(wParam) == BN_CLICKED && LOWORD(wParam) == IDC_BTN_MASKCOLOR) {
            Mgr_PickMaskColor();
            return 0;
        }
        break;
    }
    case WM_ERASEBKGND: {
        HDC hdc = (HDC)wParam;
        RECT rc;
        GetClientRect(hWnd, &rc);
        HBRUSH hBrush = CreateSolidBrush(COLOR_BG);
        FillRect(hdc, &rc, hBrush);
        DeleteObject(hBrush);
        return 1;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, COLOR_TEXT_MAIN);
        SetBkColor(hdc, COLOR_INPUT_BG);
        return (LRESULT)g_hBrushInput;
    }
    case WM_CTLCOLORBTN: {
        // 复选框(BS_OWNERDRAW BUTTON)擦除背景改用白色画刷, 与卡片底色一致;
        // 系统默认返回 COLOR_BTNFACE 灰色, 即此前灰底长方形的来源
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    }
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT* mis = (MEASUREITEMSTRUCT*)lParam;
        if (mis->CtlType == ODT_MENU) {
            mis->itemHeight = 26;
            mis->itemWidth = 220;
            return TRUE;
        }
        return FALSE;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT* dis = (DRAWITEMSTRUCT*)lParam;
        if (dis->CtlType == ODT_BUTTON) {
            if (dis->CtlID == IDC_BTN_BGCOLOR) {
                DrawColorSwatch(dis->hDC, dis, g_bgColorPreview);
                return TRUE;
            }
            if (dis->CtlID == IDC_BTN_MASKCOLOR) {
                DrawColorSwatch(dis->hDC, dis, g_maskColorPreview);
                return TRUE;
            }
            DrawCheckItem(dis->hDC, dis);
            return TRUE;
        }
        if (dis->CtlType == ODT_MENU) {
            RECT rc = dis->rcItem;
            wchar_t txt[256] = { 0 };
            int idx = (int)dis->itemData;
            if (g_menuComboId && idx >= 0) {
                SendDlgItemMessageW(g_hWnd, g_menuComboId, CB_GETLBTEXT, (WPARAM)idx, (LPARAM)txt);
            }
            bool sel = (dis->itemState & ODS_SELECTED) != 0;
            DrawMenuComboItem(dis->hDC, rc, txt, sel);
            return TRUE;
        }
        return FALSE;
    }
    case WM_PAINT: {
        // 缓冲区特性: 拖动/缩放中冻结重绘 — 系统对整窗做位块搬移, 此时任何重绘都会闪白/残影;
        // 直接验证清除更新区, 拖动结束后 WM_EXITSIZEMOVE 统一重绘
        if (g_inSizeMove) {
            ValidateRect(hWnd, NULL);
            return 0;
        }
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        RECT rc;
        GetClientRect(hWnd, &rc);

        // 双缓冲
        HDC memDC = CreateCompatibleDC(hdc);
        HBITMAP memBmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
        HBITMAP oldBmp = (HBITMAP)SelectObject(memDC, memBmp);

        // 背景
        HBRUSH hBg = CreateSolidBrush(COLOR_BG);
        FillRect(memDC, &rc, hBg);
        DeleteObject(hBg);

        // 标题栏 (蓝渐变 + 窗口按钮)
        DrawTitleBar(memDC);

        // 顶部条: 状态 + 启停按钮 + GIF 插画
        DrawTopBar(memDC);
        DrawStatusPill(memDC);
        DrawActionButton(memDC, g_btnStart, L"启动服务", COLOR_START_A, COLOR_START_B, false);
        Mgr_DrawStartArrowZone(memDC);   // 启动按钮右侧 ▼ 箭头区 (启动来源选择)
        DrawActionButton(memDC, g_btnStop, L"停止服务", COLOR_STOP_A, COLOR_STOP_B, true);
        DrawGifBox(memDC);

        // 配置区视口裁剪: 卡片/标签/名单超出视口的部分不绘制, 避免滚出内容叠到底部条/标题
        HRGN hViewport = CreateRectRgn(0, 240, rc.right, g_footerRect.top);
        SelectClipRgn(memDC, hViewport);

        // 配置区 8 张分组卡片
        DrawCard(memDC, g_cardServer, L"服务器 Server");
        DrawCard(memDC, g_cardRun, L"运行 RunExe");
        DrawCard(memDC, g_cardScreen, L"屏幕 Screen");
        DrawCard(memDC, g_cardInput, L"输入 Input");
        DrawCard(memDC, g_cardUpSearch, L"上传与搜索");
        DrawCard(memDC, g_cardWebCtrl, L"网站与主控 Web/Control");
        DrawCard(memDC, g_cardSuspend, L"挂起保护名单 suspend_protect");
        DrawCard(memDC, g_cardKill, L"结束保护名单 kill_protect");
        DrawCard(memDC, g_cardVideo, L"视频/镜像 Video");
        DrawCard(memDC, g_cardBq03, L"全屏客户端 Baiqin03");

        // 字段标签
        DrawFieldLabel(memDC, g_cardServer, 0, 0, L"IP地址");
        DrawFieldLabel(memDC, g_cardServer, 0, 1, L"端口");
        DrawFieldLabelWide(memDC, g_cardServer, 1, L"站点名称");
        DrawFieldLabel(memDC, g_cardServer, 2, 0, L"上传限速KB/s");
        DrawFieldLabel(memDC, g_cardServer, 2, 1, L"文件互传端口");
        DrawFieldLabel(memDC, g_cardServer, 3, 0, L"停止方式");
        DrawFieldLabel(memDC, g_cardScreen, 0, 0, L"JPEG质量(1-100)");
        DrawFieldLabel(memDC, g_cardScreen, 0, 1, L"帧间隔ms");
        DrawFieldLabel(memDC, g_cardScreen, 1, 0, L"颜色间隔ms");
        DrawFieldLabel(memDC, g_cardScreen, 1, 1, L"全屏背景色");
        DrawFieldLabel(memDC, g_cardInput, 0, 0, L"方向键步长");
        DrawFieldLabel(memDC, g_cardInput, 0, 1, L"滚轮步长");
        DrawFieldLabel(memDC, g_cardInput, 1, 0, L"光标点大小");
        DrawFieldLabel(memDC, g_cardRun, 1, 1, L"扫描超时ms");
        DrawFieldLabelWide(memDC, g_cardRun, 2, L"退出快捷键");
        DrawFieldLabelWide(memDC, g_cardRun, 3, L"备用退出快捷键");
        DrawFieldLabel(memDC, g_cardUpSearch, 0, 0, L"分片大小MB", 42);
        DrawFieldLabel(memDC, g_cardUpSearch, 0, 1, L"最大上传数", 42);
        DrawFieldLabel(memDC, g_cardUpSearch, 1, 0, L"搜索深度", 42);
        DrawFieldLabel(memDC, g_cardUpSearch, 1, 1, L"最大结果数", 42);
        DrawFieldLabel(memDC, g_cardUpSearch, 2, 0, L"加解密并发数", 42);
        DrawFieldLabel(memDC, g_cardUpSearch, 2, 1, L"落地策略", 42);
        DrawFieldLabel(memDC, g_cardWebCtrl, 0, 0, L"文件排序");
        DrawFieldLabel(memDC, g_cardWebCtrl, 0, 1, L"控制台端口");
        DrawFieldLabelWide(memDC, g_cardWebCtrl, 1, L"监听地址");
        DrawFieldLabelWide(memDC, g_cardWebCtrl, 2, L"主服务程序");

        // 视频/镜像 Video 标签
        DrawFieldLabel(memDC, g_cardVideo, 0, 0, L"进程管理端口");
        DrawFieldLabel(memDC, g_cardVideo, 0, 1, L"视频模式");
        DrawFieldLabel(memDC, g_cardVideo, 1, 0, L"目标帧率");
        DrawFieldLabel(memDC, g_cardVideo, 1, 1, L"码率kbps");
        DrawFieldLabel(memDC, g_cardVideo, 2, 0, L"帧率下限");
        DrawFieldLabel(memDC, g_cardVideo, 2, 1, L"帧率上限");
        DrawFieldLabel(memDC, g_cardVideo, 3, 0, L"关键帧间隔秒");
        DrawFieldLabel(memDC, g_cardVideo, 3, 1, L"缩放%");
        DrawFieldLabel(memDC, g_cardVideo, 4, 1, L"遮罩颜色");
        // 全屏客户端 Baiqin03 标签
        DrawFieldLabel(memDC, g_cardBq03, 0, 0, L"覆盖显示器");
        DrawFieldLabel(memDC, g_cardBq03, 0, 1, L"重绘间隔");
        DrawFieldLabel(memDC, g_cardBq03, 1, 0, L"看门狗分钟");

        // 下拉框自绘本体 (combo 隐藏, 由主窗口呈现)
        {
            HWND hStop = GetDlgItem(g_hWnd, IDC_COMBO_STOPMODE);
            if (hStop) {
                RECT cr; GetWindowRect(hStop, &cr);
                POINT tl = { cr.left, cr.top }; ScreenToClient(g_hWnd, &tl);
                RECT face = { tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
                DrawComboFace(memDC, face, IDC_COMBO_STOPMODE);
            }
            HWND hSort = GetDlgItem(g_hWnd, IDC_COMBO_FILESORT);
            if (hSort) {
                RECT cr; GetWindowRect(hSort, &cr);
                POINT tl = { cr.left, cr.top }; ScreenToClient(g_hWnd, &tl);
                RECT face = { tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
                DrawComboFace(memDC, face, IDC_COMBO_FILESORT);
            }
            HWND hCryPol = GetDlgItem(g_hWnd, IDC_COMBO_CRYPPOLICY);
            if (hCryPol) {
                RECT cr; GetWindowRect(hCryPol, &cr);
                POINT tl = { cr.left, cr.top }; ScreenToClient(g_hWnd, &tl);
                RECT face = { tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
                DrawComboFace(memDC, face, IDC_COMBO_CRYPPOLICY);
            }
            HWND hVideoMode = GetDlgItem(g_hWnd, IDC_COMBO_VIDEOMODE);
            if (hVideoMode) {
                RECT cr; GetWindowRect(hVideoMode, &cr);
                POINT tl = { cr.left, cr.top }; ScreenToClient(g_hWnd, &tl);
                RECT face = { tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
                DrawComboFace(memDC, face, IDC_COMBO_VIDEOMODE);
            }
            HWND hCoverMon = GetDlgItem(g_hWnd, IDC_COMBO_COVERMON);
            if (hCoverMon) {
                RECT cr; GetWindowRect(hCoverMon, &cr);
                POINT tl = { cr.left, cr.top }; ScreenToClient(g_hWnd, &tl);
                RECT face = { tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
                DrawComboFace(memDC, face, IDC_COMBO_COVERMON);
            }
        }

        // 保护名单虚线圆角边框 (可编辑 EDIT 本身位于内部, 文本由 EDIT 自绘)
        DrawProtectListBox(memDC, g_cardSuspend);
        DrawProtectListBox(memDC, g_cardKill);

        // 自绘垂直滑块: 内容超出视口时才显示轨道与 thumb
        if (g_maxScroll > 0) {
            DrawRoundSolidRect(memDC, g_scrollTrack, 6, COLOR_SCROLL_TRACK);
            COLORREF thumbColor = g_thumbDragging ? COLOR_SCROLL_THUMB_D
                                : (g_thumbHover ? COLOR_SCROLL_THUMB_H : COLOR_SCROLL_THUMB);
            DrawRoundSolidRect(memDC, g_thumbRect, 6, thumbColor);
        }

        // 解除视口裁剪, 再绘制底部条
        SelectClipRgn(memDC, NULL);
        DeleteObject(hViewport);

        // 底部条: 提示 + 保存并停止
        DrawFooter(memDC);

        BitBlt(hdc, 0, 0, rc.right, rc.bottom, memDC, 0, 0, SRCCOPY);
        SelectObject(memDC, oldBmp);
        DeleteObject(memBmp);
        DeleteDC(memDC);
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        RECT wr;
        GetWindowRect(hWnd, &wr);
#if BAIQIN_MASTER_WINDOW_RESIZABLE
        const int border = 6;
        // 四边与四角缩放手柄
        if (pt.y >= wr.top && pt.y < wr.top + border) {
            if (pt.x < wr.left + border) return HTTOPLEFT;
            if (pt.x > wr.right - border) return HTTOPRIGHT;
            return HTTOP;
        }
        if (pt.y <= wr.bottom && pt.y > wr.bottom - border) {
            if (pt.x < wr.left + border) return HTBOTTOMLEFT;
            if (pt.x > wr.right - border) return HTBOTTOMRIGHT;
            return HTBOTTOM;
        }
        if (pt.x >= wr.left && pt.x < wr.left + border) return HTLEFT;
        if (pt.x <= wr.right && pt.x > wr.right - border) return HTRIGHT;
#else
        // 固定大小窗口: 边缘不再返回缩放命中码, 鼠标也不会出现缩放光标
        (void)pt; (void)wr;
#endif
        // 标题栏按钮 (作为客户区处理, 以便自绘悬停/按下状态)
        POINT cpt = pt;
        ScreenToClient(hWnd, &cpt);
        if (PtInRect(&g_capClose.rect, cpt)) return HTCLIENT;
        if (PtInRect(&g_capMin.rect, cpt)) return HTCLIENT;
        if (cpt.y <= g_titleBarRect.bottom) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_NCLBUTTONDBLCLK:
        // 最大化按钮已移除, 标题栏双击不再触发最大化/还原, 避免最大化后无法还原
        if (wParam == HTCAPTION) return 0;
        break;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lParam;
        mmi->ptMinTrackSize.x = 860;
        mmi->ptMinTrackSize.y = 795;   // 行距 28px 后服务器卡 4 行/WebCtrl 3 行最小高度需求
#if BAIQIN_MASTER_WINDOW_RESIZABLE
        HMONITOR hm = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hm, &mi)) {
            mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
            mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
            mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
            mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
        }
#else
        // 固定大小窗口: 最大追踪尺寸锁定为创建尺寸 950x795, 双重保险禁止缩放
        mmi->ptMaxTrackSize.x = 950;
        mmi->ptMaxTrackSize.y = 795;
#endif
        return 0;
    }
    case WM_SETCURSOR: {
        // 非客户区 (标题栏/边框, 含最小化/关闭) 交系统默认, 保持箭头;
        // 客户区内仅自绘按钮悬停时切手型, 其余控件回落类箭头。
        if (LOWORD(lParam) != HTCLIENT) {
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hWnd, &pt);
        UIControl* handBtns[] = {
            &g_btnStart, &g_btnStartArrow, &g_btnStop, &g_btnStopArrow,
            &g_btnSave, &g_btnFwClean, &g_btnAbout
        };
        for (int i = 0; i < 7; ++i) {
            if (PtInRect(&handBtns[i]->rect, pt)) {
                if (g_hCursorHand) SetCursor(g_hCursorHand);
                return TRUE;
            }
        }
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme = {};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hWnd;
        TrackMouseEvent(&tme);

        int mx = GET_X_LPARAM(lParam), my = GET_Y_LPARAM(lParam);
        bool needRedraw = false;
        // thumb 拖动中: 按鼠标纵向位置换算滚动偏移
        if (g_thumbDragging) {
            Mgr_SetThumbFromY(hWnd, my - g_thumbDragOff);
            return 0;
        }
        bool thumbHit = PtInRect(&g_thumbRect, POINT{ mx, my });
        if (thumbHit != g_thumbHover) { g_thumbHover = thumbHit; needRedraw = true; }
        struct { UIControl* c; } list[7] = {
            { &g_capMin }, { &g_capClose },
            { &g_btnStart }, { &g_btnStop }, { &g_btnSave }, { &g_btnFwClean },
            { &g_btnAbout }
        };
        for (int i = 0; i < 7; ++i) {
            bool hit = PtInRect(&list[i].c->rect, POINT{ mx, my });
            if (hit != list[i].c->hover) { list[i].c->hover = hit; needRedraw = true; }
        }
        // 启动按钮箭头区
        bool startArrowHit = PtInRect(&g_btnStartArrow.rect, POINT{ mx, my });
        if (startArrowHit != g_btnStartArrow.hover) { g_btnStartArrow.hover = startArrowHit; needRedraw = true; }
        // 停止按钮箭头区
        bool arrowHit = PtInRect(&g_btnStopArrow.rect, POINT{ mx, my });
        if (arrowHit != g_btnStopArrow.hover) { g_btnStopArrow.hover = arrowHit; needRedraw = true; }
        if (needRedraw) InvalidateRect(hWnd, NULL, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE: {
        g_capMin.hover = g_capClose.hover = false;
        g_btnStart.hover = g_btnStop.hover = g_btnStopArrow.hover = g_btnSave.hover = false;
        g_btnStartArrow.hover = false;
        g_btnFwClean.hover = false;
        g_btnAbout.hover = false;
        g_thumbHover = false;
        InvalidateRect(hWnd, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int mx = GET_X_LPARAM(lParam), my = GET_Y_LPARAM(lParam);
        SetFocus(hWnd);
        // 自绘下拉框: 命中即弹出菜单 (combo 本体隐藏, 交互走这里)
        {
            const int comboIds[5] = { IDC_COMBO_STOPMODE, IDC_COMBO_FILESORT,
                                      IDC_COMBO_VIDEOMODE, IDC_COMBO_COVERMON,
                                      IDC_COMBO_CRYPPOLICY };
            for (int i = 0; i < (int)(sizeof(comboIds)/sizeof(comboIds[0])); ++i) {
                HWND hC = GetDlgItem(g_hWnd, comboIds[i]);
                if (!hC) continue;
                RECT cr; GetWindowRect(hC, &cr);
                POINT tl = { cr.left, cr.top }; ScreenToClient(g_hWnd, &tl);
                RECT face = { tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
                if (mx >= face.left && mx <= face.right && my >= face.top && my <= face.bottom) {
                    Mgr_ShowComboMenu(comboIds[i]);
                    return 0;
                }
            }
        }
        // 自绘滑块: 命中轨道 -> 上/下翻一页; 命中 thumb -> 进入拖动
        if (g_maxScroll > 0 && PtInRect(&g_scrollTrack, POINT{ mx, my })) {
            if (PtInRect(&g_thumbRect, POINT{ mx, my })) {
                g_thumbDragging = true;
                g_thumbDragOff = my - g_thumbRect.top;
                SetCapture(hWnd);
            } else if (my < g_thumbRect.top) {
                Mgr_ScrollBy(hWnd, -g_viewH);
            } else {
                Mgr_ScrollBy(hWnd, g_viewH);
            }
            return 0;
        }
        // 注意顺序: ▼ 箭头区位于按钮内部, 必须先于所属按钮判断
        struct { UIControl* c; } list[9] = {
            { &g_capMin }, { &g_capClose },
            { &g_btnStartArrow }, { &g_btnStart },
            { &g_btnStopArrow }, { &g_btnStop }, { &g_btnSave }, { &g_btnFwClean },
            { &g_btnAbout }
        };
        for (int i = 0; i < 9; ++i) {
            if (PtInRect(&list[i].c->rect, POINT{ mx, my })) {
                list[i].c->pressed = true;
                break;
            }
        }
        InvalidateRect(hWnd, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_thumbDragging) {
            g_thumbDragging = false;
            ReleaseCapture();
            return 0;
        }
        int mx = GET_X_LPARAM(lParam), my = GET_Y_LPARAM(lParam);
        POINT pt = { mx, my };
        bool released = false;

        if (g_capClose.pressed && PtInRect(&g_capClose.rect, pt)) {
            g_capClose.pressed = false;
            DestroyWindow(hWnd);
            return 0;
        }
        if (g_capMin.pressed && PtInRect(&g_capMin.rect, pt)) {
            g_capMin.pressed = false;
            ShowWindow(hWnd, SW_MINIMIZE);
            return 0;
        }
        if (g_capMax.pressed && PtInRect(&g_capMax.rect, pt)) {
            g_capMax.pressed = false;
        }
        if (g_btnStartArrow.pressed && PtInRect(&g_btnStartArrow.rect, pt)) {
            g_btnStartArrow.pressed = false;
            released = true;
            Mgr_PopupStartMenu(hWnd);   // 仅展开启动来源菜单, 不触发启动
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }
        if (g_btnStart.pressed && PtInRect(&g_btnStart.rect, pt)) {
            g_btnStart.pressed = false;
            released = true;
            Mgr_StartAllServices();
            Mgr_UpdateStatus();
        }
        if (g_btnStopArrow.pressed && PtInRect(&g_btnStopArrow.rect, pt)) {
            g_btnStopArrow.pressed = false;
            released = true;
            Mgr_PopupStopMenu(hWnd);
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }
        if (g_btnStop.pressed && PtInRect(&g_btnStop.rect, pt)) {
            g_btnStop.pressed = false;
            released = true;
            Mgr_StopAllServices();
            Mgr_UpdateStatus();
        }
        if (g_btnSave.pressed && PtInRect(&g_btnSave.rect, pt)) {
            g_btnSave.pressed = false;
            released = true;
            Mgr_OnSaveAndStop(hWnd);
            return 0;
        }
        if (g_btnFwClean.pressed && PtInRect(&g_btnFwClean.rect, pt)) {
            g_btnFwClean.pressed = false;
            released = true;
            Mgr_RemoveFirewallRules(hWnd);   // 移除托管防火墙规则, 结果经 Toast 弹窗提示
            Mgr_UpdateStatus();
        }
        if (g_btnAbout.pressed && PtInRect(&g_btnAbout.rect, pt)) {
            g_btnAbout.pressed = false;
            released = true;
            Mgr_ShowAbout();   // 打开"关于"弹窗
        }
        if (!released) {
            g_capMin.pressed = g_capClose.pressed = false;
            g_btnStart.pressed = g_btnStartArrow.pressed = g_btnStop.pressed = g_btnStopArrow.pressed = g_btnSave.pressed = false;
            g_btnFwClean.pressed = false;
            g_btnAbout.pressed = false;
        }
        InvalidateRect(hWnd, NULL, FALSE);
        return 0;
    }
    case WM_KEYDOWN: {
        // ↑/↓ 方向键逐行滚动配置区; 输入框内的按键由 Edit 子类转发到本窗口
        if (g_maxScroll > 0 && (wParam == VK_UP || wParam == VK_DOWN)) {
            const int keyStep = 28;   // 单键滚动一行
            Mgr_ScrollBy(hWnd, wParam == VK_UP ? -keyStep : keyStep);
            return 0;
        }
        break;
    }
    case WM_MOUSEWHEEL: {
        if (g_maxScroll <= 0) return 0;
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        const int wheelStep = 3 * 28;   // 每格滚轮滚动 3 行
        Mgr_ScrollBy(hWnd, -delta / WHEEL_DELTA * wheelStep);
        return 0;
    }
    case WM_SIZE: {
        if (wParam != SIZE_MINIMIZED) {
            int newW = LOWORD(lParam);
            int newH = HIWORD(lParam);
            if (newW > 100 && newH > 100) {
                Mgr_CalcLayout(newW, newH);
                InvalidateRect(hWnd, NULL, FALSE);
            }
        }
        return 0;
    }
    case WM_EXITSIZEMOVE:
        // 缓冲区特性: 拖动/缩放结束 → 恢复 GIF 动画定时器并强制整窗重绘, 清除拖动期间的边缘残留
        g_inSizeMove = false;
        if (g_gifBitmap && g_gifFrameCount > 1) {
            SetTimer(hWnd, TIMER_GIF, 66, NULL);
        }
        InvalidateRect(hWnd, NULL, FALSE);
        return 0;
    case WM_ENTERSIZEMOVE:
        // 缓冲区特性: 进入拖动/缩放 → 冻结重绘
        // 1) 暂停 GIF 动画定时器 (66ms 节拍, 拖动中持续 InvalidateRect 是残影来源之一)
        // 2) 置 g_inSizeMove 让 WM_PAINT 跳过绘制, 系统拖动直接位块搬移既有画面, 不触发任何重绘
        g_inSizeMove = true;
        KillTimer(hWnd, TIMER_GIF);
        return 0;
    case WM_TIMER: {
        if (wParam == TIMER_STATUS) {
            if (!g_inSizeMove) {   // 拖动中跳过状态轮询, 避免轮询里的 InvalidateRect 触发重绘
                Mgr_UpdateStatus();
            }
        } else if (wParam == TIMER_GIF) {
            // 主服务运行时播放动画, 否则定格
            if (g_gifBitmap && g_gifFrameCount > 1 && g_serviceRunning) {
                g_gifCurrFrame = (g_gifCurrFrame + 1) % g_gifFrameCount;
                InvalidateRect(hWnd, &g_gifRect, FALSE);
            }
        }
        return 0;
    }
    case WM_NCCALCSIZE:
        return 0;   // 无论 wParam, 客户区始终覆盖全窗口, 系统标题栏/边框完全不绘制
    case WM_CLOSE:
        DestroyWindow(hWnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hWnd, TIMER_STATUS);
        KillTimer(hWnd, TIMER_GIF);
        if (g_gifBitmap) { delete g_gifBitmap; g_gifBitmap = nullptr; }
        if (!g_tempIniFile.empty()) {
            DeleteFileW(g_tempIniFile.c_str());
            g_tempIniFile.clear();
        }
        if (g_hFontCtl) DeleteObject(g_hFontCtl);
        if (g_hFontLabel) DeleteObject(g_hFontLabel);
        if (g_hFontTitle) DeleteObject(g_hFontTitle);
        if (g_hFontTitleBar) DeleteObject(g_hFontTitleBar);
        if (g_hFontStatus) DeleteObject(g_hFontStatus);
        if (g_hFontBtn) DeleteObject(g_hFontBtn);
        if (g_hFontHint) DeleteObject(g_hFontHint);
        if (g_hFontAbout) DeleteObject(g_hFontAbout);
        if (g_hBrushInput) DeleteObject(g_hBrushInput);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// 注册窗口类
static BOOL Mgr_RegisterWindowClass() {
    WNDCLASSEXW wcex = {};
    wcex.cbSize        = sizeof(WNDCLASSEXW);
    wcex.style         = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc   = Mgr_WndProc;
    wcex.cbClsExtra    = 0;
    wcex.cbWndExtra    = 0;
    wcex.hInstance      = g_hInst;
    wcex.hIcon          = LoadIconW(g_hInst, MAKEINTRESOURCEW(IDI_K01_ICON));
    wcex.hCursor        = LoadCursorW(NULL, IDC_ARROW);
    wcex.hbrBackground  = NULL;   // 类背景置空: 擦除完全由 WM_ERASEBKGND 自绘 COLOR_BG 完成,
                                  // 避免系统默认白底 (COLOR_WINDOW) 在拖动/缩放瞬间刷入造成闪白
    wcex.lpszMenuName   = NULL;
    wcex.lpszClassName  = WINDOW_CLASS;
    wcex.hIconSm        = LoadIconW(g_hInst, MAKEINTRESOURCEW(IDI_K01_ICON));
    return RegisterClassExW(&wcex) != 0;
}

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    // DPI 感知: 动态加载 SetProcessDPIAware (user32, Vista+), 兼容无此导出的旧系统
    // 注: GetModuleHandleW 可能返回 NULL (极端情况), 需判空后再取函数地址 (消除 C6387 分析警告)
    typedef BOOL (WINAPI* PFN_SET_PROCESS_DPI_AWARE)(VOID);
    PFN_SET_PROCESS_DPI_AWARE pfnSetProcessDpiAware = NULL;
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        pfnSetProcessDpiAware = (PFN_SET_PROCESS_DPI_AWARE)GetProcAddress(hUser32, "SetProcessDPIAware");
    }
    if (pfnSetProcessDpiAware) pfnSetProcessDpiAware();
    g_hInst = hInstance;

    // GDI+ 启动 (k02.gif 多帧动画渲染)
    Gdiplus::GdiplusStartupInput gdiInput;
    Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdiInput, NULL);

    HANDLE hMutex = CreateMutexW(NULL, TRUE, L"Global\\BaiqinLANRemoteControlMaster_Mutex");
    if (hMutex == NULL || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        MessageBoxW(NULL, L"程序已在运行", L"提示", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    if (!Mgr_RegisterWindowClass()) {
        CloseHandle(hMutex);
        return 0;
    }

    // 窗口默认 950x795, 屏幕居中显示 (行距加大后布局最小高度)
    int winW = 950, winH = 795;
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int winX = (screenW - winW) / 2;
    int winY = (screenH - winH) / 2;
    if (winX < 0) winX = 0;
    if (winY < 0) winY = 0;

    HWND hWnd = CreateWindowExW(
        WS_EX_APPWINDOW,                               // 任务栏/Alt+Tab 显示 (WS_POPUP 顶层窗口默认不进任务栏)
        // 注: 不使用 WS_EX_COMPOSITED —— 实测该样式使每次更新都走全窗合成重绘,
        // 在本界面(8 卡片+GIF+大量控件)上跟不上拖动速度, 反而加重闪白;
        // 缓冲区特性改为"拖动期冻结重绘 + WM_PAINT memDC 双缓冲"方案 (见 g_inSizeMove)
        WINDOW_CLASS,
        // 窗口文本 = 任务栏/Alt+Tab 标题: 显示描述信息 (BAIQIN_MASTER_FILE_DESCRIPTION_W);
        // 窗口左上角自绘标题栏文字仍由 BAIQIN_MASTER_WINDOW_TITLE 控制, 置空 = 不显示标题文案
        BAIQIN_MASTER_FILE_DESCRIPTION_W,
        // WS_THICKFRAME | WS_CAPTION 只用于让 DWM 把窗口当"有框窗口"绘制外投影
        // (与资源管理器同款阴影); 系统标题栏/边框仍由 WM_NCCALCSIZE 全部吃掉,
        // 不参与绘制, 视觉上依旧是自绘无边框窗口.
        // 固定大小模式下 WM_NCHITTEST 不返回缩放命中码, WM_GETMINMAXINFO 锁定尺寸,
        // 因此补上 THICKFRAME 不会让窗口变得可拖拽缩放或可最大化.
        // 配置区垂直滑块为自绘(轨道/thumb 均在客户区绘制), 不依赖系统 WS_VSCROLL
        WS_POPUP | WS_THICKFRAME | WS_CAPTION | WS_CLIPCHILDREN,
        winX, winY, winW, winH,
        NULL, NULL, hInstance, NULL);

    if (!hWnd) {
        CloseHandle(hMutex);
        return 0;
    }

    ShowWindow(hWnd, SW_SHOW);
    UpdateWindow(hWnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        // ↑/↓ 优先用于配置区滚动, 不交给 IsDialogMessage 的控件焦点导航,
        // 否则方向键会被对话框 Tab 导航截获, 窗口 WM_KEYDOWN 收不到滚动键。
        bool arrowKey = (msg.message == WM_KEYDOWN &&
                         (msg.wParam == VK_UP || msg.wParam == VK_DOWN));
        if (arrowKey) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else if (!IsDialogMessageW(hWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (g_gdiplusToken) { Gdiplus::GdiplusShutdown(g_gdiplusToken); g_gdiplusToken = 0; }
    if (hMutex) CloseHandle(hMutex);
    return (int)msg.wParam;
}
