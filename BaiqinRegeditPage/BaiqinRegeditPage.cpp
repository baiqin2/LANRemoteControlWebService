// ============================================================================
// BaiqinRegeditPage.cpp
// 柏钦远控 - 注册表编辑器子站 DLL 扩展库
//   - 被 LANRemoteControlWebService.exe 动态 LoadLibrary 加载
//   - 缺失时主服务自动降级: /BaiqinRegedit 返回兜底提示页, 不影响主服务运行
//   - 导出: BaiqinRegedit_Init / BaiqinRegedit_GetPage / BaiqinRegedit_Api
//   - 生成 /BaiqinRegedit 注册表编辑器子站 HTML (含返回按钮)
//   - 进入网站后自动加载枚举注册表项 (五个根键 -> 逐级浏览)
//   - 搜索定位: 顶部地址栏 (对齐注册表编辑器地址栏效果)
//       输入/粘贴路径回车或点"定位"直接跳转, 支持 计算机\ 前缀、
//       根键全名/缩写、正反斜杠、带引号路径; 定位失败自动回退
//       另附当前页实时过滤框 (子项/键值, Esc 清空)
//   - 修改键值后点击"保存"按钮即自动写入注册表项
//   - 不开放新端口, 复用主远控端口 7281, 以 /BaiqinRegedit 路径区分
//   - API 通道: POST /BaiqinRegedit/api (表单编码: action/path/name/type/data)
// 开发环境: VS2022 x64 Release, 纯 Win32, 无 MFC/Qt (双兼容 g++/MinGW 语法检查)
// 链接依赖: advapi32.lib (注册表 API)
// ============================================================================

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>
#include <sstream>
#include <utility>

// 避免与 windows.h 冲突的宏
#undef min
#undef max

// 强制字符串字面量以 UTF-8 编码存储(执行字符集), 避免浏览器接收 GBK 字节后按 UTF-8 解析产生乱码
#pragma execution_character_set("utf-8")

#pragma comment(lib, "advapi32.lib")

// ============================================================================
// DLL 入口
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
    (void)hModule; (void)dwReason; (void)lpReserved;
    return TRUE;
}

// ============================================================================
// 常量与工具函数
// ============================================================================
namespace bqr {

// 值数据读取上限(字节): 超过则只显示前缀并禁用在线编辑, 防止超大值卡死页面
static const int  MAX_DATA_READ   = 65536;
// 值数据展示上限(转成显示字符串后): 超过则标记 trunc, 禁用保存避免写坏原值
static const int  MAX_DATA_SHOW   = 4096;
// 二进制展示上限(字节)
static const int  MAX_BIN_SHOW    = 1024;
// 子项枚举上限
static const int  MAX_KEYS_LIST   = 2000;
// 键值枚举上限
static const int  MAX_VALUES_LIST = 1000;

// ---------------- UTF-8 / UTF-16 转换 ----------------
static std::wstring Utf8ToWide(const char* s, int cbLen) {
    std::wstring w;
    if (!s || cbLen <= 0) return w;
    int need = MultiByteToWideChar(CP_UTF8, 0, s, cbLen, NULL, 0);
    if (need <= 0) return w;
    w.resize((size_t)need);
    MultiByteToWideChar(CP_UTF8, 0, s, cbLen, &w[0], need);
    return w;
}
static std::string WideToUtf8(const wchar_t* s, int cchLen) {
    std::string u;
    if (!s || cchLen < 0) return u;
    if (cchLen == 0) return u;
    int need = WideCharToMultiByte(CP_UTF8, 0, s, cchLen, NULL, 0, NULL, NULL);
    if (need <= 0) return u;
    u.resize((size_t)need);
    WideCharToMultiByte(CP_UTF8, 0, s, cchLen, &u[0], need, NULL, NULL);
    return u;
}

// ---------------- JSON 辅助 ----------------
// 将 UTF-8 字符串转成带引号且转义安全的 JSON 字符串(允许原样输出 UTF-8 多字节字符)
static std::string JsonStr(const std::string& utf8) {
    std::string o = "\"";
    for (size_t i = 0; i < utf8.size(); ++i) {
        unsigned char c = (unsigned char)utf8[i];
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\b': o += "\\b";  break;
            case '\f': o += "\\f";  break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if (c < 0x20) {
                    char tmp[8];
                    snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned int)c);
                    o += tmp;
                } else {
                    o += (char)c;
                }
                break;
        }
    }
    o += "\"";
    return o;
}
static std::string JsonStrW(const wchar_t* ws, int cchLen) {
    if (ws && cchLen < 0) cchLen = (int)wcslen(ws); // -1 表示以 NUL 结尾
    return JsonStr(WideToUtf8(ws, cchLen));
}

// ---------------- 路径解析 ----------------
struct RootEntry {
    const wchar_t* alias;   // 短名, 如 HKLM
    const wchar_t* full;    // 全名, 如 HKEY_LOCAL_MACHINE
    HKEY           key;
};
static const RootEntry ROOTS[] = {
    { L"HKLM", L"HKEY_LOCAL_MACHINE",  HKEY_LOCAL_MACHINE  },
    { L"HKCU", L"HKEY_CURRENT_USER",   HKEY_CURRENT_USER   },
    { L"HKCR", L"HKEY_CLASSES_ROOT",   HKEY_CLASSES_ROOT   },
    { L"HKU",  L"HKEY_USERS",          HKEY_USERS          },
    { L"HKCC", L"HKEY_CURRENT_CONFIG", HKEY_CURRENT_CONFIG },
};
static const int ROOT_COUNT = (int)(sizeof(ROOTS) / sizeof(ROOTS[0]));

// path 形如 "HKLM\SOFTWARE\Microsoft" (wchar)
// 返回 true 时 root=根键句柄, subkey=剩余子键路径, rootLabel=根键短名
static bool ParsePath(const std::wstring& path, HKEY* root, std::wstring& subkey, std::wstring& rootLabel) {
    if (path.empty()) return false;
    size_t slash = path.find(L'\\');
    std::wstring head = (slash == std::wstring::npos) ? path : path.substr(0, slash);
    std::wstring rest = (slash == std::wstring::npos) ? L""   : path.substr(slash + 1);
    for (int i = 0; i < ROOT_COUNT; ++i) {
        if (_wcsicmp(head.c_str(), ROOTS[i].alias) == 0 || _wcsicmp(head.c_str(), ROOTS[i].full) == 0) {
            *root = ROOTS[i].key;
            subkey = rest;
            rootLabel = ROOTS[i].alias;
            return true;
        }
    }
    return false;
}

// ---------------- 表单解析 (action=list&path=...) ----------------
static std::string UrlDecode(const std::string& s) {
    std::string o; o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '+') o += ' ';
        else if (c == '%' && i + 2 < s.size()) {
            auto hx = [](char ch)->int {
                if (ch >= '0' && ch <= '9') return ch - '0';
                if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                return -1;
            };
            int h1 = hx(s[i + 1]);
            int h2 = hx(s[i + 2]);
            if (h1 >= 0 && h2 >= 0) { o += (char)((h1 << 4) | h2); i += 2; }
            else o += c;
        }
        else o += c;
    }
    return o;
}
typedef std::vector< std::pair<std::string, std::string> > FormFields;
static void ParseForm(const std::string& body, FormFields& out) {
    out.clear();
    size_t pos = 0;
    while (pos < body.size()) {
        size_t amp = body.find('&', pos);
        if (amp == std::string::npos) amp = body.size();
        std::string pair = body.substr(pos, amp - pos);
        pos = amp + 1;
        if (pair.empty()) continue;
        size_t eq = pair.find('=');
        std::string k = (eq == std::string::npos) ? pair : pair.substr(0, eq);
        std::string v = (eq == std::string::npos) ? ""    : pair.substr(eq + 1);
        out.push_back(std::make_pair(UrlDecode(k), UrlDecode(v)));
    }
}
static const std::string* GetField(const FormFields& f, const char* key) {
    for (size_t i = 0; i < f.size(); ++i) {
        if (f[i].first == key) return &f[i].second;
    }
    return NULL;
}

