#include "switchbot.h"
#include <string.h>
#include <stdio.h>
#include <ctype.h>

static bool parseMac(const char *s, size_t len, uint8_t *mac) {
  // Accept "B0:E9:FE:FD:16:DA" (also with '-' or no separators)
  int n = 0;
  int nibble = -1;
  for (size_t i = 0; i < len; i++) {
    char c = s[i];
    if (c == ':' || c == '-' || c == ' ') continue;
    if (!isxdigit((unsigned char)c)) return false;
    int v = isdigit((unsigned char)c) ? c - '0' : (toupper((unsigned char)c) - 'A' + 10);
    if (nibble < 0) {
      nibble = v;
    } else {
      if (n >= 6) return false;
      mac[n++] = (uint8_t)((nibble << 4) | v);
      nibble = -1;
    }
  }
  return n == 6 && nibble < 0;
}

int parseSwitchBotSensors(const char *config, SwitchBotSensor *out, int max) {
  int count = 0;
  const char *p = config;
  while (p && *p && count < max) {
    const char *end = strchr(p, ';');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    const char *eq = (const char *)memchr(p, '=', len);
    size_t macLen = eq ? (size_t)(eq - p) : len;

    SwitchBotSensor s;
    memset(&s, 0, sizeof(s));
    if (parseMac(p, macLen, s.mac)) {
      if (eq) {
        const char *lbl = eq + 1;
        size_t lblLen = len - macLen - 1;
        while (lblLen && *lbl == ' ') { lbl++; lblLen--; }
        while (lblLen && lbl[lblLen - 1] == ' ') lblLen--;
        if (lblLen >= sizeof(s.label)) lblLen = sizeof(s.label) - 1;
        memcpy(s.label, lbl, lblLen);
      }
      if (!s.label[0]) snprintf(s.label, sizeof(s.label), "%02X%02X", s.mac[4], s.mac[5]);
      out[count++] = s;
    }
    p = end ? end + 1 : nullptr;
  }
  return count;
}

bool decodeSwitchBotAdvert(const uint8_t *mfr, size_t mfrLen, const uint8_t *svc, size_t svcLen,
                           SwitchBotReading &r, uint8_t *macOut, bool &haveMac) {
  haveMac = false;
  bool got = false;

  // Battery: byte 2 of the service data on all meter models
  if (svc && svcLen >= 3) r.battery = svc[2] & 0x7F;

  if (mfr && mfrLen >= 13 && mfr[0] == 0x69 && mfr[1] == 0x09) {
    // Meter Pro / Outdoor Meter / newer Meter firmware:
    // [0-1] company ID, [2-7] MAC, [8] sequence, [9] flags, [10-12] temp decimal, temp int, humidity
    memcpy(macOut, mfr + 2, 6);
    haveMac = true;
    float t = (mfr[11] & 0x7F) + (mfr[10] & 0x0F) / 10.0f;
    r.tempC = (mfr[11] & 0x80) ? t : -t;
    r.humidity = mfr[12] & 0x7F;
    got = true;
  } else if (svc && svcLen >= 6) {
    // Older Meter / Meter Plus firmware: everything in the service data
    float t = (svc[4] & 0x7F) + (svc[3] & 0x0F) / 10.0f;
    r.tempC = (svc[4] & 0x80) ? t : -t;
    r.humidity = svc[5] & 0x7F;
    got = true;
  }
  return got;
}
