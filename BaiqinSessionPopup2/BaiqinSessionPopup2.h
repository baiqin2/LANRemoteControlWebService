// ============================================================================
// BaiqinSessionPopup2.h
// 柏钦会话弹窗配置工具 - 硬编码配置区
// ----------------------------------------------------------------------------
// 本文件是纯宏 / 常量配置区，不依赖 MFC / GDI+ / 任何库头文件，
// 可被 G++（gcc）以 -fsyntax-only 直接静态检查，零依赖零报错。
// 所有默认值与 BaiqinSessionPopupConfig.h（正式弹窗读取值）保持一致。
// ============================================================================
#pragma once

// ============================================================================
// 一、窗口与布局
// ============================================================================
#define BAIQIN_CFG2_WIN_W           1080        // 主窗口宽度(像素，横向布局)
#define BAIQIN_CFG2_WIN_H           780         // 主窗口高度(像素；默认=最小缩放高度，780 更舒展)
#define BAIQIN_CFG2_TITLEBAR_H      44          // 自绘标题栏高度
#define BAIQIN_CFG2_STATUSBAR_H     28          // 底部状态栏高度
#define BAIQIN_CFG2_WND_CLASS       L"BaiqinSessionPopup2Cls"
#define BAIQIN_CFG2_WND_TITLE       L"柏钦会话弹窗 - 配置"

// 主窗口采用 WS_POPUP 无边框自绘标题栏，客户区尺寸即 1080x480

// ============================================================================
// 二、预览弹窗（与 BaiqinSessionPopup 正式弹窗尺寸完全一致）
// ============================================================================
#define BAIQIN_CFG2_POPUP_W         480         // 预览分层窗口宽度
#define BAIQIN_CFG2_POPUP_H         200         // 预览分层窗口高度
#define BAIQIN_CFG2_POPUP_CLASS     L"BaiqinSessionPopup2PreviewCls"
#define BAIQIN_CFG2_PREVIEW_TEXT    L"预览消息"  // 预览测试文字
#define BAIQIN_CFG2_ANIM_MS         100         // GIF 动画帧间隔 / 跑马灯帧间隔(毫秒)

// ============================================================================
// 三、INI 文件（均位于本程序 exe 同目录，与正式弹窗读取路径一致）
// ============================================================================
#define BAIQIN_CFG2_INI_CONFIG      L"BaiqinSessionPopupConfig.ini"  // 正式配置(保存按钮)
#define BAIQIN_CFG2_INI_TEMP        L"BaiqinSessionPopupTemp.ini"    // 预览临时配置(预览按钮)
#define BAIQIN_CFG2_SEC_PREVIEW     L"Preview"                        // 预览文字节(仅写 Temp.ini，不写 Config.ini)
#define BAIQIN_CFG2_PREVIEW_KEY     L"Text"                           // 预览文字键

// ============================================================================
// 四、资源
// ============================================================================
#define BAIQIN_CFG2_ICON_ID         101         // 图标资源 ID（与 .rc 中 IDI_ICON1 一致）
#ifndef IDI_ICON1
#define IDI_ICON1 BAIQIN_CFG2_ICON_ID           // .cpp 中 MAKEINTRESOURCE(IDI_ICON1) 所需
#endif
#define BAIQIN_CFG2_ICON_NAME       L"k06.ico"
#define BAIQIN_CFG2_GIF_K04         L"k04.gif"  // 左侧角色图
#define BAIQIN_CFG2_GIF_K05         L"k05.gif"  // 右侧气泡背景图

// ============================================================================
// 五、默认配置值（与 BaiqinSessionPopupConfig.h 完全一致，INI 缺失时使用）
// ============================================================================
// 5.1 文字样式
#define BAIQIN_CFG2_DEF_FONT_NAME   L"KaiTi"    // 字体名称(楷体)
#define BAIQIN_CFG2_DEF_FONT_SIZE   22          // 字号(像素)
#define BAIQIN_CFG2_DEF_FONT_WEIGHT L"normal"   // 粗细: normal / bold
#define BAIQIN_CFG2_DEF_TEXT_R      0           // 文字颜色 R
#define BAIQIN_CFG2_DEF_TEXT_G      0           // 文字颜色 G
#define BAIQIN_CFG2_DEF_TEXT_B      0           // 文字颜色 B

