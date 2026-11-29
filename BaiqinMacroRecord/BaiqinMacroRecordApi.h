// ============================================================================
// BaiqinMacroRecordApi.h
// ----------------------------------------------------------------------------
// BaiqinMacroRecord 动态链接库 (DLL) —— 对外导出接口声明
//
// 说明:
//   0) ★ 文件归属 (本文件导入到什么项目) ★
//      a) "BaiqinMacroRecord" DLL 项目 (编译出 BaiqinMacroRecord.dll):
//         需加入 BaiqinMacroRecord.cpp + BaiqinMacroRecord.def
//         (本文件可选用作接口文档);
//      b) 宿主 exe 项目 (LANRemoteControlWebService.exe):
//         只需导入本文件获取接口声明, 或在源码内自行声明函数指针;
//      c) 宿主调用方式: LoadLibraryW + GetProcAddress 显式加载 (无需 .lib),
//         DLL 缺失时 /BaiqinMacroRecord 自动降级为兜底提示页, 不影响主服务。
//   1) 本 DLL 不监听任何端口; 子网站 "http://电脑IP:7281/BaiqinMacroRecord"
//      由宿主 exe (LANRemoteControlWebService) 分发, 以路径区分;
//   2) 功能: 键鼠宏 录制(🔴) / 停止录制(⬛) / 回放(▶️) / 停止回放(⏹️);
//      - 录制: WH_MOUSE_LL + WH_KEYBOARD_LL 低级钩子, 事件边录边写盘,
//        不在内存积压; 带状态判定规则 (重复移动节流/队列溢出丢弃计数/
//        写盘失败自动停录);
//      - 状态驻留宿主进程 DLL 全局区并落盘 state 文件, 网页刷新不影响
//        录制/回放状态;
//      - 存储 (v1.2): 默认保存到宿主 exe 目录 BaiqinMacroRecord\,
//        录制完毕后自动备份一份 .bqm 到 U 盘 (X:\BaiqinMacroRecord\),
//        U 盘不在位/复制失败则跳过, 不影响主流程; exe 目录不可写时
//        自动回退 %APPDATA%\BaiqinMacroRecord\;
//      - 屏幕渲染与音频传输: 内部加载 BaiqinStreamGuard.dll
//        (BqsgStartScreenStream/BqsgGetScreenJpegFrame/BqsgStartAudioCapture/
//         BqsgReadAudioPcm/BqsgGetAudioFormat)。
//   3) 编译方式 (双兼容):
//      - MSVC (Visual Studio 2022 社区版): 新建"动态链接库(DLL)"项目,
//        加入 BaiqinMacroRecord.cpp / BaiqinMacroRecord.def 直接编译;
//      - MinGW-w64 (g++):
//          g++ -shared -std=c++17 -O2 -Wall -Wextra
//              BaiqinMacroRecord.cpp BaiqinMacroRecord.def
//              -o BaiqinMacroRecord.dll
// ============================================================================

#ifndef BAIQIN_MACRO_RECORD_API_H
#define BAIQIN_MACRO_RECORD_API_H

#include <windows.h>

#if defined(BAIQIN_MACRO_RECORD_BUILD_DLL)
#define BQMR_API extern "C" __declspec(dllexport)
#else
#define BQMR_API extern "C" __declspec(dllimport)
#endif

#define BQMR_CALL WINAPI

#ifdef __cplusplus
extern "C" {
#endif

// 初始化 (可选调用): 记录宿主 exe 所在目录, 读取并修复状态文件
// (宿主进程重启后若状态文件残留 REC/PB 视为异常中断, 自动复位 IDLE)。
// hostDirUtf16 可传 NULL (DLL 将自行取宿主进程 exe 目录)。
// 返回: TRUE = 成功
BQMR_API BOOL BQMR_CALL BaiqinMacroRecord_Init(LPCWSTR hostDirUtf16);

// 生成 /BaiqinMacroRecord 子网站 HTML (UTF-8)
// siteNameUtf8: 站点显示名 (可传 "BaiqinMacroRecord");
// 返回: >=0 HTML 长度; -1 = 缓冲区不足
BQMR_API int BQMR_CALL BaiqinMacroRecord_GetPage(const char* siteNameUtf8,
                                                 char* buf, int bufSize);

// API 通道 (POST /BaiqinMacroRecord/api, 表单编码 body, JSON 返回)
// action: status / start / stop / play(file=xx.bqm) / stoppb /
//         streamon / files
// 返回: >=0 JSON 长度; -1 = 缓冲区不足; 0 = 参数为空
BQMR_API int BQMR_CALL BaiqinMacroRecord_Api(const char* bodyUtf8,
                                             char* out, int outSize);

// 获取最近一帧屏幕 JPEG (二进制, 来自 BaiqinStreamGuard.dll)
// 返回: >0 实际字节数; 0 = 暂无帧; -(所需缓冲大小) = bufSize 不足
BQMR_API int BQMR_CALL BaiqinMacroRecord_GetFrame(unsigned char* buf, int bufSize);

// 读取一段 16bit 单声道 PCM 音频 (来自 BaiqinStreamGuard.dll Loopback)
// 返回: >=0 实际字节数; -(所需格式未就绪) = 采集未启动
BQMR_API int BQMR_CALL BaiqinMacroRecord_GetAudio(unsigned char* buf, int bufSize);

// 查询音频采样率 (0 = 未就绪; 供网页端 WebAudio 播放)
BQMR_API int BQMR_CALL BaiqinMacroRecord_GetAudioSampleRate(void);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // BAIQIN_MACRO_RECORD_API_H
