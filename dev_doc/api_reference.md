# API 参考手册 — 完整函数索引

---

## 模块: config.cpp — 配置管理

### `void saveConfig()`
**用途**: 将 `config` 全局结构体所有字段写入 NVS。

**NVS Namespace**: `"sms_config"`
**写入模式**: `false`（读写模式）

**写入的 Key 列表**:
| NVS Key | 类型 | 对应字段 |
|---|---|---|
| `smtpServer` | String | `config.smtpServer` |
| `smtpPort` | Int | `config.smtpPort` |
| `smtpUser` | String | `config.smtpUser` |
| `smtpPass` | String | `config.smtpPass` |
| `smtpSendTo` | String | `config.smtpSendTo` |
| `adminPhone` | String | `config.adminPhone` |
| `manualPhone` | String | `"<ICCID 尾号>\|<号码>"`：`config.manualPhoneIccid` 与 `config.manualPhone`（本机号码，SIM 未存储号码时手动填写；为空时删除 key） |
| `webUser` | String | `config.webUser` |
| `webPass` | String | `config.webPass` |
| `numBlkList` | String | `config.numberBlackList` |
| `push{i}en` | Bool | 通道 i 是否启用 |
| `push{i}type` | UChar | 通道 i 推送类型 |
| `push{i}url` | String | 通道 i URL |
| `push{i}name` | String | 通道 i 名称 |
| `push{i}k1` | String | 通道 i 参数1 |
| `push{i}k2` | String | 通道 i 参数2 |
| `push{i}body` | String | 通道 i 自定义模板 |
| `notifyTpl` | String | `config.notifyTemplate` 自定义通知正文（为空时删除 key） |

---

### `void loadConfig()`
**用途**: 从 NVS 加载所有配置到 `config` 结构体。包含旧版本迁移逻辑。

**兼容迁移**: 如果存在旧 key `httpUrl` 且第一个推送通道未启用，自动迁移到通道 1。

**默认值**:
- `smtpPort`: 465
- `webUser`: `"admin"` (`DEFAULT_WEB_USER`)
- `webPass`: `"admin123"` (`DEFAULT_WEB_PASS`)
- 通道名称: `"通道1"` ~ `"通道5"`
- 通道类型: `PUSH_TYPE_POST_JSON` (1)

---

### `bool isPushChannelValid(const PushChannel& ch)`
**用途**: 检查单个推送通道配置是否完整可用。

**校验规则**:

| 推送类型 | 必填字段 |
|---|---|
| POST_JSON / BARK / GET / DINGTALK / FEISHU / CUSTOM | `url` 非空 |
| PUSHPLUS / SERVERCHAN | `key1` 非空 |
| GOTIFY | `url` 非空 **且** `key1` 非空 |
| TELEGRAM | `key1` 非空 **且** `key2` 非空 |

**前提**: `ch.enabled == true`，否则直接返回 false。

---

### `bool isConfigValid()`
**用途**: 检查系统是否有至少一种可用的通知方式。

**返回 true 条件**: 邮件配置完整（4 个 SMTP 字段均非空）**或** 至少一个推送通道通过 `isPushChannelValid()` 校验。

---

### `String getDeviceUrl()`
**返回**: `"http://{WiFi.localIP}/"`

---

## 模块: modem.cpp — 模组控制

### `String sendATCommand(const char* cmd, unsigned long timeout)`
**参数**:
- `cmd`: AT 指令字符串（不含 `\r\n`，函数自动追加）
- `timeout`: 等待超时（毫秒）

**行为**:
1. 清空 Serial1 缓冲区
2. 发送 `cmd\r\n`
3. 等待直到收到 "OK" 或 "ERROR" 或超时
4. 收到 OK/ERROR 后额外 `delay(50)` 读取剩余数据

**返回**: 模组完整响应字符串（含 OK/ERROR）

---

### `void modemPowerCycle()`
**行为**:
1. 配置 `MODEM_EN_PIN` 为输出
2. 拉低 1200ms → 关闭模组
3. 拉高 6000ms → 开启模组并等待启动