// 5.2 文字布局矩形(相对弹窗左上角, 像素)
#define BAIQIN_CFG2_DEF_RECT_LEFT   195
#define BAIQIN_CFG2_DEF_RECT_TOP    50
#define BAIQIN_CFG2_DEF_RECT_RIGHT  460
#define BAIQIN_CFG2_DEF_RECT_BOTTOM 155

// 5.3 跑马灯滚动
#define BAIQIN_CFG2_DEF_SCROLL_THRESHOLD 10     // 超过多少字触发滚动
#define BAIQIN_CFG2_DEF_SCROLL_SPEED  2         // 滚动速度(像素/帧)
#define BAIQIN_CFG2_DEF_SCROLL_LEFT   210       // 滚动区域左边界
#define BAIQIN_CFG2_DEF_SCROLL_RIGHT  445       // 滚动区域右边界

// 5.4 图像布局(相对弹窗左上角, 像素)
#define BAIQIN_CFG2_DEF_K04_X        0
#define BAIQIN_CFG2_DEF_K04_Y        10
#define BAIQIN_CFG2_DEF_K04_W        180
#define BAIQIN_CFG2_DEF_K04_H        180
#define BAIQIN_CFG2_DEF_K05_X        180
#define BAIQIN_CFG2_DEF_K05_Y        30
#define BAIQIN_CFG2_DEF_K05_W        290
#define BAIQIN_CFG2_DEF_K05_H        140

// ============================================================================
// 六、浅色主题色（RGB 0-255，全部为浅色美化，不使用暗色模式）
// ============================================================================
#define BAIQIN_CFG2_TITLE_C1_R       106        // 标题栏渐变起始 #6A5ACD
#define BAIQIN_CFG2_TITLE_C1_G       90
#define BAIQIN_CFG2_TITLE_C1_B       205
#define BAIQIN_CFG2_TITLE_C2_R       138        // 标题栏渐变结束 #8A7AE0
#define BAIQIN_CFG2_TITLE_C2_G       122
#define BAIQIN_CFG2_TITLE_C2_B       224

#define BAIQIN_CFG2_BG_R             247        // 窗口背景 #F7F8FB
#define BAIQIN_CFG2_BG_G             248
#define BAIQIN_CFG2_BG_B             251

#define BAIQIN_CFG2_CARD_BG_R        255        // 分组卡片背景 #FFFFFF
#define BAIQIN_CFG2_CARD_BG_G        255
#define BAIQIN_CFG2_CARD_BG_B        255
#define BAIQIN_CFG2_CARD_BORDER_R    227        // 卡片边框 #E3E7EE
#define BAIQIN_CFG2_CARD_BORDER_G    231
#define BAIQIN_CFG2_CARD_BORDER_B    238

#define BAIQIN_CFG2_TITLE_TEXT_R     106        // 卡片标题 / 主题紫 #6A5ACD
#define BAIQIN_CFG2_TITLE_TEXT_G     90
#define BAIQIN_CFG2_TITLE_TEXT_B     205

#define BAIQIN_CFG2_LABEL_R          102        // 字段标签 #666666
#define BAIQIN_CFG2_LABEL_G          102
#define BAIQIN_CFG2_LABEL_B          102

#define BAIQIN_CFG2_VALUE_R          51         // 输入框文字 #333333
#define BAIQIN_CFG2_VALUE_G          51
#define BAIQIN_CFG2_VALUE_B          51

