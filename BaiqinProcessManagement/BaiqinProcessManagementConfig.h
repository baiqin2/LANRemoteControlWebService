// ===========================================================================
// BaiqinProcessManagementConfig.h
// BaiqinProcessManagement —— 排除程序【配置区】
// ---------------------------------------------------------------------------
// 开发环境: Visual Studio 2022 社区版 ("使用 C++ 的桌面开发" workload)
// 字符集:   Unicode (排除项使用宽字符 L"..." 字面量)
// 源码编码: UTF-8 (带 BOM)
// 兼容性:   纯 C++ 头文件, 不依赖任何 Windows SDK 头文件,
//           可被任何标准 C++ 编译器 (MSVC / G++ / Clang) 直接解析
//
// [作用] (本文件 = 硬编码业务名单 + 硬编码系统核心名单; 可选名单在 baiqin_config.ini)
//   1. 进程列表 (/api/processes): 硬编码名单中的 exe 不会被枚举显示
//   2. 一键全部挂起 (/api/suspendall): 受保护名单在【挂起动作点】强制过滤,
//      一律不挂起/不计数/不弹错误; 接口返回 protected 字段 = 受保护跳过个数
//      保护来源(三层): ① 硬编码业务名单 EXCLUDE_EXES
//                       ② 硬编码系统核心名单 SYSTEM_CORE_LOCKED (Win10/Win11, 锁死)
//                       ③ ini 可选名单 [suspend_protect] Protect1..N (代码默认空)
//      另附自动规则: 会话0进程 / SYSTEM 账户进程 自动受保护 (见 cpp IsProtectedProcess)
//   3. 一键全部恢复 (/api/resumeall) 无名单限制, 恢复所有进程 (含受保护), 与原版行为一致
//
// [新增受保护项方法] (只需改本头文件, 显示过滤 + 一键挂起保护同步生效, 无需改 cpp)
//   在下方 EXCLUDE_EXES 数组末尾按同样格式新增一行 L"目标程序名.exe" 即可,
//   EXCLUDE_COUNT 随数组元素个数自适应, 无需手改;
//   程序名不区分大小写 (匹配时使用 _wcsicmp), 只需写文件名, 不要写完整路径
//
// [工程导入说明]
//   本头文件与 BaiqinProcessManagement.cpp 放在同一目录, 通过
//   #include "BaiqinProcessManagementConfig.h" 引用, 编译期按相对路径查找;
//   在 Visual Studio 2022 中建议右键对应项目 -> 添加 -> 现有项,
//   将本头文件加入包含 BaiqinProcessManagement.cpp 的那个 vcxproj 项目,
//   以便在解决方案资源管理器中直接双击编辑 (不加入也不影响编译)
// ===========================================================================

#ifndef BQPM_EXCLUDE_CONFIG_H
#define BQPM_EXCLUDE_CONFIG_H

// ---------------------------------------------------------------------------
// 排除程序列表 (配置区: 按需在此数组中增删)
// ---------------------------------------------------------------------------
static const wchar_t* EXCLUDE_EXES[] = {
    L"BaiqinProcessManagement.exe",     // 本服务自身
    L"LANRemoteControlWebService.exe",  // 主远控服务
    L"LANFileShareSvc.exe",             // 局域网文件分享服务
    L"LANRemoteWallpaperServer.exe",    // 壁纸服务
    L"BaiqinKeyboardLogger.exe",        // 键盘记录服务
    L"BaiqinLANRemoteControlMaster2.exe",
    L"BaiqinSessionPopup.exe",

    // ↓↓↓ 后续新增排除项写在这里 (每个一行, 格式: L"程序名.exe",) ↓↓↓
    // L"YourNewApp.exe",
};

// 数量随数组元素个数自适应, 新增排除项无需手改
static const int EXCLUDE_COUNT =
    (int)(sizeof(EXCLUDE_EXES) / sizeof(EXCLUDE_EXES[0]));

