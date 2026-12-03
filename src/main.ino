/*
 * Weather Station for LilyGo T5 4.7 E-Paper Display
 * 
 * Features:
 * - Current weather conditions with large icon display
 * - 5-day forecast grouped by day with daily high/low temperatures
 * - 20-hour temperature and precipitation graph
 * - Battery and WiFi signal strength indicators
 * - Low battery protection with visual warning
 * - Deep sleep power management with wake hour scheduling
 * 
 * Uses OpenWeatherMap One Call API 4.0 for weather data.
 * Time synchronization via API response (no NTP required).
 * 
 * Supports both ESP32 (5 Button dev kit) and ESP32-S3 (3 Button dev kit)
 */

#include <Arduino.h>
#include <esp_task_wdt.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "epd_driver.h"
#include "esp_adc_cal.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <WiFi.h>
#include <SPI.h>
#include <time.h>
#include <sys/time.h>
#include "lang.h"
#include "forecast_record.h"
#include "renderer.h"
#include "setup_mode.h"
#include "settings.h"
#include "weather_decode.h"
#include "switchbot.h"
#include "switchbot_scan.h"
#include "marine.h"

// Platform detection
#ifdef ESP32_S3_PLATFORM
  #define IS_ESP32_S3 true
#else
  #define IS_ESP32_S3 false
#endif

#ifdef ESP32_PLATFORM
  #define IS_ESP32 true
#else
  #define IS_ESP32 false
#endif

// Check for PSRAM - required for ESP32-S3
#if IS_ESP32_S3
  #ifndef BOARD_HAS_PSRAM
  #error "Please enable PSRAM! PlatformIO -> board_build.psram_type = opi"
  #endif
#endif

#define SCREEN_WIDTH   EPD_WIDTH
#define SCREEN_HEIGHT  EPD_HEIGHT

// Color definitions for e-paper display (grayscale values)
#define White         0xFF
#define LightGrey     0xBB
#define Grey          0x88
#define DarkGrey      0x44
#define Black         0x00

// Program variables
// max_hourly_readings / max_daily_readings are defined in weather_decode.h

// Forecast arrays - use static allocation for ESP32, heap allocation for ESP32-S3
#if IS_ESP32_S3
// ESP32-S3: Allocate on heap to avoid static initialization crash
Forecast_record_type  *WxConditions = nullptr;
Forecast_record_type  *WxHourlyForecast = nullptr;  
Forecast_record_type  *WxDailyForecast = nullptr;
#else
// ESP32: Use static allocation
Forecast_record_type  WxConditions[1];
Forecast_record_type  WxHourlyForecast[max_hourly_readings];  // Hourly forecasts for 24-hour graph
Forecast_record_type  WxDailyForecast[max_daily_readings];    // Daily forecasts for 5-day display
#endif

// Runtime variables (not configuration - these change during execution)
long StartTime       = 0;  // Timestamp when device woke up
long SleepTimer      = 0;  // Calculated sleep duration in seconds
long Delta           = 30; // RTC speed compensation offset (seconds)

// Fonts
#include "OpenSans8B.h"
#include "OpenSans10B.h"
#include "OpenSans12B.h"
#include "OpenSans18B.h"
#include "OpenSans24B.h"
#include "moon.h"
#include "sunrise.h"
#include "sunset.h"

// Global variables shared with renderer
GFXfont  currentFont;
uint8_t *framebuffer;

String  Time_str = "--:--:--";
String  Date_str = "-- --- ----";
int     wifi_signal, CurrentHour = 0, CurrentMin = 0, CurrentSec = 0, EventCnt = 0, vref = 1100;
// Timezone offset in seconds (positive = east of UTC). Kept in RTC memory so screens that
// don't call the weather API can still show local time after deep sleep.
RTC_DATA_ATTR int globalTimezoneOffset = 0;

// Screen shown on this wake (see Screen in renderer.h). Button 3 advances it; a timer
// wake or power-on resets it to the home screen (main weather, or the thermometers in
// the evening).
RTC_DATA_ATTR uint8_t screenIndex = SCREEN_MAIN;
// Screen currently on the panel (0xFF = an error screen or nothing yet). Lets a timer
// wake outside wake hours still replace a secondary screen with the main one.
RTC_DATA_ATTR uint8_t shownScreen = 0xFF;
bool buttonWake = false;

// Evening mode: from EVENING_START_HOUR until EVENING_END_HOUR (local time) the
// thermometers are the home screen, weather moves to #2, and the device wakes every
// EVENING_INTERVAL_MIN minutes to re-read the meters.
#define EVENING_START_HOUR   19
#define EVENING_END_HOUR     24
#define EVENING_INTERVAL_MIN 10
static const uint8_t DAY_ORDER[SCREEN_COUNT]     = {SCREEN_MAIN, SCREEN_SWITCHBOT, SCREEN_MARINE};
static const uint8_t EVENING_ORDER[SCREEN_COUNT] = {SCREEN_SWITCHBOT, SCREEN_MAIN, SCREEN_MARINE};

static bool isEveningHour(int hour) {
  return hour >= EVENING_START_HOUR && hour < EVENING_END_HOUR;
}

// Screen to show on this wake: the next one in the current order after a button press,
// otherwise the first (home) one.
static uint8_t pickScreen(bool evening, bool button, uint8_t current) {
  const uint8_t *order = evening ? EVENING_ORDER : DAY_ORDER;
  if (!button) return order[0];
  for (int i = 0; i < SCREEN_COUNT; i++) {
    if (order[i] == current) return order[(i + 1) % SCREEN_COUNT];
  }
  return order[0];
}

// SwitchBot meters. The last readings stay in RTC memory so a sensor missed on one scan
// still shows its previous value; they are cleared if the sensor list changes.
#define SWITCHBOT_SCAN_SECONDS 10
RTC_DATA_ATTR SwitchBotReading sbReadings[MAX_SWITCHBOT_SENSORS];
RTC_DATA_ATTR char sbReadingsConfig[sizeof(((Settings *)0)->Sensors)];
SwitchBotSensor sbSensors[MAX_SWITCHBOT_SENSORS];
bool sbFresh[MAX_SWITCHBOT_SENSORS];
int sbCount = 0;

MarineData marine;

