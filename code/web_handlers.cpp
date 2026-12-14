#include "web_handlers.h"
#include "web_ui_gen.h"
#include "config.h"
#include "modem.h"
#include "push.h"
#include "auth.h"
#include "esim_manager.h"
#include "sim_manager.h"
#include "sms_process.h"
#include "esp_netif.h"
#include "lwip/tcpip.h"
#include "lwip/etharp.h"

// ---- 日志环形缓冲区 ----
String logBuffer[LOG_BUF_SIZE];
int logBufIdx = 0;
int logBufCount = 0;
static String _logLine;  // 行缓冲：logCapture 写入这里，logCaptureLn 提交整行
static bool _logLineTruncated = false;

static void _logAppendCurrent(const char* data, size_t length) {
  if (!data || length == 0 || _logLineTruncated) return;
  const size_t markerSize = 3;
  const size_t contentLimit = LOG_LINE_MAX_SIZE - markerSize;
  if (_logLine.length() >= contentLimit) {
    _logLine += "...";
    _logLineTruncated = true;
    return;
  }
  const size_t available = contentLimit - _logLine.length();
  const size_t accepted = length < available ? length : available;
  _logLine.concat(data, static_cast<unsigned int>(accepted));
  if (accepted < length) {
    _logLine += "...";
    _logLineTruncated = true;
  }
}

static void _logAppend(const String& line) {
  logBuffer[logBufIdx] = line;
  logBufIdx = (logBufIdx + 1) % LOG_BUF_SIZE;
  if (logBufCount < LOG_BUF_SIZE) logBufCount++;
}

static void _logCommit() {
  if (_logLine.length() > 0) {
    _logAppend(_logLine);
    _logLine = "";
  }
  _logLineTruncated = false;
}

void logCapture(const String& msg) {
  Serial.print(msg);
  _logAppendCurrent(msg.c_str(), msg.length());
}

void logCapture(const char* msg) {
  Serial.print(msg);
  _logAppendCurrent(msg, msg ? strlen(msg) : 0);
}

void logCaptureF(const char* fmt, ...) {
  char buf[256];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  Serial.print(buf);
  _logAppendCurrent(buf, strlen(buf));
  // 如果格式化字符串以 \n 结尾，则提交此行
  size_t len = strlen(buf);
  if (len > 0 && buf[len - 1] == '\n') {
    _logLine.trim();  // 去掉尾部空格和可能多余的 \n
    _logCommit();
  }
}

void logCaptureLn(const String& msg) {
  Serial.println(msg);
  _logAppendCurrent(msg.c_str(), msg.length());
  _logCommit();
}

void logCaptureLn(const char* msg) {
  Serial.println(msg);
  _logAppendCurrent(msg, msg ? strlen(msg) : 0);
  _logCommit();
}

// 所有管理路由统一的 Cookie 会话保护。
void sendJsonResponse(int status, const String &json) {
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-Content-Type-Options", "nosniff");
  server.send(status, "application/json", json);
}

bool checkAuth() {
  return authRequire();
}

// 查询类 action 允许 GET;写操作(开关/重启等)仅限 POST
static bool requirePostMethod() {
  if (server.method() != HTTP_GET) return true;
  server.send(405, "application/json", "{\"success\":false,\"message\":\"写操作请使用 POST\"}");
  return false;
}

static bool requireModemRouteReady() {
  if (!modemIsBusy()) return true;
  server.send(409, "application/json",
              "{\"success\":false,\"message\":\"模组正在初始化或处理其他通信，请稍后重试\"}");
  return false;
}

bool wifiApplyStableIp(int idx);

// WiFi 扫描、凭据测试与运行期恢复均为非阻塞任务，避免在主循环中长时间
// 停止短信 URC 和模组状态处理。短暂断线先交给 SDK 自动重连，超过宽限期
// 后再逐个尝试已保存网络；全部失败则进入配置热点。
//
// 配置热点不是终点：家里断电后设备通常比路由器先启动，此时已保存的 WiFi
// 暂时不可见。只要保存过 WiFi，热点期间就会周期性扫描，发现已保存网络后
// 自动连接，成功后关闭热点，无需重新配网或手动重新上电。
namespace {
constexpr unsigned long WIFI_TEST_QUEUE_MS = 700;
constexpr unsigned long WIFI_TEST_CONNECT_MS = 15000;
constexpr unsigned long WIFI_RECOVERY_GRACE_MS = 120000;
constexpr unsigned long WIFI_RECOVERY_ATTEMPT_MS = 12000;

constexpr unsigned long WIFI_AP_RETRY_FIRST_MS = 10000;        // 进入热点后首次重试
constexpr unsigned long WIFI_AP_RETRY_IDLE_MS = 30000;         // 未发现已保存网络时的扫描间隔
constexpr unsigned long WIFI_AP_RETRY_IDLE_BUSY_MS = 60000;    // 有手机连着热点时放慢,减少打断
constexpr unsigned long WIFI_AP_RETRY_BACKOFF_MS = 30000;      // 看得到网络但连不上时的首次退避
constexpr unsigned long WIFI_AP_RETRY_BACKOFF_MAX_MS = 300000; // 退避上限 5 分钟
constexpr unsigned long WIFI_AP_SCAN_TIMEOUT_MS = 12000;
constexpr unsigned long WIFI_AP_CONNECT_MS = 20000;            // 含路由器刚启动时较慢的 DHCP
constexpr unsigned long WIFI_AP_CLOSE_DELAY_MS = 2000;
constexpr unsigned long WIFI_AP_CLOSE_DELAY_CLIENT_MS = 15000; // 让热点里的页面有机会显示新地址

enum ApRetryStage {
  AP_RETRY_WAITING,
  AP_RETRY_SCANNING,
  AP_RETRY_CONNECTING,
  AP_RETRY_CLOSING
};

struct ApRetryCandidate {
  int index = -1;
  int32_t channel = 0;
};

struct ApRetryState {
  ApRetryStage stage = AP_RETRY_WAITING;
  unsigned long waitFrom = 0;
  unsigned long waitMs = 0;
  unsigned long stageAt = 0;
  unsigned long backoffMs = WIFI_AP_RETRY_BACKOFF_MS;
  uint32_t rounds = 0;
  int tryingIndex = -1;
  int connectedIndex = -1;
  ApRetryCandidate candidates[WIFI_NETS_MAX];
  int candidateCount = 0;
  int candidatePos = 0;
  unsigned long blindFrom = 0;    // 上一轮隐藏网络盲连全部失败的时间
  unsigned long blindWaitMs = 0;  // 盲连冷却(只限制盲连,不拖慢扫描);0 = 不限制
};

ApRetryState apRetry;

enum WifiTestStage {
  WIFI_TEST_IDLE,
  WIFI_TEST_QUEUED,
  WIFI_TEST_CONNECTING,
  WIFI_TEST_RESTORING
};

struct WifiTestJob {
  bool active = false;
  bool done = false;
  bool ok = false;
  bool restoreOk = true;
  bool previousConnected = false;
  bool previousHadAp = false;
  WifiTestStage stage = WIFI_TEST_IDLE;
  unsigned long stageAt = 0;
  unsigned long updatedAt = 0;
  String targetSsid;
  String targetPass;
  String previousSsid;
  String previousPass;
  String targetIp;
  int targetRssi = 0;
  String message = "尚未测试";
};

WifiTestJob wifiTestJob;
unsigned long wifiDownSince = 0;
bool wifiRecoveryActive = false;
int wifiRecoveryNextIndex = 0;
int wifiRecoveryTryingIndex = -1;
unsigned long wifiRecoveryAttemptAt = 0;

bool wifiModeHasAp() {
  wifi_mode_t mode = WiFi.getMode();
  return mode == WIFI_AP || mode == WIFI_AP_STA;
}

int configuredWifiIndex(const String &ssid) {
  for (int i = 0; i < WIFI_NETS_MAX; ++i) {
    if (config.wifiNets[i].ssid == ssid) return i;
  }
  return -1;
}

void finishWifiTest(bool restoreOk) {
  wifiTestJob.active = false;
  wifiTestJob.done = true;
  wifiTestJob.restoreOk = restoreOk;
  wifiTestJob.stage = WIFI_TEST_IDLE;
  wifiTestJob.updatedAt = millis();
  if (wifiTestJob.ok) {
    wifiTestJob.message = restoreOk
                              ? "WiFi 连接测试成功，已恢复测试前的网络"
                              : "WiFi 连接测试成功，但原网络未恢复，已开启配置热点";
  } else {
    wifiTestJob.message = restoreOk
                              ? "WiFi 连接测试失败，已恢复测试前的网络"
                              : "WiFi 连接测试失败且原网络未恢复，已开启配置热点";
  }
  logCaptureLn(wifiTestJob.message);
}

void startWifiTestRestore() {
  WiFi.disconnect(false, false);
  if (wifiTestJob.previousConnected && wifiTestJob.previousSsid.length()) {
    WiFi.mode(wifiTestJob.previousHadAp ? WIFI_AP_STA : WIFI_STA);
    WiFi.begin(wifiTestJob.previousSsid.c_str(), wifiTestJob.previousPass.c_str());
    wifiTestJob.stage = WIFI_TEST_RESTORING;
    wifiTestJob.stageAt = millis();
    return;
  }
  if (wifiTestJob.previousHadAp) {
    WiFi.mode(WIFI_AP);
    finishWifiTest(true);
    return;
  }
  wifiStartAp();
  finishWifiTest(false);
}

void serviceWifiTest() {
  if (!wifiTestJob.active) return;
  unsigned long elapsed = millis() - wifiTestJob.stageAt;
  if (wifiTestJob.stage == WIFI_TEST_QUEUED) {
    if (elapsed < WIFI_TEST_QUEUE_MS) return;
    WiFi.scanDelete();
    WiFi.mode(wifiTestJob.previousHadAp ? WIFI_AP_STA : WIFI_STA);
    WiFi.disconnect(false, false);
    WiFi.begin(wifiTestJob.targetSsid.c_str(), wifiTestJob.targetPass.c_str());
    wifiTestJob.stage = WIFI_TEST_CONNECTING;
    wifiTestJob.stageAt = millis();
    wifiTestJob.message = "正在验证 WiFi 名称和密码";
    logCaptureLn(String("开始测试WiFi: ") + wifiTestJob.targetSsid);
    return;
  }
  if (wifiTestJob.stage == WIFI_TEST_CONNECTING) {
    if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == wifiTestJob.targetSsid) {
      wifiTestJob.ok = true;
      wifiTestJob.targetIp = WiFi.localIP().toString();
      wifiTestJob.targetRssi = WiFi.RSSI();
      wifiTestJob.message = "目标 WiFi 已连接，正在恢复测试前的网络";
      startWifiTestRestore();
    } else if (elapsed >= WIFI_TEST_CONNECT_MS) {
      wifiTestJob.ok = false;
      wifiTestJob.message = "目标 WiFi 连接超时，正在恢复测试前的网络";
      startWifiTestRestore();
    }
    return;
  }
  if (wifiTestJob.stage == WIFI_TEST_RESTORING) {
    if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == wifiTestJob.previousSsid) {
      finishWifiTest(true);
    } else if (elapsed >= WIFI_TEST_CONNECT_MS) {
      wifiStartAp();
      finishWifiTest(false);
    }
  }
}

