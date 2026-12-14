#include "push_protocol.h"
#include <ArduinoJson.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <utility>

namespace pushprotocol {

std::string escapeJson(const std::string& text) {
  static const char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(text.size() + 16);
  for (unsigned char c : text) {
    switch (c) {
      case '"': result += "\\\""; break;
      case '\\': result += "\\\\"; break;
      case '\n': result += "\\n"; break;
      case '\r': result += "\\r"; break;
      case '\t': result += "\\t"; break;
      default:
        if (c < 0x20) {
          result += "\\u00";
          result += hex[c >> 4];
          result += hex[c & 15];
        } else result += static_cast<char>(c);
    }
  }
  return result;
}

std::string encodeUrl(const std::string& text) {
  static const char hex[] = "0123456789ABCDEF";
  std::string result;
  result.reserve(text.size() * 3);  // One allocation instead of repeated growth on a small heap.
  for (unsigned char c : text) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      result += static_cast<char>(c);
    } else {
      result += '%';
      result += hex[c >> 4];
      result += hex[c & 15];
    }
  }
  return result;
}

std::string escapeHtml(const std::string& text) {
  std::string result;
  result.reserve(text.size());
  for (char c : text) {
    switch (c) {
      case '&': result += "&amp;"; break;
      case '<': result += "&lt;"; break;
      case '>': result += "&gt;"; break;
      case '"': result += "&quot;"; break;
      case '\'': result += "&#39;"; break;
      case '\n': result += "<br>"; break;
      default: result += c;
    }
  }
  return result;
}

