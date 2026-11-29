// ============================================================================
// BaiqinStreamGuardConfig.h
// ----------------------------------------------------------------------------
// BaiqinStreamGuard 投屏+音频流 动态链接库 (DLL) —— 硬编码配置区(头文件)
//
// ★ 文件归属:
//   - 本文件只导入到 "BaiqinStreamGuard" DLL 项目
//     (与 BaiqinStreamGuard.cpp / BaiqinStreamGuardApi.h 一起编译 DLL);
//   - 宿主 exe 项目 (调用 DLL 的程序) 不要包含本文件,
//     exe 侧只需 BaiqinStreamGuardApi.h。
//
// 说明:
//   1) 本文件为纯硬编码配置区, 不使用任何外部 ini 配置文件;
//   2) 全部可调参数集中在此处, 修改后重新编译 DLL 即可生效;
//   3) 本版本已移除端口监听功能, 不再包含任何网络监听相关配置;
//   4) 本 DLL 供其他 exe 程序 (宿主) 加载调用, 纯后台无窗口、无弹窗;
//   5) 宿主进程检测配置保留: 宿主 exe 可通过导出接口
//      BqsgIsHostProcessRunning() 按需完成监护逻辑 (详见
//      BaiqinStreamGuardApi.h)。
// ============================================================================

#ifndef BAIQIN_STREAM_GUARD_CONFIG_H
#define BAIQIN_STREAM_GUARD_CONFIG_H

#include <cstddef>   // size_t

namespace BaiqinStreamGuardConfig {

// ===========================================================================
// 一、宿主进程检测配置
// ===========================================================================
// 宿主进程完整 exe 文件名(带 .exe 后缀, 匹配大小写不敏感)。
// 宿主 exe 可调用 BqsgIsHostProcessRunning() 检测该进程是否存在。
static const wchar_t* const HostProcessExeName = L"LANRemoteControlWebService.exe";

// 宿主进程轮询间隔(毫秒): 3.74 秒 = 3740ms (任务规格固定值, 勿随意修改)
static const unsigned int HostPollIntervalMs = 3740u;

// 启动时对宿主进程的额外等待时间(毫秒)。
// 0 = 检测瞬间只查一次; 若希望等待宿主稍后启动, 可改为如 15000 (15秒)。
static const unsigned int HostStartupWaitMs = 0u;

// ===========================================================================
// 二、屏幕 MJPEG 投屏配置 (BqsgStartScreenStream/BqsgGetScreenJpegFrame 使用)
// ===========================================================================
// JPEG 编码质量(1~100, 数值越大越清晰、体积越大)
static const int JpegQuality = 19;

// 截屏帧间隔(毫秒), 45ms ≈ 22fps 上限
static const int FrameIntervalMs = 45;

// 单帧 JPEG 大小上限(字节): 超过该值的帧直接丢弃并记日志,
// 防止异常分辨率下编码出超大帧拖垮读取端
static const unsigned int ScreenMaxFrameBytes = 4u * 1024u * 1024u;

// ===========================================================================
// 三、WASAPI Loopback 音频采集配置 (BqsgStartAudioCapture/BqsgReadAudioPcm 使用)
// ===========================================================================
// 音频环形缓冲容量(字节)。48kHz/16bit/单声道 ≈ 12.5 秒数据量
static const size_t AudioRingCapacity = (size_t)1200000;

// 攒够该字节数才发送一次(减少小包), 否则按 ForceFlush 超时强制冲刷
static const size_t AudioMinSend = (size_t)2048;

// 强制冲刷间隔(毫秒): 不足 MinSend 也按时输出, 保证低延迟
static const int AudioForceFlushMs = 20;

// 无新音频数据时的等待间隔(毫秒), 条件变量唤醒, 几乎不耗 CPU
static const int AudioWaitMs = 15;

// ===========================================================================
// 四、内部标识配置
// ===========================================================================
// 运行日志文件名(写入 DLL 所在目录)
static const wchar_t* const LogFileName = L"BaiqinStreamGuard.log";

} // namespace BaiqinStreamGuardConfig

#endif // BAIQIN_STREAM_GUARD_CONFIG_H
