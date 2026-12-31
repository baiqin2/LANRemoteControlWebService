// ============================================================================
// BaiqinMenuNavLoader.cpp
// 柏钦远控 - 菜单导航子站 DLL 扩展库
//   - 被 LANRemoteControlWebService.exe 动态 LoadLibrary 加载
//   - 缺失时主服务自动降级: ⋮ 按钮回退到传统下拉菜单, 不影响主服务运行
//   - 导出: MenuNav_Init / MenuNav_GetPage
//   - 生成 /MenuNav 菜单导航子站 HTML (含返回按钮)
//   - 📺 投屏模式: 页内三选一折叠面板(纯JPEG / 纯H.264 / 混合兜底), 不跳子站;
//               双徽标展示配置模式(/streaminfo.mode)与实时通道(videoReady/fallback)
//   - 显示八项: 🎁 文件互传 / 🎵 音乐 / ⌘ CMD命令面板 / 📊 进程管理 / 👁 键盘记录 /
//               🌍 注册表编辑器 / 🔴 KBMMacroRecording 键鼠宏 / 🖥 全屏终端
//   - 🌍 注册表编辑器: 同端口跳转到 /BaiqinRegedit 注册表编辑子站 (BaiqinRegeditPage.dll)
//   - 🔴 KBMMacroRecording: 同端口跳转到 /BaiqinMacroRecord 键鼠宏子站
//     (BaiqinMacroRecord.dll, 录制🔴/停止⬛/回放▶️/停止回放⏹️)
//   - 🖥 全屏终端: 同端口跳转到 /Baiqin02 全屏终端调度子站 (Baiqin02.dll, 启动/停止 Baiqin03.exe)
//   - 视觉风格与传统下拉菜单(#moreMenu)保持一致
//   - 不开放新端口, 复用主远控端口 7281, 以 /MenuNav 路径区分
//   - 功能就绪检测: 每次生成页面时实时检测各按钮依赖的服务exe运行状态与功能DLL存在性,
//       · 🎁 文件互传   -> LANFileShareSvc.exe 是否处于运行状态
//       · ⌘ CMD命令面板 -> BaiqinLANCommand.dll 是否缺失 (/cmd 端点依赖)
//       · 📊 进程管理   -> BaiqinProcessManagement.exe 是否处于运行状态
//       · 👁 键盘记录   -> BaiqinKeyboardLogger.exe 是否处于运行状态
//       · 🌍 注册表编辑器 -> BaiqinRegeditPage.dll 是否缺失 (/BaiqinRegedit 子站依赖)
//       · 🔴 键鼠宏      -> BaiqinMacroRecord.dll 是否缺失 (/BaiqinMacroRecord 子站依赖)
//       · 🖥 全屏终端     -> Baiqin02.dll 是否缺失 (/Baiqin02 子站依赖)
//     exe 未运行或 DLL 缺失时, 对应菜单项自动置灰并禁用点击
//     (灰色徽标标注"未运行/DLL缺失", 悬浮提示具体原因; 就绪项标注"运行中/已启用")
// 开发环境: VS2022 x64 Release, 纯 Win32, 无 MFC/Qt
// ============================================================================

#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// 避免与 windows.h 冲突的宏
#undef min
#undef max

// 强制字符串字面量以 UTF-8 编码存储(执行字符集), 避免浏览器接收 GBK 字节后按 UTF-8 解析产生乱码
#pragma execution_character_set("utf-8")

// ============================================================================
// DLL 入口
// ============================================================================
static HMODULE g_hSelfModule = NULL;   // 本DLL模块句柄(用于定位自身所在目录)

BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
    (void)lpReserved;
    if (dwReason == DLL_PROCESS_ATTACH) g_hSelfModule = hModule;
    return TRUE;
}

// ============================================================================
// 功能就绪检测辅助函数
//   - Bq_IsExeRunning: 按进程名(如 L"LANFileShareSvc.exe")检测对应exe程序
//                      是否处于运行状态(遍历系统进程快照, 大小写不敏感)
//   - Bq_IsDllPresent: 按文件名检测功能DLL是否缺失, 候选目录依次为:
//       1) 本DLL(BaiqinMenuNavLoader.dll)所在目录
//       2) 主服务(LANRemoteControlWebService.exe)所在目录
//       3) 当前工作目录
//     与主服务惰性加载子站DLL的目录约定保持一致, 任一目录命中即视为存在
// ============================================================================
static BOOL Bq_IsExeRunning(const wchar_t* exeName) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return FALSE;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    BOOL found = FALSE;
    if (Process32FirstW(hSnap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) { found = TRUE; break; }
        } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return found;
}

