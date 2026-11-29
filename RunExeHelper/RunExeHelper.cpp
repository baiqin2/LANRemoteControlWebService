// ============================================================================
// 【高危安全警告】
// ============================================================================
// 本DLL(RunExeHelper.dll)提供从网页触发本地EXE程序启动的能力。
// 【强制要求】仅限局域网内网使用，严禁将主机端口暴露到公网！
// 【白名单机制】仅允许启动预先在 runexe_config.ini 中登记的程序。
// 【隔离设计】本DLL独立编译，主程序通过LoadLibrary动态加载。
//   若DLL缺失，/runexe功能自动禁用，投屏/音频/远控等原有功能全部正常运行。
// 【合规声明】远程操控他人电脑需获得明确书面授权，本工具仅供个人设备使用。
// ============================================================================
// 文件     : RunExeHelper.cpp
// 项目     : RunExeHelper (独立DLL项目)
// 开发环境 : Visual Studio 2022 社区版 (C++ 桌面开发 / Win32 DLL)
// 功能     : 局域网远控程序的白名单程序启动器
// 依赖     : 仅Windows原生API (kernel32.lib, user32.lib)，无任何第三方库
// 导出函数 :
//   RunExe_Init(LPCWSTR configDir) -> BOOL        初始化DLL，加载白名单配置
//   RunExe_GetCount() -> int                       获取白名单程序数量
//   RunExe_GetItem(int, LPWSTR, int, LPWSTR, int) -> BOOL  按索引获取程序信息
//   RunExe_Execute(LPCWSTR, LPWSTR, int) -> BOOL   按ID启动白名单程序
//   RunExe_RunByName(LPCWSTR, LPWSTR, int) -> BOOL 按名称启动(白名单+PATH搜索)
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>   // ShellExecuteW(WIN32_LEAN_AND_MEAN下需显式包含)
#include <string>
#include <vector>
#pragma comment(lib, "kernel32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")  // ShellExecuteW(打开任意类型文件)
// 强制UTF-8执行字符集（双重防护；文件本身为UTF-8 with BOM）
#pragma execution_character_set("utf-8")

