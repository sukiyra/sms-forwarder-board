# 模块详解 — 逐文件源码指南

---

## code.ino — 主入口

**文件**: `code/code.ino` (约 105 行)
**角色**: Arduino 工程入口点，仅包含 `setup()` 和 `loop()`。

### setup() 初始化顺序

```
1. GPIO 初始化
   ├── pinMode(LED_BUILTIN, OUTPUT); digitalWrite(HIGH)   // LED 灭
   └── (MODEM_EN_PIN 在 modemPowerCycle 内设置)

2. 串口初始化
   ├── Serial.begin(115200); delay(1500)                   // USB CDC 稳定
   └── Serial1.begin(115200, SERIAL_8N1, RXD, TXD)        // 模组 UART

3. 模组上电
   ├── Serial1.read() 清噪声
   ├── modemPowerCycle()                                     // EN 引脚时序
   └── Serial1.read() 清启动噪声

4. 数据加载
   ├── initConcatBuffer()                                    // 长短信缓存清零
   ├── loadConfig()                                          // NVS → config
   └── configValid = isConfigValid()                        // 校验

5. 模组初始化 (AT 指令序列，每步失败重试+LED闪烁)
   ├── sendATandWaitOK("AT", 1000)                          // 握手
   ├── sendATandWaitOK("AT+CGACT=0,1", 5000)               // 禁数据(省流量)
   ├── sendATCommand("AT+ICCID", 2000)                      // 仅缓存接收卡尾号
   ├── sendATandWaitOK("AT+CNMI=2,2,0,0,0", 1000)          // 短信URC上报
   ├── sendATandWaitOK("AT+CMGF=0", 1000)                   // PDU模式
   └── waitCEREG()                                           // 等网络注册

6. WiFi 连接
   ├── WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN)             // 扫描全部信道
   └── WiFi.begin(SSID, PASS, 0, nullptr, true)              // 支持隐藏SSID

7. NTP 时间同步
   ├── configTime(0, 0, "ntp.ntsc.ac.cn", ...)              // UTC时区
   └── 等待 time() > 100000 (最多10秒)

8. HTTP 服务器
   ├── server.on("/", handleRoot)
   ├── server.on("/save", HTTP_POST, handleSave)
   ├── server.on("/tools", handleRoot)                       # 兼容旧链接
   ├── server.on("/sms", handleRoot)                         # 兼容旧链接
   ├── server.on("/sendsms", HTTP_POST, handleSendSms)
   ├── server.on("/ping", HTTP_POST, handlePing)
   ├── server.on("/query", handleQuery)
   ├── server.on("/flight", handleFlightMode)
   ├── server.on("/at", handleATCommand)
   ├── server.on("/log", handleLog)                          # 系统日志 JSON
   └── server.begin()

9. 启动通知
   └── if(configValid) sendEmailNotification("短信转发器已启动", ...)
```

### loop() 执行顺序（每帧执行）

```cpp
server.handleClient();        // 1. 处理HTTP请求
if(!configValid) { ... }      // 2. 配置无效时每秒打印IP
checkConcatTimeout();          // 3. 长短信超时合并转发
if(Serial.available())        // 4. USB->模组透传(单字节)
    Serial1.write(Serial.read());
checkSerial1URC();             // 5. 检查模组URC(短信上报)
```

### 修改指南

- **新增 HTTP 路由**: 在 `web_handlers.h/.cpp` 添加处理函数，然后在 `setup()` 中 `server.on("/path", handler)`
- **调整初始化顺序**: 直接修改 `setup()` 中的代码顺序即可，注意模组初始化必须在 WiFi 之前
- **禁用某功能**: 注释掉对应的 `server.on()` 行即可

---

## config_types.h — 类型定义

**依赖**: 仅 `<Arduino.h>`
**被依赖**: 所有其他模块

### PushType 枚举 (0-11)

表示推送目标平台。值 0 为"未启用"，1-11 对应 11 种推送方式（最后一个是 `PUSH_TYPE_WECOM = 11`）。

