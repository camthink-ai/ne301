#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
NE301 USB one-click download: every N6 firmware, in one STM32CubeProgrammer run.

    python Script/usb_flash.py                # build the layout and program the device
    python Script/usb_flash.py --layout-only  # only build build/usb_flash/FlashLayout.tsv
    python Script/usb_flash.py --zip out.zip  # + a README and flash scripts: a package for a
                                              # machine without this repository (release artifact)
    python Script/usb_flash.py --keep-ota-info
    python Script/usb_flash.py --sensor-ext        # the sensor extension board App variant

How it works
------------
The STM32N6 boot ROM exposes a USB DFU when the board is started with BOOT0 on.
STM32CubeProgrammer then runs a "flash layout" (a TSV file) in a single session:

    line 0x01  the OpenBootloader, loaded by the boot ROM into RAM and started
    line 0x03  the external memory loader, handed to the OpenBootloader
    line 0x04+ one line per firmware partition, written to the NOR flash

The ST OpenBootloader programs only ONE external memory partition per session; the
NE301 OpenBootloader (Script/usb_flash, built from the ST project) programs every
line of the layout. Each partition id (0x04..0x0F) is one alternate setting of the USB
DFU interface, which STM32CubeProgrammer selects by the "/0x<id>/" of its string:

    Id     Partition          Content
    0x01   (boot loader)      ne301_OpenBootloader_signed.stm32   -> RAM, run by the boot ROM
    0x03   (loader)           MX66UW1G45G_NE30X-OBL.bin           -> RAM
    0x04   FSBL               ne301_FSBL_signed.bin               -> 0x70000000
    0x05   OTA info           reset marker (unless --keep-ota-info) -> 0x70090000
    0x06   APP slot A         ne301_App_signed_v*_pkg.bin         -> 0x70100000
    0x07   AI model slot A    ne301_Model_v*_pkg.bin              -> 0x70900000
    0x08   Web UI             ne301_Web_v*_pkg.bin                -> 0x71900000
    0x09   WiFi firmware      ne301_Wifi_flash_v*_pkg.bin         -> 0x71A00000

Addresses come from Custom/Common/Inc/mem_map.h (the single source of truth, read
through ota_bundle_packer.parse_mem_map), never typed here.

The NVS partition (0x70080000) is never written: it holds the per-device factory data
(serial number, MAC address, ...) and the loader erases whole 64 KB sectors.

About the OTA info line: the FSBL boots the slot recorded in the OTA info. After a
download the freshly written slot A must be the one booted, so the OTA info is
invalidated (the FSBL rebuilds it, all slots on A) unless --keep-ota-info is given.
This is what `make flash` does with its final `erase-ota`. The marker is written in the
64 KB sector 0x70090000-0x7009FFFF, which also holds the saved clock profile (SWAP):
the device starts with its default clock profile, as after `make flash`.

Requirements
------------
- STM32CubeProgrammer 2.19 (STM32_Programmer_CLI on the PATH; other versions untested)
- the OpenBootloader images of Script/usb_flash (in this repository), or the ones
  given with --obl-dir / --obl-image / --ext-loader