// ---------------- 值类型 ----------------
static const char* TypeName(DWORD t) {
    switch (t) {
        case REG_SZ:             return "REG_SZ";
        case REG_EXPAND_SZ:      return "REG_EXPAND_SZ";
        case REG_BINARY:         return "REG_BINARY";
        case REG_DWORD:          return "REG_DWORD";
        case REG_DWORD_BIG_ENDIAN: return "REG_DWORD_BIG_ENDIAN";
        case REG_LINK:           return "REG_LINK";
        case REG_MULTI_SZ:       return "REG_MULTI_SZ";
        case REG_QWORD:          return "REG_QWORD";
        default:                 return "REG_UNKNOWN";
    }
}

// ---------------- 值数据 -> 显示字符串 (UTF-8) ----------------
// trunc 返回 1 表示数据被截断展示, 前端将禁用该值的在线保存
static std::string ValueToDisplay(DWORD type, const BYTE* data, DWORD cbData, int* trunc) {
    *trunc = 0;
    std::string disp;
    char num[32];
    switch (type) {
        case REG_SZ:
        case REG_EXPAND_SZ: {
            DWORD cch = cbData / sizeof(wchar_t);
            if (cch > 0) cch--; // 去掉结尾 NUL
            // 重新以 NUL 结尾安全扫描
            const wchar_t* ws = (const wchar_t*)data;
            DWORD real = 0;
            while (real < cch && ws[real] != 0) ++real;
            if ((int)real > MAX_DATA_SHOW) {
                disp = WideToUtf8(ws, MAX_DATA_SHOW);
                *trunc = 1;
            } else {
                disp = WideToUtf8(ws, (int)real);
            }
            break;
        }
        case REG_DWORD: {
            if (cbData < 4) return "";
            unsigned int v = 0;
            memcpy(&v, data, 4);
            snprintf(num, sizeof(num), "%u", v);
            disp = num;
            break;
        }
        case REG_DWORD_BIG_ENDIAN: {
            if (cbData < 4) return "";
            unsigned int v = ((unsigned int)data[0] << 24) | ((unsigned int)data[1] << 16)
                           | ((unsigned int)data[2] << 8)  | (unsigned int)data[3];
            snprintf(num, sizeof(num), "%u", v);
            disp = num;
            break;
        }
        case REG_QWORD: {
            if (cbData < 8) return "";
            unsigned long long v = 0;
            memcpy(&v, data, 8);
            snprintf(num, sizeof(num), "%llu", v);
            disp = num;
            break;
        }
        case REG_BINARY:
        case REG_LINK:
        default: {
            // 二进制按十六进制展示, 其余未知类型也按二进制展示
            DWORD n = cbData;
            if (n > (DWORD)MAX_BIN_SHOW) { n = (DWORD)MAX_BIN_SHOW; *trunc = 1; }
            static const char* HEXC = "0123456789ABCDEF";
            for (DWORD i = 0; i < n; ++i) {
                if (i > 0) disp += ' ';
                disp += HEXC[(data[i] >> 4) & 0xF];
                disp += HEXC[data[i] & 0xF];
            }
            break;
        }
        case REG_MULTI_SZ: {
            // 多段字符串: 段间 \0, 段落以 \n 连接展示
            const wchar_t* ws = (const wchar_t*)data;
            DWORD cch = cbData / sizeof(wchar_t);
            std::wstring joined;
            DWORD i = 0;
            while (i < cch) {
                std::wstring seg;
                while (i < cch && ws[i] != 0) { seg += ws[i]; ++i; }
                ++i; // 跳过段尾 NUL
                if (seg.empty() && i >= cch) break; // 结尾双 NUL
                if (!joined.empty()) joined += L'\n';
                joined += seg;
                if ((int)joined.size() > MAX_DATA_SHOW) { *trunc = 1; break; }
            }
            disp = WideToUtf8(joined.c_str(), (int)joined.size());
            if ((int)disp.size() > MAX_DATA_SHOW) *trunc = 1;
            break;
        }
    }
    return disp;
}

// ---------------- 显示字符串 -> 值数据 (写入用) ----------------
static bool DisplayToValue(DWORD type, const std::string& dataUtf8,
                           std::vector<BYTE>& out, std::string& err) {
    out.clear();
    switch (type) {
        case REG_SZ:
        case REG_EXPAND_SZ: {
            std::wstring w = Utf8ToWide(dataUtf8.c_str(), (int)dataUtf8.size());
            out.resize((w.size() + 1) * sizeof(wchar_t));
            if (!out.empty()) memcpy(&out[0], w.c_str(), out.size());
            return true;
        }
        case REG_DWORD: {
            const char* s = dataUtf8.c_str();
            while (*s == ' ') ++s;
            char* end = NULL;
            unsigned long v = strtoul(s, &end, 0);
            if (end == s) { err = "DWORD 值格式无效(请输入十进制或 0x 十六进制)"; return false; }
            DWORD d = (DWORD)v;
            out.resize(4);
            memcpy(&out[0], &d, 4);
            return true;
        }
        case REG_DWORD_BIG_ENDIAN: {
            const char* s = dataUtf8.c_str();
            while (*s == ' ') ++s;
            char* end = NULL;
            unsigned long v = strtoul(s, &end, 0);
            if (end == s) { err = "DWORD 值格式无效(请输入十进制或 0x 十六进制)"; return false; }
            DWORD d = (DWORD)v;
            out.resize(4);
            out[0] = (BYTE)((d >> 24) & 0xFF);
            out[1] = (BYTE)((d >> 16) & 0xFF);
            out[2] = (BYTE)((d >> 8)  & 0xFF);
            out[3] = (BYTE)(d & 0xFF);
            return true;
        }
        case REG_QWORD: {
            const char* s = dataUtf8.c_str();
            while (*s == ' ') ++s;
            char* end = NULL;
            unsigned long long v = strtoull(s, &end, 0);
            if (end == s) { err = "QWORD 值格式无效(请输入十进制或 0x 十六进制)"; return false; }
            unsigned long long q = v;
            out.resize(8);
            memcpy(&out[0], &q, 8);
            return true;
        }
        case REG_BINARY:
        case REG_LINK:
        default: {
            // 容错解析十六进制: 忽略空格/制表/逗号/连字符
            static const char* HEXC = "0123456789abcdefABCDEF";
            std::string hex;
            for (size_t i = 0; i < dataUtf8.size(); ++i) {
                char c = dataUtf8[i];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == '-') continue;
                if (strchr(HEXC, c)) hex += (char)tolower((unsigned char)c);
                else { err = "二进制数据包含非法字符(只允许十六进制与空白)"; return false; }
            }
            if (hex.size() % 2 != 0) { err = "二进制数据长度必须为偶数个十六进制字符"; return false; }
            out.resize(hex.size() / 2);
            for (size_t i = 0; i < out.size(); ++i) {
                auto hx = [](char ch)->int {
                    if (ch >= '0' && ch <= '9') return ch - '0';
                    return ch - 'a' + 10;
                };
                out[i] = (BYTE)((hx(hex[i * 2]) << 4) | hx(hex[i * 2 + 1]));
            }
            return true;
        }
        case REG_MULTI_SZ: {
            // 按 \n 拆分为多段字符串
            std::wstring w = Utf8ToWide(dataUtf8.c_str(), (int)dataUtf8.size());
            std::vector<std::wstring> segs;
            std::wstring cur;
            for (size_t i = 0; i < w.size(); ++i) {
                if (w[i] == L'\n') { segs.push_back(cur); cur.clear(); }
                else if (w[i] != L'\r') { cur += w[i]; }
            }
            segs.push_back(cur);
            size_t cch = 1; // 结尾 NUL
            for (size_t i = 0; i < segs.size(); ++i) cch += segs[i].size() + 1;
            std::wstring buf;
            buf.reserve(cch);
            for (size_t i = 0; i < segs.size(); ++i) {
                buf += segs[i];
                buf += L'\0';
            }
            buf += L'\0';
            out.resize(buf.size() * sizeof(wchar_t));
            if (!out.empty()) memcpy(&out[0], buf.c_str(), out.size());
            return true;
        }
    }
}

