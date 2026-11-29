// ============================================================================
// Baiqin05.h
// ----------------------------------------------------------------------------
// Baiqin05 动态链接库 (DLL) —— H.264 视频采集/编码/fMP4 分片对外接口声明
//
// 说明:
//   1) 编译本 DLL 时在 Baiqin05.cpp 顶部定义 BAIQIN05_BUILD_DLL, 接口变为
//      __declspec(dllexport); 宿主侧不定义该宏, 默认为 dllimport。
//   2) 主服务 (LANRemoteControlWebService.exe) 采用 LoadLibraryW +
//      GetProcAddress 显式加载, 不链接生成的 .lib; 本头文件仅供接口对齐参考。
//   3) 调用约定统一 WINAPI (x64 下与 cdecl 一致, x86 下为 stdcall)。
//
// 错误码约定: 0=OK, -1=未实现/不可用, -2=参数无效, -3=通用失败。
// ============================================================================

#ifndef BAIQIN05_H
#define BAIQIN05_H

#if defined(_WIN32)
#  if defined(BAIQIN05_BUILD_DLL)
#    define BQ05_API __declspec(dllexport)
#  else
#    define BQ05_API __declspec(dllimport)
#  endif
#else
#  define BQ05_API
#endif

// 错误码
#define BQ05_OK              0
#define BQ05_ERR_UNAVAILABLE (-1)
#define BQ05_ERR_PARAM       (-2)
#define BQ05_ERR_FAILED      (-3)

#ifdef __cplusplus
extern "C" {
#endif

// 返回 DLL 版本字符串 (静态存储, 调用方不释放)
BQ05_API const char* WINAPI Baiqin05_GetVersion(void);

// 初始化 MF/日志/默认参数; cfgDir 为 ini 所在目录 (可为 NULL)
// 返回: BQ05_OK / BQ05_ERR_FAILED
BQ05_API int WINAPI Baiqin05_Init(LPCWSTR cfgDir);

// 启动采集+编码线程; 参数非法/编码器缺失返回错误码
BQ05_API int WINAPI Baiqin05_StartVideo(int width, int height, int fps, int bitrateKbps);

// 停止编码线程, 释放编码器 (会话资源保留便于快速重启)
BQ05_API void WINAPI Baiqin05_StopVideo(void);

// 1=视频通道在运行; 0=未运行
BQ05_API int WINAPI Baiqin05_IsRunning(void);

// 拉取一个 fMP4 分片; buf=NULL 仅探测大小; 首片为初始化段 (init segment)
// outSize: 输出字节数; outIsKeyFrame: 1=关键帧/初始化段, 0=普通分片
BQ05_API int WINAPI Baiqin05_ReadChunk(unsigned char* buf, int bufSize,
                                        int* outSize, int* outIsKeyFrame);

// 拉取常驻初始化段 (ftyp+moov, 含 SPS/PPS); 每个新连接先于媒体分片调用;
// buf=NULL 仅探测大小; 尚无编码器/编码参数时 *outSize=0。
BQ05_API int WINAPI Baiqin05_ReadInitSegment(unsigned char* buf, int bufSize, int* outSize);

// 设定关键帧间隔(秒); 越界回退默认 2; 运行前/运行期均可调用。
BQ05_API int WINAPI Baiqin05_SetKeyFrameInterval(int seconds);

// 镜中镜遮罩: 开关 / 遮罩色 / 追加自身客户端窗口矩形 / 清空矩形 (采集层填充)
BQ05_API void WINAPI Baiqin05_SetMirrorEnabled(int enable);
BQ05_API void WINAPI Baiqin05_SetMirrorColor(int r, int g, int b);
BQ05_API void WINAPI Baiqin05_AddMirrorRect(int x, int y, int w, int h);
BQ05_API void WINAPI Baiqin05_ClearMirrorRects(void);

// 返回 MSE 可用 MIME (如 video/mp4; codecs="avc1.42E01E")
BQ05_API const char* WINAPI Baiqin05_GetMimeType(void);

// 回报当前编码分辨率 (供前端坐标换算对齐 /info)
BQ05_API int WINAPI Baiqin05_GetVideoSize(int* outW, int* outH);

// 设定自适应帧率上下限; 运行前/运行期均可调用, 越界回退默认
BQ05_API int WINAPI Baiqin05_SetFpsRange(int minFps, int maxFps);

// 调整目标码率 kbps; 编码器支持热更新时生效, 否则下一关键帧生效
BQ05_API int WINAPI Baiqin05_SetBitrate(int bitrateKbps);

// 强制下一帧为关键帧 (新客户端接入/断流恢复/混合模式刷新时调用)
BQ05_API void WINAPI Baiqin05_RequestKeyFrame(void);

// 实时统计: 当前帧率/待发分片数/单帧编码耗时(ms)/累计关键帧; 指针可为 NULL
BQ05_API int WINAPI Baiqin05_GetStats(int* outFps, int* outQueueDepth,
                                       int* outEncodeMs, int* outKeyFrames);

// 释放全部资源; 主服务退出时调用
BQ05_API void WINAPI Baiqin05_Release(void);

#ifdef __cplusplus
}
#endif

#endif // BAIQIN05_H
