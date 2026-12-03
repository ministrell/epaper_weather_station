#ifndef __SWITCHBOT_H__
#define __SWITCHBOT_H__

// SwitchBot meter config parsing and BLE advertisement decoding.
// No hardware dependencies, so it also builds in sim/.

#include <stdint.h>
#include <stddef.h>
#include <time.h>

#define MAX_SWITCHBOT_SENSORS 4

struct SwitchBotSensor {
  uint8_t mac[6];
  char label[24];
};

struct SwitchBotReading {
  bool valid;        // a reading has been received (this wake or an earlier one)
  float tempC;
  int humidity;      // %
  int battery;       // %, -1 if unknown
  int rssi;          // dBm
  time_t seenAt;     // UTC time of the reading
};

// Parse "B0:E9:FE:FD:16:DA=Label;EE:B3:03:C6:3E:31=Outdoor" into up to `max` sensors.
// Entries with a bad MAC are skipped; a missing label defaults to the last two MAC bytes.
int parseSwitchBotSensors(const char *config, SwitchBotSensor *out, int max);

// Decode one advertisement. `mfr` is the manufacturer data including the 2-byte company ID
// (0x0969), `svc` the 0xFD3D/0x0D00 service data; either may be null. Fills temp/humidity/battery
// and returns true if the packet carried a reading. Also outputs the MAC embedded in `mfr`
// (if present) into `macOut`, so callers can match devices that use random addresses.
bool decodeSwitchBotAdvert(const uint8_t *mfr, size_t mfrLen, const uint8_t *svc, size_t svcLen,
                           SwitchBotReading &r, uint8_t *macOut, bool &haveMac);

#endif
