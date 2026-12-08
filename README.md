# VaporView

`VaporView` 是一个基于 Qt Widgets 的桌面程序。当前主界面面向 EPSILON 组合导航、PTB210/BMP390 气压来源、HC2A/SHT45 温湿度来源、SDFM300 激光测距模块、TEC103 激光温控器、AI-8288 八路温控器和本地 TCP 波形流，提供串口接入、实时数据显示、RTK/NTRIP 转发、会话记录、离线查看和轨迹查看能力。

## 快速开始

主侧栏“水汽定标”支持 FPGA 峰值导入、线性验证模型拟合、参数历史版本和可追溯初始浓度。正式算法及温压补偿待确认事项见[实现与待补全清单](docs/water_calibration.md)。

主侧栏“运动控制”支持 EM-FWC3 三路电机定位、步进、回零、连续运动与停止。设备通过本机 USB 虚拟串口独立连接，FPGA 中转或远端采集模式下仍保持直连；配置入口、可选 SDK 部署与验证说明见 [EM-FWC3 接入说明](docs/emfwc3.md)。

FPGA 模式支持 HC2A 环境温湿度、SDFM300 测距、AI8 八路扫描、两台 TEC103 温控、新版 DM422 及 PPS/UTC 状态。现场 TEC103 分别使用 LC0/LC1 GPIO TTL、38400/8N1，每台均访问内部 TC1；已读到实体型号和固件。接线、ASCII 协议及本地/远程行为见 [TEC103 双 GPIO 接入说明](docs/tec103_gpio.md)和 [SDFM300 接入说明](docs/sdfm300.md)。此次复用并重新加载已有原始 UART BIT，无需改 RTL 或重新生成镜像；旧 6A RS485 实现与历史验证见 [RD105 历史记录](docs/rd105.md)。

### 依赖

- Qt 6.10.1+（Core, Widgets, SerialPort, Network, Svg）
- CMake 3.21+, Ninja
- Windows: MSVC 2022 Build Tools
- Linux ARM64: GCC/G++, `qt6-base-dev`, `qt6-serialport-dev`

### 构建

```powershell
# Windows
# Set VAPORVIEW_QT_MSVC_PREFIX to the local Qt 6.10.1 MSVC 2022 Kit directory first.
powershell -ExecutionPolicy Bypass -File .\scripts\build-windows-msvc2022.ps1 -Action Rebuild

# Linux ARM64
./scripts/build-linux-arm64.sh rebuild
```

### 运行

```text
Windows: .\build\Release\VaporView.exe
Linux:   ./build/Release/VaporView
```

### Windows 安装权限

Windows 安装包默认安装到 `C:\VaporView`，也支持选择带空格或中文的普通目录。主程序、Sky、SkyCore、SkyTui、更新重启器和权限诊断工具均使用 `asInvoker` manifest，日常运行不要求管理员权限；安装器和维护工具只在安装、修复、更新文件时可能请求 UAC。

安装或更新完成后，安装目录内 EXE、DLL、Qt 插件、`resources`、`drivers`、`data`、日志、配置、缓存、记录目录、维护工具和后续新增文件会继承发起安装的交互用户 Full Control。项目不向 `Everyone`、`Users` 或 `Authenticated Users` 授予 Full Control，也不把运行数据迁移到用户目录。详细检查和修复命令见 [docs/windows_permissions.md](docs/windows_permissions.md)。

安装根目录包含 `.vaporview-install-root` marker；权限工具只接受有效 VaporView 安装根，并在 `verify` 中使用目标交互用户 token 执行有效权限检查和实际文件探针。

### VaporViewSkyCore + VaporViewSkyTui

地面 GUI 内置 Gateway 支持两种连接方式。Windows 离线安装包预置十年期证书及明文 PEM 私钥，并自动注册该服务器证书。全新安装后启动地面端，在本机 Edge 打开 `https://127.0.0.1:8443/` 即可查询状态与测量、控制设备和录制，并通过 WSS 订阅实时数据。独立验收机可直接用浏览器访问地面机当前的局域网地址，例如 `https://192.168.10.37:8443/`。随包证书覆盖 12 个常用网段，尚未信任该自签证书的浏览器首次会提示确认。数据首页左上角可逐设备连接和断开，同一网页的“网关调试”显示实际出站请求、缓存及 Session 同步进度。出站转发复用现有 SkyCore 数据流，支持有界离线缓存、受限远程命令和地面 Session 同步。[GUI Gateway 操作与协议](docs/gui_gateway.md)

天空端推荐拆成两个进程运行：

- `VaporViewSkyCore`：核心采集进程，负责设备采集、本地记录、天空-地面数传链路和本机 IPC Server。不创建 Qt Widgets 窗口，不依赖 TUI。天空-地面数传默认使用 TCP Server `0.0.0.0:39100`，也可切回串口。
- `VaporViewSkyTui`：本机调试客户端，通过 `127.0.0.1:39001` 连接 SkyCore。TUI 退出或崩溃不影响 SkyCore 继续采集、落盘和数传；SkyCore 重启后 TUI 会自动重连。
- `VaporViewSky`：兼容入口，在同一个进程内启动 SkyCore 运行时、本机 IPC 和 TUI，旧命令行仍可用；新现场调试推荐优先使用两个独立进程。

SkyCore 启动后开启遥测和本机 IPC，设备保持待命。地面端接入后可在标题栏连接设备，或在首页逐台连接。本机 TUI 可用 `/connect all` 发起连接。模拟设备同样等待连接指令。

保存配置时，待命设备继续等待连接指令。同一路径中已连接或正在连接的设备会按新的连接参数重连，禁用设备会断开。切换设备直连或 FPGA 中转后，在新路径下发起连接。

Sky 端正式设备、遥测、记录和模拟覆盖见 [docs/sky_device_coverage.md](docs/sky_device_coverage.md)。

