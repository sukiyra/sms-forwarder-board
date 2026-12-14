# SMS Forwarder Board

面向 ESP32-C3 与 ML307 系列蜂窝模组的短信网关固件、Web 管理台和 Windows 批量量产工具。

这是由 [sukiyra](https://github.com/sukiyra) 独立维护和发布的工程仓库，GitHub 仓库本身不是 Fork。固件、管理台、设备自检协议、版本发布和量产流程在同一个仓库维护。

## 主要能力

- 自动识别 ML307A、ML307C、ML307R、ML307Y，并按模组能力选择短信上报方式。
- 国内版 ML307C 可在移动、联通、电信网络注册；本产品的短信收发只承诺中国移动和中国联通，电信网络仍可用于数据连接但界面会明确标记短信不可用。
- 支持实体 SIM 与 eSIM/eUICC；白卡初始化错误会自动容错，首页分别显示卡识别、短信配置和蜂窝注册状态。
- 接收和主动发送短信；短信使用固定 50 条循环存储，不会无限占用 Flash。
- 支持企业微信、飞书、Bark、电子邮件、钉钉、PushPlus、Server 酱、Gotify、Telegram 及自定义 HTTP 推送。
- 可扫描运营商、严格手动选网和恢复自动选网；目标网络拒绝时自动恢复可用网络。
- 初始化引导自动扫描附近 Wi-Fi，可选择网络、输入密码并在保存前测试连接；系统设置中也可随时更换主备网络。
- Wi-Fi 断线时自动保活并轮询主备网络；持续无法恢复会临时开启 `sms-forwarder` 热点，同时在后台持续重试已保存网络，路由器恢复后自动连回并关闭热点（停电后设备比路由器先启动也无需重新配网）。
- 人可读通知统一显示北京时间；开放 API 与本地记录继续使用 UTC ISO-8601，便于程序可靠解析和排序。
- 响应式 Web 管理台，适配手机、普通桌面和超宽屏；仪表盘并列显示蜂窝与 Wi-Fi 五级信号图，跨页面保留 OTA、选网、切卡和短信发送进度。
- 设备健康面板实时显示堆内存占用、启动以来最低余量、最大连续内存块、碎片率、LittleFS 占用、运行时间和上次复位原因；低内存、严重碎片或存储异常会标红。
- Windows 量产工具支持在线选择 GitHub Release 版本、多串口并行烧录和逐台验收。
- Windows 局域网发现工具可自动列出同网段设备，并一键打开对应管理页面。
- 支持从 GitHub Releases 在线检查和安装 OTA 更新；通过资产 API 绕过部分网络对 GitHub 下载页的连接限制，分段下载时持续回报字节数和进度，并使用双应用分区、HTTPS 证书校验、SHA-256 校验与启动失败自动回滚。
- 每台设备输出 CSV 与 JSON 量产记录，不记录短信正文、Wi-Fi 密码或推送密钥。

## 下载与烧录

打开仓库的 [Releases](https://github.com/sukiyra/sms-forwarder-board/releases)，每个版本提供三个压缩包和一个 OTA 固件：

- `sms-forwarder-firmware-vX.Y.Z.zip`：带 SHA-256 清单的 ESP32-C3 固件。
- `sms-forwarder-production-tool-windows-vX.Y.Z.zip`：Windows 单文件量产工具与 `esptool.exe`。
- `sms-forwarder-lan-scanner-windows-vX.Y.Z.zip`：自动发现局域网设备并打开管理台。
- `sms-forwarder-ota-vX.Y.Z.bin`：设备在线升级使用的应用镜像。

普通用户只需下载 Windows 工具包并解压：

1. 双击 `sms-forwarder-production-tool.exe`。
2. 在“GitHub 版本”中选择要烧录的版本。
3. 插入一块或多块设备，点击“刷新串口”。
4. 选择设备后开始烧录。
5. 只把显示 `PASS` 的设备作为通过品。

在线固件会缓存在 `%LOCALAPPDATA%\SMS Forwarder Production Tool\firmware`。工具会验证 Release 压缩包结构、清单版本和每个镜像的 SHA-256；断网时可以切换到本地固件目录。

## 局域网设备发现

升级到 v1.6.0 或更高版本后，解压并运行 `sms-forwarder-lan-scanner.exe`。工具会扫描电脑的 IPv4 局域网，列出设备 IP、本机号码、固件版本、模组型号、OTA 能力、MAC 和设备 ID；双击设备即可打开管理台。

发现协议使用 UDP 37888 和每次扫描生成的随机 nonce。设备只回应同一子网请求，并限制回复频率。报文包含本机号码（SIM 卡内存储的号码，卡内没有时为“系统设置 → 号码 → 本机号码”里手动填写的号码），同一子网内的电脑都能看到；设备开着配置热点时不发送号码。报文不包含 ICCID、短信、Wi-Fi 密码、登录密码或推送密钥。路由器开启 AP 隔离或访客网络隔离时，设备之间无法互相发现。

## 支持的硬件

| 部件 | 要求 |
| --- | --- |
| 主控 | ESP32-C3，4 MB Flash |
| 开发板配置 | MakerGO ESP32 C3 SuperMini |
| 蜂窝模组 | ML307A / ML307C / ML307R / ML307Y AT 固件 |
| 串口 | ESP32 GPIO3 → ML307 RX；GPIO4 ← ML307 TX |
| 模组使能 | ESP32 GPIO5 → ML307 EN |
| 供电 | 需满足模组发射瞬时电流，主控与模组共地 |

不同 ML307 完整料号支持的频段和运营商不同。固件能够适配 AT 指令差异，但不能为硬件增加缺失的射频频段。采购和量产前必须按完整丝印、模组规格书、SIM 套餐及当地网络实测。

## 首次启动

设备没有可用 Wi-Fi 配置时会开启 `sms-forwarder` 配置热点。连接后访问 `http://192.168.4.1`，初始化引导会自动扫描附近网络；选择 Wi-Fi、输入密码并完成连接测试后保存。设备接入局域网后，通过路由器分配的 IP 打开管理台。

运行期间断线时，设备先使用 ESP32 自动重连保活。持续 2 分钟仍未恢复会按顺序非阻塞尝试最多 5 个已保存网络，每个网络最多等待 12 秒；全部失败后自动恢复 `sms-forwarder` 配置热点。此时重新连接热点即可修改 Wi-Fi，不需要清空其他系统配置。

热点只是临时兜底：只要保存过 Wi-Fi，热点期间设备每 30 秒（有手机连着热点时 60 秒）扫描一次，发现已保存的网络就自动连接，成功后关闭热点并尽量切回记忆 IP（该地址已被其他设备占用或无法确认是否空闲时，保留本次 DHCP 分配的地址，需改用新地址访问管理台）；网络可见但连不上时按 30 秒起、最长 5 分钟的间隔退避重试。典型场景是家里停电恢复后设备比路由器先启动——无需手动重新上电或重新配网。

管理台界面源码在 `web/`，修改后运行 `py -3 tools/webui/build.py` 重新生成固件里的 gzip 页面（`code/web_ui_gen.cpp`）和本地预览，详见 `dev_doc/module_details.md`。本地预览（无需设备）：直接用浏览器打开 `tools/ui-preview/index.html`，可通过页面右下角切换「正常联网 / 断电后热点重连中 / 登录页」三种场景。

默认管理员账号为 `admin`，初始密码为 `admin123`。首次登录后请立即在“系统设置”中修改密码：配置热点 `sms-forwarder` 不设密码，范围内任何人都能打开登录页；仍使用默认密码时，仪表盘顶部会一直显示提醒。新密码至少 8 位，且不能是 `admin123`。登录连续失败 5 次会暂停 30 秒（对所有客户端同时生效），此后每再连续失败 5 次暂停时间加倍，最长 5 分钟；15 分钟内没有失败则恢复为 30 秒，重启设备也会清除。管理页面使用局域网 HTTP，不应直接映射到公网。

## 手动编译

需要 Arduino CLI、ESP32 Arduino Core 3.3.11，以及以下库：

- `pdulib@0.5.11`
- `ReadyMail@0.4.2`
- `ArduinoJson@7.4.2`

PowerShell：

```powershell
arduino-cli compile `
  --fqbn esp32:esp32:makergo_c3_supermini `
  --build-property upload.maximum_size=1966080 `
  --output-dir .\build `
  .\code
```

仓库内的 `code/partitions.csv` 定义 4 MB Flash 双应用分区：`app0` 与 `app1` 各 1,920 KB，并保留 NVS、OTA 状态、128 KB LittleFS 短信存储和 64 KB 崩溃转储分区。不要用 Arduino 菜单中的单应用分区覆盖它。

## 短信通知内容

v1.6.6 起，企业微信、Bark、钉钉、飞书、PushPlus、Server酱、Gotify、Telegram 和邮件共用完整的接收信息。通知会带上发送方、接收卡内号码、SIM / Profile、运营商与 PLMN、ICCID 尾号、设备名称与 ID、模组型号和北京时间；分段不完整时也会注明。卡内没有存储号码时，使用“系统设置 → 号码 → 本机号码”里手动填写的号码并注明“手动填写”；两者都没有时显示“SIM 未提供”，不会用管理员号码代替。

```text
短信转发 · 收到新短信
发送者：+8613800138000
接收号码：+8613900139000（卡内号码，未验证）
接收卡：WEBBING · eSIM / eUICC
运营商：中国联通 [46001]
ICCID：尾号 7707
设备：SMS FWD · ML307A · DEMO00000001
时间：2026-10-25 14:20:02（北京时间）

内容：
收到的短信原文
```

卡内号码来自 `AT+CNUM`，可能为空、过期或与实际业务号码不符，请以发卡方资料为准。手动填写的本机号码只属于填写时插着的那张卡（按 ICCID 尾号区分），换卡后不再显示，需要重新填写；填写时读不到 ICCID（例如未插卡或卡仍在识别中）则对任何卡有效。通知页可查看当前设备的格式样例，配置回显默认隐藏密钥；“保存并测试”会先保存当前表单，再向目标通道发送测试消息。

### 自定义通知正文

在“通知通道 → 实际通知格式 → 编辑格式”中可以改写通知正文。编辑时样例会实时预览，点“保存格式”后生效；推送标题保持不变。点击变量按钮会在光标处插入 `{sender}`、`{message}` 等占位符，可用变量见下表。编辑框初始内容是与内置格式逐行对应的起始模板，改动并保存后才会成为自定义格式。

- 使用这份正文的出口：Bark、Telegram、钉钉、飞书、企业微信、PushPlus、Server酱、Gotify 和邮件。标准 POST JSON / GET 通道仍发送下文的独立字段；自定义 JSON 模板可用 `{notification}` 引用这份正文。
- 某一行的变量全部为空时（例如 SIM 未提供号码），这一行会自动省略；不含变量的行和空行原样保留。
- 不认识的 `{xxx}` 原样输出；短信正文里恰好出现的变量文本不会被再次替换。
- 格式最多 1024 字节（约 340 个汉字）。留空或点“恢复内置格式”再保存即回到上面的内置格式。
- 渲染结果为空白、或超过 4 KB（例如多次重复 `{message}` 遇到超长短信）时自动改用内置格式，避免发出空通知或被平台拒收。企业微信单条上限 2048 字节：自定义格式会整段按字节拆分，多段时每段带 `分段 i/n` 前缀，接收信息只出现在模板写到的位置（通常是第一段）。
- 设备存储空间不足导致保存失败时，页面会提示，设备继续使用原来的格式。

标准 POST JSON 保留原有 `sender`、`message`、`timestamp` 字段，并添加接收卡与设备信息；GET 同样保留原参数并添加元数据。通知正文格式与自定义 JSON 模板支持以下字符串变量，在 JSON 模板中替换时自动进行 JSON 转义：

| 变量 | 内容 |
| --- | --- |
| `{event}` | “收到新短信”，测试推送时为“测试通知” |
| `{sender}` / `{message}` / `{timestamp}` | 发送方、原始正文、原始时间（ISO 8601 UTC） |
| `{receiver}` / `{profile}` / `{sim_type}` | 本机号码（卡内号码，或手动填写的号码）、接收 Profile、卡类型 |
| `{receiver_note}` | 号码来源：“（卡内号码，未验证）”或“（手动填写）”，没有号码时为空 |
| `{sim_info}` | Profile 与卡类型，以 ` · ` 连接，跳过空值 |
| `{carrier}` / `{plmn}` / `{iccid_tail}` | 运营商、驻网编号、ICCID 尾号 |
| `{carrier_info}` | 运营商与 `[PLMN]`，跳过空值 |
| `{device}` / `{device_id}` / `{model}` | 设备名称、设备 ID、模组 |
| `{device_info}` | 设备名称、模组、设备 ID，以 ` · ` 连接，跳过空值 |
| `{display_time}` | 北京时间 |
| `{receive_status}` | 长短信分段不完整时为“分段不完整，请核对正文”，否则为空 |
| `{notification}` | 在通知正文格式中为内置格式全文；在自定义 JSON 模板中为最终通知正文（已设置自定义格式时即其渲染结果） |

例如 `{"text":"{notification}"}`。短信原文中恰好包含的变量文本会原样保留，不会被再次替换。使用内置格式时（包括自定义格式因空白或超过 4 KB 回退时），企业微信按 UTF-8 字节拆分长消息，每段都会附上接收信息并遵守 2048 字节上限。

推送地址、密钥、自定义请求体、任务参数 / 请求头 / 请求体、邮箱设置等字段超过字节上限时，设备会拒绝保存并指出是哪一项，不再悄悄截断（截断会留下残缺的 URL 或 JSON）；网页在提交前也会按字节检查，一个汉字占 3 字节。

## 在线 OTA

在“系统设置 → 在线固件升级”中检查并安装正式版。设备只接受本仓库最新 GitHub Release 中名称为 `sms-forwarder-ota-vX.Y.Z.bin` 的资产，并验证以下条件：

- HTTPS 证书链有效，设备时间已通过 NTP 同步。
- 目标版本高于当前版本，不允许在线降级。
- 文件名称、Content-Length、Release 资产大小和备用分区容量一致。
- 下载完成后的 SHA-256 与 GitHub Release 资产摘要一致。
- ESP32 镜像头和写入完整性通过 Update/bootloader 校验。

固件始终写入非活动分区。下载中断、摘要不符或写入失败不会切换启动分区；新版本首次启动必须完成配置、WiFi、Web 服务和模组初始化，之后才会确认镜像。此前发生崩溃或看门狗复位时，bootloader 会回滚到旧版本。

短信记录固定为 50 条循环存储，系统日志固定为 80 条且每条最多 320 字节，运营商扫描、长短信和任务队列也使用固定容量。管理台的健康面板会保留 ESP32 自启动以来的最低空闲堆指标，用于发现缓慢泄漏；量产和长期运行仍应使用实际电源、SIM 与网络做持续老化测试。

从旧分区升级时，必须先用当前量产包通过 USB 完整烧录一次分区表。只写入应用 BIN 或从已装在旧分区上的 v1.6.3 在线升级，都会保留旧分区表，无法创建 LittleFS；管理台会明确显示“分区需迁移”。完成这次迁移后，后续版本可直接在线升级。需要保留现有配置时，在量产工具中关闭“全片擦除”；NVS 地址保持不变。

## 量产工具命令行

```powershell
# 查询 GitHub 可烧录版本
python .\factory\production_tool.py --list-versions

# 选择指定 Release，并烧录所有自动识别的 ESP32 串口
python .\factory\production_tool.py --all --version v1.6.0 --require-sim --require-network

# 使用最新 Release，保留设备已有配置
python .\factory\production_tool.py --ports COM3 --version latest --keep-data

# 只运行工厂自检
python .\factory\production_tool.py --ports COM3 --skip-flash --require-sim --require-network
```

更多操作见 [量产工具说明](factory/README.md)。协议与模块结构见 [开发文档](dev_doc/README.md)。

## 发布流程

推送 `v*` 标签会自动执行：

1. Python 与 C++ 测试。
2. 网页界面检查：`tools/webui/build.py --check` 校验生成文件与 `web/` 一致，再用 `node --check` 和 `acorn --ecma2017` 做 JavaScript 语法检查（语法不得超出 ES2017）。
3. ESP32-C3 固件编译。
4. 固件清单、USB 烧录 ZIP 与 OTA 应用镜像打包。
5. Windows 单文件量产工具和局域网发现工具构建。
6. 创建 GitHub Release 并上传固件包、OTA 镜像、量产工具和局域网发现工具。

## 许可证与来源

固件、Web 管理台和量产工具使用 [MIT License](LICENSE)。新仓库由 sukiyra 独立维护；早期 MIT 代码的版权声明和来源记录保存在 [NOTICE](NOTICE) 中。提交修复和功能前请确保不包含 SIM 完整 ICCID、手机号、Wi-Fi 密码或推送密钥。
