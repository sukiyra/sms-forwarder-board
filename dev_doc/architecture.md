# 系统架构

## 模块依赖关系

```
                    ┌─────────────────────┐
                    │    config_types.h    │  (枚举/结构体/常量，无依赖)
                    └─────────┬───────────┘
                              │
                    ┌─────────▼───────────┐
                    │     globals.h       │  (全局变量声明 + 公共头文件)
                    │     globals.cpp     │  (全局变量定义)
                    └─────────┬───────────┘
                              │
        ┌─────────┬───────────┼───────────┬───────────┐
        │         │           │           │           │
   ┌────▼───┐ ┌───▼────┐ ┌───▼────┐ ┌───▼────┐ ┌───▼────┐
   │config  │ │ modem  │ │ push   │ │sms_prc │ │web_hdl │
   │.h/.cpp │ │.h/.cpp │ │.h/.cpp │ │.h/.cpp │ │.h/.cpp │
   └────────┘ └───┬──┬─┘ └───┬─┬──┘ └───┬────┘ └───┬────┘
                  │  │       │ │        │          │
                  │  └───────┼─┼────────┘    ┌─────┘
                  │          │ └─────────────┘
                  │    ┌─────▼──────┐    ┌───▼────┐
                  │    │sms_process │    │web_ui_*│
                  │    │  .h/.cpp   │    │gen .cpp│
                  │    └────────────┘    └────────┘
         ┌────────▼─────────┐
         │    code.ino      │  (入口: setup + loop)
         │ (NVS)  │
         └──────────────────┘
```

箭头方向 = `#include` 依赖方向。`config_types.h` 是最底层，`code.ino` 是最顶层。

## 数据流总览

### 短信接收流程

```
4G模组 UART
    │
    ▼
checkSerial1URC()          [sms_process.cpp]
    │  逐行读取 Serial1
    │  识别 "+CMT:" 头
    │  接收 PDU hex 数据
    ▼
pdu.decodePDU()            [pdulib 库]
    │  提取 sender / SCTS / text
    │  提取长短信 concatInfo (refNumber, partNumber, totalParts)
    ▼
┌─[长短信? totalParts > 1]─┐
│                           │
▼ 是                     ▼ 否 (普通短信)
findOrCreateConcatSlot()    │
  → 缓存分段                │
  → 收齐后合并              │
  → assembleConcatSms()     │
         │                  │
         └──────┬───────────┘
                ▼
         processSmsContent()
           ├── 记录设备接收时间 + 接收 Profile 脱敏标签
           ├── isInNumberBlackList()? → 忽略
           ├── isAdmin()? → processAdminCommand()
           │                  ├── "SMS:号码:内容" → sendSMS()
           │                  └── "RESET" → resetModule() + ESP.restart()
           ├── sendSMSToServer()     [push.cpp]
           │     └── sendToChannel() × N
           └── sendEmailNotification()  [push.cpp]
```

### HTTP 请求流程

```
浏览器 (SPA 单页应用)
    │  侧边栏切换面板，所有功能在一个 HTML 页面
    │  JS 控制 panel 可见性，无需页面跳转
    ▼
server.handleClient()     [code.ino loop]
    │
    ▼
checkAuth()               [web_handlers.cpp]
    │  authRequire(): Authorization: Bearer <会话令牌 | apiToken>
    │  会话令牌由 POST /api/login 校验 config.webUser / config.webPass 后签发（绑定客户端 IP）
    ▼
路由分发:
    GET  /         → handleRoot()        SPA 主页 (构建期生成的 gzip 页面，ETag/304，无需登录)
    GET  /tools    → handleRoot()        兼容旧链接，返回同一 SPA 页面
    GET  /sms      → handleRoot()        兼容旧链接，返回同一 SPA 页面
    GET  /api/status → handleApiStatus()  读取缓存的设备/SIM/蜂窝信号状态
    POST /save     → handleSave()        保存配置 → saveConfig() → 发邮件
    POST /sendsms  → handleSendSms()     网页发送短信 → sendSMS()
    POST /ping     → handlePing()        AT+CGACT=1 → MPING → AT+CGACT=0
    GET  /query    → handleQuery()       查询 ATI/CESQ/ICCID/CEREG 等
    GET  /flight   → handleFlightMode()  AT+CFUN 查询/切换飞行模式
    GET  /at       → handleATCommand()   透传 AT 指令到模组
    GET  /log      → handleLog()         返回环形缓冲区日志 (JSON 数组)
```