```powershell
# Windows 飞行模式：只启动核心，默认 TCP 数传 0.0.0.0:39100
.\build\Release\VaporViewSkyCore.exe --profile flight

# Windows 现场调试：窗口 1 启动核心，窗口 2 启动 TUI
.\build\Release\VaporViewSkyCore.exe --profile debug
.\build\Release\VaporViewSkyTui.exe --connect 127.0.0.1:39001

# 模拟数据调试
.\build\Release\VaporViewSkyCore.exe --sky-simulate-data
.\build\Release\VaporViewSkyTui.exe --connect 127.0.0.1:39001

# 显式 TCP 参数
.\build\Release\VaporViewSkyCore.exe --telemetry-transport tcp --telemetry-host 0.0.0.0 --telemetry-tcp-port 39100 --sky-simulate-data

# 串口兼容模式；COM10 及以上端口也可以显式使用 Win32 路径
.\build\Release\VaporViewSkyCore.exe --telemetry-transport serial --telemetry-port COM50 --telemetry-baud 921600 --sky-simulate-data
.\build\Release\VaporViewSkyCore.exe --telemetry-transport serial --telemetry-port \\.\COM50 --telemetry-baud 921600 --sky-simulate-data

# 正常退出 SkyCore：在 Core 控制台按 Ctrl+C/Ctrl+Break，或输入 quit 回车
# 如果 Core 在另一个窗口或后台运行，可用本机 IPC 请求退出
.\build\Release\VaporViewSkyTui.exe --connect 127.0.0.1:39001 --shutdown-core
```

```bash
# Linux / macOS
./build/Release/VaporViewSkyCore --sky-simulate-data
./build/Release/VaporViewSkyTui --connect 127.0.0.1:39001

# 串口兼容模式
./build/Release/VaporViewSkyCore --telemetry-transport serial --telemetry-port /tmp/vapor_sky --telemetry-baud 921600 --sky-simulate-data
```

兼容入口和旧后台天空端模式仍可使用：

```powershell
.\build\Release\VaporViewSky.exe --sky-simulate-data
.\build\Release\VaporView.exe --mode sky --sky-simulate-data

# 旧串口命令仍兼容：只传 --telemetry-port 且未传 --telemetry-transport 时，会自动按串口模式运行
.\build\Release\VaporViewSky.exe --telemetry-port COM50 --telemetry-baud 921600 --sky-simulate-data
.\build\Release\VaporView.exe --mode sky --telemetry-port COM50 --telemetry-baud 921600 --sky-simulate-data
```

常用 TUI 命令：

```text
/help
/status
/devices
/device overview
/home
/connect all
/reconnect lidar
/connect rd105
/connect ai8
/record start
/record pause
/record stop
/waveform off
/waveform on
/config show
/core stop
/quit
```

`/quit` 只退出 TUI，独立 `VaporViewSkyCore` 会继续采集、落盘和数传；`/core stop` 会通过本机 IPC 请求 SkyCore 正常退出。

`/device overview` 会打开天空端设备总览页。该页是终端 TUI 页面，不创建 Qt GUI 窗口，用于在天空端本机查看坐标/姿态、环境量、记录/系统状态、波形预览、峰值趋势和最近日志。页面显示的是低频快照，不按完整高频采集频率重绘界面；完整高频数据仍继续进入天空端采集和本地记录链路。

频率含义：

- `Acquisition Rate`：天空端真实设备采集频率，例如 EPSILON、气压槽、温湿度槽、SDFM300、RD105、AI-8 和 Wave TCP 的采集/接收频率。
- `Recording Rate`：天空端本地 session 写盘频率，例如 CSV 摘要和原始波形记录频率。
- `Telemetry Rate`：天空端通过数传下发给地面端的频率，例如 `TelemetryBasic`、`WaveformFeature`、`WaveformDownsampled`。
- `TUI Render Rate`：终端显示刷新频率。TUI 使用 screen buffer diff 局部刷新，布局不变时不会持续 clear screen 全屏重绘。

快捷键：

```text
Enter 执行命令
Ctrl+P 打开 command palette
Tab 切换焦点 / 命令候选
Esc 关闭候选；在设备总览页返回首页
Up/Down 选择候选或滚动日志
PageUp/PageDown 滚动日志
Ctrl+L 清空可视日志
Ctrl+C 退出 TUI；独立 SkyCore 继续运行
```

天空-地面 TCP 闭环测试：

```text
天空端: VaporViewSkyCore.exe --sky-simulate-data
地面端: VaporView.exe，在首页选择天空-地面接收模式（英文界面为 Sky-Ground Receive Mode），链路类型默认 TCP。现场默认连接 Sky IP 192.168.1.2、Port 39100；本机测试可改为 127.0.0.1、39100。
```

本机虚拟串口闭环测试：

```text
Windows: com0com 创建 COM50 <-> COM51
Linux/macOS: socat -d -d pty,raw,echo=0,link=/tmp/vapor_sky pty,raw,echo=0,link=/tmp/vapor_ground

天空端: VaporViewSkyCore.exe --telemetry-transport serial --telemetry-port COM50 --telemetry-baud 921600 --sky-simulate-data
地面端: VaporView.exe，在首页选择天空-地面接收模式（英文界面为 Sky-Ground Receive Mode），链路类型切到 Serial，连接 COM51 @ 921600
```

H300 网桥使用说明：

- H300 网口可作为透明网桥使用。使用 TCP 数传时，天空端机器运行 `VaporViewSkyCore` 并监听 `0.0.0.0:39100`，地面端机器在天空-地面接收模式下连接天空端 IP，默认 `192.168.1.2:39100`。
- 电脑和天空端设备需要手动配置到同一网段的静态 IP，例如天空端 `192.168.1.2`、地面端 `192.168.1.5`。H300 不负责替应用层自动分配 VaporView 的 TCP 端点。
- 串口数传仍可用，但 H300 模块 TTL 串口固定 `115200 bps`。如果通过 H300 TTL 串口做兼容链路，需要同时把天空端和地面端串口遥测波特率改为 `115200`。

天空-地面接收模式下，地面端工具栏的“开始记录 / 暂停记录 / 结束记录”会通过数传下发到天空端。天空端收到开始记录命令后在普通模式同一个默认 `data/` 目录下创建 `session_yyyy-MM-dd_HH-mm-ss`，并把 EPSILON、气压槽、温湿度槽、SDFM300 和 TCP 波形的原始数据写入统一 `raw/*.dat`；RD105 和 AI-8288 写入结构化温控 CSV。天空端状态包会同步回传记录状态、时长、遥测行数和各 raw/CSV 文件记录条数，地面端右侧记录状态卡实时显示这些关键计数。