#if !IS_ESP32_S3
#define SCREEN_BUTTON_GPIO GPIO_NUM_34  // Button 3, active low, RTC-capable for ext0 wake
#endif

// Diagnostic info about the most recent weather-fetch failure, used by drawWeatherErrorScreen()
// to show what actually went wrong instead of a generic "WiFi Connection Failed" message.
String  lastFetchErrorDetail = "";
String  lastDecodeError = "";

// RTC memory variable to track if low battery screen has been shown
// This persists across deep sleep
RTC_DATA_ATTR bool lowBatteryScreenShown = false;

// Function prototypes
void BeginSleep();
uint8_t StartWiFi();
void StopWiFi();
void InitialiseSystem();
bool DecodeCurrentWeather(WiFiClient& json);
bool DecodeHourlyForecast(WiFiClient& json);
bool DecodeDailyForecast(WiFiClient& json);
bool DecodeDailyForecast30(WiFiClient& json);
int fetchOneCallEndpoint(WiFiClient & client, const String & path, bool (*decoder)(WiFiClient&), const char* endpointLabel, const char* extraQuery = "");
int obtainWeatherData(WiFiClient & client); // Returns: 0 = success, 1 = API key invalid (401), 2 = other error
boolean UpdateLocalTime();
void SetRTCTimeFromAPI(time_t apiTime, int timezoneOffset);
void DisplayWeather();  // Main display function - adapted to use GUI layout
void readSwitchBotSensors();
void fetchMarineData();
String ConvertUnixTime(int unix_time);
uint32_t readBatteryVoltage();

/**
 * Prepare device for deep sleep and enter sleep mode.
 * Calculates sleep duration to align with minute boundaries based on SleepDuration.
 * The Delta offset compensates for ESP32 RTC drift.
 */
void BeginSleep() {
  epd_poweroff_all();
  bool rtcSet = UpdateLocalTime();

  // Calculate sleep duration: align to next SleepDuration minute boundary
  // Example: if SleepDuration=60 and current time is 14:23:45, sleep until 15:00:00
  // In the evening the interval is EVENING_INTERVAL_MIN (or SleepDuration if shorter).
  int interval = settings.SleepDuration;
  if (rtcSet && isEveningHour(CurrentHour) && interval > EVENING_INTERVAL_MIN) interval = EVENING_INTERVAL_MIN;
  int minutesUntilNext = interval - (CurrentMin % interval);
  int secondsUntilNext = (minutesUntilNext * 60) - CurrentSec;
  // Don't sleep past the start of the evening (e.g. SleepDuration=45 would skip 19:00).
  long nowSec = CurrentHour * 3600L + CurrentMin * 60L + CurrentSec;
  long eveningSec = EVENING_START_HOUR * 3600L;
  if (rtcSet && nowSec < eveningSec && nowSec + secondsUntilNext > eveningSec) {
    secondsUntilNext = eveningSec - nowSec;
  }
  SleepTimer = secondsUntilNext + Delta; // Add compensation offset
  
  esp_sleep_enable_timer_wakeup(SleepTimer * 1000000LL); // Convert to microseconds

#if !IS_ESP32_S3
  // Button 3 wakes the device to show the next screen. Wait for it to be released first,
  // or a still-held button would wake the device again immediately.
  pinMode(SCREEN_BUTTON_GPIO, INPUT);
  for (int i = 0; i < 100 && digitalRead(SCREEN_BUTTON_GPIO) == LOW; i++) delay(20);
  esp_sleep_enable_ext0_wakeup(SCREEN_BUTTON_GPIO, 0);
#endif

  // Serial output (non-blocking, only if available)
#if DEBUG_LEVEL
  if (Serial) {
    Serial.println("Awake for : " + String((millis() - StartTime) / 1000.0, 3) + "-secs");
    Serial.println("Entering " + String(SleepTimer) + " (secs) of sleep time");
    Serial.println("Starting deep-sleep period...");
    Serial.flush();
  }
#endif
  delay(50);  // Brief delay
  
  esp_deep_sleep_start();
}

/**
 * Set ESP32 RTC time from OpenWeatherMap API response.
 * 
 * The API provides time as a Unix timestamp (UTC). We store UTC in the RTC
 * Timezone is configured from the API's timezone_offset to convert UTC to local time.
 * 
 * @param apiTime Unix timestamp from API (UTC)
 * @param timezoneOffset Timezone offset in seconds from UTC (positive = east of UTC, negative = west of UTC)
 */
void SetRTCTimeFromAPI(time_t apiTime, int timezoneOffset) {
  // Store UTC time in RTC
  struct timeval tv;
  tv.tv_sec = apiTime;
  tv.tv_usec = 0;
  settimeofday(&tv, NULL);
  
  // Store timezone offset globally for manual conversion
  globalTimezoneOffset = timezoneOffset;
  
#if DEBUG_LEVEL
  if (Serial) {
    Serial.println("RTC set from API time (UTC)");
    Serial.print("Timezone offset: ");
    Serial.print(timezoneOffset / 3600.0);
    Serial.println(" hours");
    
    // Verify time calculation
    time_t now = time(NULL);
    struct tm *utc_tm = gmtime(&now);
    time_t local_time = now + timezoneOffset;
    struct tm *local_tm = gmtime(&local_time);
    Serial.print("UTC time: ");
    Serial.println(utc_tm, "%a %b %d %Y   %H:%M:%S");
    Serial.print("Local time: ");
    Serial.println(local_tm, "%a %b %d %Y   %H:%M:%S");
  }
#endif
}

/**
 * Connect to WiFi network and retrieve signal strength.
 * Attempts connection twice if first attempt fails.
 * 
 * @return WiFi status (WL_CONNECTED on success)
 */
uint8_t StartWiFi() {
#if DEBUG_LEVEL
  if (Serial) {
    Serial.println("\r\nWiFi Connecting to: " + String(settings.ssid));
  }
#endif
  IPAddress dns(8, 8, 8, 8); // Google DNS
  WiFi.disconnect();
  WiFi.mode(WIFI_STA); // Station mode (client)
  WiFi.begin(settings.ssid, settings.password);
  
  if (WiFi.waitForConnectResult() != WL_CONNECTED) {
#if DEBUG_LEVEL
    if (Serial) {
      Serial.printf("WiFi connection failed, retrying...!\n");
    }
#endif
    WiFi.disconnect(true); // Clear stored credentials
    delay(500);
    WiFi.begin(settings.ssid, settings.password);
  }
  
  if (WiFi.waitForConnectResult() == WL_CONNECTED) {
    wifi_signal = WiFi.RSSI(); // Store signal strength before WiFi is turned off
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("WiFi connected at: " + WiFi.localIP().toString());
    }
#endif
  }
  else {
    wifi_signal = 0;
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("WiFi connection *** FAILED ***");
    }