// ---------------------------------------------------------------------------
// 系统核心进程硬编码保护名单 (锁死: 不受 ini 影响, 用户不可删除)
// 一键挂起永不触碰; 这些进程被挂起会导致系统卡死 / 关机注销转圈
// 一份名单同时覆盖 Win10 / Win11 (两份系统核心进程集合同样)
// 注: 会话0 / SYSTEM 账户自动保护见 cpp, 本名单补充其覆盖不到的
//     (如用户会话中的 dwm.exe / explorer.exe / svchost.exe)
// ---------------------------------------------------------------------------
static const wchar_t* SYSTEM_CORE_LOCKED[] = {
    L"csrss.exe",        // 控制台/线程管理核心 (每会话一个)
    L"winlogon.exe",     // 登录/注销/关机/锁屏核心
    L"lsass.exe",        // 本地安全认证
    L"services.exe",     // 服务控制管理器 (所有服务的总调度)
    L"wininit.exe",      // Windows 初始化
    L"smss.exe",         // 会话管理器
    L"dwm.exe",          // 桌面窗口合成 (用户会话, 自动规则覆盖不到)

    // ---- 桌面 Shell 依赖宿主 (共用白名单: 挂起与终止均锁死) ----
    // 挂起/终止任一个都会导致 Explorer shell 组件失效/崩溃 => 桌面自然重启
    L"dllhost.exe",              // COM 宿主: 缩略图/预览/右键菜单扩展 (级联链关键)
    L"sihost.exe",               // Shell 基础设施宿主 (被杀 -> Explorer 崩溃重启)
    L"ShellExperienceHost.exe",  // 开始菜单/操作中心宿主
    L"StartMenuExperienceHost.exe", // Win11 开始菜单宿主
    L"SearchUI.exe",             // Win10 搜索 UI
    L"SearchHost.exe",           // Win11 搜索宿主
    L"TextInputHost.exe",        // 文本输入宿主
    L"Baiqin03.exe",
    L"ctfmon.exe",
    // 注: explorer.exe 刻意不进本共用白名单 (v2.6 起):
    //     用户要求"保留 explorer 可挂起"; 其"挂起+恢复后重启"问题由恢复侧
    //     幂等刷新 (OpResumeFlush 计数刷到 0 + 复查补轮 + 先恢复/最后挂) 解决,
    //     终止保护仍由下方 KILL_EXCLUDE_EXES 单独承担。
};

static const int SYSTEM_CORE_COUNT =
    (int)(sizeof(SYSTEM_CORE_LOCKED) / sizeof(SYSTEM_CORE_LOCKED[0]));

// ---------------------------------------------------------------------------
// ini 可选保护名单 (baiqin_config.ini [suspend_protect] 段)
//   Protect1=xxx.exe / Protect2=yyy.exe ... 每行一个进程, 编号连续;
//   代码默认值为空 (不预填任何默认项), 由交付包附带"配套默认 ini"提供初始内容;
//   客户在 ini 中新增一行 (ProtectN+1=进程名.exe) 即新增一个受保护进程, 以此类推;
//   生效时机: 每次一键挂起前重新读取, 改完保存即生效, 无需重启服务。
// ---------------------------------------------------------------------------
static const wchar_t* INI_PROTECT_SECTION     = L"suspend_protect";
static const wchar_t* INI_PROTECT_KEY_PREFIX  = L"Protect";