**添加新推送类型**:
1. 在 `PushType` 枚举末尾添加新值（如 `PUSH_TYPE_NEW = 12`）
2. 在 `isPushChannelValid()` 添加对应的必填字段校验
3. 在 `push.cpp` 的 `sendToChannelAttempt()` 添加 `case PUSH_TYPE_NEW:` 实现（公开的 `sendToChannel()` 只负责调用它并记录推送结果）
4. 把 `api_handlers.cpp` 保存推送配置时 `constrain(…type…, 0, 11)` 的上限改成新值，否则新类型会被截成 11
5. 在 `web/js/legacy/00-core.js` 的 `PUSH_TYPES`（类型名）和 `PUSH_META`（字段标签、占位符与类型提示）中各添加一项
6. 在 `web/js/legacy/09-push.js` 的 `configureChannelFields()` 里，把新类型号加进 `url`、`k1`、`k2`、`body` 对应的必填类型列表（如 `[1,2,3,4,7,8,9,11]`）；否则页面不会要求填写新类型的必填字段，空字段也能保存，之后通道静默不转发
7. 运行 `py -3 tools/webui/build.py`，把 `web/` 和生成物一起提交

### PushChannel 结构体

通用推送通道配置。字段含义:
- `enabled` — 开关
- `type` — PushType 枚举值
- `name` — WebUI 中显示的名称
- `url` — Webhook URL（GET 类型则为目标 URL）
- `key1` — 通用参数 1（token/secret/chat_id 等）
- `key2` — 通用参数 2（channel/bot_token 等）
- `customBody` — 自定义模板的 HTTP body

### Config 结构体

所有可持久化配置的容器，通过 `saveConfig()/loadConfig()` 与 NVS 同步。

### 常量

| 常量 | 值 | 说明 |
|---|---|---|
| `MAX_PUSH_CHANNELS` | 5 | 推送通道数量上限 |
| `MAX_CONCAT_PARTS` | 10 | 长短信最大分段数 |
| `CONCAT_TIMEOUT_MS` | 30000 | 长短信等待超时(ms) |
| `MAX_CONCAT_MESSAGES` | 5 | 同时缓存的长短信组数 |
| `DEFAULT_WEB_USER` | `"admin"` | 默认 Web 账号 |
| `DEFAULT_WEB_PASS` | `"admin123"` | 默认 Web 密码 |

---

## globals.h / globals.cpp — 全局变量

### 全局变量清单

| 变量 | 类型 | 初始化 | 用途 |
|---|---|---|---|
| `config` | `Config` | 默认构造 | 系统全部配置（运行时+持久化） |
| `preferences` | `Preferences` | 默认构造 | NVS 存储接口 |
| `pdu` | `PDU` | `PDU(4096)` | PDU 编解码器（4KB 缓冲区） |
| `ssl_client` | `WiFiClientSecure` | 默认构造 | TLS 客户端（SMTP/HTTPS） |
| `smtp` | `SMTPClient` | `SMTPClient(ssl_client)` | SMTP 邮件客户端 |
| `server` | `WebServer` | `WebServer(80)` | HTTP 服务器（端口 80） |
| `configValid` | `bool` | `false` | 配置是否有效标志 |
| `timeSynced` | `bool` | `false` | NTP 是否已同步 |
| `lastPrintTime` | `unsigned long` | `0` | 上次打印 IP 的 millis |
| `concatBuffer` | `ConcatSms[5]` | 默认构造 | 长短信合并缓存 |

### 功能说明

- **添加新的全局变量**: 在 `globals.h` 添加 `extern` 声明，在 `globals.cpp` 添加定义
- **添加新的库依赖**: 在 `globals.h` 添加 `#include`，所有模块自动获得该依赖

---

## config.h / config.cpp — 配置管理

### NVS 存储结构