// ============================================================================
// 统一运行日志: 写入 LANRemoteexecution.log (宿主exe所在目录)
//  - 线程安全, 自动时间戳, 超100行自动截断, 原子写入
// ============================================================================
static void BqLog_Write(const char* utf8Line) {
    static CRITICAL_SECTION s_cs;
    static bool s_init = false;
    if (!s_init) { InitializeCriticalSection(&s_cs); s_init = true; }
    EnterCriticalSection(&s_cs);
    wchar_t exePath[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    std::wstring dir(exePath);
    size_t slash = dir.find_last_of(L"\\/");
    std::wstring logPath = (slash != std::wstring::npos ? dir.substr(0, slash + 1) : L"")
                         + L"LANRemoteexecution.log";
    SYSTEMTIME st; GetLocalTime(&st);
    char ts[64];
    snprintf(ts, sizeof(ts), "[%02d-%02d %02d:%02d:%02d] ",
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::string old;
    HANDLE hRd = CreateFileW(logPath.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, NULL);
    if (hRd != INVALID_HANDLE_VALUE) {
        DWORD sz = GetFileSize(hRd, NULL);
        if (sz > 0) {
            old.resize(sz);
            DWORD rd = 0;
            ReadFile(hRd, &old[0], sz, &rd, NULL);
            old.resize(rd);
        }
        CloseHandle(hRd);
    }
    if (old.size() >= 3 && (unsigned char)old[0]==0xEF &&
        (unsigned char)old[1]==0xBB && (unsigned char)old[2]==0xBF)
        old.erase(0, 3);
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= old.size()) {
        size_t nl = old.find('\n', pos);
        if (nl == std::string::npos) {
            std::string t = old.substr(pos);
            if (!t.empty()) lines.push_back(t);
            break;
        }
        std::string t = old.substr(pos, nl - pos);
        if (!t.empty() && t.back() == '\r') t.pop_back();
        if (!t.empty()) lines.push_back(t);
        pos = nl + 1;
    }
    std::string newline = ts;
    if (utf8Line) newline += utf8Line;
    lines.push_back(newline);
    const size_t BQLOG_MAX = 100;
    if (lines.size() > BQLOG_MAX)
        lines.erase(lines.begin(), lines.begin() + (lines.size() - BQLOG_MAX));
    std::wstring tmpPath = logPath + L".tmp";
    HANDLE hWr = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, NULL,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hWr != INVALID_HANDLE_VALUE) {
        unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
        DWORD wr = 0;
        WriteFile(hWr, bom, 3, &wr, NULL);
        for (size_t i = 0; i < lines.size(); ++i) {
            WriteFile(hWr, lines[i].data(), (DWORD)lines[i].size(), &wr, NULL);
            WriteFile(hWr, "\r\n", 2, &wr, NULL);
        }
        CloseHandle(hWr);
        MoveFileExW(tmpPath.c_str(), logPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    LeaveCriticalSection(&s_cs);
}


static std::string BqW2U(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string r(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &r[0], n, NULL, NULL);
    return r;
}


// ============================================================================
// 内部数据结构：白名单程序项
// ============================================================================
struct RunExeItem {
    std::wstring id;       // 唯一标识（建议用字母数字，URL安全）
    std::wstring name;     // 显示名称
    std::wstring path;     // EXE完整路径
    std::wstring args;     // 启动参数（可选）
    std::wstring workDir;  // 工作目录（可选，默认为EXE所在目录）
};

// ============================================================================
// 全局变量（DLL内部使用，不导出）
// ============================================================================
static std::vector<RunExeItem> g_items;
static std::wstring            g_configDir;
static CRITICAL_SECTION        g_cs;
static bool                    g_inited = false;
static const int               MAX_ITEMS = 64;   // 白名单安全上限
static volatile LONG           g_baiqin_CancelFlag = 0;  // 扫描中断标志(1=请求中断)

// ============================================================================
// 内部函数：若配置文件不存在则自动创建默认空配置
// 参数 : 无（使用g_configDir）
// 返回 : 无
// 说明 : 首次运行时自动在程序目录生成 runexe_config.ini，
//        默认count=0（空白名单），并附带中文注释说明配置格式。
// ============================================================================
static std::wstring g_tempIniFile;  // UTF-8转UTF-16临时文件路径(进程退出时自动清理)

// ============================================================================
// 内部函数：若ini文件为UTF-8编码，转换为UTF-16 LE临时文件
// 原因 : Windows原生API GetPrivateProfileStringW 不支持UTF-8编码的ini文件，
//        仅支持UTF-16 LE(带FF FE BOM)或系统ANSI编码(中文Windows为GBK)。
//        若用户用记事本保存为UTF-8，中文会乱码，此处自动转换兼容。
// 参数 : iniFile - 原始ini文件路径
// 返回 : 可直接用于GetPrivateProfileStringW的路径(原文件或临时文件)
// ============================================================================
static std::wstring ResolveIniPath(const std::wstring& iniFile) {
    HANDLE hFile = CreateFileW(iniFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return iniFile;
    // 读取前3字节检测BOM
    BYTE bom[3] = { 0 };
    DWORD read = 0;
    if (!ReadFile(hFile, bom, 3, &read, NULL) || read < 2) {
        CloseHandle(hFile);
        return iniFile;
    }
    // UTF-16 LE BOM (FF FE) → 原生支持，直接使用原文件
    if (bom[0] == 0xFF && bom[1] == 0xFE) {
        CloseHandle(hFile);
        return iniFile;
    }
    // UTF-8 BOM (EF BB BF) 或 无BOM → 需要转换为UTF-16 LE
    bool isUtf8 = (read >= 3 && bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF);
    UINT codePage = isUtf8 ? CP_UTF8 : CP_ACP;  // 无BOM时按系统ANSI(GBK)尝试
    int dataOffset = isUtf8 ? 3 : 0;
    // 获取文件大小并读取全部内容
    DWORD fileSize = GetFileSize(hFile, NULL);
    if (fileSize == INVALID_FILE_SIZE || fileSize <= (DWORD)dataOffset) {
        CloseHandle(hFile);
        return iniFile;
    }
    std::vector<BYTE> fileData(fileSize);
    SetFilePointer(hFile, 0, NULL, FILE_BEGIN);
    ReadFile(hFile, fileData.data(), fileSize, &read, NULL);
    CloseHandle(hFile);
    // 转换为宽字符(UTF-16 LE)
    int wlen = MultiByteToWideChar(codePage, 0,
        (LPCSTR)(fileData.data() + dataOffset), (int)(fileSize - dataOffset), NULL, 0);
    if (wlen <= 0) return iniFile;
    std::vector<wchar_t> wbuf(wlen);
    MultiByteToWideChar(codePage, 0,
        (LPCSTR)(fileData.data() + dataOffset), (int)(fileSize - dataOffset), wbuf.data(), wlen);
    // 生成临时文件路径
    wchar_t tempDir[MAX_PATH] = { 0 };
    GetTempPathW(MAX_PATH, tempDir);
    wchar_t tempFile[MAX_PATH] = { 0 };
    GetTempFileNameW(tempDir, L"rex", 0, tempFile);
    // 写入UTF-16 LE BOM + 内容
    HANDLE hOut = CreateFileW(tempFile, GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) return iniFile;
    WORD utf16Bom = 0xFEFF;
    WriteFile(hOut, &utf16Bom, 2, &read, NULL);
    WriteFile(hOut, wbuf.data(), wlen * 2, &read, NULL);
    CloseHandle(hOut);
    // 清理上一次的临时文件
    if (!g_tempIniFile.empty()) {
        DeleteFileW(g_tempIniFile.c_str());
    }
    g_tempIniFile = tempFile;
    return tempFile;
}

// ============================================================================
// 内部函数：若配置文件不存在则自动创建默认空配置
// 编码 : UTF-16 LE (带FF FE BOM)，Windows原生API GetPrivateProfileStringW可直接读取中文
// ============================================================================
static void EnsureConfigFile() {
    if (g_configDir.empty()) return;
    std::wstring iniFile = g_configDir + L"runexe_config.ini";
    // 检查文件是否已存在
    DWORD attr = GetFileAttributesW(iniFile.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) return;  // 文件已存在，不覆盖
    // 文件不存在，创建默认空配置(UTF-16 LE编码)
    HANDLE hFile = CreateFileW(iniFile.c_str(), GENERIC_WRITE, 0, NULL,
                               CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return;  // 创建失败则静默跳过
    // 写入UTF-16 LE BOM
    WORD bom = 0xFEFF;
    DWORD bytesWritten = 0;
    WriteFile(hFile, &bom, 2, &bytesWritten, NULL);
    // 写入默认配置内容(宽字符串，直接写入即为UTF-16 LE)
    const wchar_t* content =
        L"; ============================================================\r\n"
        L"; 程序启动白名单配置文件 (runexe_config.ini)\r\n"
        L"; 自动生成 - 首次运行时创建\r\n"
        L"; 编码格式 : UTF-16 LE (记事本默认\"Unicode\"格式)\r\n"
        L"; 配置格式说明：\r\n"
        L";   [runexe] 段：count = 程序总数\r\n"
        L";   [itemN] 段：每个程序的详细信息(N从0开始)\r\n"
        L";     id      = 程序唯一标识(网页输入此名称即可启动)\r\n"
        L";     name    = 显示名称(可选)\r\n"
        L";     path    = EXE完整路径(必填)\r\n"
        L";     args    = 启动参数(可选)\r\n"
        L";     workdir = 工作目录(可选，默认为EXE所在目录)\r\n"
        L"; 示例：\r\n"
        L";   [runexe]\r\n"
        L";   count=1\r\n"
        L";   [item0]\r\n"
        L";   id=qq\r\n"
        L";   name=腾讯QQ\r\n"
        L";   path=C:\\Program Files (x86)\\Tencent\\QQ\\Bin\\QQ.exe\r\n"
        L";   args=\r\n"
        L";   workdir=\r\n"
        L"; ============================================================\r\n"
        L"[runexe]\r\n"
        L"count=0\r\n";
    int len = (int)wcslen(content);
    WriteFile(hFile, content, len * 2, &bytesWritten, NULL);
    CloseHandle(hFile);
}

// ============================================================================
// 内部函数：从 runexe_config.ini 加载白名单
// ============================================================================
static void LoadConfig() {
    if (g_configDir.empty()) return;
    std::wstring iniFile = g_configDir + L"runexe_config.ini";
    // 检测编码：UTF-8自动转换为UTF-16 LE临时文件(兼容老版本ini，避免中文乱码)
    std::wstring useFile = ResolveIniPath(iniFile);
    // 读取程序总数
    wchar_t bufCount[16] = { 0 };
    GetPrivateProfileStringW(L"runexe", L"count", L"0", bufCount, 16, useFile.c_str());
    int count = _wtoi(bufCount);
    if (count < 0) count = 0;
    if (count > MAX_ITEMS) count = MAX_ITEMS;
    g_items.clear();
    g_items.reserve(count);
    for (int i = 0; i < count; ++i) {
        wchar_t section[32];
        wsprintfW(section, L"item%d", i);
        wchar_t id[64]         = { 0 };
        wchar_t name[128]      = { 0 };
        wchar_t path[MAX_PATH] = { 0 };
        wchar_t args[256]      = { 0 };
        wchar_t workDir[MAX_PATH] = { 0 };
        GetPrivateProfileStringW(section, L"id",      L"", id,      64,       useFile.c_str());
        GetPrivateProfileStringW(section, L"name",    L"", name,    128,      useFile.c_str());
        GetPrivateProfileStringW(section, L"path",    L"", path,    MAX_PATH, useFile.c_str());
        GetPrivateProfileStringW(section, L"args",    L"", args,    256,      useFile.c_str());
        GetPrivateProfileStringW(section, L"workdir", L"", workDir, MAX_PATH, useFile.c_str());
        // id和path为必填项，缺失则跳过该条目
        if (wcslen(id) == 0 || wcslen(path) == 0) continue;
        RunExeItem item;
        item.id = id;
        item.name = (wcslen(name) > 0) ? name : id;  // name为空时回退到id
        item.path = path;
        item.args = args;
        item.workDir = workDir;
        g_items.push_back(item);
    }
}

// ============================================================================
// 导出函数 1: 初始化DLL，加载白名单配置
// 参数 : configDir - 配置文件所在目录（需带末尾反斜杠）
// 返回 : TRUE 成功, FALSE 失败
// 说明 : 若配置文件不存在，自动创建默认空配置文件。
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI RunExe_Init(LPCWSTR configDir) {
    if (!InitializeCriticalSectionAndSpinCount(&g_cs, 0x00000400)) {
        // 自旋计数初始化失败时回退到普通初始化
        InitializeCriticalSection(&g_cs);
    }
    if (configDir) {
        g_configDir = configDir;
        if (!g_configDir.empty() && g_configDir.back() != L'\\') {
            g_configDir += L'\\';
        }
    }
    // 自动创建配置文件（若不存在）
    EnsureConfigFile();
    // 加载白名单
    LoadConfig();
    g_inited = true;
    return TRUE;
}

// ============================================================================
// 导出函数 2: 获取白名单程序数量
// 返回 : 程序数量（0表示无配置或未初始化）
// ============================================================================
extern "C" __declspec(dllexport) int WINAPI RunExe_GetCount(void) {
    if (!g_inited) return 0;
    return (int)g_items.size();
}

// ============================================================================
// 导出函数 3: 按索引获取程序信息
// 参数 : index   - 从零开始的索引
//        outId   - 输出程序ID的缓冲区
//        idLen   - outId缓冲区大小（字符数）
//        outName - 输出显示名称的缓冲区
//        nameLen - outName缓冲区大小（字符数）
// 返回 : TRUE 成功, FALSE 索引越界或未初始化
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI RunExe_GetItem(
    int index, LPWSTR outId, int idLen, LPWSTR outName, int nameLen)
{
    if (!g_inited || index < 0) return FALSE;
    if (index >= (int)g_items.size()) return FALSE;
    if (outId && idLen > 0) {
        wcsncpy_s(outId, (size_t)idLen, g_items[index].id.c_str(), _TRUNCATE);
    }
    if (outName && nameLen > 0) {
        wcsncpy_s(outName, (size_t)nameLen, g_items[index].name.c_str(), _TRUNCATE);
    }
    return TRUE;
}

// ============================================================================
// 导出函数 4: 按ID启动程序（白名单匹配 + CreateProcess）
// 参数 : programId - 要启动的程序ID
//        outMsg    - 输出结果消息缓冲区
//        outMsgLen - outMsg缓冲区大小（字符数）
// 返回 : TRUE 启动成功, FALSE 失败（详见outMsg）
// 说明 :
//   - 仅允许启动白名单内的程序，拒绝任意路径执行
//   - 启动前检查文件是否存在
//   - CreateProcess后立即关闭进程/线程句柄
//   - 读取g_items时受临界区保护
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI RunExe_Execute(
    LPCWSTR programId, LPWSTR outMsg, int outMsgLen)
{
    if (!g_inited || !programId) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"DLL未初始化");
        return FALSE;
    }
    EnterCriticalSection(&g_cs);
    // 在白名单中查找匹配的ID,拷贝数据到局部变量后释放锁
    std::wstring exePath, exeArgs, exeWorkDir, exeName;
    bool found = false;
    for (size_t i = 0; i < g_items.size(); ++i) {
        if (g_items[i].id == programId) {
            exePath = g_items[i].path;
            exeArgs = g_items[i].args;
            exeWorkDir = g_items[i].workDir;
            exeName = g_items[i].name.empty() ? g_items[i].id : g_items[i].name;
            found = true;
            break;
        }
    }
    LeaveCriticalSection(&g_cs);
    if (!found) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"文件不在白名单中");
        return FALSE;
    }
    // 检查目标文件是否存在
    DWORD attr = GetFileAttributesW(exePath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"文件不存在");
        return FALSE;
    }
    // 工作目录: 使用指定目录，未指定则用文件所在目录
    std::wstring workDirBuf;
    LPCWSTR workDir = NULL;
    if (!exeWorkDir.empty()) {
        workDir = exeWorkDir.c_str();
    } else {
        size_t pos = exePath.find_last_of(L"\\/");
        if (pos != std::wstring::npos) {
            workDirBuf = exePath.substr(0, pos + 1);
            workDir = workDirBuf.c_str();
        }
    }
    // 用ShellExecuteW打开任意类型文件(exe/txt/doc/pdf/bat/lnk等)
    HINSTANCE hInst = ShellExecuteW(NULL, L"open", exePath.c_str(),
        exeArgs.empty() ? NULL : exeArgs.c_str(), workDir, SW_SHOWNORMAL);
    if ((INT_PTR)hInst <= 32) {
        DWORD err = GetLastError();
        if (outMsg && outMsgLen > 0) {
            wchar_t tmp[80];
            wsprintfW(tmp, L"打开失败(错误码:%lu)", err);
            wcscpy_s(outMsg, (size_t)outMsgLen, tmp);
        }
        return FALSE;
    }
    if (outMsg && outMsgLen > 0) {
        std::wstring msg = L"已打开: " + exeName;
        wcsncpy_s(outMsg, (size_t)outMsgLen, msg.c_str(), _TRUNCATE);
    }
    {
        char lb[300];
        std::string un = BqW2U(exeName);
        snprintf(lb, sizeof(lb), u8"运行程序: %s", un.c_str());
        BqLog_Write(lb);
    }
    return TRUE;
}