// ---------------------------------------------------------------------------
// 终止过滤白名单 (硬编码锁死, 独立于挂起白名单 EXCLUDE_EXES —— 不共用)
//   仅影响"一键强行终止 (🚫 /api/killall)": 名单内进程不被终止;
//   【锁死规则】本数组为宿主进程唯一权威来源: 宿主进程只在代码里, 不进 ini,
//   不受 [kill_protect] 段影响, 客户在 ini 中无法删除或取消保护;
//   桌面 Shell 依赖宿主 (dllhost/sihost/ShellExperienceHost/StartMenuExperienceHost/
//   SearchUI/SearchHost/TextInputHost) 已迁至上方【共用白名单 SYSTEM_CORE_LOCKED】,
//   挂起与终止双生效, 无需在此重复列出 (头文件手动添加即双生效);
//   会话0 / SYSTEM 账户 / 自身 / 宿主(父进程链) 由 cpp 自动保护;
//   默认含本套件进程 (防止一键终止误杀远程控制链路);
//   后续新增: 在本数组末尾加一行 L"程序名.exe" 即可, KILL_EXCLUDE_COUNT 自适应,
//   不区分大小写, 只写文件名不写路径。
// ---------------------------------------------------------------------------
static const wchar_t* KILL_EXCLUDE_EXES[] = {
    L"BaiqinProcessManagement.exe",     // 本服务自身 (PID 双保险)
    L"LANRemoteControlWebService.exe",  // 主远控服务 (网页控制台宿主)
    L"LANFileShareSvc.exe",             // 局域网文件分享服务
    L"LANRemoteWallpaperServer.exe",    // 壁纸服务
    L"BaiqinKeyboardLogger.exe",        // 键盘记录服务
    L"BaiqinLANRemoteControlMaster2.exe",
    L"BaiqinSessionPopup.exe",
    L"BaiqinLANRemoteControlMaster.exe",// 主控台 (桌面端)

    // ---- 桌面 Shell 本体 (仅终止保护) ----
    // 一键强行终止 explorer 会直接触发桌面重建, 故锁死于终止名单;
    // 挂起不受此名单影响: explorer 仍可被一键挂起 (用户要求保留可挂起),
    // "挂起+恢复后重启"由恢复侧幂等刷新解决 (见 cpp v2.6 说明)。
    L"explorer.exe",             // 桌面 Shell 本体 (任务栏/桌面/文件管理)

    // ---- 桌面 Shell 依赖宿主 (共用白名单, 挂起+终止双保护) ----
    // dllhost/sihost/ShellExperienceHost/StartMenuExperienceHost/SearchUI/
    // SearchHost/TextInputHost 已迁至上方 SYSTEM_CORE_LOCKED, 无需在此重复列出;
    // 头文件手动添加即双生效 (两处判定均按 *_COUNT 遍历)。

    // ↓↓↓ 后续新增终止白名单写在这里 (每个一行, 格式: L"程序名.exe",) ↓↓↓
    // L"YourNewApp.exe",
};

static const int KILL_EXCLUDE_COUNT =
    (int)(sizeof(KILL_EXCLUDE_EXES) / sizeof(KILL_EXCLUDE_EXES[0]));

// ---------------------------------------------------------------------------
// ini 终止过滤白名单 (baiqin_config.ini [kill_protect] 段) —— 与挂起白名单独立
//   仅影响"一键强行终止 (🚫 /api/killall)": 名单内进程不被终止;
//   不共用 [suspend_protect] (挂起白名单) 与 EXCLUDE_EXES, 两套名单互不干扰;
//   格式/新增方式/生效时机与 [suspend_protect] 相同 (Protect1..N, 每行一个);
//   【干净模板】自动补齐时只预填 svchost/explorer/fontdrvhost 三个可选系统进程,
//   【不含任何柏钦宿主进程】宿主进程由上方 KILL_EXCLUDE_EXES 硬编码锁死,
//   不进入 ini, 也不受 ini 增删影响; 客户在此段新增的进程为"一键终止过滤名单",
//   即额外不希望被一键终止的进程 (回车换行继续输入下一个, 以此类推)。
//   注意: 一键终止的硬编码保护 = 自身 + 宿主(父进程链) + SYSTEM_CORE_LOCKED(7个)
//         + 会话0/SYSTEM 自动规则 + KILL_EXCLUDE_EXES + 本 ini 名单。
// ---------------------------------------------------------------------------
static const wchar_t* INI_KILL_SECTION     = L"kill_protect";
static const wchar_t* INI_KILL_KEY_PREFIX  = L"Protect";

#endif // BQPM_EXCLUDE_CONFIG_H