本文档只描述当前仓库中可以直接从代码、构建脚本和随仓库文档确认的内容。对应代码入口主要是：

- `CMakeLists.txt`
- `include/`
- `src/`
- `docs/`
- `tools/`
- `scripts/`

## 当前功能

- Qt Widgets 图形界面，应用名和窗口标题为 `VaporView`，应用版本为 `1.0.1`。
- 中英文界面切换、F11 全屏、70% / 80% / 90% / 100% / 115% / 130% 字号缩放。
- 串口刷新、手动端口输入与自动识别；正式设备配置覆盖 EPSILON、PTB210/BMP390、HC2A/SHT45、SDFM300、RD105、AI-8288 和 Wave TCP。
- EPSILON `FDILink` 组合导航数据解析、包频率配置、RTCM 串口配置、主天线杆臂配置。
- PTB210/BMP390 气压、HC2A/SHT45 温湿度、SDFM300 距离数据显示与频率统计。
- RD105 双通道温控与 AI-8288 八路温控数据显示、参数页面和当前产品化控制入口。
- TCP 波形监视，默认连接 `127.0.0.1:8888`，显示原始信号、归一化二次谐波和峰值趋势。
- RTK NTRIP 配置对话框，基于内置 RTKLIB `strsvr` 把 NTRIP 输入转发到串口或 TCP Client 输出。
- 会话记录：手动开始、暂停、结束，按配置写入 `session_*` 目录。
- 数据查看器：读取已记录的 `session.json`、`sensors/sensor_summary.csv` 和 `raw/waveform.dat`，同时兼容旧会话的设备命名路径与 `waveform/*.dat`，显示波形、峰值、温湿度、气压和关联 CSV 行。
- 轨迹查看器：从会话 CSV 中提取 RTK 轨迹点，支持 OpenStreetMap、天地图矢量和天地图卫星底图；天地图底图需要用户提供 Key。
- 诊断脚本：EPSILON 串口探测、EPSILON 主口恢复、TCP 波形模拟发送。

## 项目结构

```text
VaporView/
├── CMakeLists.txt
├── CMakePresets.json
├── cmake/          模块化构建配置
├── docs/           协议、架构、测试和使用文档
├── include/        稳定公共数据与协议接口
├── resources/      样式、图标和运行时资源
├── scripts/        Windows/Linux 构建与诊断脚本
├── src/
│   ├── app/        地面端、天空端和 TUI 程序入口
│   ├── ground/     地面端界面与业务协调
│   │   ├── main/       地面端主窗口
│   │   ├── session/    会话加载、查看、播放和导出
│   │   ├── devices/    地面端设备协调
│   │   ├── trajectory/ 轨迹地图界面
│   │   └── widgets/    地面端复用控件
│   ├── sky/        天空端核心、设备、IPC 和 TUI
│   ├── shared/     共享协议、配置、主题和会话格式
│   ├── geo/        地理计算
│   ├── map3d/      可选三维地图
│   └── rtk/        RTKLIB 封装
├── tests/          自动化测试
├── third_party/    随仓库构建的第三方依赖
└── tools/          串口与数据诊断工具
```

完整 target 边界、依赖方向和模块职责见 [docs/architecture.md](docs/architecture.md)。
自绘 Popup 菜单的结构、QAction 绑定、菜单行 objectName 和键盘导航规则见
[docs/menu_architecture.md](docs/menu_architecture.md)。ScreenShotTool-MCP /
Windows UI Automation 的菜单 selector 和验收路径见
[docs/ui_automation.md](docs/ui_automation.md)。

说明：

- `build/`、`data/`、`AGENTS.md` 等本地文件在 `.gitignore` 中忽略，不属于交付源码。
- `third_party/rtklib` 参与当前 RTK 流服务构建，并带有 `third_party/rtklib/LICENSE.txt`。
- `third_party/um982_driver` 和 `third_party/hipnuc_driver` 的源码仍被 `CMakeLists.txt` 编入 `VaporView`，但当前主窗口配置面板没有把 UM982 或独立 HiPNUC IMU 作为可选择设备行展示。

## 统一工具链

以后各平台统一使用本节工具链，不再使用 Windows MinGW / MSYS2 / UCRT64 作为项目交付验证链。

### Windows 64 位

- Visual Studio 2022 Build Tools，安装 `Desktop development with C++` / MSVC x64 工具。
- 地面端使用 Qt 6.10 或更高版本的 MSVC Kit，包含 Qt HTTP Server 和 Qt WebSockets 模块。路径由每台机器本地配置提供。
- CMake，推荐 `3.21+`，本仓库提供 `CMakePresets.json`。
- Ninja，优先使用 VS2022 CMake Tools 随附的 `ninja.exe`。

#### 当前本机验证版本

以下版本用于当前 Windows 本机的 `build/Release` 验证；更新本机工具链后应同步维护本节。文档只记录工具名和版本，不记录安装绝对路径。

- Qt 6.10.1 MSVC 2022 64-bit：VaporView 的交付验证套件。
- Qt 6.10.1 MinGW 64-bit：本机并存的辅助套件，不作为项目交付验证链。
- Qt 工具：QMake 3.1；`qtpaths`、`moc`、`uic`、`rcc`、`windeployqt` 6.10.1。
- Qt GUI 工具：Qt Designer、Qt Assistant、Qt Linguist 6.10.1。
- Qt Creator：18.0.1；其 `qsb` 工具 6.10.1。
- Qt Design Studio：4.8.1；其 `qsb` 工具 6.9.2。
- Qt Installer Framework：4.8.1；`binarycreator`、`archivegen`、`devtool`、`repogen` 为 4.8.1.0。
- CMake：3.28.1；Ninja：1.13.2。
- MSVC 编译器：19.44.35226，工具集 14.44.35207。
- VaporView 当前配置的 Qt 模块：`Core`、`Gui`、`Widgets`、`Network`、`OpenGL`、`OpenGLWidgets`、`SerialPort`、`Svg`、`Test`、`Concurrent`。

本机如果缺少 VS2022 Build Tools，可以并排安装到 VS2022 目录，不覆盖已有 VS 或 Qt：