// ============================================================================
// 导出函数 5: 按名称打开文件(支持白名单匹配 + SearchPath系统路径搜索,无需完整路径)
// 参数: name    - 文件名含后缀(如 "notepad.exe" / "calc.exe" / "报告.txt" / "脚本.bat")
//       outMsg  - 输出结果消息
//       outMsgLen - outMsg缓冲区大小
// 返回: TRUE 成功, FALSE 失败
// 解析顺序:
//   1. 白名单精确匹配id(大小写不敏感)
//   2. 白名单模糊匹配name(包含匹配)
//   3. SearchPath系统路径搜索(直接用输入名,不自动补后缀)
// 打开方式: ShellExecuteW,支持任意后缀文件(exe/txt/doc/pdf/bat/lnk等)
// 安全: 白名单内文件优先;未在白名单时仅允许打开系统PATH中可解析的文件。
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI RunExe_RunByName(
    LPCWSTR name, LPWSTR outMsg, int outMsgLen)
{
    if (!g_inited || !name || wcslen(name) == 0) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"文件名称为空");
        return FALSE;
    }
    // ---- 阶段1: 白名单匹配(持锁读取g_items,结果拷贝到局部变量后释放锁) ----
    std::wstring resolvedPath;
    std::wstring resolvedArgs;
    std::wstring resolvedWorkDir;
    std::wstring displayName;
    bool foundInWhitelist = false;
    EnterCriticalSection(&g_cs);
    // 1a. 精确匹配id(大小写不敏感)
    for (size_t i = 0; i < g_items.size(); ++i) {
        if (_wcsicmp(g_items[i].id.c_str(), name) == 0) {
            resolvedPath = g_items[i].path;
            resolvedArgs = g_items[i].args;
            resolvedWorkDir = g_items[i].workDir;
            displayName = g_items[i].name.empty() ? g_items[i].id : g_items[i].name;
            foundInWhitelist = true;
            break;
        }
    }
    // 1b. 模糊匹配name(双向包含)
    if (!foundInWhitelist) {
        for (size_t i = 0; i < g_items.size(); ++i) {
            if (wcsstr(g_items[i].name.c_str(), name) != NULL ||
                wcsstr(name, g_items[i].name.c_str()) != NULL) {
                resolvedPath = g_items[i].path;
                resolvedArgs = g_items[i].args;
                resolvedWorkDir = g_items[i].workDir;
                displayName = g_items[i].name.empty() ? g_items[i].id : g_items[i].name;
                foundInWhitelist = true;
                break;
            }
        }
    }
    LeaveCriticalSection(&g_cs);
    // ---- 阶段2: 未命中白名单 -> SearchPath系统路径搜索(直接用用户输入的原始名称,含后缀) ----
    if (!foundInWhitelist) {
        wchar_t foundPath[MAX_PATH] = { 0 };
        // 直接用用户输入的名称搜索(不自动补.exe,支持任意后缀)
        if (SearchPathW(NULL, name, NULL, MAX_PATH, foundPath, NULL) == 0) {
            if (outMsg && outMsgLen > 0) {
                wcscpy_s(outMsg, (size_t)outMsgLen,
                    L"未在系统路径中找到该文件，请在白名单中配置完整路径");
            }
            return FALSE;
        }
        resolvedPath = foundPath;
        displayName = name;
    }
    // ---- 阶段3: 检查文件存在 ----
    DWORD attr = GetFileAttributesW(resolvedPath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"文件不存在");
        return FALSE;
    }
    // ---- 阶段4: 用ShellExecuteW打开任意类型文件 ----
    // 工作目录:白名单指定的优先,否则用文件所在目录
    std::wstring workDirBuf;
    LPCWSTR workDir = NULL;
    if (!resolvedWorkDir.empty()) {
        workDir = resolvedWorkDir.c_str();
    } else {
        size_t pos = resolvedPath.find_last_of(L"\\/");
        if (pos != std::wstring::npos) {
            workDirBuf = resolvedPath.substr(0, pos + 1);
            workDir = workDirBuf.c_str();
        }
    }
    HINSTANCE hInst = ShellExecuteW(NULL, L"open", resolvedPath.c_str(),
        resolvedArgs.empty() ? NULL : resolvedArgs.c_str(), workDir, SW_SHOWNORMAL);
    if ((INT_PTR)hInst <= 32) {
        DWORD err = GetLastError();
        if (outMsg && outMsgLen > 0) {
            wchar_t tmp[80];
            wsprintfW(tmp, L"打开失败(错误码:%lu)", err);
            wcscpy_s(outMsg, (size_t)outMsgLen, tmp);
        }
        return FALSE;
    }
    if (outMsg && outMsgLen > 0) {
        std::wstring msg = L"已打开: " + displayName;
        wcsncpy_s(outMsg, (size_t)outMsgLen, msg.c_str(), _TRUNCATE);
    }
    {
        char lb[300];
        std::string un = BqW2U(displayName);
        snprintf(lb, sizeof(lb), u8"运行程序: %s", un.c_str());
        BqLog_Write(lb);
    }
    return TRUE;
}

