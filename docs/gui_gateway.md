# GUI 内置 Gateway

Gateway 复用 `GroundTelemetryService` 已接收并通过帧校验的数据。地面端可以主动向云端转发，也可以通过 HTTPS 查询、控制和 WSS 订阅向外部测试机提供地面端入口。两个方向分别配置，共用设备 ID、现有 SkyCore 遥测连接和命令回执。网络、缓存和 Session 文件工作在独立线程执行。

## 出站转发配置

从主窗口“数据”菜单打开 Gateway 设置。填写接收服务器的根地址和设备 ID，再启用云端转发。局域网接收端可使用 HTTP，端口由现场接收服务器指定，已有 HTTPS 服务也可使用。设备 ID 用于区分数据来源，由 1 到 128 个不含空白的可打印 ASCII 字符组成。网关无需账号或令牌。默认关闭云端转发与云端远程控制。

远程控制需在本机开启，并按命令白名单授权。默认仅勾选读取状态，启动 / 恢复记录、停止记录需分别勾选。命令还必须指定目标设备、唯一 ID 和有效期。断开 SkyCore 时不排队等待执行，过期命令不执行，命令 ID 与结果保留 48 小时以抑制重启后的重复执行（最多 4096 条，满额时停止接收新命令，不淘汰未到期记录）。ACK、超时和拒绝结果回传服务器。SkyCore ACK 的语义沿用现有协议，不能把传输成功等同于设备完成物理动作。

可选托盘运行支持关闭主窗口后继续转发；使用退出菜单会真正结束应用。退出应用后 Gateway 停止。界面测试模式暂停 Gateway，退出测试模式后恢复保存的配置。

Session 同步仅针对已经落到地面端且结束写入的 Session（v1 `session.json`，状态为 `complete` 或 `recovered`）。手动选择目录后分块上传并记录进度，重启或断网后续传；不会自动从 SkyCore 下载历史文件。请在 Session 完整复制或记录结束后提交同步，上传期间保持源文件可用且不再修改。修改连接设置后需先保存并重新打开对话框，才能提交同步到新目的地。

<a id="419-网页直连地面网关"></a>

## 4.17 网页直连地面网关

本机联调只让 SkyCore 模拟设备输入。地面端运行 `VaporView.exe`，浏览器直接访问它提供的网页。地面端在同一端口提供网页、HTTPS 接口和 WSS 订阅。

1. 在地面机开两个终端，从仓库根目录分别运行下面两个命令。`39100` 是本例的机地数传端口。

   ```powershell
   .\build\Release\VaporViewSkyCore.exe --fpga-simulate-data --telemetry-transport tcp --telemetry-host 127.0.0.1 --telemetry-tcp-port 39100
   .\build\Release\VaporView.exe --source remote --telemetry-transport tcp --telemetry-host 127.0.0.1 --telemetry-tcp-port 39100
   ```

