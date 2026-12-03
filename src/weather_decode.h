/**
 * OpenWeatherMap One Call API 4.0 JSON decoders.
 *
 * Kept free of WiFi/RTC/hardware dependencies so the same parsing code runs on the
 * device (fed from an HTTP stream) and in the desktop simulator (fed from a file) - see sim/.
 */
#ifndef __WEATHER_DECODE_H__
#define __WEATHER_DECODE_H__

#include <Arduino.h>
#include "forecast_record.h"

#define max_hourly_readings 20  // One Call API 4.0 /timeline/1h returns up to 20 hourly records per call
#define max_daily_readings 8    // One Call API 4.0 /timeline/1day returns up to 10 records per call; we keep the first 8

/**
 * Parse "/current". Fills current[0], including Dt and FTimezone (used by the caller to set the RTC).
 * Today's high/low and pressure trend are filled in later by DecodeDailyForecast().
 * On failure, err is set to the deserialization error.
 */
bool DecodeCurrentWeather(Stream &json, Forecast_record_type *current, String &err);

/**
 * Parse "/timeline/1h" into up to max_hourly_readings records (used for the outlook graph).
 */
bool DecodeHourlyForecast(Stream &json, Forecast_record_type *hourly, String &err);

/**
 * Parse "/timeline/1day" into up to max_daily_readings records (used for the forecast row).
 * Also backfills today's high/low and the pressure trend into current[0].
 * Note: 4.0 daily "dt" is 00:00 UTC of the forecast's calendar date (3.0 used local noon),
 * so it must be read as a UTC date, not shifted by the timezone offset.
 */
bool DecodeDailyForecast(Stream &json, Forecast_record_type *daily, Forecast_record_type *current, String &err);

/**
 * Fallback for when the 4.0 daily timeline fails: parse a One Call 3.0 response
 * ("/data/3.0/onecall?exclude=current,minutely,hourly,alerts") into the same records.
 * Daily dt is normalized to 4.0's convention (00:00 UTC of the forecast date).
 * Both daily decoders reject responses with fewer than 5 days or gaps between days.
 */
bool DecodeDailyForecast30(Stream &json, Forecast_record_type *daily, Forecast_record_type *current, String &err);

#endif
