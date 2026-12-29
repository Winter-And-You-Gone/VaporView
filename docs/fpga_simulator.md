# FPGA 协议模拟器（本地与远程）

> 当前固件与设备语义以[2026-11-14 HCD2适配说明](fpga_hcd2_adaptation_20261114.md)为准。默认模拟器使用HCD2的`0x29`能力和HC2A/单通道AI8/新版DM422；文末历史验证中的RD105及八通道扩展只属于显式选择的Legacy测试夹具。

`VaporViewFpgaSimulator.exe` 是可独立启动的测试服务，无需板卡、Cypress SDK 或 USB 驱动。它在 FPGA 传输接口处生成完整 VLP1 字节流，经正常的拆包、CRC、传感器解码、波形重组、SkyCore 遥测与记录链路送入 VaporView；没有开启“界面测试模式”。

同一模拟后端也已接入 VaporView 的本地 FPGA 控制器。本地模式直接使用它，不需要启动独立服务或连接 TCP；远程模式使用上述独立 EXE。

## 模拟数据模式

默认的 `realistic` 模式下，FPGA 中转和传感器直连沿同一条约 137 秒的西湖环线运行。苏堤段爬升 200 m 后下降，SDFM300 的读数随之从约 6 m 上升至 206 m。环境模型按位置平滑混合东岸城区、湖面和林荫区的温湿度。PTB210 的气压由虚温和海拔推导，约从湖面的 1014.3 hPa 下降至最高点的 990.8 hPa。BMP390 和 SHT45 反映航电自发热和通风后的舱内温湿压。

水汽体积分数由 Buck 饱和水汽压、环境湿度与总压计算。CH0（1368 nm）测量 0.10 m 原位光程，归一化峰值乘以 8000 得到积分浓度。CH1（816 nm）按激光测距对垂直水汽剖面做往返积分，归一化峰值乘以 20000000 得到整柱积分浓度。两者单位均为 ppmv·m。谐波中心为正峰，两侧为对称负旁瓣，线宽随环境气压变化。

使用 `--simulate-mode random` 或 `--simulate-random` 可在相同轨迹上增加温湿起伏与峰位扰动。启动时会打印所选模式。

## 本地模式

1. 打开 `build/Release/VaporView.exe`，在标题栏选择“本地”和“FPGA”。
2. 打开 FPGA 页面，在后端下拉框（原 Auto/Cypress/WinUSB）中选择“模拟器”。
3. 等待设备列表显示 `FPGA Protocol Simulator · SIMULATED`，点击连接。
4. 握手仅连接板卡并恢复板卡原先启用的模块。新板卡默认各设备关闭，使用首页设备按钮或 FPGA 页启停按钮逐个启用；采集、DAC 和 RAW 分别控制。

本地连接、控制、记录与回放使用正常的 Ground 工作线程和会话服务，不依赖界面测试模式。切回 Auto/Cypress/WinUSB 后枚举真实 USB，模拟器不会混入物理设备的自动选择。远程模式中这个本地模拟选项禁用。

模拟板卡按固件复位语义启动：全局使能、传感器、ADC/DLIA 和 WMS/DAC 默认关闭；USB 和流上传通路默认可用。所有入口使用相同的板卡初始状态。首页单设备按钮只启用目标设备；本地标题栏连接先完成 FPGA 握手，再通过正常控制事务按勾选逐个启用受支持传感器和 ADC/DLIA，界面测试模式使用同一流程。FPGA 页连接仅恢复板卡原先启用的模块。RAW 与 DAC 独立控制，WMS 周期标签随采集启动。关闭再打开 USB 保留板卡参数、启停状态和时间基准；切换后端或重启模拟服务创建新板卡。

界面测试模式也在独立工作线程中使用 `FpgaDeviceController`、VLP1 命令队列、字节流解析、传感器解码和波形拼接。页面不再合成设备状态、寄存器或测量值；VLP1 尚不支持的 EPSILON 参数配置不会返回演示成功；模式开启后先处于未连接状态。部分故障、数据停更、缺片和 DLIA 锁存故障从模拟传输层注入，由正常协议链路决定显示结果。退出模式先丢弃排队的界面结果，再关闭工作线程并恢复原配置。首页数据摘要也读取实际解码状态；本地路径没有数传流量时，不再显示演示频率或“所有设备有数据”。

