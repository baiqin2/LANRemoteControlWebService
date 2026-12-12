// ============================================================================
// Baiqin06.h
// ----------------------------------------------------------------------------
// Baiqin06 动态链接库 (DLL) —— 局域网发现广播组件对外接口声明
//
// 说明:
//   1) 编译本 DLL 时在 Baiqin06.cpp 顶部定义 BAIQIN06_BUILD_DLL, 接口变为
//      __declspec(dllexport); 宿主侧不定义该宏, 默认为 dllimport。
//   2) 主服务 (LANRemoteControlWebService.exe) 采用 LoadLibraryW +
//      GetProcAddress 显式加载, 不链接生成的 .lib; 本头文件仅供接口对齐参考。
//   3) 调用约定统一 WINAPI (x64 下与 cdecl 一致, x86 下为 stdcall)。
//
// 职责:
//   - 在固定 UDP 发现端口(7290)监听客户端探测包;
//   - 收到探测后单播应答: BAIQIN_RC_REPLY|<主机名>|<主远控TCP端口>;
//   - 可选周期 Beacon 广播, 供被动扫描的客户端发现。
//
// 错误码约定: 0=OK, -1=未实现/不可用, -2=参数无效, -3=通用失败。
// ============================================================================

#ifndef BAIQIN06_H
#define BAIQIN06_H

#if defined(_WIN32)
#  if defined(BAIQIN06_BUILD_DLL)
#    define BQ06_API __declspec(dllexport)
#  else
#    define BQ06_API __declspec(dllimport)
#  endif
#else
#  define BQ06_API
#endif

// 错误码
#define BQ06_OK              0
#define BQ06_ERR_UNAVAILABLE (-1)
#define BQ06_ERR_PARAM       (-2)
#define BQ06_ERR_FAILED      (-3)

// 固定 UDP 发现端口 (客户端与本组件共用, 不得与主远控 7281 等业务端口冲突)
#define BQ06_DISCOVERY_PORT 7290

#ifdef __cplusplus
extern "C" {
#endif

// 返回 DLL 版本字符串 (静态存储, 调用方不释放)
BQ06_API const char* WINAPI Baiqin06_GetVersion(void);

// 初始化: cfgDir 为配置基准目录 (可为 NULL, 本组件不读写配置文件)
// 返回: 成功 TRUE, 失败 FALSE (宿主 BOOL 约定, 非零判定成功)
BQ06_API BOOL WINAPI Baiqin06_Init(LPCWSTR cfgDir);

// 开启广播应答线程, 对外通告主远控 TCP 端口; 重复调用安全
// tcpPort: 主服务监听的 TCP 端口 (如 7281)
// 返回: 成功 TRUE, 失败 FALSE
BQ06_API BOOL WINAPI Baiqin06_StartAnnounce(int tcpPort);

// 停止广播应答线程, 关闭监听套接字 (资源保留便于快速重启)
BQ06_API void WINAPI Baiqin06_StopAnnounce(void);

// 释放全部资源 (WSA 清理等); 主服务退出时调用
BQ06_API void WINAPI Baiqin06_Release(void);

#ifdef __cplusplus
}
#endif

#endif // BAIQIN06_H
