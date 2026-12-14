#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pushprotocol {

struct DeliveryResult {
  bool ok;
  bool retryable;
  std::string detail;
};

struct NotificationContext {
  std::string receiver;
  // Where `receiver` came from: "sim" (the card's own number, AT+CNUM), "manual"
  // (typed on the settings page) or "" (unknown; treated like "sim").
  std::string receiverSource;
  std::string profile;
  std::string simType;
  std::string carrier;
  std::string plmn;
  std::string iccidTail;
  std::string device;
  std::string deviceId;
  std::string model;
  // User-defined plain-text body template; empty selects the built-in format.
  std::string textTemplate;
  bool complete = true;
  bool test = false;
};

// Stored template limit (UTF-8 bytes).
constexpr size_t kMaxTextTemplateBytes = 1024;
// Rendered custom body limit (UTF-8 bytes). Larger renders fall back to the
// built-in format: about 1.5x the longest built-in body (10-part SMS), and small
// enough for Telegram/Bark limits and the URL-encoding copies on a 320 KB heap.
constexpr size_t kMaxRenderedTextBytes = 4096;

using TemplateField = std::pair<const char*, std::string>;

std::string escapeJson(const std::string& text);
std::string encodeUrl(const std::string& text);
std::string escapeHtml(const std::string& text);
std::string displayTimestampChina(const std::string& timestamp);
// Labels shared by the built-in heading and the {sim_info}/{carrier_info}/
// {device_info} placeholders, so a template can reproduce the built-in lines.
std::string simInfoLabel(const NotificationContext& context);
// Note after the receiving number ("（卡内号码，未验证）" / "（手动填写）"); empty
// without a number. Shared by the built-in heading and {receiver_note}.
std::string receiverNote(const NotificationContext& context);
std::string carrierInfoLabel(const NotificationContext& context);
std::string deviceInfoLabel(const NotificationContext& context);
std::string notificationHeading(const std::string& sender,
                                const std::string& timestamp,
                                const NotificationContext& context);
// Built-in format, ignoring context.textTemplate.
std::string notificationDefaultText(const std::string& sender, const std::string& message,
                                    const std::string& timestamp,
                                    const NotificationContext& context);
// Placeholder names and values shared by text templates, JSON templates and the
// web preview. `notification` is the value used for {notification}.
std::vector<TemplateField> templateFields(const std::string& sender, const std::string& message,
                                          const std::string& timestamp,
                                          const NotificationContext& context,
                                          const std::string& notification);
// Expands a plain-text template. A template line that contains placeholders
// which all expand to empty strings is dropped. Returns false when the result
// would exceed kMaxRenderedTextBytes.
bool renderTextTemplate(const std::string& tpl, const std::string& sender,
                        const std::string& message, const std::string& timestamp,
                        const NotificationContext& context, std::string& out);
// True when text has a character other than ASCII whitespace (" \t\n\v\f\r").
bool hasVisibleText(const std::string& text);
// context.textTemplate when it renders to visible text, else the built-in format.
std::string notificationText(const std::string& sender, const std::string& message,
                             const std::string& timestamp,
                             const NotificationContext& context);
std::string notificationTitle(const std::string& sender,
                              const NotificationContext& context);
std::string webhookJson(const std::string& sender, const std::string& message,
                        const std::string& timestamp,
                        const NotificationContext& context);
std::string renderJsonTemplate(const std::string& body, const std::string& sender,
                               const std::string& message,
                               const std::string& timestamp,
                               const NotificationContext& context);
std::vector<std::string> splitUtf8(const std::string& text, size_t maxBytes);
std::vector<std::string> wecomPayloads(const std::string& sender,
                                     const std::string& message,
                                     const std::string& timestamp,
                                     const NotificationContext& context = {});
bool isWecomWebhook(const std::string& url);
DeliveryResult evaluateResponse(int httpCode, const std::string& body,
                                bool requireWecomResult);

struct RetrySchedule {
  uint8_t failures = 0;
  uint32_t readyAt = 0;
  bool ready(uint32_t now) const { return static_cast<int32_t>(now - readyAt) >= 0; }
  bool retry(uint32_t now) {
    if (++failures >= 3) return false;
    readyAt = now + (failures == 1 ? 10000U : 30000U);
    return true;
  }
};

}  // namespace pushprotocol