2. 在地面端关闭“界面测试模式”，打开天地链路。关闭开发者选项时，地面端默认进入远程模式，读回天空端配置前按 FPGA 显示。连接后采用 SkyCore 上报的连接方式。本例的 `--fpga-simulate-data` 让 SkyCore 启动时选择 FPGA 中转。若天空端当前为“直连”，在地面端的“开发者 → 开发者选项”显示标题栏模式开关，切换到“FPGA”，点击标题栏的“连接”。在“水汽定标”页确认“当前定标”显示与该模拟 FPGA 匹配的 `.vcal`，同时显示“设备在线”，再从网页启动记录。
3. 按下节准备证书。在地面端“数据 → Gateway 网关”选择证书链 PEM、对应私钥 PEM，填写地面网卡 IP 和端口，勾选入站监听并保存。新安装默认关闭监听。原明文部署升级后也需要证书才能监听。建议只绑定测试网卡并通过防火墙允许授权的测试机。
4. 在独立测试机上打开 `https://192.168.1.20:8443/`，将地址和端口替换成实际值。使用 DNS 时按证书中的名称访问。同机使用 `127.0.0.1` 需要证书也包含此 IP。浏览器应直接显示受信任的页面。
5. 首页左上角的“设备连接”显示地面端首页的设备与可用操作。点击对应行的连接或断开，等待地面端确认，再看该行状态。录制期间设备按钮锁定。首页打开后自动订阅。环境测量卡显示 HC2A 温湿度、PTB210 气压、SDFM300 测距和 SHT45/BMP390 机内读数。EPSILON 卡显示经纬高、地心地固坐标、卫星数及水平和垂直精度。缺少有效读数时显示 `—`。下方的“实时波形”按通道画出 FPGA 的 ADC 和 DLIA 预览点；使用 TCP 数据源时可以选择对应通道。没有收到预览帧时显示“等待预览帧”。
6. 首页第一行依次为设备连接、环境测量与 EPSILON 三维定位，手机窄屏按同一顺序纵向排列。设备名旁用颜色与文字显示状态：绿色已连接、灰紫色未连接、蓝色正在切换连接、橙色数据异常、红色故障、灰色未启用或未知。首页下方的“实时峰值趋势”可选择 **816 nm（0x31）** 或 **1368 nm（0x30）**。最新峰值、采样时间（UTC）和质量位随实收样本更新。横轴为以最新样本为终点的 60 秒，纵轴为原生峰值（`native`）。带质量标记的峰值与无效样本单独标出。需要逐条对账时展开“实时明细”，可查看最近 50 条事件。手动断开 WSS 后点“重新连接 WSS”可恢复订阅。
7. 点“启动／恢复记录”，等待“SkyCore 已应答”并核对上方“记录中”和 Session 名。采集数条测量后点“停止记录”，确认状态回到“停止”。要验证设备控制，可在停止录制后点“断开 FPGA”，观察设备表变为“未连接”，再点“连接 FPGA”，核对状态恢复且采样时间继续更新。命令 ID、最终回执序号和实际状态可一同填入 B.17。

若命令提交返回 `403`，按响应中的错误类型检查。`forbidden-origin` 表示浏览器来源不匹配，请从地面网关首页操作。`forbidden` 表示接口不支持该命令编号。若网关可达但机地数传未连接，先检查地面端到 SkyCore 的 TCP 连接。原生峰值的单位为 `native`。需和机载文件逐点对账时，WebSocket 消息中的 `hostTimeUs`、`channel` 和 `cycleId` 对应 Session 的 `sensors/waveform_features.csv` 中的主机时间、通道和周期。

### 现场证书的签发与信任

优先由甲方内部 CA 签发服务器证书。申请时写入实际访问地址的 SAN，例如 `IP:192.168.1.20` 或 `DNS:ground.example.test`，用途为 `serverAuth`。地面端“证书链”选择 PEM 文件，顺序为服务器证书、各级中间证书。私钥字段选择对应的未加密 RSA 或 EC PEM，仅授予地面程序运行账号和管理员读取权限。验收机由甲方按现有策略分发 CA 信任。

离线现场也可自建专用 CA。以下是 PowerShell 和 OpenSSL 3 的示例，所有操作在仓库外进行。先把示例地址换成实际访问地址。

1. 在地面机生成私钥和签名请求，只把 `gateway.csr` 交给签发方。

   ```powershell
   openssl req -new -newkey rsa:3072 -noenc -keyout gateway-key.pem -out gateway.csr -subj "/CN=ground.example.test" -addext "subjectAltName=IP:192.168.1.20,DNS:ground.example.test"
   ```

