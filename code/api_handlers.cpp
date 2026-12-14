#include "api_handlers.h"

#include "auth.h"
#include "config.h"
#include "esim_manager.h"
#include "health_policy.h"
#include "modem.h"
#include "operator_manager.h"
#include "ota_manager.h"
#include "push.h"
#include "sim_manager.h"
#include "sms_process.h"
#include "sms_store.h"
#include "web_handlers.h"

#include <esp_system.h>

namespace {

const char* resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt_watchdog";
    case ESP_RST_TASK_WDT: return "task_watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    case ESP_RST_USB: return "usb";
    case ESP_RST_JTAG: return "jtag";
    case ESP_RST_EFUSE: return "efuse";
    case ESP_RST_PWR_GLITCH: return "power_glitch";
    case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
    default: return "unknown";
  }
}

enum OutboundSmsState {
  OUTBOUND_IDLE,
  OUTBOUND_QUEUED,
  OUTBOUND_SENDING,
  OUTBOUND_SUCCESS,
  OUTBOUND_FAILED
};

OutboundSmsState outboundSmsState = OUTBOUND_IDLE;
String outboundSmsPhone;
String outboundSmsContent;
String outboundSmsMessage = "尚未提交短信";
unsigned long outboundSmsUpdatedAt = 0;
bool outboundSmsProcessing = false;

const char* outboundSmsStateName() {
  switch (outboundSmsState) {
    case OUTBOUND_QUEUED: return "queued";
    case OUTBOUND_SENDING: return "sending";
    case OUTBOUND_SUCCESS: return "success";
    case OUTBOUND_FAILED: return "failed";
    default: return "idle";
  }
}

bool outboundSmsBusyInternal() {
  return outboundSmsState == OUTBOUND_QUEUED || outboundSmsState == OUTBOUND_SENDING;
}

String outboundSmsJson() {
  return "{\"ok\":true,\"state\":\"" + String(outboundSmsStateName()) +
         "\",\"busy\":" + String(outboundSmsBusyInternal() ? "true" : "false") +
         ",\"success\":" + String(outboundSmsState == OUTBOUND_SUCCESS ? "true" : "false") +
         ",\"message\":\"" + jsonEscape(outboundSmsMessage) + "\",\"updatedAt\":" +
         String(outboundSmsUpdatedAt / 1000) + "}";
}

bool validSmsPhone(const String& phone) {
  if (phone.length() < 3 || phone.length() > 24) return false;
  for (size_t i = 0; i < phone.length(); ++i) {
    char c = phone.charAt(i);
    if (c == '+' && i == 0) continue;
    if (!isDigit(c)) return false;
  }
  return true;
}

// Byte-limited prefix that never splits a UTF-8 sequence (String::substring
// counts bytes, so a plain cut can leave invalid UTF-8 in NVS and notifications).
String utf8Prefix(const String &value, size_t maxBytes) {
  if (value.length() <= maxBytes) return value;
  size_t end = maxBytes;
  while (end > 0 && (static_cast<uint8_t>(value[end]) & 0xC0) == 0x80) --end;
  return value.substring(0, end);
}

