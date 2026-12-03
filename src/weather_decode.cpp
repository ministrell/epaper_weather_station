#include "weather_decode.h"
#include <ArduinoJson.h>

bool DecodeCurrentWeather(Stream &json, Forecast_record_type *current, String &err) {
  DynamicJsonDocument doc(2 * 1024); // Live response ~400 bytes
  DeserializationError error = deserializeJson(doc, json);
  if (error) {
    err = error.c_str();
    return false;
  }

  int timezoneOffset = doc["timezone_offset"] | 0;
  JsonObject cur = doc["data"][0]; // "/current" always returns a single-element data array
  if (cur.isNull()) {
    err = "no data";
    return false;
  }

  current[0].FTimezone   = timezoneOffset;
  current[0].Dt          = cur["dt"].as<int>(); // Unix timestamp (UTC)
  current[0].Sunrise     = cur["sunrise"].as<int>();
  current[0].Sunset      = cur["sunset"].as<int>();
  current[0].Temperature = cur["temp"].as<float>();
  current[0].FeelsLike   = cur["feels_like"].as<float>();
  current[0].Pressure    = cur["pressure"].as<int>();
  current[0].Humidity    = cur["humidity"].as<int>();
  current[0].Cloudcover  = cur["clouds"].as<int>();
  current[0].Visibility  = cur["visibility"].as<int>();
  current[0].Windspeed   = cur["wind_speed"].as<float>();
  current[0].Winddir     = cur["wind_deg"].as<float>();
  current[0].Forecast0   = cur["weather"][0]["description"] | "";
  current[0].Icon        = cur["weather"][0]["icon"] | "";
  return true;
}

bool DecodeHourlyForecast(Stream &json, Forecast_record_type *hourly, String &err) {
  DynamicJsonDocument doc(16 * 1024); // Live response ~6KB text, but ArduinoJson's internal
                                       // representation needs ~2-3x that for per-value overhead + string storage
  DeserializationError error = deserializeJson(doc, json);
  if (error) {
    err = error.c_str();
    return false;
  }

  JsonArray data = doc["data"];
  for (size_t r = 0; r < max_hourly_readings && r < data.size(); r++) {
    JsonObject h = data[r];
    hourly[r].Dt          = h["dt"].as<int>();
    hourly[r].Temperature = h["temp"].as<float>();
    hourly[r].Low         = h["temp"].as<float>(); // Hourly has single temperature value
    hourly[r].High        = h["temp"].as<float>();
    hourly[r].Pressure    = h["pressure"].as<float>();
    hourly[r].Humidity    = h["humidity"].as<float>();
    hourly[r].Cloudcover  = h["clouds"].as<int>();
    hourly[r].Pop         = h["pop"].as<float>(); // Probability of precipitation (0.0-1.0)
    hourly[r].Windspeed   = h["wind_speed"].as<float>();
    hourly[r].Winddir     = h["wind_deg"].as<float>();
    // Optional precipitation fields (hourly API uses "1h" key); missing reads as 0
    hourly[r].Rainfall    = h["rain"]["1h"] | 0.0f;
    hourly[r].Snowfall    = h["snow"]["1h"] | 0.0f;
  }
  return true;
}

