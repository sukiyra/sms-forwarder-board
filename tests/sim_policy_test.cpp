#include "sim_policy.h"

#include <cassert>
#include <cstring>
#include <iostream>

using simpolicy::PhoneSource;

int main() {
  assert(!simpolicy::hardwareErrorIsPersistent(0));
  assert(!simpolicy::hardwareErrorIsPersistent(29999));
  assert(simpolicy::hardwareErrorIsPersistent(30000));
  assert(!simpolicy::configurationErrorIsPersistent(59999));
  assert(simpolicy::configurationErrorIsPersistent(60000));

  // A typed number belongs to the card it was saved for.
  assert(!simpolicy::manualPhoneApplies("", "4321", "4321"));
  assert(!simpolicy::manualPhoneApplies(nullptr, nullptr, nullptr));
  assert(simpolicy::manualPhoneApplies("13800138000", "4321", "4321"));
  assert(!simpolicy::manualPhoneApplies("13800138000", "4321", "1234"));
  assert(!simpolicy::manualPhoneApplies("13800138000", "4321", ""));
  assert(!simpolicy::manualPhoneApplies("13800138000", "4321", nullptr));
  // Saved while the ICCID was unreadable: applies to any card.
  assert(simpolicy::manualPhoneApplies("13800138000", "", "1234"));
  assert(simpolicy::manualPhoneApplies("13800138000", nullptr, ""));

  // No card: nothing to show, even with a stored number.
  assert(simpolicy::phoneSource(false, true, "+8613800138000", "13800138000", "", "4321") ==
         PhoneSource::None);
  // The card's own number wins over a typed one.
  assert(simpolicy::phoneSource(true, true, "+8613800138000", "13900139000", "4321", "4321") ==
         PhoneSource::Sim);
  assert(simpolicy::phoneSource(true, false, "+8613800138000", "", "", "") == PhoneSource::Sim);
  // Card number not read yet: wait instead of showing the typed one first.
  assert(simpolicy::phoneSource(true, false, "", "13900139000", "4321", "4321") ==
         PhoneSource::None);
  // Card stores no number: the typed one, if it belongs to this card.
  assert(simpolicy::phoneSource(true, true, "", "13900139000", "4321", "4321") ==
         PhoneSource::Manual);
  assert(simpolicy::phoneSource(true, true, "", "13900139000", "4321", "1234") ==
         PhoneSource::None);
  assert(simpolicy::phoneSource(true, true, "", "13900139000", "", "1234") ==
         PhoneSource::Manual);
  assert(simpolicy::phoneSource(true, true, "", "", "", "1234") == PhoneSource::None);
  assert(simpolicy::phoneSource(true, true, nullptr, nullptr, nullptr, nullptr) ==
         PhoneSource::None);

  assert(std::strcmp(simpolicy::phoneSourceName(PhoneSource::Sim), "sim") == 0);
  assert(std::strcmp(simpolicy::phoneSourceName(PhoneSource::Manual), "manual") == 0);
  assert(std::strcmp(simpolicy::phoneSourceName(PhoneSource::None), "") == 0);

  std::cout << "SIM recovery policy tests passed\n";
  return 0;
}