```
Namespace: "sms_config"
├── smtpServer  (String)
├── smtpPort    (Int, 默认 465)
├── smtpUser    (String)
├── smtpPass    (String)
├── smtpSendTo  (String)
├── adminPhone  (String)
├── manualPhone (String, "<ICCID 尾号>|<本机号码>"，未填写时无此 key)
├── webUser     (String, 默认 "admin")
├── webPass     (String, 默认 "admin123")
├── numBlkList  (String, 换行分隔)
├── push0en     (Bool)
├── push0type   (UChar)
├── push0url    (String)
├── push0name   (String)
├── push0k1     (String)
├── push0k2     (String)
├── push0body   (String)
├── push1en ... (同上 × 4)
└── ...
```

### 兼容迁移机制

`loadConfig()` 末尾检查旧 key `httpUrl` 和 `barkMode`，若存在则自动迁移到 `pushChannels[0]`。这是旧版单通道配置 → 新版多通道配置的迁移路径。

### 修改指南

- **添加新配置项**: 在 `Config` 结构体加字段 → `loadConfig()` 加读取（设默认值） → `saveConfig()` 加写入 → `handleSave()` 加表单解析
- **修改校验逻辑**: 编辑 `isPushChannelValid()` 和 `isConfigValid()`

---

## modem.h / modem.cpp — 模组控制

### 串口通信模型

```
ESP32-C3                   4G 模组
  Serial1 (UART) ──────────── AT 端口
  GPIO 5     ──────────── EN 引脚
```

### AT 指令函数对比

| 函数 | 返回类型 | 延时处理 | 适用场景 |
|---|---|---|---|
| `sendATCommand()` | String (完整响应) | 收到 OK/ERROR 后 `delay(50)` | 需要解析响应内容 |
| `sendATandWaitOK()` | bool | 无额外 delay | 快速幂等检查 |

### 模组电源控制

```
modemPowerCycle():
  EN=HIGH (默认)  模组运行
      ↓
  EN=LOW (1200ms) 模组断电
      ↓
  EN=HIGH (6000ms) 模组上电启动
```

6000ms 是关键时间，太短模组初始化未完成会导致 AT 无响应。

### sendSMS() 时序图

```
ESP32                         模组
  │                            │
  ├─ AT+CMGS=<len>\r\n ──────►│
  │                            │
  │◄───────────────────── >  │  (提示符)
  │                            │
  ├─ PDU hex data + 0x1A ────►│
  │                            │
  │◄──────────────── +CMGS:   │  (成功响应)
  │◄──────────────── OK       │
```

### 修改指南

- **更换模组型号**: 修改 `modemPowerCycle()` 的时序参数，调整 AT 指令序列
- **添加新 AT 功能**: 实现新函数，使用 `sendATCommand()` 或直接操作 `Serial1`
- **调波特率**: 修改 `Serial1.begin()` 参数 + 模组 AT 配置

---

## push.h / push.cpp — 推送服务

### 推送通道执行流程

```
sendSMSToServer(sender, message, timestamp)
  │
  ├─ 检查 WiFi 连接
  ├─ 检查是否有启用的有效通道
  │
  └─ for each valid channel:
       └─ sendToChannel(channel, sender, message, timestamp)
            │
            ├─ jsonEscape() 转义 sender/message/timestamp
            │
            └─ switch(channel.type):
                 ├─ POST_JSON  → POST {sender, message, timestamp}
                 ├─ BARK       → POST {title, body}
                 ├─ GET        → GET ?sender=&message=&timestamp=
                 ├─ DINGTALK   → POST {msgtype:"text", text:{content:"..."}}
                 │               ├─ 有secret → dingtalkSign() 追加URL参数
                 ├─ PUSHPLUS   → POST {token, title, content, channel}
                 │               └─ 默认URL: http://www.pushplus.plus/send
                 ├─ SERVERCHAN → POST title=&desp= (form-urlencoded)
                 │               └─ 默认URL: https://sctapi.ftqq.com/{key1}.send
                 ├─ CUSTOM     → POST (使用 customBody 模板替换)
                 ├─ FEISHU     → POST {timestamp?, sign?, msg_type, content}
                 │               └─ 有secret → HMAC-SHA256签名
                 ├─ GOTIFY     → POST {title, message, priority}
                 │               └─ URL: {url}/message?token={key1}
                 └─ TELEGRAM   → POST {chat_id, text}
                     └─ 默认URL: https://api.telegram.org/bot{key2}/sendMessage
```