#endif
  }
  return WiFi.status();
}

/**
 * Disconnect from WiFi and power down WiFi module to save power.
 */
void StopWiFi() {
  WiFi.disconnect();
  WiFi.mode(WIFI_OFF);
#if DEBUG_LEVEL
  if (Serial) {
    Serial.println("WiFi switched Off");
  }
#endif
}

/**
 * Initialize system components: serial, display, and framebuffer.
 * Framebuffer uses 4-bit grayscale (2 pixels per byte), hence size is width*height/2.
 */
void InitialiseSystem() {
  StartTime = millis();
  
  // Initialize Serial (non-blocking - works without serial connection)
  // Don't wait for serial connection - proceed immediately
#if DEBUG_LEVEL
  Serial.begin(115200);
#if IS_ESP32_S3
  // ESP32-S3 USB CDC needs time to initialize - delay prevents hanging if no terminal connected
  delay(1000);
#endif
  if (Serial) {
    Serial.println(String(__FILE__) + "\nStarting...");
  }
#endif
  
#if IS_ESP32_S3
  // ESP32-S3: Check PSRAM
  if (ESP.getPsramSize() == 0) {
    // PSRAM required - enter infinite loop (will retry on next boot)
    // Don't use Serial here as it may not be available
    while(1) { delay(1000); }
  }
  
  // Allocate framebuffer
  size_t fb_size = EPD_WIDTH * EPD_HEIGHT / 2;
  framebuffer = (uint8_t *)ps_calloc(1, fb_size);
  if (!framebuffer) {
    // Framebuffer allocation failed - enter infinite loop (will retry on next boot)
    while(1) { delay(1000); }
  }
  memset(framebuffer, 0xFF, fb_size);
  
  // Initialize settings
  initSettings();
  
  // Initialize display
  epd_init();
  
  // Allocate forecast arrays on heap (avoid static initialization crash)
  WxConditions = new Forecast_record_type[1];
  WxHourlyForecast = new Forecast_record_type[max_hourly_readings];
  WxDailyForecast = new Forecast_record_type[max_daily_readings];
  
  if (!WxConditions || !WxHourlyForecast || !WxDailyForecast) {
    // Forecast array allocation failed - enter infinite loop (will retry on next boot)
    while(1) { delay(1000); }
  }
#else
  // ESP32: Initialize settings first
  initSettings();
  
  // Initialize display
  epd_init();
  
  // Allocate framebuffer: 4-bit grayscale = 2 pixels per byte
  framebuffer = (uint8_t *)ps_calloc(sizeof(uint8_t), EPD_WIDTH * EPD_HEIGHT / 2);
  if (!framebuffer) {
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("Memory alloc failed!");
    }
#endif
  }
  memset(framebuffer, 0xFF, EPD_WIDTH * EPD_HEIGHT / 2); // Fill with white
#endif
}

void loop() {
  // Empty - all work is done in setup() before entering deep sleep
}

/**
 * Check if setup mode should be activated based on button press(es).
 * 
 * ESP32 (5 Button dev kit): Buttons 2 (GPIO 35) and 4 (GPIO 39) must both be pressed
 * ESP32-S3 (3 Button dev kit): Single button (GPIO 21) must be pressed
 * 
 * @return true if setup mode should be activated
 */
bool checkSetupModeEntry() {
#if IS_ESP32_S3
  // ESP32-S3: Single button on GPIO 21
  pinMode(21, INPUT_PULLUP);
  delay(50);  // Brief stabilization delay
  
  // Check if button is pressed during boot (sample multiple times)
  bool buttonPressed = false;
  for (int i = 0; i < 5; i++) {
    if (digitalRead(21) == LOW) {
      buttonPressed = true;
      break;
    }
    delay(50);
  }
  
  return buttonPressed;
#else
  // ESP32: Buttons 2 (GPIO 35) and 4 (GPIO 39) must both be pressed
  pinMode(34, INPUT_PULLUP);    // Button 3 (for reference)
  pinMode(35, INPUT_PULLUP);    // Button 2
  pinMode(39, INPUT_PULLUP);    // Button 4
  
#if DEBUG_LEVEL
  if (Serial) {
    Serial.println("\n=== Button Status ===");
    Serial.printf("Button 2 (GPIO 35): %s\n", digitalRead(35) == HIGH ? "HIGH" : "LOW");
    Serial.printf("Button 3 (GPIO 34): %s\n", digitalRead(34) == HIGH ? "HIGH" : "LOW");
    Serial.printf("Button 4 (GPIO 39): %s\n", digitalRead(39) == HIGH ? "HIGH" : "LOW");
    Serial.println("=== End Button Status ===\n");
  }
#endif
  
  // Check if buttons 2 and 4 are both pressed to enter setup mode
  // With pull-up resistors, pressed buttons read LOW
  bool button2Pressed = (digitalRead(35) == LOW);
  bool button4Pressed = (digitalRead(39) == LOW);
  
  return (button2Pressed && button4Pressed);
#endif
}

/**
 * Main setup function - runs once on wake from deep sleep.
 * 
 * Flow:
 * 1. Initialize serial (non-blocking)
 * 2. Check for setup mode entry button combo
 * 3. Initialize system (display, framebuffer)
 * 4. Check battery voltage - if low, show warning and sleep
 * 5. Connect to WiFi
 * 6. Check RTC and wake hours - fetch weather if within wake hours or RTC not set
 * 7. Parse weather data and set RTC time from API
 * 8. Draw weather display to framebuffer and update e-paper screen
 * 9. Enter deep sleep until next wake time
 */
