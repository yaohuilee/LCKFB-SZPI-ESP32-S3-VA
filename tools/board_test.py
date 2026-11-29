import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import threading

import serial
from serial.tools.list_ports import comports

ROOT = Path(__file__).resolve().parent.parent
TAGS = re.compile(r"\b(?:NAV|GESTURE|TIMER|CAMERA|FACE|FACE_UI|BOARD|SETTINGS|AUDIO|SETTINGS_TEST|WIFI_UI|WIFI_TEST|BT_UI|BT_TEST|BT_MOUSE|RADIO|LEVEL|XIAOZHI|XZ_BIND|XZ_TOOLS):|Guru Meditation|abort\(\)|assert failed|^Backtrace:")
CHECKS = (
    r"NAV: HOME -> TIMER",
    r"TIMER: start ",
    r"GESTURE: .*edge=(?:LEFT|RIGHT) result=PASS",
    r"NAV: HOME -> CAMERA",
    r"CAMERA: first frame ",
    r"GESTURE: .*edge=BOTTOM result=PASS",
    r"CAMERA: stop .*frames=[1-9]",
)


def hub_location(port):
    if not port.location:
        return None
    parent, separator, _ = port.location.split(":", 1)[0].rpartition(".")
    return parent if separator else None


def target_ports(usb_serial=None):
    ports = comports()
    pairs = []
    for native in ports:
        if (native.vid, native.pid) != (0x303A, 0x1001):
            continue
        if usb_serial and (native.serial_number or "").casefold() != usb_serial.casefold():
            continue
        hub = hub_location(native)
        if hub:
            pairs.extend((native.device, uart.device) for uart in ports
                if (uart.vid, uart.pid) == (0x1A86, 0x7522) and hub_location(uart) == hub)
    if not pairs:
        raise SystemExit("No ESP32-S3 native USB and CH340K pair found on the same hub")
    if len(pairs) != 1:
        raise SystemExit("Multiple port pairs found. Select one board with --usb-serial.")
    return pairs[0]


def app_flash(port, prefix, flash_model=False):
    build = ROOT / "build"
    args = json.loads((build / "flasher_args.json").read_text(encoding="utf-8"))
    app = args["app"]
    if args["extra_esptool_args"]["chip"] != "esp32s3" or int(app["offset"], 0) != 0x10000:
        raise SystemExit("Unexpected chip or partition offset")
    files = [app["offset"], app["file"]]
    if flash_model:
        partition_table = args["partition-table"]
        model = args["flash_files"].get("0xb10000")
        if int(partition_table["offset"], 0) != 0x8000 or model != "srmodels/srmodels.bin":
            raise SystemExit("Unexpected partition table or voice model offset")
        files = ["0xb10000", model, partition_table["offset"], partition_table["file"], *files]
    command = [
        sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", port,
        "--baud", "460800", "--before", "default_reset", "--after", "hard_reset",
        "write_flash", *args["write_flash_args"], *files,
    ]
    with subprocess.Popen(command, cwd=build, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, errors="replace") as process, \
            (ROOT / f"{prefix}-flash.log").open("w", encoding="utf-8") as log:
        for line in process.stdout:
            log.write(line)
            log.flush()
            if any(marker in line for marker in ("MAC:", "verified", "Wrote ", "resetting", "error")):
                print(line.rstrip(), flush=True)
        return process.wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--flash", action="store_true")
    parser.add_argument("--flash-model", action="store_true", help="also flash the voice model and its partition table")
    parser.add_argument("--usb-serial", help="native USB serial number when several boards are connected")
    parser.add_argument("--seconds", type=int, default=240)
    parser.add_argument("--log-prefix", default="pocket")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-z][a-z0-9-]*", args.log_prefix):
        parser.error("--log-prefix must contain lowercase letters, digits or hyphens")
    if args.flash_model and not args.flash:
        parser.error("--flash-model requires --flash")

    native, uart = target_ports(args.usb_serial)
    port = serial.Serial(port=None, baudrate=115200, timeout=0.25)
    port.dtr = False
    port.rts = False
    port.port = uart
    stop = threading.Event()
    finished = threading.Event()
    checks = {check: False for check in CHECKS}
    file_mode = "w" if args.flash else "a"
    with port, (ROOT / f"{args.log_prefix}-serial.log").open(file_mode, encoding="utf-8") as log:
        def listen():
            while not stop.is_set():
                line = port.readline().decode("utf-8", "replace").strip()
                if not re.match(r"^[IWEVD] \(\d+\)|^Guru Meditation|^abort\(\)|^assert failed|^Backtrace:", line):
                    continue
                log.write(line + "\n")
                log.flush()
                if TAGS.search(line) or "Project name:" in line:
                    print(line, flush=True)
                for check in checks:
                    if not checks[check] and re.search(check, line):
                        checks[check] = True
                if all(checks.values()):
                    finished.set()

        print(f"Listening on {uart} (115200); target native USB {native}", flush=True)
        reader = threading.Thread(target=listen, daemon=True)
        reader.start()
        try:
            result = app_flash(native, args.log_prefix, args.flash_model) if args.flash else 0
            if result == 0 and finished.wait(args.seconds):
                print("Requested on-device checks received", flush=True)
            return result
        finally:
            stop.set()
            reader.join()


if __name__ == "__main__":
    raise SystemExit(main())