// 原地截去路径末尾的文件名部分, 保留目录前缀(含结尾分隔符); 无分隔符则清空
static void Bq_StripToDir(wchar_t* path) {
    wchar_t* s1 = wcsrchr(path, L'\\');
    wchar_t* s2 = wcsrchr(path, L'/');
    wchar_t* s  = (s1 > s2) ? s1 : s2;
    if (s) s[1] = L'\0';
    else   path[0] = L'\0';
}

// 判断 dir(以分隔符结尾) + fileName 指向的文件是否存在(非目录)
static BOOL Bq_DllExistsIn(const wchar_t* dir, const wchar_t* fileName) {
    if (!dir || !dir[0]) return FALSE;
    wchar_t path[MAX_PATH];
    int w = _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s%s", dir, fileName);
    if (w <= 0) return FALSE;
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

// 功能DLL缺失检测: 任一候选目录存在该DLL即返回 TRUE, 全部不存在返回 FALSE
static BOOL Bq_IsDllPresent(const wchar_t* fileName) {
    wchar_t dir[MAX_PATH];
    DWORD n;
    // 候选1: 本DLL所在目录
    if (g_hSelfModule) {
        n = GetModuleFileNameW(g_hSelfModule, dir, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            Bq_StripToDir(dir);
            if (Bq_DllExistsIn(dir, fileName)) return TRUE;
        }
    }
    // 候选2: 主服务exe所在目录(子站DLL通常与主程序同目录部署)
    n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        Bq_StripToDir(dir);
        if (Bq_DllExistsIn(dir, fileName)) return TRUE;
    }
    // 候选3: 当前工作目录
    n = GetCurrentDirectoryW(MAX_PATH, dir);
    if (n > 0 && n < MAX_PATH) {
        Bq_StripToDir(dir);
        if (Bq_DllExistsIn(dir, fileName)) return TRUE;
    }
    return FALSE;
}

// 追加一个菜单项: ok=FALSE 时输出置灰禁用样式(.mi.off),
// 并以右侧徽标标注状态、title 悬浮提示具体原因
static int Bq_AppendMenuItem(char* p, size_t remain,
                             const char* id, const char* icon, const char* label,
                             BOOL ok, const char* badge, const char* tip)
{
    return _snprintf_s(p, remain, _TRUNCATE,
        "  <div class=\"mi%s\" id=\"%s\" title=\"%s\">"
        "<span class=\"ic\">%s</span><span>%s</span>"
        "<span class=\"st %s\">%s</span></div>\r\n",
        ok ? "" : " off", id, tip, icon, label,
        ok ? "ok" : "bad", badge);
}

// ============================================================================
// MenuNav_Init: 初始化(预留, 接收配置目录)
//   返回 TRUE 表示 DLL 可用
// ============================================================================
extern "C" __declspec(dllexport) BOOL MenuNav_Init(LPCWSTR cfgDir) {
    (void)cfgDir;
    return TRUE;
}