void setup() {
  // Initialize Serial (non-blocking - works without serial connection)
  // Don't call Serial.end() - just begin it once, it will work if USB is connected
#if DEBUG_LEVEL
  Serial.begin(115200);
#if IS_ESP32_S3
  // ESP32-S3 USB CDC needs time to initialize - delay prevents hanging if no terminal connected
  delay(1000);
#endif
  // Don't wait for serial connection - proceed immediately
#endif
  
  // Check for setup mode entry early - before heavy initialization
  if (checkSetupModeEntry()) {
    // Enter setup mode
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("Setup mode activated");
    }
#endif
    
#if IS_ESP32_S3
    // ESP32-S3: Initialize minimal system for setup mode
    StartTime = millis();
    
    // Check PSRAM
    if (ESP.getPsramSize() == 0) {
      while(1) { delay(1000); }
    }
    
    // Allocate framebuffer
    size_t fb_size = EPD_WIDTH * EPD_HEIGHT / 2;
    framebuffer = (uint8_t *)ps_calloc(1, fb_size);
    if (!framebuffer) {
      while(1) { delay(1000); }
    }
    memset(framebuffer, 0xFF, fb_size);
    
    // Initialize settings (needed for setup mode)
    initSettings();
    
    // Initialize display
    epd_init();
    
    // Allocate forecast arrays (needed for rendering)
    WxConditions = new Forecast_record_type[1];
    WxHourlyForecast = new Forecast_record_type[max_hourly_readings];
    WxDailyForecast = new Forecast_record_type[max_daily_readings];
#else
    // ESP32: Initialize system normally
    InitialiseSystem();
#endif
    
    // Show setup mode screen
    epd_poweron();
    epd_clear();
    drawSetupModeScreen();
    epd_draw_grayscale_image(epd_full_screen(), framebuffer);
    epd_poweroff_all();
    
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("Setup mode screen displayed. Starting WiFi AP and web server...");
    }
#endif
    
    // Run setup mode with WiFi AP and web server
    runSetupMode();
    return; // Exit setup() early
  }
  
  // Normal boot - initialize system
  InitialiseSystem();
  
  // Check battery voltage first - if low, show message once and sleep
  uint32_t batVoltage = readBatteryVoltage();
  float voltage = (batVoltage > 0) ? (batVoltage / 1000.0) : 0.0;
  
  if (voltage > 0 && voltage <= 3.2) {
    // Battery is low (<= 3.2V)
    if (!lowBatteryScreenShown) {
      // Show low battery screen once
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Low battery detected: " + String(voltage, 2) + "V");
        Serial.println("Displaying low battery screen...");
      }
#endif
      
      epd_poweron();
      epd_clear();
      drawLowBatteryScreen();
      epd_draw_grayscale_image(epd_full_screen(), framebuffer);
      epd_poweroff_all();
      
      // Mark that we've shown the screen
      lowBatteryScreenShown = true;
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Low battery screen displayed. Going to sleep...");
      }
#endif
    } else {
      // Already shown, just sleep without redrawing
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Low battery screen already shown. Going to sleep...");
      }
#endif
    }
    
    // Go to sleep - will wake up again later to check battery
    BeginSleep();
    return; // Exit setup() early
  }
  
  // Battery is OK (> 3.2V), reset the flag and proceed normally
  if (voltage > 3.2) {
    lowBatteryScreenShown = false; // Reset flag when battery is good
  }

  // Button 3 advances to the next screen; any other wake returns to the home screen.
  buttonWake = (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0);
  bool rtcWasSet = UpdateLocalTime();
  bool evening = rtcWasSet && isEveningHour(CurrentHour);
  screenIndex = pickScreen(evening, buttonWake, screenIndex);
#if DEBUG_LEVEL
  if (Serial) {
    Serial.printf("Wake by %s, %s, screen %u\n", buttonWake ? "button" : "timer/reset",
                  evening ? "evening" : "day", screenIndex);
  }
#endif

  if (screenIndex != SCREEN_MAIN) {
    // Secondary screens fetch their own data (not the OWM weather)
    UpdateLocalTime();
    wifi_signal = 0;
    if (screenIndex == SCREEN_SWITCHBOT) readSwitchBotSensors();
    if (screenIndex == SCREEN_MARINE) {
      if (StartWiFi() != WL_CONNECTED) {
        StopWiFi();
        epd_poweron();
        epd_clear();
        drawWiFiErrorScreen();
        epd_draw_grayscale_image(epd_full_screen(), framebuffer);
        epd_poweroff_all();
        shownScreen = 0xFF;
        BeginSleep();
        return;
      }
      fetchMarineData();
      StopWiFi();
      UpdateLocalTime();
    }
    epd_poweron();
    epd_clear();
    DisplayWeather();
    epd_draw_grayscale_image(epd_full_screen(), framebuffer);
    epd_poweroff_all();
    shownScreen = screenIndex;
    BeginSleep();
    return;
  }

  if (StartWiFi() == WL_CONNECTED) {
    // Validate and geocode location if needed (after setup mode has finished)
    // Returns: 0 = success, 1 = API key invalid (401), 2 = other error (invalid location, etc.)
    int locationResult = validateAndGeocodeLocation();
    
    if (locationResult == 1) {
      // API key is invalid - show error screen
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("OpenWeatherMap API key is invalid");
      }
#endif
      StopWiFi();
      epd_poweron();
      epd_clear();
      drawInvalidAPIKeyScreen();
      epd_draw_grayscale_image(epd_full_screen(), framebuffer);
      epd_poweroff_all();
      
      // Go to sleep - user needs to enter setup mode to fix API key
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Entering deep sleep due to invalid API key...");
      }
#endif
      BeginSleep();
      return; // Exit setup() early
    } else if (locationResult == 2) {
      // Location is invalid and geocoding failed - show error screen
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Location validation failed. Displaying error screen...");
      }
#endif
      StopWiFi();
      epd_poweron();
      epd_clear();
      drawInvalidLocationScreen();
      epd_draw_grayscale_image(epd_full_screen(), framebuffer);
      epd_poweroff_all();
      
      // Go to sleep - user needs to enter setup mode to fix location
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Entering deep sleep due to invalid location...");
      }