- `make pkg wifi-image` run beforehand (the *_pkg.bin files in build/)
"""

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

# ----------------------------------------------------------------------------------------------
# configuration
# ----------------------------------------------------------------------------------------------

PROJECT_ROOT = Path(__file__).resolve().parent.parent
BUILD_DIR = PROJECT_ROOT / "build"
OUT_DIR = BUILD_DIR / "usb_flash"
LAYOUT_NAME = "FlashLayout.tsv"

USB_PORT = "USB1"                      # STM32CubeProgrammer name of the first USB DFU device
FLASH_BASE = 0x70000000

# The OpenBootloader images, as shipped with this repository (see its README): a download
# needs nothing but this repository and STM32CubeProgrammer. --obl-dir points at another
# set, e.g. the build/ of the OpenBootloader project to try a freshly built one.
OBL_DIR = PROJECT_ROOT / "Script" / "usb_flash"
OBL_IMAGE = "ne301_OpenBootloader_signed.stm32"     # loaded by the boot ROM (header v2.3)
EXT_LOADER = "MX66UW1G45G_NE30X-OBL.bin"            # ST external loader for the OpenBootloader (renamed for the NE30X)
EXT_LOADER_ST = "MX66UW1G45G_STM32N6570-DK-OBL.bin" # the name the STM32Cube package ships the loader under
EXT_LOADER_PACKAGE_SUBDIR = Path("Binaries") / "NOR_Binary"   # where the ST project keeps the loader

# STM32CubeProgrammer hands the layout text to the OpenBootloader in ONE download packet,
# behind the 256 bytes the OpenBootloader reserves for a signature (wTransferSize 1024)
LAYOUT_RESERVED = 256
LAYOUT_TRANSFER_SIZE = 1024
LAYOUT_TEXT_MAX = LAYOUT_TRANSFER_SIZE - LAYOUT_RESERVED

# Flash layout lines, in the order they are programmed.
# (id, name, kind, mem_map prefix of the partition, binary pattern in build/)
# What goes into each partition is what the corresponding `make flash-<name>` writes:
#   kind "pkg"       : a *_pkg.bin of `make pkg`: 1 KB OTA header + payload (the firmware
#                     reads the header: e.g. the model is taken from AI_1_BASE + 1024)
#   kind "fsbl"      : the signed FSBL without OTA header (boot ROM format, `make flash-fsbl`)
#   kind "wifi"      : the WiFi flash image: 32 B flash_header_t + .rps, NO OTA header
#                     (`make flash-wifi`); built here by pack_to_hex.build_wifi_flash_image()
#   kind "ota-reset" : the OTA info reset marker (see module docstring)
LINES = [
    (0x04, "fsbl",   "fsbl",      "FSBL",    "ne301_FSBL_signed.bin"),
    (0x05, "ota",    "ota-reset", "OTA",     None),
    (0x06, "app",    "pkg",       "APP1",    "ne301_App_signed_v*_pkg.bin"),
    (0x07, "model",  "pkg",       "AI_1",    "ne301_Model_v*_pkg.bin"),
    (0x08, "web",    "pkg",       "WEB",     "ne301_Web_v*_pkg.bin"),
    (0x09, "wifi",   "wifi",      "WIFI_FW", None),
]

# Partition ids of the lines above (checked against the OpenBootloader: every id must be
# one of its user partition alternate settings 0x04..0x0F, and unique in the layout)
USER_PARTITION_IDS = set(range(0x04, 0x10))

# The NVS partition is protected: never in a line, and no line may overlap it
PROTECTED_PARTITIONS = ["NVS"]

# WiFi flash image layout (Custom/Hal/wifi.h, flash_header_t): the device checks these
# two fields before using the image
WIFI_FLASH_HEADER_SIZE = 32
WIFI_FLASH_VALID_FLAGS = 0x20060123

# OTA info reset marker: 1 KB. The FSBL rebuilds the OTA info when the first word is not
# SYS_MAGIC (0x5A5A5A5A). The tag makes the region recognisable in a flash dump, the rest
# stays in the erased state.
OTA_RESET_SIZE = 1024
OTA_RESET_TAG = b"NE301-USB-FLASH: OTA INFO RESET\x00"
SYS_MAGIC = 0x5A5A5A5A          # Custom/Core/System/upgrade_manager.h: a valid OTA info starts with it


# ----------------------------------------------------------------------------------------------
# helpers of the other packaging scripts (same directory)
# ----------------------------------------------------------------------------------------------

def _load_script(name):
    """Import a sibling script of the Script directory by path."""
    import importlib.util
    spec = importlib.util.spec_from_file_location(name, Path(__file__).resolve().parent / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def parse_version(filename):
    """Version tuple of a file name, e.g. ne301_Web_v1.5.1.0_pkg.bin -> (1, 5, 1, 0)."""
    match = re.search(r"v(\d+)\.(\d+)\.(\d+)\.(\d+)", filename)
    return tuple(int(x) for x in match.groups()) if match else None


def find_latest(pattern):
    """The newest build/<pattern> file (by version in the name, else by date).

    A pattern with _SensorExt_ takes the sensor extension board packages, any other
    pattern takes the standard ones (a SensorExt file is never picked by accident).
    """
    want_ext = "_SensorExt_" in pattern
    files = [p for p in BUILD_DIR.glob(pattern) if ("SensorExt" in p.name) == want_ext]
    if not files:
        return None
    versioned = [(parse_version(p.name), p.stat().st_mtime, p) for p in files]
    if all(v for v, _, _ in versioned):
        return max(versioned)[2]
    return max(files, key=lambda p: p.stat().st_mtime)


def human(size):
    return f"{size / 1024:.1f} KB" if size < 1024 * 1024 else f"{size / 1024 / 1024:.2f} MB"


class FlashError(Exception):
    pass


# ----------------------------------------------------------------------------------------------
# inputs
# ----------------------------------------------------------------------------------------------

def find_file(explicit, names, dirs, what):
    """A file given on the command line, or the first existing one in the directories.
    "names" is one file name, or several in the order they are preferred."""
    if isinstance(names, str):
        names = [names]
    if explicit:
        path = Path(explicit).resolve()
        if not path.is_file():
            raise FlashError(f"{what} not found: {path}")
        return path
    for d in dirs:
        for name in names:
            path = Path(d) / name
            if path.is_file():
                return path.resolve()
    searched = "\n  ".join(str(Path(d) / name) for d in dirs for name in names)
    raise FlashError(f"{what} not found. Searched:\n  {searched}")


def build_ota_reset(path):
    """Write the OTA info reset marker."""
    data = OTA_RESET_TAG.ljust(OTA_RESET_SIZE, b"\xFF")
    if struct.unpack_from("<I", data, 0)[0] == SYS_MAGIC:
        raise FlashError("OTA reset marker must not start with SYS_MAGIC")
    path.write_bytes(data)
    return path


def build_wifi_image(path):
    """The WiFi flash image, as `make flash-wifi` writes it: flash_header_t + .rps.

    Built by pack_to_hex.build_wifi_flash_image(), the function the Makefile uses, so the
    header cannot differ from what the device reads (Custom/Hal/wifi.h).
    """
    image = _load_script("pack_to_hex").build_wifi_flash_image(PROJECT_ROOT)
    if image is None:
        raise FlashError("WiFi firmware (.rps) not found under Custom/Common/Lib/SiliconLabs_SDK*/firmware")
    valid_flags, total_size = struct.unpack_from("<II", image["data"], 0)
    if valid_flags != WIFI_FLASH_VALID_FLAGS:
        raise FlashError(f"WiFi flash image: valid_flags 0x{valid_flags:08X}, "
                         f"expected 0x{WIFI_FLASH_VALID_FLAGS:08X}")
    if total_size != len(image["data"]) - WIFI_FLASH_HEADER_SIZE:
        raise FlashError("WiFi flash image: fw_total_size does not match the .rps length")
    path.write_bytes(image["data"])
    return path


def collect(mem_map, keep_ota_info, sensor_ext=False):
    """The layout lines with their resolved binary: list of dicts."""
    OUT_DIR.mkdir(parents=True, exist_ok=True)      # the generated images below are written there
    lines = []
    for pid, name, kind, part, pattern in LINES:
        if sensor_ext and (name == "app"):
            # the sensor extension board variant: the same layout, only the App package differs
            pattern = pattern.replace("_pkg.bin", "_SensorExt_pkg.bin")
        if kind == "ota-reset":
            if keep_ota_info:
                continue
            binary = build_ota_reset(OUT_DIR / "ota_info_reset.bin")
        elif kind == "wifi":
            binary = build_wifi_image(OUT_DIR / "ne301_Wifi_flash.bin")
        else:
            found = find_latest(pattern)
            if found is None:
                # `make pkg` builds and signs everything the layout needs (pkg-* depend on sign-*)
                raise FlashError(f"missing {name} image: expected build/{pattern}. Run `make pkg` first.")
            binary = found
        lines.append({
            "id": pid, "name": name, "kind": kind, "partition": part,
            "address": mem_map[f"{part}_BASE"], "size": mem_map[f"{part}_SIZE"],
            "binary": binary,
        })

    # ---- consistency checks before anything is written to the device ----
    # 1. every image fits in its partition (the device checks the external memory
    #    boundaries only; the partition sizes are known here)
    for line in lines:
        length = line["binary"].stat().st_size
        if length > line["size"]:
            raise FlashError(
                f"{line['name']} image is {human(length)}, larger than partition "
                f"{line['partition']} ({human(line['size'])}): {line['binary'].name}")
        line["length"] = length

    # 2. the OTA packages are well formed (header magic, size field): the files the
    #    device would also accept from the web OTA
    bundle = _load_script("ota_bundle_packer")
    for line in lines:
        if line["kind"] == "pkg":
            try:
                bundle.parse_pkg_header(str(line["binary"]))
            except RuntimeError as e:
                raise FlashError(f"{line['binary'].name}: {e}")

    # 3. the protected partitions are neither programmed nor overlapped
    for prot in PROTECTED_PARTITIONS:
        base, size = mem_map[f"{prot}_BASE"], mem_map[f"{prot}_SIZE"]
        for line in lines:
            if line["partition"] == prot:
                raise FlashError(f"refusing to program the protected partition {prot}")
            if line["address"] < base + size and base < line["address"] + line["length"]:
                raise FlashError(
                    f"{line['name']} (0x{line['address']:08X} + {human(line['length'])}) overlaps the "
                    f"protected partition {prot} (0x{base:08X}-0x{base + size - 1:08X})")

    # 4. partition ids: one alternate setting of the OpenBootloader each, used once
    ids = [line["id"] for line in lines]
    if len(set(ids)) != len(ids):
        raise FlashError(f"duplicate partition ids in the layout: {ids}")
    unknown = [hex(i) for i in ids if i not in USER_PARTITION_IDS]
    if unknown:
        raise FlashError(f"partition ids {unknown} are not user partitions of the OpenBootloader "
                         f"(0x04..0x0F)")
    return lines


def write_layout(lines, obl_image, ext_loader):
    """The flash layout STM32CubeProgrammer runs.

    Line 0 (id 0x01) and line 1 (id 0x03) are the ST convention: the boot loader image the
    boot ROM downloads and runs, then the external memory loader it hands over. The
    binaries are copied next to the layout so that the folder is self-contained.
    """
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    # every binary the layout refers to is placed next to it: STM32CubeProgrammer resolves
    # the "Binary" column in the directory of the layout file
    shutil.copyfile(obl_image, OUT_DIR / OBL_IMAGE)
    shutil.copyfile(ext_loader, OUT_DIR / EXT_LOADER)
    for line in lines:
        if line["binary"].resolve().parent != OUT_DIR.resolve():
            shutil.copyfile(line["binary"], OUT_DIR / line["binary"].name)
            line["binary"] = OUT_DIR / line["binary"].name

    rows = [
        (0x01, "fsbl-openbl", "none", 0x0, OBL_IMAGE),
        (0x03, "fsbl-extfl", "none", 0x0, EXT_LOADER),
    ]
    rows += [(line["id"], line["name"], "nor0", line["address"] - FLASH_BASE, line["binary"].name)
             for line in lines]

    # a file of a previous run (another version of a package, a binary that was renamed)
    # must not travel with the layout, nor with the --zip package built from it
    keep = {LAYOUT_NAME, OBL_IMAGE, EXT_LOADER} | {row[4] for row in rows}
    for entry in OUT_DIR.iterdir():
        if entry.is_file() and entry.name not in keep:
            entry.unlink()

    text = "#Opt\tId\tName\tType\tIP\tOffset\tBinary\n"
    for pid, name, ip, offset, binary in rows:
        text += f"P\t0x{pid:X}\t{name}\tBinary\t{ip}\t0x{offset:07X}\t{binary}\n"

    path = OUT_DIR / LAYOUT_NAME
    # write_text(newline=...) needs python 3.10: the CI image runs an older one
    with path.open("w", encoding="ascii", newline="\n") as f:
        f.write(text)
    return path


def check_layout(path, lines):
    """Parse the layout back and check it against what the device parser accepts.

    Mirrors OPENBL_FlashLayout_Parse_Layout of the OpenBootloader (columns opt, id, name,
    type, ip, offset; '#' lines skipped) and OPENBL_USB_GetAddress (none -> RAM, nor* ->
    external memory at FLASH_BASE + offset, offset inside the memory).
    """
    raw = path.read_bytes()
    if b"\r" in raw:
        raise FlashError("the layout must use LF line ends")
    if len(raw) > LAYOUT_TEXT_MAX:
        raise FlashError(
            f"the layout text is {len(raw)} bytes: the device takes {LAYOUT_TEXT_MAX} at most (one "
            f"{LAYOUT_TRANSFER_SIZE} byte download packet behind {LAYOUT_RESERVED} reserved bytes). "
            "Shorten the names or remove lines.")
    parsed, errors = [], []
    for lineno, row in enumerate(raw.decode("ascii").split("\n"), 1):
        if not row or row.startswith("#"):
            continue
        cols = row.split("\t")
        if len(cols) != 7:
            errors.append(f"line {lineno}: {len(cols)} columns, expected 7")
            continue
        opt, pid, name, kind, ip, offset, binary = cols
        if opt != "P" or kind != "Binary":
            errors.append(f"line {lineno}: unknown option or type")
        if ip not in ("none", "nor0"):
            errors.append(f"line {lineno}: unknown ip '{ip}'")
        if not re.fullmatch(r"0x[0-9A-F]+", pid) or not re.fullmatch(r"0x[0-9A-F]+", offset):
            errors.append(f"line {lineno}: badly formed id or offset")
        if not (path.parent / binary).is_file():
            errors.append(f"line {lineno}: binary not found next to the layout: {binary}")
        parsed.append((int(pid, 16), ip, int(offset, 16), binary))

    if [p[0] for p in parsed[:2]] != [0x01, 0x03]:
        errors.append("the first two lines must be the boot loader (0x01) and the loader (0x03)")
    ids = [p[0] for p in parsed]
    if len(set(ids)) != len(ids):
        errors.append(f"duplicate partition ids: {[hex(i) for i in ids]}")
    if len(parsed) > 15:
        errors.append(f"{len(parsed)} lines: the device accepts 15 at most")

    # the firmware lines must resolve to the address of their partition
    by_id = {line["id"]: line for line in lines}
    for pid, ip, offset, _ in parsed[2:]:
        line = by_id.get(pid)
        if line is None:
            errors.append(f"line {hex(pid)} is not part of the requested download")
        elif ip != "nor0" or FLASH_BASE + offset != line["address"]:
            errors.append(f"line {hex(pid)} resolves to 0x{FLASH_BASE + offset:08X} on the device, "
                          f"expected 0x{line['address']:08X} ({line['partition']})")
    if errors:
        raise FlashError("the generated layout is not valid:\n  " + "\n  ".join(errors))
    return parsed


# ----------------------------------------------------------------------------------------------
# release package
# ----------------------------------------------------------------------------------------------

# The README of the --zip package: what a machine that has neither this
# repository nor a toolchain needs to know.
PACKAGE_README = """NE301 USB one-click firmware download
=====================================