FPGA 页在界面测试模式中禁用记录按钮，不再伪造记录成功；实际记录、回放和导出请使用本地“模拟器”后端或独立服务验证。`RunningDemo` 仅是底层测试显式选择的已运行板卡夹具，应用连接入口不选择它。

本地模拟记录保存在当前记录目录的 `simulated_sessions` 子目录，配置仍保存到本地 FPGA 的期望配置；退出模拟连接后可重新选择真实驱动后端。

## 远程服务的启动与连接

1. 双击 `build/Release/StartFpgaSimulator.cmd`，保持控制台运行。
2. 打开 `build/Release/VaporView.exe`，在标题栏选择“远程”。
3. 在“设备配置”的天空端连接设置中选择 TCP，填写模拟器所在主机的 IP 和端口 `39100`，点击连接。两端在同一台电脑时可填 `127.0.0.1`。
4. 标题栏连接会先完成握手和配置同步，再按设备勾选依次连接传感器及 ADC/DLIA；新服务的模块初始关闭，连接后首页、温控页和导航状态收到数据。FPGA 页的单独连接按钮仍仅连接板卡，按需逐项启用也可。
5. RAW 默认关闭。启动 RAW 后可持续观察两路 ADC，直到手动停止 RAW 或停止采集；停止 RAW 后采集和 DLIA 仍继续。

命令行也可直接运行：

```powershell
& .\build\Release\VaporViewFpgaSimulator.exe
```

模拟服务的遥测 TCP 默认监听所有 IPv4 接口 `0.0.0.0:39100`。仅供本机使用时，启动服务可加 `--telemetry-host 127.0.0.1`。SkyCore 本机 IPC 默认监听 `127.0.0.1:39001`。如果已有 SkyCore 占用了这些端口，可指定另一组端口，并让 VaporView 连接对应遥测端口：

```powershell
& .\build\Release\VaporViewFpgaSimulator.exe --telemetry-tcp-port 39200 --ipc-port 39201
```

跨工控机/H300 验证时，在工控机目录运行以下入口之一；先退出占用同端口的服务，不同时启动两个：

```powershell
.\VaporViewSkyCore.exe --simulate
# 或独立模拟服务
.\VaporViewFpgaSimulator.exe
```

远程模拟服务启动时选择 FPGA 中转并保持待命。VaporView 接入 SkyCore 后，点击标题栏的「连接」开始模拟采集。在应用菜单的「开发者」中打开「开发者选项」，可使用标题栏的「直连 / FPGA」切换。切到直连后，点击「连接」开始生成直连模拟传感器数据。切回 FPGA 后，点击「连接」恢复双路模拟采集。整个过程沿用同一个 SkyCore 进程和天地链路。`--fpga-simulate-data` 也可启动同一个模拟服务。

本机 VaporView 连接工控机实际 IP。远端使用哪种后端由远端进程决定，本地 FPGA 后端下拉框不会把普通远端 SkyCore 切为模拟服务。板卡状态应包含模拟标识；基础遥测 10 Hz/状态 1 Hz 仅证明通信，不能代替具体设备的数据验收。连接不自动开始记录、激光或 DAC 输出；采集需要的 WMS 周期标签按正常控制流程启动。

正常退出：在控制台输入 `quit` 回车，或按 Ctrl+C。启动脚本会保留失败退出的提示，便于发现端口占用。

## 模拟内容