#endif
      BeginSleep();
      return; // Exit setup() early
    }
    // locationResult == 0 means success, continue normally
    
    // Check if RTC is initialized (timestamp >= year 2000)
    time_t now = time(NULL);
    bool rtcSet = (now >= 946684800); // Unix timestamp for 2000-01-01
    
    bool WakeUp = false;
    if (buttonWake) {
      WakeUp = true; // The user asked for this screen - draw it even outside wake hours
    } else if (rtcSet) {
      // RTC is set - check if current time is within wake hours
      UpdateLocalTime();
      
      // SleepHour == 24 means "never sleep" (always wake).
      // WakeupHour == SleepHour is a degenerate 1-hour-a-day window (likely misconfigured
      // via setup mode) rather than a deliberate schedule - treat it as "always wake" too,
      // since silently skipping display updates 23 hours a day with no error shown is far
      // more surprising than ignoring a nonsensical wake-hour range.
      if (settings.SleepHour == 24 || settings.WakeupHour == settings.SleepHour) {
        WakeUp = true; // Always wake regardless of hour
      } else {
        // Handle wake hours that span midnight (e.g., 22:00 to 06:00)
        if (settings.WakeupHour > settings.SleepHour) {
          // Spanning midnight: wake if hour >= WakeupHour OR hour <= SleepHour
          WakeUp = (CurrentHour >= settings.WakeupHour || CurrentHour <= settings.SleepHour);
        } else {
          // Normal range: wake if hour is between WakeupHour and SleepHour
          WakeUp = (CurrentHour >= settings.WakeupHour && CurrentHour <= settings.SleepHour);
        }
      }
      
#if DEBUG_LEVEL
      if (Serial) {
        Serial.print("Current hour: ");
        Serial.println(CurrentHour);
        Serial.print("Wake hours: ");
        Serial.print(settings.WakeupHour);
        Serial.print(" - ");
        Serial.println(settings.SleepHour);
        Serial.print("WakeUp status: ");
        Serial.println(WakeUp ? "true" : "false");
      }
#endif
      // A secondary screen (e.g. the evening thermometers at midnight) must not stay up
      // all night just because it is outside wake hours: replace it with the main screen.
      if (!WakeUp && shownScreen != SCREEN_MAIN) WakeUp = true;
    } else {
      // RTC not initialized - always fetch weather to set time from API
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("RTC not set, fetching weather to set time from API...");
      }
#endif
      WakeUp = true;
    }
    
    if (WakeUp) {
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Within wake hours, fetching weather...");
      }
#endif
      byte Attempts = 1;
      int weatherResult = 2; // 0 = success, 1 = API key invalid, 2 = other error
      WiFiClient client;
      while (weatherResult != 0 && Attempts <= 2) {
        if (weatherResult != 0) {
          weatherResult = obtainWeatherData(client);
        }
        Attempts++;
      }
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Received weather data...");
      }
#endif
      if (weatherResult == 0) {
        // Update time strings after RTC was set from API
        UpdateLocalTime();

        StopWiFi();
        // After a reset the clock was unknown, so the day order was assumed. Now that the
        // API has set it, show the thermometers if it is actually evening.
        if (!rtcWasSet && !buttonWake && isEveningHour(CurrentHour)) {
          screenIndex = SCREEN_SWITCHBOT;
          readSwitchBotSensors();
          UpdateLocalTime();
        }
        epd_poweron();
        epd_clear();
        
#if DEBUG_LEVEL
        if (Serial) {
          Serial.println("Drawing weather display...");
        }
#endif
        DisplayWeather();
        
        // Update display - render framebuffer to screen
#if DEBUG_LEVEL
        if (Serial) {
          Serial.println("Updating display...");
        }
#endif
        epd_draw_grayscale_image(epd_full_screen(), framebuffer);
        epd_poweroff_all();
        shownScreen = screenIndex;
#if DEBUG_LEVEL
        if (Serial) {
          Serial.println("Display updated successfully");
        }
#endif
      } else if (weatherResult == 1) {
        // API key is invalid - show error screen
#if DEBUG_LEVEL
        if (Serial) {
          Serial.println("OpenWeatherMap API key is invalid");
        }
#endif
        StopWiFi();
        epd_poweron();
        epd_clear();
        drawInvalidAPIKeyScreen();
        epd_draw_grayscale_image(epd_full_screen(), framebuffer);
        epd_poweroff_all();
      } else {
        // Other error - show specific diagnostic detail (network/HTTP/JSON), not a generic
        // "WiFi Connection Failed" message that would be misleading when WiFi is actually fine.
#if DEBUG_LEVEL
        if (Serial) {
          Serial.println("Failed to receive weather data: " + lastFetchErrorDetail);
        }
#endif
        epd_poweron();
        epd_clear();
        drawWeatherErrorScreen();
        epd_draw_grayscale_image(epd_full_screen(), framebuffer);
        epd_poweroff_all();
      }
    } else {
      // Outside wake hours - skip weather fetch and display update to save power
      // Leave current display image in place and go back to sleep
#if DEBUG_LEVEL
      if (Serial) {
        Serial.println("Outside wake hours, skipping weather fetch and display update");
      }
#endif
      StopWiFi();
      // No EPD operations - current image remains on screen
    }
  }
  else {
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("WiFi or time setup failed");
      Serial.println("Displaying WiFi connection error...");
    }
#endif
    
    epd_poweron();
    epd_clear();
    drawWiFiErrorScreen();
    epd_draw_grayscale_image(epd_full_screen(), framebuffer);
    epd_poweroff_all();
  }
  BeginSleep();
}

/**
 * Scan for the configured SwitchBot meters and update sbReadings / sbFresh.
 */
void readSwitchBotSensors() {
  sbCount = parseSwitchBotSensors(settings.Sensors, sbSensors, MAX_SWITCHBOT_SENSORS);
  if (strcmp(sbReadingsConfig, settings.Sensors) != 0) {
    memset(sbReadings, 0, sizeof(sbReadings));
    for (int i = 0; i < MAX_SWITCHBOT_SENSORS; i++) sbReadings[i].battery = -1;
    strncpy(sbReadingsConfig, settings.Sensors, sizeof(sbReadingsConfig) - 1);
    sbReadingsConfig[sizeof(sbReadingsConfig) - 1] = '\0';
  }
  SwitchBotReading before[MAX_SWITCHBOT_SENSORS];
  memcpy(before, sbReadings, sizeof(before));
  int heard = scanSwitchBot(sbSensors, sbCount, sbReadings, SWITCHBOT_SCAN_SECONDS);
  for (int i = 0; i < MAX_SWITCHBOT_SENSORS; i++) {
    sbFresh[i] = i < sbCount && sbReadings[i].valid && sbReadings[i].seenAt != before[i].seenAt;
  }
#if DEBUG_LEVEL
  if (Serial) {
    Serial.printf("SwitchBot: heard %d of %d sensors\n", heard, sbCount);
    for (int i = 0; i < sbCount; i++) {
      Serial.printf("  %s: %s %.1fC %d%% bat %d rssi %d\n", sbSensors[i].label, sbFresh[i] ? "fresh" : "stale",
                    sbReadings[i].tempC, sbReadings[i].humidity, sbReadings[i].battery, sbReadings[i].rssi);
    }
  }
#else
  (void)heard;
#endif
}

