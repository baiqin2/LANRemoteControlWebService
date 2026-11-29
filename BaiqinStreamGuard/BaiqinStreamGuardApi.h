// ============================================================================
// BaiqinStreamGuardApi.h
// ----------------------------------------------------------------------------
// BaiqinStreamGuard 动态链接库 (DLL) —— 对外导出接口声明
//
// 说明:
//   0) ★ 文件归属 (本文件导入到什么项目) ★
//      a) "BaiqinStreamGuard" DLL 项目 (编译出 BaiqinStreamGuard.dll):
//         需加入全部三个文件 —— 本文件 + BaiqinStreamGuard.cpp +
//         BaiqinStreamGuardConfig.h;
//      b) 宿主 exe 项目 (调用本 DLL 的任意 exe 项目):
//         只需导入本文件 (BaiqinStreamGuardApi.h), 用于获取接口声明;
//         切勿把 BaiqinStreamGuard.cpp / BaiqinStreamGuardConfig.h
//         加进 exe 项目, 否则会造成符号重复定义;
//      c) exe 项目调用方式二选一:
//         - 隐式链接: 链接 BaiqinStreamGuard.lib (MSVC 编译 DLL 时生成);
//         - 显式加载: LoadLibraryW + GetProcAddress (无需 .lib)。
//   1) 本 DLL 已移除端口监听功能, 不再独立提供任何 HTTP/Web 服务;
//   2) 本 DLL 供其他 exe / DLL 程序 (宿主) 加载调用, 通过下方导出接口交互;
//   3) 基础接口(版本查询/宿主进程检测/运行日志)与通用业务接口
//      (流服务启停/取帧/取音频/音频格式查询)均已实现:
//        - 投屏: GDI BitBlt 采集 + GDI+ JPEG 编码, 采集线程按
//          BaiqinStreamGuardConfig.h 中 ScreenCaptureIntervalMs 刷帧;
//        - 音频: WASAPI Loopback 采集系统回放音频, 统一重排为
//          16bit/单声道 PCM 环形缓冲 (参数见同配置文件);
//      供 BaiqinMacroRecord 子网站的屏幕渲染与音频传输调用;
//   4) 编译方式 (双兼容, 导出函数公开可查):
//      - MSVC (Visual Studio 2022 社区版):
//          新建"动态链接库(DLL)"项目, 加入 BaiqinStreamGuard.cpp /
//          BaiqinStreamGuardConfig.h / BaiqinStreamGuardApi.h /
//          BaiqinStreamGuard.def 四个文件 (.def 由链接器自动识别,
//          或手动: 项目属性->链接器->输入->模块定义文件),
//          直接编译即可 (依赖库由 #pragma comment 自动挂接);
//      - MinGW-w64 (g++):
//          g++ -shared -std=c++17 -O2 -Wall -Wextra
//              BaiqinStreamGuard.cpp BaiqinStreamGuard.def
//              -o BaiqinStreamGuard.dll -lgdiplus -lole32 -luuid
//      编译成品后可用 dumpbin /exports、objdump -p、Dependency
//      Walker 等工具直接查看全部公开导出接口 (含固定序号)。
//   5) 宿主 exe 调用方式:
//      - 隐式链接: 包含本头文件, 链接 BaiqinStreamGuard.lib (MSVC);
//      - 显式加载: LoadLibraryW + GetProcAddress 按下方函数名获取。
// ============================================================================

#ifndef BAIQIN_STREAM_GUARD_API_H
#define BAIQIN_STREAM_GUARD_API_H

// ---------------------------------------------------------------------------
// 导入/导出宏 (MSVC 与 MinGW-w64 双兼容)
// ---------------------------------------------------------------------------
#if defined(_WIN32)
#  if defined(BAIQIN_STREAM_GUARD_BUILD_DLL)
#    define BQSG_API __declspec(dllexport)   // 编译本 DLL 时: 导出
#  else
#    define BQSG_API __declspec(dllimport)   // 宿主 exe 使用时: 导入
#  endif
#else
#  define BQSG_API                            // 非 Windows 平台(便于静态分析)
#endif

// 调用约定: 统一使用 cdecl (MSVC 与 MinGW 默认一致, x86/x64 均无装饰差异)
#ifndef BQSG_CALL
#  define BQSG_CALL
#endif