// ============================================================================
// MenuNav_GetPage: 生成菜单导航子站 HTML
//   siteNameUtf8    : 站点名称(UTF-8), 可为 NULL
//   fileSharePort   : 文件互传端口
//   procMgmtPort    : 进程管理服务端口
//   kbLogPort       : 键盘记录服务端口 (BaiqinKeyboardLogger.exe, 默认7287)
//   buf             : 输出缓冲区(UTF-8 HTML)
//   bufSize         : 缓冲区大小(字节)
//   返回: 写入 buf 的字节数(不含 \0); <0 表示错误
// 说明:
//   - 不开放新端口, 文件互传/进程管理/键盘记录外链使用 location.hostname + 端口号拼接
//   - 顶部提供"返回"按钮, 回到主远控站点 (/)
//   - 菜单项与传统下拉菜单(#moreMenu)风格一致: 白底圆角卡片 + 图标+文字
//   - 五个菜单项均真实可用:
//       🎁 文件互传 -> 实时跳转到文件互传网站
//       ⌘ CMD命令   -> 弹出命令面板, 可输入执行并实时回显结果
//       📊 进程管理 -> 实时跳转到进程管理服务
//       👁 键盘记录 -> 实时跳转到键盘记录查看网站
//       🌍 注册表编辑器 -> 同端口跳转到 /BaiqinRegedit 注册表编辑子站
//   - 依赖未就绪(exe未运行/DLL缺失)的菜单项自动置灰禁用并标注原因(见文件头说明)
// ============================================================================
extern "C" __declspec(dllexport) int MenuNav_GetPage(
    const char* siteNameUtf8,
    int fileSharePort,
    int procMgmtPort,
    int kbLogPort,
    char* buf,
    int bufSize)
{
    if (!buf || bufSize <= 0) return -1;

    // 站点名称兜底
    const char* site = (siteNameUtf8 && siteNameUtf8[0]) ? siteNameUtf8 : "LAN Remote Control";
    // 端口兜底
    if (fileSharePort <= 0 || fileSharePort > 65535) fileSharePort = 7283;
    if (procMgmtPort <= 0 || procMgmtPort > 65535) procMgmtPort = 7279;
    if (kbLogPort <= 0 || kbLogPort > 65535) kbLogPort = 7287;

    // ---- 0. 功能就绪检测(exe运行状态 / DLL存在性), 未就绪的菜单项置灰禁用 ----
    const BOOL fsOk  = Bq_IsExeRunning(L"LANFileShareSvc.exe");          // 🎁 文件互传服务
    const BOOL cmdOk = Bq_IsDllPresent(L"BaiqinLANCommand.dll");         // ⌘ /cmd 端点依赖
    const BOOL pmOk  = Bq_IsExeRunning(L"BaiqinProcessManagement.exe");  // 📊 进程管理服务
    const BOOL klOk  = Bq_IsExeRunning(L"BaiqinKeyboardLogger.exe");     // 👁 键盘记录服务
    const BOOL reOk  = Bq_IsDllPresent(L"BaiqinRegeditPage.dll");        // 🌍 注册表子站依赖
    const BOOL kbmOk = Bq_IsDllPresent(L"BaiqinMacroRecord.dll");        // 🔴 键鼠宏子站依赖
    const BOOL muOk  = Bq_IsDllPresent(L"BaiqinMusic.dll");              // 🎵 音乐子站依赖
    const BOOL bq02Ok = Bq_IsDllPresent(L"Baiqin02.dll");                // 🖥 全屏终端调度子站依赖
    const BOOL cdOk   = Bq_IsDllPresent(L"BaiqinCountdownExecutionCommand.dll"); // ⏱ 倒计时执行脚本子站依赖

    // 用 snprintf 分块拼装, 避免超长宏字符串
    size_t total = 0;
    int n = 0;
    char* p = buf;
    size_t remain = (size_t)bufSize;

    // ---- 1. HTML 头部 + 样式(菜单风格对齐 #moreMenu 传统下拉菜单) ----
    n = _snprintf_s(p, remain, _TRUNCATE,
        "<!DOCTYPE html>\r\n"
        "<html lang=\"zh\">\r\n"
        "<head>\r\n"
        "<meta charset=\"utf-8\">\r\n"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no,viewport-fit=cover\">\r\n"
        "<title>%s - 菜单导航</title>\r\n"
        "<link rel=\"icon\" href=\"/favicon.ico?v=2\" type=\"image/x-icon\">\r\n"
        "<style>\r\n"
        "*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent;}\r\n"
        "html,body{background:#0f1115;color:#e8e8e8;font-family:system-ui,-apple-system,sans-serif;min-height:100vh;}\r\n"
        ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;"
        "background:#1a1d24;border-bottom:1px solid #2a2f3a;padding-top:calc(12px + env(safe-area-inset-top,0px));}\r\n"
        ".back{display:flex;align-items:center;gap:6px;padding:8px 14px;border:none;border-radius:20px;"
        "background:#0a84ff;color:#fff;font-size:15px;cursor:pointer;}\r\n"
        ".back:active{transform:scale(0.96);}\r\n"
        ".back svg{width:18px;height:18px;fill:#fff;}\r\n"
        ".title{font-size:17px;font-weight:600;color:#fff;}\r\n"
        /* 菜单容器: 与传统 #moreMenu 下拉菜单风格一致(白底/圆角/阴影) */
        ".menuCard{margin:16px;background:#fff;border-radius:12px;box-shadow:0 4px 24px rgba(0,0,0,.22);overflow:hidden;}\r\n"
        ".mi{display:flex;align-items:center;gap:10px;padding:13px 16px;cursor:pointer;font-size:15px;color:#333}\r\n"
        ".mi:active{background:#f0f4ff}\r\n"
        ".mi .ic{font-size:19px;width:22px;text-align:center}\r\n"
        ".mi+.mi{border-top:1px solid #eee}\r\n"
        /* 未就绪菜单项置灰禁用态: 灰字/灰图标/禁止光标, 点击由JS拦截 */
        ".mi.off{color:#b8b8b8;cursor:not-allowed;background:#fafafa}\r\n"
        ".mi.off:active{background:#fafafa}\r\n"
        ".mi.off .ic{filter:grayscale(1);opacity:.55}\r\n"
        /* 就绪状态徽标: ok=运行中/已启用(绿), bad=未运行/DLL缺失(红) */
        ".mi .st{margin-left:auto;font-size:11px;line-height:1;padding:4px 8px;"
        "border-radius:10px;white-space:nowrap}\r\n"
        ".mi .st.ok{color:#0a7d34;background:#e6f6ec}\r\n"
        ".mi .st.bad{color:#c0392b;background:#fdecea}\r\n"
        /* 📺 投屏模式折叠行: 配置模式徽标(蓝) / 实时通道徽标(绿=H.264, 橙=JPEG) */
        ".mi.mode-row{padding-right:12px}\r\n"
        ".statusArea{margin-left:auto;display:flex;align-items:center;gap:6px}\r\n"
        ".st.cfg{color:#1d4ed8;background:#e8f0fe}\r\n"
        ".st.live-video{color:#0a7d34;background:#e6f6ec}\r\n"
        ".st.live-jpeg{color:#b45309;background:#fef3e2}\r\n"
        ".foldBtn{width:28px;height:28px;border:none;background:#f1f3f7;border-radius:50%%;"
        "display:flex;align-items:center;justify-content:center;cursor:pointer;flex:none;padding:0}\r\n"
        ".foldBtn svg{width:16px;height:16px;fill:#555;transition:transform .2s}\r\n"
        ".foldBtn.open svg{transform:rotate(180deg)}\r\n"
        /* 三选一面板: 页内展开收起, 不跳子站 */
        ".modePanel{border-top:1px solid #eee;background:#fafbfe;display:none}\r\n"
        ".modePanel.open{display:block}\r\n"
        ".opt{display:flex;align-items:flex-start;gap:11px;padding:13px 16px;cursor:pointer;"
        "border-bottom:1px solid #eee}\r\n"
        ".opt:last-child{border-bottom:none}\r\n"
        ".opt .oic{font-size:20px;width:26px;text-align:center;flex:none}\r\n"
        ".opt .obody{flex:1;min-width:0}\r\n"
        ".opt .otitle{font-size:15px;color:#333;font-weight:500}\r\n"
        ".opt .odesc{font-size:12px;color:#777;margin-top:3px;line-height:1.5}\r\n"
        ".opt .ocheck{width:20px;height:20px;border-radius:50%%;border:1.5px solid #c9d2de;"
        "flex:none;margin-top:2px;display:flex;align-items:center;justify-content:center}\r\n"
        ".opt .ocheck svg{display:none;width:12px;height:12px;fill:#fff}\r\n"
        ".opt.sel{background:#eef4ff}\r\n"
        ".opt.sel .ocheck{background:#0a84ff;border-color:#0a84ff}\r\n"
        ".opt.sel .ocheck svg{display:block}\r\n"
        ".opt.sel .otitle{color:#1d4ed8}\r\n"
        ".panelHint{padding:11px 16px;font-size:11px;color:#8a93a3;line-height:1.6;"
        "border-top:1px dashed #e3e8f0}\r\n"
        /* CMD 命令面板弹窗 */
        "#cmdDlg{position:fixed;inset:0;background:rgba(0,0,0,.5);z-index:1000;display:none;"
        "align-items:center;justify-content:center;padding:16px;}\r\n"
        "#cmdDlg.show{display:flex;}\r\n"
        "#cmdDlg .box{background:#fff;border-radius:12px;width:100%%;max-width:480px;"
        "max-height:85vh;display:flex;flex-direction:column;overflow:hidden;}\r\n"
        "#cmdDlg .hd{padding:14px 16px;font-size:16px;font-weight:bold;border-bottom:1px solid #eee;color:#333;}\r\n"
        "#cmdDlg .bd{padding:12px 16px;overflow:auto;flex:1;}\r\n"
        "#cmdDlg textarea{width:100%%;box-sizing:border-box;height:70px;border:1px solid #ccc;"
        "border-radius:8px;padding:8px;font-family:Consolas,monospace;font-size:13px;}\r\n"
        "#cmdDlg pre{background:#1e1e1e;color:#d4d4d4;border-radius:8px;padding:10px;font-size:12px;"
        "white-space:pre-wrap;word-break:break-all;max-height:220px;overflow:auto;margin-top:8px;}\r\n"
        "</style>\r\n"
        "</head>\r\n"
        "<body>\r\n"
        "<div class=\"topbar\">\r\n"
        "  <button class=\"back\" onclick=\"history.length>1?history.back():location.href='/';\">\r\n"
        "    <svg viewBox=\"0 0 24 24\"><path d=\"M15.4 7.4L14 6l-6 6 6 6 1.4-1.4L10.8 12z\"/></svg>\r\n"
        "    返回\r\n"
        "  </button>\r\n"
        "  <span class=\"title\">%s · 菜单导航</span>\r\n"
        "</div>\r\n",
        site, site);
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;
    if (remain == 0) return -1;

    // ---- 2. 菜单列表(五项, 依赖未就绪的项自动置灰禁用并标注原因) ----
    n = _snprintf_s(p, remain, _TRUNCATE, "<div class=\"menuCard\">\r\n");
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;

    // ---- 📺 投屏模式折叠行 + 三选一面板(页内单选, 不跳子站, 不开放新端口) ----
    //   配置模式徽标与实时通道徽标由页面 JS 读 /streaminfo 实时刷新;
    //   三选一提交 POST /settings (videomode=0|1|2), 服务端写 ini 后自动重启生效。
    n = _snprintf_s(p, remain, _TRUNCATE,
        "<div class=\"mi mode-row\" id=\"mi-vmode\">"
        "<span class=\"ic\">&#128250;</span><span>投屏模式</span>"
        "<span class=\"statusArea\">"
        "<span class=\"st cfg\" id=\"vmodeCfg\">—</span>"
        "<span class=\"st live-jpeg\" id=\"vmodeLive\">—</span>"
        "<button class=\"foldBtn\" id=\"vmodeFold\" aria-label=\"折叠/展开\">"
        "<svg viewBox=\"0 0 24 24\"><path d=\"M7.4 15.4L12 10.8l4.6 4.6 1.4-1.4L12 8 6 14z\"/></svg>"
        "</button>"
        "</span></div>\r\n"
        "<div class=\"modePanel\" id=\"vmodePanel\">"
        "<div class=\"opt\" data-mode=\"0\">"
        "<span class=\"oic\">&#128444;</span>"
        "<div class=\"obody\"><div class=\"otitle\">纯 JPEG</div>"
        "<div class=\"odesc\">仅 MJPEG 图片轮询刷新,兼容性最好,不依赖视频编码器;帧率与流畅度较低。</div></div>"
        "<span class=\"ocheck\"><svg viewBox=\"0 0 24 24\"><path d=\"M9.5 16.2l-3.7-3.7-1.4 1.4 5.1 5.1L20 7.5l-1.4-1.4z\"/></svg></span>"
        "</div>"
        "<div class=\"opt\" data-mode=\"1\">"
        "<span class=\"oic\">&#127916;</span>"
        "<div class=\"obody\"><div class=\"otitle\">纯 H.264 连续视频</div>"
        "<div class=\"odesc\">走 MSE 连续视频流,低延迟、高帧率;编码器不可用或封装异常时不回退,可能停流/黑屏。</div></div>"
        "<span class=\"ocheck\"><svg viewBox=\"0 0 24 24\"><path d=\"M9.5 16.2l-3.7-3.7-1.4 1.4 5.1 5.1L20 7.5l-1.4-1.4z\"/></svg></span>"
        "</div>"
        "<div class=\"opt\" data-mode=\"2\">"
        "<span class=\"oic\">&#128256;</span>"
        "<div class=\"obody\"><div class=\"otitle\">混合兜底</div>"
        "<div class=\"odesc\">H.264 优先起播,失败或卡顿自动回退 JPEG;兼顾流畅度与可用性。</div></div>"
        "<span class=\"ocheck\"><svg viewBox=\"0 0 24 24\"><path d=\"M9.5 16.2l-3.7-3.7-1.4 1.4 5.1 5.1L20 7.5l-1.4-1.4z\"/></svg></span>"
        "</div>"
        "<div class=\"panelHint\">切换后保存配置并自动重启服务生效;本项为页内单选,不打开任何子网站。</div>"
        "</div>\r\n");
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;

#define BQ_EMIT_ITEM(id_, ic_, label_, ok_, badge_, tip_)                    \
    do {                                                                     \
        n = Bq_AppendMenuItem(p, remain, (id_), (ic_), (label_),             \
                              (ok_), (badge_), (tip_));                      \
        if (n < 0) return -1;                                                \
        p += n; remain -= (size_t)n; total += (size_t)n;                     \
    } while (0)

    BQ_EMIT_ITEM("mi-fileshare", "&#127873;", "文件互传",
        fsOk,
        fsOk ? "运行中" : "未运行",
        fsOk ? "LANFileShareSvc.exe 运行中"
             : "LANFileShareSvc.exe 未运行, 功能不可用");
    BQ_EMIT_ITEM("mi-music", "&#127925;", "音乐",
        muOk,
        muOk ? "已启用" : "DLL缺失",
        muOk ? "BaiqinMusic.dll 已启用, 点击进入远端静默后台音乐"
             : "BaiqinMusic.dll 缺失, 功能不可用");
    BQ_EMIT_ITEM("mi-cmd", "&#9000;", "CMD 命令面板",
        cmdOk,
        cmdOk ? "已启用" : "DLL缺失",
        cmdOk ? "BaiqinLANCommand.dll 已启用"
              : "BaiqinLANCommand.dll 缺失, 功能不可用");
    BQ_EMIT_ITEM("mi-procmgmt", "&#128202;", "进程管理",
        pmOk,
        pmOk ? "运行中" : "未运行",
        pmOk ? "BaiqinProcessManagement.exe 运行中"
             : "BaiqinProcessManagement.exe 未运行, 功能不可用");
    BQ_EMIT_ITEM("mi-keylog", "&#128065;", "键盘记录",
        klOk,
        klOk ? "运行中" : "未运行",
        klOk ? "BaiqinKeyboardLogger.exe 运行中"
             : "BaiqinKeyboardLogger.exe 未运行, 功能不可用");
    BQ_EMIT_ITEM("mi-regedit", "&#127760;", "注册表编辑器",
        reOk,
        reOk ? "已启用" : "DLL缺失",
        reOk ? "BaiqinRegeditPage.dll 已启用"
             : "BaiqinRegeditPage.dll 缺失, 功能不可用");
    BQ_EMIT_ITEM("mi-kbm", "&#128308;", "KBMMacroRecording 键鼠宏",
        kbmOk,
        kbmOk ? "已启用" : "DLL缺失",
        kbmOk ? "BaiqinMacroRecord.dll 已启用, 点击进入键鼠宏录制/回放"
              : "BaiqinMacroRecord.dll 缺失, 功能不可用");
    BQ_EMIT_ITEM("mi-bq02", "&#128421;", "全屏终端",
        bq02Ok,
        bq02Ok ? "已启用" : "DLL缺失",
        bq02Ok ? "Baiqin02.dll 已启用, 点击进入全屏终端调度(启动/停止 Baiqin03.exe)"
               : "Baiqin02.dll 缺失, 功能不可用");
    BQ_EMIT_ITEM("mi-countdown", "&#9201;", "倒计时执行脚本",
        cdOk,
        cdOk ? "已启用" : "DLL缺失",
        cdOk ? "BaiqinCountdownExecutionCommand.dll 已启用, 点击进入倒计时执行脚本子站"
             : "BaiqinCountdownExecutionCommand.dll 缺失, 功能不可用");

#undef BQ_EMIT_ITEM

    n = _snprintf_s(p, remain, _TRUNCATE, "</div>\r\n");
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;

    // ---- 3. CMD 命令面板弹窗 DOM ----
    n = _snprintf_s(p, remain, _TRUNCATE,
        "<div id=\"cmdDlg\">\r\n"
        "  <div class=\"box\">\r\n"
        "    <div class=\"hd\">CMD 远程执行</div>\r\n"
        "    <div class=\"bd\">\r\n"
        "      <textarea id=\"cmdInput\" placeholder=\"输入CMD命令, 如: ipconfig 或 dir C:\\\"></textarea>\r\n"
        "      <pre id=\"cmdOut\" style=\"display:none\"></pre>\r\n"
        "      <div style=\"margin-top:10px;display:flex;gap:8px;justify-content:flex-end;\">\r\n"
        "        <button id=\"cmdCancel\" style=\"padding:8px 16px;border:1px solid #ccc;border-radius:8px;"
        "background:#fff;cursor:pointer;color:#333;\">关闭</button>\r\n"
        "        <button id=\"cmdGo\" style=\"padding:8px 16px;border:none;border-radius:8px;"
        "background:#2563eb;color:#fff;cursor:pointer;\">执行</button>\r\n"
        "      </div>\r\n"
        "    </div>\r\n"
        "  </div>\r\n"
        "</div>\r\n");
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;

    // ---- 4. JS: 端口变量 + 就绪标志 + 菜单项点击(实时跳转/弹面板, 未就绪项拦截) + CMD执行 ----
    n = _snprintf_s(p, remain, _TRUNCATE,
        "<script>\r\n"
        "var FILESHARE_PORT=%d;\r\n"
        "var PROCMGMT_PORT=%d;\r\n"
        "var KEYLOG_PORT=%d;\r\n"
        // 各按钮依赖就绪标志(1=就绪, 0=exe未运行或DLL缺失, 由服务端检测结果注入)
        "var ITEM_OK={fs:%d,cmd:%d,pm:%d,kl:%d,re:%d,kbm:%d,mu:%d,bq02:%d,cd:%d};\r\n"
        // 🎁 文件互传: 实时跳转到文件互传网站(未就绪则拦截)
        "var fsItem=document.getElementById('mi-fileshare');\r\n"
        "if(fsItem){fsItem.onclick=function(){if(!ITEM_OK.fs)return;window.location.href='http://'+location.hostname+':'+FILESHARE_PORT+'/';};}\r\n"
        // 📊 进程管理: 实时跳转到进程管理服务(未就绪则拦截)
        "var pmItem=document.getElementById('mi-procmgmt');\r\n"
        "if(pmItem){pmItem.onclick=function(){if(!ITEM_OK.pm)return;window.location.href='http://'+location.hostname+':'+PROCMGMT_PORT+'/';};}\r\n"
        // 👁 键盘记录: 实时跳转到键盘记录查看网站(BaiqinKeyboardLogger.exe, 未就绪则拦截)
        "var klItem=document.getElementById('mi-keylog');\r\n"
        "if(klItem){klItem.onclick=function(){if(!ITEM_OK.kl)return;window.location.href='http://'+location.hostname+':'+KEYLOG_PORT+'/';};}\r\n"
        // 🌍 注册表编辑器: 同端口跳转到 /BaiqinRegedit 注册表编辑子站(不开放新端口, 未就绪则拦截)
        "var reItem=document.getElementById('mi-regedit');\r\n"
        "if(reItem){reItem.onclick=function(){if(!ITEM_OK.re)return;window.location.href='/BaiqinRegedit';};}\r\n"
        // 🔴 KBMMacroRecording 键鼠宏: 同端口跳转到 /BaiqinMacroRecord 键鼠宏子站(未就绪则拦截)
        "var kbmItem=document.getElementById('mi-kbm');\r\n"
        "if(kbmItem){kbmItem.onclick=function(){if(!ITEM_OK.kbm)return;window.location.href='/BaiqinMacroRecord';};}\r\n"
        // 🎵 音乐: 同端口跳转到 /Music 音乐子站(不开放新端口, 未就绪则拦截)
        "var muItem=document.getElementById('mi-music');\r\n"
        "if(muItem){muItem.onclick=function(){if(!ITEM_OK.mu)return;window.location.href='/Music';};}\r\n"
        // 🖥 全屏终端: 同端口跳转到 /Baiqin02 全屏终端调度子站(不开放新端口, 未就绪则拦截)
        "var bq02Item=document.getElementById('mi-bq02');\r\n"
        "if(bq02Item){bq02Item.onclick=function(){if(!ITEM_OK.bq02)return;window.location.href='/Baiqin02';};}\r\n"
        // ⏱ 倒计时执行脚本: 同端口跳转到 /CountdownExecutionCommand 子站(未就绪则拦截)
        "var cdItem=document.getElementById('mi-countdown');\r\n"
        "if(cdItem){cdItem.onclick=function(){if(!ITEM_OK.cd)return;window.location.href='/CountdownExecutionCommand';};}\r\n"
        // ⌘ CMD命令面板: 弹窗并可实时执行(DLL缺失则拦截)
        "var cmdDlg=document.getElementById('cmdDlg');\r\n"
        "var cmdInp=document.getElementById('cmdInput');\r\n"
        "var cmdOut=document.getElementById('cmdOut');\r\n"
        "function showCmdDlg(){cmdDlg.classList.add('show');cmdInp.value='';cmdOut.style.display='none';setTimeout(function(){cmdInp.focus();},50);}\r\n"
        "function hideCmdDlg(){cmdDlg.classList.remove('show');}\r\n"
        "var cmdItem=document.getElementById('mi-cmd');\r\n"
        "if(cmdItem){cmdItem.onclick=function(){if(!ITEM_OK.cmd)return;showCmdDlg();};}\r\n"
        "document.getElementById('cmdCancel').onclick=hideCmdDlg;\r\n"
        "cmdDlg.onclick=function(e){if(e.target===cmdDlg)hideCmdDlg();};\r\n"
        "document.getElementById('cmdGo').onclick=function(){\r\n"
        "  var v=cmdInp.value.trim();\r\n"
        "  if(!v){cmdOut.style.display='block';cmdOut.textContent='(请输入命令)';return;}\r\n"
        "  cmdOut.style.display='block';cmdOut.textContent='执行中...';\r\n"
        "  fetch('/cmd',{method:'POST',body:v,cache:'no-store'}).then(function(r){return r.text();}).then(function(s){\r\n"
        "    cmdOut.textContent=s;\r\n"
        "  }).catch(function(){cmdOut.textContent='请求失败';});\r\n"
        "};\r\n"
        // 📺 投屏模式: 三选一(页内单选, 不跳子站); 配置模式/实时通道双徽标读 /streaminfo 刷新
        "var VMODE_NAME={0:'纯 JPEG',1:'纯 H.264',2:'混合兜底'};\r\n"
        "var vmodeRow=document.getElementById('mi-vmode');\r\n"
        "var vmodePanel=document.getElementById('vmodePanel');\r\n"
        "var vmodeFold=document.getElementById('vmodeFold');\r\n"
        "var vmodeCfg=document.getElementById('vmodeCfg');\r\n"
        "var vmodeLive=document.getElementById('vmodeLive');\r\n"
        "var vmodeOpts=document.querySelectorAll('.opt');\r\n"
        "function vmodeRender(info){\r\n"
        "  if(!info)return;\r\n"
        "  var m=info.mode|0; if(m<0||m>2)m=2;\r\n"
        "  vmodeCfg.textContent=VMODE_NAME[m];\r\n"
        "  if(!!info.videoReady){\r\n"
        "    vmodeLive.textContent='H.264 视频';vmodeLive.className='st live-video';\r\n"
        "  }else{\r\n"
        "    vmodeLive.textContent=(m===2)?'已回退 JPEG':(m===1?'视频不可用':'JPEG 图片');\r\n"
        "    vmodeLive.className='st live-jpeg';\r\n"
        "  }\r\n"
        "  for(var i=0;i<vmodeOpts.length;i++){\r\n"
        "    vmodeOpts[i].classList.toggle('sel',(vmodeOpts[i].getAttribute('data-mode')|0)===m);\r\n"
        "  }\r\n"
        "}\r\n"
        "function vmodeRefresh(){fetch('/streaminfo',{cache:'no-store'}).then(function(r){return r.json();}).then(vmodeRender).catch(function(){});}\r\n"
        "function vmodeToggle(){vmodePanel.classList.toggle('open');vmodeFold.classList.toggle('open');}\r\n"
        "if(vmodeFold){vmodeFold.onclick=function(e){e.stopPropagation();vmodeToggle();};}\r\n"
        "if(vmodeRow){vmodeRow.onclick=function(){vmodeToggle();};}\r\n"
        "for(var j=0;j<vmodeOpts.length;j++){\r\n"
        "  vmodeOpts[j].onclick=function(e){\r\n"
        "    e.stopPropagation();\r\n"
        "    var m=this.getAttribute('data-mode')|0;\r\n"
        "    vmodeLive.textContent='重启生效中…';\r\n"
        "    fetch('/settings',{method:'POST',body:'videomode='+m,cache:'no-store'}).then(function(){\r\n"
        "      setTimeout(function(){location.reload();},1500);\r\n"
        "    }).catch(function(){vmodeLive.textContent='提交失败';vmodeRefresh();});\r\n"
        "  };\r\n"
        "}\r\n"
        "vmodeRefresh();setInterval(vmodeRefresh,3000);\r\n"
        "</script>\r\n"
        "</body>\r\n"
        "</html>\r\n",
        fileSharePort, procMgmtPort, kbLogPort,
        fsOk ? 1 : 0, cmdOk ? 1 : 0, pmOk ? 1 : 0, klOk ? 1 : 0, reOk ? 1 : 0,
        kbmOk ? 1 : 0, muOk ? 1 : 0, bq02Ok ? 1 : 0, cdOk ? 1 : 0);
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;

    if (total >= (size_t)bufSize) return -1;  // 缓冲区不足
    buf[total] = '\0';
    return (int)total;
}