void startNextWifiRecoveryAttempt() {
  while (wifiRecoveryNextIndex < WIFI_NETS_MAX &&
         config.wifiNets[wifiRecoveryNextIndex].ssid.length() == 0) {
    ++wifiRecoveryNextIndex;
  }
  if (wifiRecoveryNextIndex >= WIFI_NETS_MAX) {
    wifiRecoveryActive = false;
    logCaptureLn(String("所有已保存WiFi暂时无法连接，开启配置热点并在后台继续重试"));
    wifiStartAp();
    return;
  }
  wifiRecoveryTryingIndex = wifiRecoveryNextIndex++;
  WifiNet &net = config.wifiNets[wifiRecoveryTryingIndex];
  WiFi.scanDelete();
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  // 切回过记忆 IP 后静态配置一直保留(模式不变时 begin 不会清除):带着它去连备用网络会
  // “连上”却不在同一网段,或与该网络里的设备冲突。恢复期间统一先走 DHCP。
  IPAddress zero(0, 0, 0, 0);
  WiFi.config(zero, zero, zero, zero);
  WiFi.begin(net.ssid.c_str(), net.pass.c_str());
  wifiRecoveryAttemptAt = millis();
  logCaptureLn(String("WiFi保活尝试: ") + net.ssid);
}

// ---- 热点期间的后台重连 ----

bool hasSavedWifi() {
  for (int i = 0; i < WIFI_NETS_MAX; ++i) {
    if (config.wifiNets[i].ssid.length()) return true;
  }
  return false;
}

// 热点 + STA 同时工作且 STA 已拿到地址
bool apStaLinkUp() {
  return WiFi.getMode() == WIFI_AP_STA && WiFi.status() == WL_CONNECTED &&
         WiFi.localIP()[0] != 0;
}

unsigned long apRetryIdleInterval() {
  return WiFi.softAPgetStationNum() > 0 ? WIFI_AP_RETRY_IDLE_BUSY_MS : WIFI_AP_RETRY_IDLE_MS;
}

void apRetrySchedule(unsigned long delayMs) {
  apRetry.stage = AP_RETRY_WAITING;
  apRetry.tryingIndex = -1;
  apRetry.waitFrom = millis();
  apRetry.waitMs = delayMs;
}

void apRetryReset(unsigned long firstDelayMs) {
  apRetry = ApRetryState();
  apRetrySchedule(firstDelayMs);
}

void apRetryStartScan() {
  if (WiFi.getMode() != WIFI_AP_STA) WiFi.mode(WIFI_AP_STA);
  WiFi.scanDelete();
  // 异步扫描、包含隐藏网络(仅用于判断是否需要盲连),每信道 120ms,热点仅短暂离开信道
  if (WiFi.scanNetworks(true, true, false, 120) == WIFI_SCAN_FAILED) {
    apRetrySchedule(apRetryIdleInterval());
    return;
  }
  apRetry.stage = AP_RETRY_SCANNING;
  apRetry.stageAt = millis();
  ++apRetry.rounds;
}

// 扫描结果 → 候选列表:按保存顺序(主用优先),同名取信号最强的信道。
// 若附近存在隐藏网络,未出现在列表中的已保存网络也加入候选做一次盲连。
void apRetryCollectCandidates(int count) {
  apRetry.candidateCount = 0;
  apRetry.candidatePos = 0;
  bool hiddenSeen = false;
  for (int k = 0; k < count; ++k) {
    if (WiFi.SSID(k).length() == 0) {
      hiddenSeen = true;
      break;
    }
  }
  for (int i = 0; i < WIFI_NETS_MAX; ++i) {
    const String &ssid = config.wifiNets[i].ssid;
    if (!ssid.length()) continue;
    int best = -1;
    for (int k = 0; k < count; ++k) {
      if (WiFi.SSID(k) == ssid && (best < 0 || WiFi.RSSI(k) > WiFi.RSSI(best))) best = k;
    }
    // 盲连冷却期内只靠扫描发现,不再盲连
    if (best < 0 && (!hiddenSeen || millis() - apRetry.blindFrom < apRetry.blindWaitMs)) continue;
    ApRetryCandidate &c = apRetry.candidates[apRetry.candidateCount++];
    c.index = i;
    c.channel = best >= 0 ? WiFi.channel(best) : 0;
  }
}

void apRetryConnectNext() {
  while (apRetry.candidatePos < apRetry.candidateCount) {
    const ApRetryCandidate &c = apRetry.candidates[apRetry.candidatePos++];
    const WifiNet &net = config.wifiNets[c.index];
    if (!net.ssid.length()) continue;
    WiFi.disconnect(false, false);
    // 只给信道提示、不锁 BSSID,Mesh/多 AP 环境下后续仍可漫游
    WiFi.begin(net.ssid.c_str(), net.pass.c_str(), c.channel, nullptr);
    apRetry.stage = AP_RETRY_CONNECTING;
    apRetry.stageAt = millis();
    apRetry.tryingIndex = c.index;
    String line = String("热点模式后台重连: ") + net.ssid;
    if (c.channel) {
      line += " (信道 " + String(c.channel) + ")";
    } else {
      line += " (隐藏网络盲连)";
    }
    logCaptureLn(line);
    return;
  }
  WiFi.disconnect(false, false);
  bool sawSaved = false;
  for (int k = 0; k < apRetry.candidateCount; ++k) {
    if (apRetry.candidates[k].channel) sawSaved = true;
  }
  if (!sawSaved) {
    // 本轮只有隐藏网络盲连:已保存网络并不在扫描结果里(路由器多半仍未上电)。
    // 冷却只作用于盲连,扫描保持 30/60 秒常规间隔,路由器一恢复下一轮就能发现
    apRetry.blindWaitMs = apRetry.blindWaitMs
                              ? min(apRetry.blindWaitMs * 2, WIFI_AP_RETRY_BACKOFF_MAX_MS)
                              : WIFI_AP_RETRY_BACKOFF_MS;
    apRetry.blindFrom = millis();
    logCaptureLn(String("隐藏网络盲连未成功，") + String(apRetry.blindWaitMs / 1000) +
                 " 秒内只扫描不盲连");
    apRetrySchedule(apRetryIdleInterval());
    return;
  }
  unsigned long wait = apRetry.backoffMs;
  apRetry.backoffMs = min(apRetry.backoffMs * 2, WIFI_AP_RETRY_BACKOFF_MAX_MS);
  logCaptureLn(String("后台重连未成功，") + String(wait / 1000) + " 秒后再试");
  apRetrySchedule(wait);
}

void wifiForgetTakenStableIp(int idx);

void apRetryMarkConnected() {
  apRetry.connectedIndex =
      apRetry.tryingIndex >= 0 ? apRetry.tryingIndex : configuredWifiIndex(WiFi.SSID());
  // 热点页面会显示设备最终停留的地址:趁热点还开着先查记忆 IP 是否已被占用
  wifiForgetTakenStableIp(apRetry.connectedIndex);
  apRetry.stage = AP_RETRY_CLOSING;
  apRetry.stageAt = millis();
  logCaptureLn(String("✅ 已自动重连WiFi: ") + WiFi.SSID() + " · " +
               WiFi.localIP().toString() + "，配置热点即将关闭");
}