void handleApiStatus() {
  if (!authRequire()) return;
  int enabledPush = 0;
  for (int i = 0; i < MAX_PUSH_CHANNELS; ++i) {
    if (config.pushChannels[i].enabled) enabledPush++;
  }
  String activeProfile = esimActiveProfileLabel();
  String esimSupportedJson = !esimCapabilityKnown()
                                 ? "null"
                                 : (esimIsSupported() ? "true" : "false");
  String networkOperator = operatorCurrentLabel();
  String networkPlmn = operatorCurrentNumeric();
  int networkAct = operatorCurrentAct();
  String networkActName = operatorCurrentActName();
  if (!simManagerIsPresent()) {
    activeProfile = "";
    networkOperator = "";
    networkPlmn = "";
    networkAct = -1;
    networkActName = "未知";
  }
  bool signalKnown = simManagerIsPresent() && simManagerSignalKnown();
  bool rsrqKnown = signalKnown && simManagerSignalRsrqKnown();
  String rsrpJson = signalKnown ? String(simManagerSignalRsrpDbm()) : String("null");
  String rsrpRawJson = signalKnown ? String(simManagerSignalRsrpRaw()) : String("null");
  String rsrqJson = rsrqKnown
                        ? String(simManagerSignalRsrqTenthsDb() / 10.0f, 1)
                        : String("null");
  unsigned long signalUpdatedAt = signalKnown ? simManagerSignalUpdatedAt() : 0;
  unsigned long signalAge = signalKnown ? millis() - signalUpdatedAt : 0;
  SmsCarrierSupport smsCarrierSupport = modemSmsCarrierSupport();
  bool smsAvailable = simManagerIsReady() && simManagerSmsReady() &&
                      !modemSmsCarrierBlocked();
  String smsCarrierMessage = modemSmsCarrierMessage();
  const uint32_t heapTotal = ESP.getHeapSize();
  const uint32_t heapFree = ESP.getFreeHeap();
  const uint32_t heapMin = ESP.getMinFreeHeap();
  const uint32_t heapLargest = ESP.getMaxAllocHeap();
  const bool storageReady = smsStoreIsReady();
  const size_t storageTotal = smsStoreStorageTotal();
  const size_t storageUsed = smsStoreStorageUsed();
  const size_t otaPartitionSize = otaManagerPartitionSize();
  const bool partitionLayoutCompatible = otaManagerPartitionLayoutCompatible();
  const healthpolicy::Snapshot healthSnapshot = {
      heapTotal, heapFree, heapMin, heapLargest, storageReady};
  const healthpolicy::Level healthLevel = healthpolicy::evaluate(healthSnapshot);
  const uint8_t heapUsedPercent = healthpolicy::usedPercent(
      heapTotal > heapFree ? heapTotal - heapFree : 0, heapTotal);
  const uint8_t heapFragmentation =
      healthpolicy::fragmentationPercent(heapFree, heapLargest);
  const uint8_t storageUsedPercent = healthpolicy::usedPercent(storageUsed, storageTotal);
  String displayPhone;
  const simpolicy::PhoneSource displayPhoneSource = simManagerDisplayPhone(displayPhone);
  String json;
  json.reserve(2500);
  json = "{\"ok\":true,\"firmware\":\"" FIRMWARE_VERSION "\",\"uptime\":" + String(millis() / 1000) +
         ",\"heap\":" + String(heapFree) + ",\"epoch\":" + String(static_cast<unsigned long>(time(nullptr))) +
         ",\"wifi\":{\"connected\":" + String(WiFi.isConnected() ? "true" : "false") +
         ",\"ssid\":\"" + jsonEscape(WiFi.SSID()) + "\",\"rssi\":" + String(WiFi.RSSI()) +
         ",\"ip\":\"" + WiFi.localIP().toString() + "\",\"apMode\":" +
         String(wifiProvisioningMode() ? "true" : "false") + ",\"retry\":" + wifiApRetryJson() +
         "},\"health\":{\"state\":\"" +
         String(healthpolicy::levelName(healthLevel)) + "\",\"heapTotal\":" + String(heapTotal) +
         ",\"heapFree\":" + String(heapFree) + ",\"heapMin\":" + String(heapMin) +
         ",\"heapLargest\":" + String(heapLargest) + ",\"heapUsedPercent\":" +
         String(heapUsedPercent) + ",\"fragmentationPercent\":" + String(heapFragmentation) +
         ",\"partitionLayoutCompatible\":" +
         String(partitionLayoutCompatible ? "true" : "false") +
         ",\"otaPartitionSize\":" + String(static_cast<unsigned long>(otaPartitionSize)) +
         ",\"expectedOtaPartitionSize\":" +
         String(static_cast<unsigned long>(otaManagerExpectedPartitionSize())) +
         ",\"storageReady\":" + String(storageReady ? "true" : "false") +
         ",\"storageTotal\":" + String(static_cast<unsigned long>(storageTotal)) +
         ",\"storageUsed\":" + String(static_cast<unsigned long>(storageUsed)) +
         ",\"storageUsedPercent\":" + String(storageUsedPercent) + ",\"resetReason\":\"" +
         String(resetReasonName(esp_reset_reason())) + "\"},\"modem\":{\"ready\":" +
         String(modemReady ? "true" : "false") + ",\"model\":\"" + jsonEscape(detectedModemModel) +
         "\",\"family\":\"" + jsonEscape(detectedModemFamily) +
         "\",\"supported\":" + String(modemModelSupported() ? "true" : "false") +
         ",\"firmware\":\"" + jsonEscape(detectedModemFirmware) +
         "\",\"smsDelivery\":\"" + jsonEscape(modemSmsDeliveryMode()) + "\",\"operator\":\"" +
         jsonEscape(networkOperator) + "\",\"busy\":" +
         String(modemIsBusy() ? "true" : "false") +
         ",\"plmn\":\"" + jsonEscape(networkPlmn) + "\",\"act\":" + String(networkAct) +
         ",\"actName\":\"" + jsonEscape(networkActName) + "\"" +
         ",\"registration\":\"" + String(modemReady ? "已注册" : "未注册") +
         "\",\"rsrp\":" + rsrpJson + ",\"rsrq\":" + rsrqJson +
         ",\"signal\":{\"known\":" + String(signalKnown ? "true" : "false") +
         ",\"metric\":\"RSRP\",\"dbm\":" + rsrpJson + ",\"raw\":" + rsrpRawJson +
         ",\"rsrq\":" + rsrqJson + ",\"updatedAt\":" + String(signalUpdatedAt) +
         ",\"ageMs\":" + String(signalAge) + "}},\"sim\":{\"state\":\"" + simManagerStateName() +
         "\",\"known\":" + String(simManagerIsKnown() ? "true" : "false") +
         ",\"present\":" + String(simManagerIsPresent() ? "true" : "false") +
         ",\"ready\":" + String(simManagerIsReady() ? "true" : "false") +
         ",\"smsReady\":" + String(simManagerSmsReady() ? "true" : "false") +
         ",\"phoneNumber\":\"" + jsonEscape(displayPhone) + "\",\"phoneSource\":\"" +
         simpolicy::phoneSourceName(displayPhoneSource) + "\"" +
         ",\"homePlmn\":\"" + jsonEscape(simManagerHomePlmn()) + "\"" +
         ",\"registrationCode\":" + String(simManagerRegistrationStatus()) +
         ",\"roaming\":" + String(simManagerIsRoaming() ? "true" : "false") +
         ",\"iccidTail\":\"" + jsonEscape(simManagerIccidTail()) + "\"" +
         ",\"mode\":\"" + String(esimModeName()) + "\",\"esimSupported\":" +
         esimSupportedJson +
         ",\"message\":\"" + jsonEscape(simManagerMessage()) +
         "\",\"cpin\":\"" + jsonEscape(simManagerLastCpinResponse()) +
         "\",\"generation\":" + String(simManagerGeneration()) +
         ",\"changedAt\":" + String(simManagerChangedAt()) + ",\"profile\":\"" +
         jsonEscape(activeProfile) + "\",\"name\":\"" + jsonEscape(activeProfile) +
         "\",\"profileName\":\"" + jsonEscape(activeProfile) + "\"},\"sms\":{\"ready\":" +
         String(simManagerSmsReady() ? "true" : "false") + ",\"available\":" +
         String(smsAvailable ? "true" : "false") + ",\"carrierSupport\":\"" +
         String(smsCarrierSupportName(smsCarrierSupport)) + "\",\"message\":\"" +
         jsonEscape(smsCarrierMessage) + "\",\"stored\":" + String(smsStoreCount()) +
         ",\"unread\":" + String(smsStoreUnread()) + ",\"capacity\":50},\"push\":{\"enabled\":" +
         String(enabledPush) + pushHealthJsonFields() + "},\"job\":" + esimJobJson() +
         ",\"outboundSms\":" + outboundSmsJson() + "}";
  sendJsonResponse(200, json);
}

void handleApiSmsList() {
  if (!authRequire()) return;
  String messages = smsStoreListJson();
  String json = "{\"ok\":true,\"count\":" + String(smsStoreCount()) + ",\"unread\":" +
                String(smsStoreUnread()) + ",\"capacity\":50,\"messages\":" + messages + "}";
  sendJsonResponse(200, json);
}

uint32_t requestId() {
  String value = server.arg("id");
  if (!value.length() || value.length() > 10) return 0;
  for (size_t i = 0; i < value.length(); ++i) {
    if (!isDigit(value[i])) return 0;
  }
  return static_cast<uint32_t>(strtoul(value.c_str(), nullptr, 10));
}

void handleApiSmsRead() {
  if (!authRequireCsrf()) return;
  uint32_t id = requestId();
  if (!id || !smsStoreMarkRead(id)) {
    sendJsonResponse(404, "{\"ok\":false,\"error\":\"not_found\"}");
    return;
  }
  sendJsonResponse(200, "{\"ok\":true}");
}

void handleApiSmsDelete() {
  if (!authRequireCsrf()) return;
  uint32_t id = requestId();
  if (!id || !smsStoreDelete(id)) {
    sendJsonResponse(404, "{\"ok\":false,\"error\":\"not_found\"}");
    return;
  }
  sendJsonResponse(200, "{\"ok\":true}");
}

void handleApiSmsClear() {
  if (!authRequireCsrf()) return;
  if (!smsStoreClear()) {
    sendJsonResponse(500, "{\"ok\":false,\"error\":\"storage\"}");
    return;
  }
  sendJsonResponse(200, "{\"ok\":true}");
}

