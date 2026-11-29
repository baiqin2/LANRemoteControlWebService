// ============================================================================
// BqmsFFSource.cpp
// ----------------------------------------------------------------------------
// 实现 BqmsFFSource.h：FFmpeg 子进程解码 + 联网获取（下载/校验/解压）
// 编译约束：/W3 + SDLCheck，全部显式类型转换，不留未使用变量
// ============================================================================
#include "BqmsFFSource.h"

#include <winhttp.h>
#include <bcrypt.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

#pragma execution_character_set("utf-8")

// ----------------------------------------------------------------------------
// [0] 基础工具
// ----------------------------------------------------------------------------
static std::string FfW2U(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

static bool FfFileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool FfDirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static bool FfFileSize(const std::wstring& p, unsigned long long& out) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return false;
    out = ((unsigned long long)fad.nFileSizeHigh << 32) | (unsigned long long)fad.nFileSizeLow;
    return true;
}

static bool FfMakeDir(const std::wstring& p) {
    if (FfDirExists(p)) return true;
    if (CreateDirectoryW(p.c_str(), NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

// 递归建目录（只处理 \ 分隔）
static bool FfMakeDirRecursive(const std::wstring& p) {
    if (p.empty()) return false;
    std::wstring cur;
    for (size_t i = 0; i < p.size(); ++i) {
        cur += p[i];
        if (p[i] == L'\\' || i + 1 == p.size()) {
            if (cur.size() >= 2 && cur[cur.size() - 1] == L'\\') {
                // 目录本身不以 \ 结尾也行，这里按前缀逐级建
            }
            std::wstring d = cur;
            if (d.size() >= 2 && (d[1] == L':') && d.size() == 2) continue;   // "F:"
            if (!FfMakeDir(d)) return false;
        }
    }
    return true;
}

// 命令行参数加引号。必须遵守 Windows 的转义规则，否则参数会断裂：
//   1) 参数内部的 " 要写成 \"
//   2) 参数末尾的连续反斜杠要加倍，否则结尾的 \" 会被解析成"转义引号"，
//      引号失去闭合作用，后面整个参数表就错位了。
//      典型踩坑: 目录参数写成 "D:\dir\" -> tar/PowerShell 一律 exit=1。
static std::wstring FfQuote(const std::wstring& s) {
    std::wstring o = L"\"";
    size_t trail = 0;                                   // 末尾连续反斜杠个数
    for (size_t i = s.size(); i > 0 && s[i - 1] == L'\\'; --i) ++trail;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'"') o += L'\\';
        o += s[i];
    }
    for (size_t i = 0; i < trail; ++i) o += L'\\';       // 末尾反斜杠加倍
    o += L"\"";
    return o;
}

// 运行一个命令行并等待退出（无窗口）
static bool FfRunWait(const std::wstring& cmd, DWORD timeoutMs, DWORD& exitCode, std::string& why) {
    exitCode = (DWORD)-1;
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    std::wstring c = cmd;                       // CreateProcessW 需要可写缓冲
    if (!CreateProcessW(NULL, &c[0], NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        why = "进程创建失败 err=" + std::to_string((int)GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    DWORD wr = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (wr == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        why = "进程执行超时";
        return false;
    }
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return true;
}

// 延迟加载保护：PE / 精简系统可能没有 winhttp.dll 或 bcrypt.dll。
// 这两者是 /DELAYLOAD 导入，缺库时首次调用会抛结构异常；先探测再调用就不会炸。
static bool FfDelayLibAvailable(const wchar_t* name) {
    HMODULE h = LoadLibraryW(name);     // 故意不 Free：延迟加载桩要用这个模块句柄
    return h != NULL;
}

// ----------------------------------------------------------------------------
// [1] ini 配置
//     主段 [baiqin_config]；读不到同一个键时回落到旧段 [music]，老的 ini 不用改
// ----------------------------------------------------------------------------
static const wchar_t* kIniSec     = L"baiqin_config";
static const wchar_t* kIniSecLegacy = L"music";

// 7-Zip 官方安装包（24.08 x64，1,624,144 字节）：tar / PowerShell 都不可用时的第三条解压路径
static const wchar_t* kSzUrlGithub =
    L"https://github.com/baiqin2/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe";
static const wchar_t* kSzUrlGitee =
    L"https://gitee.com/baiqin1/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe";
static const wchar_t* kSzSha256 =
    L"67CB9D3452C9DD974B04F4A5FD842DBCBA8184F2344FF72E3662D7CDB68B099B";
static const wchar_t* kSzSize = L"1624144";

static std::wstring FfTrim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

static std::wstring FfIniStr(const std::wstring& path, const wchar_t* key, const wchar_t* defVal) {
    wchar_t buf[2048];
    // 哨兵值 \x01 用来区分"键不存在"和"键存在但值为空"
    GetPrivateProfileStringW(kIniSec, key, L"\x01", buf, 2048, path.c_str());
    if (buf[0] != L'\x01') return FfTrim(std::wstring(buf));
    GetPrivateProfileStringW(kIniSecLegacy, key, defVal, buf, 2048, path.c_str());
    return FfTrim(std::wstring(buf));
}

static int FfIniInt(const std::wstring& path, const wchar_t* key, int defVal) {
    wchar_t buf[64];
    GetPrivateProfileStringW(kIniSec, key, L"\x01", buf, 64, path.c_str());
    if (buf[0] != L'\x01') return _wtoi(buf);
    GetPrivateProfileStringW(kIniSecLegacy, key, L"\x01", buf, 64, path.c_str());
    if (buf[0] != L'\x01') return _wtoi(buf);
    return defVal;
}

// 直链清单：url_list 用 | 分隔（也接受 ; 多行写法），顺序即优先级
static void FfSplitUrls(const std::wstring& raw, std::vector<std::wstring>& out) {
    std::wstring cur;
    for (size_t i = 0; i < raw.size(); ++i) {
        const wchar_t c = raw[i];
        if (c == L'|' || c == L';' || c == L'\r' || c == L'\n') {
            std::wstring t = FfTrim(cur);
            if (!t.empty()) out.push_back(t);
            cur.clear();
        } else {
            cur += c;
        }
    }
    std::wstring t = FfTrim(cur);
    if (!t.empty()) out.push_back(t);
}

void BqmsFFLoadConfig(const std::wstring& iniPath, BqmsFFConfig& cfg) {
    if (!FfFileExists(iniPath)) return;

    std::wstring decoder = FfIniStr(iniPath, L"decoder", L"auto");
    // 三档：mf / ffmpeg / auto；认不出的值一律按 mf，避免拼错导致"谁也播不了"
    if (decoder == L"ffmpeg" || decoder == L"FFMPEG" || decoder == L"FFmpeg" || decoder == L"ff") {
        cfg.mode = 1;
        cfg.useFF = true;
    } else if (decoder == L"auto" || decoder == L"AUTO" || decoder == L"Auto" || decoder == L"自动") {
        cfg.mode = 2;
        cfg.useFF = false;                 // 由 Init 结合 MF 探测结果再定
    } else {
        cfg.mode = 0;
        cfg.useFF = false;
    }

    cfg.autoDownload = (FfIniInt(iniPath, L"auto_download", 1) != 0);

    std::wstring order = FfIniStr(iniPath, L"download_order", L"github,gitee");
    cfg.order = FfW2U(order);

    cfg.urlGithub = FfIniStr(iniPath, L"url_github", L"");
    cfg.urlGitee  = FfIniStr(iniPath, L"url_gitee",  L"");

    // 优先用 url_list；没有就按 download_order 用旧的两个单链兼容
    cfg.urls.clear();
    std::wstring list = FfIniStr(iniPath, L"url_list", L"");
    if (!list.empty()) {
        FfSplitUrls(list, cfg.urls);
    } else {
        const size_t posGh = cfg.order.find("github");
        const size_t posGe = cfg.order.find("gitee");
        const bool ghFirst = !(posGe != std::string::npos &&
                               (posGh == std::string::npos || posGe < posGh));
        if (ghFirst) {
            if (!cfg.urlGithub.empty()) cfg.urls.push_back(cfg.urlGithub);
            if (!cfg.urlGitee.empty())  cfg.urls.push_back(cfg.urlGitee);
        } else {
            if (!cfg.urlGitee.empty())  cfg.urls.push_back(cfg.urlGitee);
            if (!cfg.urlGithub.empty()) cfg.urls.push_back(cfg.urlGithub);
        }
    }

    std::wstring sha = FfIniStr(iniPath, L"sha256", L"");
    cfg.sha256 = FfW2U(sha);

    std::wstring sz = FfIniStr(iniPath, L"size", L"0");
    cfg.expectSize = _wcstoui64(sz.c_str(), NULL, 10);

    cfg.connectTimeoutMs    = FfIniInt(iniPath, L"connect_timeout_ms", 5000);
    cfg.firstByteTimeoutMs  = FfIniInt(iniPath, L"first_byte_timeout_ms", 5000);
    cfg.stallTimeoutMs      = FfIniInt(iniPath, L"stall_timeout_ms", 5000);
    cfg.earlySpeedSec       = FfIniInt(iniPath, L"early_speed_check_sec", 10);
    cfg.earlySpeedMinKb     = FfIniInt(iniPath, L"early_speed_min_kb", 60);
    cfg.retryGithub         = FfIniInt(iniPath, L"retry_github", 1);
    cfg.retryGitee          = FfIniInt(iniPath, L"retry_gitee", 2);

    if (cfg.connectTimeoutMs   <= 0) cfg.connectTimeoutMs = 5000;
    if (cfg.firstByteTimeoutMs <= 0) cfg.firstByteTimeoutMs = 5000;
    if (cfg.stallTimeoutMs     <= 0) cfg.stallTimeoutMs = 5000;
    if (cfg.earlySpeedSec      <= 0) cfg.earlySpeedSec = 10;

    // 每条直链的重试次数：看 URL 里有没有 github / gitee 关键字，其它按 gitee 那档
    cfg.urlRetries.clear();
    for (size_t i = 0; i < cfg.urls.size(); ++i) {
        const std::wstring& u = cfg.urls[i];
        int r = cfg.retryGitee;
        if (u.find(L"github") != std::wstring::npos ||
            u.find(L"GitHub") != std::wstring::npos) {
            r = cfg.retryGithub;
        }
        if (r < 1) r = 1;
        cfg.urlRetries.push_back(r);
    }

    // ---- 7-Zip 安装包（解压兜底）----
    cfg.szUrls.clear();
    std::wstring szList = FfIniStr(iniPath, L"sevenzip_url_list", L"");
    if (!szList.empty()) {
        FfSplitUrls(szList, cfg.szUrls);
    } else {
        cfg.szUrls.push_back(kSzUrlGithub);
        cfg.szUrls.push_back(kSzUrlGitee);
    }
    std::wstring szShaRaw = FfIniStr(iniPath, L"sevenzip_sha256", L"");
    cfg.szSha256 = FfW2U(szShaRaw);
    std::wstring szBytes = FfIniStr(iniPath, L"sevenzip_size", L"0");
    cfg.szExpectSize = _wcstoui64(szBytes.c_str(), NULL, 10);
    cfg.szForceInstall = (FfIniInt(iniPath, L"sevenzip_force_install", 0) != 0);

    cfg.szRetries.clear();
    for (size_t i = 0; i < cfg.szUrls.size(); ++i) {
        const std::wstring& u = cfg.szUrls[i];
        int r = cfg.retryGitee;
        if (u.find(L"github") != std::wstring::npos ||
            u.find(L"GitHub") != std::wstring::npos) {
            r = cfg.retryGithub;
        }
        if (r < 1) r = 1;
        cfg.szRetries.push_back(r);
    }
}

void BqmsFFWriteDefaultIni(const std::wstring& iniPath) {
    if (FfFileExists(iniPath)) return;

    static const wchar_t kTpl[] =
        L"; ============================================================\r\n"
        L"; BaiqinMusic 播放配置（本文件由程序在首次启动时生成）\r\n"
        L"; 本文件只影响播放链路，改完重启宿主生效\r\n"
        L"; ============================================================\r\n"
        L"\r\n"
        L"[baiqin_config]\r\n"
        L"; 【播放模式】三选一：\r\n"
        L";   mf     = 只用系统 Media Foundation（不联网、不占额外空间）\r\n"
        L";   ffmpeg = 只用自带 FFmpeg（本机没有则按下面的直链自动下载）\r\n"
        L";   auto   = 系统 MF 可用就用 MF，不可用自动转 FFmpeg（推荐）\r\n"
        L"decoder = auto\r\n"
        L"\r\n"
        L"; 【下载直链】ffmpeg 缺失时用，按优先级从左到右，用 | 分隔，条数不限\r\n"
        L"; 第一条 5 秒没有进展就自动换下一条\r\n"
        L"url_list = https://github.com/baiqin2/baiqinffmpeg/releases/download/v1.0.0/ffmpeg.zip|https://gitee.com/baiqin1/baiqinffmpeg/releases/download/v1.0.0/ffmpeg.zip\r\n"
        L"\r\n"
        L"; 是否允许自动联网获取（1=是，0=否）\r\n"
        L"auto_download = 1\r\n"
        L"\r\n"
        L"; 校验值：下错包/下到半截包会被挡下来，留空则不校验\r\n"
        L"sha256 = 6DE2D9FB127C42DC7383A1C6C487724F43FD03D8F528019F01C8282225A2A8BD\r\n"
        L"size = 76232840\r\n"
        L"\r\n"
        L"; 【5 秒切换规则】单位毫秒\r\n"
        L"connect_timeout_ms    = 5000\r\n"
        L"first_byte_timeout_ms = 5000\r\n"
        L"stall_timeout_ms      = 5000\r\n"
        L"early_speed_check_sec = 10\r\n"
        L"early_speed_min_kb    = 60\r\n"
        L"retry_github = 1\r\n"
        L"retry_gitee  = 2\r\n"
        L"\r\n"
        L"; 【7-Zip 便携安装包】专门治\"解压难\"：tar.exe 和 PowerShell 都可能被精简掉，\r\n"
        L"; 两者都不在时，就用这里的安装包——下载 → 校验 → /S 静默装到 <服务目录>\\7zip\\\r\n"
        L"; → 用里面的 7z.exe 解开 ffmpeg.zip。不写 C 盘、不动系统已装的 7-Zip。\r\n"
        L"; 安全约定：sevenzip_sha256 对不上就绝不执行；留空 = 禁用这条路径（只用 tar/PS）。\r\n"
        L"sevenzip_url_list = https://github.com/baiqin2/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe|https://gitee.com/baiqin1/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe\r\n"
        L"sevenzip_sha256 = 67CB9D3452C9DD974B04F4A5FD842DBCBA8184F2344FF72E3662D7CDB68B099B\r\n"
        L"sevenzip_size = 1624144\r\n"
        L"; 1 = 不用系统已装的 7-Zip，强制下载安装到本目录 7zip 子目录（默认 0）\r\n"
        L"sevenzip_force_install = 0\r\n";

    HANDLE h = CreateFileW(iniPath.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    // 用 UTF-16LE + BOM 写，GetPrivateProfileStringW 才能正确识别
    const char bom[2] = { (char)0xFF, (char)0xFE };
    DWORD wr = 0;
    WriteFile(h, bom, 2, &wr, NULL);
    WriteFile(h, kTpl, (DWORD)(wcslen(kTpl) * sizeof(wchar_t)), &wr, NULL);
    CloseHandle(h);
}

// ----------------------------------------------------------------------------
// [1.1] 主配置文件幂等补齐
//   目标: 首次运行(或升级后)保证 baiqin_config.ini 最下方出现 [baiqin_config] 段,
//         用户打开同一个文件就能改播放模式与下载直链。
//   实现只用系统 ini API: 已实测它会把新段追加到文件末尾、保持原编码(UTF-16LE),
//   且完全不触碰 [baiqin] / [Server] / [Control] 等既有段。自己解析文本再重写,
//   一旦编码判断出错会把主控整份配置写坏, 所以这里不做文本级改写。
//   已存在的键一个都不动 —— 用户改过的值永远不会被程序覆盖回去。
// ----------------------------------------------------------------------------
static const wchar_t* kFfUrlGithub =
    L"https://github.com/baiqin2/baiqinffmpeg/releases/download/v1.0.0/ffmpeg.zip";
static const wchar_t* kFfUrlGitee =
    L"https://gitee.com/baiqin1/baiqinffmpeg/releases/download/v1.0.0/ffmpeg.zip";

struct FfIniItem {
    const wchar_t* key;
    const wchar_t* def;      // NULL = 用 github|gitee 拼出来的默认直链
};

bool BqmsFFEnsureIniSection(const std::wstring& iniPath, std::string& why) {
    why.clear();
    if (iniPath.empty()) { why = "配置路径为空"; return false; }

    if (!FfFileExists(iniPath)) {
        BqmsFFWriteDefaultIni(iniPath);      // 全新机器: 建一份带注释的完整模板
        if (!FfFileExists(iniPath)) { why = "无法创建配置文件"; return false; }
        return true;
    }

    static const FfIniItem items[] = {
        { L"decoder",               L"auto"   },
        { L"url_list",              NULL      },
        { L"auto_download",         L"1"      },
        { L"sha256",                L"6DE2D9FB127C42DC7383A1C6C487724F43FD03D8F528019F01C8282225A2A8BD" },
        { L"size",                  L"76232840" },
        { L"connect_timeout_ms",    L"5000"   },
        { L"first_byte_timeout_ms", L"5000"   },
        { L"stall_timeout_ms",      L"5000"   },
        { L"early_speed_check_sec", L"10"     },
        { L"early_speed_min_kb",    L"60"     },
        { L"retry_github",          L"1"      },
        { L"retry_gitee",           L"2"      },
        // 7-Zip 便携安装包：tar.exe / PowerShell 都不可用时的第三条解压路径
        { L"sevenzip_url_list",
          L"https://github.com/baiqin2/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe|https://gitee.com/baiqin1/baiqinffmpeg/releases/download/v1.0.0/7z2408x64.exe" },
        { L"sevenzip_sha256",       L"67CB9D3452C9DD974B04F4A5FD842DBCBA8184F2344FF72E3662D7CDB68B099B" },
        { L"sevenzip_size",         L"1624144" },
        { L"sevenzip_force_install", L"0"     },
    };
    const int n = (int)(sizeof(items) / sizeof(items[0]));
    int added = 0;
    for (int i = 0; i < n; ++i) {
        wchar_t buf[2048];
        // 哨兵 \x01: 区分"键不存在"与"键存在但值为空", 后者也算已配置
        GetPrivateProfileStringW(kIniSec, items[i].key, L"\x01", buf, 2048, iniPath.c_str());
        if (buf[0] != L'\x01') continue;

        std::wstring v = items[i].def
                       ? std::wstring(items[i].def)
                       : (std::wstring(kFfUrlGithub) + L"|" + kFfUrlGitee);
        if (!WritePrivateProfileStringW(kIniSec, items[i].key, v.c_str(), iniPath.c_str())) {
            why = "写入配置项 " + FfW2U(items[i].key) + " 失败";
            return false;
        }
        ++added;
    }
    if (added > 0) why = "已补写 " + std::to_string(added) + " 个配置项";
    return true;
}

// ----------------------------------------------------------------------------
// [2] 探测
// ----------------------------------------------------------------------------
bool BqmsFFSetIniDecoder(const std::wstring& iniPath, const std::wstring& value, std::string& why) {
    why.clear();
    if (iniPath.empty()) { why = "配置路径为空"; return false; }
    if (value != L"auto" && value != L"mf" && value != L"ffmpeg") {
        why = "decoder 只能是 auto / mf / ffmpeg";
        return false;
    }
    // WritePrivateProfileStringW 保持原文件的 UTF-16LE+BOM 与其余键值不变
    if (!WritePrivateProfileStringW(kIniSec, L"decoder", value.c_str(), iniPath.c_str())) {
        why = "写入 ini 失败 err=" + std::to_string((int)GetLastError());
        return false;
    }
    return true;
}

bool BqmsFFProbe(const std::wstring& baseDir, std::wstring& exePath, std::string& why) {
    exePath.clear();
    if (baseDir.empty()) { why = "服务目录未知"; return false; }

    std::wstring p = baseDir + L"ffmpeg\\bin\\ffmpeg.exe";
    if (!FfFileExists(p)) {
        why = "未找到 " + FfW2U(p);
        return false;
    }
    unsigned long long sz = 0;
    if (!FfFileSize(p, sz) || sz < 100000) {
        why = "ffmpeg.exe 体积异常(" + std::to_string((unsigned long long)sz) + " 字节)";
        return false;
    }
    exePath = p;
    why.clear();
    return true;
}

// ----------------------------------------------------------------------------
// [3] SHA256（BCrypt 增量）
// ----------------------------------------------------------------------------
class FfSha256 {
public:
    FfSha256() : alg_(NULL), hash_(NULL), ok_(false) {}
    ~FfSha256() { Reset(); }

    bool Init() {
        Reset();
        if (!FfDelayLibAvailable(L"bcrypt.dll")) return false;   // 无 bcrypt 时降级为仅校验字节数
        NTSTATUS st = BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, NULL, 0);
        if (!BCRYPT_SUCCESS(st)) { alg_ = NULL; return false; }
        st = BCryptCreateHash(alg_, &hash_, NULL, 0, NULL, 0, 0);
        if (!BCRYPT_SUCCESS(st)) { hash_ = NULL; return false; }
        ok_ = true;
        return true;
    }

    bool Update(const void* data, size_t len) {
        if (!ok_ || !hash_) return false;
        if (len == 0) return true;
        NTSTATUS st = BCryptHashData(hash_, (PBYTE)const_cast<void*>(data), (ULONG)len, 0);
        return BCRYPT_SUCCESS(st) ? true : false;
    }

    bool Finish(std::string& hexUpper) {
        if (!ok_ || !hash_) return false;
        unsigned char digest[32];
        NTSTATUS st = BCryptFinishHash(hash_, digest, (ULONG)sizeof(digest), 0);
        if (!BCRYPT_SUCCESS(st)) return false;
        hexUpper.assign(64, '0');
        for (int i = 0; i < 32; ++i) {
            static const char* hx = "0123456789ABCDEF";
            hexUpper[(size_t)(i * 2)]     = hx[(digest[i] >> 4) & 0x0F];
            hexUpper[(size_t)(i * 2 + 1)] = hx[digest[i] & 0x0F];
        }
        return true;
    }

    void Reset() {
        if (hash_) { BCryptDestroyHash(hash_); hash_ = NULL; }
        if (alg_)  { BCryptCloseAlgorithmProvider(alg_, 0); alg_ = NULL; }
        ok_ = false;
    }

private:
    BCRYPT_ALG_HANDLE alg_;
    BCRYPT_HASH_HANDLE hash_;
    bool ok_;
};

// 对磁盘上已存在的文件算 SHA256（大写 hex）。
// 用途：复用本地留存的 7-Zip 安装包前，先验明正身——校验不过绝不执行。
static bool FfSha256File(const std::wstring& path, std::string& hexUpper) {
    hexUpper.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    FfSha256 sha;
    bool ok = sha.Init();
    if (ok) {
        unsigned char buf[65536];
        DWORD got = 0;
        while (ReadFile(h, buf, (DWORD)sizeof(buf), &got, NULL) && got > 0) {
            if (!sha.Update(buf, (size_t)got)) { ok = false; break; }
        }
    }
    CloseHandle(h);
    if (!ok) return false;
    return sha.Finish(hexUpper);
}

// ----------------------------------------------------------------------------
// [4] HTTP 下载（WinHTTP，5 秒规则）
// ----------------------------------------------------------------------------
struct FfUrl {
    std::wstring host;
    std::wstring path;
    unsigned short port;
    bool https;
};

static bool FfParseUrl(const std::wstring& url, FfUrl& out) {
    if (url.size() < 8) return false;
    std::wstring copy = url;                    // WinHttpCrackUrl 会写指针指向这块内存

    URL_COMPONENTS uc;
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength    = (DWORD)-1;
    uc.dwHostNameLength  = (DWORD)-1;
    uc.dwUrlPathLength   = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;

    if (!WinHttpCrackUrl(copy.c_str(), (DWORD)copy.size(), 0, &uc)) return false;
    if (!uc.lpszHostName || uc.dwHostNameLength == 0) return false;

    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out.path.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        out.path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    out.port  = (uc.nPort == 0) ? (uc.nScheme == INTERNET_SCHEME_HTTPS ? 443 : 80) : uc.nPort;
    out.https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    return true;
}

// 单次尝试：成功返回 true 且 sha 有效（BCrypt 不可用时 sha 为空、仅校验大小）
static bool FfHttpFetchOnce(const std::wstring& url, const std::wstring& dest,
                            const BqmsFFConfig& cfg, BqmsFFProgressFn progress, void* user,
                            std::string& shaOut, std::string& why) {
    shaOut.clear();
    why.clear();

    if (!FfDelayLibAvailable(L"winhttp.dll")) {
        why = "本机没有 winhttp.dll（精简系统/PE 常见），无法联网获取";
        return false;
    }

    FfUrl u;
    if (!FfParseUrl(url, u)) { why = "URL 解析失败"; return false; }

    HINTERNET ses = WinHttpOpen(L"BaiqinMusic/1.0 (Windows)",
                                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { why = "WinHttpOpen 失败 err=" + std::to_string((int)GetLastError()); return false; }

    // 四个超时全部按 5 秒规则：解析 / 建连 / 发送 / 接收（接收即"首字节"与"停滞"）
    WinHttpSetTimeouts(ses, cfg.connectTimeoutMs, cfg.connectTimeoutMs,
                       cfg.connectTimeoutMs, cfg.stallTimeoutMs);

    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(ses, WINHTTP_OPTION_REDIRECT_POLICY, &policy, (DWORD)sizeof(policy));
    DWORD maxRedir = 10;
    WinHttpSetOption(ses, WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, &maxRedir, (DWORD)sizeof(maxRedir));

    HINTERNET con = WinHttpConnect(ses, u.host.c_str(), u.port, 0);
    if (!con) {
        WinHttpCloseHandle(ses);
        why = "连接失败(建连超时或不可达)";
        return false;
    }

    HINTERNET req = WinHttpOpenRequest(con, L"GET", u.path.c_str(), NULL,
                                       WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       u.https ? WINHTTP_FLAG_SECURE : 0);
    if (!req) {
        WinHttpCloseHandle(con);
        WinHttpCloseHandle(ses);
        why = "创建请求失败";
        return false;
    }

    // Gitee 前置 BDWAF：必须带 UA 与 Accept，否则可能直接给 403
    WinHttpAddRequestHeaders(req,
        L"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) BaiqinMusic/1.0\r\n"
        L"Accept: */*\r\n"
        L"Accept-Encoding: identity\r\n",
        (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    BOOL ok = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_ADDITIONAL_HEADERS, 0, 0, 0);
    if (!ok) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
        why = "请求发送失败(连接超时)";
        return false;
    }
    ok = WinHttpReceiveResponse(req, NULL);
    if (!ok) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
        why = "等待响应超时(首字节超时)";
        return false;
    }

    DWORD status = 0;
    DWORD sz = (DWORD)sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
        why = "HTTP " + std::to_string((unsigned long)status);
        return false;
    }

    unsigned long long total = 0;
    {
        DWORD len = 0;
        DWORD lsz = (DWORD)sizeof(len);
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &len, &lsz, WINHTTP_NO_HEADER_INDEX)) {
            total = (unsigned long long)len;
        }
    }

    HANDLE fh = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, NULL,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) {
        WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
        why = "无法写入临时文件";
        return false;
    }

    FfSha256 sha;
    const bool shaOk = sha.Init();
    unsigned long long got = 0;
    bool ioOk = true;
    bool speedFail = false;

    const ULONGLONG t0 = GetTickCount64();
    const ULONGLONG speedWindow = (ULONGLONG)cfg.earlySpeedSec * 1000ULL;
    bool speedChecked = false;

    std::vector<char> buf(65536);

    while (true) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) { ioOk = false; break; }
        if (avail == 0) break;                       // 传输结束
        if (avail > (DWORD)buf.size()) avail = (DWORD)buf.size();

        DWORD rd = 0;
        if (!WinHttpReadData(req, &buf[0], avail, &rd)) { ioOk = false; break; }
        if (rd == 0) break;

        DWORD wd = 0;
        if (!WriteFile(fh, &buf[0], rd, &wd, NULL) || wd != rd) { ioOk = false; break; }

        if (shaOk) sha.Update(&buf[0], (size_t)rd);
        got += (unsigned long long)rd;

        if (progress && total > 0) {
            int pct = (int)(got * 100ULL / total);
            if (pct > 99) pct = 99;
            progress(pct, "下载中", user);
        }

        // 早期速率熔断：只在前 N 秒判断一次，避免"连得上但慢如蜗牛"一直拖
        if (!speedChecked) {
            const ULONGLONG elapsed = GetTickCount64() - t0;
            if (elapsed >= speedWindow) {
                speedChecked = true;
                const double kb = (double)(got / 1024ULL);
                const double sec = (double)elapsed / 1000.0;
                const double kbps = (sec > 0.001) ? (kb / sec) : 0.0;
                if (kbps < (double)cfg.earlySpeedMinKb) {
                    speedFail = true;
                    break;
                }
            }
        }
    }

    CloseHandle(fh);
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);

    if (speedFail) {
        DeleteFileW(dest.c_str());
        why = "前 " + std::to_string(cfg.earlySpeedSec) + " 秒平均速率低于 " +
              std::to_string(cfg.earlySpeedMinKb) + " KB/s，已放弃该源";
        return false;
    }
    if (!ioOk) {
        DeleteFileW(dest.c_str());
        why = "传输中断(停滞超时)";
        return false;
    }
    if (got == 0) {
        DeleteFileW(dest.c_str());
        why = "下载到 0 字节";
        return false;
    }
    if (total > 0 && got < total) {
        DeleteFileW(dest.c_str());
        why = "下载不完整 " + std::to_string(got) + "/" + std::to_string(total);
        return false;
    }

    if (shaOk) {
        std::string hex;
        if (!sha.Finish(hex)) {
            DeleteFileW(dest.c_str());
            why = "SHA256 计算失败";
            return false;
        }
        shaOut = hex;
    }
    if (progress) progress(100, "下载完成", user);
    return true;
}