```powershell
winget install --id Microsoft.VisualStudio.2022.BuildTools --exact --accept-package-agreements --accept-source-agreements --override "--quiet --wait --norestart --nocache --installPath `"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools`" --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.VC.CMake.Project --add Microsoft.VisualStudio.Component.Windows11SDK.22621"
```

Windows 构建入口脚本 `scripts/build-windows-msvc2022.ps1` 是可同步的通用脚本，不保存本机固定路径。每台机器可以设置环境变量或传参：

```powershell
$env:VAPORVIEW_QT_MSVC_PREFIX = "<本机 Qt 6 MSVC Kit 路径>"
powershell -ExecutionPolicy Bypass -File .\scripts\build-windows-msvc2022.ps1 -Action Rebuild
```

也可以新建本地包装脚本 `scripts/build-windows-msvc2022.local.ps1`，在其中写入本机 Qt / VS / CMake / Ninja 路径后转调用通用脚本；`scripts/*.local.ps1` 已被 `.gitignore` 忽略，不参与同步。

```powershell
.\scripts\build-windows-msvc2022.local.ps1 -Action Rebuild
```

### Linux ARM64

- ARM64 Linux 原生环境。
- GCC/G++。
- Qt 6 开发包。
- CMake `3.21+`。
- Ninja。

Ubuntu / Debian ARM64 上可使用：

```bash
sudo apt update
sudo apt install -y build-essential cmake ninja-build qt6-base-dev qt6-serialport-dev qt6-svg-dev
```

构建地面端时还需要同一 Qt 6.10 或更高版本的 Qt HTTP Server 和 Qt WebSockets 开发包。系统仓库版本较旧时，使用包含这两个模块的 Qt Kit。仅构建机载产品沿用原有 Qt 组件。

如 Qt 6 安装在非系统路径，设置：

```bash
export VAPORVIEW_QT6_PREFIX=/opt/Qt/6.x/gcc_arm64
```

Qt 6 当前 CMake 必需组件：

- `Core`
- `Widgets`
- `SerialPort`
- `Network`
- `Svg`

## 构建

仓库约定所有平台统一使用 `build/Release` 作为本地构建和交付验证目录。

Windows 64 位构建：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build-windows-msvc2022.ps1 -Action Rebuild
```

Linux ARM64 构建：

```bash
./scripts/build-linux-arm64.sh rebuild
```

当前 CMake 目标：

- `VaporView`：主桌面程序。
- `VaporViewSkyCore`：天空端核心进程。
- `VaporViewSkyTui`：本机 TUI 调试客户端。
- `VaporViewSky`：兼容入口，保留旧一条命令启动方式。
- `vaporview_protocol`：天空-地面和本机 IPC 复用的协议/配置静态库。
- `vaporview_sky_core`：SkyRuntime、设备采集、记录、数传和 IPC Server 静态库。
- `vaporview_sky_tui`：TUI 和 IPC Client 静态库。
- `rtklib_strsvr`：静态库，封装 RTKLIB 流服务所需源码。
- `str2str`：当 `third_party/rtklib/app/consapp/str2str/str2str.c` 存在时构建。

### 可选本地三维地图

本地三维地图模块由 `VAPORVIEW_ENABLE_OSGEARTH` 控制，默认关闭。默认构建不会查找 osgEarth / OpenSceneGraph，也不会影响 `VaporViewSkyCore`、`VaporViewSkyTui` 或现有记录与数传链路。

启用时需要本机已安装 osgEarth 和 OpenSceneGraph，并让 CMake 能通过 `CMAKE_PREFIX_PATH`、`osgEarth_DIR` 或系统包路径找到对应 CMake 配置：

```powershell
cmake -S . -B build/Release -DVAPORVIEW_ENABLE_OSGEARTH=ON
cmake --build build/Release --config Release --target VaporView
```

如果缺少 osgEarth，开启该选项会在 CMake configure 阶段报错；保持默认 `OFF` 时项目应照常构建。该模块只链接到 `VaporView` 主程序，用于打开 3D Map 窗口、加载 session 轨迹和后续叠加 `.earth` 本地地图数据。

## 测试

常规修改优先运行快速测试：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build-windows-msvc2022.ps1 -Action TestFast
```

大范围改动或发布前运行完整测试：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build-windows-msvc2022.ps1 -Action Test
```

如果只需要构建桌面程序，可以使用 `-Action BuildApp`，它仍使用 `build/Release`，但不会编译全部测试目标。测试标签、focused 命令和 osgEarth ON/OFF 顺序见 [`docs/testing.md`](docs/testing.md)。
自绘菜单自动化语义的 focused 回归测试是
`ctest --test-dir build/Release -C Release -R single_level_popup_menu_test --output-on-failure`。

离线开源底图可使用 Natural Earth 公共领域数据。运行 `powershell -ExecutionPolicy Bypass -File scripts/download-natural-earth-map.ps1` 会下载 Natural Earth II 1:50m 栅格并生成 `data/maps/vaporview_default.earth`；详见 `docs/map_data.md`。

构建后主程序位置：

```text
Windows: build/Release/VaporView.exe
Linux:   build/Release/VaporView
Windows: build/Release/VaporViewSkyCore.exe
Linux:   build/Release/VaporViewSkyCore
Windows: build/Release/VaporViewSkyTui.exe
Linux:   build/Release/VaporViewSkyTui
Windows: build/Release/VaporViewSky.exe
Linux:   build/Release/VaporViewSky
```

## 主程序架构

### 入口与主窗口

- `src/app/ground_main.cpp` 创建地面端 `QApplication`，设置应用名 `VaporView`、版本 `1.0.1` 和组织名 `VaporView`。
- `src/ground/main/` 是地面端主窗口的唯一活动实现，负责组合页面与各业务协调模块。
- `src/ground/session/` 负责会话加载、查看、播放、导出、轨迹和地图协调。
- `resources/modern_style.qss`、`resources/combo_arrow_down.xpm`、`resources/combo_arrow_up.xpm`、`resources/lucide/` 和 `resources/VaproViewLOGO/` 会在构建后复制到构建目录下的 `resources/`。

### 串口层

`src/serial_port.cpp` 是仓库自带的跨平台串口封装：

- Windows：使用 Win32 `CreateFileA`、`ReadFile`、`WriteFile`、`DCB`、`COMMTIMEOUTS`。
- Linux / 非 Windows：使用 `termios`、`open`、`read`、`write`。

Qt `SerialPort` 模块当前用于枚举可用串口；实际采集读写使用仓库内 `VaporView::SerialPort`。

### 采集层

`include/data_collector.h` 和 `src/data_collector.cpp` 定义采集器：

- `DataCollector`：串口启停、线程管理、回调、日志、取消检测、采样率和实际接收频率统计。
- `EpsilonCollector`：EPSILON `FDILink` 采集、校验、解析、包频率配置、RTCM 串口配置、主天线杆臂配置。
- `PtbCollector`：PTB210 气压采集。
- `Hc2aCollector`：HC2A RO-ASCII RDD 温湿度采集，校验地址、单位、checksum和报警。
- `LidarCollector`：SDFM300 激光测距采集。
- `GnssCollector` 和 `ImuCollector` 仍在源码中保留，但当前主窗口没有独立 GNSS 或 IMU 设备配置行。

## 设备支持

### EPSILON

当前主界面默认串口参数：

- Windows：`COM3 @ 921600 N81`
- 非 Windows：`/dev/ttyEPSILON @ 921600 N81`

当前实现事实：

- 协议帧头为 `0xFC`，帧尾为 `0xFD`。
- 解析前校验 `CRC8`、`CRC16` 和完整帧长度。
- 串口探测优先读取有效 `FDILink` 帧；如果未检测到导航流，会尝试 `#fconfig`、`#fmsg`、`#fdeconfig` 命令模式握手并恢复导航流。
- UI 分组采样率只提供 `20`、`50`、`100`、`200 Hz`。
- 设备命令使用 `#fconfig`、`#fmsg`、`#fsave`、`#freboot`、`#fdeconfig`、`#fparam`、`#fantearm`。
- 记录侧只把校验通过的完整 `FDILink` 原始帧写入语义化 raw 文件 `raw/navigation.dat`。

当前解析和频率统计覆盖的 EPSILON 报文：

| Packet ID | 名称 |
| --- | --- |
| `0x40` | `MSG_IMU` / IMU 原始数据 |
| `0x41` | `MSG_AHRS` / AHRS 姿态解 |
| `0x42` | `MSG_INSGPS` / INS/GPS 融合解 |
| `0x50` | `MSG_SYS_STATE` / 系统状态 |
| `0x51` | Unix Time |
| `0x52` | Formatted Time |
| `0x53` | `MSG_STATUS` / 系统/滤波状态 |
| `0x59` | `MSG_RAW_GNSS` / 原始 GNSS |
| `0x5A` | `MSG_SATELLITE` / 卫星汇总 |
| `0x5C` | `MSG_GEODETIC_POS` / 大地坐标 |
| `0x5D` | `MSG_ECEF_POS` / ECEF 坐标 |
| `0x63` | `MSG_EULER_ORIEN` / 欧拉姿态 |
| `0x64` | `MSG_QUAT_ORIEN` / 四元数姿态 |
| `0xF0` | Main MAVLink Tunnel |

姿态使用策略：

- `0x41`、`0x63`、`0x64` 都是姿态相关输出，但不是三组独立观测；它们更适合做一致性校验和缺包补位。
- 3D 飞机模型优先使用四元数（`0x41` 或 `0x64`），没有四元数时回退到欧拉角（`0x41`、`0x63`）。
- `0x53` 只是状态包，不参与姿态计算。
- 记录到 `sensor_summary.csv` 的姿态对比字段包括来源数和三组两两最大差值，方便回看 session 时快速判断一致性。

ECEF 使用策略：

- `raw/navigation.dat` 始终保存设备原始 `0x5D MSG_ECEF_POS` 帧，不改写、不用反算值覆盖；这是排查设备输出和协议问题的第一现场。
- 程序运行、天空-地面遥测、3D 地图、轨迹重放和新写入的 `sensors/sensor_summary.csv` 使用“resolved ECEF”：如果设备 `0x5D` 的 ECEF 落在合理 WGS84 地球半径壳层内，就直接使用设备 ECEF；如果设备 ECEF 明显异常但同一快照有有效 EPSILON LLH，则用 `0x5C MSG_GEODETIC_POS`/系统状态里的经纬高按 WGS84 椭球反算 ECEF。
- 该 fallback 是当前针对 EPSILON `0x5D` 原始输出异常的保护策略，不代表设备原始 ECEF 已经正常。需要追根因时，应对比 `raw/navigation.dat` 中的 `0x5D` 原始帧和同时间 `0x5C` LLH 反算结果。
- LLH 反算只在高度参考为 WGS84 ellipsoid 的样本上隐式启用；非 WGS84 高程参考不会被静默转换成 ECEF。

EPSILON 包频率配置：

- `设备 -> 设置EPSILON包频率...` 可保存逐项包频率。
- 未保存逐项包频率时使用推荐默认包频率。
- 逐项包频率支持 `0 Hz` 关闭输出；`0x40` 最高列表到 `1000 Hz`，其他当前配置项最高列表到 `500 Hz`。
- “推荐默认值”按钮保存的包频率为：`0x40=250 Hz`、`0x41=50 Hz`、`0x42=100 Hz`、`0x50=100 Hz`、`0x53=100 Hz`、`0x59=10 Hz`、`0x5A=1 Hz`、`0x5C=10 Hz`、`0x5D=10 Hz`、`0x63=50 Hz`、`0x64=50 Hz`。

EPSILON RTCM 与杆臂配置：

- `EpsilonCollector::configureRtcmPort` 允许配置 EPSILON 通信端口 `2` 到 `5`；端口 `1` 被明确拒绝，因为它必须保持 Main port。
- EPSILON 页面卡片内默认选择 `COMM2` 作为 EPSILON RTCM 输入口，也可选择 `COMM3`～`COMM5`；该设备端设置通常只需配置一次，除非更换设备、端口或波特率。
- RTCM 串口配置会写入 `COMM_STREAM_TYP<n>=3` 和 `COMM_BAUD<n>`，保存后重启并等待导航流恢复。
- 主天线杆臂通过 `#fantearm X Y Z` 写入，单位为米，保存后退出配置模式并等待导航流恢复。

### PTB210

当前主界面默认串口参数：

- Windows：`COM5 @ 9600 E71`
- 非 Windows：`/dev/ttyBARO @ 9600 E71`

当前实现事实：

- 探测命令：`.P\r`
- 连续输出命令：`.BP\r`
- 停止命令：`\r`
- 设置频率时会发送 `.AVRG.0\r`、`.MPM.<value>\r`、`.RESET\r`
- 设备侧采样率支持范围为 `1-70 Hz`
- `.MPM` 写入值为 `hz * 60`，并限制在 `6` 到 `4200`
- 运行时把设备返回的数值解析为 `pressure_hpa`

### HC2A

当前主界面默认串口参数：

- Windows：`COM6 @ 19200 N81`
- 非 Windows：`/dev/ttyHC2A @ 19200 N81`

当前实现事实：

- 协议：Rotronic RO-ASCII，发送 `{FxxRDD}\r` 读取温湿度，使用完整应答的单字符 checksum。
- 首次以地址 `99` 发现唯一探头，成功后使用应答中的实际地址 `0..64`；99 发现仅适用于单探头。
- 只接受数字探头、摄氏温度、`%RH` / `%rh` 湿度和合法测量范围，设备报警值不作为正常温湿度。
- 不写探头地址、标定或参数；波特率须与探头实际配置一致，主机支持范围为1200..115200。
- 默认主机轮询为1Hz。UI频率改变主机请求节奏，不改变探头内部测量速率，也不能保证超出应答能力的采样率。
- 新记录使用HC2A型号和`hc2a_temperature_c` / `hc2a_humidity_rh`列；历史HMP配置与CSV列保留只读迁移兼容。

### SDFM300 激光测距

当前采购型号为 SDFM300。90% 反射率目标量程为 0.05–300 m，10% 反射率目标为 0.05–100 m；300 m 不是任意目标条件下的保证距离。

- 默认串口为 Windows `COM7 @ 460800 8N1`、非 Windows `/dev/ttyLidar @ 460800 8N1`；自动识别也先使用 460800。
- 仅接受手册规定的 9600、19200、38400、115200、230400、256000、460800；原设备默认 500000 不适用，界面已保存的不支持值会恢复为 460800 并记入日志。选择主机波特率不会自动修改实体模块的波特率。
- 上电主动输出，接入、探测及断开均不发送旧设备启停、LF/HF 或单次测量命令。模块根据回波自动切换 1000 / 50 Hz；界面“刷新率”只限制主机回调，原始记录保留每一帧。
- 一帧严格为 `5C distance_cm_low distance_cm_high checksum` 共 4 字节，校验为距离两字节之和取反，不含帧头。例如 `5C 02 11 EC` 为 43.54 m；`5C FF FF 01` 表示测不到。
- 只把 5–30000 cm 作为有效距离；无回波、低于最小量程或超出 300 m 均清除有效性。解析支持拆包、连包和坏帧后的重新同步。
- 协议没有信号强度；面板显示距离、型号量程和接收频率。新 CSV 字段为 `sdfm300_distance_m` / `sdfm300_valid`，不生成虚构强度。
- FPGA 外层保持 `source=0x45 / message=0x1100 / schema=1 / tag=0x0013 / u32 mm`；模块版本要求 `0x00450200`。旧 LF/HF 控制已移除。设备的厘米距离只在下位机乘 10 转为毫米，上位机再除 1000 转为米。
- 新串口原始记录仍位于 `raw/distance.dat`，`source_id=4 / record_type=6`。历史类型 1–5 仅供读取，不与新 4 字节帧混用。

协议、配置兼容和验证详见 [SDFM300 接入说明](docs/sdfm300.md)。

## TCP 波形监视

`src/TcpWavePanel.cpp` 实现 TCP 客户端波形面板：

- 默认主机：`127.0.0.1`
- 默认端口：`8888`
- 输入协议为连续两段长度前缀 payload：
  - `4` 字节长度头 + 原始信号 float32 payload
  - `4` 字节长度头 + 归一化二次谐波 float32 payload
- 长度头支持自动识别小端 / 大端。
- float32 payload 支持自动识别小端、大端、16 位字交换小端。
- 首选 payload 大小为 `200000` 字节，即 `50000` 个 float32 点。
- 单个 payload 最大允许 `16 MiB`。
- 异常波形幅值阈值为 `1.0e6`，超过后丢弃该帧并等待下一帧。
- 峰值趋势默认在样本区间 `[10000, 50000)` 内取归一化二次谐波最大值。
- TCP 连接状态可以单独作为记录启动条件；不要求串口设备同时在线。

仓库提供模拟发送脚本：

```powershell
python scripts/mock_tcp_waveform_sender.py --port 8888
```

该脚本发送两段 payload，默认每段 `50000` 个 float32 样本，默认 `10 Hz`。

## RTK NTRIP

RTK 功能由 `src/RtkConfigDialog.cpp` 和 `src/RtkStreamService.cpp` 实现。

当前实现事实：

- NTRIP 输入使用 RTKLIB `STR_NTRIPCLI`。
- 输出模式支持串口 `STR_SERIAL`，`RtkStreamConfig` 也定义了 TCP Client 输出模式。
- 串口输出路径格式为 `port:baud:8:n:1:off`。
- 默认输出波特率为 `115200`。
- 默认 NTRIP caster 为 `203.107.45.154:8002`（WGS84 坐标系）；如现场链路明确要求 CGCS2000 坐标系，可将端口改为 `8003`。
- 默认超时为 `5000 ms`，默认重连间隔为 `1000 ms`。
- 当 EPSILON 主串口有可用经纬高时，RTK 服务按 `1 Hz` 从该位置生成 NMEA GGA 发给 NTRIP caster。
- 当没有可用 EPSILON 主串口位置时，RTK 服务保留输出口 GGA 回读兼容模式。
- 对话框支持挂载点获取、RTCM 诊断统计、无信号测试、GGA 监视、串口自动识别、配置保存和加载。

## 会话记录

外部开发者可用 Session SDK 的标准 C 接口或 Python `ctypes` 模块读取和导出已完成的 Session。Windows x64 开发包自带 Qt Core 运行库，普通 C/C++ 和 Python 工程无需安装 Qt 开发工具。示例和字段说明见 [Session SDK 开发者指南](docs/session_sdk.md)。

当前记录策略由主窗口手动控制：

- 点击“连接”只连接设备，不自动开始记录。
- 工具栏提供“开始记录”“暂停记录”“结束记录”。
- 至少一个串口设备在线，或者 TCP 波形链路已经连接成功，才允许开始记录。
- “开始记录”创建新的 `session_*` 目录；暂停后再次开始会继续写入同一 session。
- “暂停记录”停止记录线程和波形写盘线程，但保留打开的 session。
- “结束记录”写入结束时间，刷新并关闭 CSV、EPSILON 原始帧、事件日志、错误日志和波形文件。
- 连接失败或断开时，如果还有未结束的 session，程序会自动结束它。

天空-地面接收模式下，记录控制作用在天空端：

- 地面端发送 `StartRecording`、`PauseRecording`、`StopRecording` 命令，不在地面端创建本地 session。
- 天空端记录目录位于普通模式同一个默认 `data/` 目录下，目录名同样为 `session_yyyy-MM-dd_HH-mm-ss`。
- 天空端和地面端使用同一套 session package；数据查看器可按普通 session 打开天空-地面接收模式记录目录。
- 两端都会创建相同的 CSV、RAW DAT、日志、配置和格式文档文件；没有对应数据的文件仍保留合法表头或零记录 RAW DAT 头。
- `session.json` 只通过 `recording_origin` 区分 `ground` / `sky`，不再为新记录写入 legacy `mode` 字段。
- 地面端通过天空端 `TelemetryStatus` 实时显示记录状态、记录时长、遥测行数、raw 总条数和 TCP 波形 raw 条数；记录状态卡的 tooltip 会列出各设备 raw 计数。

默认记录根目录：

- 程序从应用目录向上查找包含 `CMakeLists.txt` 和 `README.md` 的仓库根目录。
- 找到仓库根目录时，默认记录到 `<repo>/data`。
- 找不到仓库根目录时，默认记录到 `<applicationDir>/data`。
- 用户可通过“数据 -> 记录目录...”修改，路径保存到 `QSettings("VaporView", "MainWindow")`。

会话目录结构：

```text
data/
└── session_yyyy-MM-dd_HH-mm-ss/
    ├── session.json
    ├── raw_dat_format.md
    ├── sensors/
    │   ├── sensor_summary.csv
    │   ├── laser_temperature_controller.csv
    │   ├── system_temperature_controller.csv
    │   └── waveform_features.csv
    ├── raw/
    │   ├── navigation.dat
    │   ├── pressure.dat
    │   ├── temperature_humidity.dat
    │   ├── distance.dat
    │   ├── waveform.dat
    │   ├── laser_temperature_controller.dat
    │   ├── system_temperature_controller.dat
    │   └── waveform_peaks.csv
    ├── logs/
    │   ├── event_log.csv
    │   └── error_log.txt
    └── config/
        └── device_config.json
```

记录频率菜单：

| 分类 | 当前行为 |
| --- | --- |
| TCP 波形 raw | 每组完整 TCP 原始信号 + 二次谐波 payload 写入 `raw/waveform.dat` |
| 组合导航原始帧 | 固定保存完整已校验 `FDILink` 帧到 `raw/navigation.dat` |
| 气压 / 温湿度 / 距离原始响应 | 保存有效原始响应或完整协议帧到语义化 raw DAT |
| CSV 摘要 | `1/2/5/10/20/50/100/200 Hz` |

`session.json` 当前使用统一 manifest schema。顶层包含
`session_format`、`session_format_version`、`recording_origin`、时间、
导出参数、`capture`、`counts`、`paths` 和 `raw_files` 等字段。
`counts` 和 `raw_files.*.records` 使用字符串计数；不适用的 capture
字段保留为 `null`。完整 schema 与历史兼容规则见
[docs/session_format.md](docs/session_format.md)。

会话文件名按数据语义命名，而不是按设备型号命名。标准路径为
`navigation.dat`、`pressure.dat`、`temperature_humidity.dat`、`distance.dat`、
`waveform.dat`、`waveform_peaks.csv`、`sensor_summary.csv` 和
`laser_temperature_controller.csv`、`system_temperature_controller.csv`；
具体设备型号、厂家和端口保存在
`session.json` 或 `config/device_config.json`。Reader 兼容历史路径：
`epsilon.dat`、`ptb.dat`、`hc2a.dat`、`lidar.dat`、`tcp_wave.dat`、
`tcp_wave_peaks.csv`、`devices.csv`、`temperature_controller.csv`、
`ai8_temperature_controller.csv`、`rd105_temperature_controller.csv`、
`rd105.dat`、`ai8.dat` 和 `ai8288.dat`。解析顺序是 manifest 显式路径、新默认
路径、旧路径；历史会话不会被自动迁移或修改。

`device_config.json` 由共享 `SessionDeviceConfig` schema 生成。Ground 和 Sky
使用完全相同的顶层及嵌套 key：

- 格式版本、`recording_origin`、当前记录目录和 session 目录
- 遥测 transport / endpoint / port / baud；不适用项保留为 `null`
- 波形主机、端口、记录模式、每帧点数和值类型
- EPSILON、PTB、HC2A、SDFM300、RD105、AI-8288 的串口、波特率、频率文本和从站地址；天空端无法提供的
  逐设备配置保留为 `null`

## 数据文件格式

### `sensors/sensor_summary.csv`

`sensor_summary.csv` 由独立记录线程按“其余设备”记录频率写入。每行是记录时刻的最新设备快照。

当前表头字段包括：

- 记录时间：`record_timestamp_us`
- EPSILON 时间：`epsilon_host_timestamp_us`、`epsilon_device_timestamp_us`、`epsilon_utc_unix_s`、`epsilon_utc_microseconds`
- 导航位置：`nav_lat_deg`、`nav_lon_deg`、`nav_height_m`
- ECEF：`ecef_x_m`、`ecef_y_m`、`ecef_z_m`
- NED：`ned_n_m`、`ned_e_m`、`ned_d_m`
- 速度：`vel_n_mps`、`vel_e_mps`、`vel_d_mps`
- 机体系速度和加速度
- 姿态角、四元数、角速度、IMU 加速度、IMU 角速度、磁场
- GNSS 状态、卫星数、DOP、精度、差分龄期、heading 状态、EPSILON 状态位
- EPSILON 有效性和错误信息
- HC2A 温度 / 湿度、PTB 气压、SDFM300 距离 / 有效性

其中 `ecef_x_m`、`ecef_y_m`、`ecef_z_m` 是程序使用的 resolved ECEF 字段：优先为设备可信 `0x5D`，否则为有效 LLH 的 WGS84 反算值。原始设备 `0x5D` 帧只在 `raw/navigation.dat` 中保真保存。

### `raw/*.dat`

统一 raw DAT 格式说明见 [docs/raw_dat_format.md](docs/raw_dat_format.md)。

当前写入逻辑：

- `raw/navigation.dat`：完整已校验 EPSILON `FDILink` 帧。
- `raw/pressure.dat`：有效压力响应原始行字节。
- `raw/temperature_humidity.dat`：完整HC2A RO-ASCII RDD应答，保留checksum与CR行尾。
- `raw/distance.dat`：已识别协议且校验通过的完整测距帧。
- `raw/waveform.dat`：每组 TCP 原始信号 payload 和二次谐波 payload。

新会话不再生成旧型号路径或 `waveform/*.dat`。数据查看器仍保留旧 `raw/epsilon.dat`、`raw/tcp_wave.dat`、`sensors/devices.csv` 和 `waveform/*.dat` 的读取兼容。

## 数据查看器与轨迹查看器

`src/ground/session/` 实现数据查看器；`SessionViewerWindow` 只组合页面和协调会话级工作流：

- 可选择 session 目录或 `session.json`。
- 读取 `session.json` 中的相对路径。
- 读取 `sensors/sensor_summary.csv` 并显示表格。
- 优先读取 `raw/waveform.dat`；旧会话没有该文件时，回退读取 `raw/tcp_wave.dat` 或扫描 `waveform/*.dat`。
- 支持帧滑块和数字框定位。
- 对每帧波形计算峰值，默认峰值搜索区间为 `[10000, 50000)`。
- 峰值过滤支持无过滤、IQR 离群过滤、保留范围、排除范围。
- 波形峰值图、温度图、湿度图和气压图支持散点 / 折线模式切换。
- 根据波形时间戳高亮最接近的 CSV 行。

`src/ground/trajectory/TrajectoryViewerDialog.cpp` 实现轨迹查看器界面：

- 数据来源为会话 CSV 中的 RTK / EPSILON 坐标字段。
- 可把最接近时间的波形峰值关联到轨迹点。
- 支持 OpenStreetMap、天地图矢量、天地图卫星。
- 天地图 Key 保存于本机 `QSettings`，界面提供删除保存 Key 的按钮。

## 工具脚本

### EPSILON 原始轨迹解析

```powershell
python scripts/epsilon_raw_route.py
```

无参数运行会打开浏览器版解析器，可在 HTML 页面中选择 session 文件夹或单个 EPSILON `.dat` 文件，随后直接选择起终点、过滤点、重算路线距离并导出当前 CSV。命令行批处理模式仍支持传入会话目录、`raw/epsilon.dat`、旧版 `sensors/epsilon_raw.dat` 或裸 `FDILink` 字节流，并导出 CSV / 可交互 HTML 地图。默认底图为天地图矢量，也可切换天地图卫星和 OpenStreetMap。字段说明见 [scripts/epsilon_raw_route_readme.md](scripts/epsilon_raw_route_readme.md)。

### EPSILON 串口探测

Python 版本：

```powershell
python tools/epsilon_serial_probe.py --port COM3 --baud 921600 460800 115200 --duration 3 --show-frames
```

PowerShell 版本：

```powershell
powershell -ExecutionPolicy Bypass -File tools/epsilon_serial_probe.ps1 -Port COM3 -BaudRates 921600,460800,115200 -ShowFrames
```

这两个脚本都会统计 EPSILON `FDILink` 字节、帧、CRC 和 packet id。

### EPSILON 主口恢复

```powershell
powershell -ExecutionPolicy Bypass -File scripts/recover_epsilon_main.ps1 -Ports COM3 -Bauds 921600,115200,230400,460800
```

该脚本会扫描端口和波特率，读取 `FDILink` 概览，并在需要时发送 `#fdeconfig` 尝试退出配置模式。

可选参数包括：

- `-QueryConfig`
- `-RebootUnsaved`
- `-FactoryReset`
- `-ListPortsOnly`

### TCP 波形模拟

```powershell
python scripts/mock_tcp_waveform_sender.py --host 0.0.0.0 --port 8888 --samples 50000 --rate 10
```

## Python 工具

Python 用于 `scripts/` 中的日志审计、地图数据准备、TCP 波形模拟，以及 `tools/epsilon_serial_probe.py` 串口诊断。日志审计已接入 CTest，地图数据准备脚本由 `map_data_script_test` 覆盖。

当前 C++ / Qt 主程序不嵌入 Python，也不提供 Python bindings。

## 当前限制

- `docs/imu_raw_dat_format.md` 和 `docs/epsilon_raw_dat_format.md` 保留为旧格式说明；当前主窗口新会话使用统一 `raw/*.dat`，并把 `docs/raw_dat_format.md` 复制到 session 根目录。
- `data/` 为本地记录输出目录，已被 `.gitignore` 忽略。
- `scripts/` 目录保留当前交付和诊断入口脚本：`build-windows-msvc2022.ps1`、`build-linux-arm64.sh`、`mock_tcp_waveform_sender.py` 和 `recover_epsilon_main.ps1`。
- `scripts/*.local.ps1` 为本机路径包装脚本，已被 `.gitignore` 忽略，不作为仓库交付内容同步。

## 许可证

Copyright (C) 2024-2025 Winter.

VaporView 是自由软件：您可以依据自由软件基金会发布的 GNU 通用公共许可证（GPL）第 3 版或（任选）其后版本，重新分发和/或修改本程序。

本程序分发时希望它有用，但**不作任何担保**；甚至没有适销性或特定用途的隐含担保。详见 [LICENSE](LICENSE) 文件。

第三方 RTKLIB 源码随仓库保留 `third_party/rtklib/LICENSE.txt`，采用 BSD 2-Clause 许可证。

Lucide 图标资源随仓库保留 `resources/lucide/LICENSE`，采用 ISC 许可证。