/**
 * GET a URL and hand the response body to `handle`. HTTP/1.0 so the body is never chunked
 * (the decoders read the raw stream). HTTPS is used without certificate checks.
 */
static bool marineGet(const String &url, const char *label, std::function<bool(WiFiClient &)> handle) {
  bool https = url.startsWith("https://");
  WiFiClient plain;
  WiFiClientSecure secure;
  if (https) secure.setInsecure();
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(10000);
  http.setUserAgent("esp32-epaper-weather");
  bool ok = false;
  if (https ? http.begin(secure, url) : http.begin(plain, url)) {
    int code = http.GET();
    ok = (code == HTTP_CODE_OK) && handle(http.getStream());
#if DEBUG_LEVEL
    if (Serial) Serial.printf("marine %s: HTTP %d, %s, free heap %u\n", label, code, ok ? "ok" : "FAILED", ESP.getFreeHeap());
#endif
    http.end();
  }
  return ok;
}

/**
 * Fetch everything the marine screen needs into `marine`. Sources that fail are left
 * empty and the screen says so; nothing here is fatal.
 */
void fetchMarineData() {
  clearMarineData(marine);
  String err;

  // 1. OpenWeatherMap 3.0 for the marina point: time, sunset, hourly wind and temperature
  marineGet(String("http://api.openweathermap.org/data/3.0/onecall?lat=") + MARINE_LAT + "&lon=" + MARINE_LON +
                "&appid=" + settings.apikey + "&units=metric&exclude=minutely,daily,alerts",
            "OWM", [&](WiFiClient &s) { return decodeMarineOwm(s, marine, err); });
  if (marine.haveOwm) {
    SetRTCTimeFromAPI(marine.now, marine.tzOffset);
  } else {
    marine.now = time(NULL);  // fall back to the RTC; without a sunset time this shows today
    marine.tzOffset = globalTimezoneOffset;
  }

  // 2. NOAA tide predictions (high/low) around the shown day
  bool tomorrow;
  time_t dayStart = marineDayStart(marine, tomorrow);
  const String noaa = "https://api.tidesandcurrents.noaa.gov/api/prod/datagetter?format=json"
                      "&application=esp32-epaper-weather&time_zone=gmt";
  marineGet(noaa + "&station=" MARINE_TIDE_STATION "&product=predictions&datum=MLLW&interval=hilo&units=english"
                   "&begin_date=" + marineTideBeginDate(dayStart) + "&range=96",
            "tides", [&](WiFiClient &s) { return decodeNoaaTides(s, marine, err); });

  // 3. NOAA water temperature (latest)
  marineGet(noaa + "&station=" MARINE_WATER_STATION "&product=water_temperature&date=latest&units=metric",
            "water", [&](WiFiClient &s) { return decodeNoaaWaterTemp(s, marine, err); });

  // 4. NWS coastal waters text forecast (~1.2 KB)
  marineGet(MARINE_NWS_ZONE_URL, "NWS", [&](WiFiClient &c) {
    // Read until the server closes the connection (HTTP/1.0); readString() would wait out the timeout.
    String text;
    uint32_t start = millis();
    while ((c.connected() || c.available()) && millis() - start < 10000 && text.length() < 8192) {
      while (c.available()) text += (char)c.read();
      delay(5);
    }
    return parseNwsCoastal(text.c_str(), marine);
  });
}

/**
 * Main display function - renders complete weather information to framebuffer.
 * Layout includes: location/date, current conditions, 5-day forecast, 24-hour graph, and status bar.
 */
void DisplayWeather() {
#if IS_ESP32_S3
  // ESP32-S3: Check that arrays are allocated
  if (!WxConditions || !WxHourlyForecast || !WxDailyForecast) {
    return;
  }
#endif
  
  // Clear framebuffer to white
  memset(framebuffer, 0xFF, EPD_WIDTH * EPD_HEIGHT / 2);

  switch (screenIndex) {
    case SCREEN_SWITCHBOT:
      drawSwitchBotScreen(sbSensors, sbReadings, sbCount, sbFresh, time(NULL), Date_str);
      drawStatusBar("", Time_str, wifi_signal, readBatteryVoltage());
      return;
    case SCREEN_MARINE:
      drawMarineScreen(marine);
      drawStatusBar("", Time_str, wifi_signal, readBatteryVoltage());
      return;
    default:
      break;
  }

  // Get current time from RTC for forecast day labels
  time_t now = time(NULL);
  struct tm *timeInfo = localtime(&now);
  if (timeInfo == NULL) {
    // Fallback if RTC not set
    struct tm defaultTime = {0};
    timeInfo = &defaultTime;
  }
  
  // Render display sections in order (back to front)
  drawLocationDate(settings.City, Date_str);                                    // Top right: city and date
  drawCurrentConditions(WxConditions, wifi_signal);                    // Center: current weather
  drawForecast(WxDailyForecast, max_daily_readings, timeInfo);         // Top row: 5-day forecast
  drawOutlookGraph(WxHourlyForecast, max_hourly_readings, timeInfo);   // Bottom: 24-hour graph
  drawStatusBar("", Time_str, wifi_signal, readBatteryVoltage());       // Bottom: status indicators
}

/**
 * Convert Unix timestamp to formatted time string.
 * Format depends on unit system (Metric = 24-hour, Imperial = 12-hour with AM/PM).
 * 
 * @param unix_time Unix timestamp
 * @return Formatted time string (e.g., "14:30" or "2:30PM")
 */