// ---------------- 错误码 -> 提示 ----------------
static std::string ErrText(const char* prefix, DWORD err) {
    char buf[160];
    if (err == ERROR_FILE_NOT_FOUND)      snprintf(buf, sizeof(buf), "%s (路径不存在)", prefix);
    else if (err == ERROR_ACCESS_DENIED)  snprintf(buf, sizeof(buf), "%s (拒绝访问, 请以管理员身份运行主服务)", prefix);
    else if (err == ERROR_MORE_DATA)      snprintf(buf, sizeof(buf), "%s (数据过大)", prefix);
    else                                  snprintf(buf, sizeof(buf), "%s (错误码 %lu)", prefix, (unsigned long)err);
    return JsonStr(buf);
}

// ---------------- 注册表打开/关闭 ----------------
static LSTATUS OpenRead(HKEY root, const std::wstring& subkey, HKEY* h) {
    return RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, h);
}
static LSTATUS OpenWrite(HKEY root, const std::wstring& subkey, HKEY* h) {
    return RegOpenKeyExW(root, subkey.c_str(), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, h);
}

// ============================================================================
// API: action=list  枚举子项与键值
// ============================================================================
static std::string ApiList(const FormFields& f) {
    const std::string* pPath = GetField(f, "path");
    std::string pathUtf8 = pPath ? *pPath : "";

    std::ostringstream o;
    o << "{\"ok\":1";

    // 根目录: 返回五个根键
    if (pathUtf8.empty()) {
        o << ",\"path\":\"\"";
        o << ",\"keys\":[";
        for (int i = 0; i < ROOT_COUNT; ++i) {
            if (i > 0) o << ",";
            o << JsonStrW(ROOTS[i].alias, -1);
        }
        o << "],\"values\":[],\"keysTrunc\":0,\"valsTrunc\":0}";
        return o.str();
    }

    std::wstring path = Utf8ToWide(pathUtf8.c_str(), (int)pathUtf8.size());
    HKEY root = NULL;
    std::wstring subkey, rootLabel;
    if (!ParsePath(path, &root, subkey, rootLabel)) {
        return "{\"ok\":0,\"err\":\"\u65e0\u6548\u7684\u6ce8\u518c\u8868\u6839\u952e\u8def\u5f84\"}";
    }

    HKEY h = NULL;
    LSTATUS st = OpenRead(root, subkey, &h);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u6253\u5f00\u6ce8\u518c\u8868\u9879\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }

    DWORD subkeyCount = 0, maxSubkeyLen = 0;
    DWORD valueCount = 0, maxValueNameLen = 0, maxValueDataLen = 0;
    RegQueryInfoKeyW(h, NULL, NULL, NULL,
                     &subkeyCount, &maxSubkeyLen, NULL,
                     &valueCount, &maxValueNameLen, &maxValueDataLen, NULL, NULL);

    // ---- 枚举子项 ----
    std::vector<std::wstring> keys;
    bool keysTrunc = false;
    if (maxSubkeyLen > 0 && maxSubkeyLen < 1024) {
        std::vector<wchar_t> nameBuf(maxSubkeyLen + 1, 0);
        for (DWORD i = 0; i < subkeyCount; ++i) {
            if ((int)keys.size() >= MAX_KEYS_LIST) { keysTrunc = true; break; }
            DWORD cch = (DWORD)nameBuf.size();
            FILETIME ft;
            st = RegEnumKeyExW(h, i, &nameBuf[0], &cch, NULL, NULL, NULL, &ft);
            if (st != ERROR_SUCCESS) break;
            keys.push_back(std::wstring(&nameBuf[0], cch));
        }
    } else if (subkeyCount > 0) {
        keysTrunc = true; // 名称超长视为不可展示
    }

    // ---- 枚举键值 ----
    std::ostringstream vals;
    bool valsTrunc = false;
    int valCountOut = 0;
    size_t nameCap = (maxValueNameLen > 0 && maxValueNameLen < 16384) ? (size_t)maxValueNameLen + 1 : 256;
    std::vector<wchar_t> vnameBuf(nameCap, 0);
    std::vector<BYTE> dataBuf(maxValueDataLen > 0 ? maxValueDataLen + 4 : 64, 0);
    vals << "[";
    for (DWORD i = 0; i < valueCount; ++i) {
        if (valCountOut >= MAX_VALUES_LIST) { valsTrunc = true; break; }
        DWORD cch = (DWORD)vnameBuf.size();
        DWORD type = 0;
        DWORD cbData = (DWORD)dataBuf.size();
        st = RegEnumValueW(h, i, &vnameBuf[0], &cch, NULL, &type, &dataBuf[0], &cbData);
        if (st != ERROR_SUCCESS && st != ERROR_MORE_DATA) break;
        bool dataTrunc = false;
        if (st == ERROR_MORE_DATA) {
            // 数据超过预分配(极罕见): 只读前缀并标记不可编辑
            cbData = (DWORD)dataBuf.size();
            dataTrunc = true;
        }
        std::string nameUtf8 = WideToUtf8(&vnameBuf[0], (int)cch);
        int showTrunc = 0;
        std::string disp = dataTrunc ? std::string() : ValueToDisplay(type, &dataBuf[0], cbData, &showTrunc);
        if (valCountOut > 0) vals << ",";
        vals << "{\"name\":" << JsonStr(nameUtf8)
             << ",\"type\":" << (unsigned int)type
             << ",\"len\":" << (unsigned int)cbData
             << ",\"data\":" << JsonStr(disp)
             << ",\"trunc\":" << ((dataTrunc || showTrunc) ? 1 : 0)
             << "}";
        ++valCountOut;
    }
    vals << "]";
    RegCloseKey(h);

    // ---- 组装 JSON ----
    o << ",\"path\":" << JsonStr(pathUtf8);
    o << ",\"keys\":[";
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i > 0) o << ",";
        o << JsonStrW(keys[i].c_str(), (int)keys[i].size());
    }
    o << "]";
    o << ",\"keysTrunc\":" << (keysTrunc ? 1 : 0);
    o << ",\"values\":" << vals.str();
    o << ",\"valsTrunc\":" << (valsTrunc ? 1 : 0);
    o << "}";
    return o.str();
}