**注意**: 调用后需清空 Serial1 缓冲区（该函数不自动清空）

---

### `void resetModule()`
**行为**:
1. 调用 `modemPowerCycle()`
2. 清空 Serial1
3. 循环 10 次尝试 `sendATandWaitOK("AT", 1000)`
4. 打印恢复结果

---

### `bool sendATandWaitOK(const char* cmd, unsigned long timeout)`
**与 sendATCommand 区别**: 仅返回 true/false，不做额外 delay。用于初始化流程中的幂等检查。

---

### `bool waitCEREG()`
**用途**: 轮询 `AT+CEREG?` 直到网络注册成功。

**注册状态码**:
- `1`: 已注册本地网络 → true
- `5`: 已注册漫游 → true
- `0,2,3,4`: 未注册 → false

**超时**: 单次轮询 2000ms（调用方在外层循环调用）

---

### `void blink_short(unsigned long gap_time = 500)`
**行为**: LED 亮 50ms → 灭 → 等待 `gap_time` ms。

---

### `bool sendSMS(const char* phoneNumber, const char* message)`
**流程**:
1. `pdu.setSCAnumber()` 使用默认短信中心
2. `pdu.encodePDU(phoneNumber, message)` 编码
3. 发送 `AT+CMGS=<pduLen>`
4. 等待 `>` 提示符（5 秒超时）
5. 发送 PDU 数据 + `Ctrl+Z` (0x1A)
6. 等待 OK/ERROR（30 秒超时）

**返回**: true=成功, false=PDU编码失败/无提示符/ERROR/超时

---

## 模块: push.cpp — 推送与邮件

### `void sendEmailNotification(const char* subject, const char* body)`
**前提检查**: SMTP 四个字段均非空，否则打印跳过日志（不计入推送结果）。配置完整时由 `sendEmailAttempt()` 执行下列步骤，结果记入 `/api/status` 的 `push` 字段。

**实现**:
1. 创建 `smtp.connect(server, port, callback)`
2. `smtp.authenticate(user, pass, readymail_auth_password)`
3. 构造 `SMTPMessage`，设置 from/to/subject/body/timestamp
4. `smtp.send(msg)`

**from 格式**: `"sms notify <user@example.com>"`
**to 格式**: `"your_email <receiver@example.com>"`
**timestamp**: 使用 `time(nullptr)`（需 NTP 已同步）

---

### `void sendSMSToServer(const char* sender, const char* message, const char* timestamp)`
**行为**:
1. 检查 WiFi 连接
2. 检查是否有启用的有效通道
3. 遍历所有通道，对每个有效通道调用 `sendToChannel()`
4. 通道间 delay(100ms)

---

### `void sendToChannel(const PushChannel& channel, const char* sender, const char* message, const char* timestamp)`
**核心推送函数**。根据 `channel.type` 分发到 10 种推送方式之一。每个 case 构建对应的 HTTP 请求（URL/Header/Body），使用 `HTTPClient` 发送，打印响应码和内容。实际请求在 `sendToChannelAttempt()` 中执行，`sendToChannel()` 在外层记录结果，供 `/api/status` 的 `push` 字段使用。

**签名相关**:
- 钉钉: `HMAC-SHA256(timestamp+"\n"+secret)` → Base64 → URLEncode → 追加到 URL
- 飞书: `HMAC-SHA256(timestamp+"\n"+secret)` → Base64 → 放入 JSON body

**占位符**: 自定义模板（PUSH_TYPE_CUSTOM）支持 `{sender}` `{message}` `{timestamp}` 占位符替换。

---

### `String urlEncode(const String& str)`
标准 URL 编码（空格 → `+`, 非字母数字 → `%XX`）

---