2. 在签发机上首次建 CA 时运行首行，按提示为 CA 私钥设置口令并离线保存。使用已有现场 CA 时直接签发。签发方确认 SAN 后为该地面机签发服务器证书。

   ```powershell
   openssl req -x509 -newkey rsa:3072 -sha256 -days 1825 -keyout site-ca-key.pem -out site-ca.pem -subj "/CN=VaporView Site CA" -addext "basicConstraints=critical,CA:TRUE,pathlen:0" -addext "keyUsage=critical,keyCertSign,cRLSign"
   @("basicConstraints=critical,CA:FALSE", "keyUsage=critical,digitalSignature,keyEncipherment", "extendedKeyUsage=serverAuth", "subjectAltName=IP:192.168.1.20,DNS:ground.example.test") | Set-Content -Encoding ascii gateway.ext
   openssl x509 -req -in gateway.csr -CA site-ca.pem -CAkey site-ca-key.pem -CAcreateserial -out gateway.pem -days 365 -sha256 -extfile gateway.ext
   openssl verify -CAfile site-ca.pem -purpose sslserver -verify_ip 192.168.1.20 gateway.pem
   openssl x509 -in site-ca.pem -noout -fingerprint -sha256
   ```

3. 地面机配置 `gateway.pem` 和本机的 `gateway-key.pem`。独立验收机通过可信渠道核对根证书 SHA-256 指纹，经甲方同意，将 `site-ca.pem` 导入测试账号的“受信任的根证书颁发机构”（例如 `certutil -user -addstore Root site-ca.pem`）。用遵循该信任库的浏览器重新打开网关，确认页面无证书警告、状态可查询、WSS 已连接，并核对一项控制指令的最终回执及设备状态。

证书到期或现场地址变化时，按实际 SAN 重新签发并替换服务器证书。关闭并重新启用入站监听可重新加载同路径的 PEM。若浏览器报告证书错误，核对访问地址、证书链和两端时间。TLS 提供传输加密和服务器身份验证，现有入站控制仍依赖可信局域网的访问范围。

## 地面端入站 v1 接口