### HMAC 签名实现

钉钉和飞书都使用 `mbedtls_md` 库（ESP32 内置）:
```cpp
mbedtls_md_context_t ctx;
mbedtls_md_init(&ctx);
mbedtls_md_setup(&ctx, MBEDTLS_MD_SHA256, 1);
mbedtls_md_hmac_starts(&ctx, key, keyLen);
mbedtls_md_hmac_update(&ctx, data, dataLen);
mbedtls_md_hmac_finish(&ctx, hmacResult);
mbedtls_md_free(&ctx);
// hmacResult → base64::encode() → urlEncode()
```

### 邮件发送

使用 ReadyMail 库的 SMTP 客户端:
```cpp
smtp.connect(server, port, callback);
smtp.authenticate(user, pass, readymail_auth_password);
SMTPMessage msg;
msg.headers.add(rfc822_from, from);
msg.headers.add(rfc822_to, to);
msg.headers.add(rfc822_subject, subject);
msg.text.body(body);
msg.timestamp = time(nullptr);
smtp.send(msg);
```

### 修改指南

- **添加新推送通道**: 按上文 `PushType` 枚举一节的"添加新推送类型"步骤做（枚举 → `isPushChannelValid()` 校验 → `sendToChannelAttempt()` case → 保存时的类型上限 → Web UI 的类型表和必填列表 → 重新构建）
- **修改钉钉/飞书签名逻辑**: 编辑 `dingtalkSign()` 或 `sendToChannelAttempt()` 中 FEISHU case
- **更换 SMTP 库**: 只需修改 `sendEmailAttempt()` 函数（`sendEmailNotification()` 负责配置检查和记录推送结果）

---

## sms_process.h / sms_process.cpp — 短信处理

### 长短信合并状态机

```
┌─────────────────────────────────────────────────────┐
│                  concatBuffer[0..4]                  │
│  ┌─────────┐  ┌─────────┐      ┌─────────┐         │
│  │ Slot 0  │  │ Slot 1  │ ...  │ Slot 4  │         │
│  │ inUse   │  │ inUse   │      │ inUse   │         │
│  │ refNum  │  │ refNum  │      │ refNum  │         │
│  │ total   │  │ total   │      │ total   │         │
│  │ recv'd  │  │ recv'd  │      │ recv'd  │         │
│  │ time    │  │ time    │      │ time    │         │
│  │ parts[] │  │ parts[] │      │ parts[] │         │
│  └─────────┘  └─────────┘      └─────────┘         │
└─────────────────────────────────────────────────────┘
```

### PDU 解析流程

```
checkSerial1URC() 循环:
  ┌─ IDLE 状态 ──────────────────────────────────────┐
  │  逐行读取 Serial1                                 │
  │  检测 "+CMT:" → 转入 WAIT_PDU                    │
  └──────────────────────────────────────────────────┘
                       │
  ┌─ WAIT_PDU 状态 ──────────────────────────────────┐
  │  读取下一行                                       │
  │  isHexString()?                                   │
  │    ├─ 是 → pdu.decodePDU(line)                   │
  │    │       ├─ 失败 → 打印错误, 回 IDLE            │
  │    │       └─ 成功 → 提取 sender/text/timestamp   │
  │    │                → 检查 concatInfo              │
  │    │                  ├─ 长短信 → 缓存分段         │
  │    │                  │   └─ 收齐? → 合并→process │
  │    │                  └─ 普通短信 → process        │
  │    └─ 否 → 回 IDLE                               │
  └──────────────────────────────────────────────────┘
```

### 黑名单匹配算法

