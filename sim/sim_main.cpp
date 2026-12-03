/**
 * Desktop simulator for the weather display.
 *
 * Feeds saved One Call 4.0 JSON responses through the firmware's own decoders
 * (src/weather_decode.cpp) and renderer (src/renderer.cpp), drawing into a framebuffer
 * with the LilyGo EPD47 library's own drawing and font code, then saves it as a PNG.
 *
 * Usage: weather_sim <out.png> <current.json> <hourly.json> <daily-4.0.json> <onecall-3.0.json> <city> <M|I>
 * Normally run via sim/run.sh, which fetches the JSON first.
 */
#include <Arduino.h>
#include <zlib.h>
#include <vector>
#include "epd_driver.h"
#include "forecast_record.h"
#include "renderer.h"
#include "settings.h"
#include "weather_decode.h"

// ---- Globals the firmware defines in main.ino / settings.cpp ----
GFXfont currentFont;
uint8_t *framebuffer;
int globalTimezoneOffset = 0;
String lastFetchErrorDetail = "";
Settings settings;
SerialStub Serial;
time_t sim_now = 0;

static Forecast_record_type WxConditions[1];
static Forecast_record_type WxHourlyForecast[max_hourly_readings];
static Forecast_record_type WxDailyForecast[max_daily_readings];

class FileStream : public Stream {
 public:
  explicit FileStream(FILE *f) : f_(f) {}
  int read() override { return fgetc(f_); }
 private:
  FILE *f_;
};

static bool decodeFile(const char *path, bool (*decode)(Stream &, String &)) {
  FILE *f = fopen(path, "rb");
  if (!f) { fprintf(stderr, "cannot open %s\n", path); return false; }
  FileStream s(f);
  String err;
  bool ok = decode(s, err);
  fclose(f);
  if (!ok) fprintf(stderr, "failed to decode %s: %s\n", path, err.c_str());
  return ok;
}

// ---- PNG writer (8-bit grayscale) ----
static void putU32(std::vector<uint8_t> &v, uint32_t x) {
  for (int i = 3; i >= 0; i--) v.push_back((x >> (i * 8)) & 0xFF);
}
static void writeChunk(FILE *f, const char *type, const std::vector<uint8_t> &data) {
  std::vector<uint8_t> buf;
  putU32(buf, data.size());
  buf.insert(buf.end(), type, type + 4);
  buf.insert(buf.end(), data.begin(), data.end());
  putU32(buf, crc32(0, buf.data() + 4, buf.size() - 4));
  fwrite(buf.data(), 1, buf.size(), f);
}
static bool writePng(const char *path) {
  // Framebuffer is 4 bits/pixel: even x in the low nibble, odd x in the high nibble.
  std::vector<uint8_t> raw;
  for (int y = 0; y < EPD_HEIGHT; y++) {
    raw.push_back(0); // filter: none
    for (int x = 0; x < EPD_WIDTH; x++) {
      uint8_t b = framebuffer[y * EPD_WIDTH / 2 + x / 2];
      raw.push_back(((x % 2) ? (b >> 4) : (b & 0x0F)) * 17);
    }
  }
  uLongf zlen = compressBound(raw.size());
  std::vector<uint8_t> z(zlen);
  compress(z.data(), &zlen, raw.data(), raw.size());
  z.resize(zlen);

  FILE *f = fopen(path, "wb");
  if (!f) return false;
  static const uint8_t sig[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  fwrite(sig, 1, sizeof(sig), f);
  std::vector<uint8_t> ihdr;
  putU32(ihdr, EPD_WIDTH);
  putU32(ihdr, EPD_HEIGHT);
  ihdr.insert(ihdr.end(), {8, 0, 0, 0, 0}); // 8-bit grayscale
  writeChunk(f, "IHDR", ihdr);
  writeChunk(f, "IDAT", z);
  writeChunk(f, "IEND", {});
  fclose(f);
  return true;
}

int main(int argc, char **argv) {
  if (argc != 8) {
    fprintf(stderr, "usage: %s <out.png> <current.json> <hourly.json> <daily-4.0.json> <onecall-3.0.json> <city> <M|I>\n", argv[0]);
    return 2;
  }
  setenv("TZ", "UTC", 1); // The device never sets a timezone: its localtime() is UTC
  tzset();

  memset(&settings, 0, sizeof(settings));
  strncpy(settings.City, argv[6], sizeof(settings.City) - 1);
  strncpy(settings.Units, argv[7], sizeof(settings.Units) - 1);

  if (!decodeFile(argv[2], [](Stream &s, String &e) { return DecodeCurrentWeather(s, WxConditions, e); }) ||
      !decodeFile(argv[3], [](Stream &s, String &e) { return DecodeHourlyForecast(s, WxHourlyForecast, e); })) {
    return 1;
  }
  // Daily: 4.0 with One Call 3.0 as the fallback, as in obtainWeatherData()
  if (decodeFile(argv[4], [](Stream &s, String &e) { return DecodeDailyForecast(s, WxDailyForecast, WxConditions, e); })) {
    printf("daily forecast: 4.0\n");
  } else if (decodeFile(argv[5], [](Stream &s, String &e) { return DecodeDailyForecast30(s, WxDailyForecast, WxConditions, e); })) {
    printf("daily forecast: 3.0 fallback\n");
  } else {
    return 1;
  }

  // Same as the firmware: RTC = API time (UTC), local time = UTC + API timezone offset.
  sim_now = WxConditions[0].Dt;
  globalTimezoneOffset = WxConditions[0].FTimezone;

  // Date/time strings, as built by UpdateLocalTime() in main.ino
  time_t local = sim_now + globalTimezoneOffset;
  struct tm localTm = *gmtime(&local);
  char weekday[20], month[20], dateStr[40], timeStr[30];
  strftime(weekday, sizeof(weekday), "%A", &localTm);
  strftime(month, sizeof(month), "%B", &localTm);
  snprintf(dateStr, sizeof(dateStr), "%s, %s %d", weekday, month, localTm.tm_mday);
  strftime(timeStr, sizeof(timeStr), String(settings.Units) == "M" ? "%H:%M:%S" : "%r", &localTm);

  framebuffer = (uint8_t *)malloc(EPD_WIDTH * EPD_HEIGHT / 2);
  memset(framebuffer, 0xFF, EPD_WIDTH * EPD_HEIGHT / 2);

  // Same draw sequence as DisplayWeather() in main.ino
  time_t now = time(NULL);
  struct tm *timeInfo = localtime(&now);
  const int wifiSignal = -60;        // Simulated RSSI (dBm)
  const uint32_t batteryMv = 4100;   // Simulated battery voltage
  drawLocationDate(settings.City, dateStr);
  drawCurrentConditions(WxConditions, wifiSignal);
  drawForecast(WxDailyForecast, max_daily_readings, timeInfo);
  drawOutlookGraph(WxHourlyForecast, max_hourly_readings, timeInfo);
  drawStatusBar("", timeStr, wifiSignal, batteryMv);

  if (!writePng(argv[1])) { fprintf(stderr, "cannot write %s\n", argv[1]); return 1; }
  printf("wrote %s\n", argv[1]);
  return 0;
}
