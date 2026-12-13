// ============================================================================
// BaiqinLANRemoteControlMaster.h
// 局域网远控神器 - 头文件配置区
// ============================================================================
// 集中配置: 产品描述 / 版本号 / 窗口标题
// 修改本头文件即可, 无需改 cpp 或 rc
// 文件编码: UTF-8 with BOM
// ============================================================================
#pragma once

// ---- 产品描述 (任务管理器详细信息页可见) ----
#define BAIQIN_MASTER_FILE_DESCRIPTION      "柏钦局域网远控神器控制面板"
// 描述信息宽字符版 (与 BAIQIN_MASTER_FILE_DESCRIPTION 文案一致, 任务栏/Alt+Tab 标题用)
#define BAIQIN_MASTER_FILE_DESCRIPTION_W    L"柏钦局域网远控神器控制面板"
#define BAIQIN_MASTER_PRODUCT_NAME         "柏钦局域网远控神器"
#define BAIQIN_MASTER_INTERNAL_NAME        "BaiqinLANRemoteControlMaster"
#define BAIQIN_MASTER_ORIGINAL_FILENAME    "BaiqinLANRemoteControlMaster.exe"
#define BAIQIN_MASTER_COMMENTS             "Master GUI; k02.gif released by BaiqinDynamicImageLibrary.exe. | Licensed under the Apache License, Version 2.0"

// ---- 版本号 (主,次,修订,构建) — 全解决方案统一版本号, 升级时改这 4 个数字 ----
#define BAIQIN_MASTER_VERSION_MAJOR        2
#define BAIQIN_MASTER_VERSION_MINOR        42
#define BAIQIN_MASTER_VERSION_REV          0
#define BAIQIN_MASTER_VERSION_BUILD        0

// ---- "保存并停止"按钮行为 ----
// 1 = 保存配置并停止远控服务后, 界面保持打开, 仅状态胶囊刷新为已停止 (当前采用)
// 0 = 保存并停止后关闭界面 (原有行为)
#define BAIQIN_MASTER_SAVESTOP_KEEP_UI     1

// ---- 保存成功轻提示弹窗 (Toast) ----
// 点击"保存并停止"且 ini 配置写入成功时弹出: 深色圆角浮层 + 绿色对勾 + 白色文字,
// 停留 TOAST_LINGER_MS 毫秒后整体透明度逐步下降至 0, 最后自动销毁窗口
// 文案按主控服务 (LANRemoteControlWebService.exe) 状态自动判断, 左侧 logo 两种均保留
#define BAIQIN_MASTER_TOAST_TEXT_SAVED          L"设置已保存！"                  // 主控服务本就未运行时
#define BAIQIN_MASTER_TOAST_TEXT_SAVED_STOPPED  L"设置已保存，远控服务已停止！"  // 主控服务运行中, 保存并停止后
#define BAIQIN_MASTER_TOAST_LINGER_MS      1500   // 停留时长 (毫秒)
#define BAIQIN_MASTER_TOAST_FADE_STEP_MS   30     // 渐隐步进间隔 (毫秒)
#define BAIQIN_MASTER_TOAST_FADE_STEP      12     // 每步降低的透明度 (255->0 约 0.6 秒)

// ---- 状态胶囊 (顶部状态栏) ----
// 边框宽度 (px): 加长以容纳运行中的连接提示文案
#define BAIQIN_MASTER_STATUS_PILL_WIDTH    600
// 状态文字前缀: 两种状态下固定不变
#define BAIQIN_MASTER_STATUS_PREFIX        L"远控状态："
// 停止状态文案 (跟在前缀后)
#define BAIQIN_MASTER_STATUS_STOPPED       L"OFF"
// 运行状态文案模板 (跟在前缀后): %s = 本机 IPv4 地址, %d = 服务端口 (链接两侧为中文双引号)
#define BAIQIN_MASTER_STATUS_RUNNING_FMT   L"运行中，可通过浏览器地址栏输入“http://%s:%d”进行连接！"

// ---- 窗口标题 (仅控制自绘标题栏文字; 任务栏/Alt+Tab 标题见 BAIQIN_MASTER_FILE_DESCRIPTION_W) ----
// 置空 = 窗口左上角不显示标题文案 (按运行截图要求保留无标题; 渐变标题条与最小化/关闭按钮保留)
#define BAIQIN_MASTER_WINDOW_TITLE         L""

// ---- 窗口尺寸模式 ----
// 0 = 固定大小窗口 (950x795), 不可手动缩放边框/角落 (当前采用)
// 1 = 允许拖动边缘/角落手动缩放 (恢复原有行为)
#define BAIQIN_MASTER_WINDOW_RESIZABLE     0

// ---- GIF 资源相关 ----
#define BAIQIN_MASTER_GIF_FILENAME         L"k02.gif"
#define BAIQIN_MASTER_DYNLIB_EXE           L"BaiqinDynamicImageLibrary.exe"