```
原始发送者号码: "+8613800138000"
  │
  ├─ 提取纯号码: "13800138000" (去+86)
  │
  └─ 逐行对比黑名单:
       黑名单行 "13800138000" → 匹配 ✓
       黑名单行 "13900139000" → 不匹配
       黑名单行 "+8613800138000" → 匹配 ✓ (用原始号码对比)
```

### 管理员命令解析

```
短信内容: "SMS:13800138000:你好世界"
  │
  ├─ 第一个 ':'  → "SMS"
  ├─ 第二个 ':'  → "13800138000"  (目标号码)
  └─ 剩余内容    → "你好世界"      (短信内容)
  │
  └─ sendSMS("13800138000", "你好世界")

短信内容: "RESET"
  └─ resetModule() + ESP.restart()
```

### 修改指南

- **调整长短信超时**: 修改 `CONCAT_TIMEOUT_MS` 宏（config_types.h）
- **修改黑名单匹配逻辑**: 编辑 `isInNumberBlackList()`
- **添加新管理员命令**: 在 `processAdminCommand()` 中添加 `else if` 分支
- **更换短信库**: 修改 `checkSerial1URC()` 中的 `pdu.decodePDU()` 调用

---

## web_handlers.h / web_handlers.cpp — HTTP 处理 + 日志系统

### 路由表

| 方法 | 路径 | 处理函数 | Auth | 说明 |
|---|---|---|---|---|
| GET / HEAD | `/` | `handleRoot()` | — | SPA 管理页（静态 gzip + ETag，登录在页面内经 `/api/login` 完成，见下文「管理页」） |
| GET / HEAD | `/tools` | `handleRoot()` | — | 旧链接兼容，返回同一 SPA 页面 |
| GET / HEAD | `/sms` | `handleRoot()` | — | 旧链接兼容，返回同一 SPA 页面 |
| POST | `/sendsms` | `handleApiSmsSend()` | ✓ | 旧接口，等同 `/api/sms/send` |
| POST | `/ping` | `handlePing()` | ✓ + CSRF | Ping 测试 |
| 任意 | `/query` | `handleQuery()` | ✓ | 模组/WiFi 信息查询 |
| POST | `/at` | `handleATCommand()` | ✓ + CSRF | AT 指令调试 |
| GET | `/log` | `handleLog()` | ✓ | 系统日志（JSON 数组） |
| 任意 | `/modem` | `handleModem()` | ✓ + CSRF | 模组重启、复位等维护操作 |
| POST | `/wifi` | `handleWifi()` | ✓ + CSRF | 重启 WiFi；热点模式下不关热点，改为立即后台重试已保存网络 |

`/api/*` 接口见 `api_handlers.cpp` 与 [api_reference.md](api_reference.md)。

### 日志环形缓冲区

```
容量: LOG_BUF_SIZE = 80 行，每行最多 320 字节
结构: String logBuffer[80] + 有界行缓冲 _logLine
写入:
  logCapture(msg)      → Serial.print() + 追加到 _logLine
  logCaptureLn(msg)    → Serial.println() + 提交 _logLine 到环形缓冲区
  logCaptureF(fmt,...) → Serial.print() + 追加到 _logLine (fmt 以 \n 结尾时自动提交)
读取:
  handlerLog()         → JSON ["行1","行2",...] (按插入顺序)
```

**行缓冲设计目的**: 避免 `logCapture("A:"); logCaptureLn(B);` 在环形缓冲区中产生两个独立条目。实际只产生一行 `"A: B"`。长度上限用于阻止连续异常输出造成动态内存持续增长。

### 响应格式

| 端点 | Content-Type | 返回格式 |
|---|---|---|
| `/` `/tools` `/sms` | `text/html`（gzip） | 静态 SPA 页面，不含任何设备数据；数据都由页面经 `/api/*` 读取 |
| `/query` `/at` `/ping` `/modem` `/wifi` | `application/json` | `{"success":bool, "message":"..."}` |
| `/log` | `application/json` | `["行1", "行2", ...]` |