void apRetryCloseAp() {
  int idx = apRetry.connectedIndex;
  apRetryReset(WIFI_AP_RETRY_FIRST_MS);
  WiFi.scanDelete();
  // 关闭热点并切回纯 STA;已建立的 STA 连接保持不变
  WiFi.softAPdisconnect(true);
  WiFi.setAutoReconnect(true);
  wifiDownSince = 0;
  wifiRecoveryActive = false;
  wifiRecoveryNextIndex = 0;
  wifiRecoveryTryingIndex = -1;
  logCaptureLn(String("配置热点已关闭，恢复正常联网: ") + WiFi.localIP().toString());
  // 与开机流程一致:尽量切回记忆 IP,保证收藏的管理地址可用
  if (idx >= 0) wifiApplyStableIp(idx);
}

void serviceApRetry() {
  if (!hasSavedWifi()) return;  // 从未配网:保持纯配网热点
  unsigned long now = millis();
  switch (apRetry.stage) {
    case AP_RETRY_WAITING:
      if (apStaLinkUp()) {
        apRetryMarkConnected();
        return;
      }
      if (now - apRetry.waitFrom < apRetry.waitMs) return;
      if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) {
        apRetrySchedule(3000);  // 网页端正在扫描,稍后再来
        return;
      }
      apRetryStartScan();
      return;
    case AP_RETRY_SCANNING: {
      int count = WiFi.scanComplete();
      if (count == WIFI_SCAN_RUNNING) {
        if (now - apRetry.stageAt >= WIFI_AP_SCAN_TIMEOUT_MS) {
          WiFi.scanDelete();
          apRetrySchedule(apRetryIdleInterval());
        }
        return;
      }
      if (count < 0) {
        apRetrySchedule(apRetryIdleInterval());
        return;
      }
      // 扫描结果保留,热点页面上的“附近网络”可直接复用
      apRetryCollectCandidates(count);
      if (!apRetry.candidateCount) {
        apRetrySchedule(apRetryIdleInterval());
        return;
      }
      apRetryConnectNext();
      return;
    }
    case AP_RETRY_CONNECTING:
      if (apStaLinkUp()) {
        apRetryMarkConnected();
        return;
      }
      if (now - apRetry.stageAt >= WIFI_AP_CONNECT_MS) {
        if (apRetry.tryingIndex >= 0) {
          logCaptureLn(String("后台重连超时: ") + config.wifiNets[apRetry.tryingIndex].ssid);
        }
        apRetryConnectNext();
      }
      return;
    case AP_RETRY_CLOSING: {
      if (!apStaLinkUp()) {
        logCaptureLn(String("WiFi 刚连上又断开，继续保持热点并重试"));
        apRetrySchedule(apRetryIdleInterval());
        return;
      }
      unsigned long delayMs = WiFi.softAPgetStationNum() > 0 ? WIFI_AP_CLOSE_DELAY_CLIENT_MS
                                                             : WIFI_AP_CLOSE_DELAY_MS;
      if (now - apRetry.stageAt >= delayMs) apRetryCloseAp();
      return;
    }
  }
}
}  // namespace

String wifiApRetryJson() {
  bool active = wifiModeHasAp() && hasSavedWifi();
  const char *state = "off";
  long nextInSec = 0;
  String ssid;
  if (active) {
    switch (apRetry.stage) {
      case AP_RETRY_WAITING: {
        state = "waiting";
        unsigned long elapsed = millis() - apRetry.waitFrom;
        nextInSec = elapsed >= apRetry.waitMs ? 0 : (long)((apRetry.waitMs - elapsed + 999) / 1000);
        break;
      }
      case AP_RETRY_SCANNING: state = "scanning"; break;
      case AP_RETRY_CONNECTING: state = "connecting"; break;
      case AP_RETRY_CLOSING: state = "connected"; break;
    }
    if (apRetry.stage == AP_RETRY_CLOSING) {
      ssid = WiFi.SSID();
    } else if (apRetry.tryingIndex >= 0) {
      ssid = config.wifiNets[apRetry.tryingIndex].ssid;
    }
  }
  // 关闭热点后 wifiApplyStableIp 会尽量切回记忆 IP；这里报告设备最终会停在的地址，
  // 而不是刚从 DHCP 拿到、随后可能被替换的临时地址。
  String ip;
  if (active && apRetry.stage == AP_RETRY_CLOSING) {
    ip = WiFi.localIP().toString();
    int idx = apRetry.connectedIndex;
    if (idx >= 0 && idx < WIFI_NETS_MAX) {
      const WifiNet &net = config.wifiNets[idx];
      if (net.ip.length() && net.gw == WiFi.gatewayIP().toString() &&
          net.mask == WiFi.subnetMask().toString()) {
        ip = net.ip;
      }
    }
  }
  String json;
  json.reserve(160);
  json = "{\"active\":" + String(active ? "true" : "false") + ",\"state\":\"" + state +
         "\",\"ssid\":\"" + jsonEscape(ssid) + "\",\"nextInSec\":" + String(nextInSec) +
         ",\"rounds\":" + String(apRetry.rounds) + ",\"ip\":\"" + ip + "\"}";
  return json;
}

bool wifiProvisioningMode() {
  return wifiModeHasAp();
}

bool wifiStartScan(String &message) {
  if (wifiTestJob.active || wifiRecoveryActive ||
      (wifiModeHasAp() && apRetry.stage == AP_RETRY_CONNECTING)) {
    message = "WiFi 正在连接或恢复，请稍后再扫描";
    return false;
  }
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) {
    message = "WiFi 扫描正在进行";
    return true;
  }
  WiFi.scanDelete();
  if (WiFi.getMode() == WIFI_AP) WiFi.mode(WIFI_AP_STA);
  int result = WiFi.scanNetworks(true, true, false, 180);
  if (result == WIFI_SCAN_FAILED) {
    message = "无法启动 WiFi 扫描";
    return false;
  }
  message = "正在扫描附近 WiFi";
  return true;
}

String wifiScanStatusJson() {
  int count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING) {
    return "{\"ok\":true,\"state\":\"scanning\",\"networks\":[]}";
  }
  if (count == WIFI_SCAN_FAILED) {
    return "{\"ok\":true,\"state\":\"idle\",\"networks\":[]}";
  }
  String json;
  json.reserve(300 + min(count, 40) * 110);
  json = "{\"ok\":true,\"state\":\"complete\",\"networks\":[";
  bool first = true;
  int limit = min(count, 40);
  for (int i = 0; i < limit; ++i) {
    String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;
    bool duplicate = false;
    for (int k = 0; k < i; ++k) {
      if (WiFi.SSID(k) == ssid) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    int savedIndex = configuredWifiIndex(ssid);
    if (!first) json += ',';
    first = false;
    json += "{\"ssid\":\"" + jsonEscape(ssid) + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
            ",\"channel\":" + String(WiFi.channel(i)) + ",\"secure\":" +
            String(WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "false" : "true") +
            ",\"saved\":" + String(savedIndex >= 0 ? "true" : "false") +
            ",\"connected\":" + String(WiFi.isConnected() && WiFi.SSID() == ssid ? "true" : "false") + "}";
  }
  json += "]}";
  return json;
}

bool wifiStartConnectionTest(const String &ssidValue, const String &passValue, String &message) {
  String ssid = ssidValue;
  String pass = passValue;
  ssid.trim();
  if (!ssid.length() || ssid.length() > 32 || pass.length() > 64) {
    message = "WiFi 名称或密码长度无效";
    return false;
  }
  if (wifiTestJob.active || wifiRecoveryActive || WiFi.scanComplete() == WIFI_SCAN_RUNNING) {
    message = "WiFi 正在扫描、连接或恢复，请稍后再测试";
    return false;
  }
  wifi_mode_t mode = WiFi.getMode();
  // 用户手动测试优先:暂停热点后台重连,测试结束后按常规间隔恢复
  if (apRetry.stage == AP_RETRY_CONNECTING) WiFi.disconnect(false, false);
  if (apRetry.stage != AP_RETRY_CLOSING) apRetrySchedule(WIFI_AP_RETRY_IDLE_MS);
  wifiTestJob = WifiTestJob();
  wifiTestJob.active = true;
  wifiTestJob.stage = WIFI_TEST_QUEUED;
  wifiTestJob.stageAt = millis();
  wifiTestJob.updatedAt = millis();
  wifiTestJob.targetSsid = ssid;
  wifiTestJob.targetPass = pass;
  wifiTestJob.previousConnected = WiFi.status() == WL_CONNECTED;
  wifiTestJob.previousHadAp = mode == WIFI_AP || mode == WIFI_AP_STA;
  if (wifiTestJob.previousConnected) {
    wifiTestJob.previousSsid = WiFi.SSID();
    int index = configuredWifiIndex(wifiTestJob.previousSsid);
    if (index >= 0) wifiTestJob.previousPass = config.wifiNets[index].pass;
  }
  wifiTestJob.message = "测试已排队，管理连接可能短暂中断";
  message = wifiTestJob.message;
  return true;
}