| 内容 | 行为 |
|---|---|
| PTB210 | 随时间变化的气压 |
| HC2A | 独立环境温湿度，source `0x41`，HC2A/HCD2模块身份 |
| BMP390 | 原始 ADC 与标定数据，实际经过主机补偿 |
| SHT45 | 独立内部温湿度和加热器状态，不覆盖HC2A环境字段 |
| EPSILON | 14 种带有效 FDILink CRC 的核心报文，覆盖设备信息、IMU、姿态、定位、速度、UTC、卫星和状态 |
| SDFM300 | 变化的距离 |
| AI8 | 按`0x661C`确认的一个选定通道输出schema 2，设温经确认计数与读回更新 |
| TIME / DM422 | PPS 资格、与模拟 FDILink 共用时基的 UTC 自动锚定及读回、有限运动范围及心跳失联语义 |
| LC0 / LC1 | 正确模块ID、只读UART状态/计数；不生成厂家控制应答 |
| 双 ADC | 按需 RAW，带周期、采样率和分片元数据 |
| 双 DLIA | 连续 H1/H2、IQ 数据；模式和输出率可配置 |
| 双 WMS/DAC | 独立启停、参数写入、配置提交、实际频率和 DAC 计数回读 |

兼容测试可显式选择`FpgaSimulatorFirmware::HistoricalExtensions`，使用历史`0x3F`扩展及RD105/AI8扫描夹具；正常GUI、独立模拟服务和默认工厂都使用HCD2。历史夹具不证明当前固件具有RD105、自动扫描或参数事务能力，不能用其结果代替HCD2验收。

2026-11-14新增`FpgaSimulatorFirmware::Hcd2Ai8Scan`测试夹具，对齐下位机新的扫描源码契约：capability为`0x2B`、AI8 feature为`0x0B`，保留LC标识，只开放八路扫描、逐路缓存/计数和定向设温，不开放通用参数事务或RD105。默认模拟器仍为`CurrentHcd2`的`0x29`。该夹具通过`fpga_extensions_test`验证主机兼容性；下位机新BIT已JTAG加载并只读确认能力及feature，八路实物采集待验，模拟结果不能替代实物采集验收，交付边界见[联调问题记录](onsite_test_issues_2026-11-14.md)。

BMP390 帧携带原始气压/温度 ADC 和 21 字节出厂标定系数；上位机先求芯片补偿温度，再按 Bosch 公式求气压，首页显示的是补偿后气压（Pa 转 hPa）。此补偿使用 BMP390 自身温度，与 SHT45 的内部温度显示独立；缺少标定系数时不显示未经补偿的 ADC 值。

AI8默认只更新一个所选通道。首页保留八个显示槽位，未采集通道保持不可用；缺少扫描/参数能力时禁用对应控件，不访问已撤回寄存器，也不以后台改通道模拟扫描。切换选定通道须先禁用，确认`0x661C`读回后再启用。

服务初始不启用传感器、ADC/DLIA 或 WMS/DAC。标题栏或单设备按钮按需启用；禁用某个传感器会停止该源的新报文，停止采集会停止新的 ADC/DLIA 周期。断开再连接 USB 保留模块状态；重启模拟服务才创建新板卡。

