# Plan: button-cycled screens (marine forecast, SwitchBot temperatures)

Status: planned, not started. Written 2026-12-02.

## Goal

Button 3 cycles the display between:

1. **Main weather** (the current screen)
2. **Marine forecast for Berkeley Marina**: tides, wind and temperature. After local sunset it shows **tomorrow's** forecast instead of today's.
3. **SwitchBot thermometers**: temperatures (and humidity) read over Bluetooth LE from SwitchBot meters.

## Where things stand (end of 2026-12-02 session)

- Forecast row fixes: the day labels were one day early because 4.0 daily `dt` is 00:00 UTC, and rain over 2 mm was drawn as a thunderstorm. Both are fixed and flashed.
- Days with under 1 mm of rain use a cloud-cover icon (`MIN_RAINY_DAY_MM`). 11–50% cloud cover draws sun plus cloud.
- The JSON decoders moved to `src/weather_decode.cpp` (no hardware dependencies).
- **3.0 failover for the daily forecast.** The 4.0 `/timeline/1day` endpoint hung and returned days with gaps on 2026-12-02. The device now falls back to `/data/3.0/onecall` (daily only) when 4.0 daily fails or has fewer than 5 days or gaps. 3.0 daily matches the openweathermap.org website.
- **Desktop simulator:** `sim/run.sh` renders `sim/out/screen.png` with the real renderer and decoders. Use it to check every screen before flashing (see "Simulator" below).
- The device's saved location is 37.939159, −122.310532 (East Richmond Heights), metric units. The board is the ESP32 (5-button) LilyGo T5 4.7.
- Flashing at the configured 921600 baud fails with serial noise; flash with esptool at 115200 (see "Flashing").

## 1. Screen switching (do this first)

- **Wake-up button:** Button 3 (GPIO 34). Use `esp_sleep_enable_ext0_wakeup(GPIO_NUM_34, 0)`. On the original ESP32, ext1 cannot wake on "any low", and the buttons are active-low, so only one button can be a wake source.
- **Picking the screen:** keep `RTC_DATA_ATTR uint8_t screenIndex`. When `esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0`, advance to the next screen. On a timer wake, redraw the current screen or return to main (**open question 1**).
- **Reset button:** not usable for cycling. The EN reset is a power-on reset (`rst:0x1`), which clears RTC memory, and it would cycle on every reboot.
- **Setup mode:** keep the existing combo (buttons 2+4 held at boot).
- **Code layout:**
  - Each screen gets a `drawXScreen()` in `renderer.cpp`, or a new `screens/*.cpp`.
  - `DisplayWeather()` dispatches on `screenIndex`.
  - Fetch only the data the selected screen needs, to keep the wake time short.
- **Simulator:** add a `--screen N` argument to `sim/run.sh` and `sim_main.cpp`.

## 2. Marine screen: Berkeley Marina

Data sources were checked live on 2026-12-02. All are free and need no API key.

| Data | Source | Notes |
|---|---|---|
| Tides (high/low times and heights) | NOAA CO-OPS station **9414816 "Berkeley, S.F. Bay"** (37.865, −122.307) | `https://api.tidesandcurrents.noaa.gov/api/prod/datagetter?station=9414816&product=predictions&datum=MLLW&interval=hilo&units=english&time_zone=lst_ldt&format=json&begin_date=YYYYMMDD&range=48&application=<name>`. Small JSON. Note: `date=tomorrow` is **not** supported; use `begin_date` plus `range`. Berkeley has predictions only (no live water level). |
| Water temperature | NOAA CO-OPS **9414863 Richmond** (closest with live data), or 9414750 Alameda | `product=water_temperature&date=latest`. The SF station 9414290 returned no data. |
| Wind (marine text forecast) | NWS marine zone **PZZ530** (SF Bay north of the Bay Bridge) | `https://api.weather.gov/zones/forecast/PZZ530/forecast`. Gives `periods[].name` and `detailedForecast`, e.g. "W wind 10 to 15 kt… gusts up to 30 kt". Requires a `User-Agent` header and HTTPS. |
| Wind and air temperature numbers (hourly) | OpenWeatherMap hourly for the marina point (37.8655, −122.3155), already integrated | 4.0 `/timeline/1h` gives only 20 h, which isn't enough for "tomorrow" after sunset. Use 3.0 `onecall` hourly (48 h) with an ArduinoJson filter. The NWS gridpoint data (`/gridpoints/MTR/89,108`) is 218 KB, too big to parse on the device. |

