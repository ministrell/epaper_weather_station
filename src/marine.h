#ifndef __MARINE_H__
#define __MARINE_H__

// Marine screen data (Berkeley Marina): decoders and helpers.
// No hardware dependencies, so it also builds in sim/.

#include <Arduino.h>
#include <time.h>

#define MARINE_MAX_TIDES   16
#define MARINE_MAX_HOURS   48
#define MARINE_MAX_PERIODS 6
#define MARINE_DAY_START_HOUR 6   // wind/temperature/tide window, local time
#define MARINE_DAY_END_HOUR   20

// Sources (see docs/plans/2026-12-02-extra-screens.md)
#define MARINE_LAT "37.8655"
#define MARINE_LON "-122.3155"
#define MARINE_TIDE_STATION  "9414816"   // Berkeley (predictions only)
#define MARINE_WATER_STATION "9414863"   // Richmond (closest live water temperature)
#define MARINE_NWS_ZONE_URL  "https://tgftp.nws.noaa.gov/data/forecasts/marine/coastal/pz/pzz530.txt"

struct TideEvent {
  time_t t;      // UTC
  float ft;      // height above MLLW, feet
  bool high;
};

struct MarineHour {
  time_t t;      // UTC
  float windKt;
  float gustKt;
  float windDeg; // direction the wind comes from
  float tempC;
};

struct MarinePeriod {
  char name[20];   // e.g. "THU NIGHT"
  char text[200];
};

struct MarineData {
  // OpenWeatherMap One Call 3.0 (marina point)
  bool haveOwm;
  time_t now;          // current.dt
  time_t sunset;       // current.sunset (today's)
  int tzOffset;        // seconds east of UTC
  MarineHour hours[MARINE_MAX_HOURS];
  int hourCount;

  // NOAA CO-OPS
  TideEvent tides[MARINE_MAX_TIDES];
  int tideCount;
  bool haveWater;
  float waterTempC;

  // NWS coastal waters forecast
  char headline[120];
  MarinePeriod periods[MARINE_MAX_PERIODS];
  int periodCount;
};

void clearMarineData(MarineData &m);

// Decoders. Each returns false (with `err` set) if the response could not be used.
bool decodeMarineOwm(Stream &json, MarineData &m, String &err);       // 3.0 onecall, units=metric
bool decodeNoaaTides(Stream &json, MarineData &m, String &err);       // hilo predictions, time_zone=gmt
bool decodeNoaaWaterTemp(Stream &json, MarineData &m, String &err);   // water_temperature latest, metric
bool parseNwsCoastal(const char *text, MarineData &m);                // pzz530.txt

// Which day the screen shows: today until sunset, then tomorrow.
// Returns local midnight (as a UTC timestamp) of that day; sets `tomorrow`.
time_t marineDayStart(const MarineData &m, bool &tomorrow);

// Tide height at time t, by cosine interpolation between high/low events.
// Returns false if t is not between two known events.
bool tideHeightAt(const MarineData &m, time_t t, float &ft);

// Index of the first NWS period to show for the given day (see marine.cpp), or -1.
int marinePeriodIndex(const MarineData &m, bool tomorrow);

// NOAA begin_date (YYYYMMDD, UTC) for a tide request covering the shown day.
String marineTideBeginDate(time_t dayStartUtc);

#endif
