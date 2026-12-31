// ============================================================================
// BaiqinCountdownExecutionCommand.h
// ----------------------------------------------------------------------------
// 倒计时执行脚本子站 DLL —— 对外导出接口声明
//
// 归属:
//   a) "BaiqinCountdownExecutionCommand" DLL 工程 (编译出 .dll):
//      加入 BaiqinCountdownExecutionCommand.cpp + 两个 HTML cpp + .def + .rc;
//   b) 宿主 exe (LANRemoteControlWebService.exe):
//      LoadLibraryW + GetProcAddress 显式加载 (无需 .lib);
//      DLL 缺失时 /CountdownExecutionCommand 自动降级兜底提示页, 不影响主服务。
//
// 功能:
//   - 不监听端口, 子站路径 /CountdownExecutionCommand 由主服务按路径分发,
//     复用主服务 7281 端口, 不开放新端口;
//   - 脚本目录固定为宿主 exe 同级 BaiqinCountdownExecutionCommand\,
//     仅枚举 .bat/.cmd/.vbs/.ps1 四类脚本, 不接任意路径、不接外部上传;
//   - 相对时长倒计时(秒), 可暂停/继续/取消; 到点静默执行一次, 规则自动清理;
//   - 配置存 BaiqinCountdownTemp.ini: Script / Status / RemainSeconds;
//     进行中不持续写盘, 仅暂停/结束/停止时落盘或清理;
//   - 只记录"是否已执行", 不解析脚本退出码、不判断脚本内部成败。
// ============================================================================

#ifndef BAIQIN_COUNTDOWN_EXECUTION_COMMAND_H
#define BAIQIN_COUNTDOWN_EXECUTION_COMMAND_H

#include <windows.h>

#if defined(BAIQIN_COUNTDOWN_BUILD_DLL)
#define BQC_API extern "C" __declspec(dllexport)
#else
#define BQC_API extern "C" __declspec(dllimport)
#endif

#define BQC_CALL WINAPI

#ifdef __cplusplus
extern "C" {
#endif

// 初始化: 记录配置基目录, 读取并发槽位上限(CountdownMaxTasks, 默认 3)与 ini,
// 恢复上次未收尾的任务(进行中/暂停态按剩余秒以暂停态续跑, 排队态保持排队)。
// hostDirUtf16 可传 NULL (DLL 自行取宿主进程 exe 目录)。返回 TRUE = 成功。
BQC_API BOOL BQC_CALL BaiqinCountdown_Init(LPCWSTR hostDirUtf16);

// 生成 PC 端子站 HTML (UTF-8)。siteNameUtf8 可传 "BaiqinCountdownExecutionCommand"。
// 返回: >=0 HTML 长度; -1 = 缓冲区不足。
BQC_API int BQC_CALL BaiqinCountdown_GetPcPage(const char* siteNameUtf8,
                                               char* buf, int bufSize);

// 生成移动端子站 HTML (UTF-8)。返回: >=0 HTML 长度; -1 = 缓冲区不足。
BQC_API int BQC_CALL BaiqinCountdown_GetMobilePage(const char* siteNameUtf8,
                                                   char* buf, int bufSize);

// API 通道 (POST /CountdownExecutionCommand/api, 表单编码 body, JSON 返回)。
// action: status / start / pause / resume / stop / runNow。
// 多任务: 各脚本条目独立并发, 槽位上限内直接运行, 超出 FIFO 排队; 暂停不占槽,
// 恢复排队尾不插队; runNow 为手动一次性调起, 不起任务、不排队、不占槽。
// 返回: >=0 JSON 长度; -1 = 缓冲区不足; 0 = 参数为空。
BQC_API int BQC_CALL BaiqinCountdown_Api(const char* bodyUtf8,
                                         char* out, int outSize);

// 轻量挂起(供宿主"只关网页、进程不退"场景调用): 若处于进行中则置暂停态并把
// 剩余秒落盘 ini; 已暂停/空闲则幂等不动。不回收后台线程、不等脚本进程, 程序继续
// 存活, 重新开网页后仍由页面手动点继续续跑。
BQC_API void BQC_CALL BaiqinCountdown_PausePersist(void);

// 宿主优雅退出回调: 暂停当前倒计时并落盘 ini, 等待已调起的脚本进程收尾
// (带超时), 回收线程/句柄。异常关闭(崩溃/强杀/断电)不保证落盘。
BQC_API void BQC_CALL BaiqinCountdown_Shutdown(void);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // BAIQIN_COUNTDOWN_EXECUTION_COMMAND_H
