#ifndef SIM_POLICY_H
#define SIM_POLICY_H

#include <stdint.h>

namespace simpolicy {

constexpr uint32_t HARDWARE_ERROR_GRACE_MS = 30000UL;
constexpr uint32_t CONFIGURATION_ERROR_GRACE_MS = 60000UL;

bool hardwareErrorIsPersistent(uint32_t elapsedMs);
bool configurationErrorIsPersistent(uint32_t elapsedMs);

// Where the board's own phone number ("本机号码") comes from.
enum class PhoneSource : uint8_t {
  None,    // no number to show
  Sim,     // read from the card with AT+CNUM (unverified: whatever the card stores)
  Manual   // typed on the settings page because the card stores none
};

// A number typed on the settings page belongs to the card whose ICCID tail was
// read when it was saved, so a swapped card never shows another card's number.
// An empty stored tail (saved while the ICCID was unreadable) applies to any card.
bool manualPhoneApplies(const char* manual, const char* manualIccidTail,
                        const char* currentIccidTail);

// The number to show and where it came from. The card's own number wins; the
// typed one is used only once AT+CNUM has been tried for the inserted card and
// returned nothing, so the shown number does not flip from typed to card while
// the card is still being set up.
PhoneSource phoneSource(bool simPresent, bool cnumChecked, const char* cnum,
                        const char* manual, const char* manualIccidTail,
                        const char* currentIccidTail);

// "sim", "manual" or "" (used in JSON and in the discovery reply).
const char* phoneSourceName(PhoneSource source);

}  // namespace simpolicy

#endif