### `String jsonEscape(const String& str)`
JSON 字符串转义：`"` → `\"`, `\` → `\\`, `\n` → `\\n`, `\r` → `\\r`, `\t` → `\\t`

---

### `String dingtalkSign(const String& secret, int64_t timestamp)`
HMAC-SHA256(timestamp + "\n" + secret, secret) → Base64 → URLEncode

---

### `int64_t getUtcMillis()`
通过 `gettimeofday()` 获取 UTC 毫秒级时间戳，失败则回退 `time(nullptr) * 1000`

---

## 模块: sms_process.cpp — 短信处理

### `void initConcatBuffer()`
将 `concatBuffer[MAX_CONCAT_MESSAGES]` 全部标记为未使用，清空所有分段。

---

### `int findOrCreateConcatSlot(int refNumber, const char* sender, int totalParts)`
**查找逻辑**:
1. 遍历缓冲区，找已用且 refNumber+sender 匹配的槽位 → 直接返回
2. 遍历缓冲区，找未使用槽位 → 初始化并返回
3. 无空闲槽位 → 覆盖最老的槽位（按 firstPartTime 比较）

---

### `String assembleConcatSms(int slot)`
按顺序拼接 `concatBuffer[slot].parts[0..totalParts-1]`，缺失分段标记 `[缺失分段N]`

---

### `void clearConcatSlot(int slot)`
将该槽位所有字段复位。

---

### `void checkConcatTimeout()`
遍历所有使用中的槽位，若 `millis() - firstPartTime >= 30000ms`，强制合并转发不完整消息，并清空槽位。

---

### `String readSerialLine(HardwareSerial& port)`
逐字节读取串口，遇 `\n` 返回行，`\r` 跳过，超长行保护（超过 SERIAL_BUFFER_SIZE 归零），无完整行返回空串。

**注意**: 使用 `static` 缓冲区，仅适合单线程调用。

---

### `bool isHexString(const String& str)`
检查字符串是否全为十六进制字符 `[0-9A-Fa-f]`。

---

### `bool isInNumberBlackList(const char* sender)`
**匹配逻辑**: 逐行读取 `config.numberBlackList`（换行符分隔），支持 `+86` 前缀的模糊匹配：
- `+8613800138000` 匹配黑名单中的 `13800138000`
- `13800138000` 匹配黑名单中的 `+8613800138000`

---

### `bool isAdmin(const char* sender)`
比较发送者与 `config.adminPhone`，忽略 `+86` 前缀差异。

---

### `void processAdminCommand(const char* sender, const char* text)`
**支持命令**:
| 命令格式 | 行为 |
|---|---|
| `SMS:号码:内容` | 调用 `sendSMS()` 代发短信，邮件通知结果 |
| `RESET` | 发送通知邮件 → `resetModule()` → `ESP.restart()` |

---

### `bool processSmsContent(const char* sender, const char* text, const char* timestamp)`

`timestamp` 对新短信为设备收到首个 PDU 分段时生成的 UTC ISO-8601 时间；NTP 不可用时回退为短信中心 SCTS。企业微信等面向用户的通知文本会转换为北京时间，API 字段仍保留原始时间。接收卡来源优先使用当前 Profile 名称与脱敏 ICCID 尾号；Profile 缓存尚未加载时使用 SIM ICCID 尾号写入本地收件箱。

**处理顺序**:
1. `isInNumberBlackList()` → 忽略
2. `isAdmin()` + 命令格式检测 → `processAdminCommand()` → 不再发普通通知
3. `smsStoreAdd()` — 持久化发送方、接收 Profile、设备接收时间与正文
4. `sendSMSToServer()` — 推送所有启用的通道
5. `sendEmailNotification()` — 邮件通知

---

### `void checkSerial1URC()`
**状态机**: `IDLE` ↔ `WAIT_PDU`

IDLE 状态检测 `+CMT:` 行 → 转入 WAIT_PDU。
WAIT_PDU 状态读取 PDU hex 数据 → `pdu.decodePDU()` 解析 → 根据 `concatInfo` 判断长短信/普通短信 → 恢复 IDLE。

---

## 模块: api_handlers.cpp — JSON API

### `void handleApiStatus()`
**用途**: HTTP 端点 `GET /api/status`，返回仪表盘使用的实时设备状态。蜂窝信号来自 SIM 管理器异步缓存，不在 HTTP 请求中同步执行 AT 指令。

**蜂窝信号字段**:

```json
{
  "modem": {
    "rsrp": -93,
    "rsrq": -12.0,
    "signal": {
      "known": true,
      "metric": "RSRP",
      "dbm": -93,
      "raw": 47,
      "rsrq": -12.0,
      "updatedAt": 60089,
      "ageMs": 3043
    }
  }
}
```

`rsrp` 与 `signal.dbm` 的单位为 dBm，`rsrq` 的单位为 dB；`raw` 是
`AT+CESQ` 的 RSRP 原始编码。信号未知、采样超过 45 秒或 SIM 不可用时，数值
字段返回 `null` 且 `known` 为 `false`。

**设备健康字段**:

```json
{
  "health": {
    "state": "healthy",
    "heapTotal": 286156,
    "heapFree": 158704,
    "heapMin": 152132,
    "heapLargest": 114676,
    "heapUsedPercent": 45,
    "fragmentationPercent": 28,
    "partitionLayoutCompatible": true,
    "otaPartitionSize": 1966080,
    "expectedOtaPartitionSize": 1966080,
    "storageReady": true,
    "storageTotal": 131072,
    "storageUsed": 49152,
    "storageUsedPercent": 38,
    "resetReason": "power_on"
  }
}
```

`heapMin` 是本次启动以来的最低可用堆，`heapLargest` 是当前最大连续可分配块。
`state` 由 `health_policy` 根据空闲余量、历史最低值、连续块、碎片率和 LittleFS
状态统一计算，取值为 `healthy`、`warning` 或 `critical`。
`partitionLayoutCompatible` 用备用应用分区的实际容量识别旧分区表。该值为
`false` 时，OTA 只能更新应用，不能创建 LittleFS，必须使用 USB 完整烧录分区表。

**推送健康字段**:

```json
{
  "push": {
    "enabled": 2,
    "lastOk": false,
    "lastAgoSec": 42,
    "failCount": 3,
    "lastHttpCode": 403,
    "lastTarget": "channel",
    "lastChannel": 1
  }
}
```

`enabled` 始终存在。其余字段在本次启动后第一次真实推送（任一 HTTP 通道或邮件，
包括 SMTP 已配置时的启动通知邮件、管理员命令回执邮件和 `POST /api/push/test`）之前不输出，
此时 `/api/status` 与旧版逐字节相同。
`lastOk` 是最近一次尝试的结果；`lastAgoSec` 为距该次尝试的秒数；`failCount`
为本次启动以来失败的累计次数（重启清零）；`lastHttpCode` 大于 0 为 HTTP 状态码，
小于 0 为 HTTPClient 错误码（如 -1 连接失败、-11 读超时），0 表示没有 HTTP
响应（邮件或本地校验失败）；`lastTarget` 为 `channel` 或 `email`；`lastChannel`
为通道下标（从 0 开始），邮件为 -1。未启用的通道、未配置完整的邮件不计入；
Wi-Fi 未连接时跳过的 HTTP 通道转发（`sendSMSToServer()`）也不计入。

## 模块: web_handlers.cpp — HTTP 处理

### `GET /api/push/preview`

需要管理员会话或 API 令牌。使用缓存的 SIM 与设备状态构建样例，返回
`{"ok":true,"sample":true,"custom":false,"template":"","title":"...","text":"...","defaultText":"...","maxTemplateBytes":1024,"maxRenderedBytes":4096,"vars":{...}}`，
不会发送通知或执行 AT 指令。发送方与正文使用样例值，`timestamp` 为当前时间的
ISO 8601 UTC 形式（与真实短信相同；时间未同步时为空），其余字段与真实通知使用同一个
`NotificationContext` 格式化。

- `template`：当前保存的通知正文格式（空字符串表示内置格式），编辑器以此作为基准判断是否有未保存修改。
- `text`：按当前保存的通知格式渲染的正文（未设置自定义格式时与 `defaultText` 相同）。
- `custom`：是否已保存自定义格式。
- `defaultText`：内置格式正文。
- `maxTemplateBytes` / `maxRenderedBytes`：模板与渲染结果的字节上限（`kMaxTextTemplateBytes` / `kMaxRenderedTextBytes`）。
- `vars`：`pushprotocol::templateFields` 的全部变量（`event`、`sender`、`message`、`timestamp`、
  `display_time`、`receiver`、`receiver_note`、`sim_info`、`profile`、`sim_type`、`carrier_info`、`carrier`、`plmn`、
  `iccid_tail`、`device_info`、`device`、`device_id`、`model`、`receive_status`、`notification`）
  的样例值，供页面在保存前本地预览（与 `pushprotocol::renderTextTemplate` 同一规则）。

### 自定义通知正文（`notifyTemplate`）

`GET /api/config` 返回 `notifyTemplate`（空字符串表示内置格式）。`POST /api/config` 携带
`notifyTemplate` 时：去掉 `\r`，只含 ASCII 空白（` \t\n\v\f\r`）视为空；超过 1024 字节返回
`400 {"ok":false,"error":"template_too_long"}`，且不修改任何配置。保存在 NVS key
`notifyTpl`，为空时删除该 key。

`saveConfig()` 检查每次 NVS 写入；任一写入失败（通常是 NVS 分区已满）时
`POST /api/config` 返回 `500 {"ok":false,"error":"storage_full","message":"...","reauth":...}`。
此时处理函数调用 `loadConfig()` 把全部配置从 NVS 重新读回 RAM，使运行中的配置与重启后一致
（写入不是原子的：失败前已写入的键和已删除的键生效，其余保持旧值）。`reauth` 按 NVS 中实际保存的
账号密码与请求前比较得出；为 `true` 时所有会话已失效。账号和密码可能只存下其中一个，`message`
会写明现在该用哪组账号密码登录（例如“账号已更新但新密码未保存，请用新账号和原密码登录”），
页面在登录框中原样显示。

`POST /api/wifi` 只写 WiFi 列表（`saveWifiConfig()`），其他设置的写入失败不会影响它。写入失败时
同样回读并返回 `500 storage_full`（“WiFi 列表可能只保存了一部分”）且不重启，页面随即重新读取
配置，显示设备上实际保存的列表。`clearAll` 只删除键，只有 NVS 无法打开时才失败，此时返回
`500 storage_error` 且什么都没有改变。

旧版固件的单网络键（`webWifiSsid` / `webWifiPass`）、单推送地址（`httpUrl` / `barkMode`）和按小时的
任务间隔（`task{i}interval`）在 `loadConfig()` 时迁移到新结构；新结构成功写入后这些旧键会被删除，
避免清空 WiFi 或删除通道 1 后旧值在下次加载时又被迁移回来。

`brandSub` 为空时显式保存空字符串（不会在重启后变回默认副标题）；`brandTitle`、任务名、通道名
为空时直接使用默认值（`SMS FWD`、`任务N`、`通道N`），与重启后读到的一致。

作为数据使用的字段超出字节上限时整体拒绝，不再静默截断（截断会留下残缺的 URL 或 JSON）：
返回 `400 {"ok":false,"error":"input_too_long","field":"push0body","message":"推送通道 1 的自定义请求体超过 768 字节，请缩短后重试"}`，
且不修改任何配置。上限（UTF-8 字节）：`webUser` 64、`webPass` 128、`adminPhone` 32、`manualPhone` 32、
`numberBlackList` 512、`apiToken` 64、`smtpServer` / `smtpUser` / `smtpSendTo` 128、`smtpPass` 192、
`task{i}param` 256、`task{i}hdrs` 384、`task{i}tbody` 512、`push{i}url` 512、`push{i}k1` / `k2` 256、
`push{i}body` 768。只用于显示的名称（`brandTitle` 24、`brandSub` 40、`task{i}name` 24、
`push{i}name` 48）仍按 UTF-8 字符边界截断。网页在提交前按字节检查同样的上限。

`manualPhone`（本机号码）去掉空格和 `-` 后只能是数字和开头的 `+`，共 3–24 位，否则返回
`400 {"ok":false,"error":"invalid_phone","field":"manualPhone",...}`。号码绑定保存时插着的卡的 ICCID 尾号
（读不到 ICCID 时对任何卡有效）；`GET /api/config` 只在它属于当前卡时回显。网页同时提交 `manualPhoneShown`（表单载入时显示的值），
只有 `manualPhone` 与它不同时才保存并重新绑定；不带 `manualPhoneShown` 的客户端则与当前回显值比较。
`GET /api/status` 的 `sim.phoneNumber` 是要显示的本机号码：卡内号码（`AT+CNUM`）优先，卡内没有时才用手动号码；
`sim.phoneSource` 为 `sim`、`manual` 或空。`sim.cpin` 是模组最近一次回答 `AT+CPIN?` 的结论行（如 `+CME ERROR: 10`），用于排查无法识别 SIM 卡。

渲染规则（`renderTextTemplate`）：逐行替换已知变量；一行含至少一个已知变量且这些变量全为空时整行省略；
未知 `{xxx}` 原样保留；变量值中的 `{...}` 不再替换；最终输出超过 4096 字节（`kMaxRenderedTextBytes`）
或只含 ASCII 空白时回退内置格式。标题不变。Bark、Telegram、钉钉、飞书、企业微信、PushPlus、
Server酱、Gotify 与邮件使用这段正文。企业微信单条上限 2048 字节：自定义格式生效时整段正文按
字节拆分，多段时加 `分段 i/n` 前缀（接收信息只在模板写到的位置出现）；内置格式或自定义格式回退时，
每段都带完整接收信息再接 `分段 i/n` 与该段正文。
标准 POST JSON 与 GET 通道仍发送独立字段，不使用这段正文。
自定义 JSON 模板（`push{i}body`）不受影响，可用 `{notification}` 引用最终正文；在通知正文格式内，
`{notification}` 为内置格式全文（不会递归引用自身）。`{sim_info}`、`{carrier_info}`、`{device_info}`
与内置格式的“接收卡 / 运营商 / 设备”行使用同一组拼接函数，因此发送方、卡内号码、时间与短信正文
都非空时，编辑器的起始模板与内置格式逐字一致（内置格式缺值时写“SIM 未提供”“时间未知”等占位，
起始模板则省略该行；正文为空时起始模板末尾少一个换行）。

### 通知 Webhook 的接收信息

POST JSON 保留 `sender`、`message`、`timestamp`，添加 `receiver`、
`receiverVerified`（固定为 `false`，号码未经业务验证）、`receiverSource`（`sim` 为卡内号码，`manual` 为手动填写，空为未知）、`profile`、
`simType`、`carrier`、`plmn`、`iccidTail`、`device`、`deviceId`、`model`、
`displayTime`、`complete` 和 `test`。未读取的字符串字段为空。时间原值继续
用于机器处理，`displayTime` 用于北京时间展示。GET 会附加同名接收卡与设备字符串参数。

完整通道编辑表单使用 `pushCount` 加 `pushReplace=1` 提交快照，空字段会清除
对应值；未携带 `pushReplace` 的旧客户端继续使用部分字段更新语义。删除中间
通道后，界面会将字段名与密钥一起重新编号，防止遗留另一个通道的配置。

`POST /api/push/test` 在 SMTP 连接/认证/发送失败、HTTP 请求失败或企业微信拒收时返回
502，而不是报告发送成功。通知响应体的最大读取量为 4096 字节；自定义 JSON
模板展开的最大长度为 16 KB，超限会停止发送并记录日志。

### 日志系统 API

### `void logCapture(const String& msg)`
### `void logCapture(const char* msg)`
**用途**: 输出日志，但不换行。内容追加到行缓冲区 `_logLine`，不会立即写入环形缓冲区。同时输出到 `Serial`。

**使用场景**: 与 `logCaptureLn()` 配合，构建一行完整日志：
```cpp
logCapture("目标号码: ");
logCaptureLn(String(phoneNumber));
// 环形缓冲区中只有一行: "目标号码: 13800138000"
```

---

### `void logCaptureLn(const String& msg)`
### `void logCaptureLn(const char* msg)`
**用途**: 输出日志并换行。将 `_logLine` + msg 提交到环形缓冲区，然后清空行缓冲区。同时输出到 `Serial.println`。

**注意**: 环形缓冲区每调用一次 `logCaptureLn` 即可产生一行日志，因此 `logCapture()` 和 `logCaptureLn()` 的日志会在环形缓冲区中合并为同一行。每行最多保留 320 字节，超出部分截断，避免异常模组输出持续扩大动态内存。

---

### `void logCaptureF(const char* fmt, ...)`
**用途**: 格式化日志输出（类似 `printf`）。支持 `%d`/`%s`/`%f` 等格式。如果格式化字符串以 `\n` 结尾，自动提交整行到缓冲区。

---

### `void handleLog()`
**用途**: HTTP 端点 `GET /log`，返回环形缓冲区中所有日志行。

**返回格式**: `application/json`
```json
["行1", "行2", "行3", ...]
```
**鉴权**: 需要有效管理会话。最多返回 80 行（环形缓冲区容量）。

---

### `bool checkAuth()`
直接调用 `authRequire()`：请求头 `Authorization: Bearer <令牌>` 须为 `/api/login` 签发的会话令牌（32 位十六进制，绑定登录时的客户端 IP，空闲 30 分钟或累计 8 小时失效），或长度不少于 16 的 `config.apiToken`；否则返回 401 `{"ok":false,"error":"unauthorized"}`。

---

### `void handleRoot()`
返回 SPA 管理页：发送 `tools/webui/build.py` 从 `web/` 生成的静态 gzip 数组（`code/web_ui_gen.cpp`），带 `ETag`，未变化时回 `304`。运行时不做任何模板替换，页面里不含设备数据，所有数据由页面经 `/api/*` 登录后读取，因此无需鉴权。`/`、`/tools`、`/sms` 的 GET 与 HEAD 都由它处理。细节见 [module_details.md](module_details.md) 的「web/ 与 web_ui_gen.h / web_ui_gen.cpp — 管理页」。

---

### `void handleSave()`
解析 POST 表单 → 写入 `config` → `saveConfig()` → 重新校验 → 发送通知邮件 → 返回成功页面（3 秒跳转）。

---

### `void handleQuery()`
根据 `?type=` 参数执行不同查询：

| type | AT 指令 | 返回内容 |
|---|---|---|
| `ati` | `ATI` | 制造商/型号/固件版本 |
| `signal` | `AT+CESQ` | RSRP/RSRQ 信号强度 |
| `siminfo` | `AT+CIMI` `AT+ICCID` `AT+CNUM` | IMSI/ICCID/本机号码 |
| `network` | `AT+CEREG?` `AT+COPS?` `AT+CGACT?` `AT+CGDCONT?` | 注册/运营商/数据/APN |
| `wifi` | (WiFi 对象) | SSID/RSSI/IP/网关/DNS/MAC/BSSID/信道 |

---

### `void handleFlightMode()`
根据 `?action=` 控制飞行模式：

| action | AT 指令 | 说明 |
|---|---|---|
| `query` | `AT+CFUN?` | 查询当前 CFUN 值 |
| `toggle` | 查询 + `AT+CFUN=1/4` | 1↔4 切换 |
| `on` | `AT+CFUN=4` | 强制开启 |
| `off` | `AT+CFUN=1` | 强制关闭 |

---

### `void handleATCommand()`
通过 `?cmd=` 透传 AT 指令到 `sendATCommand()`，返回 JSON `{success, message}`。

---

### `void handleSendSms()`
解析 POST 表单 phone/content → 调用 `sendSMS()` → 返回 HTML 结果页（3 秒跳转）。

---

### `void handlePing()`
**流程**:
1. `AT+CGACT=1,1` 激活数据连接
2. `AT+MPING="8.8.8.8",30,1` ping 一次（30 秒超时）
3. 解析 `+MPING:` URC 响应，提取 IP/延迟/TTL
4. `AT+CGACT=0,1` 关闭数据连接
5. 返回 JSON `{success, message}`

**注意**: 整个操作最长约 35 秒。
