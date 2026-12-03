#ifndef __SWITCHBOT_SCAN_H__
#define __SWITCHBOT_SCAN_H__

#include "switchbot.h"

// Active BLE scan for up to `seconds`, stopping early once every sensor has reported.
// Updates readings[i] for each sensor heard (others are left as they were).
// Returns the number of sensors heard. Without NimBLE (e.g. the S3 build) it returns 0.
int scanSwitchBot(const SwitchBotSensor *sensors, int count, SwitchBotReading *readings, uint32_t seconds);

#endif