### 蜂窝信号采集

`simManagerLoop()` 在 SIM 与短信服务就绪后，每 10 秒异步发送一次
`AT+CESQ`。解析后的 LTE RSRP/RSRQ 保存在内存中，`GET /api/status`
只读取缓存，不会因网页每 3 秒轮询而占用短信 UART。缓存超过 45 秒，或 SIM
拔出/状态失效后，接口返回未知信号。

### 日志系统架构

```
业务代码调用:
    logCapture("目标号码: ");       → Serial.print() + 追加到 _logLine
    logCaptureLn(String(phone));    → Serial.println() + 提交 _logLine 到环形缓冲区
    logCaptureF("ref=%d\n", ref);    → Serial.print() + 以 \n 结尾时自动提交整行
         │
         ▼
    _logLine (行缓冲区)              // 累积 logCapture 调用直到 logCaptureLn 或 \n
         │
         ▼  logCaptureLn / logCaptureF(\n)
    _logAppend()                    // 写入环形缓冲区
         │
         ▼
    logBuffer[120]                  // 环形缓冲区，循环覆盖
         │
         ▼
    handleLog()                     // GET /log → JSON ["line1","line2",...]
         │
         ▼
    Web 日志面板                   // 每 2 秒自动轮询，终端风格深色主题
```

### 配置持久化流程

```
Web 表单提交 /save
    │
    ▼
handleSave()
    │  解析 POST 参数
    │  赋值到 config 全局结构体
    ▼
saveConfig()              [config.cpp]
    │  Preferences(NVS) 写入
    │  namespace: "sms_config"
    ▼
configValid = isConfigValid()  重新校验
    │
    ▼
sendEmailNotification()   发送 "配置已更新" 邮件
```

## 线程/任务模型

单线程事件循环（标准 Arduino 模型），所有操作在主 loop 中串行执行：

| 操作 | 频率 | 超时保护 |
|---|---|---|
| HTTP 请求处理 | 每帧 | 无（非阻塞） |
| 长短信超时检查 | 每帧 | 30s 超时自动转发不完整消息 |
| Serial→Serial1 透传 | 每帧 | 无（单字节读） |
| Serial1 URC 检查 | 每帧 | 逐行读取，无行则立即返回 |
| 配置无效告警 | 每秒 | 仅 configValid=false 时 |

## 内存管理

- ESP32-C3 可用内存：~327KB
- 全局变量占用：~43KB
- PDU 缓冲区：4096 字节（`pdu = PDU(4096)`）
- 长短信缓存：5 组 × 10 段，每段内容动态分配（`String`）
- 日志环形缓冲区：80 行 × String，单行硬上限 320 字节
- 日志行缓冲区：1 个有界 String（`_logLine`），用于合并 logCapture 输出
- 串口行缓冲：500 字节（`SERIAL_BUFFER_SIZE`）
- HTTP 响应在函数内栈分配，调用结束自动释放
- `/api/status` 报告当前/历史最低堆、最大连续块、碎片率、LittleFS 占用与复位原因；`health_policy` 使用固定阈值统一输出健康等级

## 关键硬件引脚

| 定义 | GPIO | 功能 |
|---|---|---|
| `TXD` | 3 | 模组 UART TX |
| `RXD` | 4 | 模组 UART RX |
| `MODEM_EN_PIN` | 5 | 模组 EN 使能（LOW=关机, HIGH=开机） |
| `LED_BUILTIN` | 8 | 板载 LED（LOW=亮） |

## 错误处理策略

- **模组 AT 无响应**：重试（最多 10 次），LED 闪烁指示
- **WiFi 连接失败**：阻塞等待，LED 闪烁
- **NTP 同步失败**：记录日志，后续推送使用设备时间
- **HTTP 推送失败**：记录错误码和响应内容，不重试（避免卡顿）
- **PDU 解析失败**：记录日志，丢弃该条短信
- **长短信超时**：强制转发已收到的分段（标记缺失段）
- **配置无效**：每秒打印设备 IP 提示用户配置