void handleApiEsimProfiles() {
  if (!authRequire()) return;
  if (!simManagerIsReady()) {
    sendJsonResponse(200, esimProfilesJson());
    return;
  }
  if (modemIsBusy()) {
    if (esimProfilesLoaded()) {
      sendJsonResponse(200, esimProfilesJson());
      return;
    }
    sendJsonResponse(503, "{\"ok\":false,\"error\":\"modem_busy\",\"message\":\"模组正在初始化，请稍后重试\"}");
    return;
  }
  if (!esimProfilesLoaded() && !esimIsBusy()) {
    String error;
    if (!esimRefreshProfiles(error)) {
      if (esimCapabilityKnown() && !esimIsSupported()) {
        sendJsonResponse(200, esimProfilesJson());
        return;
      }
      sendJsonResponse(503, "{\"ok\":false,\"error\":\"esim\",\"message\":\"" + jsonEscape(error) + "\"}");
      return;
    }
  }
  sendJsonResponse(200, esimProfilesJson());
}

void handleApiEsimRefresh() {
  if (!authRequireCsrf()) return;
  if (!simManagerIsReady()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"sim_not_ready\",\"message\":\"SIM 尚未就绪\"}");
    return;
  }
  if (modemIsBusy()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"modem_busy\",\"message\":\"模组正在处理其他通信，请稍后重试\"}");
    return;
  }
  esimManagerResetCapability();
  String error;
  if (!esimRefreshProfiles(error)) {
    if (esimCapabilityKnown() && !esimIsSupported()) {
      sendJsonResponse(200, esimProfilesJson());
      return;
    }
    sendJsonResponse(503, "{\"ok\":false,\"error\":\"esim\",\"message\":\"" + jsonEscape(error) + "\"}");
    return;
  }
  sendJsonResponse(200, esimProfilesJson());
}

void handleApiEsimSwitch() {
  if (!authRequireCsrf()) return;
  if (!simManagerIsReady()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"sim_not_ready\",\"message\":\"SIM 尚未就绪\"}");
    return;
  }
  if (modemIsBusy()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"modem_busy\",\"message\":\"模组正在处理其他通信，请稍后重试\"}");
    return;
  }
  String id = server.arg("id");
  if (id.length() != 32) {
    sendJsonResponse(400, "{\"ok\":false,\"error\":\"invalid_profile\"}");
    return;
  }
  String message;
  if (!esimStartSwitch(id, message)) {
    sendJsonResponse(esimIsBusy() ? 409 : 400,
             "{\"ok\":false,\"message\":\"" + jsonEscape(message) + "\"}");
    return;
  }
  sendJsonResponse(202, "{\"ok\":true,\"message\":\"" + jsonEscape(message) + "\",\"job\":" + esimJobJson() + "}");
}

void handleApiEsimEid() {
  if (!authRequire()) return;
  if (!simManagerIsReady()) {
    sendJsonResponse(200, "{\"ok\":true,\"eid\":\"\"}");
    return;
  }
  if (esimCapabilityKnown() && !esimIsSupported()) {
    sendJsonResponse(200, "{\"ok\":true,\"supported\":false,\"mode\":\"physical\",\"eid\":\"\",\"message\":\"实体 SIM 没有 EID\"}");
    return;
  }
  if (modemIsBusy()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"modem_busy\",\"message\":\"模组正在处理其他通信，请稍后重试\"}");
    return;
  }
  String error;
  String eid = esimGetEid(error);
  if (!eid.length()) {
    if (esimCapabilityKnown() && !esimIsSupported()) {
      sendJsonResponse(200, "{\"ok\":true,\"supported\":false,\"mode\":\"physical\",\"eid\":\"\",\"message\":\"实体 SIM 没有 EID\"}");
      return;
    }
    sendJsonResponse(503, "{\"ok\":false,\"error\":\"esim\",\"message\":\"" + jsonEscape(error) + "\"}");
    return;
  }
  sendJsonResponse(200, "{\"ok\":true,\"eid\":\"" + jsonEscape(eid) + "\"}");
}

void handleApiEsimDelete() {
  if (!authRequireCsrf()) return;
  if (!simManagerIsReady()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"sim_not_ready\",\"message\":\"SIM 尚未就绪\"}");
    return;
  }
  if (modemIsBusy()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"modem_busy\",\"message\":\"模组正在处理其他通信，请稍后重试\"}");
    return;
  }
  String id = server.arg("id");
  if (id.length() != 32) {
    sendJsonResponse(400, "{\"ok\":false,\"error\":\"invalid_profile\"}");
    return;
  }
  String message;
  if (!esimDeleteProfile(id, message)) {
    sendJsonResponse(400, "{\"ok\":false,\"message\":\"" + jsonEscape(message) + "\"}");
    return;
  }
  sendJsonResponse(200, "{\"ok\":true,\"message\":\"Profile 已删除\"}");
}

void handleApiOperatorGet() {
  if (!authRequire()) return;
  sendJsonResponse(200, operatorManagerJson());
}

void handleApiOperatorScan() {
  if (!authRequireCsrf()) return;
  String message;
  if (!operatorManagerStartScan(message)) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"" + jsonEscape(message) + "\"}");
    return;
  }
  sendJsonResponse(202, operatorManagerJson());
}

void handleApiOperatorSelect() {
  if (!authRequireCsrf()) return;
  String numeric = server.arg("numeric");
  numeric.trim();
  String actText = server.arg("act");
  if (!actText.length() || actText.length() > 2) {
    sendJsonResponse(400, "{\"ok\":false,\"message\":\"网络制式参数无效\"}");
    return;
  }
  for (size_t i = 0; i < actText.length(); ++i) {
    if (!isDigit(actText[i])) {
      sendJsonResponse(400, "{\"ok\":false,\"message\":\"网络制式参数无效\"}");
      return;
    }
  }
  String message;
  if (!operatorManagerStartSelect(numeric, actText.toInt(), message)) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"" + jsonEscape(message) + "\"}");
    return;
  }
  sendJsonResponse(202, operatorManagerJson());
}

void handleApiOperatorAuto() {
  if (!authRequireCsrf()) return;
  String message;
  if (!operatorManagerStartAuto(message)) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"" + jsonEscape(message) + "\"}");
    return;
  }
  sendJsonResponse(202, operatorManagerJson());
}

