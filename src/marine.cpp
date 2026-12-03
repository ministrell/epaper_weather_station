#include "marine.h"
#include <ArduinoJson.h>
#include <math.h>
#include <string.h>
#include <ctype.h>

static const float MS_TO_KT = 1.943844f;

void clearMarineData(MarineData &m) {
  memset(&m, 0, sizeof(m));
}

// "2026-12-02 14:50" (UTC) -> time_t, without relying on timegm()
static time_t parseUtcStamp(const char *s) {
  int y, mo, d, h, mi;
  if (!s || sscanf(s, "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) != 5) return 0;
  // days from civil (Howard Hinnant's algorithm)
  y -= mo <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const long days = (long)era * 146097 + (long)doe - 719468;
  return (time_t)(days * 86400L + h * 3600L + mi * 60L);
}

bool decodeMarineOwm(Stream &json, MarineData &m, String &err) {
  StaticJsonDocument<512> filter;  // too small and keys are silently dropped
  filter["timezone_offset"] = true;
  filter["current"]["dt"] = true;
  filter["current"]["sunset"] = true;
  JsonObject h = filter["hourly"].createNestedObject();
  h["dt"] = true;
  h["temp"] = true;
  h["wind_speed"] = true;
  h["wind_gust"] = true;
  h["wind_deg"] = true;

  DynamicJsonDocument doc(12 * 1024);
  DeserializationError e = deserializeJson(doc, json, DeserializationOption::Filter(filter));
  if (e) { err = e.c_str(); return false; }
  if (!doc["current"]["dt"]) { err = "no current.dt"; return false; }

  m.now = doc["current"]["dt"].as<long>();
  m.sunset = doc["current"]["sunset"].as<long>();
  m.tzOffset = doc["timezone_offset"].as<int>();
  m.hourCount = 0;
  for (JsonObject o : doc["hourly"].as<JsonArray>()) {
    if (m.hourCount >= MARINE_MAX_HOURS) break;
    MarineHour &mh = m.hours[m.hourCount++];
    mh.t = o["dt"].as<long>();
    mh.tempC = o["temp"].as<float>();
    mh.windKt = o["wind_speed"].as<float>() * MS_TO_KT;
    mh.gustKt = (o.containsKey("wind_gust") ? o["wind_gust"].as<float>() : o["wind_speed"].as<float>()) * MS_TO_KT;
    mh.windDeg = o["wind_deg"].as<float>();
  }
  m.haveOwm = m.hourCount > 0;
  if (!m.haveOwm) err = "no hourly data";
  return m.haveOwm;
}

bool decodeNoaaTides(Stream &json, MarineData &m, String &err) {
  DynamicJsonDocument doc(4 * 1024);
  DeserializationError e = deserializeJson(doc, json);
  if (e) { err = e.c_str(); return false; }
  if (doc.containsKey("error")) { err = doc["error"]["message"] | "NOAA error"; return false; }
  m.tideCount = 0;
  for (JsonObject p : doc["predictions"].as<JsonArray>()) {
    if (m.tideCount >= MARINE_MAX_TIDES) break;
    TideEvent &t = m.tides[m.tideCount];
    t.t = parseUtcStamp(p["t"] | "");
    t.ft = atof(p["v"] | "0");
    t.high = String(p["type"] | "") == "H";
    if (t.t) m.tideCount++;
  }
  if (m.tideCount == 0) { err = "no predictions"; return false; }
  return true;
}

bool decodeNoaaWaterTemp(Stream &json, MarineData &m, String &err) {
  DynamicJsonDocument doc(1024);
  DeserializationError e = deserializeJson(doc, json);
  if (e) { err = e.c_str(); return false; }
  const char *v = doc["data"][0]["v"];
  if (!v || !*v) { err = "no water temperature"; return false; }
  m.waterTempC = atof(v);
  m.haveWater = true;
  return true;
}

// Copy text, collapsing runs of whitespace (the product wraps lines at ~70 chars).
static void copyCollapsed(char *dst, size_t cap, const char *src, size_t len) {
  size_t o = 0;
  bool space = false;
  for (size_t i = 0; i < len && o + 1 < cap; i++) {
    char c = src[i];
    if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
      space = o > 0;
      continue;
    }
    if (space && o + 2 < cap) dst[o++] = ' ';
    space = false;
    dst[o++] = c;
  }
  dst[o] = '\0';
}

bool parseNwsCoastal(const char *text, MarineData &m) {
  m.headline[0] = '\0';
  m.periodCount = 0;
  if (!text) return false;

  // Only the zone's own section: from "PZZ530-" to "$$"
  const char *p = strstr(text, "PZZ530-");
  if (!p) p = text;
  const char *end = strstr(p, "$$");
  if (!end) end = p + strlen(p);

  // Headline: first "...TEXT..." block
  const char *h = strstr(p, "\n...");
  if (h && h < end) {
    h += 4;
    const char *he = strstr(h, "...");
    if (he && he < end) copyCollapsed(m.headline, sizeof(m.headline), h, he - h);
  }

  // Periods: lines starting with ".NAME..."
  const char *q = p;
  while ((q = strstr(q, "\n.")) && q < end && m.periodCount < MARINE_MAX_PERIODS) {
    q += 2;
    if (*q == '.') continue;  // a "...headline..." line
    const char *dots = strstr(q, "...");
    if (!dots || dots > end) break;
    const char *next = strstr(dots, "\n.");
    if (!next || next > end) next = end;
    MarinePeriod &per = m.periods[m.periodCount++];
    copyCollapsed(per.name, sizeof(per.name), q, dots - q);
    copyCollapsed(per.text, sizeof(per.text), dots + 3, next - (dots + 3));
    q = next;
  }
  return m.periodCount > 0;
}

time_t marineDayStart(const MarineData &m, bool &tomorrow) {
  tomorrow = m.sunset && m.now >= m.sunset;
  time_t local = m.now + m.tzOffset;
  time_t midnightLocal = local - (local % 86400);
  if (tomorrow) midnightLocal += 86400;
  return midnightLocal - m.tzOffset;
}

bool tideHeightAt(const MarineData &m, time_t t, float &ft) {
  for (int i = 0; i + 1 < m.tideCount; i++) {
    const TideEvent &a = m.tides[i], &b = m.tides[i + 1];
    if (t >= a.t && t <= b.t && b.t > a.t) {
      float f = (float)(t - a.t) / (float)(b.t - a.t);
      ft = a.ft + (b.ft - a.ft) * (1.0f - cosf((float)M_PI * f)) / 2.0f;
      return true;
    }
  }
  return false;
}

static bool isNightPeriod(const char *name) {
  return strstr(name, "NIGHT") != nullptr || strcmp(name, "OVERNIGHT") == 0;
}

int marinePeriodIndex(const MarineData &m, bool tomorrow) {
  if (m.periodCount == 0) return -1;
  if (!tomorrow) return 0;
  // Tomorrow: the first daytime period after the current one
  // (e.g. TONIGHT, THU, THU NIGHT -> THU).
  for (int i = 1; i < m.periodCount; i++) {
    if (!isNightPeriod(m.periods[i].name)) return i;
  }
  return 0;
}

String marineTideBeginDate(time_t dayStartUtc) {
  // Start a day early so the curve has an event before 06:00; request range=96 h from here.
  time_t t = dayStartUtc - 86400;
  struct tm g;
  gmtime_r(&t, &g);
  char buf[12];
  snprintf(buf, sizeof(buf), "%04d%02d%02d", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday);
  return String(buf);
}