This package writes every STM32N6 firmware of the NE301 -- FSBL, App, AI model,
web UI and WiFi firmware -- to the NOR flash in one STM32CubeProgrammer run
over USB. No ST-LINK is needed: factory programming, or recovery of a device
that no longer starts. Chinese instructions at the end.
{variant_en}
Requirements
------------
- STM32CubeProgrammer 2.19, its STM32_Programmer_CLI on the PATH (the version
  this package was verified with; other versions are untested).

How to use
----------
1. Start the board with the BOOT0 switch ON (boot mode) and connect it over USB.
2. Run flash.bat (Windows) or ./flash.sh (Linux, macOS). The command behind them:

       STM32_Programmer_CLI -c port=USB1 -d FlashLayout.tsv

3. When the download ends with "Flashing service completed successfully": set
   the BOOT0 switch back and power the board off and on. It starts on the new
   firmware.

What it writes
--------------
{table}

Notes
-----
- The NVS partition (serial number, MAC address, factory data) is not touched.
- The OTA info is reset: the board starts on the slot just written.
- ne301_OpenBootloader_signed.stm32 and MX66UW1G45G_NE30X-OBL.bin run from RAM
  while the download is in progress; nothing of them stays on the board.

中文说明
--------
{variant_cn}
一次把 NE301 全部 N6 固件（FSBL、App、AI 模型、Web、WiFi）烧进 NOR，无需
ST-LINK。要求：STM32CubeProgrammer 2.19（已验证版本，其它版本未验证），
STM32_Programmer_CLI 在 PATH 里。
步骤：1. 板子 BOOT0 拨到 ON，USB 连电脑；2. Windows 双击 flash.bat，
Linux/macOS 运行 ./flash.sh；3. 出现 "Flashing service completed
successfully" 后把 BOOT0 拨回，断电再上电，设备运行新固件。
NVS 分区（序列号、MAC 等出厂数据）不会写入；OTA 信息会复位，设备从刚烧
入的槽位启动。
"""

FLASH_BAT = """@echo off
rem NE301 USB one-click firmware download
rem needs STM32CubeProgrammer 2.19 (verified; other versions untested), STM32_Programmer_CLI on the PATH
STM32_Programmer_CLI -c port=USB1 -d "%~dp0FlashLayout.tsv"
"""

FLASH_SH = """#!/bin/sh
# NE301 USB one-click firmware download
# needs STM32CubeProgrammer 2.19 (verified; other versions untested), STM32_Programmer_CLI on the PATH
exec STM32_Programmer_CLI -c port=USB1 -d "$(dirname "$0")/FlashLayout.tsv"
"""

# The README of the sensor extension board variant of the package
SENSOR_EXT_EN = """
This is the sensor extension board variant: the App is the SensorExt build
(no Halow WiFi on SPI6); the other partitions are the same.
"""
SENSOR_EXT_CN = """
本包为传感器扩展板版本：App 为 SensorExt 构建（SPI6 不接 Halow WiFi），
其余分区与标准版相同。
"""


def package_zip(lines, zip_path, sensor_ext=False):
    """Pack the download for a machine that has neither this repository nor a
    toolchain: the layout, its binaries, a README and the two scripts that run
    STM32CubeProgrammer. The archive extracts to one folder, named after the
    zip file.

    @param lines The layout lines (from collect()).
    @param zip_path Where to write the package.
    @param sensor_ext Whether the App is the sensor extension board variant.
    @retval The zip path (a .zip suffix added when missing).
    """
    zip_path = Path(zip_path).resolve()
    if zip_path.suffix.lower() != ".zip":
        zip_path = zip_path.with_name(zip_path.name + ".zip")
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    root = zip_path.stem

    table = "\n".join(
        "  0x{:02X} {:<6} -> 0x{:08X}  {:>10}  of {:>10}  {}".format(
            line["id"], line["name"], line["address"], human(line["length"]),
            human(line["size"]), line["binary"].name)
        for line in lines)

    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as zf:
        readme = PACKAGE_README.format(
            table=table,
            variant_en=SENSOR_EXT_EN if sensor_ext else "",
            variant_cn=SENSOR_EXT_CN if sensor_ext else "")
        zf.writestr(root + "/README.txt", readme.replace("\n", "\r\n"))
        zf.writestr(root + "/flash.bat", FLASH_BAT.replace("\n", "\r\n"))
        sh = zipfile.ZipInfo(root + "/flash.sh")
        sh.external_attr = 0o100755 << 16        # keep it executable
        zf.writestr(sh, FLASH_SH)
        # the layout and every binary it refers to (write_layout put them together)
        for entry in sorted(OUT_DIR.iterdir()):
            if entry.is_file():
                zf.write(entry, root + "/" + entry.name)

    return zip_path


# ----------------------------------------------------------------------------------------------
# device
# ----------------------------------------------------------------------------------------------

def find_programmer(explicit):
    exe = explicit or shutil.which("STM32_Programmer_CLI") or shutil.which("STM32_Programmer_CLI.exe")
    if exe is None:
        raise FlashError(
            "STM32_Programmer_CLI not found. Install STM32CubeProgrammer and add its bin "
            "directory to the PATH, or give --programmer <path>.")
    return exe


def programmer_version(exe):
    """Version tuple of STM32CubeProgrammer, or None."""
    try:
        out = subprocess.run([exe, "--version"], capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    match = re.search(r"version:\s*(\d+)\.(\d+)\.(\d+)", out)
    return tuple(int(x) for x in match.groups()) if match else None


def program(exe, layout, port, align=False):
    """Run the download with STM32CubeProgrammer."""
    cmd = [exe, "-c", f"port={port}", "-d", str(layout)]
    if align:
        cmd.append("-align")
    print("Running:", " ".join(cmd), flush=True)
    # stdin closed: started without arguments, the tool waits for input
    try:
        result = subprocess.run(cmd, stdin=subprocess.DEVNULL)
    except OSError as e:
        raise FlashError(f"cannot start STM32_Programmer_CLI: {e}")
    if result.returncode != 0:
        raise FlashError(f"STM32CubeProgrammer failed (exit code {result.returncode}).")
    return result.returncode


# ----------------------------------------------------------------------------------------------
# main
# ----------------------------------------------------------------------------------------------

def main():
    global BUILD_DIR, OUT_DIR
    parser = argparse.ArgumentParser(
        description="NE301 USB one-click download of every N6 firmware (STM32CubeProgrammer + OpenBootloader)")
    parser.add_argument("--build-dir", help=f"directory holding the firmware packages (default: {BUILD_DIR}); "
                                            f"the layout is written to <build-dir>/{OUT_DIR.name}")
    parser.add_argument("--obl-dir", default=os.environ.get("OBL_DIR"),
                        help=f"directory holding {OBL_IMAGE} (default: $OBL_DIR, else "
                             f"{OBL_DIR.relative_to(PROJECT_ROOT).as_posix()}, the images shipped "
                             f"with this repository); e.g. the build/ of the OpenBootloader project")
    parser.add_argument("--ext-loader", help=f"the {EXT_LOADER} file (default: next to the OpenBootloader, "
                                               "then where the OpenBootloader project keeps it, then "
                                               "the one shipped with this repository)")
    parser.add_argument("--obl-image", help=f"the {OBL_IMAGE} file (default: <obl-dir>/{OBL_IMAGE})")
    parser.add_argument("--board-flash", type=int, choices=[64, 128], default=int(os.environ.get("BOARD_FLASH_SIZE", 128)),
                        help="NOR size in MB of the board, for the partition table (default: 128)")
    parser.add_argument("--keep-ota-info", action="store_true",
                        help="do not reset the OTA info (the device then boots the slot recorded there, "
                             "which may be slot B)")
    parser.add_argument("--sensor-ext", action="store_true",
                        help="program the sensor extension board App (*_SensorExt_pkg.bin): the layout is "
                             "the same, only the App package differs")
    parser.add_argument("--port", default=USB_PORT, help=f"STM32CubeProgrammer port (default: {USB_PORT})")
    parser.add_argument("--programmer", help="path of STM32_Programmer_CLI")
    parser.add_argument("--align", action="store_true",
                        help="pass -align to STM32CubeProgrammer (its 2.21 and later ask for it; "
                             "untested here)")
    parser.add_argument("--layout-only", action="store_true", help="build the layout, do not program")
    parser.add_argument("--zip", help="pack the layout, its binaries, a README and the flash scripts into this "
                                      "zip file, for a machine without this repository (implies --layout-only)")
    args = parser.parse_args()

    try:
        if args.build_dir:
            BUILD_DIR = Path(args.build_dir).resolve()
            OUT_DIR = BUILD_DIR / "usb_flash"
            if not BUILD_DIR.is_dir():
                raise FlashError(f"build directory not found: {BUILD_DIR}")

        mem_map_path = PROJECT_ROOT / "Custom" / "Common" / "Inc" / "mem_map.h"
        mem_map = _load_script("ota_bundle_packer").parse_mem_map(str(mem_map_path), board_flash=args.board_flash)
        # the parser returns the partitions of ota_bundle_packer.PART_IDS (_BASE / _SIZE);
        # the FSBL is the first one, so its base is the start of the NOR
        if mem_map["FSBL_BASE"] != FLASH_BASE:
            raise FlashError(f"mem_map.h: FSBL_BASE is 0x{mem_map['FSBL_BASE']:08X}, expected 0x{FLASH_BASE:08X}")

        # The OpenBootloader images: --obl-image / --ext-loader, else the directory given
        # with --obl-dir or $OBL_DIR (e.g. the build/ of the OpenBootloader project: the
        # loader is then taken from the project, under the name it ships it, or from this
        # repository), else the ones shipped with this repository
        obl_dir = Path(args.obl_dir).resolve() if args.obl_dir else OBL_DIR
        obl_image = find_file(args.obl_image, OBL_IMAGE, [obl_dir], "the OpenBootloader image")
        ext_loader_dirs = [obl_dir, obl_dir.parent / EXT_LOADER_PACKAGE_SUBDIR, OBL_DIR]
        ext_loader = find_file(args.ext_loader, [EXT_LOADER, EXT_LOADER_ST], ext_loader_dirs, "the external loader")

        lines = collect(mem_map, args.keep_ota_info, args.sensor_ext)
        layout = write_layout(lines, obl_image, ext_loader)
        check_layout(layout, lines)

        print("USB download layout")
        print(f"  OpenBootloader : {obl_image}")
        print(f"  External loader: {ext_loader}")
        if args.sensor_ext:
            print("  App: the sensor extension board variant (SensorExt)")
        total = 0
        for line in lines:
            print(f"  0x{line['id']:02X} {line['name']:<6} -> 0x{line['address']:08X}  {human(line['length']):>10}"
                  f"  of {human(line['size']):>10}  {line['binary'].name}")
            total += line["length"]
        print(f"  {len(lines)} partitions, {human(total)}, in {OUT_DIR / LAYOUT_NAME}")
        if args.keep_ota_info:
            print("  OTA info kept: the device boots the slot recorded there")

        if args.zip:
            package = package_zip(lines, args.zip, args.sensor_ext)
            print(f"  package: {package}")

        if args.layout_only or args.zip:
            return 0

        exe = find_programmer(args.programmer)
        version = programmer_version(exe)
        if version is not None and version >= (2, 21, 0) and not args.align:
            raise FlashError(
                f"STM32CubeProgrammer {version[0]}.{version[1]}.{version[2]} needs its -align option for an "
                "OpenBootloader download (README of the ST project): rerun with --align.")

        print("\nThe board must be started with BOOT0 ON and connected over USB.")
        program(exe, layout, args.port, args.align)

        print("\nDownload complete.")
        print("Set the BOOT0 switch back and power the board off and on: it starts on the new firmware.")
        return 0
    except FlashError as e:
        print(f"\nERROR: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