### 修改指南

- **添加新页面**: 在 `web_handlers.cpp` 添加处理函数 → `setup()` 注册路由
- **修改页面样式**: 编辑 `web/` 下的源码，再运行 `py -3 tools/webui/build.py`（见下节）
- **添加查询类型**: 在 `handleQuery()` 的 if-else 链中添加新 type

---

## web/ 与 web_ui_gen.h / web_ui_gen.cpp — 管理页

### 内容说明

**单页应用 (SPA)**：管理台是一个完整的 HTML 页面（内联 CSS 与 JS，不依赖任何外网资源，热点模式下也能离线打开）。

| 位置 | 作用 |
|---|---|
| `web/manifest.json` | 构建清单：页面外壳（`template`）、CSS 与 JS 的拼接顺序（`css`、`legacyJs`）、模板变量（`AUTHOR_NAME`、`AUTHOR_URL`）、gzip 体积预算 |
| `web/index.html` | 页面外壳。`<!--#include views/…html-->` 插入 HTML 片段，`<!--#css-->`、`<!--#js-->` 按清单顺序插入样式和脚本；外壳和片段里的 `{{AUTHOR_URL}}` 这类占位符在构建时替换（CSS、JS 原样插入） |
| `web/views/legacy/*.html` | 各区块的 HTML：图标、登录、侧栏、顶栏、仪表盘、短信、SIM、推送、任务、诊断、设置、配网向导、移动端导航、对话框 |
| `web/css/legacy/00–08-*.css` | 样式，按原来的 9 段（基础样式加 8 段覆盖层）切开，顺序不能乱：后面的段覆盖前面的 |
| `web/js/legacy/00–15-*.js` | 脚本，按原页面顺序切成连续的 16 段（基础工具、任务、SIM 标签、Wi‑Fi、认证与导航、状态、短信、SIM、选网、推送、设置与 OTA、诊断、设备操作、诊断查询、对话框、表单与启动）。构建时按顺序拼回**同一个** `(function(){'use strict'; … })()`，所以它们共用一个作用域，函数和变量可以跨文件互相引用，和拆分前完全一样 |
| `tools/webui/build.py` | 唯一构建器，只用 Python 标准库；Windows 上 `py -3 tools\webui\build.py` 即可 |
| `code/web_ui_gen.h/.cpp` | 生成物（入库）：`WEB_UI_GZ[]` gzip 字节数组、`WEB_UI_GZ_LEN`、`WEB_UI_ETAG`。首行记录未压缩页面的 SHA-256 |
| `tools/ui-preview/index.html` | 生成物（入库）：内联模拟 API 的本地预览，双击即可打开 |

**跨区块的代码**：拆分只按原页面顺序切段、不挪动代码，所以下面这些代码不在"看名字该在"的文件里。按页面删除旧文件之前，先把它们迁走：
- `12-device-actions.js`：顶栏重启 `#tbReboot`，以及设置页的保存 / 清空 Wi‑Fi（`#saveWifiBtn`、`#clearWifiBtn`）和重启（`#rebootBtn`）。
- `04-auth-nav.js`：全局提示 `toast()`（几乎每个文件都在用）；SMTP 密码显示切换（调用 `09-push.js` 的 `wireSecretToggle`）。
- `05-status.js`：SIM 状态模型（`SIM_META`、`normalizeSimState`、`simCanManage`、`acceptSimState` 等），`07-sim.js`、`08-operator.js` 大量依赖。
- `10-settings-ota.js`：推送页的 `#pushForm`、`#emailForm`、`#testEmailBtn`、`#addChannelBtn` 的事件绑定。
- `15-forms-boot.js`：`markDirty`、推送页的 `#resetPushBtn` 与预览，以及文件末尾启动整个页面的 `checkSession()`。

