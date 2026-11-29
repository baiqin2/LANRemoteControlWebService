// ============================================================================
// BaiqinMusicApi.h
// ----------------------------------------------------------------------------
// BaiqinMusic 动态链接库 (DLL) —— 对外导出接口声明
//
// 说明:
//   0) ★ 文件归属 (本文件导入到什么项目) ★
//      a) "BaiqinMusic" DLL 项目 (编译出 BaiqinMusic.dll):
//         需加入 BaiqinMusic.cpp + 本文件;
//      b) 宿主 exe 项目 (LANRemoteControlWebService.exe):
//         只需在源码内声明三个同签名函数指针, 本文件仅作接口文档;
//      c) 宿主调用方式: LoadLibraryW + GetProcAddress 显式加载 (无需 .lib),
//         DLL 缺失时 /Music 自动降级为兜底提示页, 不影响主服务。
//   1) 本 DLL 不监听任何端口; 子站 "http://电脑IP:7281/Music"
//      由宿主 exe (LANRemoteControlWebService) 分发, 以路径区分;
//   2) 功能: 读取 <宿主exe目录>\BaiqinMusic\ 下的 mp3 列表, 在宿主进程内
//      用 MCI mpegvideo (mciqtz32) 静默后台播放, 网页只做遥控台:
//      - 关闭网页/断网/换设备不影响远端继续出声;
//      - 音量默认调系统主音量 (IAudioEndpointVolume), 另可切"仅本曲"
//        (ISimpleAudioVolume), 全程不弹音量 OSD、不模拟按键;
//      - 全程无窗口、无托盘、无控制台、不抢前台窗口。
//   3) 依赖库: winmm / ole32 / uuid (均随 Windows 提供, 无第三方库)。
//   4) 编译: VS2022 x64/Win32 Release, 纯 Win32, 无 MFC/Qt;
//      ConfigurationType = DynamicLibrary, 导出靠 __declspec(dllexport)。
// ============================================================================

#ifndef BAIQIN_MUSIC_API_H
#define BAIQIN_MUSIC_API_H

#include <windows.h>

#if defined(BAIQIN_MUSIC_BUILD_DLL)
#define BQMS_API extern "C" __declspec(dllexport)
#else
#define BQMS_API extern "C" __declspec(dllimport)
#endif

#define BQMS_CALL WINAPI

#ifdef __cplusplus
extern "C" {
#endif

// 初始化: 记录宿主 exe 所在目录, 自动创建并扫描曲库目录, 起 250ms 监视线程。
// hostDirUtf16: 宿主 exe 所在目录 (以分隔符结尾亦可); 传 NULL 则自行取宿主进程 exe 目录。
// 返回: TRUE = 成功; FALSE = 初始化失败 (宿主会回滚并降级为兜底页)。
// 注意: 本函数内部会创建监视线程, 绝不能在 DllMain 里调用。
BQMS_API BOOL BQMS_CALL BaiqinMusic_Init(LPCWSTR hostDirUtf16);

// 生成 /Music 子站 HTML (UTF-8)
// siteNameUtf8: 站点显示名 (可为 NULL, 内部兜底);
// buf/bufSize: 输出缓冲区 (建议 262144 字节);
// 返回: >0 写入的字节数(不含结尾 \0); -1 = 缓冲区不足或参数非法。
// 可重入: 内部只使用局部 std::string, 无静态缓冲。
BQMS_API int BQMS_CALL BaiqinMusic_GetPage(const char* siteNameUtf8,
                                           char* buf, int bufSize);

// API 通道 (POST /Music/api, 表单编码 body, JSON 返回)
// action: list / state / play / toggle / pause / resume / stop / next / prev /
//         seek / volume / mute / mode / refresh / probe
// bodyUtf8: 请求体 (需自行 percent-decode, 已在内部完成);
// out/outSize: 输出缓冲区 (建议 524288 字节);
// 返回: >0 JSON 长度; -1 = 缓冲区不足或参数非法。
BQMS_API int BQMS_CALL BaiqinMusic_Api(const char* bodyUtf8,
                                       char* out, int outSize);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // BAIQIN_MUSIC_API_H