void handleApiWifiPost() {
  if (!authRequireCsrf()) return;
  if (server.hasArg("clearAll")) {
    // 连同 IP 记忆(ip/gw/mask/dns)一起清空;saveConfig 会删除空槽位的全部键
    for (int i = 0; i < WIFI_NETS_MAX; ++i) config.wifiNets[i] = WifiNet();
    // Only key removals: this fails only when NVS cannot be opened, and then nothing changed.
    if (!saveWifiConfig()) {
      loadConfig();  // keep RAM equal to what survives a reboot
      sendJsonResponse(500, "{\"ok\":false,\"error\":\"storage_error\",\"message\":\"设备存储无法打开，WiFi 未清空\"}");
      return;
    }
    sendJsonResponse(200, "{\"ok\":true,\"message\":\"已清空全部WiFi，重启后设备开启配置热点 sms-forwarder\"}");
    delay(800);
    ESP.restart();
    return;
  }
  bool anySsid = false;
  WifiNet updated[WIFI_NETS_MAX];
  for (int i = 0; i < WIFI_NETS_MAX; ++i) {
    String ssid = server.arg("wifiSsid" + String(i));
    String pass = server.arg("wifiPass" + String(i));
    ssid.trim();
    if (ssid.length() > 32 || pass.length() > 64) {
      sendJsonResponse(400, "{\"ok\":false,\"message\":\"WiFi 名称或密码长度无效\"}");
      return;
    }
    if (ssid.length() > 0) {
      anySsid = true;
      for (int k = 0; k < WIFI_NETS_MAX; ++k) {
        if (config.wifiNets[k].ssid != ssid) continue;
        if (pass.length() == 0) pass = config.wifiNets[k].pass;  // 同名网络未填密码时保留旧密码
        // 同名网络沿用 IP 记忆(按名称匹配,调整顺序或增删其他网络都不影响);
        // 只改密码也保留,网关/掩码对不上时 wifiApplyStableIp 会自动重学
        updated[i].ip = config.wifiNets[k].ip;
        updated[i].gw = config.wifiNets[k].gw;
        updated[i].mask = config.wifiNets[k].mask;
        updated[i].dns = config.wifiNets[k].dns;
        break;
      }
    }
    updated[i].ssid = ssid;
    updated[i].pass = pass;
  }
  if (!anySsid) {
    sendJsonResponse(400, "{\"ok\":false,\"message\":\"至少需要填写一个 WiFi 名称\"}");
    return;
  }
  for (int i = 0; i < WIFI_NETS_MAX; ++i) config.wifiNets[i] = updated[i];
  if (!saveWifiConfig()) {
    // Not atomic: slots written before the failure stay stored. Reload so RAM (and the
    // next /api/config) shows what a reboot would use.
    loadConfig();
    sendJsonResponse(500, "{\"ok\":false,\"error\":\"storage_full\",\"message\":\"设备存储空间不足，WiFi 列表可能只保存了一部分，设备不会重启；请核对 WiFi 列表\"}");
    return;
  }
  sendJsonResponse(200, "{\"ok\":true,\"message\":\"WiFi 已保存，设备即将重启并按主备顺序连接\"}");
  delay(800);
  ESP.restart();
}

void handleApiWifiScan() {
  if (!authRequire()) return;
  if (server.hasArg("refresh")) {
    String message;
    if (!wifiStartScan(message)) {
      sendJsonResponse(409, "{\"ok\":false,\"message\":\"" + jsonEscape(message) + "\"}");
      return;
    }
    sendJsonResponse(202, wifiScanStatusJson());
    return;
  }
  sendJsonResponse(200, wifiScanStatusJson());
}

void handleApiWifiTestPost() {
  if (!authRequireCsrf()) return;
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  ssid.trim();
  if (!pass.length() && ssid.length()) {
    for (int i = 0; i < WIFI_NETS_MAX; ++i) {
      if (config.wifiNets[i].ssid == ssid) {
        pass = config.wifiNets[i].pass;
        break;
      }
    }
  }
  String message;
  if (!wifiStartConnectionTest(ssid, pass, message)) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"" + jsonEscape(message) + "\"}");
    return;
  }
  sendJsonResponse(202, wifiConnectionTestJson());
}

void handleApiWifiTestGet() {
  if (!authRequire()) return;
  sendJsonResponse(200, wifiConnectionTestJson());
}

void handleApiReboot() {
  if (!authRequireCsrf()) return;
  sendJsonResponse(200, "{\"ok\":true,\"message\":\"设备正在重启，约 40 秒后恢复\"}");
  delay(800);
  ESP.restart();
}

// Same form as a received SMS (sms_process.cpp currentSmsArrivalTimestamp): UTC
// ISO-8601, or empty ("时间未知") while the clock is not synchronised.
String sampleTimestamp() {
  time_t now = time(nullptr);
  if (now < 1577836800) return String();
  struct tm utc = {};
  gmtime_r(&now, &utc);
  char formatted[21] = {};
  if (strftime(formatted, sizeof(formatted), "%Y-%m-%dT%H:%M:%SZ", &utc) != 20) return String();
  return String(formatted);
}

void handleApiPushPreview() {
  if (!authRequire()) return;
  const auto context = notificationContext();
  const String timestamp = sampleTimestamp();
  const char* sender = "+8613800138000";
  const char* message = "这是一条通知样例。实际通知会显示收到的短信原文。";
  const auto title = pushprotocol::notificationTitle(sender, context);
  const auto body = pushprotocol::notificationText(sender, message, timestamp.c_str(), context);
  const auto builtin = pushprotocol::notificationDefaultText(sender, message, timestamp.c_str(), context);
  auto field = [](const char* name, const std::string& value) {
    return String("\"") + name + "\":\"" + jsonEscape(String(value.c_str())) + "\"";
  };
  // template + vars let the editor render unsaved edits locally with the same values.
  String json = "{\"ok\":true,\"sample\":true,\"custom\":" +
      String(config.notifyTemplate.length() ? "true" : "false") + "," +
      field("template", config.notifyTemplate.c_str()) + "," +
      field("title", title) + "," + field("text", body) + "," +
      field("defaultText", builtin) + ",\"maxTemplateBytes\":" +
      String(static_cast<unsigned>(pushprotocol::kMaxTextTemplateBytes)) + ",\"maxRenderedBytes\":" +
      String(static_cast<unsigned>(pushprotocol::kMaxRenderedTextBytes)) + ",\"vars\":{";
  bool first = true;
  for (const auto& var : pushprotocol::templateFields(sender, message, timestamp.c_str(), context, builtin)) {
    if (!first) json += ",";
    first = false;
    json += field(var.first, var.second);
  }
  json += "}}";
  sendJsonResponse(200, json);
}

void handleApiPushTest() {
  if (!authRequire()) return;
  if (WiFi.status() != WL_CONNECTED) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"WiFi 未连接\"}");
    return;
  }
  String ch = server.arg("channel");
  const String timestamp = sampleTimestamp();  // Same {timestamp} form as real SMS.
  const auto context = notificationContext(true, true);
  const char* testMessage = "这是一条通知测试，用于核对接收号码、SIM 与设备信息。";
  if (ch == "email") {
    bool emailOk = config.smtpServer.length() > 0 && config.smtpUser.length() > 0 &&
                   config.smtpPass.length() > 0 && config.smtpSendTo.length() > 0;
    if (!emailOk) {
      sendJsonResponse(400, "{\"ok\":false,\"message\":\"邮件通知未配置\"}");
      return;
    }
    const auto subject = pushprotocol::notificationTitle("设备测试", context);
    const auto body = pushprotocol::notificationText("设备测试", testMessage, timestamp.c_str(), context);
    if (!sendEmailNotification(subject.c_str(), body.c_str())) {
      sendJsonResponse(502, "{\"ok\":false,\"message\":\"配置已保存，但邮件发送失败，请检查 SMTP 地址、账号、授权码及网络\"}");
      return;
    }
    sendJsonResponse(200, "{\"ok\":true,\"message\":\"邮件服务器已接收测试邮件，请查收\"}");
    return;
  }
  int idx = ch.toInt();
  if (idx < 0 || idx >= MAX_PUSH_CHANNELS || !isPushChannelValid(config.pushChannels[idx])) {
    sendJsonResponse(400, "{\"ok\":false,\"message\":\"通道未配置或编号无效\"}");
    return;
  }
  if (!sendToChannel(config.pushChannels[idx], "设备测试", testMessage, timestamp.c_str(), context)) {
    sendJsonResponse(502, "{\"ok\":false,\"message\":\"配置已保存，但通知请求失败，请检查地址、密钥或网络后重试\"}");
    return;
  }
  sendJsonResponse(200, "{\"ok\":true,\"message\":\"已向通道 " + String(idx + 1) + " 发送测试，请查收\"}");
}

