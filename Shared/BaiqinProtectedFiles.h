#pragma once
//=====================================================================
// 删除过滤名单 —— 唯一配置区（单一数据源）
//---------------------------------------------------------------------
// 本文件被以下 4 个项目共同包含，保证"改一处、四处一致"：
//   FileApi.dll           —— 真正执行删除判定（唯一的强制拦截点）
//   LANFileShareSvc.exe   —— /api/protect/list 自检路由（比对宿主与 DLL 名单）
//   WebRender.dll         —— 文件管理页：名单查看弹层 + 客户端预拦截
//   BaiqinUploadqueue.dll —— 上传队列页：名单查看弹层
//
// 【修改方式】在下面数组里一行一个"纯文件名"增删 -> 保存 -> 重新编译
//   ① 必须重编 FileApi.dll（Release|x64）—— 真正执行删除判定的地方，不改它等于没改；
//   ② 建议同时重编 LANFileShareSvc.exe —— 它只影响 /api/protect/list 的"名单一致"提示；
//      只重编 DLL 也能正常拦截，但自检会显示"不一致"（属预期现象，不是拦截失效）；
//   ③ WebRender.dll / BaiqinUploadqueue.dll 无需重编 —— 页面上那份名单是运行时向
//      /api/protect/list 拉取的，弹层展示与删除预拦截会自动跟着新名单走；
//   ④ 重编完重启 LANFileShareSvc（DLL 只在服务启动时 LoadLibrary 一次，覆盖文件不热更新）。
//   改完可在浏览器打开  /api/protect/list  核对"当前真正生效的名单"。
//
// 【拦截规则】
//   单文件删除 🗑️ : 文件名命中 -> 直接拒绝，返回 {"ok":false,"protected":true}
//   文件夹删除 🗑️ : 目录树内命中的文件 -> 跳过不删，其余文件照常删除，返回 blocked 计数
//   一键清空   🚯 : 同上，命中文件跳过，其余照常删除，返回 blocked 计数
//   程序内部临时文件清理（上传分片、安装包、临时 ini）不走本名单，不受影响
//
// 【匹配规则】只比较【文件名】本身，不含路径，大小写不敏感
//   C:\a\Baiqin01.exe 与 d:\b\baiqin01.EXE 视为同一项
//   ⚠ 写成路径 / 通配符 / 目录名（如 C:\x\a.exe、*.dll、bin）永不命中，
//     而且不会报任何错误 —— 属于静默失效，请务必只写纯文件名。
//
// 【版本】V2.39 交付清单 23 个 EXE/DLL（2026-11-16 清单）
//         + 运行期配置与图标 5 项，合计 28 项
//=====================================================================
static const wchar_t* const BAIQIN_PROTECTED_FILE_NAMES[] = {
    // ---- 可执行文件 EXE（11 项）----
    L"Baiqin01.exe",
    L"BaiqinDynamicImageLibrary.exe",
    L"BaiqinKeyboardLogger.exe",
    L"BaiqinLANRemoteControlMaster.exe",
    L"BaiqinLANRemoteControlMaster2.exe",
    L"BaiqinProcessManagement.exe",
    L"BaiqinSessionPopup.exe",
    L"BaiqinSessionPopup2.exe",
    L"LANFileShareSvc.exe",
    L"LANRemoteControlWebService.exe",
    L"LANRemoteWallpaperServer.exe",
    // ---- 动态链接库 DLL（12 项）----
    L"BaiqinLANCommand.dll",
    L"BaiqinLANSubProcessLauncher.dll",
    L"BaiqinMacroRecord.dll",
    L"BaiqinMenuNavLoader.dll",
    L"BaiqinMusic.dll",
    L"BaiqinRegeditPage.dll",
    L"BaiqinStreamGuard.dll",
    L"BaiqinUploadqueue.dll",
    L"FileApi.dll",
    L"ProcessKillHelper.dll",
    L"RunExeHelper.dll",
    L"WebRender.dll",
    // ---- 运行期配置与图标（5 项，删掉会丢配置/丢图标）----
    L"baiqin_config.ini",
    L"BaiqinSessionPopupConfig.ini",
    L"configB.ini",
    L"setting.ini",
    L"k01.ico",
    L"Baiqin02.dll",
    L"Baiqin03.exe",
    L"Uninstaller.exe",
    L"PostInstall.exe",
    L"Baiqin05.dll",
    L"Baiqin06.dll",
    L"BaiqinCountdownExecutionCommand.dll",
    L"BaiqinAboutLanRcWebSvc.exe",
};

// 名单项数（新增/删除行后自动同步，无需手工改数字）
static const int BAIQIN_PROTECTED_COUNT =
    (int)(sizeof(BAIQIN_PROTECTED_FILE_NAMES) / sizeof(BAIQIN_PROTECTED_FILE_NAMES[0]));

//=====================================================================
// 名单指纹（32bit FNV-1a，按"小写文件名 + '|'"顺序累加）
// 用途：宿主 exe 与 FileApi.dll 各自编译进一份同样的名单，
//       运行时比对指纹即可判定"客户改完重编译后，DLL 到底换没换"。
//=====================================================================
inline unsigned int BqProtectListHash(void) {
    unsigned int h = 2166136261u;
    for (int i = 0; i < BAIQIN_PROTECTED_COUNT; ++i) {
        const wchar_t* p = BAIQIN_PROTECTED_FILE_NAMES[i];
        for (; p && *p; ++p) {
            wchar_t c = (*p >= L'A' && *p <= L'Z') ? (wchar_t)(*p + 32) : *p;
            h ^= (unsigned int)(c & 0xFFu);
            h *= 16777619u;
        }
        h ^= 0x7Cu;         // '|'
        h *= 16777619u;
    }
    return h;
}