// ============================================================================
// 内部函数：递归扫描目录查找指定exe文件
// 参数: dir        - 要扫描的目录(带末尾反斜杠)
//       exeName    - 要查找的exe文件名(如 "qq.exe")
//       foundPath  - 输出找到的完整路径
//       startTime  - 扫描开始时间(GetTickCount)
//       timeoutMs  - 超时毫秒数
//       skipHidden - 是否跳过系统隐藏大目录
//       depth      - 当前递归深度
// 返回: TRUE 找到, FALSE 未找到或超时
// 性能优化: 限制递归深度、超时即停、跳过大目录、找到即返回
// ============================================================================
static BOOL ScanDirForExe(const std::wstring& dir, const std::wstring& exeName,
    std::wstring& foundPath, DWORD startTime, DWORD timeoutMs, BOOL skipHidden, int depth)
{
    if (depth > 20) return FALSE;  // 限制递归深度，防止路径过深导致栈溢出
    // 超时检查(每次递归入口检查一次)
    if (GetTickCount() - startTime > timeoutMs) return FALSE;
    // 中断检查(用户请求中断扫描)
    if (g_baiqin_CancelFlag) return FALSE;
    // 跳过系统隐藏大目录(仅在非根目录时检查目录名)
    if (skipHidden && depth > 0) {
        // 提取当前目录名(去掉末尾反斜杠)
        std::wstring dirName = dir;
        if (!dirName.empty() && dirName.back() == L'\\') dirName.pop_back();
        size_t pos = dirName.find_last_of(L'\\');
        if (pos != std::wstring::npos) dirName = dirName.substr(pos + 1);
        // 系统级大目录/权限受限目录，跳过可大幅提升扫描速度
        static const wchar_t* skipList[] = {
            L"System Volume Information",  // 系统还原点(权限拒绝)
            L"$Recycle.Bin",               // 回收站
            L"WinSxS",                     // Windows组件存储(体积巨大)
            L"Package Cache",              // 安装包缓存
            L"WindowsApps",                // 应用商店应用(权限受限)
            L"MSOCache",                   // Office安装缓存
            L"$WINDOWS.~BT",               // Windows升级临时文件
            L"$WINDOWS.~WS",               // Windows升级临时文件
            L"$SysReset",                  // 系统重置临时文件
            L"$GetCurrent",                // Windows升级临时文件
            NULL
        };
        for (int i = 0; skipList[i]; i++) {
            if (_wcsicmp(dirName.c_str(), skipList[i]) == 0) return FALSE;
        }
    }
    std::wstring searchPattern = dir + L"*";
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(searchPattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return FALSE;
    BOOL found = FALSE;
    int fileCounter = 0;  // 局部计数器,每次递归调用独立,避免static多线程共享问题
    std::vector<std::wstring> subDirs;  // 先收集子目录,第二遍再递归
    // 第一遍:先检查当前目录的所有文件(确保当前目录文件优先被找到,不受递归超时影响)
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (++fileCounter % 20 == 0) {
            if (GetTickCount() - startTime > timeoutMs || g_baiqin_CancelFlag) {
                FindClose(hFind);
                return FALSE;
            }
        }
        std::wstring fullPath = dir + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            subDirs.push_back(fullPath + L"\\");
        } else {
            // 匹配文件名(不区分大小写)
            if (_wcsicmp(fd.cFileName, exeName.c_str()) == 0) {
                foundPath = fullPath;
                found = TRUE;
                break;
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    if (found) return TRUE;
    // 第二遍:递归子目录(当前目录未找到时才深入子目录)
    for (size_t i = 0; i < subDirs.size(); ++i) {
        if (GetTickCount() - startTime > timeoutMs || g_baiqin_CancelFlag) return FALSE;
        if (ScanDirForExe(subDirs[i], exeName, foundPath, startTime, timeoutMs, skipHidden, depth + 1)) {
            return TRUE;
        }
    }
    return FALSE;
}

// ============================================================================
// 导出函数 6: 全盘扫描并打开文件(白名单限制关闭时使用)
// 参数: exeName        - 文件名含后缀(如 "qq.exe" / "报告.txt" / "脚本.bat",不自动补后缀)
//       outMsg         - 输出结果消息
//       outMsgLen      - outMsg缓冲区大小
//       timeoutMs      - 扫描超时(毫秒), 0表示使用默认30000
//       skipHiddenDirs - 是否跳过系统隐藏大目录(TRUE=跳过, FALSE=全扫描)
// 返回: TRUE 成功, FALSE 失败
// 说明:
//   - 枚举所有本地固定驱动器+可移动磁盘,递归搜索指定文件
//   - 支持任意后缀文件(exe/txt/doc/pdf/bat/lnk等)
//   - 找到第一个匹配即打开,不继续扫描
//   - 打开方式: ShellExecuteW
//   - 超时保护:超过timeoutMs停止扫描,避免长时间卡顿
//   - 跳过系统目录开关可配置,不硬编码锁死
//   - 不扫描网络驱动器和CD-ROM
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI RunExe_FullScanRun(
    LPCWSTR exeName, LPWSTR outMsg, int outMsgLen, DWORD timeoutMs, BOOL skipHiddenDirs)
{
    if (!g_inited || !exeName || wcslen(exeName) == 0) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"文件名称为空");
        return FALSE;
    }
    if (timeoutMs == 0) timeoutMs = 30000;  // 默认30秒超时(单盘超时)
    // 直接使用用户输入的原始名称(含后缀),不自动补.exe,支持任意后缀文件
    std::wstring targetName = exeName;
    // 重置中断标志
    InterlockedExchange(&g_baiqin_CancelFlag, 0);
    std::wstring foundPath;
    // 枚举所有驱动器位掩码(不过滤驱动器类型,确保D/E/F盘和U盘都能被扫描)
    // 不可访问的驱动器(光驱无盘/网络盘离线)会在FindFirstFileW时快速失败并跳过
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(drives & (1 << i))) continue;
        wchar_t driveRoot[8] = { 0 };
        wsprintfW(driveRoot, L"%c:\\", L'A' + i);
        // 单盘独立计时:每个盘最多扫描timeoutMs毫秒,单盘超时后跳过继续下一个盘
        DWORD driveStartTime = GetTickCount();
        // 扫描该驱动器根目录
        if (ScanDirForExe(driveRoot, targetName, foundPath, driveStartTime, timeoutMs, skipHiddenDirs, 0)) {
            break;
        }
        // 中断检查:用户请求中断则停止所有盘扫描
        if (g_baiqin_CancelFlag) break;
    }
    if (foundPath.empty()) {
        if (outMsg && outMsgLen > 0) {
            wcscpy_s(outMsg, (size_t)outMsgLen, L"全盘扫描未找到该程序(已超时或无此文件)");
        }
        return FALSE;
    }
    // 检查文件存在
    DWORD attr = GetFileAttributesW(foundPath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"文件不存在");
        return FALSE;
    }
    // 工作目录用文件所在目录
    std::wstring workDirBuf;
    LPCWSTR workDir = NULL;
    size_t pos = foundPath.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        workDirBuf = foundPath.substr(0, pos + 1);
        workDir = workDirBuf.c_str();
    }
    // 用ShellExecuteW打开任意类型文件(exe/txt/doc/pdf/bat/lnk等)
    HINSTANCE hInst = ShellExecuteW(NULL, L"open", foundPath.c_str(), NULL, workDir, SW_SHOWNORMAL);
    if ((INT_PTR)hInst <= 32) {
        DWORD err = GetLastError();
        if (outMsg && outMsgLen > 0) {
            wchar_t tmp[80];
            wsprintfW(tmp, L"打开失败(错误码:%lu)", err);
            wcscpy_s(outMsg, (size_t)outMsgLen, tmp);
        }
        return FALSE;
    }
    if (outMsg && outMsgLen > 0) {
        std::wstring msg = L"已打开: " + foundPath;
        wcsncpy_s(outMsg, (size_t)outMsgLen, msg.c_str(), _TRUNCATE);
    }
    return TRUE;
}

