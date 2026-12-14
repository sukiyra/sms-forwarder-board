#ifndef SMS_PROCESS_H
#define SMS_PROCESS_H

#include "globals.h"

void initConcatBuffer();
int findOrCreateConcatSlot(int refNumber, const char* sender, int totalParts);
String assembleConcatSms(int slot);
void clearConcatSlot(int slot);
void checkConcatTimeout();
void checkSmsReceiveTimeout();
bool smsReceiverAwaitingPdu();
void smsStoredMessageLoop();
bool smsStoredMessageIsBusy();
void smsScanStoredMessages(const char* memory, uint16_t lastIndex);
// The SIM range read after every SIM-ready (boot, card change, modem restart).
constexpr uint16_t SMS_BOOT_SCAN_LAST_INDEX = 50;
void smsResetForSimChange();
String readSerialLine(HardwareSerial& port);
void dispatchSerial1Byte(char value, bool debugLog = false);
bool isHexString(const String& str);
bool isInNumberBlackList(const char* sender);
bool isAdmin(const char* sender);
void processAdminCommand(const char* sender, const char* text);
// Carries out an administrator RESET once its SMS is deleted from SIM storage.
void smsAdminRestartLoop();
bool processSmsContent(const char* sender, const char* text, const char* timestamp);
void checkSerial1URC();

#endif