**发送方式**（`web_handlers.cpp` 的 `handleRoot`，`/`、`/tools`、`/sms` 共用，GET 与 HEAD 都注册）：
- `Content-Encoding: gzip` + 带长度的 `send_P`：数组在映射 flash 的 `.rodata`，直接写 socket，不在堆上复制整页；gzip 数据含 `0x00`，必须带长度。
- `ETag` 取页面内容哈希，`Cache-Control: no-cache`：浏览器每次打开或刷新时向设备确认一次，未变化时只回 `304`（`Content-Length` 与 200 一致，符合 RFC 9110 §8.6）。OTA 后哈希变化，重新打开或刷新即拿到新页面；升级前已打开的标签页需要手动刷新。
- `Accept-Encoding` 按 RFC 9110 解析（不区分大小写，支持 `q` 值和 `*`）。明确不接受 gzip 的客户端（如 wget 默认、ESP32 `HTTPClient`）收到 `200` 加一段 `text/plain` 说明，不会收到二进制；`Accept-Encoding` 缺失时仍发 gzip（避免请求头未采集导致管理台整体不可用）。
- 命令行查看页面请用 `curl --compressed` 或 `wget --compression=auto`；脚本做存活检测建议用无需登录的 `GET /api/brand`。
- 需要采集的请求头在 `auth.cpp` 的 `authBegin()` 里登记：`Authorization`、`Accept-Encoding`、`If-None-Match`。

### 修改指南

1. 编辑 `web/` 下的源码。新增的 `.css`、`.js` 要写进 `web/manifest.json`，新增的 HTML 片段要在 `web/index.html` 里 include（只有 `index.html` 能写 `<!--#…-->` 指令，片段里不能）；`web/` 下任何没被用到的 `.css`、`.js`、`.html` 都会让构建失败，避免漏掉。文件末尾有没有换行不影响页面。
   - `legacyJs` 各文件之间只用换行拼接，所以文件开头（跳过空白和注释后）不能是 `(`、`[`、`` ` ``、`+`、`-`、`/`，否则会接到上一个文件的最后一条语句上（`13-diagnostics-query.js` 末尾就没有分号）；确实需要时写成 `;(…`，构建会检查。
   - `index.html` 和 HTML 片段里的 `<!--` 注释必须闭合，而且不能嵌套：HTML 注释一直延续到下一个 `-->`，没闭合的 `<!--` 会把后面的内容（可能连同脚本）整段注释掉。所以也不能用注释"注释掉"一条 `<!--#…-->` 指令；要停用某个片段，就删掉那条 include，并把片段文件删掉或移出 `web/`。构建会检查并报出行号。
2. 运行 `py -3 tools/webui/build.py`：页面有变化时重写 `code/web_ui_gen.cpp`，并刷新 `tools/ui-preview/index.html`。
3. 把 `web/` 和两个生成物一起提交。CI 与 `factory/build_firmware.ps1` 会运行 `build.py --check`：重算未压缩页面的哈希、把已提交的数组解压后逐字节比对、确认生成文件与 build.py 的输出逐字一致（ETag、长度、格式）、检查离线约束与体积预算，任何一项不符即失败。
4. 不要手改 `code/web_ui_gen.*`。不同机器的 zlib 实现不同（如 Windows Python 的 zlib-ng 与 Linux 的系统 zlib），压缩字节会不同，所以新鲜度只按未压缩页面的哈希判断；页面没变时 `build.py` 不会重写生成文件。

其他命令：`--check`（只校验）、`--out DIR`（输出未压缩的 `index.html` 与 `app.js`，供 CI 的 `node --check` 和 `acorn --ecma2017` 做语法检查；它们报的行列号指 `app.js`，本地用 `--out` 生成后对照即可找到对应源文件）、`--preview`（只重建预览）、`--report`（逐个源文件的体积明细）、`--force`（强制重写）。

脚本语法基线是 ES2017（兼容较老的 iOS Safari、安卓 WebView 和微信内置浏览器），不要使用 `?.`、`??`、对象展开 `{...x}`、`catch {}` 省略参数等更新的语法，CI 会拦下。

---