String ConvertUnixTime(int unix_time) {
  time_t tm = unix_time;
  struct tm *now_tm = localtime(&tm);
  char output[40];
  if (String(settings.Units) == "M") {
    strftime(output, sizeof(output), "%H:%M %d/%m/%y", now_tm); // 24-hour format
  }
  else {
    strftime(output, sizeof(output), "%I:%M%P %m/%d/%y", now_tm); // 12-hour with AM/PM
  }
  return output;
}

// Adapters from the HTTP stream to the hardware-independent decoders in weather_decode.cpp.
// Setting the RTC stays here since the decoders must not touch hardware (they also run in sim/).
bool DecodeCurrentWeather(WiFiClient& json) {
  if (!DecodeCurrentWeather(json, WxConditions, lastDecodeError)) return false;
  SetRTCTimeFromAPI(WxConditions[0].Dt, WxConditions[0].FTimezone); // Synchronize RTC with API time
  return true;
}

bool DecodeHourlyForecast(WiFiClient& json) {
  return DecodeHourlyForecast(json, WxHourlyForecast, lastDecodeError);
}

bool DecodeDailyForecast(WiFiClient& json) {
  return DecodeDailyForecast(json, WxDailyForecast, WxConditions, lastDecodeError);
}

bool DecodeDailyForecast30(WiFiClient& json) {
  return DecodeDailyForecast30(json, WxDailyForecast, WxConditions, lastDecodeError);
}

/**
 * Fetch one OpenWeatherMap One Call API 4.0 endpoint and parse it with the given decoder.
 * Each endpoint returns its own small JSON document, parsed and discarded before the
 * next request starts, so at most one document (~16KB max) is ever resident at a time -
 * a large reduction from 3.0's single 64KB combined-response buffer.
 *
 * @param client WiFiClient for HTTP connection
 * @param path API path (e.g. "/data/4.0/onecall/current"), without query string
 * @param decoder function to parse the response body into the Wx* globals
 * @param endpointLabel human-readable name of this endpoint (e.g. "current conditions"),
 *        used to build a specific diagnostic message in lastFetchErrorDetail on failure
 * @param extraQuery additional query parameters appended to the URL (e.g. "&exclude=...")
 * @return 0 on success, 1 if API key invalid (401), 2 for other errors
 */
int fetchOneCallEndpoint(WiFiClient & client, const String & path, bool (*decoder)(WiFiClient&), const char* endpointLabel, const char* extraQuery) {
  const String units = (String(settings.Units) == "M" ? "metric" : "imperial");
  client.stop(); // Close any existing connection
  lastFetchErrorDetail = ""; // Reset before this attempt so a stale message can't linger
  lastDecodeError = "";

  HTTPClient http;
  String uri = path + "?lat=" + String(settings.Latitude) + "&lon=" + String(settings.Longitude) +
               "&appid=" + String(settings.apikey) +
               "&units=" + units + "&lang=" + String(settings.Language) + extraQuery;

  const char* server = "api.openweathermap.org";
#if DEBUG_LEVEL
  if (Serial) {
    Serial.print("Connecting: ");
    Serial.print(String(server) + uri);
    Serial.println();
    Serial.print("Free heap before fetch: ");
    Serial.println(ESP.getFreeHeap());
  }
#endif

  http.begin(client, server, 80, uri); // HTTP port 80 (One Call 4.0 also answers on plain HTTP)
  int httpCode = http.GET();

  int result;
  if (httpCode == HTTP_CODE_OK) {
    result = decoder(http.getStream()) ? 0 : 2; // 0 = success, 2 = parsing error
    if (result != 0) {
      lastFetchErrorDetail = "Bad " + String(endpointLabel) + " response (" + lastDecodeError + ")";
    }
  } else {
#if DEBUG_LEVEL
    if (Serial) {
      Serial.printf("connection failed, http error code %i %s\n", httpCode, http.errorToString(httpCode));
    }
#endif
    result = (httpCode == 401) ? 1 : 2; // 1 = invalid API key, 2 = other error
    if (httpCode < 0) {
      // Negative codes are connection-level failures (DNS, refused, timeout - see HTTPClient.h),
      // not HTTP responses at all, so WiFi itself may be fine but the server was unreachable.
      lastFetchErrorDetail = "Could not reach server for " + String(endpointLabel) + " (" + http.errorToString(httpCode) + ")";
    } else if (httpCode == 429) {
      lastFetchErrorDetail = "Rate limited (HTTP 429) fetching " + String(endpointLabel);
    } else if (httpCode != 401) {
      lastFetchErrorDetail = "HTTP " + String(httpCode) + " fetching " + String(endpointLabel);
    }
  }

#if DEBUG_LEVEL
  if (Serial) {
    Serial.print("Free heap after fetch: ");
    Serial.println(ESP.getFreeHeap());
  }
#endif
  client.stop();
  http.end();
  return result;
}

/**
 * Fetch weather data from OpenWeatherMap One Call API 4.0.
 * Unlike 3.0's single combined endpoint, 4.0 splits current/hourly/daily into
 * separate calls; minutely and alerts are simply not requested (no "exclude" param exists in 4.0).
 *
 * @param client WiFiClient for HTTP connection
 * @return 0 if data received and parsed successfully, 1 if API key invalid (401), 2 for other errors
 */
int obtainWeatherData(WiFiClient & client) {
  int result = fetchOneCallEndpoint(client, "/data/4.0/onecall/current", DecodeCurrentWeather, "current conditions");
  if (result != 0) return result;

  result = fetchOneCallEndpoint(client, "/data/4.0/onecall/timeline/1h", DecodeHourlyForecast, "hourly forecast");
  if (result != 0) return result;

  result = fetchOneCallEndpoint(client, "/data/4.0/onecall/timeline/1day", DecodeDailyForecast, "daily forecast");
  if (result == 2) {
    // The 4.0 daily timeline has been seen hanging and returning days with gaps while the
    // other endpoints worked - fall back to the daily part of One Call 3.0.
    String primaryError = lastFetchErrorDetail;
    result = fetchOneCallEndpoint(client, "/data/3.0/onecall", DecodeDailyForecast30, "daily forecast (3.0 fallback)",
                                  "&exclude=current,minutely,hourly,alerts");
    if (result != 0) {
      // A 401 here only means the key lacks 3.0 access; the 4.0 key itself is fine.
      if (result == 1) lastFetchErrorDetail = "3.0 fallback not authorized (HTTP 401)";
      lastFetchErrorDetail = primaryError + "; " + lastFetchErrorDetail;
      result = 2;
    }
  }
  return result;
}

