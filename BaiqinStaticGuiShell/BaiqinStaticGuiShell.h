/*
 * ============================================================================
 *  BaiqinStaticGuiShell.h
 *  柏钦软件工作室 · 自绘图形化窗口外壳 静态库（.lib）对外 C ABI 接口
 * ----------------------------------------------------------------------------
 *  本头文件供宿主 exe 包含，直接静态链接 BaiqinStaticGuiShell.lib。
 *  对外仅传递句柄、宽字符串与整数，不暴露任何 C++ 对象。
 *
 *  与动态加载 DLL 版的命名隔离：
 *    函数 / 类型 / 枚举 / 窗口类名均使用 Static 前缀，避免两版符号与
 *    窗口类名在同进程共存时冲突。
 *
 *  运行约定：
 *    - 架构：x64；CRT：静态 /MT（宿主与本库必须同一 CRT）；Unicode；
 *      依赖系统 user32/gdi32/gdiplus。
 *    - 调用顺序：BaiqinStaticGuiInit -> BaiqinStaticGuiSetCallback(可选) ->
 *      BaiqinStaticGuiCreateFrame -> 宿主消息循环 -> BaiqinStaticGuiShutdown。
 *    - 线程模型：所有函数与事件回调均在创建窗口的同一线程调用；
 *      回调内不得阻塞、不得反向调用 Shutdown / 重建窗口，避免重入。
 * ============================================================================
 */
#pragma once

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 *  事件类型（事件回调收到的事件编号）
 * ------------------------------------------------------------------------ */
typedef enum BaiqinStaticGuiEvent
{
    BAIQIN_STATIC_EVENT_NONE          = 0,  // 占位，不使用
    BAIQIN_STATIC_EVENT_MINIMIZE      = 1,  // 点击标题栏最小化按钮（纯通知）
    BAIQIN_STATIC_EVENT_MAXIMIZE      = 2,  // 点击标题栏最大化按钮（纯通知）
    BAIQIN_STATIC_EVENT_RESTORE       = 3,  // 最大化后点击还原按钮（纯通知）
    BAIQIN_STATIC_EVENT_CLOSE_REQUEST = 4,  // 点击关闭按钮，可被宿主拦截
    BAIQIN_STATIC_EVENT_CLOSED        = 5,  // 窗口已销毁完成（纯通知，用于收尾）
    BAIQIN_STATIC_EVENT_LINK_CLICKED  = 6   // 点击业务区链接/按钮；lParam 为 BaiqinStaticGuiLink 索引
} BaiqinStaticGuiEvent;

/* ---------------------------------------------------------------------------
 *  业务区可点击链接 / 按钮索引（事件 LINK_CLICKED 的 lParam 取值）
 * ------------------------------------------------------------------------ */
typedef enum BaiqinStaticGuiLink
{
    BAIQIN_STATIC_LINK_GITHUB  = 0,  // GitHub 仓库
    BAIQIN_STATIC_LINK_GITEE   = 1,  // Gitee 镜像
    BAIQIN_STATIC_LINK_LICENSE = 2   // 开源协议（预留）
} BaiqinStaticGuiLink;

/* ---------------------------------------------------------------------------
 *  事件回调函数类型（由宿主实现，WINAPI 调用约定）
 *
 *  参数：
 *    event    事件类型，见 BaiqinStaticGuiEvent。
 *    hWnd     产生该事件的窗口句柄。
 *    lParam   事件附加参数：LINK_CLICKED 事件下为 BaiqinStaticGuiLink 索引；其余为 0。
 *    userData 注册回调时传入的指针，由库原样回传，宿主常用于绑定对象。
 *
 *  返回值：
 *    0   = 放行（默认）；
 *    非0 = 取消本次动作。该返回值仅对 BAIQIN_STATIC_EVENT_CLOSE_REQUEST 有效，
 *          其余事件的返回值被忽略。
 *
 *  注意：回调在窗口线程、消息处理过程中被调用，必须快速返回；
 *        不得在回调内再调用 Shutdown / 重建窗口，不得跨边界分配释放内存。
 * ------------------------------------------------------------------------ */
typedef int (WINAPI *PFN_BaiqinStaticGuiEventCallback)(BaiqinStaticGuiEvent event,
                                                        HWND          hWnd,
                                                        LPARAM        lParam,
                                                        LPVOID        userData);