模拟器的板时钟为 100 MHz，生成周期为 100 ms；`SkySimulation` 和 `SosPps` 模拟双 DAC 1.5 的[高速档](fpga_vlp1_integration.md#高速档的请求与回读)。这两个模型的 RAW 每周期上限为 20480 点，超出时丢弃整周期并计数；其他模型的 RAW 及所有模型的 DLIA 仍限 16384 点。读取故意拆成最多 503 字节的块，以覆盖半帧、粘包和分片重组。模拟器用于功能测试，输出量不代表实板 USB 吞吐。

EPSILON 核心报文为 `0x39/0x40/0x41/0x42/0x50/0x51/0x53/0x59/0x5A/0x5C/0x5D/0x5F/0x63/0x64`。经纬高、ECEF、NED、速度、加速度和各姿态来源使用同一条模拟轨迹，并提供磁场、气压/温度、气压高度、GNSS 航迹角、高程差、差分龄期和有效状态位。总频率与各报文频率均在合并界面更新前统计。定位和速度分别保留测量时间，后续 IMU、时间或 ECEF 报文不会使有效数据消失，也不会让过期数据恢复有效；该逻辑同时用于本地和远程 FPGA 路径。

轨迹以杭州[湖滨银泰 in77 A 区](https://mapcarta.com/W109882469)附近为起点，经湖南岸到达苏堤南端，沿苏堤向北，经孤山、白堤和湖滨回到 in77。路线依据本地 [OpenStreetMap](https://www.openstreetmap.org/copyright) 道路及堤岸中心线取点，以 WGS84 坐标平滑插值，约 2 分 17 秒循环一次；模拟水平速度保持此前提升五倍后的约 75.5 m/s。经过苏堤时，相对于模拟地面逐渐升至 200 m 后下降至地面。

EPSILON 定位高度是 WGS84 椭球高，不是直接测得的离地高度。模拟器将整条路线的地面近似为固定椭球高 15 m，因此定位高度在地面为 15 m、苏堤上方最高为 215 m；气压高度以约 8 m 的模拟地面海拔为基准。该平坦地面仅用于演示，没有读取实际地形或提供真实净空保证。

上述导航数据为合成值，不生成 PPK `MSG_RAW_SATELLITE` 原始观测，也不模拟真实 RTCM 差分解算。

## 配置与记录

远程独立服务的默认配置位于 Qt 的本机应用数据目录下 `VaporView/VaporViewFpgaSimulator/fpga_simulator/sky_config.json`。启动时会打印完整路径；不会读取正式 `build/Release/sky_config.json`。

也可指定独立配置文件：

```powershell
& .\build\Release\VaporViewFpgaSimulator.exe --sky-config 'D:/VaporViewSimulation/sky_config.json'
```

直接启动天空端模拟服务时，会话默认保存到仓库根目录的 `data/`，独立部署时保存到可执行文件旁的 `data/`。可通过 `--recording-dir <path>` 指定目录。显式传入 `--sky-config` 且省略记录目录时，FPGA 模拟使用配置旁的 `simulated_sessions/`。会话包含共用 `raw/waveform.dat` 中的完整 H1/H2、`sensors/waveform_features.csv` 中的归一化峰值、传感器数据与标准配置/事件快照；不保存 USB/VLP1 转发包。可使用现有 Session 查看、FPGA 回放和导出功能。模拟服务诊断标明 `mode=simulation`、`SIMULATED-GP01`；这些数据不是实测数据。

## 验证范围

模拟器不在 Windows 设备管理器中注册虚拟 USB；连接是在现有 `FpgaUsbTransport` 接口处替换物理后端。真实 USB 枚举、驱动、拔插、吞吐和模拟输出校准仍需实板验证。

远程FPGA当前接入PTB210、HC2A、EPSILON、BMP390、SHT45、SDFM300和单通道AI8，真实路径与默认模拟路径采用同一设备语义。RD105在HCD2不可用，LC只显示UART诊断。独立EM-FWC3、本地串口设备及PPK原始观测不由远程模拟服务替代。

协议依据 `Vapor_Radar_App_V2/Docs/protocol/FPGA_HOST_PROTOCOL_V1.0.md`、双 AD4630 修订及主机交接文档；未使用旧 VFLP 设计稿。

## 开发验证

下文包含2026-10的历史测试记录；其中RD105/八通道参数场景是Legacy扩展覆盖，不是HCD2默认功能。本轮不连板的软件验证结果以本次交付报告为准。

在 MSVC Developer 环境中：

```powershell
cmake -S . -B build/Release
cmake --build build/Release --config Release --parallel 6 --target VaporView VaporViewFpgaSimulator fpga_simulator_test fpga_main_window_test remote_connection_workflow_test
ctest --test-dir build/Release -C Release -R '^fpga_(local_simulator|simulator(_e2e)?)_test$' --output-on-failure
```

协议/控制测试覆盖真实解码、无效寄存器、设温确认、配置回读、两路 RAW、独立启停、停止排空和重连。跨进程测试启动真实模拟 EXE，通过 Ground 的 `RemoteSkyController` 收发，检查遥测、波形预览、记录落盘和重连，并正常退出子进程。测试使用临时配置和记录目录。

`fpga_local_simulator_test` 通过真实 MainWindow 的本地连接按钮验证工厂后端、传感器、双路解调、RAW、设温、独立记录与回放，以及本地/远程切换后的选项状态。

`remote_connection_workflow_test` 覆盖远程标题栏一次点击的直连/FPGA 流程、勾选过滤、具体失败原因、部分失败继续及显式重连，并启动真实 `VaporViewSkyCore --fpga-simulate-data` 子进程核对传感器摘要、谐波预览频率、独立 DAC/记录状态及 GUI 心跳。测试配置、注册表、定标、记录及日志使用临时目录，子进程正常退出。

`fpga_control_page_test` 验证界面测试模式的真实命令与读回、工作线程隔离、冷启动、参数与启停状态保留、缺片排空、故障恢复、数据过期和操作中退出。上述验证限于软件行为，合成信号不能替代真实板卡、模拟前端及 USB 吞吐的实机验证。

带轮询间隔的传感器按相应寄存器调度，不再一律按 10 Hz 产出；命令应答使用板卡单调时间，USB 重连不清零。生成循环最小间隔为 100 ms，波形也采用有界合成数据，因此模拟器不用于实际采样吞吐或线路时延测量。

### Windows 隔离桌面的测试样式

`fpga_local_simulator_test` 使用正常的 Windows 平台插件与隔离桌面，但为这一个协议集成场景固定 Fusion 基础样式。其余 `fpga_main_window_test` 模式保留 Windows 11 样式，继续覆盖原生样式与字体回归；应用本身的样式不变。

排查间歇性失败时，在 `4cf2a68` 基线上复现过全设备连接、RD105/AI8/EPSILON 参数读取以及导航新鲜度断言失败。临时事件计时捕获到约 0.3–0.9 秒的主线程等待，CPU 时间接近零；调用栈落在 `SystemParametersInfoW`、`IsThemeActive` 和 `QWindowsStyle::styleHint` 等原生主题查询。排队的 EPSILON 定位快照到达界面时曾延迟约 7.9 秒，因此现有 2 秒新鲜度规则正确地将其判为过期。这些现象需要与 VLP1 解码错误区分。

样式覆盖必须在构造 `QApplication` 前设置 `QT_STYLE_OVERRIDE=Fusion`：仅调用 `QApplication::setStyle` 不足以固定后续默认构造的 `QProxyStyle` 基础样式，参见 [Qt 6.10.1 的基础样式选择实现](https://github.com/qt/qtbase/blob/v6.10.1/src/widgets/styles/qproxystyle.cpp#L53)。测试在 MainWindow 安装焦点代理样式后再次检查基础样式，防止回退到原生主题查询。原有事务超时、导航新鲜度和协议/记录断言均保持不变。

仅固定样式仍曾在连续运行第十轮触发 RD105 全参数读取超时。另一个可独立复现的问题是：`FpgaDeviceSession` 写出命令后，即使应答已经可读，仍依赖空闲轮询定时器推进。RD105 全参数读取包含数十次串行参数事务，每次事务又包含多次 VLP1 寄存器读写，定时器延迟会累计。现改为每次实际写出命令后排队执行一次有界接收；异步应答继续沿用原有轮询退避，已完成或关闭的命令不会触发额外读取。`fpga_device_session_test` 停止定时器后直接投递排队事件，验证应答匹配、非重入和关闭后的任务失效；原实现会在该测试失败。

可重复运行完整场景检查间歇性失败：

```powershell
ctest --test-dir build/Release -C Release -R '^fpga_local_simulator_test$' --repeat until-fail:10 --output-on-failure
```

2026-10-22 的 Release 回归中，该场景连续 10 轮通过，其他 FPGA、定标和 PPK 测试通过。同轮其余 137 项测试有 134 项通过、2 项因环境跳过，另有 `epsilon_config_panel_test` 的维护区间距断言偶发失败。临时恢复未修改的 `0fe71a8` 源码后，该布局测试也在第 7 轮出现相同断言；本次没有修改其布局或放宽断言。