// ============================================================================
// API: action=save  写入键值 (新建值与修改值共用 RegSetValueExW)
// ============================================================================
static std::string ApiSave(const FormFields& f) {
    const std::string* pPath = GetField(f, "path");
    const std::string* pName = GetField(f, "name");
    const std::string* pType = GetField(f, "type");
    const std::string* pData = GetField(f, "data");
    if (!pPath || pPath->empty()) return "{\"ok\":0,\"err\":\"\u7f3a\u5c11 path \u53c2\u6570\"}";
    if (!pType)                   return "{\"ok\":0,\"err\":\"\u7f3a\u5c11 type \u53c2\u6570\"}";
    DWORD type = (DWORD)strtoul(pType->c_str(), NULL, 10);
    std::string name = pName ? *pName : "";      // 空名 = 默认值
    std::string data = pData ? *pData : "";

    if (name.size() > 512) return "{\"ok\":0,\"err\":\"\u503c\u540d\u79f0\u8fc7\u957f\"}";
    if (data.size() > (size_t)MAX_DATA_READ * 2) return "{\"ok\":0,\"err\":\"\u6570\u636e\u8fc7\u5927\"}";

    std::wstring path = Utf8ToWide(pPath->c_str(), (int)pPath->size());
    std::wstring wname = Utf8ToWide(name.c_str(), (int)name.size());
    HKEY root = NULL;
    std::wstring subkey, rootLabel;
    if (!ParsePath(path, &root, subkey, rootLabel)) {
        return "{\"ok\":0,\"err\":\"\u65e0\u6548\u7684\u6ce8\u518c\u8868\u6839\u952e\u8def\u5f84\"}";
    }

    std::vector<BYTE> bin;
    std::string perr;
    if (!DisplayToValue(type, data, bin, perr)) {
        return "{\"ok\":0,\"err\":" + JsonStr(perr) + "}";
    }

    HKEY h = NULL;
    LSTATUS st = OpenWrite(root, subkey, &h);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u6253\u5f00\u6ce8\u518c\u8868\u9879\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }
    st = RegSetValueExW(h, wname.c_str(), 0, type,
                        bin.empty() ? (const BYTE*)"" : &bin[0],
                        (DWORD)bin.size());
    RegCloseKey(h);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u5199\u5165\u952e\u503c\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }
    char ok[128];
    snprintf(ok, sizeof(ok), "{\"ok\":1,\"msg\":\"\u5df2\u5199\u5165 %s\"}", TypeName(type));
    return std::string(ok);
}

// ============================================================================
// API: action=delval 删除键值
// ============================================================================
static std::string ApiDelValue(const FormFields& f) {
    const std::string* pPath = GetField(f, "path");
    const std::string* pName = GetField(f, "name");
    if (!pPath || pPath->empty()) return "{\"ok\":0,\"err\":\"\u7f3a\u5c11 path \u53c2\u6570\"}";
    std::string name = pName ? *pName : "";

    std::wstring path = Utf8ToWide(pPath->c_str(), (int)pPath->size());
    std::wstring wname = Utf8ToWide(name.c_str(), (int)name.size());
    HKEY root = NULL;
    std::wstring subkey, rootLabel;
    if (!ParsePath(path, &root, subkey, rootLabel)) {
        return "{\"ok\":0,\"err\":\"\u65e0\u6548\u7684\u6ce8\u518c\u8868\u6839\u952e\u8def\u5f84\"}";
    }
    HKEY h = NULL;
    LSTATUS st = OpenWrite(root, subkey, &h);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u6253\u5f00\u6ce8\u518c\u8868\u9879\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }
    st = RegDeleteValueW(h, wname.c_str());
    RegCloseKey(h);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u5220\u9664\u952e\u503c\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }
    return "{\"ok\":1}";
}

// ============================================================================
// API: action=newkey 新建子项
// ============================================================================
static std::string ApiNewKey(const FormFields& f) {
    const std::string* pPath = GetField(f, "path");
    const std::string* pName = GetField(f, "name");
    if (!pPath || pPath->empty() || !pName || pName->empty())
        return "{\"ok\":0,\"err\":\"\u7f3a\u5c11 path/name \u53c2\u6570\"}";
    if (pName->size() > 512) return "{\"ok\":0,\"err\":\"\u5b50\u9879\u540d\u79f0\u8fc7\u957f\"}";

    std::wstring path = Utf8ToWide(pPath->c_str(), (int)pPath->size());
    std::wstring wname = Utf8ToWide(pName->c_str(), (int)pName->size());
    HKEY root = NULL;
    std::wstring subkey, rootLabel;
    if (!ParsePath(path, &root, subkey, rootLabel)) {
        return "{\"ok\":0,\"err\":\"\u65e0\u6548\u7684\u6ce8\u518c\u8868\u6839\u952e\u8def\u5f84\"}";
    }
    HKEY hNew = NULL;
    std::wstring full = subkey.empty() ? wname : subkey + L"\\" + wname;
    LSTATUS st = RegCreateKeyExW(root, full.c_str(), 0, NULL, REG_OPTION_NON_VOLATILE,
                                 KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, NULL, &hNew, NULL);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u521b\u5efa\u5b50\u9879\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }
    RegCloseKey(hNew);
    return "{\"ok\":1}";
}

// ============================================================================
// API: action=delkey 删除子项 (path=父项路径, name=待删除子项名)
// ============================================================================
static std::string ApiDelKey(const FormFields& f) {
    const std::string* pPath = GetField(f, "path");
    const std::string* pName = GetField(f, "name");
    if (!pPath || pPath->empty() || !pName || pName->empty())
        return "{\"ok\":0,\"err\":\"\u7f3a\u5c11 path/name \u53c2\u6570\"}";

    std::wstring path = Utf8ToWide(pPath->c_str(), (int)pPath->size());
    std::wstring wname = Utf8ToWide(pName->c_str(), (int)pName->size());
    HKEY root = NULL;
    std::wstring subkey, rootLabel;
    if (!ParsePath(path, &root, subkey, rootLabel)) {
        return "{\"ok\":0,\"err\":\"\u65e0\u6548\u7684\u6ce8\u518c\u8868\u6839\u952e\u8def\u5f84\"}";
    }
    // 根键本身不允许删除 (path 为根键且无子路径时拒绝)
    if (subkey.empty() && wname.empty()) {
        return "{\"ok\":0,\"err\":\"\u4e0d\u5141\u8bb8\u5220\u9664\u6839\u952e\"}";
    }
    HKEY h = NULL;
    LSTATUS st = RegOpenKeyExW(root, subkey.c_str(), 0,
                               KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &h);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u6253\u5f00\u7236\u9879\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }
    st = RegDeleteKeyExW(h, wname.c_str(), KEY_WOW64_64KEY, 0);
    RegCloseKey(h);
    if (st != ERROR_SUCCESS) {
        std::string e = ErrText("\u5220\u9664\u5b50\u9879\u5931\u8d25", st);
        return "{\"ok\":0,\"err\":" + e + "}";
    }
    return "{\"ok\":1}";
}