String wifiConnectionTestJson() {
  const char *state = wifiTestJob.active ? "running" : (wifiTestJob.done ? "complete" : "idle");
  int progress = 0;
  if (wifiTestJob.stage == WIFI_TEST_QUEUED) progress = 10;
  else if (wifiTestJob.stage == WIFI_TEST_CONNECTING) progress = 55;
  else if (wifiTestJob.stage == WIFI_TEST_RESTORING) progress = 85;
  else if (wifiTestJob.done) progress = 100;
  String json;
  json.reserve(420);
  json = "{\"ok\":true,\"state\":\"" + String(state) + "\",\"active\":" +
         String(wifiTestJob.active ? "true" : "false") + ",\"done\":" +
         String(wifiTestJob.done ? "true" : "false") + ",\"success\":" +
         String(wifiTestJob.ok ? "true" : "false") + ",\"restoreOk\":" +
         String(wifiTestJob.restoreOk ? "true" : "false") + ",\"progress\":" +
         String(progress) + ",\"ssid\":\"" + jsonEscape(wifiTestJob.targetSsid) +
         "\",\"ip\":\"" + jsonEscape(wifiTestJob.targetIp) + "\",\"rssi\":" +
         String(wifiTestJob.targetRssi) + ",\"message\":\"" +
         jsonEscape(wifiTestJob.message) + "\",\"updatedAt\":" +
         String(wifiTestJob.updatedAt) + "}";
  return json;
}

void wifiMaintenanceLoop() {
  serviceWifiTest();
  if (wifiTestJob.active) return;
  if (wifiModeHasAp()) {
    wifiDownSince = 0;
    wifiRecoveryActive = false;
    // 旧逻辑在这里直接 return,热点成了死胡同:路由器恢复后设备也不会回连
    serviceApRetry();
    return;
  }
  if (WiFi.status() == WL_CONNECTED) {
    bool recovered = wifiRecoveryActive;
    String ssidNow = recovered ? WiFi.SSID() : String();
    if (recovered) {
      logCaptureLn(String("WiFi保活恢复成功: ") + ssidNow + " · " + WiFi.localIP().toString());
    }
    wifiDownSince = 0;
    wifiRecoveryActive = false;
    wifiRecoveryNextIndex = 0;
    wifiRecoveryTryingIndex = -1;
    // 恢复走的是 DHCP:与开机流程一致,冲突检测通过后再切回该网络的记忆 IP。
    // 驱动刚断开时 SSID 读回空串,不能拿它去匹配(会命中空槽位)
    if (ssidNow.length()) wifiApplyStableIp(configuredWifiIndex(ssidNow));
    return;
  }
  if (!wifiDownSince) {
    wifiDownSince = millis();
    logCaptureLn(String("WiFi 已断开，等待自动重连"));
    return;
  }
  if (!wifiRecoveryActive) {
    if (millis() - wifiDownSince < WIFI_RECOVERY_GRACE_MS) return;
    wifiRecoveryActive = true;
    wifiRecoveryNextIndex = 0;
    wifiRecoveryTryingIndex = -1;
    logCaptureLn(String("WiFi 持续断开超过 2 分钟，开始逐个恢复已保存网络"));
    startNextWifiRecoveryAttempt();
    return;
  }
  if (wifiRecoveryTryingIndex >= 0 &&
      millis() - wifiRecoveryAttemptAt >= WIFI_RECOVERY_ATTEMPT_MS) {
    logCaptureLn(String("WiFi保活失败: ") + config.wifiNets[wifiRecoveryTryingIndex].ssid);
    startNextWifiRecoveryAttempt();
  }
}

// 依次尝试已配置的 WiFi 网络,成功返回 true(需在 HTTP 服务启动后调用)
bool wifiApplyStableIp(int idx);
bool wifiConnectAll() {
  apRetryReset(WIFI_AP_RETRY_FIRST_MS);
  if (WiFi.getMode() != WIFI_STA) WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.setScanMethod(WIFI_FAST_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  for (int i = 0; i < WIFI_NETS_MAX; i++) {
    if (config.wifiNets[i].ssid.length() == 0) continue;
    logCaptureLn(String("尝试连接WiFi: ") + config.wifiNets[i].ssid);
    WiFi.disconnect(true);
    delay(200);
    WiFi.begin(config.wifiNets[i].ssid.c_str(), config.wifiNets[i].pass.c_str());
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 12000) {
      server.handleClient();
      delay(50);
    }
    if (WiFi.status() == WL_CONNECTED) {
      if (wifiApplyStableIp(i)) return true;
      logCaptureLn(String("IP 记忆回退后仍失败: ") + config.wifiNets[i].ssid);
    }
    logCaptureLn(String("WiFi 连接失败: ") + config.wifiNets[i].ssid);
  }
  return false;
}

namespace {
enum StableIpProbe { STABLE_IP_FREE, STABLE_IP_IN_USE, STABLE_IP_UNKNOWN };

// 记忆 IP 冲突检测:用 STA 当前的 DHCP 地址对记忆 IP 发 ARP 请求(约 1 秒内最多 3 个)。
// 停电后路由器可能已把这个地址分给别的设备,不检查就静态绑定会造成 IP 冲突。
// 本 core 开启了 LWIP_TCPIP_CORE_LOCKING 与 LWIP_CHECK_THREAD_SAFETY:lwIP 调用都在核心锁内,
// 等待应答时释放锁并 delay,tcpip 线程才能把应答写进 ARP 表。
StableIpProbe wifiProbeStableIp(const IPAddress &ip, String &holderMac) {
  esp_netif_t *sta = WiFi.STA.netif();
  int index = sta ? esp_netif_get_netif_impl_index(sta) : -1;
  if (index <= 0 || index > 255) return STABLE_IP_UNKNOWN;
  ip4_addr_t target;
  target.addr = static_cast<uint32_t>(ip);
  uint8_t mac[6] = {0};
  bool inUse = false;
  uint8_t sent = 0;
  unsigned long lastSentAt = 0;
  const unsigned long start = millis();
  for (;;) {
    const unsigned long elapsed = millis() - start;
    bool usable = false;
    LOCK_TCPIP_CORE();
    struct netif *nif = netif_get_by_index(static_cast<u8_t>(index));
    if (nif && netif_is_up(nif) && netif_is_link_up(nif) &&
        !ip4_addr_isany_val(*netif_ip4_addr(nif))) {
      usable = true;
      struct eth_addr *ethRet = nullptr;
      const ip4_addr_t *ipRet = nullptr;
      // 只有对方应答过(或 ARP 表里已有它)才会有稳定条目;排除本机 MAC(AP 代答本机的情况)
      if (etharp_find_addr(nif, &target, &ethRet, &ipRet) >= 0 && ethRet &&
          memcmp(ethRet->addr, nif->hwaddr, sizeof(mac)) != 0) {
        memcpy(mac, ethRet->addr, sizeof(mac));
        inUse = true;
      } else if (sent < 3 && (sent == 0 || elapsed - lastSentAt >= 300)) {
        if (etharp_request(nif, &target) == ERR_OK) {
          ++sent;
          lastSentAt = elapsed;
        }
      }
    }
    UNLOCK_TCPIP_CORE();
    if (!usable) return STABLE_IP_UNKNOWN;
    if (inUse) {
      char buf[18];
      snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2],
               mac[3], mac[4], mac[5]);
      holderMac = buf;
      return STABLE_IP_IN_USE;
    }
    if (elapsed >= 1000) break;
    delay(50);
  }
  return sent ? STABLE_IP_FREE : STABLE_IP_UNKNOWN;
}

// 热点后台重连刚连上(热点仍开着)时先做冲突检测:记忆 IP 已被占用就改记本次 DHCP 地址,
// 热点页面(wifiApRetryJson)显示的就是最终地址;关热点后 wifiApplyStableIp 见地址一致直接返回。
void wifiForgetTakenStableIp(int idx) {
  if (idx < 0 || idx >= WIFI_NETS_MAX) return;
  WifiNet &net = config.wifiNets[idx];
  String curIp = WiFi.localIP().toString();
  IPAddress bindIp;
  if (net.ip.length() == 0 || net.ip == curIp || net.gw != WiFi.gatewayIP().toString() ||
      net.mask != WiFi.subnetMask().toString() || !bindIp.fromString(net.ip)) {
    return;
  }
  String holder;
  if (wifiProbeStableIp(bindIp, holder) != STABLE_IP_IN_USE) return;
  logCaptureLn(String("记忆 IP ") + net.ip + " 已被其他设备占用(" + holder + ")，保持 DHCP 地址: " + curIp);
  net.ip = curIp;
  net.dns = WiFi.dnsIP().toString();
  saveConfig();
  logCaptureLn(String("IP 记忆已更新: ") + curIp + "，收藏的管理地址请改用新地址");
}
}  // namespace

