#include "push_protocol.h"
#include <ArduinoJson.h>
#include <cassert>
#include <iostream>
#include <limits>

using namespace pushprotocol;

int main() {
  const std::string special = std::string("中文🙂 \"引号\"\\\n\r\t") + char(1) + char(31);
  JsonDocument doc;
  assert(!deserializeJson(doc, "{\"text\":\"" + escapeJson(special) + "\"}"));
  assert(doc["text"].as<std::string>() == special);
  assert(encodeUrl("中文 +/&") == "%E4%B8%AD%E6%96%87%20%2B%2F%26");
  assert(displayTimestampChina("2026-09-06T12:20:02Z") ==
         "2026-09-06 20:20:02（北京时间）");
  assert(displayTimestampChina("2026-12-31T20:20:02Z") ==
         "2027-01-01 04:20:02（北京时间）");
  assert(displayTimestampChina("2024-02-29T20:00:00Z") ==
         "2024-03-01 04:00:00（北京时间）");
  assert(displayTimestampChina("1767225600") ==
         "2026-01-01 08:00:00（北京时间）");
  assert(displayTimestampChina("invalid") == "invalid");

  assert(isWecomWebhook("https://qyapi.weixin.qq.com/cgi-bin/webhook/send?key=test-key"));
  assert(!isWecomWebhook("https://qyapi.weixin.qq.com.evil.test/cgi-bin/webhook/send?key=x"));
  assert(!isWecomWebhook("http://qyapi.weixin.qq.com/cgi-bin/webhook/send?key=x"));
  assert(!isWecomWebhook("https://qyapi.weixin.qq.com/cgi-bin/webhook/send?key="));
  assert(!isWecomWebhook("https://qyapi.weixin.qq.com/cgi-bin/webhook/send?key=x\n"));

  std::string longText;
  for (int i = 0; i < 1000; ++i) longText += "测🙂试";
  for (size_t boundary : {4U, 5U, 7U, 2048U}) {
    std::string joined;
    for (const auto& part : splitUtf8(longText, boundary)) {
      assert(part.size() <= boundary && !part.empty());
      assert((static_cast<unsigned char>(part.front()) & 0xc0) != 0x80);
      joined += part;
    }
    assert(joined == longText);
  }
  auto parts = wecomPayloads("sender", longText, "2026-09-06T12:20:02Z");
  assert(parts.size() > 1);
  std::string reconstructed;
  for (size_t i = 0; i < parts.size(); ++i) {
    assert(!deserializeJson(doc, parts[i]));
    assert(doc["msgtype"] == "text");
    const auto content = doc["text"]["content"].as<std::string>();
    assert(content.size() <= 2048);
    assert(content.find("2026-09-06 20:20:02（北京时间）") != std::string::npos);
    assert(content.find("分段 " + std::to_string(i + 1) + "/" + std::to_string(parts.size())) != std::string::npos);
    const auto marker = content.find("内容：\n");
    assert(marker != std::string::npos);
    reconstructed += content.substr(marker + std::string("内容：\n").size());
  }
  assert(reconstructed == longText);
  assert(!deserializeJson(doc, wecomPayloads("sender", special, "time").front()));
  assert(doc["text"]["content"].as<std::string>().find(special) != std::string::npos);
  assert(wecomPayloads("sender", "", "time").size() == 1);

  NotificationContext context;
  context.receiver = "+8613800138000";
  context.profile = "WEBBING";
  context.simType = "eSIM / eUICC";
  context.carrier = "中国联通";
  context.plmn = "46001";
  context.iccidTail = "7707";
  context.device = "短信网关";
  context.deviceId = "D869B7E05380";
  context.model = "ML307A";
  context.complete = false;
  const auto notification = notificationText("+8619503806511", special, "2026-09-06T12:20:02Z", context);
  for (const auto& field : {context.receiver, context.profile, context.carrier, context.plmn,
                            context.iccidTail, context.device, context.deviceId, context.model}) {
    assert(notification.find(field) != std::string::npos);
  }
  assert(notification.find("未验证") != std::string::npos);
  assert(notification.find("分段不完整") != std::string::npos);
  assert(notification.find(special) != std::string::npos);
  assert(notificationText("s", "m", "", {}).find("SIM 未提供") != std::string::npos);
  assert(!deserializeJson(doc, webhookJson("sender", special, "raw-time", context)));
  assert(doc["sender"] == "sender" && doc["message"].as<std::string>() == special);
  assert(doc["timestamp"] == "raw-time" && doc["receiver"] == context.receiver);
  assert(doc["receiverVerified"] == false && doc["complete"] == false);
  assert(doc["receiverSource"] == "");
  // A number typed on the settings page is labelled as such, never as the card's.
  assert(receiverNote(context) == "（卡内号码，未验证）");
  assert(receiverNote(NotificationContext{}).empty());
  {
    NotificationContext manual = context;
    manual.receiverSource = "manual";
    assert(receiverNote(manual) == "（手动填写）");
    const auto text = notificationText("s", "m", "t", manual);
    assert(text.find("接收号码：+8613800138000（手动填写）\n") != std::string::npos);
    assert(text.find("未验证") == std::string::npos);
    assert(!deserializeJson(doc, webhookJson("s", "m", "t", manual)));
    assert(doc["receiverSource"] == "manual" && doc["receiverVerified"] == false);
    manual.receiver.clear();
    assert(receiverNote(manual).empty());
    assert(notificationText("s", "m", "t", manual).find("接收号码：SIM 未提供\n") != std::string::npos);
  }
  assert(escapeHtml("<b>\"&'\n") == "&lt;b&gt;&quot;&amp;&#39;<br>");
  assert(!deserializeJson(doc, renderJsonTemplate(
      R"({"text":"{notification}","body":"{message}","to":"{receiver}","unknown":"{unknown}"})",
      "sender", "literal {receiver} \"quotes\"\n", "raw-time", context)));
  assert(doc["body"] == "literal {receiver} \"quotes\"\n");
  assert(doc["to"] == context.receiver && doc["unknown"] == "{unknown}");
  assert(renderJsonTemplate("{message}{message}{message}", "s", std::string(6000, 'x'), "t", context).empty());
  assert(notificationTitle("bad\r\nheader", context).find('\n') == std::string::npos);
  context.test = true;
  assert(notificationText("sender", "m", "t", context).find("测试通知") != std::string::npos);
  reconstructed.clear();
  auto enrichedParts = wecomPayloads("sender", longText, "time", context);
  assert(enrichedParts.size() > 1);
  for (const auto& payload : enrichedParts) {
    assert(!deserializeJson(doc, payload));
    const auto content = doc["text"]["content"].as<std::string>();
    assert(content.size() <= 2048);
    assert(content.find(context.receiver) != std::string::npos);
    const auto marker = content.find("内容：\n");
    assert(marker != std::string::npos);
    reconstructed += content.substr(marker + std::string("内容：\n").size());
  }
  assert(reconstructed == longText);

  // Custom notification body format (config.notifyTemplate).
  context.test = false;
  std::string rendered;
  assert(renderTextTemplate("【{profile}】{sender}\n号码：{receiver}\n{receive_status}\n{message}",
                            "+861", "body", "t", context, rendered));
  assert(rendered == "【WEBBING】+861\n号码：+8613800138000\n分段不完整，请核对正文\nbody");
  // Composite labels skip empty parts; with them the web editor's starter template
  // (FORMAT_STARTER in web/js/legacy/15-forms-boot.js) reproduces the built-in text
  // whenever sender, receiver, time and message are all non-empty (otherwise the
  // starter drops a line where the built-in text prints a placeholder such as 时间未知).
  assert(simInfoLabel(context) == "WEBBING · eSIM / eUICC");
  assert(carrierInfoLabel(context) == "中国联通 [46001]");
  assert(deviceInfoLabel(context) == "短信网关 · ML307A · D869B7E05380");
  const std::string starter =
      "短信转发 · {event}\n发送者：{sender}\n接收号码：{receiver}{receiver_note}\n接收卡：{sim_info}\n"
      "运营商：{carrier_info}\nICCID：尾号 {iccid_tail}\n设备：{device_info}\n时间：{display_time}\n"
      "接收状态：{receive_status}\n\n内容：\n{message}";
  for (const char* source : {"", "sim", "manual"}) {
    context.receiverSource = source;
    for (bool complete : {false, true}) {
      context.complete = complete;
      assert(renderTextTemplate(starter, "+861", "body", "2026-09-06T12:20:02Z", context, rendered));
      assert(rendered == notificationDefaultText("+861", "body", "2026-09-06T12:20:02Z", context));
    }
  }
  context.receiverSource.clear();
  context.complete = false;
  NotificationContext partial;
  partial.simType = "实体 SIM";
  partial.plmn = "46000";
  partial.device = "D";
  partial.deviceId = "ID";
  assert(renderTextTemplate("{event}|{sim_info}|{carrier_info}|{device_info}", "s", "m", "t", partial, rendered));
  assert(rendered == "收到新短信|实体 SIM|[46000]|D · ID");
  assert(notificationDefaultText("s", "m", "t", partial).find("设备：D · ID\n") != std::string::npos);
  partial.test = true;
  assert(renderTextTemplate("{event}", "s", "m", "t", partial, rendered) && rendered == "测试通知");
  assert(hasVisibleText(" x") && !hasVisibleText(" \t\n\v\f\r") && !hasVisibleText(""));
  NotificationContext sparse;
  // Lines whose placeholders are all empty disappear; plain and blank lines stay;
  // unknown markers and placeholder-looking SMS text stay literal.
  assert(renderTextTemplate("A {receiver}\n\nB {unknown}\n{receive_status}\n{message}", "s",
                            "m {sender}", "", sparse, rendered));
  assert(rendered == "\nB {unknown}\nm {sender}");
  assert(renderTextTemplate("{receiver}{sender}", "s", "m", "", sparse, rendered) && rendered == "s");
  assert(renderTextTemplate("x\n{notification}", "s", "m", "t", sparse, rendered));
  assert(rendered == "x\n" + notificationDefaultText("s", "m", "t", sparse));
  assert(!renderTextTemplate("{message}{message}{message}", "s", std::string(6000, 'x'), "t",
                             sparse, rendered));
  // The render cap applies to the final text, newlines included.
  assert(renderTextTemplate("{message}", "s", std::string(kMaxRenderedTextBytes, 'x'), "t", sparse, rendered));
  assert(rendered.size() == kMaxRenderedTextBytes);
  assert(!renderTextTemplate("{message}", "s", std::string(kMaxRenderedTextBytes + 1, 'x'), "t",
                             sparse, rendered));
  assert(!renderTextTemplate("x\n{message}", "s", std::string(kMaxRenderedTextBytes - 1, 'x'), "t",
                             sparse, rendered));
  assert(notificationText("s", "m", "t", sparse) == notificationDefaultText("s", "m", "t", sparse));
  sparse.textTemplate = "{sender}: {message}";
  assert(notificationText("s", "m", "t", sparse) == "s: m");
  sparse.textTemplate = "{receiver}\n{plmn}";  // Renders to nothing -> built-in format.
  assert(notificationText("s", "m", "t", sparse) == notificationDefaultText("s", "m", "t", sparse));
  sparse.textTemplate = " \v\f";  // Whitespace only -> built-in format.
  assert(notificationText("s", "m", "t", sparse) == notificationDefaultText("s", "m", "t", sparse));
  sparse.textTemplate = "{message}{message}{message}";  // Over 4 KB -> built-in format.
  assert(notificationText("s", std::string(2000, 'x'), "t", sparse) ==
         notificationDefaultText("s", std::string(2000, 'x'), "t", sparse));
  sparse.textTemplate = "{sender}\n{message}";
  assert(!deserializeJson(doc, renderJsonTemplate(R"({"text":"{notification}"})", "s", "m", "t", sparse)));
  assert(doc["text"] == "s\nm");
  const auto customShort = wecomPayloads("s", "short", "t", sparse);
  assert(customShort.size() == 1 && !deserializeJson(doc, customShort.front()));
  assert(doc["text"]["content"] == "s\nshort");
  reconstructed.clear();
  const std::string mediumText = longText.substr(0, 3000);  // 300 whole "测🙂试" units, under the 4 KB cap.
  const auto customParts = wecomPayloads("sender", mediumText, "t", sparse);
  assert(customParts.size() > 1);
  for (size_t i = 0; i < customParts.size(); ++i) {
    assert(!deserializeJson(doc, customParts[i]));
    const auto content = doc["text"]["content"].as<std::string>();
    assert(content.size() <= 2048);
    const std::string prefix = "分段 " + std::to_string(i + 1) + "/" + std::to_string(customParts.size()) + "\n";
    assert(content.compare(0, prefix.size(), prefix) == 0);
    reconstructed += content.substr(prefix.size());
  }
  assert(reconstructed == "sender\n" + mediumText);
  // A custom render over the cap falls back to the built-in split: every part keeps
  // the heading, and the parts together carry the whole message.
  const auto fallbackParts = wecomPayloads("sender", longText, "t", sparse);
  assert(fallbackParts.size() > 1);
  reconstructed.clear();
  for (size_t i = 0; i < fallbackParts.size(); ++i) {
    assert(!deserializeJson(doc, fallbackParts[i]));
    const std::string content = doc["text"]["content"].as<std::string>();
    assert(content.find("短信转发 · 收到新短信\n发送者：sender\n") == 0);
    const std::string marker =
        "分段 " + std::to_string(i + 1) + "/" + std::to_string(fallbackParts.size()) + "\n内容：\n";
    const size_t at = content.find(marker);
    assert(at != std::string::npos);
    reconstructed += content.substr(at + marker.size());
  }
  assert(reconstructed == longText);

  assert(evaluateResponse(200, R"({"errcode":0,"errmsg":"ok"})", true).ok);
  const auto rejected = evaluateResponse(200, R"({"errcode":40008,"errmsg":"invalid message type"})", true);
  assert(!rejected.ok && !rejected.retryable);
  assert(rejected.detail.find("40008") != std::string::npos);
  assert(!evaluateResponse(200, "{}", true).ok);
  assert(!evaluateResponse(200, R"({"errcode":false})", true).ok);
  assert(!evaluateResponse(200, R"({"errcode":"0"})", true).ok);
  assert(!evaluateResponse(200, "<html>proxy</html>", true).ok);
  assert(!evaluateResponse(200, R"({"nested":{"errcode":0}})", true).ok);
  assert(evaluateResponse(200, R"({"errcode":45009})", true).retryable);
  assert(evaluateResponse(-1, "", true).retryable);
  assert(evaluateResponse(503, "", true).retryable);
  assert(evaluateResponse(429, "", true).retryable);
  assert(!evaluateResponse(401, "", true).retryable);
  assert(evaluateResponse(204, "", false).ok);
  assert(!evaluateResponse(200, R"({"errcode":40008})", false).ok);

  RetrySchedule schedule;
  const uint32_t now = std::numeric_limits<uint32_t>::max() - 5000U;
  schedule.readyAt = now;
  assert(schedule.ready(now));
  assert(schedule.retry(now));
  assert(!schedule.ready(now + 9999U));
  assert(schedule.ready(now + 10000U));
  assert(schedule.retry(now + 10000U));
  assert(!schedule.ready(now + 39999U));
  assert(schedule.ready(now + 40000U));
  assert(!schedule.retry(now + 40000U));

  std::cout << "PASS: notification metadata, templates, custom body format, HTML/JSON escaping, timestamps, UTF-8 payload limits, API errors and retries\n";
}