void handleApiFactoryReset() {
  if (!authRequireCsrf()) return;
  sendJsonResponse(200, "{\"ok\":true,\"message\":\"正在恢复出厂设置，设备即将重启并开启配置热点\"}");
  delay(800);
  preferences.begin("sms_config", false);
  preferences.clear();
  preferences.end();
  smsStoreClear();
  ESP.restart();
}

// 公开的品牌信息(仅展示用途,不含敏感数据)
void handleApiBrand() {
  sendJsonResponse(200, "{\"ok\":true,\"title\":\"" + jsonEscape(config.brandTitle) +
                    "\",\"sub\":\"" + jsonEscape(config.brandSub) + "\"}");
}

void handleApiSmsSend() {
  if (!authRequire()) return;
  if (!simManagerIsReady() || !simManagerSmsReady()) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"SIM 或短信服务尚未就绪\"}");
    return;
  }
  if (modemSmsCarrierBlocked()) {
    sendJsonResponse(409, "{\"ok\":false,\"error\":\"sms_carrier_unsupported\",\"message\":\"" +
                              jsonEscape(modemSmsCarrierMessage()) + "\"}");
    return;
  }
  if (outboundSmsBusyInternal()) {
    sendJsonResponse(409, "{\"ok\":false,\"state\":\"" + String(outboundSmsStateName()) +
                           "\",\"message\":\"上一条短信仍在发送，请稍候\"}");
    return;
  }
  if (esimIsBusy() || operatorManagerIsBusy()) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"SIM 或运营商任务正在执行，请稍后重试\"}");
    return;
  }
  String phone = server.arg("phone");
  String content = server.arg("content");
  phone.trim();
  content.trim();
  if (phone.length() == 0 || content.length() == 0) {
    sendJsonResponse(400, "{\"ok\":false,\"message\":\"请填写目标号码和短信内容\"}");
    return;
  }
  if (!validSmsPhone(phone)) {
    sendJsonResponse(400, "{\"ok\":false,\"message\":\"目标号码格式不正确，只能包含数字和开头的 +\"}");
    return;
  }
  if (content.length() > 1024) {
    sendJsonResponse(400, "{\"ok\":false,\"message\":\"短信内容过长\"}");
    return;
  }
  outboundSmsPhone = phone;
  outboundSmsContent = content;
  outboundSmsState = OUTBOUND_QUEUED;
  outboundSmsMessage = "短信已提交，等待模组发送";
  outboundSmsUpdatedAt = millis();
  logCaptureLn("网页短信已入队");
  sendJsonResponse(202, outboundSmsJson());
}

void handleApiSmsSendStatus() {
  if (!authRequire()) return;
  sendJsonResponse(200, outboundSmsJson());
}

void handleApiOtaStatus() {
  if (!authRequire()) return;
  sendJsonResponse(200, otaManagerStatusJson());
}

void handleApiOtaCheck() {
  if (!authRequireCsrf()) return;
  String error;
  if (!otaManagerQueueCheck(error)) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"" + jsonEscape(error) + "\"}");
    return;
  }
  sendJsonResponse(202, otaManagerStatusJson());
}

void handleApiOtaInstall() {
  if (!authRequireCsrf()) return;
  if (outboundSmsBusyInternal() || esimIsBusy() || operatorManagerIsBusy() ||
      simManagerIsBusy() || smsStoredMessageIsBusy() || modemIsBusy()) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"设备正在处理短信或蜂窝任务，请完成后再升级\"}");
    return;
  }
  String error;
  if (!otaManagerQueueInstall(error)) {
    sendJsonResponse(409, "{\"ok\":false,\"message\":\"" + jsonEscape(error) + "\"}");
    return;
  }
  sendJsonResponse(202, otaManagerStatusJson());
}

void handleApiConfigGet() {
  if (!authRequire()) return;
  String json;
  json.reserve(12288);
  json = "{\"ok\":true,\"webUser\":\"" + jsonEscape(config.webUser) +
         "\",\"mustChangePassword\":" + String(config.webPass == DEFAULT_WEB_PASS ? "true" : "false") +
         ",\"adminPhone\":\"" + jsonEscape(config.adminPhone) + "\",\"manualPhone\":\"" +
         jsonEscape(simManagerManualPhoneApplies() ? config.manualPhone : String()) +
         "\",\"numberBlackList\":\"" +
         jsonEscape(config.numberBlackList) + "\",\"smtp\":{\"server\":\"" +
         jsonEscape(config.smtpServer) + "\",\"port\":" + String(config.smtpPort) +
         ",\"user\":\"" + jsonEscape(config.smtpUser) + "\",\"recipient\":\"" +
         jsonEscape(config.smtpSendTo) + "\",\"password\":\"" + jsonEscape(config.smtpPass) +
         "\",\"passwordSet\":" +
         String(config.smtpPass.length() ? "true" : "false") + "},\"push\":[";
  for (int i = 0; i < MAX_PUSH_CHANNELS; ++i) {
    if (i) json += ',';
    const PushChannel &ch = config.pushChannels[i];
    json += "{\"enabled\":" + String(ch.enabled ? "true" : "false") + ",\"type\":" +
             String(static_cast<int>(ch.type)) + ",\"name\":\"" + jsonEscape(ch.name) +
             "\",\"url\":\"" + jsonEscape(ch.url) + "\",\"key1\":\"" + jsonEscape(ch.key1) +
             "\",\"key2\":\"" + jsonEscape(ch.key2) + "\",\"urlSet\":" +
             String(ch.url.length() ? "true" : "false") +
            ",\"key1Set\":" + String(ch.key1.length() ? "true" : "false") +
            ",\"key2Set\":" + String(ch.key2.length() ? "true" : "false") +
            ",\"urlConfigured\":" + String(ch.url.length() ? "true" : "false") +
            ",\"key1Configured\":" + String(ch.key1.length() ? "true" : "false") +
             ",\"key2Configured\":" + String(ch.key2.length() ? "true" : "false") +
             ",\"customBody\":\"" + jsonEscape(ch.customBody) + "\"}";
   }
  json += "],\"wifi\":{\"nets\":[";
  for (int i = 0; i < WIFI_NETS_MAX; ++i) {
    if (i) json += ',';
    json += "{\"ssid\":\"" + jsonEscape(config.wifiNets[i].ssid) +
            "\",\"passSet\":" + String(config.wifiNets[i].pass.length() ? "true" : "false") + "}";
  }
  json += "],\"apMode\":" + String(wifiProvisioningMode() ? "true" : "false") +
          ",\"retry\":" + wifiApRetryJson() +
          "},\"brand\":{\"title\":\"" + jsonEscape(config.brandTitle) +
          "\",\"sub\":\"" + jsonEscape(config.brandSub) + "\"},\"notifyTemplate\":\"" +
          jsonEscape(config.notifyTemplate) + "\",\"tasks\":[";
  for (int i = 0; i < MAX_CUSTOM_TASKS; ++i) {
    if (i) json += ',';
    json += "{\"type\":" + String(config.tasks[i].type) +
            ",\"name\":\"" + jsonEscape(config.tasks[i].name) +
            "\",\"mode\":" + String(config.tasks[i].mode) +
            ",\"intervalSeconds\":" + String(config.tasks[i].intervalSeconds) +
            ",\"hour\":" + String(config.tasks[i].hour) +
            ",\"minute\":" + String(config.tasks[i].minute) +
            ",\"weekday\":" + String(config.tasks[i].weekday) +
            ",\"dayOfMonth\":" + String(config.tasks[i].dayOfMonth) +
            ",\"lastRun\":" + String(config.tasks[i].type != TASK_NONE ? configTaskLastRun(i) : 0UL) +
            ",\"param\":\"" + jsonEscape(config.tasks[i].param) + "\",\"httpMethod\":" +
            String(config.tasks[i].httpMethod) + ",\"headers\":\"" + jsonEscape(config.tasks[i].headers) +
            "\",\"body\":\"" + jsonEscape(config.tasks[i].body) + "\"}";
  }
  json += "],\"pollSeconds\":" + String(config.pollSeconds) +
         ",\"apiToken\":\"" + jsonEscape(config.apiToken) + "\"}";
  sendJsonResponse(200, json);
}