// IP 记忆:同网络复用首次地址;网关或掩码变化时重学。
// 切回前先做 ARP 冲突检测,地址已被别的设备占用时保持 DHCP 并改记本次 DHCP 地址。
// 回切失败时回退 DHCP 重连,仍失败返回 false 视为连接失败。
bool wifiApplyStableIp(int idx) {
  if (idx < 0 || idx >= WIFI_NETS_MAX) return true;
  WifiNet &net = config.wifiNets[idx];
  String curIp = WiFi.localIP().toString();
  String curGw = WiFi.gatewayIP().toString();
  String curMask = WiFi.subnetMask().toString();
  String curDns = WiFi.dnsIP().toString();
  if (net.ip.length() == 0 || net.gw != curGw || net.mask != curMask) {
    net.ip = curIp;
    net.gw = curGw;
    net.mask = curMask;
    net.dns = curDns;
    saveConfig();
    logCaptureLn(String("IP 记忆已更新: ") + curIp);
    return true;
  }
  if (curIp == net.ip) return true;
  IPAddress bindIp, bindGw, bindMask, bindDns;
  if (!bindIp.fromString(net.ip) || !bindGw.fromString(net.gw) ||
      !bindMask.fromString(net.mask) ||
      !(net.dns.length() == 0 || bindDns.fromString(net.dns))) {
    return true;
  }
  if (net.dns.length() == 0) bindDns = bindGw;
  String holder;
  StableIpProbe probe = wifiProbeStableIp(bindIp, holder);
  if (probe == STABLE_IP_IN_USE) {
    // 路由器已把该地址租给了别的设备;本机这次拿到的 DHCP 地址在路由器租约里属于本机,
    // 以后也会继续分给本机,所以改记它。若保留旧地址,等占用者离线时切回去,对方回来续约就会冲突。
    logCaptureLn(String("记忆 IP ") + net.ip + " 已被其他设备占用(" + holder + ")，保持 DHCP 地址: " + curIp);
    net.ip = curIp;
    net.gw = curGw;
    net.mask = curMask;
    net.dns = curDns;
    saveConfig();
    logCaptureLn(String("IP 记忆已更新: ") + curIp + "，收藏的管理地址请改用新地址");
    return true;
  }
  if (probe != STABLE_IP_FREE) {
    // 无法探测(接口未就绪/发送失败):本次不冒险静态绑定,记忆保持不变,下次连上时再试
    logCaptureLn(String("无法确认记忆 IP 是否空闲，本次保持 DHCP 地址: ") + curIp);
    return true;
  }
  logCaptureLn(String("切回记忆 IP: ") + net.ip);
  WiFi.config(bindIp, bindGw, bindMask, bindDns);
  WiFi.reconnect();
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 8000) {
    server.handleClient();
    delay(50);
  }
  if (WiFi.status() == WL_CONNECTED) return true;
  logCaptureLn(String("记忆 IP 回切失败,回退 DHCP"));
  IPAddress zero = IPAddress(0, 0, 0, 0);
  WiFi.config(zero, zero, zero, zero);
  WiFi.reconnect();
  start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 8000) {
    server.handleClient();
    delay(50);
  }
  return WiFi.status() == WL_CONNECTED;
}

// 无可用WiFi时开放配置热点。已保存过 WiFi 时热点只是临时兜底:
// wifiMaintenanceLoop 会在后台持续重试,网络恢复后自动关闭热点。
void wifiStartAp() {
  wifiRecoveryActive = false;
  wifiRecoveryNextIndex = 0;
  wifiRecoveryTryingIndex = -1;
  wifiDownSince = 0;
  WiFi.disconnect(false, false);
  // 热点期间由后台重连状态机控制连接节奏;SDK 自动重连在找不到网络时
  // 会持续全信道扫描,打断热点上正在配网的手机
  WiFi.setAutoReconnect(false);
  WiFi.mode(WIFI_AP);
  bool ok = WiFi.softAP("sms-forwarder");
  if (ok) {
    logCaptureLn(String("⚠️ 无可用WiFi，已开启配置热点 sms-forwarder，请连接后访问 http://192.168.4.1"));
  } else {
    logCaptureLn(String("⚠️ 配置热点开启失败，设备将持续重试"));
    for (int i = 0; i < 3; i++) {
      delay(1000);
      if (WiFi.softAP("sms-forwarder")) {
        logCaptureLn(String("配置热点重试成功 sms-forwarder，http://192.168.4.1"));
        break;
      }
    }
  }
  apRetryReset(WIFI_AP_RETRY_FIRST_MS);
  if (hasSavedWifi()) {
    logCaptureLn(String("已保存的 WiFi 将在后台持续重试，恢复后自动连接并关闭热点，无需重新配网"));
  }
}

namespace {
const char WEB_UI_TYPE[] = "text/html; charset=utf-8";
const char WEB_UI_PLAIN_TYPE[] = "text/plain; charset=utf-8";
const char WEB_UI_PLAIN_NOTE[] =
    "管理台页面以 gzip 压缩发送，请用手机或电脑的浏览器打开。\n"
    "命令行查看：curl --compressed 或 wget --compression=auto；存活检测可用 GET /api/brand。\n";

// Accept-Encoding 是否接受 gzip（RFC 9110 §12.5.3：不区分大小写，支持 q 值和 "*"）。
// 头缺失视为接受：浏览器都支持 gzip，万一请求头没被采集，也不能让管理台整体打不开。
// core 解析 GET 请求头时固定跳过冒号后 1 个字符，"Accept-Encoding:gzip" 会变成 "zip"，一并当作 gzip。
bool clientAcceptsGzip(String value) {
  value.toLowerCase();
  value.trim();
  if (!value.length()) return true;
  int gzipQ = -1;  // -1 表示未出现，否则为 q×1000
  int starQ = -1;
  int start = 0;
  while (start <= (int)value.length()) {
    int comma = value.indexOf(',', start);
    if (comma < 0) comma = value.length();
    String item = value.substring(start, comma);
    start = comma + 1;
    int semi = item.indexOf(';');
    String name = semi < 0 ? item : item.substring(0, semi);
    name.trim();
    int q = 1000;
    if (semi >= 0) {
      int qPos = item.indexOf("q=", semi);
      if (qPos >= 0) {
        // 先钳到 [0,1] 再转 int：q=inf / q=1e30 直接转 int 是未定义行为，NaN 比较恒为假会落到 0
        float f = item.substring(qPos + 2).toFloat();
        if (!(f > 0.0f)) q = 0;
        else if (f >= 1.0f) q = 1000;
        else {
          q = (int)(f * 1000.0f + 0.5f);
          if (q < 1) q = 1;  // 任何正的 q 都表示“可接受”，不能被四舍五入成 0
        }
      }
    }
    if (name == "gzip" || name == "x-gzip" || name == "zip") {
      gzipQ = q;
    } else if (name == "*") {
      starQ = q;
    }
  }
  if (gzipQ >= 0) return gzipQ > 0;
  return starQ > 0;
}

// HEAD 只发头：Content-Length 与 GET 一致，不发正文。
void sendRootResponse(int code, const char *type, const char *body, size_t len) {
  if (server.method() == HTTP_HEAD) {
    server.setContentLength(len);
    server.send(code, type, "");
    return;
  }
  // 必须带长度：gzip 数据里有 0x00，不带长度的 send_P 会按 strlen 截断
  server.send_P(code, type, body, len);
}
}  // namespace

// 管理页：tools/webui/build.py 从 web/ 生成的 gzip 字节数组（code/web_ui_gen.cpp）。
// 以页面内容哈希作 ETag：浏览器每次打开只向设备确认一次，未变化时只回 304。
// 数组位于映射 flash 的 .rodata，send_P 直接写 socket，不在堆上复制整页。
// 同时注册在 GET 和 HEAD 上（HEAD 供 curl -I、wget --spider 一类探活使用）。
void handleRoot() {
  server.sendHeader("X-Content-Type-Options", "nosniff");
  server.sendHeader("Vary", "Accept-Encoding");
  if (!clientAcceptsGzip(server.header("Accept-Encoding"))) {
    // 明确不收 gzip 的客户端（wget 默认、ESP32 HTTPClient 等）：回 200 加一段说明，
    // 不发二进制，也不让只看状态码的存活检测误报离线。
    server.sendHeader("Cache-Control", "no-store");
    sendRootResponse(200, WEB_UI_PLAIN_TYPE, WEB_UI_PLAIN_NOTE, sizeof(WEB_UI_PLAIN_NOTE) - 1);
    return;
  }
  server.sendHeader("Cache-Control", "no-cache");  // 允许缓存，但每次都向设备确认
  server.sendHeader("ETag", WEB_UI_ETAG);
  if (server.header("If-None-Match").indexOf(WEB_UI_TAG) >= 0) {
    // RFC 9110 §8.6：304 里的 Content-Length 只能等于 200 的实际长度，core 默认会写 0
    server.setContentLength(WEB_UI_GZ_LEN);
    server.send(304, WEB_UI_TYPE, "");
    return;
  }
  server.sendHeader("Content-Encoding", "gzip");
  sendRootResponse(200, WEB_UI_TYPE, reinterpret_cast<PGM_P>(WEB_UI_GZ), WEB_UI_GZ_LEN);
}



// 处理AT指令测试请求
void handleATCommand() {
  if (!authRequireCsrf()) return;
  if (esimIsBusy()) {
    server.send(409, "application/json", "{\"success\":false,\"message\":\"eSIM切换中，AT终端已锁定\"}");
    return;
  }
  if (!requireModemRouteReady()) return;

  String cmd = server.arg("cmd");
  bool success = false;
  String message = "";

  if (cmd.length() == 0) {
    message = "错误：指令不能为空";
  } else {
    logCaptureLn(String("网页端发送AT指令: " + cmd));
    String resp = sendATCommand(cmd.c_str(), 5000);
    logCaptureLn(String("模组响应: " + resp));

    if (resp.length() > 0) {
      success = true;
      message = resp;
    } else {
      message = "超时或无响应";
    }
  }

  String json = "{";
  json += "\"success\":" + String(success ? "true" : "false") + ",";
  json += "\"message\":\"" + jsonEscape(message) + "\"";
  json += "}";

  server.send(200, "application/json", json);
}