**Sunset switch:** compare `now` with today's sunset from the `/current` response. After sunset, show tomorrow's tides, tomorrow's NWS periods ("Thursday", "Thursday Night") and tomorrow's daytime hourly wind and temperature.

**Proposed layout (960×540):**
- Header: "Berkeley Marina · Today" or "· Tomorrow"
- Tide curve for the day with H/L times and heights labeled. Hourly predictions (`interval=h`) for the curve plus `hilo` for the labels; alternatively draw a cosine between the hilo points and skip the second request.
- Wind: hourly arrows and speed in knots, gust row, and the NWS forecast text block.
- Air temperature line and current water temperature.

**On the device:**
- NOAA and NWS are HTTPS only, so use `WiFiClientSecure` with `setInsecure()` or pinned roots. TLS needs about 40 KB of heap per connection, so make the requests one at a time.
- Use ArduinoJson filters for the NWS and 3.0 responses.

**Open questions:**
- (2) Units: knots and feet are probably expected for marine use even though the rest of the display is metric. Water and air temperature in °C?
- (3) Which hours count as "the day" for the wind graph (e.g. 06:00–20:00)?

## 3. SwitchBot thermometers over BLE

**How they broadcast:**
- SwitchBot meters advertise readings in BLE advertisements, so the device can read them without pairing, the hub, or the cloud.
- Meter and Meter Plus: service data for UUID `0xFD3D` (older firmware: `0x0D00`), sent in the **scan response**, so the scan must be **active**. Decoding per the community-documented format: `temp = (b[4] & 0x7F) + (b[3] & 0x0F) / 10.0`, negative if `b[4] & 0x80 == 0`, `humidity = b[5] & 0x7F`, `battery = b[2] & 0x7F`.
- Outdoor Meter and newer models: manufacturer data with company ID `0x0969`, with temperature and humidity at bytes 8–10.
- **Verify both formats against your actual devices before relying on them.**

**On the device:**
- Use the **NimBLE-Arduino** library rather than Bluedroid; it uses much less flash and RAM.
- Scan for about 5–8 s on each wake and match by MAC address.
- WiFi and BLE share the radio, so scan before or after WiFi, not during.
- Flash space:
  - The firmware is about 1.04 MB and the default app partition is 1.25 MB. NimBLE adds about 200–300 KB, so switch to `board_build.partitions = min_spiffs.csv` (1.9 MB app).
  - The partition change requires a full flash; this keeps the settings stored on the device, as long as the settings area (NVS) at 0x9000 doesn't move.
- Settings: add the sensor list (MAC address and label) to the settings page in `setup_mode.cpp`, stored in NVS.
- Screen: one tile per sensor with label, temperature, humidity, battery and "last seen" time. Optionally the outdoor temperature from OWM for comparison.
- Battery: an active BLE scan adds about 5 s at roughly 100 mA per wake, an acceptable cost.

**Open questions:**
- (4) Which SwitchBot models, how many, and what MAC addresses and labels? The SwitchBot app shows the MAC under device info. Or the device could scan once and list what it finds.
- (5) Read the meters on every wake, or only when that screen is showing?

## Open questions summary

1. On a timer wake, return to the main screen or stay on the selected one?
2. Marine units (knots/feet/°C)?
3. Time window for the marine wind and temperature graph?
4. SwitchBot models, MAC addresses and labels?
5. Read SwitchBot on every wake or only for its screen?

## Simulator

- `sim/run.sh` fetches live data and renders the screen. `sim/run.sh --offline` re-renders the saved JSON in `sim/out/`.
- The API key goes in `sim/apikey` (git-ignored) or `$OWM_API_KEY`.
- To get the libraries, run `pio run -e esp32dev` once.
- Extend `sim_main.cpp` for each new screen, using saved NOAA, NWS and BLE fixtures as input.

## Flashing

```sh
pio run -e esp32dev
B=.pio/build/esp32dev
~/.platformio/penv/bin/python ~/.platformio/packages/tool-esptoolpy/esptool.py --chip esp32 \
  --port /dev/cu.usbserial-* --baud 115200 write_flash -z \
  0x1000 $B/bootloader.bin 0x8000 $B/partitions.bin \
  0xe000 ~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin \
  0x10000 $B/firmware.bin
```

If no port shows up, flip the USB-C cable; the board only enumerates in one orientation.