void handleApiConfigPost() {
  if (!authRequireCsrf()) return;
  String webUser = server.arg("webUser");
  webUser.trim();
  String webPass = server.arg("webPass");
  String adminPhone = server.arg("adminPhone");
  String manualPhone = server.arg("manualPhone");
  String blacklist = server.arg("numberBlackList");
  // Values that are used as data (URLs, keys, headers, request bodies, addresses) are
  // rejected when too long: a silent cut would store a broken URL or JSON body. Display
  // names below are still shortened instead. Limits are UTF-8 bytes.
  String tooLongField, tooLongMessage;
  auto limit = [&](const String &field, const String &value, size_t maxBytes, const String &label) {
    if (tooLongField.length() || value.length() <= maxBytes) return;
    tooLongField = field;
    tooLongMessage = label + "超过 " + String(static_cast<unsigned>(maxBytes)) + " 字节，请缩短后重试";
  };
  auto limitArg = [&](const String &field, size_t maxBytes, const String &label) {
    if (server.hasArg(field)) limit(field, server.arg(field), maxBytes, label);
  };
  limit("webUser", webUser, 64, "管理账号");
  limit("webPass", webPass, 128, "管理密码");
  limit("adminPhone", adminPhone, 32, "管理员号码");
  limit("manualPhone", manualPhone, 32, "本机号码");
  limit("numberBlackList", blacklist, 512, "号码黑名单");
  if (server.hasArg("apiToken")) {
    String t = server.arg("apiToken");
    t.trim();
    limit("apiToken", t, 64, "API 令牌");
  }
  limitArg("smtpServer", 128, "SMTP 服务器");
  limitArg("smtpUser", 128, "邮箱账号");
  limitArg("smtpPass", 192, "邮箱密码");
  limitArg("smtpSendTo", 128, "接收地址");
  const bool hasNotifyTemplate = server.hasArg("notifyTemplate");
  String notifyTemplate;
  if (hasNotifyTemplate) {
    notifyTemplate = server.arg("notifyTemplate");
    notifyTemplate.replace("\r", "");
    // blank = built-in format; same whitespace rule as the rendered-text check
    if (!pushprotocol::hasVisibleText(notifyTemplate.c_str())) notifyTemplate = "";
    // Reject instead of truncating: a cut could split a UTF-8 character or a placeholder.
    if (notifyTemplate.length() > pushprotocol::kMaxTextTemplateBytes) {
      sendJsonResponse(400, "{\"ok\":false,\"error\":\"template_too_long\",\"message\":\"通知格式最多 1024 字节（约 340 个汉字）\"}");
      return;
    }
  }
  int taskCount = -1;
  if (server.hasArg("taskCount")) {
    taskCount = constrain(server.arg("taskCount").toInt(), 0, MAX_CUSTOM_TASKS);
  }
  for (int i = 0; i < MAX_CUSTOM_TASKS && (taskCount < 0 || i < taskCount); ++i) {
    const String p = "task" + String(i);
    if (server.hasArg(p + "type") && constrain(server.arg(p + "type").toInt(), 0, 3) != TASK_NONE &&
        !server.hasArg(p + "intervalSeconds")) {
      sendJsonResponse(400, "{\"ok\":false,\"message\":\"缺少任务间隔\"}");
      return;
    }
    const String n = "任务 " + String(i + 1) + " 的";
    limitArg(p + "param", 256, n + "参数");
    limitArg(p + "hdrs", 384, n + "请求头");
    limitArg(p + "tbody", 512, n + "请求体");
  }
  // pushCount 存在时,超出部分视为已删除的通道并清空
  int pushCount = -1;
  if (server.hasArg("pushCount")) {
    pushCount = constrain(server.arg("pushCount").toInt(), 0, MAX_PUSH_CHANNELS);
  }
  for (int i = 0; i < MAX_PUSH_CHANNELS && (pushCount < 0 || i < pushCount); ++i) {
    const String p = "push" + String(i), n = "推送通道 " + String(i + 1) + " 的";
    limitArg(p + "url", 512, n + "地址");
    limitArg(p + "k1", 256, n + "参数 1");
    limitArg(p + "k2", 256, n + "参数 2");
    limitArg(p + "body", 768, n + "自定义请求体");
  }
  if (tooLongField.length()) {
    sendJsonResponse(400, "{\"ok\":false,\"error\":\"input_too_long\",\"field\":\"" + jsonEscape(tooLongField) +
                              "\",\"message\":\"" + jsonEscape(tooLongMessage) + "\"}");
    return;
  }
  const bool hasManualPhone = server.hasArg("manualPhone");
  if (hasManualPhone) {
    manualPhone.trim();
    manualPhone.replace(" ", "");
    manualPhone.replace("-", "");
    if (manualPhone.length() && !validSmsPhone(manualPhone)) {
      sendJsonResponse(400, "{\"ok\":false,\"error\":\"invalid_phone\",\"field\":\"manualPhone\","
                            "\"message\":\"本机号码只能包含数字和开头的 +，3–24 位\"}");
      return;
    }
  }

  // Credentials before this request; after a failed save, NVS decides what changed.
  const String oldUser = config.webUser, oldPass = config.webPass;
  bool credentialsChanged = false;
  // 先校验再写入：校验失败时不能在 RAM 里留下改了一半的账号名（旧会话不会失效，之后任何一次保存都会把它写进 NVS）。
  bool userChanged = webUser.length() && webUser != config.webUser;
  bool passChanged = webPass.length() && webPass != config.webPass;
  if (passChanged && webPass.length() < 8) {
    sendJsonResponse(400, "{\"ok\":false,\"error\":\"password_too_short\",\"message\":\"管理密码至少 8 位\"}");
    return;
  }
  if (webPass.length() && webPass == DEFAULT_WEB_PASS) {
    sendJsonResponse(400, "{\"ok\":false,\"error\":\"password_is_default\",\"message\":\"新密码不能是出厂默认密码\"}");
    return;
  }
  if (userChanged) {
    config.webUser = webUser;
    credentialsChanged = true;
  }
  if (passChanged) {
    config.webPass = webPass;
    credentialsChanged = true;
  }
  if (server.hasArg("adminPhone")) config.adminPhone = adminPhone;
  if (hasManualPhone) {
    // Only a number the user actually changed is stored, bound to the card
    // inserted now (empty tail = ICCID unreadable = any card). The page sends
    // back what it displayed (manualPhoneShown), because what GET would echo
    // now can differ: right after a reboot or modem restart the ICCID is not
    // read yet and GET echoes "", so comparing with that would erase or
    // re-bind an untouched number. Known gap: a page left open across a card
    // swap re-submits the old card's number, which then gets bound to the new card.
    const String shown = server.hasArg("manualPhoneShown")
                             ? server.arg("manualPhoneShown")
                             : (simManagerManualPhoneApplies() ? config.manualPhone : String());
    if (manualPhone != shown) {
      config.manualPhone = manualPhone;
      config.manualPhoneIccid = manualPhone.length() ? simManagerIccidTail() : String();
    }
  }
  if (server.hasArg("numberBlackList")) config.numberBlackList = blacklist;
  if (server.hasArg("pollSeconds")) {
    config.pollSeconds = (uint8_t)constrain(server.arg("pollSeconds").toInt(), 1, 60);
  }
  if (server.hasArg("apiToken")) {
    String t = server.arg("apiToken");
    t.trim();
    config.apiToken = t;  // length checked above
  }
  if (server.hasArg("brandTitle")) {
    String t = server.arg("brandTitle");
    t.trim();
    // Empty would be stored as "no key", which loads back as the default; use it now.
    config.brandTitle = t.length() ? utf8Prefix(t, 24) : String("SMS FWD");
  }
  if (server.hasArg("brandSub")) {
    String s = server.arg("brandSub");
    s.trim();
    config.brandSub = utf8Prefix(s, 40);
  }
  if (hasNotifyTemplate) config.notifyTemplate = notifyTemplate;

  for (int i = 0; i < MAX_CUSTOM_TASKS; ++i) {
    String p = "task" + String(i);
    if (taskCount >= 0 && i >= taskCount) {
      config.tasks[i] = CustomTask();
      continue;
    }
    // Missing intervals were rejected above, before any field changed.
    if (server.hasArg(p + "type")) config.tasks[i].type = (uint8_t)constrain(server.arg(p + "type").toInt(), 0, 3);
    // param/hdrs/tbody lengths were checked above; only the display name is shortened.
    if (server.hasArg(p + "param")) config.tasks[i].param = server.arg(p + "param");
    // An empty name loads back as the default after a reboot; use the default now.
    if (server.hasArg(p + "name")) {
      config.tasks[i].name = utf8Prefix(server.arg(p + "name"), 24);
      if (!config.tasks[i].name.length()) config.tasks[i].name = "任务" + String(i + 1);
    }
    if (server.hasArg(p + "mode")) config.tasks[i].mode = (uint8_t)constrain(server.arg(p + "mode").toInt(), 0, 3);
    if (server.hasArg(p + "intervalSeconds")) config.tasks[i].intervalSeconds = (uint32_t)constrain(strtoul(server.arg(p + "intervalSeconds").c_str(), nullptr, 10), 0UL, 31536000UL);
    if (server.hasArg(p + "hour")) config.tasks[i].hour = (uint8_t)constrain(server.arg(p + "hour").toInt(), 0, 23);
    if (server.hasArg(p + "minute")) config.tasks[i].minute = (uint8_t)constrain(server.arg(p + "minute").toInt(), 0, 59);
    if (server.hasArg(p + "weekday")) config.tasks[i].weekday = (uint8_t)constrain(server.arg(p + "weekday").toInt(), 0, 6);
    if (server.hasArg(p + "mday")) config.tasks[i].dayOfMonth = (uint8_t)constrain(server.arg(p + "mday").toInt(), 1, 28);
    if (server.hasArg(p + "hm")) config.tasks[i].httpMethod = (uint8_t)constrain(server.arg(p + "hm").toInt(), 0, 1);
    if (server.hasArg(p + "hdrs")) config.tasks[i].headers = server.arg(p + "hdrs");
    if (server.hasArg(p + "tbody")) config.tasks[i].body = server.arg(p + "tbody");
  }

  if (server.hasArg("smtpServer")) config.smtpServer = server.arg("smtpServer");
  if (server.hasArg("smtpPort")) config.smtpPort = constrain(server.arg("smtpPort").toInt(), 1, 65535);
  if (server.hasArg("smtpUser")) config.smtpUser = server.arg("smtpUser");
  if (server.hasArg("smtpPass") && server.arg("smtpPass").length()) config.smtpPass = server.arg("smtpPass");
  if (server.hasArg("smtpSendTo")) config.smtpSendTo = server.arg("smtpSendTo");

  for (int i = 0; i < MAX_PUSH_CHANNELS; ++i) {
    String p = "push" + String(i);
    if (pushCount >= 0 && i >= pushCount) {
      config.pushChannels[i] = PushChannel();
      continue;
    }
    bool channelPresent = server.hasArg(p + "en") || server.hasArg(p + "type") ||
                          server.hasArg(p + "name") || server.hasArg(p + "url") ||
                          server.hasArg(p + "k1") || server.hasArg(p + "k2") ||
                          server.hasArg(p + "body");
    if (!channelPresent) continue;
    // New UI submits a complete snapshot, including intentional empty values.
    // Clear the destination slot before applying it so removal/reordering cannot
    // retain another channel's URL or token. Older partial clients keep semantics.
    if (pushCount >= 0 && server.arg("pushReplace") == "1") {
      config.pushChannels[i] = PushChannel();
    }
    config.pushChannels[i].enabled = server.hasArg(p + "en");
    if (server.hasArg(p + "type")) config.pushChannels[i].type = static_cast<PushType>(constrain(server.arg(p + "type").toInt(), 0, 11));
    if (server.hasArg(p + "name")) {
      config.pushChannels[i].name = utf8Prefix(server.arg(p + "name"), 48);
      if (!config.pushChannels[i].name.length()) config.pushChannels[i].name = "通道" + String(i + 1);
    }
    // url/k1/k2/body lengths were checked above.
    if (server.hasArg(p + "url") && server.arg(p + "url").length()) config.pushChannels[i].url = server.arg(p + "url");
    if (server.hasArg(p + "k1") && server.arg(p + "k1").length()) config.pushChannels[i].key1 = server.arg(p + "k1");
    if (server.hasArg(p + "k2") && server.arg(p + "k2").length()) config.pushChannels[i].key2 = server.arg(p + "k2");
    if (server.hasArg(p + "body")) config.pushChannels[i].customBody = server.arg(p + "body");
  }

  const bool saved = saveConfig();
  if (!saved) {
    // Keys written before NVS ran out are stored, the rest keep their old values.
    // Reload everything so RAM matches what survives a reboot, and judge the
    // credential change by what was actually stored.
    loadConfig();
  }
  configValid = isConfigValid();
  const bool userStored = config.webUser != oldUser, passStored = config.webPass != oldPass;
  credentialsChanged = userStored || passStored;
  const String reauth = credentialsChanged ? "true" : "false";
  if (!saved) {
    // Say exactly which login values now apply: either one may have been stored alone.
    String login;
    if (userChanged || passChanged) {
      if ((userStored || !userChanged) && (passStored || !passChanged)) login = "登录信息已更新，请用新的账号密码登录；";
      else if (userStored) login = "账号已更新但新密码未保存，请用新账号和原密码登录；";
      else if (passStored) login = "密码已更新但新账号未保存，请用原账号和新密码登录；";
      else login = "账号密码的修改未生效；";
    }
    sendJsonResponse(500, "{\"ok\":false,\"error\":\"storage_full\",\"message\":\"设备存储空间不足，部分设置未能保存；" + login +
                              "请缩短通知格式或自定义请求体后重试\",\"reauth\":" + reauth + "}");
  } else {
    sendJsonResponse(200, "{\"ok\":true,\"reauth\":" + reauth + "}");
  }
  if (credentialsChanged) authInvalidateAll();
}

}  // namespace