// ============================================================================
// API 统一入口: 解析表单并分发
//   bodyUtf8 : 表单编码请求体 (action=list|save|delval|newkey|delkey&...)
//   out/outSize : 输出缓冲区(JSON)
//   返回: 写入字节数; <0 表示错误
// ============================================================================
static int ApiDispatch(const char* bodyUtf8, char* out, int outSize) {
    if (!bodyUtf8 || !out || outSize <= 0) return -1;
    FormFields f;
    ParseForm(bodyUtf8, f);
    const std::string* act = GetField(f, "action");
    std::string action = act ? *act : "list";

    std::string resp;
    if (action == "list")        resp = ApiList(f);
    else if (action == "save")   resp = ApiSave(f);
    else if (action == "delval") resp = ApiDelValue(f);
    else if (action == "newkey") resp = ApiNewKey(f);
    else if (action == "delkey") resp = ApiDelKey(f);
    else resp = "{\"ok\":0,\"err\":\"\u672a\u77e5\u7684 action\"}";

    if ((int)resp.size() >= outSize) return -2; // 响应过大(正常业务不会发生, 枚举已有上限)
    memcpy(out, resp.c_str(), resp.size());
    out[resp.size()] = '\0';
    return (int)resp.size();
}

// ============================================================================
// 子站页面 HTML (UTF-8)
//   页面加载后自动 POST list 枚举注册表项; 修改后点"保存写入"即写回注册表
// ============================================================================
static int BuildPage(const char* siteNameUtf8, char* buf, int bufSize) {
    if (!buf || bufSize <= 0) return -1;
    const char* site = (siteNameUtf8 && siteNameUtf8[0]) ? siteNameUtf8 : "LAN Remote Control";

    size_t total = 0;
    int n = 0;
    char* p = buf;
    size_t remain = (size_t)bufSize;

    // ---- 1. HTML 头部 + 样式(视觉风格对齐菜单导航子站) ----
    n = _snprintf_s(p, remain, _TRUNCATE,
        "<!DOCTYPE html>\r\n"
        "<html lang=\"zh\">\r\n"
        "<head>\r\n"
        "<meta charset=\"utf-8\">\r\n"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no,viewport-fit=cover\">\r\n"
        "<title>%s - 注册表编辑器</title>\r\n"
        "<link rel=\"icon\" href=\"/favicon.ico?v=2\" type=\"image/x-icon\">\r\n"
        "<style>\r\n"
        "*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent;}\r\n"
        "html,body{background:#0f1115;color:#e8e8e8;font-family:system-ui,-apple-system,sans-serif;min-height:100vh;font-size:14px;}\r\n"
        ".topbar{display:flex;align-items:center;gap:10px;padding:12px 14px;"
        "background:#1a1d24;border-bottom:1px solid #2a2f3a;padding-top:calc(12px + env(safe-area-inset-top,0px));}\r\n"
        ".back{display:flex;align-items:center;gap:6px;padding:8px 14px;border:none;border-radius:20px;"
        "background:#0a84ff;color:#fff;font-size:15px;cursor:pointer;}\r\n"
        ".back:active{transform:scale(0.96);}\r\n"
        ".back svg{width:18px;height:18px;fill:#fff;}\r\n"
        ".title{font-size:17px;font-weight:600;color:#fff;}\r\n"
        ".crumbs{padding:10px 14px;display:flex;flex-wrap:wrap;gap:4px;align-items:center;"
        "font-size:13px;color:#9aa4b2;line-height:1.6;}\r\n"
        ".crumbs .lnk{color:#6cb2ff;cursor:pointer;word-break:break-all;}\r\n"
        ".crumbs .cur{color:#fff;word-break:break-all;}\r\n"
        ".addrbar{display:flex;gap:8px;padding:0 14px 10px;}\r\n"
        ".addrwrap{flex:1;display:flex;align-items:center;min-width:0;background:#fff;"
        "border-radius:10px;padding:0 10px;}\r\n"
        ".addrwrap .glb{color:#0a84ff;font-size:15px;flex-shrink:0;}\r\n"
        "#addr{flex:1;min-width:0;border:none;outline:none;background:transparent;"
        "padding:9px 6px;font-size:13px;font-family:Consolas,monospace;color:#222;}\r\n"
        "#addr::placeholder{color:#9aa4b2;font-family:system-ui,-apple-system,sans-serif;}\r\n"
        "#addrBtn{padding:9px 16px;border:none;border-radius:10px;background:#2563eb;"
        "color:#fff;font-size:13px;cursor:pointer;flex-shrink:0;}\r\n"
        "#addrBtn:active{transform:scale(0.97);}\r\n"
        "#flt{flex:1;min-width:150px;padding:8px 10px;border:1px solid #3a4150;"
        "border-radius:8px;background:#fff;color:#222;font-size:13px;outline:none;}\r\n"
        "#flt:focus{border-color:#0a84ff;}\r\n"
        ".bar{display:flex;gap:8px;padding:0 14px 10px;flex-wrap:wrap;}\r\n"
        ".bar button{padding:8px 12px;border:none;border-radius:8px;background:#1f2530;"
        "color:#dbe2ea;font-size:13px;cursor:pointer;}\r\n"
        ".bar button:active{transform:scale(0.97);}\r\n"
        ".bar button:disabled{opacity:0.4;}\r\n"
        "#notice{margin:0 14px 10px;padding:8px 12px;border-radius:8px;background:#3a2530;"
        "color:#ffb4b4;font-size:13px;display:none;word-break:break-all;}\r\n"
        "#notice.ok{background:#1e3325;color:#a8e6a8;}\r\n"
        ".card{margin:0 14px 14px;background:#fff;border-radius:12px;"
        "box-shadow:0 4px 24px rgba(0,0,0,.22);overflow:hidden;color:#333;}\r\n"
        ".sec{padding:10px 14px;font-weight:bold;font-size:13px;color:#667;"
        "background:#f4f6f9;border-bottom:1px solid #eee;}\r\n"
        ".krow{display:flex;align-items:center;gap:10px;padding:12px 14px;cursor:pointer;font-size:14px;color:#333;}\r\n"
        ".krow:active{background:#f0f4ff;}\r\n"
        ".krow+.krow{border-top:1px solid #f0f0f0;}\r\n"
        ".krow .ic{font-size:17px;width:20px;text-align:center;}\r\n"
        ".vrow{padding:12px 14px;border-top:1px solid #f0f0f0;}\r\n"
        ".vrow .vname{font-weight:600;font-size:14px;color:#222;word-break:break-all;}\r\n"
        ".vrow .vmeta{font-size:12px;color:#889;margin:2px 0 6px;}\r\n"
        ".vrow input,.vrow textarea{width:100%%;border:1px solid #ccc;border-radius:8px;padding:8px;"
        "font-family:Consolas,monospace;font-size:13px;color:#222;background:#fafbfc;}\r\n"
        ".vrow textarea{height:64px;resize:vertical;}\r\n"
        ".vrow input:disabled,.vrow textarea:disabled{background:#f0f0f0;color:#999;}\r\n"
        ".vrow .vact{display:flex;gap:8px;margin-top:8px;}\r\n"
        ".vrow .vact button{flex:1;padding:8px 0;border:none;border-radius:8px;font-size:13px;cursor:pointer;}\r\n"
        ".sa{background:#2563eb;color:#fff;}\r\n"
        ".da{background:#fee2e2;color:#b91c1c;}\r\n"
        ".nvform{display:none;padding:12px 14px;border-top:1px solid #eee;background:#fbfcfe;}\r\n"
        ".nvform input,.nvform select{width:100%%;border:1px solid #ccc;border-radius:8px;"
        "padding:8px;font-size:13px;margin-bottom:8px;background:#fff;}\r\n"
        ".nvform .go{background:#2563eb;color:#fff;border:none;border-radius:8px;"
        "padding:9px 0;width:100%%;font-size:14px;cursor:pointer;}\r\n"
        ".empty{padding:16px;text-align:center;color:#99a;font-size:13px;}\r\n"
        "</style>\r\n"
        "</head>\r\n"
        "<body>\r\n"
        "<div class=\"topbar\">\r\n"
        "  <button class=\"back\" id=\"backBtn\">\r\n"
        "    <svg viewBox=\"0 0 24 24\"><path d=\"M15.4 7.4L14 6l-6 6 6 6 1.4-1.4L10.8 12z\"/></svg>\r\n"
        "    返回\r\n"
        "  </button>\r\n"
        "  <span class=\"title\">&#127760; %s · 注册表编辑器</span>\r\n"
        "</div>\r\n"
        "<div class=\"crumbs\" id=\"crumbs\"></div>\r\n"
        "<div class=\"addrbar\">\r\n"
        "  <div class=\"addrwrap\">\r\n"
        "    <span class=\"glb\">&#127760;</span>\r\n"
        "    <input id=\"addr\" spellcheck=\"false\" autocomplete=\"off\" "
        "placeholder=\"输入或粘贴注册表路径, 回车定位 (如 计算机\\HKLM\\SOFTWARE 或 HKLM\\SOFTWARE)\">\r\n"
        "  </div>\r\n"
        "  <button id=\"addrBtn\">定位</button>\r\n"
        "</div>\r\n"
        "<div class=\"bar\">\r\n"
        "  <button id=\"bRefresh\">&#128260; 刷新</button>\r\n"
        "  <button id=\"bNewKey\">&#128193;+ 新建项</button>\r\n"
        "  <button id=\"bNewVal\">&#127991;+ 新建值</button>\r\n"
        "  <input id=\"flt\" spellcheck=\"false\" autocomplete=\"off\" "
        "placeholder=\"&#128269; 过滤当前页(子项/键值), Esc 清空\">\r\n"
        "</div>\r\n"
        "<div id=\"notice\"></div>\r\n"
        "<div class=\"card\">\r\n"
        "  <div class=\"sec\">子项 (点击进入)</div>\r\n"
        "  <div id=\"keys\"></div>\r\n"
        "</div>\r\n"
        "<div class=\"card\">\r\n"
        "  <div class=\"sec\">键值 (修改后点击保存写入注册表)</div>\r\n"
        "  <div id=\"vals\"></div>\r\n"
        "  <div class=\"nvform\" id=\"nvform\">\r\n"
        "    <input id=\"nvName\" placeholder=\"值名称 (留空 = 默认值)\">\r\n"
        "    <select id=\"nvType\">\r\n"
        "      <option value=\"1\">REG_SZ (字符串)</option>\r\n"
        "      <option value=\"2\">REG_EXPAND_SZ (可扩展字符串)</option>\r\n"
        "      <option value=\"4\">REG_DWORD (32位数字)</option>\r\n"
        "      <option value=\"11\">REG_QWORD (64位数字)</option>\r\n"
        "      <option value=\"3\">REG_BINARY (二进制/十六进制)</option>\r\n"
        "      <option value=\"7\">REG_MULTI_SZ (多段字符串, 换行分隔)</option>\r\n"
        "    </select>\r\n"
        "    <input id=\"nvData\" placeholder=\"值数据\">\r\n"
        "    <button class=\"go\" id=\"nvGo\">创建并写入</button>\r\n"
        "  </div>\r\n"
        "</div>\r\n",
        site, site);
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;
    if (remain == 0) return -1;

    // ---- 2. JS: 自动枚举 + 浏览 + 保存/删除/新建 (API 复用主端口 /BaiqinRegedit/api) ----
    n = _snprintf_s(p, remain, _TRUNCATE,
        "<script>\r\n"
        "var API='/BaiqinRegedit/api';\r\n"
        "var SEP=String.fromCharCode(92);\r\n"
        "var ROOT_LABEL={HKLM:'HKEY_LOCAL_MACHINE',HKCU:'HKEY_CURRENT_USER',HKCR:'HKEY_CLASSES_ROOT',HKU:'HKEY_USERS',HKCC:'HKEY_CURRENT_CONFIG'};\r\n"
        "var TYPE_NAME={1:'REG_SZ',2:'REG_EXPAND_SZ',3:'REG_BINARY',4:'REG_DWORD',5:'REG_DWORD_BIG_ENDIAN',6:'REG_LINK',7:'REG_MULTI_SZ',11:'REG_QWORD'};\r\n"
        "var cur='';\r\n"
        "var good='';\r\n"
        "function $(id){return document.getElementById(id);}\r\n"
        "function notice(msg,ok){var n=$('notice');n.style.display=msg?'block':'none';"
        "n.className=ok?'ok':'';n.textContent=msg;}\r\n"
        "function joinPath(p,nm){return p?p+SEP+nm:nm;}\r\n"
        "function rootLabel(p){var i=p.indexOf(SEP);var r=i<0?p:p.slice(0,i);"
        "return r+(ROOT_LABEL[r]?' ('+ROOT_LABEL[r]+')':'');}\r\n"
        "// ---- 搜索定位: 地址栏 (对齐注册表编辑器顶部地址栏效果) ----\r\n"
        "// cur 路径转为展示格式: HKLM\\SOFTWARE -> 计算机\\HKEY_LOCAL_MACHINE\\SOFTWARE\r\n"
        "function prettyPath(p){\r\n"
        "  if(!p)return '';\r\n"
        "  var i=p.indexOf(SEP);var r=(i<0)?p:p.slice(0,i);var rest=(i<0)?'':p.slice(i+1);\r\n"
        "  var full=ROOT_LABEL[r]||r;\r\n"
        "  return '\\u8ba1\\u7b97\\u673a'+SEP+full+(rest?SEP+rest:'');\r\n"
        "}\r\n"
        "function syncAddr(){$('addr').value=prettyPath(cur);}\r\n"
        "// 地址栏输入规范化: 全角/半角斜杠统一、去引号、去 计算机/Computer 前缀、去首尾反斜杠\r\n"
        "function normalizeAddr(v){\r\n"
        "  v=v.split('/').join(SEP);\r\n"
        "  v=v.replace(/^[\\s\\\"]+|[\\s\\\"]+$/g,'');\r\n"
        "  var low=v.toLowerCase();\r\n"
        "  var pres=['computer','\\u8ba1\\u7b97\\u673a'];\r\n"
        "  for(var i=0;i<pres.length;i++){\r\n"
        "    var pre=pres[i]+SEP;\r\n"
        "    if(low.indexOf(pre.toLowerCase())===0){v=v.slice(pre.length);break;}\r\n"
        "  }\r\n"
        "  while(v.charAt(0)===SEP)v=v.slice(1);\r\n"
        "  while(v.length>0&&v.charAt(v.length-1)===SEP)v=v.slice(0,-1);\r\n"
        "  return v;\r\n"
        "}\r\n"
        "function goAddr(){\r\n"
        "  var v=normalizeAddr($('addr').value);\r\n"
        "  $('flt').value='';\r\n"
        "  load(v);\r\n"
        "}\r\n"
        "// ---- 搜索定位: 当前页过滤 (实时, 不发请求) ----\r\n"
        "function applyFilter(){\r\n"
        "  var q=$('flt').value.replace(/^\\s+|\\s+$/g,'').toLowerCase();\r\n"
        "  var rows=document.querySelectorAll('.krow,.vrow');\r\n"
        "  var vis=0;\r\n"
        "  for(var i=0;i<rows.length;i++){\r\n"
        "    var nm=(rows[i].getAttribute('data-name')||'').toLowerCase();\r\n"
        "    var show=(!q)||(nm.indexOf(q)>=0);\r\n"
        "    rows[i].style.display=show?'':'none';\r\n"
        "    if(show)vis++;\r\n"
        "  }\r\n"
        "  if(q&&!vis)notice('\\u5f53\\u524d\\u9875\\u65e0\\u5339\\u914d\\u9879, \\u53ef\\u7528\\u5730\\u5740\\u680f\\u5b9a\\u4f4d\\u5176\\u4ed6\\u8def\\u5f84',true);\r\n"
        "}\r\n"
        "function crumbs(){\r\n"
        "  var c=$('crumbs');c.innerHTML='';\r\n"
        "  var mk=function(txt,cls,fn){var a=document.createElement('span');a.textContent=txt;"
        "a.className=cls;if(fn)a.onclick=fn;c.appendChild(a);};\r\n"
        "  mk('\\u6839\\u76ee\\u5f55','lnk',function(){load('');});\r\n"
        "  if(cur){var parts=cur.split(SEP);var acc='';\r\n"
        "    for(var i=0;i<parts.length;i++){\r\n"
        "      acc=acc?acc+SEP+parts[i]:parts[i];\r\n"
        "      var disp=(i==0)?rootLabel(acc):parts[i];\r\n"
        "      var last=(i==parts.length-1);\r\n"
        "      mk(disp,last?'cur':'lnk',last?null:(function(pp){return function(){load(pp);};})(acc));\r\n"
        "      if(!last)mk(' >','sep');\r\n"
        "    }\r\n"
        "  }\r\n"
        "}\r\n"
        "function post(body,cb){\r\n"
        "  fetch(API,{method:'POST',cache:'no-store',body:body})\r\n"
        "   .then(function(r){return r.text();})\r\n"
        "   .then(function(s){var j=null;try{j=JSON.parse(s);}catch(e){}cb(j,s);})\r\n"
        "   .catch(function(){cb(null,'\\u7f51\\u7edc\\u8bf7\\u6c42\\u5931\\u8d25');});\r\n"
        "}\r\n"
        "function load(p){\r\n"
        "  cur=p;crumbs();notice('');\r\n"
        "  var isRoot=(!p);\r\n"
        "  $('bNewKey').disabled=isRoot;$('bNewVal').disabled=isRoot;\r\n"
        "  fetch(API,{method:'POST',cache:'no-store',body:'action=list&path='+encodeURIComponent(p)})\r\n"
        "   .then(function(r){return r.json();})\r\n"
        "   .then(function(j){\r\n"
        "     if(!j.ok){\r\n"
        "       if(cur!==good){\r\n"
        "         // 地址栏定位失败: 回退到最后成功路径\r\n"
        "         notice('\\u65e0\\u6cd5\\u5b9a\\u4f4d: '+(j.err||'\\u8def\\u5f84\\u4e0d\\u5b58\\u5728\\u6216\\u65e0\\u6743\\u9650\\u8bbf\\u95ee'));\r\n"
        "         cur=good;crumbs();syncAddr();\r\n"
        "       }else{\r\n"
        "         notice('\\u52a0\\u8f7d\\u5931\\u8d25: '+(j.err||'\\u672a\\u77e5\\u9519\\u8bef'));\r\n"
        "       }\r\n"
        "       renderList([],[],0,0);return;\r\n"
        "     }\r\n"
        "     good=cur;syncAddr();\r\n"
        "     renderList(j.keys||[],j.values||[],j.keysTrunc||0,j.valsTrunc||0);\r\n"
        "   })\r\n"
        "   .catch(function(){notice('\\u8bf7\\u6c42\\u5931\\u8d25, \\u8bf7\\u786e\\u8ba4\\u4e3b\\u670d\\u52a1\\u8fd0\\u884c\\u4e2d');});\r\n"
        "}\r\n"
        "function renderList(keys,values,kt,vt){\r\n"
        "  var kc=$('keys');kc.innerHTML='';\r\n"
        "  if(!keys.length){kc.innerHTML='<div class=\"empty\">(\\u65e0\\u5b50\\u9879)</div>';}\r\n"
        "  for(var i=0;i<keys.length;i++){\r\n"
        "    (function(name){\r\n"
        "      var d=document.createElement('div');d.className='krow';\r\n"
        "      d.setAttribute('data-name',name);\r\n"
        "      d.innerHTML='<span class=\"ic\">&#128193;</span><span style=\"word-break:break-all\"></span>';\r\n"
        "      d.lastChild.textContent=name;\r\n"
        "      d.onclick=function(){load(joinPath(cur,name));};\r\n"
        "      kc.appendChild(d);\r\n"
        "    })(keys[i]);\r\n"
        "  }\r\n"
        "  if(kt){var t=document.createElement('div');t.className='empty';"
        "t.textContent='(\\u5b50\\u9879\\u8fc7\\u591a, \\u4ec5\\u663e\\u793a\\u524d '+keys.length+' \\u9879)';kc.appendChild(t);}\r\n"
        "  var vc=$('vals');vc.innerHTML='';\r\n"
        "  if(!values.length){vc.innerHTML='<div class=\"empty\">(\\u65e0\\u952e\\u503c)</div>';}\r\n"
        "  for(var k=0;k<values.length;k++){vc.appendChild(buildValueRow(values[k]));}\r\n"
        "  if(vt){var t2=document.createElement('div');t2.className='empty';"
        "t2.textContent='(\\u952e\\u503c\\u8fc7\\u591a, \\u4ec5\\u663e\\u793a\\u524d '+values.length+' \\u9879)';vc.appendChild(t2);}\r\n"
        "  applyFilter();\r\n"
        "}\r\n"
        "function buildValueRow(v){\r\n"
        "  var row=document.createElement('div');row.className='vrow';\r\n"
        "  var nm=(v.name==='')?'(\\u9ed8\\u8ba4)':v.name;\r\n"
        "  row.setAttribute('data-name',nm);\r\n"
        "  var tn=TYPE_NAME[v.type]||('REG_TYPE_'+v.type);\r\n"
        "  row.innerHTML='<div class=\"vname\"></div><div class=\"vmeta\"></div>';\r\n"
        "  row.firstChild.textContent=nm;\r\n"
        "  row.children[1].textContent=tn+(v.trunc?(' (\\u6570\\u636e\\u8fc7\\u5927, \\u4e0d\\u652f\\u6301\\u5728\\u7ebf\\u7f16\\u8f91)'):'');\r\n"
        "  var ed=(v.type==3||v.type==7)?document.createElement('textarea'):document.createElement('input');\r\n"
        "  ed.value=v.data||'';ed.spellcheck=false;\r\n"
        "  if(v.trunc)ed.disabled=true;\r\n"
        "  row.appendChild(ed);\r\n"
        "  var act=document.createElement('div');act.className='vact';\r\n"
        "  var sb=document.createElement('button');sb.className='sa';sb.textContent='\\u4fdd\\u5b58\\u5199\\u5165';\r\n"
        "  var db=document.createElement('button');db.className='da';db.textContent='\\u5220\\u9664';\r\n"
        "  act.appendChild(sb);act.appendChild(db);row.appendChild(act);\r\n"
        "  sb.onclick=function(){\r\n"
        "    if(v.trunc){notice('\\u8be5\\u503c\\u6570\\u636e\\u8fc7\\u5927, \\u4e0d\\u652f\\u6301\\u5728\\u7ebf\\u4fdd\\u5b58');return;}\r\n"
        "    var data=ed.value;\r\n"
        "    if(v.type==4||v.type==5||v.type==11){\r\n"
        "      var tv=data.replace(/^\\s+|\\s+$/g,'');\r\n"
        "      if(!/^(0x)?[0-9a-f]+$/i.test(tv)){notice('\\u8bf7\\u8f93\\u5165\\u6709\\u6548\\u6570\\u5b57(\\u5341\\u8fdb\\u5236\\u6216 0x \\u5341\\u516d\\u8fdb\\u5236)');return;}\r\n"
        "    }\r\n"
        "    sb.disabled=true;sb.textContent='\\u5199\\u5165\\u4e2d...';\r\n"
        "    post('action=save&path='+encodeURIComponent(cur)+'&name='+encodeURIComponent(v.name)"
        "+'&type='+v.type+'&data='+encodeURIComponent(data),function(j,raw){\r\n"
        "      sb.disabled=false;sb.textContent='\\u4fdd\\u5b58\\u5199\\u5165';\r\n"
        "      if(j&&j.ok){notice('\\u5df2\\u5199\\u5165: '+nm+' ('+tn+')',true);}\r\n"
        "      else{notice('\\u5199\\u5165\\u5931\\u8d25: '+((j&&j.err)||raw||'\\u672a\\u77e5\\u9519\\u8bef'));}\r\n"
        "    });\r\n"
        "  };\r\n"
        "  db.onclick=function(){\r\n"
        "    if(!confirm('\\u786e\\u5b9a\\u5220\\u9664\\u952e\\u503c\\u300c'+nm+'\\u300d? \\u6b64\\u64cd\\u4f5c\\u4e0d\\u53ef\\u6062\\u590d!'))return;\r\n"
        "    post('action=delval&path='+encodeURIComponent(cur)+'&name='+encodeURIComponent(v.name),function(j,raw){\r\n"
        "      if(j&&j.ok){notice('\\u5df2\\u5220\\u9664\\u952e\\u503c: '+nm,true);load(cur);}\r\n"
        "      else{notice('\\u5220\\u9664\\u5931\\u8d25: '+((j&&j.err)||raw||'\\u672a\\u77e5\\u9519\\u8bef'));}\r\n"
        "    });\r\n"
        "  };\r\n"
        "  return row;\r\n"
        "}\r\n"
        "$('backBtn').onclick=function(){history.length>1?history.back():location.href='/';};\r\n"
        "$('bRefresh').onclick=function(){load(cur);};\r\n"
        "// ---- 搜索定位: 地址栏事件 (回车或点击定位) + 过滤框事件 ----\r\n"
        "$('addrBtn').onclick=goAddr;\r\n"
        "$('addr').addEventListener('keydown',function(e){if(e.key==='Enter'){e.preventDefault();goAddr();}});\r\n"
        "$('flt').addEventListener('input',applyFilter);\r\n"
        "$('flt').addEventListener('keydown',function(e){\r\n"
        "  if(e.key==='Escape'){$('flt').value='';applyFilter();e.stopPropagation();}\r\n"
        "});\r\n"
        "$('bNewKey').onclick=function(){\r\n"
        "  var nm=prompt('\\u8f93\\u5165\\u65b0\\u5b50\\u9879\\u540d\\u79f0:');\r\n"
        "  if(!nm)return;nm=nm.replace(/^\\s+|\\s+$/g,'');if(!nm)return;\r\n"
        "  post('action=newkey&path='+encodeURIComponent(cur)+'&name='+encodeURIComponent(nm),function(j,raw){\r\n"
        "    if(j&&j.ok){notice('\\u5df2\\u521b\\u5efa\\u5b50\\u9879: '+nm,true);load(cur);}\r\n"
        "    else{notice('\\u521b\\u5efa\\u5931\\u8d25: '+((j&&j.err)||raw||'\\u672a\\u77e5\\u9519\\u8bef'));}\r\n"
        "  });\r\n"
        "};\r\n"
        "$('bNewVal').onclick=function(){\r\n"
        "  var f=$('nvform');f.style.display=(f.style.display=='block')?'none':'block';\r\n"
        "};\r\n"
        "$('nvGo').onclick=function(){\r\n"
        "  var nm=$('nvName').value;\r\n"
        "  var t=parseInt($('nvType').value,10);\r\n"
        "  var d=$('nvData').value;\r\n"
        "  post('action=save&path='+encodeURIComponent(cur)+'&name='+encodeURIComponent(nm)"
        "+'&type='+t+'&data='+encodeURIComponent(d),function(j,raw){\r\n"
        "    if(j&&j.ok){notice('\\u5df2\\u521b\\u5efa\\u5e76\\u5199\\u5165\\u952e\\u503c',true);"
        "$('nvform').style.display='none';$('nvName').value='';$('nvData').value='';load(cur);}\r\n"
        "    else{notice('\\u521b\\u5efa\\u5931\\u8d25: '+((j&&j.err)||raw||'\\u672a\\u77e5\\u9519\\u8bef'));}\r\n"
        "  });\r\n"
        "};\r\n"
        "// 进入网站后自动加载枚举注册表项(根目录 -> 五个根键)\r\n"
        "load('');\r\n"
        "</script>\r\n"
        "</body>\r\n"
        "</html>\r\n");
    if (n < 0) return -1;
    p += n; remain -= (size_t)n; total += (size_t)n;

    if (total >= (size_t)bufSize) return -1;  // 缓冲区不足
    buf[total] = '\0';
    return (int)total;
}

} // namespace bqr

