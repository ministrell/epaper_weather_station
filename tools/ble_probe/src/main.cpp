// BLE probe: active-scans and prints raw advertisement payloads from SwitchBot devices
// (service data 0xFD3D / 0x0D00, or manufacturer data with company ID 0x0969),
// plus everything from the target MAC.
#include <Arduino.h>
#include <NimBLEDevice.h>

static const char *TARGET_MAC = "b0:e9:fe:fd:16:da";

static String hex(const std::string &s) {
  String out;
  char b[4];
  for (unsigned char c : s) { snprintf(b, sizeof(b), "%02X ", c); out += b; }
  return out;
}

class Cb : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice *d) override {
    std::string addr = d->getAddress().toString();
    bool target = (addr == TARGET_MAC);
    bool switchbot = target;
    std::string mfr = d->haveManufacturerData() ? d->getManufacturerData() : "";
    if (mfr.size() >= 2 && (uint8_t)mfr[0] == 0x69 && (uint8_t)mfr[1] == 0x09) switchbot = true;
    for (int i = 0; i < d->getServiceDataCount(); i++) {
      uint16_t u = d->getServiceDataUUID(i).getNative()->u16.value;
      if (u == 0xFD3D || u == 0x0D00) switchbot = true;
    }
    if (!switchbot) return;

    Serial.printf("%s %s rssi=%d name='%s'\n", target ? "TARGET" : "switchbot", addr.c_str(),
                  d->getRSSI(), d->getName().c_str());
    if (!mfr.empty()) Serial.printf("  mfr[%u]: %s\n", (unsigned)mfr.size(), hex(mfr).c_str());
    for (int i = 0; i < d->getServiceDataCount(); i++) {
      std::string sd = d->getServiceData(i);
      Serial.printf("  svc %s [%u]: %s\n", d->getServiceDataUUID(i).toString().c_str(),
                    (unsigned)sd.size(), hex(sd).c_str());
    }
  }
};

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\nBLE probe starting");
  NimBLEDevice::init("");
  NimBLEScan *scan = NimBLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new Cb(), true);  // true = report duplicates
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(99);
}

void loop() {
  Serial.println("--- scan ---");
  NimBLEDevice::getScan()->start(8, false);
  NimBLEDevice::getScan()->clearResults();
  delay(2000);
}
