# 柏钦远控 · LANRemoteControlWebService

基于 C++ / Win32 的局域网远程控制与投屏后端解决方案，Visual Studio 2022 解决方案，包含 26 个工程（主服务 + 若干扩展 DLL + 独立后台服务 + 控制面板）。

## 功能概览

- 屏幕投屏（MJPEG 与 H.264 / fMP4 两种视频通道，浏览器 MSE 消费，失败自动回退 JPEG）
- 音频转发、网页端远程控制
- 文件浏览 / 上传 / 下载 / 删除与后台文件传输服务
- 远程进程管理、进程结束辅助、按白名单启动本地程序
- 桌面壁纸更换、键盘记录、键鼠宏录制、音乐子站、菜单导航子站等扩展模块
- 主服务以无窗口后台方式运行，控制面板（Master GUI）单独启停主服务

## 环境要求

- 操作系统：Windows x64
- 工具链：Visual Studio 2022（v143 工具集）+ Windows SDK
- 编译配置：`Release | x64`，静态运行时（`MultiThreaded / MT`）

## 构建

1. 用 Visual Studio 2022 打开 `LANRemoteControlWebService.sln`；
2. 解决方案配置选择 `Release`，平台选择 `x64`；
3. 生成解决方案即可。产物输出到 `x64\Release\`。

## 目录说明

| 路径 | 内容 |
|---|---|
| `LANRemoteControlWebService.cpp` / `.rc` / `.vcxproj` | 主服务工程 |
| `Baiqin01` ~ `BaiqinUploadqueue` 等目录 | 各扩展 DLL 与独立后台服务工程 |
| `BaiqinLANRemoteControlMaster` | 控制面板 GUI |
| `Shared\` | 工程间共享头文件 |
| `BaiqinBanBen.ini` | 版本号批量修改器的工程清单配置（不包含可执行程序） |

## 端口（默认）

| 用途 | 端口 |
|---|---|
| 主远控服务 | 7281 |
| 文件互传 | 7283 |
| 壁纸服务 | 7285 |
| 进程管理 | 7279 |
| 键盘记录 | 7287 |
| Master2 控制台 | 7299 |

## 使用声明

本项目仅用于管理你本人拥有或已获得明确授权的设备与局域网环境。使用时请遵守当地法律法规，未经授权不得对他人设备进行远程控制、记录或数据采集。

## 许可证

Copyright (C) 2026 柏钦软件工作室

基于 [Apache License 2.0](LICENSE) 开源，详见 `LICENSE` 文件。