/* ---------------------------------------------------------------------------
 *  初始化外壳库：解析命令行、DPI 感知、启动 GDI+、注册窗口类。
 *
 *  参数：
 *    hInstance 宿主模块句柄，库内用它注册窗口类。
 *    cmdLine   完整命令行宽字符串，可为 NULL；支持：
 *                --width <px>   面板业务区宽（逻辑像素，最小 360）
 *                --height <px> 面板业务区高（逻辑像素，最小 260）
 *
 *  返回值：
 *    0  成功；
 *    1  GDI+ 启动失败；
 *    2  窗口类注册失败。
 *  成功后可重复调用，幂等。
 * ------------------------------------------------------------------------ */
int  WINAPI BaiqinStaticGuiInit(HINSTANCE hInstance, LPCWSTR cmdLine);

/* ---------------------------------------------------------------------------
 *  创建并显示外壳窗口。
 *
 *  参数：
 *    nCmdShow 传 ShowWindow 状态，如 SW_SHOW。
 *
 *  返回值：成功返回窗口句柄；初始化未成功或创建失败返回 NULL。
 *  窗口默认在主屏工作区居中。
 * ------------------------------------------------------------------------ */
HWND WINAPI BaiqinStaticGuiCreateFrame(int nCmdShow);

/* ---------------------------------------------------------------------------
 *  关闭窗口并释放库内资源（GDI+ 等）。可重复调用，幂等。
 *  若窗口仍存在，先销毁窗口再释放 GDI+。
 * ------------------------------------------------------------------------ */
void WINAPI BaiqinStaticGuiShutdown(void);

/* ---------------------------------------------------------------------------
 *  注册（或注销）宿主事件回调。
 *
 *  参数：
 *    callback  宿主回调函数指针；传 NULL 表示注销。
 *    userData  宿主自选指针，回调时原样回传，可为 NULL。
 *
 *  建议在 BaiqinStaticGuiInit 之后、BaiqinStaticGuiCreateFrame 之前调用；
 *  未注册回调时，按钮动作由库内自行处理，行为与旧版本一致。
 * ------------------------------------------------------------------------ */
void WINAPI BaiqinStaticGuiSetCallback(PFN_BaiqinStaticGuiEventCallback callback, LPVOID userData);

/* ---------------------------------------------------------------------------
 *  关于窗口业务区展示信息（宽字符串指针，库内自行拷贝留存）
 * ------------------------------------------------------------------------ */
typedef struct BaiqinStaticAboutInfo
{
    LPCWSTR product;      // 产品名（标题栏与大标题）
    LPCWSTR version;      // 版本号字符串
    LPCWSTR org;          // 主体 / 工作室
    LPCWSTR author;       // 作者
    LPCWSTR qq;           // 联系方式 QQ
    LPCWSTR bilibili;     // 联系方式 B 站
    LPCWSTR copyright;    // 版权声明
    LPCWSTR license;      // 开源协议
    LPCWSTR repoGithub;   // GitHub 仓库地址（可点击）
    LPCWSTR repoGitee;    // Gitee 镜像地址（可点击）
    LPCWSTR title;        // 窗口标题（任务栏按钮 / 任务管理器名称显示；不画进自绘标题栏）
} BaiqinStaticAboutInfo;

/* ---------------------------------------------------------------------------
 *  填充关于窗口业务区信息。库内把宽字符串拷贝到内部缓冲，不跨边界持有宿主
 *  指针；各字段传 NULL 视为空串。建议在 CreateFrame 之前调用。
 * ------------------------------------------------------------------------ */
void WINAPI BaiqinStaticGuiSetAboutInfo(const BaiqinStaticAboutInfo* info);

/* ---------------------------------------------------------------------------
 * 设置窗口图标（任务栏 / 任务管理器 / 标题栏图标）。
 *  hIcon 由宿主加载（LoadIconW / LoadImageW），库内只持有不销毁；传 NULL 清除。
 *  建议在 BaiqinStaticGuiCreateFrame 之前调用。
 * ------------------------------------------------------------------------ */
void WINAPI BaiqinStaticGuiSetWindowIcon(HICON hIcon);

#ifdef __cplusplus
}
#endif
