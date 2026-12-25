//=====================================================================
// BaiqinUploadqueue.cpp - 上传队列/实时进度 DLL
//---------------------------------------------------------------------
// 功能:
//   1. 维护"文件上传队列"内存状态(排队中/上传中/合并中/已完成/失败)
//      - FileApi.dll 在 init/chunk/merge 时通过本 DLL 接口登记/更新进度
//      - LANFileShareSvc.exe 通过本 DLL 生成 /Uploadqueue 页面与 JSON 数据
//   2. 提供两个页面接口:
//      - UploadQueueGenPage: 生成 /Uploadqueue 完整 HTML 页面
//        (含实时轮询 JS, 每 2 秒拉取 /Uploadqueue/data 刷新进度条)
//      - UploadQueueGenData: 生成 JSON 队列数据(供页面轮询)
//   3. 不开放新端口: 复用 LANFileShareSvc 已有 HTTP 端口(默认7283),
//      仅新增 URL 路径路由 /Uploadqueue 与 /Uploadqueue/data
//   4. 纯 Win32 原生 API, 无新增 lib 依赖
//   5. 队列上限默认 20, 由 LANFileShareSvc 启动时按
//      baiqin_config.ini [upload] max_upload_files 注入(范围 1~1000)
//=====================================================================
//FIX: 压制 MSVC CRT 安全警告(C4996)，如 strncpy/sprintf 等，防止 /WX 或 SDL 检查下编译失败
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cstring>
#include <cmath>

//=====================================================================
// 队列条目
//=====================================================================
struct UploadQueueItem {
    char       uploadId[96];       // 上传会话ID (确定性)
    char       fileName[520];      // 文件名 (UTF-8)
    long long  fileSize;           // 文件总大小(字节)
    long long  uploadedBytes;      // 已上传字节数
    long long  lastSpeedBytes;     // 速度计算: 上次字节
    ULONGLONG  lastTick;           // 最后活动时间(清理/速度)
    ULONGLONG  lastSpeedTick;      // 速度计算: 上次时间
    int        speedKBps;          // 估算速度 KB/s
    int        totalChunks;        // 总分片数
    int        currentChunk;       // 当前已上传分片数
    int        status;             // 0=排队中 1=上传中 2=合并中 3=已完成 4=失败 5=已取消
    int        seq;                // 入队序号(页面按此排序)
    int        chunkSize;          // 分片大小(字节)
    ULONGLONG  addTick;            // 入队时间戳(ms, GetTickCount64)
};

//=====================================================================
// 全局状态(进程内共享: FileApi.dll 与 LANFileShareSvc.exe 同进程加载)
//=====================================================================
static CRITICAL_SECTION          g_qCs;
static bool                      g_qCsInit  = false;
static std::vector<UploadQueueItem> g_items;   // 按入队顺序
static int                       g_maxItems = 20;
static int                       g_nextSeq  = 1;

//=====================================================================
// 内部工具
//=====================================================================
static void QCsEnsure() {
    if (!g_qCsInit) {
        InitializeCriticalSection(&g_qCs);
        g_qCsInit = true;
    }
}

// 清理: 已完成/失败/取消的条目保留 60 秒供页面查看后移除
static void QCleanupExpired() {
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_items.size(); ) {
        if (g_items[i].status >= 3 && now - g_items[i].lastTick > 60000ULL)
            g_items.erase(g_items.begin() + i);
        else
            ++i;
    }
}

// 修剪: 总条目数不超过 上限*2+8, 超出移除最旧
static void QTrim() {
    int cap = g_maxItems * 2 + 8;
    if (cap < 16) cap = 16;
    while ((int)g_items.size() > cap)
        g_items.erase(g_items.begin());
}

static UploadQueueItem* QFind(const char* uploadId) {
    for (size_t i = 0; i < g_items.size(); ++i) {
        if (strcmp(g_items[i].uploadId, uploadId) == 0)
            return &g_items[i];
    }
    return NULL;
}

// JSON 字符串转义(UTF-8 输入)
static std::string JsonEscape(const char* s) {
    std::string out;
    if (!s) return out;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        unsigned char c = *p;
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char tmp[8];
                    snprintf(tmp, sizeof(tmp), "\\u%04x", c);
                    out += tmp;
                } else {
                    out += (char)c;
                }
        }
    }
    return out;
}

//=====================================================================
// 【导出】初始化(幂等)
//=====================================================================
extern "C" __declspec(dllexport) void UploadQueueInit(void) {
    QCsEnsure();
    EnterCriticalSection(&g_qCs);
    LeaveCriticalSection(&g_qCs);
}

//=====================================================================
// 【导出】设置队列上限(LANFileShareSvc 启动时按 ini 注入)
//=====================================================================
extern "C" __declspec(dllexport) void UploadQueueSetLimit(int maxItems) {
    QCsEnsure();
    EnterCriticalSection(&g_qCs);
    if (maxItems < 1) maxItems = 1;
    if (maxItems > 1000) maxItems = 1000;
    g_maxItems = maxItems;
    QTrim();
    LeaveCriticalSection(&g_qCs);
}

