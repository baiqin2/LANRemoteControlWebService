// ============================================================================
// BaiqinSessionPopupConfig.h
// 柏钦会话弹窗 - 头文件配置区
// ============================================================================
#pragma once

// ---- 命名管道名称 (WebService 连接用) ----
#define BAIQIN_PIPE_NAME                L"\\\\.\\pipe\\BaiqinSessionPopup"

// ---- 资源文件名 (由 BaiqinDynamicImageLibrary.exe 释放) ----
#define BAIQIN_POPUP_K04_GIF            L"k04.gif"   // 左侧角色
#define BAIQIN_POPUP_K05_GIF            L"k05.gif"   // 右侧气泡背景

// ---- 弹窗尺寸(像素) ----
#define BAIQIN_POPUP_W                  480
#define BAIQIN_POPUP_H                  200
#define BAIQIN_POPUP_DISPLAY_MS         5000        // 显示时长
#define BAIQIN_POPUP_FADE_STEP          15          // 淡出步长
#define BAIQIN_POPUP_CLOSE_BTN_SIZE     26          // 气泡左上角关闭按钮直径(像素)

// ---- 宿主进程守护配置 ----
#define BAIQIN_HOST_PROCESS_NAME        L"LANRemoteControlWebService.exe"
#define BAIQIN_HOST_CHECK_INTERVAL_MS    4230        // 宿主检测间隔 4.23秒

// ---- 防重复启动互斥体名称 (系统命名对象，不落地文件) ----
#define BAIQIN_APP_MUTEX_NAME           L"BaiqinSessionPopup_SingleInstance_2024"

// ---- 弹窗文字样式与布局默认值 (INI缺失时使用) ----
#define BAIQIN_INI_FILENAME             L"BaiqinSessionPopupConfig.ini"

// 默认字体
// 【字体兜底】程序运行时检测：若本机未安装该字体组件（换电脑/精简系统），
// 自动跟随当前 Windows 系统默认 UI 字体（当前操作系统是什么字体，显示就是什么字体），
// 兜底链：配置字体 → 系统默认消息字体(SPI_GETNONCLIENTMETRICSW) → Microsoft YaHei UI
#define BAIQIN_DEFAULT_FONT_NAME        L"KaiTi"        // 字体名称(楷体)
#define BAIQIN_DEFAULT_FONT_SIZE        22              // 字体大小(像素)
#define BAIQIN_DEFAULT_FONT_WEIGHT      FW_NORMAL       // 字体粗细 FW_NORMAL/FW_BOLD

// 默认文字颜色 (RGB 0-255)
#define BAIQIN_DEFAULT_TEXT_R           0
#define BAIQIN_DEFAULT_TEXT_G           0
#define BAIQIN_DEFAULT_TEXT_B           0

// 默认文字显示矩形坐标 (相对于窗口左上角，像素)
#define BAIQIN_DEFAULT_RECT_LEFT         195
#define BAIQIN_DEFAULT_RECT_TOP          50
#define BAIQIN_DEFAULT_RECT_RIGHT       460
#define BAIQIN_DEFAULT_RECT_BOTTOM       155

// 默认跑马灯滚动配置
#define BAIQIN_DEFAULT_SCROLL_THRESHOLD  10          // 超过多少字触发滚动
#define BAIQIN_DEFAULT_SCROLL_SPEED      2           // 滚动速度(像素/帧，约100ms/帧)
#define BAIQIN_DEFAULT_SCROLL_LEFT       210         // 跑马灯滚动区域左边界(绝对坐标)
#define BAIQIN_DEFAULT_SCROLL_RIGHT      445         // 跑马灯滚动区域右边界(绝对坐标)

// ---- k04/k05 图像绘制坐标默认值 (相对于窗口左上角, 像素) ----
#define BAIQIN_DEFAULT_K04_X        0
#define BAIQIN_DEFAULT_K04_Y        10
#define BAIQIN_DEFAULT_K04_W        180
#define BAIQIN_DEFAULT_K04_H        180
#define BAIQIN_DEFAULT_K05_X        180
#define BAIQIN_DEFAULT_K05_Y        30
#define BAIQIN_DEFAULT_K05_W        290
#define BAIQIN_DEFAULT_K05_H        140

// ---- 产品描述 ----
#define BAIQIN_POPUP_PRODUCT_NAME       L"柏钦会话弹窗"
#define BAIQIN_POPUP_FILE_DESCRIPTION   L"柏钦会话弹窗 - 网站消息弹窗通知"
#define BAIQIN_POPUP_INTERNAL_NAME      L"BaiqinSessionPopup"
#define BAIQIN_POPUP_ORIGINAL_FILENAME  L"BaiqinSessionPopup.exe"