// 处理模组信息查询请求
void handleQuery() {
  if (!checkAuth()) return;
  if (esimIsBusy()) {
    server.send(409, "application/json", "{\"success\":false,\"message\":\"eSIM切换中，请稍后查询\"}");
    return;
  }
  if (!requireModemRouteReady()) return;

  String type = server.arg("type");
  String json = "{";
  bool success = false;
  String message = "";

  if (type == "ati") {
    // 固件信息查询
    String resp = sendATCommand("ATI", 2000);
    logCaptureLn(String("ATI响应: " + resp));

    if (resp.indexOf("OK") >= 0) {
      success = true;
      // 解析ATI响应
      String manufacturer = "未知";
      String model = "未知";
      String version = "未知";

      // 按行解析
      int lineStart = 0;
      int lineNum = 0;
      for (int i = 0; i < resp.length(); i++) {
        if (resp.charAt(i) == '\n' || i == resp.length() - 1) {
          String line = resp.substring(lineStart, i);
          line.trim();
          if (line.length() > 0 && line != "ATI" && line != "OK") {
            lineNum++;
            if (lineNum == 1) manufacturer = line;
            else if (lineNum == 2) model = line;
            else if (lineNum == 3) version = line;
          }
          lineStart = i + 1;
        }
      }

      message = "<table class='info-table'>";
      message += "<tr><td>制造商</td><td>" + manufacturer + "</td></tr>";
      message += "<tr><td>模组型号</td><td>" + model + "</td></tr>";
      message += "<tr><td>固件版本</td><td>" + version + "</td></tr>";
      message += "</table>";
    } else {
      message = "查询失败";
    }
  }
  else if (type == "signal") {
    // 信号质量查询
    String resp = sendATCommand("AT+CESQ", 2000);
    logCaptureLn(String("CESQ响应: " + resp));

    if (resp.indexOf("+CESQ:") >= 0) {
      success = true;
      // 解析 +CESQ: <rxlev>,<ber>,<rscp>,<ecno>,<rsrq>,<rsrp>
      int idx = resp.indexOf("+CESQ:");
      String params = resp.substring(idx + 6);
      int endIdx = params.indexOf('\r');
      if (endIdx < 0) endIdx = params.indexOf('\n');
      if (endIdx > 0) params = params.substring(0, endIdx);
      params.trim();

      // 分割参数
      String values[6];
      int valIdx = 0;
      int startPos = 0;
      for (int i = 0; i <= params.length() && valIdx < 6; i++) {
        if (i == params.length() || params.charAt(i) == ',') {
          values[valIdx] = params.substring(startPos, i);
          values[valIdx].trim();
          valIdx++;
          startPos = i + 1;
        }
      }

      // RSRP转换为dBm (0-97映射到-140到-44 dBm, 99表示未知)
      int rsrp = values[5].toInt();
      String rsrpStr;
      if (rsrp == 99 || rsrp == 255) {
        rsrpStr = "未知";
      } else {
        int rsrpDbm = -140 + rsrp;
        rsrpStr = String(rsrpDbm) + " dBm";
        if (rsrpDbm >= -80) rsrpStr += " (信号极好)";
        else if (rsrpDbm >= -90) rsrpStr += " (信号良好)";
        else if (rsrpDbm >= -100) rsrpStr += " (信号一般)";
        else if (rsrpDbm >= -110) rsrpStr += " (信号较弱)";
        else rsrpStr += " (信号很差)";
      }

      // RSRQ转换 (0-34映射到-19.5到-3 dB)
      int rsrq = values[4].toInt();
      String rsrqStr;
      if (rsrq == 99 || rsrq == 255) {
        rsrqStr = "未知";
      } else {
        float rsrqDb = -19.5 + rsrq * 0.5;
        rsrqStr = String(rsrqDb, 1) + " dB";
      }

      message = "<table class='info-table'>";
      message += "<tr><td>信号强度 (RSRP)</td><td>" + rsrpStr + "</td></tr>";
      message += "<tr><td>信号质量 (RSRQ)</td><td>" + rsrqStr + "</td></tr>";
      message += "<tr><td>原始数据</td><td>" + params + "</td></tr>";
      message += "</table>";
    } else {
      message = "查询失败";
    }
  }
  else if (type == "siminfo") {
    // SIM卡信息查询
    success = true;
    message = "<table class='info-table'>";

    // 查询IMSI
    String resp = sendATCommand("AT+CIMI", 2000);
    String imsi = "未知";
    if (resp.indexOf("OK") >= 0) {
      int start = resp.indexOf('\n');
      if (start >= 0) {
        int end = resp.indexOf('\n', start + 1);
        if (end < 0) end = resp.indexOf('\r', start + 1);
        if (end > start) {
          imsi = resp.substring(start + 1, end);
          imsi.trim();
          if (imsi == "OK" || imsi.length() < 10) imsi = "未知";
        }
      }
    }
    message += "<tr><td>IMSI</td><td>" + imsi + "</td></tr>";

    // 查询ICCID
    resp = sendATCommand("AT+ICCID", 2000);
    String iccid = "未知";
    if (resp.indexOf("+ICCID:") >= 0) {
      int idx = resp.indexOf("+ICCID:");
      String tmp = resp.substring(idx + 7);
      int endIdx = tmp.indexOf('\r');
      if (endIdx < 0) endIdx = tmp.indexOf('\n');
      if (endIdx > 0) iccid = tmp.substring(0, endIdx);
      iccid.trim();
    }
    message += "<tr><td>ICCID</td><td>" + iccid + "</td></tr>";

    // 查询本机号码 (如果SIM卡支持)
    resp = sendATCommand("AT+CNUM", 2000);
    String phoneNum = "未存储或不支持";
    if (resp.indexOf("+CNUM:") >= 0) {
      int idx = resp.indexOf(",\"");
      if (idx >= 0) {
        int endIdx = resp.indexOf("\"", idx + 2);
        if (endIdx > idx) {
          phoneNum = resp.substring(idx + 2, endIdx);
        }
      }
    }
    message += "<tr><td>本机号码</td><td>" + phoneNum + "</td></tr>";

    message += "</table>";
  }
  else if (type == "network") {
    // 网络状态查询
    success = true;
    message = "<table class='info-table'>";

    // 查询网络注册状态
    String resp = sendATCommand("AT+CEREG?", 2000);
    String regStatus = "未知";
    if (resp.indexOf("+CEREG:") >= 0) {
      int idx = resp.indexOf("+CEREG:");
      String tmp = resp.substring(idx + 7);
      int commaIdx = tmp.indexOf(',');
      if (commaIdx >= 0) {
        String stat = tmp.substring(commaIdx + 1, commaIdx + 2);
        int s = stat.toInt();
        switch(s) {
          case 0: regStatus = "未注册，未搜索"; break;
          case 1: regStatus = "已注册，本地网络"; break;
          case 2: regStatus = "未注册，正在搜索"; break;
          case 3: regStatus = "注册被拒绝"; break;
          case 4: regStatus = "未知"; break;
          case 5: regStatus = "已注册，漫游"; break;
          default: regStatus = "状态码: " + stat;
        }
      }
    }
    message += "<tr><td>网络注册</td><td>" + regStatus + "</td></tr>";

    // 查询运营商
    resp = sendATCommand("AT+COPS?", 2000);
    String oper = "未知";
    if (resp.indexOf("+COPS:") >= 0) {
      int idx = resp.indexOf(",\"");
      if (idx >= 0) {
        int endIdx = resp.indexOf("\"", idx + 2);
        if (endIdx > idx) {
          oper = resp.substring(idx + 2, endIdx);
        }
      }
    }
    message += "<tr><td>运营商</td><td>" + oper + "</td></tr>";

    // 查询PDP上下文激活状态
    resp = sendATCommand("AT+CGACT?", 2000);
    String pdpStatus = "未激活";
    if (resp.indexOf("+CGACT: 1,1") >= 0) {
      pdpStatus = "已激活";
    } else if (resp.indexOf("+CGACT:") >= 0) {
      pdpStatus = "未激活";
    }
    message += "<tr><td>数据连接</td><td>" + pdpStatus + "</td></tr>";

    // 查询APN
    resp = sendATCommand("AT+CGDCONT?", 2000);
    String apn = "未知";
    if (resp.indexOf("+CGDCONT:") >= 0) {
      int idx = resp.indexOf(",\"");
      if (idx >= 0) {
        idx = resp.indexOf(",\"", idx + 2);  // 跳过PDP类型
        if (idx >= 0) {
          int endIdx = resp.indexOf("\"", idx + 2);
          if (endIdx > idx) {
            apn = resp.substring(idx + 2, endIdx);
            if (apn.length() == 0) apn = "(自动)";
          }
        }
      }
    }
    message += "<tr><td>APN</td><td>" + apn + "</td></tr>";

    message += "</table>";
  }
  else if (type == "wifi") {
    // WiFi状态查询
    success = true;
    message = "<table class='info-table'>";

    // WiFi连接状态
    String wifiStatus = WiFi.isConnected() ? "已连接" : "未连接";
    message += "<tr><td>连接状态</td><td>" + wifiStatus + "</td></tr>";

    // SSID
    String ssid = WiFi.SSID();
    if (ssid.length() == 0) ssid = "未知";
    message += "<tr><td>当前SSID</td><td>" + ssid + "</td></tr>";

    // 信号强度 RSSI
    int rssi = WiFi.RSSI();
    String rssiStr = String(rssi) + " dBm";
    if (rssi >= -50) rssiStr += " (信号极好)";
    else if (rssi >= -60) rssiStr += " (信号很好)";
    else if (rssi >= -70) rssiStr += " (信号良好)";
    else if (rssi >= -80) rssiStr += " (信号一般)";
    else if (rssi >= -90) rssiStr += " (信号较弱)";
    else rssiStr += " (信号很差)";
    message += "<tr><td>信号强度 (RSSI)</td><td>" + rssiStr + "</td></tr>";

    // IP地址
    message += "<tr><td>IP地址</td><td>" + WiFi.localIP().toString() + "</td></tr>";

    // 网关
    message += "<tr><td>网关</td><td>" + WiFi.gatewayIP().toString() + "</td></tr>";

    // 子网掩码
    message += "<tr><td>子网掩码</td><td>" + WiFi.subnetMask().toString() + "</td></tr>";

    // DNS
    message += "<tr><td>DNS服务器</td><td>" + WiFi.dnsIP().toString() + "</td></tr>";

    // MAC地址
    message += "<tr><td>MAC地址</td><td>" + WiFi.macAddress() + "</td></tr>";

    // BSSID (路由器MAC)
    message += "<tr><td>路由器BSSID</td><td>" + WiFi.BSSIDstr() + "</td></tr>";

    // 信道
    message += "<tr><td>WiFi信道</td><td>" + String(WiFi.channel()) + "</td></tr>";

    message += "</table>";
  }
  else {
    message = "未知的查询类型";
  }

  json += "\"success\":" + String(success ? "true" : "false") + ",";
  json += "\"message\":\"" + jsonEscape(message) + "\"";
  json += "}";

  server.send(200, "application/json", json);
}