//=====================================================================
// 【导出】文件入队(FileApi 在 ApiUploadInit 成功后调用)
//   chunkSize 用于计算总分片数; 若为 0 则由 totalChunks 后续更新
//=====================================================================
extern "C" __declspec(dllexport) void UploadQueueAdd(
    const char* uploadId, const char* fileNameUtf8,
    long long fileSize, int chunkSize)
{
    if (!uploadId || !uploadId[0]) return;
    QCsEnsure();
    EnterCriticalSection(&g_qCs);
    QCleanupExpired();

    UploadQueueItem* it = QFind(uploadId);
    if (it) {
        // 断点续传重入: 刷新信息, 不重复入队
        if (fileNameUtf8 && fileNameUtf8[0]) {
            strncpy(it->fileName, fileNameUtf8, sizeof(it->fileName) - 1);
            it->fileName[sizeof(it->fileName) - 1] = '\0';
        }
        it->fileSize = fileSize;
        if (chunkSize > 0) {
            it->chunkSize = chunkSize;
            it->totalChunks = (int)((fileSize + chunkSize - 1) / chunkSize);
        }
        it->lastTick = GetTickCount64();
        if (it->status >= 3) it->status = 0; // 重新上传
        LeaveCriticalSection(&g_qCs);
        return;
    }

    UploadQueueItem ni;
    memset(&ni, 0, sizeof(ni));
    strncpy(ni.uploadId, uploadId, sizeof(ni.uploadId) - 1);
    if (fileNameUtf8) {
        strncpy(ni.fileName, fileNameUtf8, sizeof(ni.fileName) - 1);
        ni.fileName[sizeof(ni.fileName) - 1] = '\0';
    }
    ni.fileSize  = fileSize;
    ni.chunkSize = chunkSize > 0 ? chunkSize : 5 * 1024 * 1024;
    if (chunkSize > 0)
        ni.totalChunks = (int)((fileSize + chunkSize - 1) / chunkSize);
    ni.status = 0;                 // 排队中
    ni.addTick = GetTickCount64();
    ni.seq   = g_nextSeq++;
    ni.lastTick = GetTickCount64();
    ni.lastSpeedTick = GetTickCount64();
    g_items.push_back(ni);
    QTrim();
    LeaveCriticalSection(&g_qCs);
}

//=====================================================================
// 【导出】更新进度(FileApi 在 ApiUploadChunk 成功后调用)
//   uploadedBytes: 本分片字节数(内部累加)
//   currentChunk : 已完成分片数(该分片之后)
//   status       : 1=上传中 2=合并中
//=====================================================================
extern "C" __declspec(dllexport) void UploadQueueUpdate(
    const char* uploadId, long long uploadedBytes, int currentChunk, int status)
{
    if (!uploadId || !uploadId[0]) return;
    QCsEnsure();
    EnterCriticalSection(&g_qCs);
    UploadQueueItem* it = QFind(uploadId);
    if (it) {
        ULONGLONG now = GetTickCount64();
        if (status == 2) {
            it->uploadedBytes = uploadedBytes;   // 合并中: 绝对已合并字节(可为0=合并开始清零)
        } else if (uploadedBytes > 0) {
            it->uploadedBytes += uploadedBytes;  // 上传中: 增量
            // 速度估算: 相邻两次更新间隔 >= 500ms 时计算
            if (now - it->lastSpeedTick >= 500 && now > it->lastSpeedTick) {
                long long delta = it->uploadedBytes - it->lastSpeedBytes;
                double sec = (double)(now - it->lastSpeedTick) / 1000.0;
                if (sec > 0.05 && delta > 0)
                    it->speedKBps = (int)((delta / sec) / 1024.0);
                it->lastSpeedBytes = it->uploadedBytes;
                it->lastSpeedTick = now;
            } else if (it->lastSpeedTick == 0) {
                it->lastSpeedBytes = it->uploadedBytes;
                it->lastSpeedTick = now;
            }
        }
        if (status == 2)
            it->currentChunk = currentChunk;      // 合并中: 覆盖(当前合并到的分片)
        else if (currentChunk > it->currentChunk)
            it->currentChunk = currentChunk;
        if (status >= 1 && status <= 2)
            it->status = status;
        it->lastTick = now;
    }
    LeaveCriticalSection(&g_qCs);
}

//=====================================================================
// 【导出】结束一个上传(FileApi 在 merge 成功/失败、或 cancel 时调用)
//   finalStatus: 3=已完成 4=失败 5=已取消
//   条目保留 60 秒供 /Uploadqueue 页面查看
//=====================================================================
extern "C" __declspec(dllexport) void UploadQueueRemove(
    const char* uploadId, int finalStatus)
{
    if (!uploadId || !uploadId[0]) return;
    QCsEnsure();
    EnterCriticalSection(&g_qCs);
    UploadQueueItem* it = QFind(uploadId);
    if (it) {
        it->status  = finalStatus;
        it->lastTick = GetTickCount64();
    }
    LeaveCriticalSection(&g_qCs);
}
//=====================================================================
// 【导出】查询条目状态: -1=不存在, 否则返回 status
//   (FileApi 在 ApiUploadInit 检测"合并中"状态, 防网页刷新后重复触发合并)
//=====================================================================
extern "C" __declspec(dllexport) int UploadQueueStatus(const char* uploadId) {
    if (!uploadId || !uploadId[0]) return -1;
    QCsEnsure();
    EnterCriticalSection(&g_qCs);
    UploadQueueItem* it = QFind(uploadId);
    int st = it ? it->status : -1;
    LeaveCriticalSection(&g_qCs);
    return st;
}