bool pendingWebSmsBusy() {
  return outboundSmsBusyInternal();
}

void processPendingWebSms() {
  if (outboundSmsProcessing || outboundSmsState != OUTBOUND_QUEUED) return;
  if (millis() - outboundSmsUpdatedAt < 100) return;
  if (!simManagerIsReady() || !simManagerSmsReady()) {
    outboundSmsPhone = "";
    outboundSmsContent = "";
    outboundSmsState = OUTBOUND_FAILED;
    outboundSmsMessage = "SIM 或短信服务已变为不可用";
    outboundSmsUpdatedAt = millis();
    return;
  }
  if (modemSmsCarrierBlocked()) {
    outboundSmsPhone = "";
    outboundSmsContent = "";
    outboundSmsState = OUTBOUND_FAILED;
    outboundSmsMessage = modemSmsCarrierMessage();
    outboundSmsUpdatedAt = millis();
    return;
  }
  if (esimIsBusy() || operatorManagerIsBusy() || simManagerIsBusy() ||
      smsStoredMessageIsBusy() || modemIsBusy()) return;

  outboundSmsProcessing = true;
  outboundSmsState = OUTBOUND_SENDING;
  outboundSmsMessage = "模组正在发送，通常需要数秒";
  outboundSmsUpdatedAt = millis();
  bool success = sendSMS(outboundSmsPhone.c_str(), outboundSmsContent.c_str());
  outboundSmsPhone = "";
  outboundSmsContent = "";
  outboundSmsState = success ? OUTBOUND_SUCCESS : OUTBOUND_FAILED;
  outboundSmsMessage = success ? "运营商已接收发送请求；这不代表对方已经收到" : "短信发送失败，请查看诊断日志";
  outboundSmsUpdatedAt = millis();
  outboundSmsProcessing = false;
}