// 处理发送短信请求
void handleSendSms() {
  if (!authRequireCsrf()) return;
  if (!simManagerIsReady() || !simManagerSmsReady()) {
    server.send(409, "application/json",
                "{\"success\":false,\"message\":\"SIM 或短信服务尚未就绪\"}");
    return;
  }
  if (esimIsBusy()) {
    server.send(409, "application/json", "{\"success\":false,\"message\":\"eSIM切换中，无法发送短信\"}");
    return;
  }

  String phone = server.arg("phone");
  String content = server.arg("content");

  phone.trim();
  content.trim();

  bool success = false;
  String resultMsg = "";

  if (phone.length() == 0) {
    resultMsg = "错误：请输入目标号码";
  } else if (content.length() == 0) {
    resultMsg = "错误：请输入短信内容";
  } else {
    logCaptureLn(String("网页端发送短信请求"));
    logCaptureLn(String("目标号码: " + phone));
    logCaptureLn(String("短信内容: " + content));

    success = sendSMS(phone.c_str(), content.c_str());
    resultMsg = success ? "运营商已接收发送请求；这不代表对方已经收到" : "短信发送失败，请检查模组状态";
  }

  String json = "{\"success\":" + String(success ? "true" : "false") +
                ",\"message\":\"" + jsonEscape(resultMsg) + "\"}";
  server.send(200, "application/json", json);
}

// 处理Ping请求
void handlePing() {
  if (!authRequireCsrf()) return;
  if (esimIsBusy()) {
    server.send(409, "application/json", "{\"success\":false,\"message\":\"eSIM切换中，无法执行 Ping\"}");
    return;
  }
  if (!modemSupportsPdpContextControl()) {
    server.send(409, "application/json",
                "{\"success\":false,\"message\":\"当前 ML307Y 固件不安全支持 PDP 上下文开关，已禁用 Ping 流量测试\"}");
    return;
  }
  if (!requireModemRouteReady()) return;

  logCaptureLn(String("网页端发起Ping请求"));
  if (!modemAcquireExclusive()) {
    server.send(409, "application/json",
                "{\"success\":false,\"message\":\"模组正在处理其他通信，请稍后重试\"}");
    return;
  }

  // Pending UART data can contain SMS URCs. Always route it through the
  // shared dispatcher instead of discarding it before a diagnostic command.
  checkSerial1URC();

  // 激活PDP上下文（数据连接）
  logCaptureLn(String("激活数据连接(CGACT)..."));
  String activateResp = sendATCommand("AT+CGACT=1,1", 10000);
  logCaptureLn(String("CGACT响应: " + activateResp));

  // 检查激活是否成功（OK或已激活的情况）
  bool networkActivated = (activateResp.indexOf("OK") >= 0);
  if (!networkActivated) {
    logCaptureLn(String("数据连接激活失败，尝试继续执行..."));
  }

  checkSerial1URC();
  delay(500);  // 等待网络稳定

  // 发送MPING命令，ping 8.8.8.8，超时30秒，ping 1次
  Serial1.println("AT+MPING=\"8.8.8.8\",30,1");

  // 等待响应
  unsigned long start = millis();
  String resp = "";
  bool gotOK = false;
  bool gotError = false;
  bool gotPingResult = false;
  String pingResultMsg = "";

  // 等待最多35秒（30秒超时 + 5秒余量）
  while (millis() - start < 35000) {
    while (Serial1.available()) {
      char c = Serial1.read();
      resp += c;
      logCapture(String(c));  // 调试输出
      dispatchSerial1Byte(c, false);

      // 检查是否收到OK
      if (resp.indexOf("OK") >= 0 && !gotOK) {
        gotOK = true;
      }

      // 检查是否收到ERROR
      if (resp.indexOf("+CME ERROR") >= 0 || resp.indexOf("ERROR") >= 0) {
        gotError = true;
        pingResultMsg = "模组返回错误";
        break;
      }

      // 检查是否收到Ping结果URC
      // 成功格式: +MPING: 1,8.8.8.8,32,xxx,xxx
      // 失败格式: +MPING: 2 或其他
      int mpingIdx = resp.indexOf("+MPING:");
      if (mpingIdx >= 0) {
        // 找到换行符确定完整的一行
        int lineEnd = resp.indexOf('\n', mpingIdx);
        if (lineEnd >= 0) {
          String mpingLine = resp.substring(mpingIdx, lineEnd);
          mpingLine.trim();
          logCaptureLn(String("收到MPING结果: " + mpingLine));

          // 解析结果
          // +MPING: <result>[,<ip>,<packet_len>,<time>,<ttl>]
          int colonIdx = mpingLine.indexOf(':');
          if (colonIdx >= 0) {
            String params = mpingLine.substring(colonIdx + 1);
            params.trim();

            // 获取第一个参数（result）
            int commaIdx = params.indexOf(',');
            String resultStr;
            if (commaIdx >= 0) {
              resultStr = params.substring(0, commaIdx);
            } else {
              resultStr = params;
            }
            resultStr.trim();
            int result = resultStr.toInt();

            gotPingResult = true;

            // result=0或1都表示成功（不同模组可能返回不同值）
            // 如果有完整的响应参数（IP、时间等），也视为成功
            bool pingSuccess = (result == 0 || result == 1) || (params.indexOf(',') >= 0 && params.length() > 5);

            if (pingSuccess) {
              // 成功，解析详细信息
              // 格式: 0/1,"8.8.8.8",16,时间,TTL
              int idx1 = params.indexOf(',');
              if (idx1 >= 0) {
                String rest = params.substring(idx1 + 1);
                // 处理IP地址（可能带引号）
                String ip;
                int idx2;
                if (rest.startsWith("\"")) {
                  // 带引号的IP
                  int quoteEnd = rest.indexOf('\"', 1);
                  if (quoteEnd >= 0) {
                    ip = rest.substring(1, quoteEnd);
                    idx2 = rest.indexOf(',', quoteEnd);
                  } else {
                    idx2 = rest.indexOf(',');
                    ip = rest.substring(0, idx2);
                  }
                } else {
                  idx2 = rest.indexOf(',');
                  ip = rest.substring(0, idx2);
                }

                if (idx2 >= 0) {
                  rest = rest.substring(idx2 + 1);
                  int idx3 = rest.indexOf(',');  // packet_len后
                  if (idx3 >= 0) {
                    rest = rest.substring(idx3 + 1);
                    int idx4 = rest.indexOf(',');  // time后
                    String timeStr, ttlStr;
                    if (idx4 >= 0) {
                      timeStr = rest.substring(0, idx4);
                      ttlStr = rest.substring(idx4 + 1);
                    } else {
                      timeStr = rest;
                      ttlStr = "N/A";
                    }
                    timeStr.trim();
                    ttlStr.trim();
                    pingResultMsg = "目标: " + ip + ", 延迟: " + timeStr + "ms, TTL: " + ttlStr;
                  }
                }
              }
              if (pingResultMsg.length() == 0) {
                pingResultMsg = "Ping成功";
              }
            } else {
              // 失败
              pingResultMsg = "Ping超时或目标不可达 (错误码: " + String(result) + ")";
            }
            break;
          }
        }
      }
    }

    if (gotError || gotPingResult) break;
    server.handleClient();
  }

  logCaptureLn(String("\nPing操作完成"));

  // 关闭数据连接以节省流量
  logCaptureLn(String("关闭PDP上下文(CGACT=0)..."));
  String deactivateResp = sendATCommand("AT+CGACT=0,1", 5000);
  logCaptureLn(String("CGACT关闭响应: " + deactivateResp));
  modemReleaseExclusive();

  // 构建JSON响应
  String json = "{";
  if (gotPingResult && pingResultMsg.indexOf("延迟") >= 0) {
    json += "\"success\":true,";
    json += "\"message\":\"" + pingResultMsg + "\"";
  } else if (gotError) {
    json += "\"success\":false,";
    json += "\"message\":\"" + pingResultMsg + "\"";
  } else if (gotPingResult) {
    json += "\"success\":false,";
    json += "\"message\":\"" + pingResultMsg + "\"";
  } else {
    json += "\"success\":false,";
    json += "\"message\":\"操作超时，未收到Ping结果\"";
  }
  json += "}";

  server.send(200, "application/json", json);
}