//=====================================================================
// 【导出】生成 /Uploadqueue 页面 HTML
//=====================================================================
static const char* UQ_PAGE_HTML =
"<!DOCTYPE html>\r\n"
"<html lang=\"zh-CN\">\r\n"
"<head>\r\n"
"<meta charset=\"utf-8\">\r\n"
"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0, maximum-scale=1.0, user-scalable=no\">\r\n"
"<title>\xe4\xb8\x8a\xe4\xbc\xa0\xe9\x98\x9f\xe5\x88\x97</title>\r\n"
"<style>\r\n"
"*{margin:0;padding:0;box-sizing:border-box;-webkit-tap-highlight-color:transparent}\r\n"
"body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI','PingFang SC','Microsoft YaHei',Roboto,sans-serif;background:#f0f2f5;color:#333;-webkit-font-smoothing:antialiased}\r\n"
".container{max-width:640px;margin:0 auto;padding:14px 14px 70px 14px}\r\n"
".header{text-align:center;padding:16px 0 12px}\r\n"
".header h1{font-size:20px;font-weight:600;color:#1a1a1a;letter-spacing:1px}\r\n"
".header .sub{font-size:12px;color:#999;margin-top:4px}\r\n"
".back-btn{position:fixed;top:14px;left:14px;padding:8px 16px;border:none;border-radius:20px;background:#fff;color:#e33;font-size:14px;font-weight:600;cursor:pointer;z-index:150;display:flex;align-items:center;gap:4px;box-shadow:0 1px 4px rgba(0,0,0,.1)}\r\n"
".back-btn:active{background:#ffe0e0}\r\n"
".stats{display:flex;gap:8px;margin-bottom:10px}\r\n"
".stat{flex:1;background:#fff;border-radius:12px;padding:10px;text-align:center;box-shadow:0 1px 3px rgba(0,0,0,.06)}\r\n"
".stat .n{font-size:20px;font-weight:700;color:#007aff}\r\n"
".stat .l{font-size:12px;color:#888;margin-top:2px}\r\n"
".list{background:#fff;border-radius:12px;overflow:hidden;box-shadow:0 1px 3px rgba(0,0,0,.06)}\r\n"
".item{padding:12px 14px;border-bottom:1px solid #f5f5f5}\r\n"
".item:last-child{border-bottom:none}\r\n"
".item .name{font-size:14px;font-weight:500;color:#1a1a1a;word-break:break-all;margin-bottom:6px}\r\n"
".item .row{display:flex;align-items:center;gap:8px}\r\n"
".bar{flex:1;height:8px;border-radius:4px;background:#eef1f5;overflow:hidden}\r\n"
".bar i{display:block;height:100%;border-radius:4px;background:linear-gradient(90deg,#007aff,#00c6ff);transition:width .5s}\r\n"
".bar i.done{background:linear-gradient(90deg,#34c759,#30d158)}\r\n"
".bar i.err{background:#ff3b30}\r\n"
".bar i.wait{background:#c7c7cc}\r\n"
".pct{font-size:12px;color:#007aff;min-width:42px;text-align:right;font-weight:600}\r\n"
".status{font-size:12px;color:#888;flex-shrink:0;padding:2px 8px;border-radius:8px;background:#f5f7fa}\r\n"
".status.up{color:#007aff;background:#e8f4ff}\r\n"
".status.merge{color:#af52de;background:#f3e8ff}\r\n"
".status.done{color:#34c759;background:#e8ffe8}\r\n"
".status.err{color:#ff3b30;background:#ffe8e8}\r\n"
".status.wait{color:#8e8e93;background:#f0f0f0}\r\n"
".status.warn{color:#ff9500;background:#fff0e8}\r\n"
".empty{text-align:center;padding:50px 0;color:#999;font-size:14px}\r\n"
".empty .big{font-size:44px;margin-bottom:12px}\r\n"
".delsect{margin-top:14px}\r\n"
".delsect .dt{font-size:14px;font-weight:600;color:#1a1a1a;padding:10px 2px 8px;display:flex;align-items:center;gap:6px}\r\n"
".delsect .dt .dot{width:8px;height:8px;border-radius:50%;background:#ff9500}\r\n"
".delbtn{flex-shrink:0;border:none;border-radius:8px;padding:4px 10px;font-size:12px;cursor:pointer;background:#fff0e8;color:#ff6b00}\r\n"
".delbtn:active{background:#ffe0cc}\r\n"
".status.delrun{color:#ff6b00;background:#fff0e8}\r\n"
".cryptsect{margin-top:14px}\r\n"
".cryptsect .dt{font-size:14px;font-weight:600;color:#1a1a1a;padding:10px 2px 8px;display:flex;align-items:center;gap:6px}\r\n"
".cryptsect .dt .dot{width:8px;height:8px;border-radius:50%;background:#5856d6}\r\n"
".status.cryptrun{color:#5856d6;background:#f0effc}\r\n"
".footer{text-align:center;padding:18px 0;color:#bbb;font-size:11px}\r\n"
"/* ---- protect list button + modal ---- */\r\n"
".protect-btn{position:fixed;top:14px;right:14px;width:44px;height:44px;border:none;border-radius:50%;background:#fff;font-size:20px;cursor:pointer;z-index:150;box-shadow:0 1px 4px rgba(0,0,0,.1);display:flex;align-items:center;justify-content:center}\r\n"
".protect-btn:active{background:#f0f0f0}\r\n"
".pmask{position:fixed;top:0;left:0;right:0;bottom:0;background:rgba(0,0,0,.55);z-index:290;display:none;align-items:center;justify-content:center;padding:20px}\r\n"
".pmask.show{display:flex}\r\n"
".ppanel{background:#fff;border-radius:16px;width:100%;max-width:560px;max-height:80vh;display:flex;flex-direction:column;overflow:hidden;box-shadow:0 8px 30px rgba(0,0,0,.3)}\r\n"
".ppanel .ph{padding:14px 16px;border-bottom:1px solid #f0f0f0;display:flex;align-items:center;justify-content:space-between}\r\n"
".ppanel .ph .t{font-size:15px;font-weight:600;color:#1a1a1a}\r\n"
".ppanel .ph .x{font-size:22px;color:#999;cursor:pointer;line-height:1;background:none;border:none;padding:0 4px}\r\n"
".ppanel .psum{padding:10px 16px;font-size:12px;color:#666;background:#fafafa;line-height:1.8;word-break:break-all}\r\n"
".ppanel .psum .ok{color:#2e7d32;font-weight:600}\r\n"
".ppanel .psum .bad{color:#e53935;font-weight:600}\r\n"
".ppanel .plist{flex:1;overflow:auto;padding:8px 16px 16px;font-size:13px;color:#333}\r\n"
".ppanel .plist div{padding:5px 0;border-bottom:1px dashed #f2f2f2;word-break:break-all}\r\n"
"</style>\r\n"
"</head>\r\n"
"<body>\r\n"
"<div class=\"container\">\r\n"
"  <div class=\"header\"><h1>\xe4\xb8\x8a\xe4\xbc\xa0\xe9\x98\x9f\xe5\x88\x97</h1><div class=\"sub\">\xe5\xae\x9e\xe6\x97\xb6\xe5\x88\xb7\xe6\x96\xb0\xe4\xb8\xad</div></div>\r\n"
"  <div class=\"stats\">\r\n"
"    <div class=\"stat\"><div class=\"n\" id=\"stUp\">0</div><div class=\"l\">\xe8\xbf\x9b\xe8\xa1\x8c\xe4\xb8\xad</div></div>\r\n"
"    <div class=\"stat\"><div class=\"n\" id=\"stWait\">0</div><div class=\"l\">\xe6\x8e\x92\xe9\x98\x9f\xe4\xb8\xad</div></div>\r\n"
"    <div class=\"stat\"><div class=\"n\" id=\"stDone\">0</div><div class=\"l\">\xe5\xb7\xb2\xe5\xae\x8c\xe6\x88\x90</div></div>\r\n"
"  </div>\r\n"
"  <div class=\"list\" id=\"list\"></div>\r\n"
"  <div class=\"delsect\">\r\n"
"    <div class=\"dt\"><span class=\"dot\"></span>\xe5\x88\xa0\xe9\x99\xa4\xe4\xbb\xbb\xe5\x8a\xa1\xe8\xbf\x9b\xe5\xba\xa6</div>\r\n"
"    <div class=\"list\" id=\"delList\"></div>\r\n"
"  </div>\r\n"
"  <div class=\"cryptsect\">\r\n"
"    <div class=\"dt\"><span class=\"dot\"></span>\xe5\x8a\xa0\xe8\xa7\xa3\xe5\xaf\x86\xe4\xbb\xbb\xe5\x8a\xa1\xe8\xbf\x9b\xe5\xba\xa6</div>\r\n"
"    <div class=\"list\" id=\"cryptList\"></div>\r\n"
"  </div>\r\n"
"  <div class=\"footer\">\xe9\xa1\xb5\xe9\x9d\xa2\xe6\xaf\x8f\x20\x32\x20\xe7\xa7\x92\xe8\x87\xaa\xe5\x8a\xa8\xe5\x88\xb7\xe6\x96\xb0</div>\r\n"
"</div>\r\n"
"<button class=\"back-btn\" onclick=\"location.href='/'\">\xe2\x9d\x8c\x20\xe8\xbf\x94\xe5\x9b\x9e\xe6\x96\x87\xe4\xbb\xb6\xe4\xbc\xa0\xe8\xbe\x93</button>\r\n"
"<button class=\"protect-btn\" onclick=\"openPL()\" title=\"\xe5\x88\xa0\xe9\x99\xa4\xe4\xbf\x9d\xe6\x8a\xa4\xe5\x90\x8d\xe5\x8d\x95\">\xf0\x9f\x9b\xa1</button>\r\n"
"<div class=\"pmask\" id=\"pMask\" onclick=\"if(event.target===this)closePL()\">\r\n"
"  <div class=\"ppanel\">\r\n"
"    <div class=\"ph\"><span class=\"t\">\xf0\x9f\x9b\xa1 \xe5\x88\xa0\xe9\x99\xa4\xe4\xbf\x9d\xe6\x8a\xa4\xe5\x90\x8d\xe5\x8d\x95</span><button class=\"x\" onclick=\"closePL()\">&times;</button></div>\r\n"
"    <div class=\"psum\" id=\"pSum\">\xe6\xad\xa3\xe5\x9c\xa8\xe8\xaf\xbb\xe5\x8f\x96...</div>\r\n"
"    <div class=\"plist\" id=\"pList\"></div>\r\n"
"  </div>\r\n"
"</div>\r\n"
"<script>\r\n"
"function esc(s){return (s||'').replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/\"/g,'&quot;')}\r\n"
"function fmtSize(n){n=Number(n)||0;if(n>=1073741824)return (n/1073741824).toFixed(1)+' GB';if(n>=1048576)return (n/1048576).toFixed(1)+' MB';if(n>=1024)return (n/1024).toFixed(1)+' KB';return n+' B'}\r\n"
"function refresh(){\r\n"
"  fetch('/Uploadqueue/data').then(function(r){return r.json()}).then(function(d){\r\n"
"    var items=d.items||[];\r\n"
"    document.getElementById('stUp').textContent=d.uploading||0;\r\n"
"    document.getElementById('stWait').textContent=d.queueing||0;\r\n"
"    document.getElementById('stDone').textContent=d.done||0;\r\n"
"    var list=document.getElementById('list');\r\n"
"    if(!items.length){list.innerHTML='<div class=\"empty\"><div class=\"big\">\\ud83d\\udcc1</div>\xe5\xbd\x93\xe5\x89\x8d\xe6\x97\xa0\xe4\xb8\x8a\xe4\xbc\xa0\xe4\xbb\xbb\xe5\x8a\xa1</div>';return}\r\n"
"    var h='';\r\n"
"    for(var i=0;i<items.length;i++){\r\n"
"      var it=items[i];\r\n"
"      var cls={0:'wait',1:'up',2:'merge',3:'done',4:'err',5:'wait'}[it.status]||'wait';\r\n"
"      var stTxt={0:'\xe6\x8e\x92\xe9\x98\x9f\xe4\xb8\xad',1:'\xe4\xb8\x8a\xe4\xbc\xa0\xe4\xb8\xad',2:'\xe5\x90\x88\xe5\xb9\xb6\xe4\xb8\xad',3:'\xe5\xb7\xb2\xe5\xae\x8c\xe6\x88\x90',4:'\xe5\xa4\xb1\xe8\xb4\xa5',5:'\xe5\xb7\xb2\xe5\x8f\x96\xe6\xb6\x88'}[it.status]||'';\r\n"
"      var pct=Math.max(0,Math.min(100,it.percent));\r\n"
"      h+='<div class=\"item\"><div class=\"name\">'+esc(it.fileName)+'</div><div class=\"row\">'+\r\n"
"         '<div class=\"bar\"><i class=\"'+cls+'\" style=\"width:'+pct+'%\"></i></div>'+\r\n"
"         '<div class=\"pct\">'+pct+'%</div>'+\r\n"
"         '<div class=\"status '+cls+'\">'+stTxt+'</div>'+\r\n"
"         '</div><div style=\"font-size:11px;color:#999;margin-top:4px\">'+fmtSize(it.fileSize)+\r\n"
"         ' \xc2\xb7 '+(it.timeText||'')+' '+(it.chunkText||'')+' '+(it.speedText||'')+'</div></div>';\r\n"
"    }\r\n"
"    list.innerHTML=h;\r\n"
"  }).catch(function(){/* poll fail */});\r\n"
"}\r\n"
"function refreshDel(){\r\n"
"  fetch('/Uploadqueue/deldata').then(function(r){return r.json()}).then(function(d){\r\n"
"    var tasks=d.tasks||[];\r\n"
"    var list=document.getElementById('delList');\r\n"
"    if(!list)return;\r\n"
"    if(!tasks.length){list.innerHTML='<div class=\"empty\"><div class=\"big\">\\ud83d\\uddd1\\ufe0f</div>\xe5\xbd\x93\xe5\x89\x8d\xe6\x97\xa0\xe5\x88\xa0\xe9\x99\xa4\xe4\xbb\xbb\xe5\x8a\xa1</div>';return}\r\n"
"    var h='';\r\n"
"    for(var i=0;i<tasks.length;i++){\r\n"
"      var it=tasks[i];\r\n"
"      var cls={0:'wait',1:'delrun',2:'done',3:'err',4:'wait'}[it.status]||'wait';\r\n"
"      var stTxt={0:'\xe6\x8e\x92\xe9\x98\x9f\xe4\xb8\xad',1:'\xe5\x88\xa0\xe9\x99\xa4\xe4\xb8\xad',2:'\xe5\xb7\xb2\xe5\xae\x8c\xe6\x88\x90',3:'\xe5\xa4\xb1\xe8\xb4\xa5',4:'\xe5\xb7\xb2\xe5\x8f\x96\xe6\xb6\x88'}[it.status]||'';\r\n"
"      var pct=Math.max(0,Math.min(100,it.percent));\r\n"
"      var detail;if(it.status===2||it.status===3||it.status===4){detail=(it.status===4?('\xe5\xb7\xb2\xe5\x88\xa0\xe9\x99\xa4 '+it.done+' \xe9\xa1\xb9'):('\xe6\x88\x90\xe5\x8a\x9f '+it.done+' \xe9\xa1\xb9'))+(it.blocked>0?(' \xc2\xb7 \xe5\x8f\x97\xe4\xbf\x9d\xe6\x8a\xa4 '+it.blocked):'')+(it.failed>0?(' \xc2\xb7 \xe5\xa4\xb1\xe8\xb4\xa5 '+it.failed+' \xe9\xa1\xb9'):'');}else{detail=(it.total>0?(''+it.done+'/'+it.total+' \xe9\xa1\xb9'):'\xe6\x89\xab\xe6\x8f\x8f\xe4\xb8\xad')+(it.blocked>0?(' \xc2\xb7 \xe5\x8f\x97\xe4\xbf\x9d\xe6\x8a\xa4 '+it.blocked):'')+(it.failed>0?(' \xc2\xb7 \xe5\xa4\xb1\xe8\xb4\xa5 '+it.failed):'');}\r\n"
"      var cancelBtn=(it.status===0||it.status===1)?'<button class=\"delbtn\" onclick=\"cancelDel(\\''+it.taskId+'\\')\">\xe5\x8f\x96\xe6\xb6\x88</button>':'';\r\n"
"      h+='<div class=\"item\"><div class=\"name\">'+delEsc(it.name)+'</div><div class=\"row\">'+\r\n"
"         '<div class=\"bar\"><i class=\"'+cls+'\" style=\"width:'+pct+'%\"></i></div>'+\r\n"
"         '<div class=\"pct\">'+pct+'%</div>'+\r\n"
"         '<div class=\"status '+cls+'\">'+stTxt+'</div>'+cancelBtn+\r\n"
"         '</div><div style=\"font-size:11px;color:#999;margin-top:4px\">'+(it.kind===1?'\xe6\xb8\x85\xe7\xa9\xba\xe6\x96\x87\xe4\xbb\xb6\xe5\xa4\xb9 \xc2\xb7 ':'')+detail+'</div></div>';\r\n"
"    }\r\n"
"    list.innerHTML=h;\r\n"
"  }).catch(function(){/* poll fail */});\r\n"
"}\r\n"
"function delEsc(s){return (s||'').replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/\"/g,'&quot;')}\r\n"
"function cancelDel(taskId){\r\n"
"  if(!confirm('\xe7\xa1\xae\xe5\xae\x9a\xe5\x8f\x96\xe6\xb6\x88\xe8\xaf\xa5\xe5\x88\xa0\xe9\x99\xa4\xe4\xbb\xbb\xe5\x8a\xa1\xef\xbc\x9f\xe5\xb7\xb2\xe5\x88\xa0\xe9\x99\xa4\xe7\x9a\x84\xe6\x96\x87\xe4\xbb\xb6\xe4\xb8\x8d\xe4\xbc\x9a\xe6\x81\xa2\xe5\xa4\x8d'))return;\r\n"
"  fetch('/api/delete/cancel',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({taskId:taskId})})\r\n"
"    .then(function(r){return r.json()}).then(function(j){if(j&&j.ok){refreshDel();}else{alert((j&&j.err)||'\xe5\x8f\x96\xe6\xb6\x88\xe5\xa4\xb1\xe8\xb4\xa5')}})\r\n"
"    .catch(function(){});\r\n"
"}\r\n"
"function refreshCrypt(){\r\n"
"  fetch('/Uploadqueue/crypdata').then(function(r){return r.json()}).then(function(d){\r\n"
"    var tasks=(d&&d.tasks)||[];\r\n"
"    var list=document.getElementById('cryptList');\r\n"
"    if(!list)return;\r\n"
"    if(!tasks.length){list.innerHTML='<div class=\"empty\"><div class=\"big\">\\ud83d\\udd12</div>\xe5\xbd\x93\xe5\x89\x8d\xe6\x97\xa0\xe5\x8a\xa0\xe8\xa7\xa3\xe5\xaf\x86\xe4\xbb\xbb\xe5\x8a\xa1</div>';return}\r\n"
"    var h='';\r\n"
"    for(var i=0;i<tasks.length;i++){\r\n"
"      var it=tasks[i];\r\n"
"      var cls={0:'wait',1:'cryptrun',2:'done',3:'err',4:'wait',5:'warn'}[it.status]||'wait';\r\n"
"      var stTxt={0:'\xe6\x8e\x92\xe9\x98\x9f\xe4\xb8\xad',1:'\xe8\xbf\x9b\xe8\xa1\x8c\xe4\xb8\xad',2:'\xe5\xb7\xb2\xe5\xae\x8c\xe6\x88\x90',3:'\xe5\xa4\xb1\xe8\xb4\xa5',4:'\xe5\xb7\xb2\xe5\x8f\x96\xe6\xb6\x88',5:'\xe9\x83\xa8\xe5\x88\x86\xe5\xae\x8c\xe6\x88\x90'}[it.status]||'';\r\n"
"      var pct=Math.max(0,Math.min(100,it.percent));\r\n"
"      var kindTxt=it.kind===1?'\xe8\xa7\xa3\xe5\xaf\x86':'\xe5\x8a\xa0\xe5\xaf\x86';\r\n"
"      var detail=kindTxt+((it.status===3||it.status===5)&&it.err?(' \xc2\xb7 '+it.err):'');\r\n"
"      h+='<div class=\"item\"><div class=\"name\">'+esc(it.name)+'</div><div class=\"row\">'+\r\n"
"         '<div class=\"bar\"><i class=\"'+cls+'\" style=\"width:'+pct+'%\"></i></div>'+\r\n"
"         '<div class=\"pct\">'+pct+'%</div>'+\r\n"
"         '<div class=\"status '+cls+'\">'+stTxt+'</div>'+\r\n"
"         '</div><div style=\"font-size:11px;color:#999;margin-top:4px\">'+detail+'</div></div>';\r\n"
"    }\r\n"
"    list.innerHTML=h;\r\n"
"  }).catch(function(){/* poll fail */});\r\n"
"}\r\n"
"/* ===== protect list (read-only) ===== */\r\n"
"function closePL(){document.getElementById('pMask').classList.remove('show')}\r\n"
"function openPL(){\r\n"
"  var sum=document.getElementById('pSum');var list=document.getElementById('pList');\r\n"
"  document.getElementById('pMask').classList.add('show');\r\n"
"  sum.textContent='\xe6\xad\xa3\xe5\x9c\xa8\xe8\xaf\xbb\xe5\x8f\x96...';list.innerHTML='';\r\n"
"  fetch('/api/protect/list').then(function(r){return r.json()}).then(function(j){\r\n"
"    if(!j||!j.ok){sum.textContent='\xe8\xaf\xbb\xe5\x8f\x96\xe5\xa4\xb1\xe8\xb4\xa5\x3a\x20'+((j&&j.err)||'\xe6\x9c\xaa\xe7\x9f\xa5\xe9\x94\x99\xe8\xaf\xaf');return}\r\n"
"    var d=j.dll||{};var names=d.names||[];\r\n"
"    sum.innerHTML='\xe5\xbd\x93\xe5\x89\x8d\xe7\x94\x9f\xe6\x95\x88 <b>'+names.length+'\x20\xe9\xa1\xb9\x20\xc2\xb7\x20\xe6\x8c\x87\xe7\xba\xb9\x20'+esc(String(d.hash))+'\x20\xc2\xb7\x20\xe6\x9e\x84\xe5\xbb\xba\x20'+esc(d.built||'')+'\x20\x28'+esc(d.arch||'')+'\x29</b><br>'+(j.consistent?'<span class=\"ok\">\xe2\x9c\x94\x20\xe5\xae\xbf\xe4\xb8\xbb\xe4\xb8\x8e\x20\x46\x69\x6c\x65\x41\x70\x69\x2e\x64\x6c\x6c\x20\xe5\x90\x8d\xe5\x8d\x95\xe4\xb8\x80\xe8\x87\xb4</span>':'<span class=\"bad\">\xe2\x9a\xa0\x20\xe5\xae\xbf\xe4\xb8\xbb\xe4\xb8\x8e\x20\x46\x69\x6c\x65\x41\x70\x69\x2e\x64\x6c\x6c\x20\xe5\x90\x8d\xe5\x8d\x95\xe4\xb8\x8d\xe4\xb8\x80\xe8\x87\xb4\x2c\x20\xe8\xaf\xb7\xe9\x87\x8d\xe6\x96\xb0\xe7\xbc\x96\xe8\xaf\x91\xe5\xb9\xb6\xe9\x87\x8d\xe5\x90\xaf\xe6\x9c\x8d\xe5\x8a\xa1</span>');\r\n"
"    var h='';for(var i=0;i<names.length;i++){h+='<div>'+(i+1)+'. '+esc(names[i])+'</div>'}\r\n"
"    list.innerHTML=h||'<div>\xe5\x90\x8d\xe5\x8d\x95\xe4\xb8\xba\xe7\xa9\xba</div>';\r\n"
"  }).catch(function(){sum.textContent='\xe8\xaf\xbb\xe5\x8f\x96\xe5\xa4\xb1\xe8\xb4\xa5\x3a\x20\xe7\xbd\x91\xe7\xbb\x9c\xe9\x94\x99\xe8\xaf\xaf'});\r\n"
"}\r\n"
"refreshDel();\r\n"
"setInterval(refreshDel,2000);\r\n"
"refreshCrypt();\r\n"
"setInterval(refreshCrypt,2000);\r\n"
"refresh();\r\n"
"setInterval(refresh,2000);\r\n"
"</script>\r\n"
"</body>\r\n"
"</html>\r\n";

