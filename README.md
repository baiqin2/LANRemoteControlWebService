# 柏钦局域网远控 Web 神器 · LANRemoteControlWebService

#### 介绍

局域网远程控制 Web 服务的 Windows 解决方案。基于 C++ / Win32，Visual Studio 2022 解决方案，包含 26 个工程（主服务 + 扩展 DLL + 独立后台服务 + 控制面板）。被控端启动服务后，控制端无需安装客户端，手机 / 平板 / PC 浏览器打开被控机局域网 IP 即可投屏、键鼠控制、文件互传与远程启动程序。

#### 功能概览

- 屏幕投屏（MJPEG 与 H.264 / fMP4 两种视频通道，浏览器 MSE 消费，失败自动回退 JPEG）
- 音频转发、网页端远程控制
- 文件浏览 / 上传 / 下载 / 删除与后台文件传输服务
- 远程进程管理、进程结束辅助、按白名单启动本地程序
- 桌面壁纸更换、键盘记录、键鼠宏录制、音乐子站、菜单导航子站等扩展模块
- 主服务以无窗口后台方式运行，控制面板（Master GUI）单独启停主服务

#### 软件架构

采用「主服务 + 多子进程 / 扩展 DLL」架构：

| 模块 | 作用 |
|---|---|
| LANRemoteControlWebService.exe | 主 Web 后端，提供浏览器控制台 |
| LANFileShareSvc.exe | 文件共享服务（上传 / 下载 / 搜索） |
| BaiqinLANRemoteControlMaster2.exe | 主控端系统托盘 GUI |
| BaiqinDynamicImageLibrary.exe | 屏幕捕获与 JPEG 编码 |
| BaiqinProcessManagement.exe | 进程查看与结束 |
| BaiqinKeyboardLogger.exe | 按键记录（可在设置中关闭） |
| LANRemoteWallpaperServer.exe | 远程壁纸设置 |
| BaiqinMacroRecord.dll | 键鼠宏录制（含音频采样） |
| BaiqinRegeditPage.dll | 远程注册表编辑 |

#### 环境要求

- 操作系统：Windows 10 / 11 x64
- 源码构建：Visual Studio 2022（v143 工具集）+ Windows SDK，编译配置 `Release | x64`，静态运行时（`MultiThreaded / MT`）

#### 安装与构建

**终端用户**：从 [Releases](https://gitee.com/baiqin1/LANRemoteControlWebService/releases) 下载安装包，在被控 Windows 10/11 x64 电脑上双击运行，按提示完成安装；启动「局域网远控神器」，点击「启动服务」，日志出现「服务已启动」后记下被控机局域网 IP。

**源码构建**：

1. 用 Visual Studio 2022 打开 `LANRemoteControlWebService.sln`；
2. 解决方案配置选择 `Release`，平台选择 `x64`；
3. 生成解决方案即可，产物输出到 `x64\Release\`。

#### 使用说明

1. 在同一局域网内任意设备浏览器打开 `http://被控机IP:7281/`；
2. 首页实时显示被控端屏幕，可直接使用页面上的虚拟鼠标 / 键盘操作；
3. 文件管理：访问 `http://被控机IP:7283/` 上传、下载或搜索文件；
4. 在「运行 EXE」页可远程启动程序，在进程管理页可结束进程；
5. 设置页（Settings）可自定义端口、投屏质量、帧率与上传限制。

#### 端口（默认）

| 用途 | 端口 |
|---|---|
| 主远控服务 | 7281 |
| 文件互传 | 7283 |
| 壁纸服务 | 7285 |
| 进程管理 | 7279 |
| 键盘记录 | 7287 |
| Master2 控制台 | 7299 |

#### 目录说明

| 路径 | 内容 |
|---|---|
| `LANRemoteControlWebService.cpp` / `.rc` / `.vcxproj` | 主服务工程 |
| `Baiqin01` ~ `BaiqinUploadqueue` 等目录 | 各扩展 DLL 与独立后台服务工程 |
| `BaiqinLANRemoteControlMaster` | 控制面板 GUI |
| `Shared\` | 工程间共享头文件 |
| `BaiqinBanBen.ini` | 版本号批量修改器的工程清单配置（不包含可执行程序） |

#### 使用声明

本项目仅用于管理你本人拥有或已获得明确授权的设备与局域网环境。使用时请遵守当地法律法规，未经授权不得对他人设备进行远程控制、记录或数据采集。

#### 参与贡献

1. Fork 本仓库；
2. 新建 `Feat_xxx` 分支；
3. 提交代码；
4. 新建 Pull Request。

#### 许可证

Copyright (C) 2026 柏钦软件工作室

基于 [Apache License 2.0](LICENSE) 开源，详见 `LICENSE` 文件。
