#ifndef SIM_MANAGER_H
#define SIM_MANAGER_H

#include <Arduino.h>

#include "sim_policy.h"

void simManagerBegin();
void simManagerLoop();
void simManagerInvalidate();
void simManagerRestoreSmsConfiguration();

bool simManagerIsBusy();
bool simManagerIsKnown();
bool simManagerIsPresent();
bool simManagerIsReady();
bool simManagerSmsReady();
String simManagerIccidTail();
String simManagerPhoneNumber();  // raw AT+CNUM value ("" = none or not read yet)
// 本机号码 to show: the card's own number, or the one typed on the settings page
// for this card; "" with PhoneSource::None when neither applies.
simpolicy::PhoneSource simManagerDisplayPhone(String &number);
// Whether the typed number belongs to the inserted card (see simpolicy).
bool simManagerManualPhoneApplies();
String simManagerHomePlmn();
int simManagerRegistrationStatus();
bool simManagerIsRoaming();
void simManagerCaptureIccid(const String &response);
bool simManagerSignalKnown();
bool simManagerSignalRsrqKnown();
int simManagerSignalRsrpDbm();
int simManagerSignalRsrqTenthsDb();
int simManagerSignalRsrpRaw();
unsigned long simManagerSignalUpdatedAt();
const char* simManagerStateName();
const char* simManagerMessage();
// The modem's last answer to AT+CPIN? (first verdict line), for diagnosis.
String simManagerLastCpinResponse();
uint32_t simManagerGeneration();
unsigned long simManagerChangedAt();

#endif
