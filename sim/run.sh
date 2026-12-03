#!/usr/bin/env bash
# Render the weather display to a PNG on the desktop, using the firmware's own
# decoding and drawing code (see sim/sim_main.cpp).
#
# Usage:
#   sim/run.sh                 fetch live One Call 4.0 data, then render
#   sim/run.sh --offline       re-render the last fetched data (sim/out/*.json)
#
# Live fetch needs an OpenWeatherMap key in $OWM_API_KEY or in sim/apikey (git-ignored).
# Location/units default to the device's; override with SIM_LAT, SIM_LON, SIM_CITY, SIM_UNITS (M|I).
# Output: sim/out/screen.png
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SIM="$ROOT/sim"
OUT="$SIM/out"
BUILD="$SIM/build"
EPD="$ROOT/.pio/libdeps/esp32dev/LilyGo-EPD47/src"
AJSON="$ROOT/.pio/libdeps/esp32dev/ArduinoJson/src"

LAT="${SIM_LAT:-37.939159}"     # the device's saved location
LON="${SIM_LON:--122.310532}"
CITY="${SIM_CITY:-East Richmond Heights, CA}"
UNITS="${SIM_UNITS:-M}"

mkdir -p "$OUT" "$BUILD"

if [[ ! -d "$EPD" || ! -d "$AJSON" ]]; then
  echo "Libraries missing - run 'pio run -e esp32dev' once to download them." >&2
  exit 1
fi

if [[ "${1:-}" != "--offline" ]]; then
  KEY="${OWM_API_KEY:-$(cat "$SIM/apikey" 2>/dev/null || true)}"
  if [[ -z "$KEY" ]]; then
    echo "No API key: set OWM_API_KEY or put it in sim/apikey." >&2
    exit 1
  fi
  units=$([[ "$UNITS" == "M" ]] && echo metric || echo imperial)
  q="lat=$LAT&lon=$LON&appid=$KEY&units=$units&lang=en"
  for ep in current timeline/1h; do
    curl -sf -m 15 "https://api.openweathermap.org/data/4.0/onecall/$ep?$q" -o "$OUT/$(basename "$ep").json" \
      || { echo "Fetch failed: $ep" >&2; exit 1; }
  done
  # Daily: like the firmware, 4.0 first, with One Call 3.0 as the fallback. A failed fetch leaves
  # an empty file, which the simulator treats like the device treats a failed request.
  curl -sf -m 15 "https://api.openweathermap.org/data/4.0/onecall/timeline/1day?$q" -o "$OUT/1day.json" \
    || { echo "4.0 daily fetch failed" >&2; : > "$OUT/1day.json"; }
  curl -sf -m 15 "https://api.openweathermap.org/data/3.0/onecall?$q&exclude=current,minutely,hourly,alerts" -o "$OUT/onecall30.json" \
    || { echo "3.0 daily fetch failed" >&2; : > "$OUT/onecall30.json"; }
fi

# The LilyGo driver mixes drawing code with ESP32 hardware code; take only the pure
# framebuffer drawing functions (from epd_draw_hline through epd_fill_triangle).
{
  echo '#include "epd_driver.h"'
  echo '#include <string.h>'
  echo '#include <stdlib.h>'
  echo '#include <math.h>'
  sed -n '/^#ifndef _swap_int/,/^#endif/p' "$EPD/epd_driver.c"
  echo 'static void epd_fill_circle_helper(int32_t x0, int32_t y0, int32_t r, int32_t corners, int32_t delta, uint8_t color, uint8_t *framebuffer);'
  sed -n '/^inline uint32_t min/,/^void epd_copy_to_framebuffer/p' "$EPD/epd_driver.c" \
    | sed '$d' | sed 's/^inline uint32_t min/static inline uint32_t min/'
  # font.c only calls this when drawing without a framebuffer, which the renderer never does.
  echo 'void epd_draw_image(Rect_t area, uint8_t *data, DrawMode_t mode) { (void)area; (void)data; (void)mode; }'
} > "$BUILD/epd_draw.c"

INC=(-I"$SIM/stubs" -I"$ROOT/src" -I"$EPD" -I"$AJSON")
cc -O1 -w -c "${INC[@]}" "$BUILD/epd_draw.c" -o "$BUILD/epd_draw.o"
# font.c includes the library's bundled "zlib/zlib.h"; the system zlib provides the implementation.
cc -O1 -w -c "${INC[@]}" "$EPD/font.c" -o "$BUILD/font.o"
c++ -std=c++17 -O1 -w "${INC[@]}" -DARDUINOJSON_ENABLE_ARDUINO_STREAM=1 -DARDUINOJSON_ENABLE_ARDUINO_STRING=1 \
  -DARDUINOJSON_ENABLE_STD_STREAM=0 -DARDUINOJSON_ENABLE_STD_STRING=1 \
  "$SIM/sim_main.cpp" "$ROOT/src/renderer.cpp" "$ROOT/src/weather_decode.cpp" \
  "$BUILD/epd_draw.o" "$BUILD/font.o" -lz -o "$BUILD/weather_sim"

"$BUILD/weather_sim" "$OUT/screen.png" "$OUT/current.json" "$OUT/1h.json" "$OUT/1day.json" "$OUT/onecall30.json" "$CITY" "$UNITS"