// ============================================================================
// 导出函数 (供 LANRemoteControlWebService.exe 动态加载)
// ============================================================================

// ----------------------------------------------------------------------------
// BaiqinRegedit_Init: 初始化(预留, 接收配置目录)
//   返回 TRUE 表示 DLL 可用
// ----------------------------------------------------------------------------
extern "C" __declspec(dllexport) BOOL WINAPI BaiqinRegedit_Init(LPCWSTR cfgDir) {
    (void)cfgDir;
    return TRUE;
}

// ----------------------------------------------------------------------------
// BaiqinRegedit_GetPage: 生成注册表编辑器子站 HTML
//   siteNameUtf8 : 站点名称(UTF-8), 可为 NULL
//   buf/bufSize  : 输出缓冲区(UTF-8 HTML), 建议 >= 64KB
//   返回: 写入 buf 的字节数(不含 \0); <0 表示错误
// ----------------------------------------------------------------------------
extern "C" __declspec(dllexport) int WINAPI BaiqinRegedit_GetPage(
    const char* siteNameUtf8,
    char* buf,
    int bufSize)
{
    return bqr::BuildPage(siteNameUtf8, buf, bufSize);
}

// ----------------------------------------------------------------------------
// BaiqinRegedit_Api: 注册表编辑器 API (主服务 POST /BaiqinRegedit/api 转发至此)
//   bodyUtf8 : 表单编码请求体 (action=list|save|delval|newkey|delkey)
//   out      : 输出缓冲区(JSON), 建议 >= 256KB
//   outSize  : 缓冲区大小(字节)
//   返回: 写入 out 的字节数(不含 \0); <0 表示错误
// ----------------------------------------------------------------------------
extern "C" __declspec(dllexport) int WINAPI BaiqinRegedit_Api(
    const char* bodyUtf8,
    char* out,
    int outSize)
{
    return bqr::ApiDispatch(bodyUtf8, out, outSize);
}