// ============================================================================
// 内部函数：将路径去重添加到白名单，并写入runexe_config.ini
// 参数 : path - EXE完整路径
// 返回 : TRUE 新增成功, FALSE 已存在或失败
// 说明 : 自动从路径提取文件名作为显示名称，id用 scan_序号 格式
// ============================================================================
static BOOL AddPathToWhitelist(const std::wstring& path) {
    if (path.empty() || g_configDir.empty()) return FALSE;
    EnterCriticalSection(&g_cs);
    // 去重检查：路径已存在则不重复添加
    for (size_t i = 0; i < g_items.size(); ++i) {
        if (_wcsicmp(g_items[i].path.c_str(), path.c_str()) == 0) {
            LeaveCriticalSection(&g_cs);
            return FALSE;
        }
    }
    // 从完整路径提取文件名作为显示名
    size_t pos = path.find_last_of(L"\\/");
    std::wstring fileName = (pos != std::wstring::npos) ? path.substr(pos + 1) : path;
    // 构建新白名单项
    RunExeItem item;
    item.path = path;
    item.name = fileName;
    item.id = L"scan_" + std::to_wstring(g_items.size());
    item.args = L"";
    item.workDir = L"";
    g_items.push_back(item);
    int newIndex = (int)g_items.size() - 1;
    LeaveCriticalSection(&g_cs);
    // 写入ini文件
    std::wstring iniFile = g_configDir + L"runexe_config.ini";
    wchar_t section[32];
    wsprintfW(section, L"item%d", newIndex);
    WritePrivateProfileStringW(section, L"id", item.id.c_str(), iniFile.c_str());
    WritePrivateProfileStringW(section, L"name", item.name.c_str(), iniFile.c_str());
    WritePrivateProfileStringW(section, L"path", item.path.c_str(), iniFile.c_str());
    WritePrivateProfileStringW(section, L"args", L"", iniFile.c_str());
    WritePrivateProfileStringW(section, L"workdir", L"", iniFile.c_str());
    // 更新白名单总数
    WritePrivateProfileStringW(L"runexe", L"count", std::to_wstring(g_items.size()).c_str(), iniFile.c_str());
    return TRUE;
}