入站只接受 TLS 1.2 及以上版本，提供 HTTPS 和 WSS。仅在同机、可信测试局域网或专用 VPN 内开启监听。监听启用后，能访问该地址的测试机就可以提交本节列出的五种命令。地面机需要 Qt 6.10 或更新版本及匹配的 HttpServer、WebSockets 模块。[Qt HTTP Server 的安全说明](https://doc.qt.io/qt-6.10/qthttpserver-security.html)

网页、查询、命令和订阅使用同一地址及端口。HTTP 接口返回 UTF-8 JSON，每条 WebSocket 文本消息包含一条 JSON 事件。浏览器从地面网关首页调用同源接口。命令提交及 WebSocket 升级若携带 `Origin` 请求头，网关检查它是否与请求的 HTTPS 来源匹配。

| 方法与路径 | 返回内容 |
| --- | --- |
| `GET /` | 地面网关测试页，浏览器现场操作入口。 |
| `GET /api/v1/operations` | 返回设备操作列表 `controls`、出站目标、待上传批次及字节数、Session 队列与最近结果、最近 32 次出站 HTTP 请求和最近一帧出站遥测。加 `?payload=1` 返回该帧的 Base64 载荷。 |
| `GET /api/v1/status` | SkyCore 链路状态，最近一次设备和录制状态，以及最新传感器读数 `sensors`。 |
| `GET /api/v1/measurements/latest` | `deviceId`、`linkConnected` 和最近一次 `measurement`。启动或断线后尚无新测量时，`measurement` 为 `null`。 |
| `POST /api/v1/commands` | 首次受理受支持的命令时，返回 HTTP 202 和 `status: "accepted"`。 |
| `GET /api/v1/commands/<id>` | HTTP 200 返回命令当前状态或最终结果。未知 ID 返回 HTTP 404 和 `command-not-found`。 |
| `WSS /api/v1/stream` | 连接成功先送状态快照，再推送峰值、采样波形、机内和环境读数及状态更新。升级路径错误返回 404，来源不匹配返回 403，订阅满额返回 503。 |

### 入站控制

接口支持读取 SkyCore 状态（10）、启动或恢复记录（1）、停止记录（3）、连接 FPGA（21）和断开 FPGA（22）。21、22 省略目标时操作整块机载 FPGA。逐设备操作时另传字符串字段 `targetDevice`，取自 `/api/v1/operations` 中目标行的 `key`。地面端执行与桌面首页相同的操作。达到目标状态返回 `state-confirmed`，当前不可操作返回 `device-unavailable`，15 秒内未确认返回 `device-state-timeout`。当地面端收到的最新状态显示录制中或暂停时，这两个设备操作会收到 `device-busy` 回执。启动记录沿用地面端当前的定标选择与就绪检查。以下为不带可选目标的请求，设备标识取地面端配置。

```json
{
  "id": "example-status-request",
  "commandId": 10,
  "expiresAt": "2026-11-19T12:00:30.000Z"
}
```

`id` 使用 1 至 64 个英文字母、数字、下划线或连字符，`expiresAt` 为地面机时钟当前时间之后 5 分钟以内的 UTC ISO 时间。示例时间需替换为实际测试时间。重复提交相同 ID、命令、目标和期限时，网关返回已有记录。待处理返回 202，完成返回 200。每次监听期间最多保留 4096 条，记录在有效期结束后保留约 24 小时。应用退出或重新启动监听会开始新的命令查询和去重记录。

| 提交失败的 HTTP 状态 | 响应中的 `error` | 原因 |
| --- | --- | --- |
| 400 | `invalid-command` | 命令体格式或字段无效。 |
| 400 | `expired-or-expiry-out-of-range` | 新命令的期限已过，或超过地面机时钟 5 分钟。 |
| 403 | `forbidden-origin` | 请求的 `Origin` 与网关来源不一致。 |
| 403 | `forbidden` | 命令编号有效，但入站接口不支持。 |
| 409 | `command-id-conflict` | 同一 ID 已用于不同命令、目标或期限。 |
| 413 | `body-too-large` | 命令体超过 2048 字节。 |
| 503 | `command-capacity` | 命令记录达到容量上限。 |

结果含 `id`、`deviceId`、`skyCommandId`、`status`。终态带有 `completedAt`，SkyCore 回执还包含 `sequence`、`errorCode` 和 `result`，有对应值时附带 `correlationId` 和 `sessionId`。可能的终态包括 `acknowledged`、`rejected`、`timeout`、`disconnected`、`busy`、`expired`、`not-sent`、`device-busy`、`fpga-unavailable` 和 `calibration-required`。若地面端在准备录制时拒绝请求，回执使用 `calibration-required` 并在 `detail` 中给出具体原因，网页显示该说明。取得启动记录回执后，再通过状态及实际 Session 核实录制结果。若遇到超时或连接中断，先查询实际状态，再决定是否执行新命令。

### 实时消息

| 字段 | 含义 |
| --- | --- |
| `kind` | `measurement` 为峰值，`sensors` 为传感器读数，`status` 为状态，`waveform` 为波形预览，`internalEnvironment` 为机内传感器读数。 |
| `deviceId`、`streamId`、`sequence`、`ingressDropped` | 设备标识、监听实例标识、实例内事件序号、该实例入口累计丢帧数，均为字符串。初始状态快照含 `snapshot:true`，序号为当时的流进度。 |
| `frameSequence`、`timeUs` | 若事件源自 SkyCore 遥测，含原始帧序号和以十进制字符串表示的微秒帧时间。 |
| `linkConnected`、`telemetryAvailable` | 状态事件中的机地链路连通性和最近一次 SkyCore 状态的可用性。有状态时另含 `recordingState`（0 停止、1 记录、2 暂停）、`sessionName` 和 `devices`；单设备行给出协议设备 ID、状态、错误码和计数。 |
| `sensors` | HTTP 状态、WS 状态快照和 `sensors` 事件使用相同结构。见下表。 |
| `source`、`channel`、`value`、`unit`、`valid`、`qualityFlags` | 测量来源、协议通道号、峰值、单位、有效性和原始质量位。单位为 `native`，即原始处理量纲。 |

传感器读数来自 SkyCore 的 `TelemetryBasic`。网关在推送间隔内取最新一帧，每秒最多推送约 4 次。尚未收到基础遥测或机地断开时，整个 `sensors` 为 `null`。收到帧后，无有效读数的字段为 `null`，有效零值保留。

| `sensors` 字段 | 单位或含义 |
| --- | --- |
| `hostTimeUs` | SkyCore 生成基础遥测帧的 UTC 时间，Unix 微秒，十进制字符串。 |
| `temperatureC`、`humidityPercent` | HC2A 温度（°C）、相对湿度（% RH）。 |
| `pressureHpa` | PTB 气压（hPa）。 |
| `latitudeDeg`、`longitudeDeg`、`heightM` | EPSILON 纬度、经度（度）和高度（m）。 |
| `lidarDistanceM` | 激光测距（m）。 |
| `ecefX`、`ecefY`、`ecefZ` | EPSILON 地心地固坐标（m）。 |
| `satellites`、`horizontalAccuracyM`、`verticalAccuracyM` | GNSS 卫星数及水平、垂直精度（m）。 |

`waveform` 事件的 `source` 为 `fpga` 或 `tcp`。`points` 按采样顺序排列，横坐标为 `xStart + i × xStep`。FPGA 每帧最多 64 个预览点，携带通道、周期和有效标志。ADC 为整数点；DLIA 按预览帧提供的谐波或 IQ 分量作图。TCP 每帧最多转发 512 个等间隔抽取的采样点。网页在约四秒没有新帧、机地断开或订阅结束后清除旧波形。

`internalEnvironment` 事件按 `device` 区分 SHT45 和 BMP390。前者提供摄氏温度与百分比湿度，后者提供 hPa 气压。机内数据独立于基础遥测的环境测量。

`fpga-cycle-feature` 使用 SkyCore 的 FPGA 全周期特征，另外含 `cycleId`、`hostTimeUs`、`validPoints`。其 `qualityFlags` 位掩码 1、2、4、8、16 对应非有限样本、无有效点、部分、溢出、连续性错误，存在有效点时仍可报告有质量标记的峰值。`waveform-feature` 的质量位为零且峰值有限时有效。无有效峰值时 `value` 为 `null`。两种来源均附带 `peakIndex`、`mean` 和 `rms`，非有限统计值为 `null`。

监听实例最多允许 16 个 WebSocket 客户端，单个客户端的待写预算为 256 KiB，超过预算会断开该客户端。HTTP 状态的 `slowSubscribersDisconnected` 以十进制字符串报告当前监听实例因此断开的客户端数。遥测入口拥有单独的有界队列，持续采集时可用 `ingressDropped` 检测入口丢帧。重连先看状态快照，再按 `streamId` 和 `sequence` 接收后续事件。需补查当前值时使用 HTTP 查询。

本机 `gateway_listener_test` 连接实际监听端口，验证 HTTPS 查询、命令和 WSS 订阅。附录 B.17 现场记录还需来自约定平台、真实设备以及独立测试机。

### 用独立客户端核验

在测试机上将地址替换成地面机的实际监听地址。HTTPS 查询和命令使用 Python 标准库，WebSocket 订阅需安装 `websocket-client`。`stream --count` 控制接收的消息条数，包含初始状态快照，省略时为 5 条。`result` 的位置参数取命令输出的 ID。[Python 客户端](../tools/gateway_client.py)

客户端默认验证系统信任链。自建 CA 也可在操作名前传入 `--ca site-ca.pem`，例如 `python tools/gateway_client.py $ground --ca site-ca.pem status`。

```powershell
$ground = "https://192.168.1.20:8443"
python tools/gateway_client.py $ground status
python tools/gateway_client.py $ground latest
python tools/gateway_client.py $ground stream --count 20
python tools/gateway_client.py $ground command request-status
python tools/gateway_client.py $ground command start-recording
python tools/gateway_client.py $ground command stop-recording
$commandId = "<某次命令输出的 ID>"
python tools/gateway_client.py $ground result $commandId
```

命令调用会分别输出受理记录和最终结果。验收时保留命令 ID、SkyCore 序号及 Session 名，按 `hostTimeUs`、`channel` 和 `cycleId` 到机载 Session 的周期特征 CSV 核对 WebSocket 峰值与质量标志。

### 自动复测浏览器链路

`gateway_browser_workflow_test` 启动独立的 SkyCore 模拟进程，在隔离配置中打开正式地面主窗口和网关，再通过 Playwright 驱动真实 Chromium 浏览器点击同一组按钮。测试浏览器只为本次临时证书放行其公钥，使用 HTTPS/WSS 访问网关，核对两条波长的峰值、采样时间与质量，以及订阅重连、五种命令的回执和设备状态变化。FPGA 重连后还须收到新的有效峰值。录制期间抽取的 5 条测量逐条与 SkyCore 的 CSV 对账。测试结束后清理本次 Session。

在 MSVC Developer 环境构建 Release 后，将 `VAPORVIEW_TEST_GATEWAY_NODE` 设为能够加载 `playwright` 的 Node 可执行文件。使用本机已安装的 Chrome 或 Edge 时，把 `VAPORVIEW_TEST_CHROMIUM` 设为浏览器可执行文件的完整路径，否则使用 Playwright 安装的 Chromium。可将 `VAPORVIEW_TEST_BROWSER_SCREENSHOT` 设为临时 PNG 路径，留存复测完成时的页面截图。手工使用网页无需这些测试工具。

```powershell
ctest --test-dir build/Release -C Release -R '^gateway_browser_workflow_test$' -V
```

## 云端转发 v1 接口

在 8443 首页向下滚动，或点击“网关调试”跳转，可查看出站缓存、Session 进度和实际请求。需要转发时，在地面端“数据 → Gateway 网关”填写现场接收服务的根地址并启用转发。接收服务须实现下列接口。网页数据预览和逐设备控制可独立使用。

地面端使用 Qt Network 通过 HTTP 或 HTTPS 上传数据和轮询命令。以下是本仓库定义的云端 v1 对接协议，上线前应与甲方服务端确认并实现对应接口。

所有路径相对于配置的服务器根地址。请求使用 `X-VaporView-Device-Id` 标明设备，JSON 为 UTF-8。服务端按设备 ID 归集数据和分发命令，按消息 ID 去重。客户端不跟随重定向。命令正常约每 5 秒轮询一次；请求超时为 15 秒，失败逐步退避到最多 60 秒，命令轮询失败不阻止数据上传。响应最大 1 MiB。

| 方法与路径 | 用途 |
| --- | --- |
| `POST gateway/v1/telemetry` | 上传实时遥测及离线数据 |
| `GET gateway/v1/commands?deviceId=<id>` | 轮询待处理命令 |
| `POST gateway/v1/command-results` | 上传命令结果 |
| `POST gateway/v1/sessions` | 上传地面 Session 文件块及完成信息 |

### 遥测

以下请求使用示例 ID、时间与载荷。

```json
{
  "deviceId": "example-device",
  "items": [{
    "id": "example-message-id",
    "kind": "telemetry",
    "receivedAt": "2026-11-14T00:00:00.000Z",
    "frames": [{
      "type": 1,
      "flags": 0,
      "sequence": 1,
      "timeUs": "1794614400000000",
      "payloadBase64": ""
    }]
  }]
}
```

`type`、`flags`、`sequence`、`timeUs` 与 `payloadBase64` 对应现有 `TelemetryFrame`。载荷采用已有遥测协议，无需为 Gateway 在接收侧重复解析。`timeUs` 用十进制字符串保存微秒整数精度，`receivedAt` 是地面端组批时间。转发仅包含基础遥测、状态、波形 / 特征、温控、FPGA 数据、内部环境和心跳，不转发配置、日志、RTCM 或任意未知帧。

只有 HTTP 成功且响应 `{"acceptedIds":["example-message-id"]}` 明确确认的项才从缓存删除。丢失响应会导致重传，服务器应按消息 ID 去重，不应假设只投递一次。

### 命令

轮询返回：

```json
{
  "commands": [{
    "id": "example-command-id",
    "deviceId": "example-device",
    "commandId": 10,
    "payloadBase64": "",
    "expiresAt": "2026-11-14T00:01:00.000Z"
  }]
}
```

`commandId` 采用 `TelemetryTypes.h` 的整数 `CommandId`，载荷编码沿用对应命令的二进制格式。`id` 最长 128 字符，载荷最多 64 KiB。设备和白名单必须匹配，`expiresAt` 必须为带 `Z` 的 UTC ISO 时间，且距当前时间不超过 24 小时，因此地面电脑需要正确系统时间。每次最多处理 32 条，最多允许 32 条在途命令，现有重试层同样遵守命令有效期。

命令结果同样使用 `{deviceId,items:[...]}` 封装并通过 `acceptedIds` 确认。项的 `id` 是 `result-` 加云端命令 ID 的 SHA256，`kind` 为 `command-result`，`completedAt` 为 UTC 时间；`commandId` 为原云端命令的字符串 ID。`skyCommandId` 为已有天空端协议中的数值命令，`sequence` 为天空端序列号，ACK 结果包含 `errorCode`、`result`。`status` 包括 `acknowledged`、`rejected`、`timeout`、`forbidden`、`wrong-device`、`expired`、`invalid-payload`、`disconnected`、`busy`、`not-sent`、`configuration-changed` 和 `unknown-after-restart`。重复下发已完成命令会重发原结果，不再次执行。

命令在发送前记录 ID；遇到崩溃或丢失 ACK 时，不能通过重新下发同一 ID 判断动作是否发生，应结合设备状态人工或业务层核实。重启时尚未得到结果的命令报告 `unknown-after-restart`；去重文件损坏时停止执行远程命令，避免遗忘已执行 ID。48 小时后回收记录，服务器必须始终生成新 ID，不能给旧命令换一个新的有效期后复用 ID。

### Session

每个文件块请求携带 `deviceId`、`sessionId`、`relativePath`、`offset`、`totalBytes`、`dataBase64`、`chunkSha256` 与 `complete:false`。`offset`、`totalBytes` 为十进制字符串，块大小最大 256 KiB。服务器只在数据已可靠保存后返回 `{"accepted":true,"nextOffset":"<下一偏移>"}`，客户端随后保存进度。服务器必须按 Session、相对路径和偏移幂等写入，校验块哈希，拒绝路径穿越与不一致的偏移。

全部文件上传后发送 `{deviceId,sessionId,complete:true,files:[{path,size,modified},...]}`，其中 `size` 和 `modified` 为十进制字符串（修改时间为 Unix 毫秒）。服务器检查全部文件后返回 `{"accepted":true}`。应清理长期未完成的服务端分块，不能将未收到完成请求的 Session 标记为完整。

## 缓存与运行边界

实时数据缓存默认上限 64 MiB、保留 24 小时；容量不足时先淘汰低优先级旧数据，命令结果优先。内存入口上限 4 MiB，拥塞或单帧超过 256 KiB 预算时丢弃该转发帧并报告状态，不阻塞本地接收。超过保留期限的数据会被清理，因此离线缓存并不承诺无限期无损保存。

Session 通过持久任务和分块读取处理，不把整套文件载入内存或复制进实时队列；最多 16 个待同步任务、每 Session 4096 个文件，任务元数据总量最多 1 MiB，任务期限采用配置的缓存保留时间。修改或缺失的源文件会中止该任务。

缓存按服务器地址和设备 ID 分开保存，切换配置不会把旧设备数据上传到新服务器。默认位置是 Qt 的 `AppLocalDataLocation/gateway`。停用或退出时将剩余入口数据落盘；应用再次启用同一目的地后继续等待云端确认。

缓存、命令去重记录及 Session 同步状态属于本地运行数据，不能提交到 Git。自动化验证使用临时缓存、本机模拟服务器和隔离配置，不连接真实设备或甲方服务器。