extern "C" __declspec(dllexport) int UploadQueueGenPage(char* buffer, int bufferSize) {
    if (!buffer || bufferSize <= 0) return -1;
    size_t len = strlen(UQ_PAGE_HTML);
    if ((int)len >= bufferSize) return -1;
    memcpy(buffer, UQ_PAGE_HTML, len);
    buffer[len] = '\0';
    return (int)len;
}

//=====================================================================
// 【导出】生成 JSON 队列数据(/Uploadqueue/data)
//   返回: {"items":[{...}...],"queueing":N,"uploading":N,"done":N}
//=====================================================================
extern "C" __declspec(dllexport) int UploadQueueGenData(char* buffer, int bufferSize) {
    if (!buffer || bufferSize <= 0) return -1;
    QCsEnsure();
    EnterCriticalSection(&g_qCs);
    QCleanupExpired();

    std::string out;
    out.reserve(8192);
    out += "{\"items\":[";
    int q = 0, u = 0, d = 0;
    for (size_t i = 0; i < g_items.size(); ++i) {
        const UploadQueueItem& it = g_items[i];
        if (it.status == 0) ++q;
        else if (it.status == 1 || it.status == 2) ++u;
        else if (it.status == 3) ++d;

        long long pct = (it.fileSize > 0) ? (it.uploadedBytes * 100 / it.fileSize) : 0;
        if (pct > 100) pct = 100;
        if (it.status == 3) pct = 100;

        char speedText[48] = "";
        if (it.speedKBps > 0)
            snprintf(speedText, sizeof(speedText), "~%d KB/s", it.speedKBps);
        char chunkText[48] = "";
        if (it.totalChunks > 0)
            snprintf(chunkText, sizeof(chunkText), "\xe5\x88\x86\xe7\x89\x87 %d/%d", it.currentChunk, it.totalChunks);
        // 入队时间(HH:MM:SS, 由 addTick 换算为墙钟时间显示)
        char timeText[16] = "";
        if (it.addTick != 0) {
            ULONGLONG nowTick = GetTickCount64();
            if (nowTick >= it.addTick) {
                ULONGLONG elSec = (nowTick - it.addTick) / 1000ULL;
                SYSTEMTIME stNow, stAdd;
                GetLocalTime(&stNow);
                FILETIME ft;
                ULARGE_INTEGER ui;
                SystemTimeToFileTime(&stNow, &ft);
                ui.LowPart = ft.dwLowDateTime; ui.HighPart = ft.dwHighDateTime;
                if (ui.QuadPart >= elSec * 10000000ULL) ui.QuadPart -= elSec * 10000000ULL;
                ft.dwLowDateTime = ui.LowPart; ft.dwHighDateTime = ui.HighPart;
                if (FileTimeToSystemTime(&ft, &stAdd))
                    snprintf(timeText, sizeof(timeText), "%02d:%02d:%02d", stAdd.wHour, stAdd.wMinute, stAdd.wSecond);
            }
        }

        char buf[700];
        snprintf(buf, sizeof(buf),
            "%s{\"seq\":%d,\"fileName\":\"%s\",\"fileSize\":%lld,\"uploadedBytes\":%lld,"
            "\"percent\":%lld,\"status\":%d,\"totalChunks\":%d,\"currentChunk\":%d,"
            "\"speedKBps\":%d,\"chunkText\":\"%s\",\"speedText\":\"%s\",\"timeText\":\"%s\"}",
            (i > 0 ? "," : ""),
            it.seq,
            JsonEscape(it.fileName).c_str(),
            it.fileSize, it.uploadedBytes,
            pct, it.status, it.totalChunks, it.currentChunk,
            it.speedKBps, chunkText, speedText, timeText);
        out += buf;
    }
    char tail[128];
    snprintf(tail, sizeof(tail), "],\"queueing\":%d,\"uploading\":%d,\"done\":%d}", q, u, d);
    out += tail;
    LeaveCriticalSection(&g_qCs);

    if ((int)out.size() >= bufferSize) return -1;
    memcpy(buffer, out.data(), out.size());
    buffer[out.size()] = '\0';
    return (int)out.size();
}

//=====================================================================
// DLL 入口
//=====================================================================
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    (void)hModule;
    (void)reason;
    (void)lpReserved;
    return TRUE;
}