namespace {

bool allDigits(const std::string& value) {
  if (value.empty()) return false;
  for (char c : value) {
    if (c < '0' || c > '9') return false;
  }
  return true;
}

bool leapYear(int year) {
  return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int monthDays(int year, int month) {
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return month == 2 && leapYear(year) ? 29 : days[month - 1];
}

std::string beijingText(int year, int month, int day, int hour, int minute, int second) {
  char value[64] = {};
  std::snprintf(value, sizeof(value), "%04d-%02d-%02d %02d:%02d:%02d（北京时间）",
                year, month, day, hour, minute, second);
  return value;
}

}  // namespace

std::string displayTimestampChina(const std::string& timestamp) {
  // New SMS records use fixed UTC ISO-8601. Keep that representation in the
  // store/API, but render human notifications in the product's China timezone.
  if (timestamp.size() == 20 && timestamp[4] == '-' && timestamp[7] == '-' &&
      timestamp[10] == 'T' && timestamp[13] == ':' && timestamp[16] == ':' &&
      timestamp[19] == 'Z') {
    const std::string digits = timestamp.substr(0, 4) + timestamp.substr(5, 2) +
                               timestamp.substr(8, 2) + timestamp.substr(11, 2) +
                               timestamp.substr(14, 2) + timestamp.substr(17, 2);
    if (!allDigits(digits)) return timestamp;
    int year = std::atoi(timestamp.substr(0, 4).c_str());
    int month = std::atoi(timestamp.substr(5, 2).c_str());
    int day = std::atoi(timestamp.substr(8, 2).c_str());
    int hour = std::atoi(timestamp.substr(11, 2).c_str());
    int minute = std::atoi(timestamp.substr(14, 2).c_str());
    int second = std::atoi(timestamp.substr(17, 2).c_str());
    if (year < 2020 || month < 1 || month > 12 || day < 1 ||
        day > monthDays(year, month) || hour > 23 || minute > 59 || second > 59) {
      return timestamp;
    }
    hour += 8;
    if (hour >= 24) {
      hour -= 24;
      if (++day > monthDays(year, month)) {
        day = 1;
        if (++month > 12) {
          month = 1;
          ++year;
        }
      }
    }
    return beijingText(year, month, day, hour, minute, second);
  }

  // Push-channel test messages historically pass a Unix timestamp. Format it
  // consistently too, while retaining unknown/SMSC timestamp forms verbatim.
  if ((timestamp.size() == 10 || timestamp.size() == 13) && allDigits(timestamp)) {
    long long seconds = std::strtoll(timestamp.c_str(), nullptr, 10);
    if (timestamp.size() == 13) seconds /= 1000;
    if (seconds >= 1577836800LL) {
      std::time_t adjusted = static_cast<std::time_t>(seconds + 8LL * 3600LL);
      const std::tm* local = std::gmtime(&adjusted);
      if (local) {
        return beijingText(local->tm_year + 1900, local->tm_mon + 1, local->tm_mday,
                           local->tm_hour, local->tm_min, local->tm_sec);
      }
    }
  }
  return timestamp;
}

std::vector<std::string> splitUtf8(const std::string& text, size_t maxBytes) {
  std::vector<std::string> parts;
  if (maxBytes < 4) return parts;
  if (text.empty()) return {""};
  for (size_t start = 0; start < text.size();) {
    size_t end = std::min(start + maxBytes, text.size());
    while (end < text.size() && end > start &&
           (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    if (end == start) return {};  // Invalid UTF-8 input: never spin forever.
    parts.push_back(text.substr(start, end - start));
    start = end;
  }
  return parts;
}

bool isWecomWebhook(const std::string& url) {
  const std::string prefix = "https://qyapi.weixin.qq.com/cgi-bin/webhook/send?key=";
  return url.compare(0, prefix.size(), prefix) == 0 && url.size() > prefix.size() &&
         url.find_first_of(" \r\n\t#") == std::string::npos;
}

namespace {
void appendJoined(std::string& out, const std::string& part, const char* separator) {
  if (part.empty()) return;
  if (!out.empty()) out += separator;
  out += part;
}

const char* eventLabel(const NotificationContext& context) {
  return context.test ? "测试通知" : "收到新短信";
}
}  // namespace

std::string simInfoLabel(const NotificationContext& context) {
  std::string label;
  appendJoined(label, context.profile, " · ");
  appendJoined(label, context.simType, " · ");
  return label;
}

std::string receiverNote(const NotificationContext& context) {
  if (context.receiver.empty()) return std::string();
  return context.receiverSource == "manual" ? std::string("（手动填写）")
                                            : std::string("（卡内号码，未验证）");
}

std::string carrierInfoLabel(const NotificationContext& context) {
  std::string label = context.carrier;
  if (!context.plmn.empty()) appendJoined(label, "[" + context.plmn + "]", " ");
  return label;
}

std::string deviceInfoLabel(const NotificationContext& context) {
  std::string label;
  appendJoined(label, context.device, " · ");
  appendJoined(label, context.model, " · ");
  appendJoined(label, context.deviceId, " · ");
  return label;
}

std::string notificationHeading(const std::string& sender,
                                const std::string& timestamp,
                                const NotificationContext& context) {
  std::string heading = std::string("短信转发 · ") + eventLabel(context) + "\n";
  heading += "发送者：" + (sender.empty() ? std::string("未知发送方") : sender) + "\n";
  heading += "接收号码：" + (context.receiver.empty() ? std::string("SIM 未提供")
                                                          : context.receiver + receiverNote(context)) + "\n";
  const std::string simInfo = simInfoLabel(context);
  if (!simInfo.empty()) heading += "接收卡：" + simInfo + "\n";
  const std::string carrierInfo = carrierInfoLabel(context);
  if (!carrierInfo.empty()) heading += "运营商：" + carrierInfo + "\n";
  if (!context.iccidTail.empty()) heading += "ICCID：尾号 " + context.iccidTail + "\n";
  const std::string deviceInfo = deviceInfoLabel(context);
  if (!deviceInfo.empty()) heading += "设备：" + deviceInfo + "\n";
  const std::string displayTime = displayTimestampChina(timestamp);
  heading += "时间：" + (displayTime.empty() ? std::string("时间未知") : displayTime) + "\n";
  if (!context.complete) heading += "接收状态：分段不完整，请核对正文\n";
  return heading;
}

std::string notificationDefaultText(const std::string& sender, const std::string& message,
                                    const std::string& timestamp,
                                    const NotificationContext& context) {
  return notificationHeading(sender, timestamp, context) + "\n内容：\n" + message;
}

std::vector<TemplateField> templateFields(const std::string& sender, const std::string& message,
                                          const std::string& timestamp,
                                          const NotificationContext& context,
                                          const std::string& notification) {
  return {
      {"event", eventLabel(context)}, {"sender", sender}, {"message", message},
      {"timestamp", timestamp}, {"display_time", displayTimestampChina(timestamp)},
      {"receiver", context.receiver}, {"receiver_note", receiverNote(context)},
      {"sim_info", simInfoLabel(context)},
      {"profile", context.profile}, {"sim_type", context.simType},
      {"carrier_info", carrierInfoLabel(context)}, {"carrier", context.carrier},
      {"plmn", context.plmn}, {"iccid_tail", context.iccidTail},
      {"device_info", deviceInfoLabel(context)}, {"device", context.device},
      {"device_id", context.deviceId}, {"model", context.model},
      {"receive_status", context.complete ? std::string() : std::string("分段不完整，请核对正文")},
      {"notification", notification}};
}

namespace {
// Matches "{name}" at tpl[i], staying inside [i, end).
const TemplateField* matchField(const std::vector<TemplateField>& fields, const std::string& tpl,
                                size_t i, size_t end) {
  if (tpl[i] != '{') return nullptr;
  for (const auto& field : fields) {
    const size_t len = std::char_traits<char>::length(field.first);
    if (i + len + 2 <= end && tpl[i + len + 1] == '}' && tpl.compare(i + 1, len, field.first) == 0) {
      return &field;
    }
  }
  return nullptr;
}
}  // namespace

bool renderTextTemplate(const std::string& tpl, const std::string& sender,
                        const std::string& message, const std::string& timestamp,
                        const NotificationContext& context, std::string& out) {
  // {notification} is the built-in format, never the template itself (no recursion).
  const bool wantsDefault = tpl.find("{notification}") != std::string::npos;
  const auto fields = templateFields(
      sender, message, timestamp, context,
      wantsDefault ? notificationDefaultText(sender, message, timestamp, context) : std::string());
  out.clear();
  bool firstLine = true;
  size_t lineStart = 0;
  while (true) {
    size_t lineEnd = tpl.find('\n', lineStart);
    const bool lastLine = lineEnd == std::string::npos;
    if (lastLine) lineEnd = tpl.size();
    // Scan the template only; placeholder-looking SMS text stays literal.
    std::string line;
    bool hasField = false, hasValue = false;
    for (size_t i = lineStart; i < lineEnd;) {
      const TemplateField* field = matchField(fields, tpl, i, lineEnd);
      if (!field) {
        line += tpl[i++];  // Literal text is bounded by the stored template size.
        continue;
      }
      hasField = true;
      i += std::char_traits<char>::length(field->first) + 2;
      if (field->second.empty()) continue;
      hasValue = true;
      // This line will be kept, so the result already exceeds the cap.
      if (out.size() + line.size() + field->second.size() > kMaxRenderedTextBytes) return false;
      line += field->second;
    }
    // A line whose placeholders are all empty (e.g. no SIM number) is omitted.
    if (!hasField || hasValue) {
      if (out.size() + (firstLine ? 0 : 1) + line.size() > kMaxRenderedTextBytes) return false;
      if (!firstLine) out += '\n';
      out += line;
      firstLine = false;
    }
    if (lastLine) break;
    lineStart = lineEnd + 1;
  }
  return true;
}

bool hasVisibleText(const std::string& text) {
  return text.find_first_not_of(" \t\n\v\f\r") != std::string::npos;
}

std::string notificationText(const std::string& sender, const std::string& message,
                             const std::string& timestamp,
                             const NotificationContext& context) {
  if (!context.textTemplate.empty()) {
    std::string rendered;
    if (renderTextTemplate(context.textTemplate, sender, message, timestamp, context, rendered) &&
        hasVisibleText(rendered)) {
      return rendered;
    }
  }
  return notificationDefaultText(sender, message, timestamp, context);
}

std::string notificationTitle(const std::string& sender,
                              const NotificationContext& context) {
  // Keep SMS text out of email headers and strip control characters from labels.
  std::string title = context.test ? "短信转发测试" : "短信来自 " + sender;
  const std::string target = context.receiver.empty() ? context.profile : context.receiver;
  if (!target.empty()) title += " → " + target;
  title.erase(std::remove_if(title.begin(), title.end(), [](unsigned char c) {
    return c < 0x20 || c == 0x7f;
  }), title.end());
  auto chunks = splitUtf8(title, 160);
  return chunks.empty() ? std::string("短信通知") : chunks.front();
}

std::string webhookJson(const std::string& sender, const std::string& message,
                        const std::string& timestamp,
                        const NotificationContext& context) {
  JsonDocument doc;
  doc["sender"] = sender;
  doc["message"] = message;
  doc["timestamp"] = timestamp;
  doc["receiver"] = context.receiver;
  doc["receiverVerified"] = false;
  doc["receiverSource"] = context.receiverSource;
  doc["profile"] = context.profile;
  doc["simType"] = context.simType;
  doc["carrier"] = context.carrier;
  doc["plmn"] = context.plmn;
  doc["iccidTail"] = context.iccidTail;
  doc["device"] = context.device;
  doc["deviceId"] = context.deviceId;
  doc["model"] = context.model;
  doc["displayTime"] = displayTimestampChina(timestamp);
  doc["complete"] = context.complete;
  doc["test"] = context.test;
  std::string json;
  serializeJson(doc, json);
  return json;
}

std::string renderJsonTemplate(const std::string& body, const std::string& sender,
                               const std::string& message,
                               const std::string& timestamp,
                               const NotificationContext& context) {
  // Scan the original template only; placeholder-looking SMS text remains literal.
  const auto fields = templateFields(sender, message, timestamp, context,
                                     notificationText(sender, message, timestamp, context));
  constexpr size_t maxExpandedBytes = 16 * 1024;
  std::string result;
  result.reserve(std::min(body.size() + message.size(), maxExpandedBytes));
  for (size_t i = 0; i < body.size();) {
    if (const TemplateField* field = matchField(fields, body, i, body.size())) {
      const std::string escaped = escapeJson(field->second);
      if (escaped.size() > maxExpandedBytes - result.size()) return "";
      result += escaped;
      i += std::char_traits<char>::length(field->first) + 2;
      continue;
    }
    if (result.size() == maxExpandedBytes) return "";
    result += body[i++];
  }
  return result;
}

std::vector<std::string> wecomPayloads(const std::string& sender,
                                     const std::string& message,
                                     const std::string& timestamp,
                                     const NotificationContext& context) {
  std::string rendered;
  if (!context.textTemplate.empty() &&
      renderTextTemplate(context.textTemplate, sender, message, timestamp, context, rendered) &&
      hasVisibleText(rendered)) {
    // Custom format: split the whole rendered text; part labels only when needed.
    // A template that falls back (too long / blank) uses the built-in split below,
    // so every part keeps the receive heading.
    auto chunks = splitUtf8(rendered, 2048 - 48);
    std::vector<std::string> payloads;
    for (size_t i = 0; i < chunks.size(); ++i) {
      std::string content;
      if (chunks.size() > 1) content = "分段 " + std::to_string(i + 1) + "/" + std::to_string(chunks.size()) + "\n";
      content += chunks[i];
      payloads.push_back("{\"msgtype\":\"text\",\"text\":{\"content\":\"" + escapeJson(content) + "\"}}");
    }
    return payloads;
  }
  const std::string heading = notificationHeading(sender, timestamp, context);
  if (heading.size() > 1280) return {};
  // Leave room for part numbering. WeCom's text.content limit is in UTF-8 bytes.
  auto chunks = splitUtf8(message, 2048 - heading.size() - 48);
  std::vector<std::string> payloads;
  for (size_t i = 0; i < chunks.size(); ++i) {
    std::string content = heading;
    if (chunks.size() > 1) content += "分段 " + std::to_string(i + 1) + "/" + std::to_string(chunks.size()) + "\n";
    content += "内容：\n" + chunks[i];
    payloads.push_back("{\"msgtype\":\"text\",\"text\":{\"content\":\"" + escapeJson(content) + "\"}}");
  }
  return payloads;
}

DeliveryResult evaluateResponse(int httpCode, const std::string& body, bool requireWecomResult) {
  if (httpCode <= 0) return {false, true, "网络请求失败（" + std::to_string(httpCode) + "）"};
  if (httpCode < 200 || httpCode >= 300) {
    return {false, httpCode == 408 || httpCode == 429 || httpCode >= 500,
            "HTTP " + std::to_string(httpCode)};
  }
  JsonDocument doc;
  const auto error = deserializeJson(doc, body);
  if (error) {
    return requireWecomResult ? DeliveryResult{false, false, "企业微信返回无效 JSON"}
                             : DeliveryResult{true, false, "HTTP " + std::to_string(httpCode)};
  }
  const auto code = doc["errcode"];
  if (requireWecomResult || !code.isNull()) {
    if (!code.is<int>()) return {false, false, "响应缺少有效的 errcode"};
    const int value = code.as<int>();
    if (value != 0) {
      std::string detail = "接口拒绝（" + std::to_string(value) + "）";
      const char* message = doc["errmsg"] | "";
      auto parts = splitUtf8(message, 160);
      if (*message && !parts.empty()) detail += ": " + parts.front();
      return {false, value == -1 || value == 45009 || value == 45011, detail};
    }
    return {true, false, "企业微信已接收（errcode=0）"};
  }
  return {true, false, "HTTP " + std::to_string(httpCode)};
}

}  // namespace pushprotocol
