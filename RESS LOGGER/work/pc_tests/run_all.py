"""Build and run the PC tests. No board is needed.

    python run_all.py                    all tests
    python run_all.py clock web          only these (clock, inputs, flash_queue, ethernet, two_chips, link, web)

Needs: a C compiler from "pip install ziglang" (or set ZIG to a zig.exe), Node 22
or newer, Google Chrome (or set CHROME), and one ESP32 build so that the
ArduinoJson library is present. Generated files go into build/.
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parents[1]                                   # "RESS LOGGER"
BUILD = HERE / "build"
JSON_LIB = PROJECT / "ESP32/.pio/libdeps/esp32-s3-devkitc-1/ArduinoJson/src"
PAGE = PROJECT / "ESP32/web/index.html"
ZIG = [os.environ["ZIG"]] if os.environ.get("ZIG") else [sys.executable, "-m", "ziglang"]
NODE = shutil.which("node") or "C:/Program Files/nodejs/node.exe"


def run(cmd, cwd, **extra):
    subprocess.run([str(c) for c in cmd], cwd=cwd, check=True, **extra)


def fresh(name):
    out = BUILD / name
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    return out


def clock():
    """RTC fallback and time zone."""
    out = fresh("clock")
    run([sys.executable, "-I", HERE / "clock/make.py"], out)
    sources = ("ress_app ds3231 datalogger esp_bridge flash_queue settings_store configurable_modbus modbus_core "
               "ress_sensors ads1115 eth_bridge")
    run(ZIG + ["cc", "-std=gnu11", "-O1", "-I.", HERE / "clock/test.c"]
        + [s + ".c" for s in sources.split()] + ["-o", "t.exe"], out)
    for scenario in "rtc_only drift rtc_late rtc_unset no_rtc_chip zone settime inputs".split():
        run([out / "t.exe", scenario], out)


def inputs():
    """Board inputs: scaling, 4-20 mA faults, debounce, pulse counters."""
    out = fresh("inputs")
    run([sys.executable, "-I", HERE / "clock/make.py"], out)        # same stand-ins
    run(ZIG + ["cc", "-std=gnu11", "-O1", "-I.", HERE / "inputs/test.c", "ress_sensors.c", "ads1115.c",
               "-o", "t.exe"], out)
    run([out / "t.exe"], out)


def ethernet():
    """Ethernet: cable in and out, DHCP, fixed address as backup, setting checks."""
    out = fresh("ethernet")
    run([sys.executable, "-I", HERE / "ethernet/make.py"], out)
    lib = PROJECT / "Drivers/W5500/ioLibrary_Driver"
    run(ZIG + ["cc", "-std=gnu11", "-O1", "-I.", f"-I{lib / 'Ethernet'}", f"-I{lib / 'Ethernet/W5500'}",
               f"-I{lib / 'Internet/DHCP'}", "-D_WIZCHIP_=W5500", HERE / "ethernet/test.c", "ethernet.c", "eth_raw.c",
               "eth_bridge.c", "-o", "t.exe"], out)
    run([out / "t.exe"], out)


def flash_queue():
    """Record queue in flash, including power cuts."""
    out = fresh("flash_queue")
    run([sys.executable, "-I", HERE / "flash_queue/make.py"], out)
    run(ZIG + ["cc", "-std=gnu11", "-O2", "-I.", HERE / "flash_queue/test.c", "-o", "t.exe"], out)
    run([out / "t.exe"], out)
    for seed in range(1, 9):
        run([out / "t.exe", seed], out)


def two_chips():
    """STM32 and ESP32 code joined byte for byte: setup transfer and records."""
    out = fresh("two_chips")
    run([sys.executable, "-I", HERE / "two_chips/make.py"], out)
    objects = []
    for name in "configurable_modbus esp_bridge flash_queue modbus_core settings_store ress_sensors ads1115 eth_bridge".split():
        run(ZIG + ["cc", "-std=gnu11", "-O1", "-Istm", "-c", f"stm/{name}.c", "-o", f"{name}.o"], out)
        objects.append(f"{name}.o")
    run(ZIG + ["cc", "-std=gnu11", "-O1", "-Istm", "-c", HERE / "two_chips/stm_shim.c", "-o", "shim.o"], out)
    for source, obj in (("esp/modbus_config.cpp", "modbus_config.o"), ("esp/stm32_uart.cpp", "stm32_uart.o"),
                        ("esp/io_config.cpp", "io_config.o"), ("esp/backup_blob.cpp", "backup_blob.o"),
                        ("esp/nvs_config.cpp", "nvs_config.o"), ("esp/restore.cpp", "restore.o"),
                        ("esp/eth_frames.cpp", "eth_frames.o"),
                        (HERE / "two_chips/test.cpp", "test.o")):
        run(ZIG + ["c++", "-std=gnu++17", "-O1", "-DARDUINOJSON_POSITIVE_EXPONENTIATION_THRESHOLD=1e9",
                   "-Iesp", f"-I{JSON_LIB}", "-c", source, "-o", obj], out)
        objects.append(obj)
    run(ZIG + ["c++"] + objects + ["shim.o", "-o", "t.exe"], out)
    run([out / "t.exe"], out)


def web():
    """Web page actions, template storage, template files and real buttons in Chrome."""
    out = fresh("web")
    run([NODE, HERE / "web/check_page.js", PAGE], out)
    run(ZIG + ["c++", "-std=gnu++17", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=1",
               "-DARDUINOJSON_POSITIVE_EXPONENTIATION_THRESHOLD=1e9", "-include", "Arduino.h",
               f"-I{HERE / 'web/stub'}", f"-I{PROJECT / 'ESP32/include'}", f"-I{JSON_LIB}",
               HERE / "web/template_store_test.cpp", PROJECT / "ESP32/src/template_store.cpp",
               PROJECT / "ESP32/src/modbus_config.cpp", "-o", "t.exe"], out)
    with open(out / "dump.json", "w") as dump:
        run([out / "t.exe"], out, stdout=dump)
    run([NODE, HERE / "web/convert.js", PAGE, out / "dump.json"], out)
    run([NODE, HERE / "web/browser.js", PAGE, out / "dump.json"], out)


def link():
    """Link choice: Ethernet first, failover to Wi-Fi when the cable has no internet, the 4G switch."""
    out = fresh("link")
    run(ZIG + ["c++", "-std=gnu++17", "-include", "Arduino.h", f"-I{HERE / 'link/stub'}", f"-I{PROJECT / 'ESP32/include'}",
               HERE / "link/test.cpp", PROJECT / "ESP32/src/net_link.cpp", "-o", "t.exe"], out)
    run([out / "t.exe"], out)


def names():
    """Host name and setup Wi-Fi name from the board ID."""
    out = fresh("names")
    run(ZIG + ["c++", "-std=gnu++17", f"-I{PROJECT / 'ESP32/include'}", HERE / "names/test.cpp",
               PROJECT / "ESP32/src/device_name.cpp", "-o", "t.exe"], out)
    run([out / "t.exe"], out)


TESTS = {"clock": clock, "inputs": inputs, "flash_queue": flash_queue, "ethernet": ethernet, "two_chips": two_chips,
         "link": link, "names": names, "web": web}

if __name__ == "__main__":
    failed = []
    for name in sys.argv[1:] or TESTS:
        print(f"== {name}", flush=True)
        try:
            TESTS[name]()
        except subprocess.CalledProcessError as error:
            print(f"FAILED {name}: exit code {error.returncode}", flush=True)
            failed.append(name)
    print("all tests passed" if not failed else "failed: " + ", ".join(failed))
    sys.exit(1 if failed else 0)
