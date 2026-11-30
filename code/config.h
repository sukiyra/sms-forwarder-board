#ifndef CONFIG_H
#define CONFIG_H

#include "globals.h"

// false when any NVS write failed (usually a full partition). Not atomic: keys written
// before the failure (and removals) stay stored, the failed key keeps its old value.
bool saveConfig();
// Same, but writes only the WiFi list, so unrelated settings cannot fail a WiFi save.
bool saveWifiConfig();
// Reads every setting from NVS into config; also used to resync RAM after a failed save.
void loadConfig();
bool isPushChannelValid(const PushChannel& ch);
bool isConfigValid();
String getDeviceUrl();
uint32_t configTaskLastRun(int index);
// false when the time could not be stored in NVS (it is still cached for this boot).
bool configRecordTaskRun(int index, uint32_t epoch);

#endif