/**
 * Read current time from RTC and update display strings.
 * Extracts hour/minute/second for wake hours check and formats time/date for display.
 * 
 * @return true if RTC is set and time was read successfully
 */
boolean UpdateLocalTime() {
  time_t now = time(NULL);
  if (now < 946684800) { // Unix timestamp for 2000-01-01 - RTC not initialized
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("RTC not set yet, waiting for API time...");
    }
#endif
    return false;
  }
  
  // Calculate local time by adding timezone offset to UTC time
  // timezoneOffset: positive = east of UTC (ahead), negative = west of UTC (behind)
  time_t local_time = now + globalTimezoneOffset;
  struct tm *timeinfo = gmtime(&local_time);  // Use gmtime since we've already applied offset
  if (timeinfo == NULL) {
#if DEBUG_LEVEL
    if (Serial) {
      Serial.println("Failed to get time from RTC");
    }
#endif
    return false;
  }
  
  // Extract time components for wake hours logic
  CurrentHour = timeinfo->tm_hour;
  CurrentMin  = timeinfo->tm_min;
  CurrentSec  = timeinfo->tm_sec;
#if DEBUG_LEVEL
  if (Serial) {
    Serial.println(timeinfo, "%a %b %d %Y   %H:%M:%S");
  }
#endif
  
  // Format date string: "Saturday, November 22" (full names, no year)
  char weekday_full[20], month_full[20], day_output[30], time_output[30], update_time[30];
  strftime(weekday_full, sizeof(weekday_full), "%A", timeinfo);
  strftime(month_full, sizeof(month_full), "%B", timeinfo);
  sprintf(day_output, "%s, %s %d", weekday_full, month_full, timeinfo->tm_mday);
  
  // Format time string based on unit system
  if (String(settings.Units) == "M") {
    strftime(update_time, sizeof(update_time), "%H:%M:%S", timeinfo); // 24-hour format
  }
  else {
    strftime(update_time, sizeof(update_time), "%r", timeinfo); // 12-hour with AM/PM
  }
  sprintf(time_output, "%s", update_time);
  
  Date_str = day_output;
  Time_str = time_output;
  return true;
}

/**
 * Read battery voltage from ADC pin using ESP32 ADC calibration.
 * 
 * ESP32 (5 Button dev kit): GPIO36 (ADC1_CH0) with voltage divider (6.566x scaling)
 * ESP32-S3 (3 Button dev kit): GPIO14 with voltage divider (0.5x scaling, then 2x multiplier)
 * 
 * Uses eFuse Vref calibration for accurate voltage readings.
 * 
 * @return Battery voltage in millivolts, or 0 if reading unavailable
 */
uint32_t readBatteryVoltage() {
#if IS_ESP32_S3
  // ESP32-S3: GPIO14 with 0.5x voltage divider, then 2x multiplier, plus calibration
  const int batteryPin = 14;  // GPIO14 = Battery ADC on ESP32-S3
  
  // Calibration multiplier - adjust based on actual vs measured voltage
  // Calculated from: actual_voltage / measured_voltage
  // Example: if actual is 3.952V and measured is 3.4V, multiplier = 1.162
  const float CALIBRATION_MULTIPLIER = 1.162f;
  
  // Characterize ADC with calibration values
  // ESP32-S3 supports up to ADC_ATTEN_DB_11 (not ADC_ATTEN_DB_12 like ESP32)
  esp_adc_cal_characteristics_t adc_chars;
  esp_adc_cal_value_t val_type = esp_adc_cal_characterize(
    ADC_UNIT_1, 
    ADC_ATTEN_DB_11,  // ESP32-S3 maximum attenuation (3.0V full scale)
    ADC_WIDTH_BIT_12, 
    1100,  // Default Vref in mV
    &adc_chars
  );
  
  // Use eFuse Vref if available (more accurate than default)
  if (val_type == ESP_ADC_CAL_VAL_EFUSE_VREF) {
    vref = adc_chars.vref;
  }
  
  // Read ADC value and convert to voltage using calibrated reference
  // Voltage divider scales by 0.5x, so battery voltage = ADC voltage * 2
  // For ATTEN_DB_11 on ESP32-S3, full scale is approximately 3.0V
  // Formula: adcVoltage = (rawValue / 4095.0) * 3.0V * (vref / 1100.0)
  // Then: batteryVoltage = adcVoltage * 2.0 (to account for 0.5x divider)
  int rawValue = analogRead(batteryPin);
  float adcVoltage = (rawValue / 4095.0) * 3.0 * (vref / 1100.0);
  float voltage = adcVoltage * 2.0;  // Account for 0.5x voltage divider
  
  // Apply calibration multiplier to correct for hardware variations
  voltage = voltage * CALIBRATION_MULTIPLIER;
#else
  // ESP32: GPIO36 with 6.566x scaling
  const int batteryPin = 36;  // GPIO36 = ADC1_CH0 on ESP32
  
  // Characterize ADC with calibration values
  esp_adc_cal_characteristics_t adc_chars;
  esp_adc_cal_value_t val_type = esp_adc_cal_characterize(
    ADC_UNIT_1, 
    ADC_ATTEN_DB_12, 
    ADC_WIDTH_BIT_12, 
    1100,  // Default Vref in mV
    &adc_chars
  );
  
  // Use eFuse Vref if available (more accurate than default)
  if (val_type == ESP_ADC_CAL_VAL_EFUSE_VREF) {
#if DEBUG_LEVEL
    if (Serial) {
      Serial.printf("eFuse Vref:%u mV\n", adc_chars.vref);
    }
#endif
    vref = adc_chars.vref;
  }
  
  // Read ADC value and convert to voltage using calibrated reference
  // Formula: voltage = (rawValue / 4096.0) * 6.566 * (vref / 1000.0)
  float voltage = analogRead(batteryPin) / 4096.0 * 6.566 * (vref / 1000.0);
#endif
  
  if (voltage <= 1.0) {
    // Voltage too low indicates battery monitoring hardware not available
    return 0;
  }
  
  // Return in millivolts for easier comparison
  return (uint32_t)(voltage * 1000);
}