// ---------------------------------------------------------------------------
// 通用返回码
// ---------------------------------------------------------------------------
typedef enum BqsgStatus {
    BQSG_OK                  =  0,   // 成功
    BQSG_ERR_NOT_IMPLEMENTED = -1,   // 接口尚未实现(留空待填)
    BQSG_ERR_INVALID_PARAM   = -2,   // 参数无效
    BQSG_ERR_FAILED          = -3    // 通用失败
} BqsgStatus;

#ifdef __cplusplus
extern "C" {
#endif

// ===========================================================================
// 一、基础信息接口 (已实现)
// ===========================================================================
// 返回 DLL 版本字符串(静态存储, 调用方无需释放)
BQSG_API const char* BQSG_CALL BqsgGetVersion(void);

// 检测宿主进程是否正在运行 (已实现, 按 BaiqinStreamGuardConfig.h 中
// HostProcessExeName 硬编码配置进行大小写不敏感匹配)
// 返回: 1 = 宿主在运行; 0 = 未运行
BQSG_API int BQSG_CALL BqsgIsHostProcessRunning(void);

// 追加一行 UTF-8 文本到运行日志 (已实现, 日志位于 DLL 所在目录)
// 返回: 1 = 写入成功; 0 = 写入失败
BQSG_API int BQSG_CALL BqsgWriteLog(const char* utf8Line);

// ===========================================================================
// 二、通用业务接口 (本版本起全部实现)
// ===========================================================================
// 启动流服务(投屏 + 音频同时启动)
// 返回: BQSG_OK / BQSG_ERR_FAILED
BQSG_API int BQSG_CALL BqsgStart(void);

// 停止流服务并释放采集线程 (GDI+ 会话保留, 便于快速重启)
BQSG_API void BQSG_CALL BqsgStop(void);

// 查询流服务运行状态
// 返回: 1 = 投屏或音频至少一项在运行; 0 = 全部停止
BQSG_API int BQSG_CALL BqsgIsRunning(void);

// 启动屏幕 MJPEG 投屏采集 (GDI BitBlt + GDI+ JPEG 编码线程)
// 返回: BQSG_OK / BQSG_ERR_FAILED
BQSG_API int BQSG_CALL BqsgStartScreenStream(void);

// 停止屏幕投屏采集
BQSG_API void BQSG_CALL BqsgStopScreenStream(void);

// 获取最近一帧 JPEG 图像(二进制数据)
//   - buf 传 NULL 时仅通过 *outSize 返回当前帧大小 (探测缓冲);
//   - buf 非空且 bufSize 足够: 拷贝帧数据, *outSize=帧大小, 返回 BQSG_OK;
//   - bufSize 不足: *outSize=所需大小, 返回 BQSG_ERR_INVALID_PARAM;
//   - 尚无帧: *outSize=0, 返回 BQSG_ERR_FAILED。
BQSG_API int BQSG_CALL BqsgGetScreenJpegFrame(unsigned char* buf,
                                              unsigned int bufSize,
                                              unsigned int* outSize);

// 启动 WASAPI Loopback 音频采集 (监听默认输出设备)
// 返回: BQSG_OK / BQSG_ERR_FAILED
BQSG_API int BQSG_CALL BqsgStartAudioCapture(void);

// 停止音频采集
BQSG_API void BQSG_CALL BqsgStopAudioCapture(void);

// 查询音频格式 (采集就绪后返回实际采样率; 统一输出 16bit/单声道)
// 任一指针可传 NULL 忽略; 返回: BQSG_OK / BQSG_ERR_FAILED(未就绪)
// 序号: .def @13
BQSG_API int BQSG_CALL BqsgGetAudioFormat(int* outSampleRate,
                                          int* outChannels,
                                          int* outBitsPerSample);

// 读取一段已采集的 16bit 单声道 PCM 音频数据
//   - buf 传 NULL 时仅通过 *outSize 返回当前可读数据量 (探测);
//   - 攒包策略: 可读数据 < AudioMinSend 时最多等待 AudioForceFlushMs;
//   - 无更多数据: *outSize=0, 返回 BQSG_OK (宿主可稍后再读)。
BQSG_API int BQSG_CALL BqsgReadAudioPcm(unsigned char* buf,
                                        unsigned int bufSize,
                                        unsigned int* outSize);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // BAIQIN_STREAM_GUARD_API_H
