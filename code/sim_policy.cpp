#include "sim_policy.h"

#include <string.h>

namespace simpolicy {

namespace {

bool empty(const char* value) {
  return !value || !*value;
}

}  // namespace

bool hardwareErrorIsPersistent(uint32_t elapsedMs) {
  return elapsedMs >= HARDWARE_ERROR_GRACE_MS;
}

bool configurationErrorIsPersistent(uint32_t elapsedMs) {
  return elapsedMs >= CONFIGURATION_ERROR_GRACE_MS;
}

bool manualPhoneApplies(const char* manual, const char* manualIccidTail,
                        const char* currentIccidTail) {
  if (empty(manual)) return false;
  if (empty(manualIccidTail)) return true;
  return !empty(currentIccidTail) && strcmp(manualIccidTail, currentIccidTail) == 0;
}

PhoneSource phoneSource(bool simPresent, bool cnumChecked, const char* cnum,
                        const char* manual, const char* manualIccidTail,
                        const char* currentIccidTail) {
  if (!simPresent) return PhoneSource::None;
  if (!empty(cnum)) return PhoneSource::Sim;
  if (!cnumChecked) return PhoneSource::None;
  return manualPhoneApplies(manual, manualIccidTail, currentIccidTail) ? PhoneSource::Manual
                                                                       : PhoneSource::None;
}

const char* phoneSourceName(PhoneSource source) {
  switch (source) {
    case PhoneSource::Sim: return "sim";
    case PhoneSource::Manual: return "manual";
    default: return "";
  }
}

}  // namespace simpolicy