// Fill daily[] from a One Call daily array (same per-day fields in 3.0 and 4.0).
// dtToUtcMidnight: convert each dt to 00:00 UTC of its local calendar date, so callers
// always see 4.0's convention regardless of which API version the data came from.
static bool fillDaily(JsonArray data, bool dtToUtcMidnight, int timezoneOffset,
                      Forecast_record_type *daily, Forecast_record_type *current, String &err) {
  if (data.size() < 5) {
    err = "only " + String((int)data.size()) + " days";
    return false;
  }
  for (size_t r = 0; r < max_daily_readings; r++) daily[r] = Forecast_record_type(); // no stale days

  for (size_t r = 0; r < max_daily_readings && r < data.size(); r++) {
    JsonObject day = data[r];
    JsonObject temp = day["temp"]; // Daily forecast has temp object with min/max/day/night

    long dt = day["dt"].as<long>();
    if (dtToUtcMidnight) {
      long local = dt + timezoneOffset;
      dt = local - (((local % 86400) + 86400) % 86400);
    }
    daily[r].Dt          = dt;
    // Days must be consecutive: the 4.0 daily timeline has been seen returning sparse days
    // (e.g. Dec 3, 4, 6, 9, 12), which would put the wrong weekday under each icon.
    if (r > 0 && daily[r].Dt - daily[r - 1].Dt != 86400) {
      err = "non-consecutive days";
      return false;
    }
    daily[r].Temperature = temp["day"].as<float>(); // Daytime average temperature
    daily[r].Low         = temp["min"].as<float>();
    daily[r].High        = temp["max"].as<float>();
    daily[r].Pressure    = day["pressure"].as<float>();
    daily[r].Humidity    = day["humidity"].as<float>();
    daily[r].Cloudcover  = day["clouds"].as<int>();
    daily[r].Pop         = day["pop"].as<float>();
    daily[r].Icon        = day["weather"][0]["icon"] | "";
    daily[r].Windspeed   = day["wind_speed"].as<float>();
    daily[r].Winddir     = day["wind_deg"].as<float>();
    daily[r].Sunrise     = day["sunrise"].as<int>();
    daily[r].Sunset      = day["sunset"].as<int>();
    // Optional precipitation: the daily API gives the day's total; missing reads as 0
    daily[r].Rainfall    = day["rain"] | 0.0f;
    daily[r].Snowfall    = day["snow"] | 0.0f;
  }

  // Today's high/low used to come bundled with "current" in One Call 3.0;
  // 4.0 splits current/daily into separate endpoints, so backfill it here instead.
  current[0].High = daily[0].High;
  current[0].Low  = daily[0].Low;

  // Pressure trend: compare today's pressure with tomorrow's. "+" rising, "-" falling, "=" stable
  float pressure_trend = daily[0].Pressure - daily[1].Pressure;
  pressure_trend = ((int)(pressure_trend * 10)) / 10.0; // Round to 0.1 hPa
  current[0].Trend = "=";
  if (pressure_trend > 0) current[0].Trend = "+";
  if (pressure_trend < 0) current[0].Trend = "-";
  return true;
}

bool DecodeDailyForecast(Stream &json, Forecast_record_type *daily, Forecast_record_type *current, String &err) {
  DynamicJsonDocument doc(12 * 1024); // Live response ~4.2KB text, but ArduinoJson's internal
                                       // representation needs ~2-3x that for per-value overhead + string storage
  DeserializationError error = deserializeJson(doc, json);
  if (error) {
    err = error.c_str();
    return false;
  }
  return fillDaily(doc["data"], false, 0, daily, current, err);
}

bool DecodeDailyForecast30(Stream &json, Forecast_record_type *daily, Forecast_record_type *current, String &err) {
  // 3.0 days carry extra fields (summary text, feels_like, moon...); drop them while parsing
  // so the document stays about as small as the 4.0 one.
  StaticJsonDocument<1024> filter;
  filter["timezone_offset"] = true;
  JsonObject f = filter["daily"].createNestedObject();
  for (const char *k : {"dt", "pressure", "humidity", "clouds", "pop", "wind_speed", "wind_deg",
                        "sunrise", "sunset", "rain", "snow"}) {
    f[k] = true;
  }
  JsonObject t = f.createNestedObject("temp");
  t["day"] = true;
  t["min"] = true;
  t["max"] = true;
  f.createNestedArray("weather").createNestedObject()["icon"] = true;

  DynamicJsonDocument doc(12 * 1024);
  DeserializationError error = deserializeJson(doc, json, DeserializationOption::Filter(filter));
  if (error) {
    err = error.c_str();
    return false;
  }
  // 3.0 daily dt is local noon; normalize to 00:00 UTC of that local date (4.0's convention).
  return fillDaily(doc["daily"], true, doc["timezone_offset"] | 0, daily, current, err);
}