// 处理日志查询请求 — 返回环形缓冲区中的日志行
void handleLog() {
  if (!checkAuth()) return;

  String json = "[";
  int total = logBufCount;
  int start = total < LOG_BUF_SIZE ? 0 : logBufIdx;
  for (int i = 0; i < total; i++) {
    int pos = (start + i) % LOG_BUF_SIZE;
    if (i > 0) json += ",";
    json += "\"" + jsonEscape(logBuffer[pos]) + "\"";
  }
  json += "]";
  server.send(200, "application/json", json);
}

// 模组控制命令
void handleModem() {
  if (!authRequireCsrf()) return;
  if (esimIsBusy()) {
    server.send(409, "application/json", "{\"success\":false,\"message\":\"eSIM切换中，模组操作已锁定\"}");
    return;
  }
  if (!requireModemRouteReady()) return;

  // 防止重入：modemInit() 内部会调 server.handleClient()，
  // 若浏览器超时重试会导致嵌套调用，最终拖垮 WiFi
  static bool busy = false;
  if (busy) {
    server.send(429, "application/json", "{\"success\":false,\"message\":\"模组正忙，请稍后重试\"}");
    return;
  }

  String action = server.arg("action");
  // Reject before taking the flag: returning with busy set would block every later
  // modem action (including the hard-reset recovery) until the next reboot.
  if ((action == "restart" || action == "hardreset") && !requirePostMethod()) return;
  busy = true;
  String json = "{";
  bool success = false;
  String message = "";

  if (action == "restart") {
    // AT 软重启 — 先响应浏览器再初始化，防止浏览器超时重试
    logCaptureLn(String("网页端请求软重启模组..."));
    server.send(200, "application/json", "{\"success\":true,\"message\":\"正在软重启模组，请等待约 15 秒后刷新页面\"}");
    String resp = sendATCommand("AT+CFUN=1,1", 15000);
    success = (resp.indexOf("OK") >= 0);
    message = success ? "模组软重启成功" : "软重启失败";
    logCaptureLn(String(message + ": " + resp));
    if (success) modemInit();
    busy = false;
    return;
  }
  else if (action == "hardreset") {
    // EN 引脚断电重启（内部已调用 modemInit()）
    logCaptureLn(String("网页端请求硬重启模组..."));
    server.send(200, "application/json", "{\"success\":true,\"message\":\"正在重新上电识别 SIM，请等待约 30–60 秒\"}");
    resetModule();
    busy = false;
    return;
  }
  else if (action == "signal") {
    logCaptureLn(String("网页端查询信号: AT+CSQ"));
    String resp = sendATCommand("AT+CSQ", 3000);
    int csqIdx = resp.indexOf("+CSQ:");
    if (csqIdx >= 0) {
      String csqLine = resp.substring(csqIdx);
      csqLine = csqLine.substring(0, csqLine.indexOf('\n'));
      csqLine.trim();
      int commaIdx = csqLine.indexOf(',');
      if (commaIdx >= 0) {
        int rssi = csqLine.substring(csqLine.indexOf(':') + 1, commaIdx).toInt();
        int ber = csqLine.substring(commaIdx + 1).toInt();
        if (rssi == 99) {
          message = "RSSI: 未知, CSQ: 99, BER: " + String(ber);
        } else {
          int dbm = -113 + rssi * 2;
          String quality;
          if (rssi >= 19) quality = "优秀";
          else if (rssi >= 14) quality = "良好";
          else if (rssi >= 10) quality = "一般";
          else if (rssi >= 5) quality = "较差";
          else quality = "很差";
          message = "RSSI: " + String(dbm) + " dBm (" + quality +
                    "), CSQ: " + String(rssi) + ", BER: " + String(ber);
        }
        success = true;
      }
    }
    if (!success) message = "无法获取信号: " + resp;
  }
  else if (action == "operator") {
    logCaptureLn(String("网页端查询运营商: AT+COPS?"));
    String resp = sendATCommand("AT+COPS?", 5000);
    int copsIdx = resp.indexOf("+COPS:");
    if (copsIdx >= 0) {
      String copsLine = resp.substring(copsIdx);
      copsLine = copsLine.substring(0, copsLine.indexOf('\n'));
      copsLine.trim();
      int q1 = copsLine.indexOf('"');
      int q2 = copsLine.indexOf('"', q1 + 1);
      if (q1 >= 0 && q2 >= 0) {
        message = copsLine.substring(q1 + 1, q2);
        success = true;
      } else {
        message = copsLine;
        success = true;
      }
    }
    if (!success) message = "无法获取运营商: " + resp;
  }
  else if (action == "imei") {
    logCaptureLn(String("网页端查询IMEI: AT+GSN"));
    String resp = sendATCommand("AT+GSN", 3000);
    resp.trim();
    int okIdx = resp.lastIndexOf("OK");
    if (okIdx > 0) resp = resp.substring(0, okIdx);
    int gsnIdx = resp.indexOf("AT+GSN");
    if (gsnIdx >= 0) resp = resp.substring(gsnIdx + 6);
    resp.trim();
    if (resp.length() > 0) {
      message = resp;
      success = true;
    } else {
      message = "无法获取 IMEI";
    }
  }
  else {
    message = "未知操作: " + action;
  }

  json += "\"success\":" + String(success ? "true" : "false") + ",";
  json += "\"message\":\"" + jsonEscape(message) + "\"";
  json += "}";
  busy = false;
  server.send(200, "application/json", json);
}

// WiFi 重启
void handleWifi() {
  if (!authRequireCsrf()) return;

  static bool busy = false;
  if (busy) {
    server.send(429, "application/json", "{\"success\":false,\"message\":\"WiFi正忙，请稍后重试\"}");
    return;
  }
  busy = true;

  String action = server.arg("action");
  if (action == "restart" && wifiModeHasAp()) {
    // 热点模式下不能走 wifiConnectAll()：它会先切成纯 STA 关掉热点，
    // 路由器没恢复时，连着热点的手机要等几分钟热点才会重新出现。
    if (!hasSavedWifi()) {
      server.send(200, "application/json",
                  "{\"success\":false,\"message\":\"还没有保存任何 WiFi，热点保持开启，请先在配网页添加\"}");
    } else if (apRetry.stage == AP_RETRY_CLOSING) {
      // 已经连上路由器、热点正在倒计时关闭：什么都不用做
      server.send(200, "application/json",
                  "{\"success\":true,\"message\":\"已连上路由器，热点会在几秒内自动关闭\"}");
    } else {
      // 退避清零：即使当前这一轮（扫描/连接中）失败，下一轮也只等最短间隔
      apRetry.backoffMs = WIFI_AP_RETRY_BACKOFF_MS;
      apRetry.blindWaitMs = 0;  // 手动重试同样解除隐藏网络盲连冷却
      if (apRetry.stage == AP_RETRY_WAITING) apRetrySchedule(0);
      const char *msg;
      if (wifiTestJob.active) {
        // 连接测试期间 wifiMaintenanceLoop 不跑重试，测试结束后才会开始
        msg = "{\"success\":true,\"message\":\"正在进行连接测试，测试结束后立即重试已保存的 WiFi；热点保持开启\"}";
      } else if (apRetry.stage == AP_RETRY_WAITING) {
        msg = "{\"success\":true,\"message\":\"已立即在后台重试已保存的 WiFi，热点保持开启；连上后热点会自动关闭\"}";
      } else {
        msg = "{\"success\":true,\"message\":\"正在后台重试已保存的 WiFi，热点保持开启；连上后热点会自动关闭\"}";
      }
      logCaptureLn(String("网页端请求重启WiFi：热点保持开启，在后台重试已保存的 WiFi"));
      server.send(200, "application/json", msg);
    }
  } else if (action == "restart") {
    logCaptureLn(String("网页端请求重启WiFi..."));
    server.send(200, "application/json", "{\"success\":true,\"message\":\"WiFi 正在重启，请等待约 15 秒后刷新页面\"}");
    if (wifiConnectAll()) {
      logCaptureLn(String("WiFi 重连成功, IP: " + WiFi.localIP().toString()));
    } else {
      logCaptureLn(String("WiFi 重连失败，将在后台持续尝试"));
    }
  } else {
    server.send(200, "application/json", "{\"success\":false,\"message\":\"未知操作\"}");
  }
  busy = false;
}