void registerApiRoutes() {
  server.on("/api/session", HTTP_GET, handleApiSession);
  server.on("/api/login", HTTP_POST, handleApiLogin);
  server.on("/api/logout", HTTP_POST, handleApiLogout);
  server.on("/api/status", HTTP_GET, handleApiStatus);
  server.on("/api/sms", HTTP_GET, handleApiSmsList);
  server.on("/api/sms/read", HTTP_POST, handleApiSmsRead);
  server.on("/api/sms/delete", HTTP_POST, handleApiSmsDelete);
  server.on("/api/sms/clear", HTTP_POST, handleApiSmsClear);
  server.on("/api/esim/profiles", HTTP_GET, handleApiEsimProfiles);
  server.on("/api/esim/refresh", HTTP_POST, handleApiEsimRefresh);
  server.on("/api/esim/switch", HTTP_POST, handleApiEsimSwitch);
  server.on("/api/esim/eid", HTTP_GET, handleApiEsimEid);
  server.on("/api/esim/delete", HTTP_POST, handleApiEsimDelete);
  server.on("/api/operator", HTTP_GET, handleApiOperatorGet);
  server.on("/api/operator/scan", HTTP_POST, handleApiOperatorScan);
  server.on("/api/operator/select", HTTP_POST, handleApiOperatorSelect);
  server.on("/api/operator/auto", HTTP_POST, handleApiOperatorAuto);
  server.on("/api/config", HTTP_GET, handleApiConfigGet);
  server.on("/api/config", HTTP_POST, handleApiConfigPost);
  server.on("/api/wifi", HTTP_POST, handleApiWifiPost);
  server.on("/api/wifi/scan", HTTP_GET, handleApiWifiScan);
  server.on("/api/wifi/test", HTTP_POST, handleApiWifiTestPost);
  server.on("/api/wifi/test", HTTP_GET, handleApiWifiTestGet);
  server.on("/api/sms/send", HTTP_POST, handleApiSmsSend);
  server.on("/api/sms/send/status", HTTP_GET, handleApiSmsSendStatus);
  server.on("/api/ota/status", HTTP_GET, handleApiOtaStatus);
  server.on("/api/ota/check", HTTP_POST, handleApiOtaCheck);
  server.on("/api/ota/install", HTTP_POST, handleApiOtaInstall);
  server.on("/sendsms", HTTP_POST, handleApiSmsSend);
  server.on("/api/reboot", handleApiReboot);
  server.on("/api/push/test", HTTP_POST, handleApiPushTest);
  server.on("/api/push/preview", HTTP_GET, handleApiPushPreview);
  server.on("/api/factory/reset", handleApiFactoryReset);
  server.on("/api/brand", HTTP_GET, handleApiBrand);
}