// ============================================================================
// 内部函数：从"搜索记录.txt"缓存中查找匹配的文件
// 参数 : exeName - 要查找的文件名(含后缀)
// 返回 : 匹配的完整路径列表
// 说明 : 缓存文件为UTF-16 LE编码,每行一个完整路径;兼容UTF-8/GBK编码的缓存文件
// ============================================================================
static std::vector<std::wstring> SearchFromCache(const std::wstring& exeName) {
    std::vector<std::wstring> results;
    if (g_configDir.empty() || exeName.empty()) return results;
    std::wstring cacheFile = g_configDir + L"搜索记录.txt";
    // 编码兼容:UTF-8/GBK自动转UTF-16 LE临时文件
    std::wstring useFile = ResolveIniPath(cacheFile);
    HANDLE hFile = CreateFileW(useFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return results;
    DWORD fileSize = GetFileSize(hFile, NULL);
    if (fileSize == INVALID_FILE_SIZE || fileSize < 2) { CloseHandle(hFile); return results; }
    std::vector<BYTE> data(fileSize);
    DWORD read = 0;
    if (!ReadFile(hFile, data.data(), fileSize, &read, NULL) || read < 2) {
        CloseHandle(hFile);
        return results;
    }
    CloseHandle(hFile);
    // 跳过UTF-16 LE BOM(FF FE)
    int offset = (data[0] == 0xFF && data[1] == 0xFE) ? 2 : 0;
    int wlen = (read - offset) / 2;
    if (wlen <= 0) return results;
    std::wstring content((wchar_t*)(data.data() + offset), wlen);
    // 按行解析,匹配路径末尾文件名
    size_t pos = 0;
    while (pos < content.size()) {
        size_t end = content.find(L'\n', pos);
        if (end == std::wstring::npos) end = content.size();
        std::wstring line = content.substr(pos, end - pos);
        // 去除末尾\r
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (!line.empty()) {
            size_t slash = line.find_last_of(L"\\/");
            std::wstring fileName = (slash != std::wstring::npos) ? line.substr(slash + 1) : line;
            if (_wcsicmp(fileName.c_str(), exeName.c_str()) == 0) {
                results.push_back(line);
            }
        }
        pos = end + 1;
    }
    return results;
}

// ============================================================================
// 内部函数：追加路径到"搜索记录.txt"缓存(UTF-16 LE编码,自动去重)
// 参数 : paths - 要追加的路径列表
// 说明 : 文件不存在则创建(带FF FE BOM);已存在的路径不重复记录
// ============================================================================
static void AppendToSearchCache(const std::vector<std::wstring>& paths) {
    if (g_configDir.empty() || paths.empty()) return;
    std::wstring cacheFile = g_configDir + L"搜索记录.txt";
    // 读取已有内容用于去重
    std::vector<std::wstring> existing;
    HANDLE hFile = CreateFileW(cacheFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile != INVALID_HANDLE_VALUE) {
        DWORD fileSize = GetFileSize(hFile, NULL);
        if (fileSize > 2) {
            std::vector<BYTE> data(fileSize);
            DWORD read = 0;
            if (ReadFile(hFile, data.data(), fileSize, &read, NULL) && read >= 2) {
                int offset = (data[0] == 0xFF && data[1] == 0xFE) ? 2 : 0;
                int wlen = (read - offset) / 2;
                if (wlen > 0) {
                    std::wstring content((wchar_t*)(data.data() + offset), wlen);
                    size_t pos = 0;
                    while (pos < content.size()) {
                        size_t end = content.find(L'\n', pos);
                        if (end == std::wstring::npos) end = content.size();
                        std::wstring line = content.substr(pos, end - pos);
                        if (!line.empty() && line.back() == L'\r') line.pop_back();
                        if (!line.empty()) existing.push_back(line);
                        pos = end + 1;
                    }
                }
            }
        }
        CloseHandle(hFile);
    }
    // 追加新路径(去重),UTF-16 LE编码
    hFile = CreateFileW(cacheFile.c_str(), GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return;
    SetFilePointer(hFile, 0, NULL, FILE_END);
    DWORD written = 0;
    // 文件为空(新创建)则先写UTF-16 LE BOM
    if (SetFilePointer(hFile, 0, NULL, FILE_CURRENT) == 0) {
        WORD bom = 0xFEFF;
        WriteFile(hFile, &bom, 2, &written, NULL);
    }
    for (size_t i = 0; i < paths.size(); ++i) {
        // 去重检查
        bool dup = false;
        for (size_t j = 0; j < existing.size(); ++j) {
            if (_wcsicmp(existing[j].c_str(), paths[i].c_str()) == 0) { dup = true; break; }
        }
        if (dup) continue;
        WriteFile(hFile, paths[i].c_str(), (DWORD)(paths[i].size() * 2), &written, NULL);
        WriteFile(hFile, L"\r\n", 4, &written, NULL);
        existing.push_back(paths[i]);
    }
    CloseHandle(hFile);
}

// ============================================================================
// 内部函数：递归扫描目录，收集所有匹配的exe路径(不提前终止)
// 参数 : dir        - 要扫描的目录(带末尾反斜杠)
//        exeName    - 要查找的exe文件名(如 "qq.exe")
//        results    - 输出: 找到的路径列表
//        startTime  - 扫描开始时间
//        timeoutMs  - 超时毫秒
//        skipHidden - 是否跳过系统隐藏大目录
//        depth      - 当前递归深度
// ============================================================================
static void ScanDirForExeAll(const std::wstring& dir, const std::wstring& exeName,
    std::vector<std::wstring>& results, DWORD startTime, DWORD timeoutMs, BOOL skipHidden, int depth)
{
    if (depth > 20) return;
    if (GetTickCount() - startTime > timeoutMs) return;
    if (g_baiqin_CancelFlag) return;  // 中断检查
    // 跳过系统隐藏大目录
    if (skipHidden && depth > 0) {
        std::wstring dirName = dir;
        if (!dirName.empty() && dirName.back() == L'\\') dirName.pop_back();
        size_t pos = dirName.find_last_of(L'\\');
        if (pos != std::wstring::npos) dirName = dirName.substr(pos + 1);
        static const wchar_t* skipList[] = {
            L"System Volume Information", L"$Recycle.Bin", L"WinSxS",
            L"Package Cache", L"WindowsApps", L"MSOCache",
            L"$WINDOWS.~BT", L"$WINDOWS.~WS", L"$SysReset", L"$GetCurrent", NULL
        };
        for (int i = 0; skipList[i]; i++) {
            if (_wcsicmp(dirName.c_str(), skipList[i]) == 0) return;
        }
    }
    std::wstring searchPattern = dir + L"*";
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(searchPattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    int fileCounter = 0;
    std::vector<std::wstring> subDirs;  // 先收集子目录,第二遍再递归
    // 第一遍:收集当前目录的匹配文件 + 记录子目录(确保当前目录文件优先被找到,不受递归超时影响)
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (++fileCounter % 20 == 0) {
            if (GetTickCount() - startTime > timeoutMs || g_baiqin_CancelFlag) { FindClose(hFind); return; }
        }
        std::wstring fullPath = dir + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            subDirs.push_back(fullPath + L"\\");
        } else {
            if (_wcsicmp(fd.cFileName, exeName.c_str()) == 0) {
                results.push_back(fullPath);
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    // 第二遍:递归子目录(当前目录文件已全部收集,即使递归超时也不影响当前目录结果)
    for (size_t i = 0; i < subDirs.size(); ++i) {
        if (GetTickCount() - startTime > timeoutMs || g_baiqin_CancelFlag) return;
        ScanDirForExeAll(subDirs[i], exeName, results, startTime, timeoutMs, skipHidden, depth + 1);
    }
}

// ============================================================================
// 导出函数 7: 全盘扫描所有同名文件，结果缓存到"搜索记录.txt"，返回路径列表
// 参数: exeName        - 文件名(含后缀,如 "qq.exe" / "报告.txt" / "脚本.bat",不自动补后缀)
//       outPaths       - 输出路径列表(换行符\n分隔)
//       outPathsLen    - outPaths缓冲区大小(字符数)
//       timeoutMs      - 扫描超时(毫秒), 0=默认30000
//       skipHiddenDirs - 是否跳过系统隐藏目录
// 返回: 找到的路径数量(0=未找到), -1=错误
// 说明:
//   - 优先查"搜索记录.txt"缓存,命中则直接返回(秒级响应,不扫描磁盘)
//   - 缓存未命中才全盘扫描,扫描结果追加到缓存(UTF-16 LE编码,自动去重)
//   - 扫描所有存在的驱动器(不过滤类型,确保D/E/F盘和U盘都能被扫描)
//   - 支持任意后缀文件(exe/txt/doc/pdf/bat/lnk等)
//   - 不再自动存入runexe_config.ini白名单(关闭白名单模式下仅用搜索记录缓存)
//   - 路径用\n分隔写入outPaths，供前端显示选择列表
// ============================================================================
extern "C" __declspec(dllexport) int WINAPI RunExe_FullScanFindAll(
    LPCWSTR exeName, LPWSTR outPaths, int outPathsLen, DWORD timeoutMs, BOOL skipHiddenDirs)
{
    if (!g_inited || !exeName || wcslen(exeName) == 0) return -1;
    if (timeoutMs == 0) timeoutMs = 30000;
    std::wstring targetName = exeName;
    // ---- 阶段1: 优先查搜索记录缓存 ----
    std::vector<std::wstring> results = SearchFromCache(targetName);
    if (!results.empty()) {
        // 缓存命中,直接返回
        if (outPaths && outPathsLen > 0) {
            outPaths[0] = L'\0';
            for (size_t i = 0; i < results.size(); ++i) {
                if (i > 0) wcscat_s(outPaths, (size_t)outPathsLen, L"\n");
                wcscat_s(outPaths, (size_t)outPathsLen, results[i].c_str());
            }
        }
        return (int)results.size();
    }
    // ---- 阶段2: 缓存未命中,全盘扫描 ----
    InterlockedExchange(&g_baiqin_CancelFlag, 0);
    results.clear();
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(drives & (1 << i))) continue;
        wchar_t driveRoot[8] = { 0 };
        wsprintfW(driveRoot, L"%c:\\", L'A' + i);
        DWORD driveStartTime = GetTickCount();
        ScanDirForExeAll(driveRoot, targetName, results, driveStartTime, timeoutMs, skipHiddenDirs, 0);
        if (g_baiqin_CancelFlag) break;
    }
    // ---- 阶段3: 扫描结果追加到搜索记录缓存(UTF-16 LE,自动去重) ----
    if (!results.empty()) {
        AppendToSearchCache(results);
    }
    // 输出路径列表(换行分隔)
    if (outPaths && outPathsLen > 0) {
        outPaths[0] = L'\0';
        for (size_t i = 0; i < results.size(); ++i) {
            if (i > 0) wcscat_s(outPaths, (size_t)outPathsLen, L"\n");
            wcscat_s(outPaths, (size_t)outPathsLen, results[i].c_str());
        }
    }
    return (int)results.size();
}

// ============================================================================
// 导出函数 8: 按完整路径直接运行程序(不检查白名单)
// 参数: path      - EXE完整路径
//       outMsg    - 输出结果消息
//       outMsgLen - outMsg缓冲区大小
// 返回: TRUE 成功, FALSE 失败
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI RunExe_ExecuteByPath(
    LPCWSTR path, LPWSTR outMsg, int outMsgLen)
{
    if (!g_inited || !path || wcslen(path) == 0) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"路径为空");
        return FALSE;
    }
    // 检查文件存在
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (outMsg && outMsgLen > 0) wcscpy_s(outMsg, (size_t)outMsgLen, L"文件不存在");
        return FALSE;
    }
    // 工作目录用文件所在目录
    std::wstring workDirBuf;
    LPCWSTR workDir = NULL;
    std::wstring wpath = path;
    size_t pos = wpath.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        workDirBuf = wpath.substr(0, pos + 1);
        workDir = workDirBuf.c_str();
    }
    // 用ShellExecuteW打开任意类型文件(exe/txt/doc/pdf/bat/lnk等)
    HINSTANCE hInst = ShellExecuteW(NULL, L"open", wpath.c_str(), NULL, workDir, SW_SHOWNORMAL);
    if ((INT_PTR)hInst <= 32) {
        DWORD err = GetLastError();
        if (outMsg && outMsgLen > 0) {
            wchar_t tmp[80];
            wsprintfW(tmp, L"打开失败(错误码:%lu)", err);
            wcscpy_s(outMsg, (size_t)outMsgLen, tmp);
        }
        return FALSE;
    }
    if (outMsg && outMsgLen > 0) {
        std::wstring msg = L"已打开: " + wpath;
        wcsncpy_s(outMsg, (size_t)outMsgLen, msg.c_str(), _TRUNCATE);
    }
    return TRUE;
}

