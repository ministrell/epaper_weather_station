# PlatformIO post-script (esp32dev): frees IRAM so WiFi + BLE + the EPD driver fit.
#
# The precompiled Arduino-ESP32 SDK is built with the PSRAM cache workaround, so its
# sections.ld places much of newlib in IRAM. With the Bluetooth controller linked in,
# IRAM overflows by a few KB. The libc time functions below are only called from
# application code (never from ISRs or while flash cache is disabled), so they can live
# in flash. This script writes a copy of the framework's sections.ld without those
# IRAM placements and puts it first on the linker search path.
import os
import re

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

MOVE_TO_FLASH = [
    "lib_a-strftime",
    "lib_a-strptime",
    "lib_a-mktime",
    "lib_a-tzset_r",
    "lib_a-lcltime_r",
    "lib_a-tzcalc_limits",
]

framework_dir = env.PioPlatform().get_package_dir("framework-arduinoespressif32")  # noqa: F821
src = os.path.join(framework_dir, "tools", "sdk", "esp32", "ld", "sections.ld")
out_dir = os.path.join(env.subst("$BUILD_DIR"), "ld_iram_trim")  # noqa: F821
os.makedirs(out_dir, exist_ok=True)

with open(src) as f:
    text = f.read()

for obj in MOVE_TO_FLASH:
    token = re.escape("*libc.a:%s.*" % obj)
    # Drop the IRAM placement line: "*libc.a:lib_a-strftime.*(.literal .literal.* .text .text.*)"
    text, n_iram = re.subn(r"^[ \t]*%s\(\.literal \.literal\.\* \.text \.text\.\*\)[ \t]*\n" % token, "", text, flags=re.M)
    # ...and remove it from the .flash.text EXCLUDE_FILE list so flash picks it up.
    flash = re.search(r"\.flash\.text :.*?\n  \}", text, flags=re.S)
    body, n_excl = re.subn(r" ?%s(?=[ )])" % token, "", flash.group(0))
    text = text[:flash.start()] + body + text[flash.end():]
    if n_iram != 1 or n_excl < 1:
        raise SystemExit("iram_trim.py: unexpected sections.ld layout for %s (iram=%d, excl=%d)" % (obj, n_iram, n_excl))

with open(os.path.join(out_dir, "sections.ld"), "w") as f:
    f.write(text)

env.Prepend(LIBPATH=[out_dir])  # noqa: F821
