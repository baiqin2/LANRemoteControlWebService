// ============================================================================
// BqmsFFSource.h
// ----------------------------------------------------------------------------
// FFmpeg 解码源 + 联网获取（与 Media Foundation 并联，二选一）
//
// 设计约束：
//   1. 解码源必须"非阻塞 Read"：上层 BqmsRenderFillLocked 持有全局锁调用 Read，
//      一旦在这里等数据，/Music 的所有接口(状态/进度/切歌)会一起卡住。
//      因此 Read 只从环形缓冲 memcpy，取不到就返回 0，让渲染线程 8ms 后再来。
//   2. 下载绝不在播放路径上同步执行：只由独立后台线程调用 BqmsFFEnsure。
//   3. 所有产物落在 <服务目录>\ffmpeg\bin\，不写 C 盘。
//   4. "GitHub 超过 5 秒就换 Gitee"落到四个判定点：
//      建连 5s / 首字节 5s / 传输停滞 5s / 前 10 秒平均速率不足 60KB/s。
// ============================================================================
#pragma once
#ifndef BQMS_FFSOURCE_H_INCLUDED
#define BQMS_FFSOURCE_H_INCLUDED

#include <windows.h>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// [1] 配置（来自 <服务目录>\BaiqinMusic.ini 的 [baiqin_config] 段；
//     旧版 [music] 段仍然兼容读取，两者同时存在时以 [baiqin_config] 为准）
// ---------------------------------------------------------------------------
struct BqmsFFConfig {
    // 播放模式（ini 的 decoder 键）:
    //   0 = mf      只用系统 Media Foundation
    //   1 = ffmpeg  只用自带 FFmpeg（缺失时按下面的直链自动获取）
    //   2 = auto    系统 MF 可用就用 MF，不可用自动转 FFmpeg
    int                mode         = 0;
    bool               useFF        = false;   // 最终是否走 FF（auto 由调用方结合 MF 探测决定）
    bool               autoDownload = true;    // 缺失时是否自动联网获取
    std::string        order        = "github,gitee";

    // 下载直链清单：顺序即优先级，数量不限（ini 的 url_list 用 | 分隔）
    std::vector<std::wstring> urls;
    std::vector<int>          urlRetries;      // 与 urls 一一对应的重试次数

    // 兼容旧键：[music] 或老模板里的 url_github / url_gitee
    std::wstring       urlGithub;
    std::wstring       urlGitee;

    std::string        sha256;                 // 期望值，大写十六进制（空=不校验）
    unsigned long long expectSize   = 0;       // 期望字节数（0=不校验）

    // ---- 7-Zip 便携安装包（专治"解压难"）--------------------------------
    // tar.exe 与 PowerShell 在精简系统 / WinPE 里都可能被裁掉；7-Zip 是更可靠的一条：
    //   本机已装 → 直接用它的 7z.exe
    //   没装     → 按 sevenzip_url_list 下载官方安装包（默认 GitHub→Gitee）
    //            → 校验 SHA256/字节数（不通过绝不执行）
    //            → /S 静默安装到 <服务目录>\7zip\（不写 C 盘、不动系统）
    //            → 用其中的 7z.exe 解压 ffmpeg.zip
    // 装不上或用户把 sevenzip_sha256 清空时，自动退回 tar / PowerShell。
    std::vector<std::wstring> szUrls;          // sevenzip_url_list（| 分隔，顺序即优先级）
    std::vector<int>          szRetries;       // 与 szUrls 一一对应的重试次数
    std::string               szSha256;        // sevenzip_sha256（空=不允许执行下载的 exe）
    unsigned long long        szExpectSize = 0;// sevenzip_size
    // 1 = 忽略系统已装的 7-Zip，强制下载装到 <服务目录>\7zip\
    // （用于"锁定随包版本"或验证下载链；默认 0，系统有就直接用，不重复下载）
    bool                      szForceInstall = false;

    // 5 秒切换规则
    int connectTimeoutMs    = 5000;            // 建连（含 DNS/TLS）
    int firstByteTimeoutMs  = 5000;            // 请求发出后等首字节
    int stallTimeoutMs      = 5000;            // 传输中连续无数据
    int earlySpeedSec       = 10;              // 早期测速窗口
    int earlySpeedMinKb     = 60;              // 低于此速率判定不可用
    int retryGithub         = 1;
    int retryGitee          = 2;
};

// 读取 ini；文件不存在或读不到时保持上表缺省值
void BqmsFFLoadConfig(const std::wstring& iniPath, BqmsFFConfig& cfg);

// 确保主配置文件里有 [baiqin_config] 段与全部配置键：
//   - 文件不存在 → 按模板创建（只含本段）
//   - 段不存在   → 追加到文件**最下方**（不重排、不影响主服务其它段）
//   - 段存在缺键 → 只补缺的那几个键
//   - 已存在的键一律不动（用户改过的值永远保留）
// 返回 true 表示文件已可用；why 非空时说明遇到的问题（不影响播放，仅记日志）
bool BqmsFFEnsureIniSection(const std::wstring& iniPath, std::string& why);
// 把 decoder 档位(auto/mf/ffmpeg)写回 ini, 供页面上的解码方式切换用。
// 只改这一个键, 其余键原样保留。
bool BqmsFFSetIniDecoder(const std::wstring& iniPath, const std::wstring& value, std::string& why);

// 旧接口：仅"文件不存在才创建"，保留给外部调用
void BqmsFFWriteDefaultIni(const std::wstring& iniPath);

// ---------------------------------------------------------------------------
// [2] 探测与获取
// ---------------------------------------------------------------------------

// 探测 <baseDir>\ffmpeg\bin\ffmpeg.exe 是否可用
bool BqmsFFProbe(const std::wstring& baseDir, std::wstring& exePath, std::string& why);

// 进度回调：percent 0..100，stage 为 UTF-8 短标签
typedef void (*BqmsFFProgressFn)(int percent, const char* stage, void* user);

// 确保 ffmpeg 可用：先探测，缺失则按 order 联网获取（阻塞，须在后台线程调用）
bool BqmsFFEnsure(const std::wstring& baseDir, const BqmsFFConfig& cfg,
                  std::wstring& exePath, std::string& why,
                  BqmsFFProgressFn progress, void* user);

// ---------------------------------------------------------------------------
// [3] 解码源：ffmpeg.exe 子进程 pipe:1 → 环形缓冲 → 非阻塞读
// ---------------------------------------------------------------------------
class BqmsFFSource {
public:
    bool               eof     = false;        // 子进程已退出且缓冲排空
    int                sr      = 44100;
    int                ch      = 2;

    BqmsFFSource();
    ~BqmsFFSource();
    BqmsFFSource(const BqmsFFSource&) = delete;
    BqmsFFSource& operator=(const BqmsFFSource&) = delete;

    bool Open(const std::wstring& file, const std::wstring& exe, std::string& err);
    bool SeekMs(long long ms, std::string& err);
    // 返回实际取到的帧数；0 表示"暂时没有数据"或"已到结尾"，用 eof 区分
    int  Read(short* out, int framesWant);
    void Close();
    void ClearPending();
    // 是否已成功打开(子进程在跑)。供上游判断"能否定位/能否读"用,
    // 不能拿 MF 通道的 rd 去判断 FFmpeg 通道, 否则 seek 会被误拦。
    bool IsOpen() const;

    struct Impl;

private:
    bool StartAt(long long ms, std::string& err);

    Impl*        impl_;
    std::wstring file_;
    std::wstring exe_;
};

#endif // BQMS_FFSOURCE_H_INCLUDED