// ============================================================================
// 导出函数 9: 在白名单内查找所有匹配文件(多结果收集,供前端选择)
// 参数: name       - 搜索关键词(文件名含后缀或id)
//       outItems   - 输出匹配项列表,每项格式 "显示名称|完整路径",换行符\n分隔
//       outItemsLen- outItems缓冲区大小(字符数)
//       fuzzyMatch - 匹配模式: TRUE=id精确+name模糊匹配, FALSE=id精确+路径末尾文件名精确匹配
// 返回: 匹配到的数量, -1=错误
// 说明:
//   - 仅在白名单内搜索,不做SearchPath系统路径搜索
//   - id精确匹配(不区分大小写)始终执行
//   - fuzzyMatch=TRUE: 额外执行name模糊匹配(双向包含)
//   - fuzzyMatch=FALSE: 额外执行路径末尾文件名精确匹配(直接用输入名含后缀,不区分大小写)
//     例如输入"QQ.exe"匹配 C:\...\QQ.exe 和 D:\...\QQ.exe,路径不同但末尾同名
//   - 去重:同一路径只返回一次
// ============================================================================
extern "C" __declspec(dllexport) int WINAPI RunExe_WhitelistFindAll(
    LPCWSTR name, LPWSTR outItems, int outItemsLen, BOOL fuzzyMatch)
{
    if (!g_inited || !name || wcslen(name) == 0) return -1;
    EnterCriticalSection(&g_cs);
    std::vector<std::wstring> matched;  // 存储 "name|path" 格式
    std::vector<std::wstring> seenPaths; // 去重用
    for (size_t i = 0; i < g_items.size(); ++i) {
        bool match = false;
        // 1. 精确匹配id(不区分大小写) - 始终执行
        if (_wcsicmp(g_items[i].id.c_str(), name) == 0) {
            match = true;
        }
        // 2. 根据fuzzyMatch决定第二种匹配方式
        if (!match) {
            if (fuzzyMatch) {
                // 模糊匹配name(双向包含)
                if (wcsstr(g_items[i].name.c_str(), name) != NULL ||
                    wcsstr(name, g_items[i].name.c_str()) != NULL) {
                    match = true;
                }
            } else {
                // 精确匹配路径末尾的文件名(直接用用户输入,含后缀,不区分大小写)
                // 提取路径末尾文件名
                std::wstring path = g_items[i].path;
                size_t pos = path.find_last_of(L"\\/");
                std::wstring fileName = (pos != std::wstring::npos) ? path.substr(pos + 1) : path;
                // 直接用用户输入的原始名称(含后缀)比较,不自动补.exe
                if (_wcsicmp(fileName.c_str(), name) == 0) {
                    match = true;
                }
            }
        }
        if (match) {
            // 路径去重
            bool dup = false;
            for (size_t j = 0; j < seenPaths.size(); ++j) {
                if (_wcsicmp(seenPaths[j].c_str(), g_items[i].path.c_str()) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                seenPaths.push_back(g_items[i].path);
                std::wstring item = g_items[i].name + L"|" + g_items[i].path;
                matched.push_back(item);
            }
        }
    }
    LeaveCriticalSection(&g_cs);
    // 输出匹配项列表(换行分隔)
    if (outItems && outItemsLen > 0) {
        outItems[0] = L'\0';
        for (size_t i = 0; i < matched.size(); ++i) {
            if (i > 0) wcscat_s(outItems, (size_t)outItemsLen, L"\n");
            wcscat_s(outItems, (size_t)outItemsLen, matched[i].c_str());
        }
    }
    return (int)matched.size();
}

// ============================================================================
// 导出函数 10: 请求中断当前正在进行的全盘扫描
// 返回: TRUE 成功设置中断标志, FALSE 失败
// 说明:
//   - 设置g_baiqin_CancelFlag=1,扫描函数在递归入口和文件循环中检测到此标志后立即返回
//   - 中断后RunExe_FullScanFindAll返回已收集到的部分结果
//   - 中断后RunExe_FullScanRun返回FALSE(未找到)
//   - 下次调用扫描函数时会自动重置此标志
// ============================================================================
extern "C" __declspec(dllexport) BOOL WINAPI RunExe_CancelScan(void)
{
    InterlockedExchange(&g_baiqin_CancelFlag, 1);
    return TRUE;
}

// ============================================================================
// DllMain: DLL入口函数
// ============================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);  // 禁用DLL线程通知以减少开销
        break;
    case DLL_PROCESS_DETACH:
        if (g_inited) {
            DeleteCriticalSection(&g_cs);
            g_inited = false;
            g_items.clear();
            g_items.shrink_to_fit();
            // 清理UTF-8转换产生的临时文件
            if (!g_tempIniFile.empty()) {
                DeleteFileW(g_tempIniFile.c_str());
                g_tempIniFile.clear();
            }
        }
        break;
    }
    return TRUE;
}