#define BAIQIN_CFG2_INPUT_BG_R       250        // 输入框背景 #FAFBFD
#define BAIQIN_CFG2_INPUT_BG_G       251
#define BAIQIN_CFG2_INPUT_BG_B       253
#define BAIQIN_CFG2_INPUT_BORDER_R   208        // 输入框边框 #D0D5DD
#define BAIQIN_CFG2_INPUT_BORDER_G   213
#define BAIQIN_CFG2_INPUT_BORDER_B   221
#define BAIQIN_CFG2_FOCUS_R          106        // 聚焦输入框边框(紫色) #6A5ACD
#define BAIQIN_CFG2_FOCUS_G          90
#define BAIQIN_CFG2_FOCUS_B          205

#define BAIQIN_CFG2_STATUS_BG_R      240        // 状态栏背景 #F0F2F7
#define BAIQIN_CFG2_STATUS_BG_G      242
#define BAIQIN_CFG2_STATUS_BG_B      247
#define BAIQIN_CFG2_STATUS_TEXT_R    136        // 状态栏文字 #888888
#define BAIQIN_CFG2_STATUS_TEXT_G    136
#define BAIQIN_CFG2_STATUS_TEXT_B    136

#define BAIQIN_CFG2_GREEN1_R         39         // 保存按钮渐变起始 #27AE60
#define BAIQIN_CFG2_GREEN1_G         174
#define BAIQIN_CFG2_GREEN1_B         96
#define BAIQIN_CFG2_GREEN2_R         46         // 保存按钮渐变结束 #2ECC71
#define BAIQIN_CFG2_GREEN2_G         204
#define BAIQIN_CFG2_GREEN2_B         113

#define BAIQIN_CFG2_TOAST_BG_R       232        // Toast 提示背景(浅绿) #E8F8F0
#define BAIQIN_CFG2_TOAST_BG_G       248
#define BAIQIN_CFG2_TOAST_BG_B       240
#define BAIQIN_CFG2_TOAST_TEXT_R     27         // Toast 文字(深绿) #1E8449
#define BAIQIN_CFG2_TOAST_TEXT_G     132
#define BAIQIN_CFG2_TOAST_TEXT_B     73

// ============================================================================
// 七、布局数值
// ============================================================================
#define BAIQIN_CFG2_PAD              16         // 主体区外边距
#define BAIQIN_CFG2_CARD_GAP         12         // 卡片间距
#define BAIQIN_CFG2_ACTIONS_W        110        // 右侧按钮面板宽度
#define BAIQIN_CFG2_BTN_D            64         // 圆形按钮直径
#define BAIQIN_CFG2_BTN_GAP          41         // 两个圆形按钮间距(上下拉开41px,不重叠)
#define BAIQIN_CFG2_CARD_PAD         12         // 卡片内边距
#define BAIQIN_CFG2_LABEL_W          96         // 字段标签宽度
#define BAIQIN_CFG2_INPUT_H          25         // 输入框高度(默认780窗口下全部输入框=25)
#define BAIQIN_CFG2_PREVIEW_GAP      12         // 预览文字输入框与卡片区间距
#define BAIQIN_CFG2_INPUT_PAD_X      8          // 输入框文字左右内边距
#define BAIQIN_CFG2_ROUND            6          // 通用圆角半径

// ============================================================================
// 八、INI 节名 / 键名（与正式弹窗读取的完全一致）
// ============================================================================
#define BAIQIN_CFG2_SEC_TEXTSTYLE    L"TextStyle"
#define BAIQIN_CFG2_SEC_TEXTLAYOUT   L"TextLayout"
#define BAIQIN_CFG2_SEC_TEXTSCROLL   L"TextScroll"
#define BAIQIN_CFG2_SEC_IMAGELAYOUT  L"ImageLayout"

// ============================================================================
// 九、产品描述
// ============================================================================
#define BAIQIN_CFG2_PRODUCT_NAME     L"柏钦会话弹窗"
#define BAIQIN_CFG2_FILE_DESCRIPTION L"柏钦会话弹窗配置工具"
#define BAIQIN_CFG2_INTERNAL_NAME    L"BaiqinSessionPopup2"
#define BAIQIN_CFG2_ORIGINAL_FILENAME L"BaiqinSessionPopup2.exe"
