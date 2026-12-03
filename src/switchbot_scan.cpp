// BLE scan for SwitchBot meters (device only; sim/ uses saved fixtures instead).
#include "switchbot_scan.h"

#if __has_include(<NimBLEDevice.h>)
#include <NimBLEDevice.h>
#include <string.h>

static const SwitchBotSensor *gSensors;
static SwitchBotReading *gReadings;
static bool *gFound;
static int gCount;

static int findSensor(const uint8_t *mac) {
  for (int i = 0; i < gCount; i++) {
    if (memcmp(gSensors[i].mac, mac, 6) == 0) return i;
  }
  return -1;
}

class SwitchBotScanCallbacks : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice *d) override {
    std::string mfr = d->haveManufacturerData() ? d->getManufacturerData() : std::string();
    std::string svc;
    for (int i = 0; i < d->getServiceDataCount(); i++) {
      NimBLEUUID u = d->getServiceDataUUID(i);
      if (u == NimBLEUUID((uint16_t)0xFD3D) || u == NimBLEUUID((uint16_t)0x0D00)) {
        svc = d->getServiceData(i);
        break;
      }
    }
    if (mfr.empty() && svc.empty()) return;

    // Prefer the MAC embedded in the manufacturer data; fall back to the BLE address
    // (NimBLE stores it little-endian).
    uint8_t mac[6];
    SwitchBotReading r = {};
    r.battery = -1;
    bool haveMac = false;
    bool ok = decodeSwitchBotAdvert((const uint8_t *)mfr.data(), mfr.size(),
                                    (const uint8_t *)svc.data(), svc.size(), r, mac, haveMac);
    if (!ok) return;
    if (!haveMac) {
      const uint8_t *a = d->getAddress().getNative();
      for (int i = 0; i < 6; i++) mac[i] = a[5 - i];
    }
    int idx = findSensor(mac);
    if (idx < 0) return;

    r.valid = true;
    r.rssi = d->getRSSI();
    r.seenAt = time(NULL);
    if (r.battery < 0) r.battery = gReadings[idx].battery;  // keep the last known battery
    gReadings[idx] = r;
    gFound[idx] = true;

    bool all = true;
    for (int i = 0; i < gCount; i++) all = all && gFound[i];
    if (all) NimBLEDevice::getScan()->stop();
  }
};

int scanSwitchBot(const SwitchBotSensor *sensors, int count, SwitchBotReading *readings, uint32_t seconds) {
  if (count <= 0) return 0;
  bool found[MAX_SWITCHBOT_SENSORS] = {};
  gSensors = sensors;
  gReadings = readings;
  gFound = found;
  gCount = count;

  NimBLEDevice::init("");
  NimBLEScan *scan = NimBLEDevice::getScan();
  SwitchBotScanCallbacks callbacks;
  scan->setAdvertisedDeviceCallbacks(&callbacks, true);
  scan->setActiveScan(true);  // some meter firmware sends the service data only in the scan response
  scan->setInterval(100);
  scan->setWindow(99);
  scan->start(seconds, false);  // blocks until timeout or stop() once every sensor is found
  scan->clearResults();
  NimBLEDevice::deinit(true);   // release the controller and its memory

  int n = 0;
  for (int i = 0; i < count; i++) n += found[i];
  return n;
}

#else

int scanSwitchBot(const SwitchBotSensor *, int, SwitchBotReading *, uint32_t) { return 0; }

#endif
