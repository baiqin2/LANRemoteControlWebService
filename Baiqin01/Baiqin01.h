// ============================================================================
// Baiqin01.h — 受保护文件清单（唯一配置区，单一数据源）
// ----------------------------------------------------------------------------
// 本清单被以下两端共同包含，保证"改一处、两端一致"：
//   Baiqin01.exe   —— 补防火墙规则后，给清单文件叠加 系统+隐藏 (+s +h) 属性
//   Master(GUI)    —— 圆形清理按钮同时移除清单文件的 系统+隐藏 (-s -h) 属性
//
// 【修改方式】在下面数组里一行一个"纯文件名"增删 -> 保存 -> 重新编译两端
//   ① 只写文件名，不含路径、不含通配符；文件名大小写不敏感匹配
//   ② 已带系统/隐藏属性的文件自动跳过，重复执行不会重复叠加
//   ③ 不在本目录 / 不存在的文件自动跳过，不报错
//
// 【属性口径】
//   加属性：保留文件原有其他属性（只读、归档等），仅叠加 SYSTEM|HIDDEN
//   清属性：仅移除 SYSTEM|HIDDEN，保留只读等其余属性
// 文件编码: UTF-8 with BOM
// ============================================================================
#pragma once

static const wchar_t* const BQ_PROTECTED_ATTR_FILES[] =
{
    L"Baiqin01.exe",
    L"Baiqin02.dll",
    L"Baiqin03.exe",
    L"Baiqin05.dll",
    L"Baiqin06.dll",
    L"BaiqinDynamicImageLibrary.exe",
    L"BaiqinKeyboardLogger.exe",
    L"BaiqinLANCommand.dll",
    L"BaiqinLANRemoteControlMaster.exe",
    L"BaiqinLANRemoteControlMaster2.exe",
    L"BaiqinLANSubProcessLauncher.dll",
    L"BaiqinMacroRecord.dll",
    L"BaiqinMenuNavLoader.dll",
    L"BaiqinMusic.dll",
    L"BaiqinProcessManagement.exe",
    L"BaiqinRegeditPage.dll",
    L"BaiqinSessionPopup.exe",
    L"BaiqinSessionPopup2.exe",
    L"BaiqinStreamGuard.dll",
    L"BaiqinUploadqueue.dll",
    L"FileApi.dll",
    L"LANFileShareSvc.exe",
    L"LANRemoteControlWebService.exe",
    L"LANRemoteWallpaperServer.exe",
    L"ProcessKillHelper.dll",
    L"RunExeHelper.dll",
    L"WebRender.dll",
    L"BaiqinUninstaller.exe",
    L"BaiqinCountdownExecutionCommand.dll",
    L"BaiqinAboutLanRcWebSvc.exe",
};

// 清单项数（增删行后自动同步，无需手工改数字）
static const int BQ_PROTECTED_ATTR_FILE_COUNT =
    (int)(sizeof(BQ_PROTECTED_ATTR_FILES) / sizeof(BQ_PROTECTED_ATTR_FILES[0]));