// 按 order 依次尝试，返回成功时的 sha
static bool FfDownload(const std::wstring* urls, const int* retries, int urlCount,
                       const std::wstring& dest,
                       const BqmsFFConfig& cfg, BqmsFFProgressFn progress, void* user,
                       std::string& shaOut, std::string& why) {
    std::string lastWhy;
    for (int i = 0; i < urlCount; ++i) {
        int tries = retries[i];
        if (tries < 1) tries = 1;
        for (int t = 0; t < tries; ++t) {
            std::string oneWhy;
            if (FfHttpFetchOnce(urls[i], dest, cfg, progress, user, shaOut, oneWhy)) {
                return true;
            }
            lastWhy = oneWhy;
            if (progress) progress(0, "切换下载源", user);
        }
    }
    why = lastWhy;
    return false;
}

// ----------------------------------------------------------------------------
// [5] 解压（7-Zip 优先 → tar.exe → PowerShell）
//     7-Zip 这条专治"解压难"：本机装过就直接用；没装就下载官方安装包，
//     校验 SHA256/字节数（不通过绝不执行），/S 静默装到 <服务目录>\7zip\，
//     再用它解压。装不上照旧回落 tar / PowerShell。
// ----------------------------------------------------------------------------
static std::wstring FfSystemDir() {
    wchar_t buf[MAX_PATH];
    UINT n = GetSystemDirectoryW(buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return std::wstring();
    return std::wstring(buf, (size_t)n);
}

// 目录补齐尾部反斜杠（调用方传不传尾斜杠都成立）
static std::wstring FfDirSlash(const std::wstring& d) {
    if (d.empty()) return d;
    if (d.back() == L'\\' || d.back() == L'/') return d;
    return d + L"\\";
}

// 找现成可用的 7z.exe：服务目录自带 > Program Files > Program Files(x86)
static std::wstring FfFind7z(const std::wstring& baseDir) {
    const std::wstring root = FfDirSlash(baseDir);
    if (!root.empty()) {
        std::wstring local = root + L"7zip\\7z.exe";
        if (FfFileExists(local)) return local;
    }
    wchar_t buf[MAX_PATH];
    if (GetEnvironmentVariableW(L"ProgramFiles", buf, MAX_PATH) > 0) {
        std::wstring p = std::wstring(buf) + L"\\7-Zip\\7z.exe";
        if (FfFileExists(p)) return p;
    }
    if (GetEnvironmentVariableW(L"ProgramFiles(x86)", buf, MAX_PATH) > 0) {
        std::wstring p = std::wstring(buf) + L"\\7-Zip\\7z.exe";
        if (FfFileExists(p)) return p;
    }
    return std::wstring();
}

// 下载 + 校验 + 静默安装 7-Zip（装到服务目录下的 7zip 子目录，不动系统那份）
static bool FfInstall7z(const std::wstring& baseDir, const BqmsFFConfig& cfg,
                        BqmsFFProgressFn progress, void* user,
                        std::wstring& sevenZipExe, std::string& why) {
    if (!cfg.szForceInstall) {                 // 默认：系统装了就直接用，不重复下载
        sevenZipExe = FfFind7z(baseDir);
        if (!sevenZipExe.empty()) return true;
    }

    if (!cfg.autoDownload) { why = "auto_download=0，未允许联网获取 7-Zip"; return false; }
    // 安装包缓存：上次装完保留的那份。本机 7z.exe 若丢失或被清理掉，
    // 这里有合法包就能直接静默安装，不必联网重复下载。
    std::wstring setup = FfDirSlash(baseDir) + L"7z_setup_cache.exe";
    std::string expect = cfg.szSha256;
    for (size_t i = 0; i < expect.size(); ++i) {
        if (expect[i] >= 'a' && expect[i] <= 'f') expect[i] = (char)(expect[i] - 'a' + 'A');
    }

    bool cacheOk = false;
    if (FfFileExists(setup)) {
        unsigned long long csz = 0;
        std::string csha;
        bool szOk  = FfFileSize(setup, csz) && (cfg.szExpectSize == 0 || csz == cfg.szExpectSize);
        bool shaOk = !expect.empty() && FfSha256File(setup, csha) && csha == expect;
        if (szOk && shaOk) {
            cacheOk = true;                 // 本地包验明正身, 跳过下载直接安装
        } else {
            DeleteFileW(setup.c_str());     // 坏包或版本不符: 删掉重下, 绝不执行
        }
    }

    if (!cacheOk) {
        if (cfg.szUrls.empty()) { why = "sevenzip_url_list 为空"; return false; }

        // 复用同一套 HTTP 逻辑（5 秒换源/停滞超时/早期测速），只换直链与校验值
        BqmsFFConfig c2 = cfg;
        c2.urls       = cfg.szUrls;
        c2.urlRetries = cfg.szRetries;
        c2.sha256     = cfg.szSha256;
        c2.expectSize = cfg.szExpectSize;

        std::string shaGot;
        std::string wy;
        if (!FfDownload(c2.urls.data(), c2.urlRetries.data(), (int)c2.urls.size(),
                        setup, c2, progress, user, shaGot, wy)) {
            DeleteFileW(setup.c_str());
            why = "7-Zip 安装包下载失败: " + wy;
            return false;
        }

        // 校验：字节数 + SHA256。任一项不符就不执行——不跑来路不明的远程 exe
        unsigned long long sz = 0;
        if (!FfFileSize(setup, sz)) { DeleteFileW(setup.c_str()); why = "7-Zip 安装包不可读"; return false; }
        if (cfg.szExpectSize > 0 && sz != cfg.szExpectSize) {
            DeleteFileW(setup.c_str());
            why = "7-Zip 安装包字节数不符: 期望 " + std::to_string(cfg.szExpectSize) +
                  " 实际 " + std::to_string(sz);
            return false;
        }
        if (expect.empty()) {
            DeleteFileW(setup.c_str());
            why = "sevenzip_sha256 为空，按安全约定不执行下载来的安装包";
            return false;
        }
        if (shaGot.empty() || shaGot != expect) {
            DeleteFileW(setup.c_str());
            why = "7-Zip 安装包 SHA256 不符: 期望 " + expect +
                  " 实际 " + (shaGot.empty() ? std::string("(校验不可用)") : shaGot);
            return false;
        }
    } else if (progress) {
        progress(100, "复用本地 7-Zip 安装包", user);   // 页面可见: 这一步没有联网
    }

    // 静默安装：NSIS 的 /S 静默，/D= 必须是最后一个参数、不能带引号
    if (progress) progress(100, "安装 7-Zip", user);
    std::wstring instDir = FfDirSlash(baseDir) + L"7zip";
    std::wstring cmd = FfQuote(setup) + L" /S /D=" + instDir;
    DWORD ec = 0;
    std::string rwhy;
    bool ran = FfRunWait(cmd, 180000, ec, rwhy);
    // 安装包不删：留作离线缓存 7z_setup_cache.exe，下次 7z.exe 缺失可直接复用
    if (!ran) { why = "7-Zip 安装进程启动失败: " + rwhy; return false; }
    if (ec != 0) { why = "7-Zip 安装 exit=" + std::to_string((unsigned long)ec); return false; }

    sevenZipExe = FfFind7z(baseDir);
    if (sevenZipExe.empty()) { why = "7-Zip 安装后仍找不到 7z.exe"; return false; }
    return true;
}

// z7Ready: 调用方已经备好的 7z.exe 路径(本机已有则复用, 缺失时由调用方下载安装)。
//          传空表示调用方没能准备成功 —— 本函数只做一次纯查找兜底, 不会再联网下载。
static bool FfExtractZip(const std::wstring& zip, const std::wstring& destDir,
                         const std::wstring& baseDir, const std::wstring& z7Ready,
                         std::string& why) {
    why.clear();
    if (!FfMakeDirRecursive(destDir)) { why = "解压目录创建失败"; return false; }

    // 去掉尾部反斜杠：-o 后面不能有空格，路径以 \ 结尾还会扯上引号转义
    std::wstring dir = destDir;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();

    std::wstring sys = FfSystemDir();

    // ① 7-Zip：zip 支持最完整，不依赖系统组件。
    //    7z 的准备已在调用方完成(下载校验之后、解压之前), 本函数不再触发任何联网下载,
    //    只在传入为空时做一次纯查找兜底, 避免同一次流程里重复下载安装。
    std::wstring z7 = z7Ready;
    std::string z7why = "调用方未能准备好 7z";
    if (z7.empty()) {
        z7 = FfFind7z(baseDir);
        z7why = "本机未找到 7z.exe";
    }
    if (!z7.empty()) {
        DWORD ec = 0;
        std::wstring cmd = FfQuote(z7) + L" x " + FfQuote(zip) + L" -o" + FfQuote(dir) +
                           L" -y -bso0 -bsp0";
        std::string rwhy;
        if (FfRunWait(cmd, 180000, ec, rwhy) && ec == 0) return true;
        why = "7z 解压失败(exit=" + std::to_string((unsigned long)ec) + ")" +
              (rwhy.empty() ? "" : (" " + rwhy));
    } else {
        why = "7-Zip 不可用(" + z7why + ")";
    }

    // ② tar.exe
    std::wstring tar = sys.empty() ? std::wstring() : (sys + L"\\tar.exe");
    if (!tar.empty() && FfFileExists(tar)) {
        DWORD ec = 0;
        std::wstring cmd = FfQuote(tar) + L" -xf " + FfQuote(zip) + L" -C " + FfQuote(dir);
        std::string rwhy;
        if (FfRunWait(cmd, 120000, ec, rwhy) && ec == 0) {
            why.clear();
            return true;
        }
        why += "; tar 解压失败(exit=" + std::to_string((unsigned long)ec) + ")";
    } else {
        why += "; 本机没有 tar.exe";
    }

    // ③ PowerShell Expand-Archive（PE 里通常也没有，但比没有强）
    std::wstring ps = sys.empty() ? std::wstring()
                                  : (sys + L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    if (!ps.empty() && FfFileExists(ps)) {
        DWORD ec = 0;
        std::wstring cmd = FfQuote(ps) + L" -NoProfile -NonInteractive -Command \"Expand-Archive -LiteralPath "
                          + FfQuote(zip) + L" -DestinationPath " + FfQuote(dir) + L" -Force\"";
        std::string rwhy;
        if (FfRunWait(cmd, 180000, ec, rwhy) && ec == 0) {
            why.clear();
            return true;
        }
        why += "; PowerShell 解压失败(exit=" + std::to_string((unsigned long)ec) + ")";
    } else {
        why += "; 也没有 PowerShell";
    }
    return false;
}

// 在解压结果里找 bin\ffmpeg.exe（官方包结构 ffmpeg-*-shared\bin\ffmpeg.exe）
static bool FfFindBinDir(const std::wstring& root, std::wstring& binDir, int depth) {
    if (depth <= 0) return false;
    if (FfFileExists(root + L"bin\\ffmpeg.exe")) {
        binDir = root + L"bin\\";
        return true;
    }
    WIN32_FIND_DATAW fd;
    std::wstring pat = root + L"*";
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring sub = root + fd.cFileName + L"\\";
        if (FfFindBinDir(sub, binDir, depth - 1)) { found = true; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

// 把 bin 目录下的文件搬到 [baseDir]ffmpeg\bin 目录
static bool FfInstallBin(const std::wstring& binSrc, const std::wstring& baseDir, std::string& why) {
    std::wstring binDst = baseDir + L"ffmpeg\\bin\\";
    if (!FfMakeDirRecursive(binDst)) { why = "目标目录创建失败"; return false; }

    WIN32_FIND_DATAW fd;
    std::wstring pat = binSrc + L"*";
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) { why = "解压产物读取失败"; return false; }

    int moved = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        std::wstring src = binSrc + fd.cFileName;
        std::wstring dst = binDst + fd.cFileName;
        DeleteFileW(dst.c_str());
        if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) ++moved;
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    if (moved < 2) { why = "只搬到 " + std::to_string(moved) + " 个文件，判定安装失败"; return false; }
    if (!FfFileExists(binDst + L"ffmpeg.exe")) { why = "安装后仍无 ffmpeg.exe"; return false; }
    return true;
}

// 递归删除目录（只删本模块自己创建的临时目录）
static void FfRemoveTree(const std::wstring& p) {
    WIN32_FIND_DATAW fd;
    std::wstring pat = p + L"\\*";
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring sub = p + L"\\" + fd.cFileName;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                FfRemoveTree(sub);
            } else {
                SetFileAttributesW(sub.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(sub.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(p.c_str());
}

// ----------------------------------------------------------------------------
// [6] 确保可用
// ----------------------------------------------------------------------------
bool BqmsFFEnsure(const std::wstring& baseDir, const BqmsFFConfig& cfg,
                  std::wstring& exePath, std::string& why,
                  BqmsFFProgressFn progress, void* user) {
    exePath.clear();
    if (BqmsFFProbe(baseDir, exePath, why)) return true;

    if (!cfg.autoDownload) {
        why += "（auto_download=0，未启用自动获取）";
        return false;
    }
    if (baseDir.empty()) { why = "服务目录未知"; return false; }

    // 源清单：直接来自 ini 的 [baiqin_config] url_list（顺序即优先级，条数不限）
    if (cfg.urls.empty()) {
        why = "ini 的 [baiqin_config] 没有配置 url_list（也没有 url_github / url_gitee）";
        return false;
    }
    const int n = (int)cfg.urls.size();
    std::vector<int> retries = cfg.urlRetries;
    if (retries.size() != cfg.urls.size()) retries.assign(cfg.urls.size(), cfg.retryGitee);
    for (size_t i = 0; i < retries.size(); ++i) {
        if (retries[i] < 1) retries[i] = 1;
    }
    const std::wstring& firstUrl = cfg.urls[0];
    const bool ghFirst = (firstUrl.find(L"github") != std::wstring::npos);

    std::wstring tmpZip  = baseDir + L"ffmpeg_download.zip";
    std::wstring tmpDir  = baseDir + L"ffmpeg_tmp\\";

    std::string shaGot;
    if (progress) progress(0, "开始获取", user);
    if (!FfDownload(cfg.urls.data(), retries.data(), n, tmpZip, cfg, progress, user, shaGot, why)) {
        DeleteFileW(tmpZip.c_str());
        return false;
    }

    // 校验：字节数 + SHA256
    unsigned long long sz = 0;
    if (!FfFileSize(tmpZip, sz)) {
        DeleteFileW(tmpZip.c_str());
        why = "下载文件不可读";
        return false;
    }
    if (cfg.expectSize > 0 && sz != cfg.expectSize) {
        DeleteFileW(tmpZip.c_str());
        why = "字节数不符: 期望 " + std::to_string(cfg.expectSize) +
              " 实际 " + std::to_string(sz);
        return false;
    }
    std::string expect = cfg.sha256;
    for (size_t i = 0; i < expect.size(); ++i) {
        if (expect[i] >= 'a' && expect[i] <= 'f') expect[i] = (char)(expect[i] - 'a' + 'A');
    }
    if (!expect.empty()) {
        if (shaGot.empty()) {
            why = "SHA256 校验不可用（BCrypt 缺失），已退化为仅校验字节数";
        } else if (shaGot != expect) {
            DeleteFileW(tmpZip.c_str());
            why = "SHA256 不符: 期望 " + expect + " 实际 " + shaGot;
            return false;
        }
    }

    // 解压器前置: 下载与校验通过后, 先把 7z 备好, 再进入解压。
    //   - 本机已有(服务目录 7zip\7z.exe 或 Program Files 下的 7-Zip) -> 直接复用, 不联网下载
    //   - 只有缺失时(或 sevenzip_force_install=1)才下载安装包并静默安装
    //   这样页面的阶段顺序是 下载 -> 安装 7-Zip -> 解压, 不会再出现
    //   "先报解压中、随后才弹出安装 7-Zip" 的错位。
    std::wstring z7;
    std::string z7why;
    if (!FfInstall7z(baseDir, cfg, progress, user, z7, z7why)) {
        z7.clear();     // 7z 通道不可用也不中断: 交给 FfExtractZip 走 tar / PowerShell 兜底
    }

    if (progress) progress(100, "解压中", user);
    if (FfDirExists(tmpDir)) FfRemoveTree(tmpDir);
    if (!FfExtractZip(tmpZip, tmpDir, baseDir, z7, why)) {
        DeleteFileW(tmpZip.c_str());
        return false;
    }

    std::wstring binSrc;
    if (!FfFindBinDir(tmpDir, binSrc, 4)) {
        DeleteFileW(tmpZip.c_str());
        FfRemoveTree(tmpDir);
        why = "解压结果里找不到 bin\\ffmpeg.exe";
        return false;
    }
    if (!FfInstallBin(binSrc, baseDir, why)) {
        DeleteFileW(tmpZip.c_str());
        FfRemoveTree(tmpDir);
        return false;
    }

    DeleteFileW(tmpZip.c_str());
    FfRemoveTree(tmpDir);

    // manifest：记录版本与校验值，便于排查
    {
        std::wstring mf = baseDir + L"ffmpeg\\manifest.json";
        HANDLE h = CreateFileW(mf.c_str(), GENERIC_WRITE, 0, NULL,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            std::string js = "{\"size\":" + std::to_string(sz) +
                             ",\"sha256\":\"" + shaGot + "\",\"source\":\"" +
                             (ghFirst ? "github-first" : "gitee-first") + "\"}\r\n";
            DWORD wr = 0;
            WriteFile(h, js.data(), (DWORD)js.size(), &wr, NULL);
            CloseHandle(h);
        }
    }

    if (BqmsFFProbe(baseDir, exePath, why)) {
        if (progress) progress(100, "就绪", user);
        return true;
    }
    why = "安装后探测仍失败: " + why;
    return false;
}

// ----------------------------------------------------------------------------
// [7] 解码源实现
// ----------------------------------------------------------------------------
struct BqmsFFSource::Impl {
    HANDLE             proc   = NULL;
    HANDLE             thread = NULL;
    HANDLE             pipe   = NULL;       // 读端
    volatile LONG      stop   = 0;
    volatile LONG      ended  = 0;          // 子进程退出且管道已排空
    CRITICAL_SECTION   cs;
    bool               csInit = false;
    std::vector<short> ring;
    size_t             head  = 0;           // 读位置（short 下标）
    size_t             tail  = 0;           // 写位置
    size_t             count = 0;           // 已存 short 数
};

BqmsFFSource::BqmsFFSource() : impl_(NULL), file_(), exe_() {}

BqmsFFSource::~BqmsFFSource() { Close(); }

static DWORD WINAPI FfReaderProc(LPVOID param) {
    BqmsFFSource::Impl* im = (BqmsFFSource::Impl*)param;
    std::vector<short> buf(8192);           // 一次最多读 16KB PCM
    while (InterlockedCompareExchange(&im->stop, 0, 0) == 0) {
        DWORD got = 0;
        BOOL ok = ReadFile(im->pipe, &buf[0], (DWORD)(buf.size() * sizeof(short)), &got, NULL);
        if (!ok || got < 2) { InterlockedExchange(&im->ended, 1); break; }

        size_t shorts = (size_t)(got / sizeof(short));
        size_t off = 0;
        while (off < shorts) {
            EnterCriticalSection(&im->cs);
            size_t space = im->ring.size() - im->count;
            size_t put = shorts - off;
            if (put > space) put = space;
            for (size_t k = 0; k < put; ++k) {
                im->ring[im->tail] = buf[off + k];
                im->tail = (im->tail + 1) % im->ring.size();
            }
            im->count += put;
            LeaveCriticalSection(&im->cs);

            off += put;
            if (off < shorts) {
                // 缓冲已满（播放端还没消费），等一会儿形成背压
                if (InterlockedCompareExchange(&im->stop, 0, 0) != 0) break;
                Sleep(5);
            }
        }
    }
    return 0;
}

bool BqmsFFSource::StartAt(long long ms, std::string& err) {
    err.clear();
    Close();

    if (file_.empty() || exe_.empty()) { err = "解码源参数为空"; return false; }
    if (!FfFileExists(exe_)) { err = "ffmpeg.exe 不存在: " + FfW2U(exe_); return false; }
    if (!FfFileExists(file_)) { err = "媒体文件不存在"; return false; }

    Impl* im = new (std::nothrow) Impl();
    if (!im) { err = "内存不足"; return false; }
    im->ring.resize(131072);                // 256KB PCM ≈ 1.48s(44.1k/2ch/16bit)
    InitializeCriticalSection(&im->cs);
    im->csInit = true;

    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        DeleteCriticalSection(&im->cs);
        delete im;
        err = "创建管道失败 err=" + std::to_string((int)GetLastError());
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    im->pipe = rd;

    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    wchar_t num[64];
    _snwprintf_s(num, _countof(num), _TRUNCATE, L"%.3f", (double)ms / 1000.0);
    std::wstring cmd = FfQuote(exe_)
        + L" -hide_banner -loglevel quiet -nostdin -nostats"
        + L" -ss " + num
        + L" -i " + FfQuote(file_)
        + L" -vn -sn -dn -map 0:a:0"
        + L" -f s16le -acodec pcm_s16le -ar 44100 -ac 2 pipe:1";

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput  = (hNul != INVALID_HANDLE_VALUE) ? hNul : NULL;
    si.hStdOutput = wr;
    si.hStdError  = (hNul != INVALID_HANDLE_VALUE) ? hNul : NULL;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    std::wstring cmdCopy = cmd;
    BOOL ok = CreateProcessW(NULL, &cmdCopy[0], NULL, NULL, TRUE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);                        // 父进程不持有写端，子进程退出即断流
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);

    if (!ok) {
        DWORD ec = GetLastError();
        CloseHandle(rd);
        DeleteCriticalSection(&im->cs);
        delete im;
        err = "启动 ffmpeg 失败 err=" + std::to_string((int)ec);
        return false;
    }

    CloseHandle(pi.hThread);
    im->proc = pi.hProcess;
    impl_ = im;

    im->thread = CreateThread(NULL, 0, FfReaderProc, im, 0, NULL);
    if (!im->thread) {
        TerminateProcess(im->proc, 1);
        CloseHandle(im->proc);
        CloseHandle(im->pipe);
        DeleteCriticalSection(&im->cs);
        delete im;
        impl_ = NULL;
        err = "解码线程创建失败";
        return false;
    }

    eof = false;
    sr = 44100;
    ch = 2;
    ClearPending();
    return true;
}

bool BqmsFFSource::Open(const std::wstring& file, const std::wstring& exe, std::string& err) {
    file_ = file;
    exe_  = exe;
    return StartAt(0, err);
}

bool BqmsFFSource::SeekMs(long long ms, std::string& err) {
    if (ms < 0) ms = 0;
    return StartAt(ms, err);
}

bool BqmsFFSource::IsOpen() const {
    return impl_ != nullptr;
}

int BqmsFFSource::Read(short* out, int framesWant) {
    if (!out || framesWant <= 0) return 0;
    Impl* im = impl_;
    if (!im) { eof = true; return 0; }

    const size_t needShorts = (size_t)framesWant * 2;
    size_t have = 0;

    EnterCriticalSection(&im->cs);
    size_t avail = im->count;
    if (avail > needShorts) avail = needShorts;
    for (size_t k = 0; k < avail; ++k) {
        out[have + k] = im->ring[im->head];
        im->head = (im->head + 1) % im->ring.size();
    }
    im->count -= avail;
    have = avail;
    const size_t left = im->count;
    LeaveCriticalSection(&im->cs);

    if (have == 0) {
        // 关键：无数据时立即返回，绝不在此等待（调用方持全局锁）
        if (InterlockedCompareExchange(&im->ended, 0, 0) != 0 && left == 0) eof = true;
        return 0;
    }
    return (int)(have / 2);
}

void BqmsFFSource::ClearPending() {
    if (impl_) {
        EnterCriticalSection(&impl_->cs);
        impl_->head = impl_->tail = impl_->count = 0;
        LeaveCriticalSection(&impl_->cs);
    }
    eof = false;
}

void BqmsFFSource::Close() {
    Impl* im = impl_;
    impl_ = NULL;
    if (!im) { eof = false; return; }

    InterlockedExchange(&im->stop, 1);
    if (im->proc) {
        TerminateProcess(im->proc, 1);      // 子进程死 -> 管道写端关闭 -> ReadFile 返回
    }
    if (im->thread) {
        DWORD wr = WaitForSingleObject(im->thread, 800);
        if (wr == WAIT_TIMEOUT) {
            if (im->pipe) { CloseHandle(im->pipe); im->pipe = NULL; }
            WaitForSingleObject(im->thread, 300);
        }
        CloseHandle(im->thread);
        im->thread = NULL;
    }
    if (im->pipe) { CloseHandle(im->pipe); im->pipe = NULL; }
    if (im->proc) { CloseHandle(im->proc); im->proc = NULL; }
    if (im->csInit) DeleteCriticalSection(&im->cs);
    delete im;

    eof = false;
}
