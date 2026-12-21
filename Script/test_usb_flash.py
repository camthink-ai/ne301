#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Offline check of Script/usb_flash.py: the layout it builds, what it refuses, and whether
the device code accepts what it built.

Nothing here touches the real build/ directory: a temporary directory receives firmware
packages made with the project's own ota_packer.py (so the OTA headers are genuine), the
script builds the layout from them, and
  1. the layout is checked line by line against mem_map.h and the packages,
  2. the script is fed faulty inputs and must refuse each one with a clear error,
  3. the layout and its binaries are handed to the OpenBootloader USB module running in
     the Unicorn emulator (Tests/usb_module of the OpenBootloader project), which must
     program every image at its address.

Usage:  python Script/test_usb_flash.py [--obl-dir <dir with the OpenBootloader images>]
                                     [--obl-tests <OpenBootloader/Tests/usb_module>]
        By default the OpenBootloader images are the ones this repository ships
        (Script/usb_flash), and the emulator run is skipped unless the tests of the
        OpenBootloader project are found (STM32Cube_FW_N6 package, or $OBL_TESTS).
        exit code 0: all checks passed
"""
import argparse
import importlib.util
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
SCRIPT = PROJECT_ROOT / "Script" / "usb_flash.py"
CUBE_REPOSITORY = Path(os.environ.get("STM32CUBE_REPO", Path.home() / "STM32Cube" / "Repository"))
OBL_PROJECT = CUBE_REPOSITORY / "STM32Cube_FW_N6_V1.3.0" / "Projects" / "STM32N6570-DK" / "Applications" / "OpenBootloader"
SHIPPED_OBL_DIR = PROJECT_ROOT / "Script" / "usb_flash"    # what usb_flash.py uses by default

passed, failed = [0], [0]


def check(cond, what):
    (passed if cond else failed)[0] += 1
    print(f"  {'ok  ' if cond else 'FAIL'} {what}")
    return cond


def run_script(*args, cwd=None):
    env = dict(os.environ, PYTHONIOENCODING="utf-8")
    return subprocess.run([sys.executable, str(SCRIPT), *args], capture_output=True, text=True, cwd=cwd, env=env)


def load_script(name):
    spec = importlib.util.spec_from_file_location(name, PROJECT_ROOT / "Script" / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def image_bytes(addr, length):
    """Content that depends on the address: a misplaced image is detectable.
    Pairs (hash of the address, index), so that a misaligned copy shows too."""
    block = (length + 7) // 8
    words = [x for i in range(block) for x in (((addr + 8 * i) * 2654435761 >> 13) & 0xFFFFFFFF, i)]
    return struct.pack(f"<{len(words)}I", *words)[:length]


def make_inputs(build_dir, sizes):
    """Firmware packages with genuine OTA headers, in a temporary build directory."""
    packer = PROJECT_ROOT / "Script" / "ota_packer.py"
    made = {}
    # FSBL: the signed binary as `make sign-fsbl` leaves it (1 KB header + payload)
    fsbl_len = 4096
    fsbl = bytearray(b"\xFF" * 1024)
    struct.pack_into("<I", fsbl, 108, fsbl_len)                  # v2.3 image size field
    fsbl += image_bytes(0x70000000 + 1024, fsbl_len)
    (build_dir / "ne301_FSBL_signed.bin").write_bytes(fsbl)
    made["fsbl"] = build_dir / "ne301_FSBL_signed.bin"
    for name, kind, size, version in sizes:
        raw = build_dir / f"_{name}.bin"
        raw.write_bytes(image_bytes(0x10000000, size))
        out = build_dir / f"ne301_{kind}_v{version}_pkg.bin"
        pkg_type = {"app": "app", "model": "ai_model", "web": "web"}[name]
        name_arg = {"app": "ne301_App_signed", "model": "ne301_Model", "web": "ne301_Web"}[name]
        subprocess.run([sys.executable, str(packer), str(raw), "-o", str(out), "-t", pkg_type, "-n", name_arg,
                        "-v", version, "-d", "test", "-m", "0x3010", "--board-flash", "128"],
                       check=True, capture_output=True)
        raw.unlink()
        made[name] = out
    return made


def parse_layout(path):
    rows = []
    for line in path.read_text(encoding="ascii").split("\n"):
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        rows.append(dict(zip(("opt", "id", "name", "type", "ip", "offset", "binary"), cols)))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--obl-dir", help="directory with the OpenBootloader images (default: the ones shipped "
                                       "with this repository, as usb_flash.py does)")
    ap.add_argument("--obl-tests", help="OpenBootloader/Tests/usb_module (for the emulator run)")
    args = ap.parse_args()
    # not given: the script is run without --obl-dir too, on its default (the shipped images)
    obl_args = ["--obl-dir", args.obl_dir] if args.obl_dir else []
    obl_dir = Path(args.obl_dir) if args.obl_dir else SHIPPED_OBL_DIR
    obl_tests = (Path(args.obl_tests) if args.obl_tests
                 else Path(os.environ["OBL_TESTS"]) if os.environ.get("OBL_TESTS")
                 else OBL_PROJECT / "Tests" / "usb_module")

    mem_map = load_script("ota_bundle_packer").parse_mem_map(str(PROJECT_ROOT / "Custom" / "Common" / "Inc" / "mem_map.h"))
    B = lambda name: mem_map[f"{name}_BASE"]
    S = lambda name: mem_map[f"{name}_SIZE"]

    have_obl = (obl_dir / "ne301_OpenBootloader_signed.stm32").is_file()
    if not have_obl:
        print(f"NOTE: no OpenBootloader image in {obl_dir}: the directory must hold "
              "ne301_OpenBootloader_signed.stm32 and MX66UW1G45G_NE30X-OBL.bin (see Script/usb_flash/README.md)")
        return 2

    tmp = Path(tempfile.mkdtemp(prefix="ne301_usbflash_"))
    build = tmp / "build"
    build.mkdir()
    try:
        sizes = [("app", "App_signed", 300 * 1024 + 123, "4.3.2.1"),
                 ("model", "Model", 48 * 1024 + 7, "4.0.1.2"),
                 ("web", "Web", 20 * 1024 + 300, "1.5.1.0")]
        made = make_inputs(build, sizes)
        # the reference WiFi flash image, from the function the Makefile uses
        wifi = load_script("pack_to_hex").build_wifi_flash_image(PROJECT_ROOT)

        # ---------------------------------------------------------------- 1. the layout
        print("\n[1] layout built from valid packages")
        r = run_script("--layout-only", "--build-dir", str(build), *obl_args)
        check(r.returncode == 0, f"script succeeds (exit {r.returncode})" + ("" if r.returncode == 0 else f"\n{r.stderr}"))
        if r.returncode != 0:
            return 1
        out = build / "usb_flash"
        layout = out / "FlashLayout.tsv"
        rows = parse_layout(layout)
        check([x["id"] for x in rows] == ["0x1", "0x3", "0x4", "0x5", "0x6", "0x7", "0x8", "0x9"],
              f"partition ids in order: {[x['id'] for x in rows]}")
        check(all(x["type"] == "Binary" and x["opt"] == "P" and len(x) == 7 for x in rows), "7 columns, type Binary, option P")
        check([x["ip"] for x in rows[:2]] == ["none", "none"] and all(x["ip"] == "nor0" for x in rows[2:]),
              "ip: none for the boot loader lines, nor0 for the flash partitions")
        check(rows[0]["binary"] == "ne301_OpenBootloader_signed.stm32" and (out / rows[0]["binary"]).is_file(),
              "line 0x01 is the OpenBootloader image, present next to the layout")
        check((out / rows[0]["binary"]).read_bytes() == (obl_dir / "ne301_OpenBootloader_signed.stm32").read_bytes(),
              "the OpenBootloader image is the one of " + obl_dir.relative_to(PROJECT_ROOT).as_posix()
              if obl_dir.resolve().is_relative_to(PROJECT_ROOT.resolve()) else
              "the OpenBootloader image is the one of " + str(obl_dir))
        check(rows[1]["binary"] == "MX66UW1G45G_NE30X-OBL.bin" and (out / rows[1]["binary"]).is_file(),
              "line 0x03 is the external loader, present next to the layout")
        check((out / rows[1]["binary"]).read_bytes() == (obl_dir / rows[1]["binary"]).read_bytes(),
              "the external loader is the one of " + obl_dir.relative_to(PROJECT_ROOT).as_posix()
              if obl_dir.resolve().is_relative_to(PROJECT_ROOT.resolve()) else
              "the external loader is the one of " + str(obl_dir))
        check(len(layout.read_bytes()) <= 1024 - 256,
              f"layout text is {len(layout.read_bytes())} bytes: it fits in the single download packet of the device (768)")
        expect = {"0x4": "FSBL", "0x5": "OTA", "0x6": "APP1", "0x7": "AI_1", "0x8": "WEB", "0x9": "WIFI_FW"}
        for row in rows[2:]:
            part = expect[row["id"]]
            check(int(row["offset"], 16) == B(part) - 0x70000000,
                  f"line {row['id']} offset 0x{int(row['offset'], 16):07X} = {part}_BASE - 0x70000000")
            check(row["binary"] == os.path.basename(row["binary"]) and "/" not in row["binary"],
                  f"line {row['id']} binary is a file name next to the layout")
        check(re.fullmatch(r"0x0[0-9A-F]{6}", rows[2]["offset"]) is not None, "offsets are 7 digit hex, like the ST sample")
        # the binaries are what the make flash-* targets write
        check((out / rows[2]["binary"]).read_bytes() == (build / "ne301_FSBL_signed.bin").read_bytes(), "FSBL image unchanged")
        by_id = {x["id"]: x for x in rows}
        for pid, name in (("0x6", "app"), ("0x7", "model"), ("0x8", "web")):
            row = by_id[pid]
            check((out / row["binary"]).read_bytes() == made[name].read_bytes(),
                  f"{name} package unchanged: {row['binary']}")
        # WiFi: flash_header_t + .rps, NO OTA header
        wrow = by_id["0x9"]
        wimg = (out / wrow["binary"]).read_bytes()
        flags, total = struct.unpack_from("<II", wimg, 0)
        check(flags == 0x20060123 and total == len(wimg) - 32, f"WiFi image: valid_flags 0x{flags:08X}, fw_total_size {total} = length - 32")
        check(wimg[32:] == wifi["data"][32:], "WiFi image carries the .rps, no OTA header")
        # OTA info reset marker: first word is not SYS_MAGIC, the rest is erased state
        ota = (out / by_id["0x5"]["binary"]).read_bytes()
        check(len(ota) == 1024 and struct.unpack_from("<I", ota, 0)[0] != 0x5A5A5A5A, "OTA info marker is 1 KB and not SYS_MAGIC")
        check(ota[len(ota.rstrip(b"\xFF")):] == b"\xFF" * (1024 - len(ota.rstrip(b"\xFF"))), "OTA info marker: only the tag is programmed, the rest stays erased")
        # the real layout file is what STM32CubeProgrammer reads
        raw = layout.read_bytes()
        check(b"\r" not in raw and raw.startswith(b"#Opt\tId\tName\tType\tIP\tOffset\tBinary\n") and raw.endswith(b"\n"),
              "layout file: header comment line, TAB separated, LF line ends")

        # ---------------------------------------------------------------- 2. what must be refused
        print("\n[2] faulty inputs are refused")
        good = run_script("--layout-only", "--build-dir", str(build), *obl_args)
        assert good.returncode == 0

        def expect_refusal(what, mutate, restore, word):
            mutate()
            r = run_script("--layout-only", "--build-dir", str(build), *obl_args)
            restore()
            check(r.returncode != 0 and word in r.stderr, f"refused: {what}" + ("" if r.returncode != 0 and word in r.stderr
                                                                                   else f"\n       exit {r.returncode}, stderr: {r.stderr.strip()[-200:]}"))

        app = made["app"]
        big = build / "ne301_App_signed_v9.9.9.9_pkg.bin"
        packer = PROJECT_ROOT / "Script" / "ota_packer.py"

        def make_big():
            raw = build / "_big.bin"
            raw.write_bytes(b"\x11" * (S("APP1") + 4096))
            subprocess.run([sys.executable, str(packer), str(raw), "-o", str(big), "-t", "app", "-n", "x", "-v", "9.9.9.9",
                            "-d", "t", "-m", "0x3010", "--board-flash", "128"], check=True, capture_output=True)
            raw.unlink()
        expect_refusal("an image larger than its partition", make_big, lambda: big.unlink(), "larger than partition")

        def corrupt_app():
            data = bytearray(app.read_bytes())
            struct.pack_into("<I", data, 0x00, 0xDEADBEEF)                # OTA magic
            app.write_bytes(data)
        saved = app.read_bytes()
        expect_refusal("a package with a bad OTA header", corrupt_app, lambda: app.write_bytes(saved), "bad OTA magic")

        def remove_model():
            shutil.move(str(made["model"]), str(tmp / "model.bak"))
        expect_refusal("a missing image", remove_model, lambda: shutil.move(str(tmp / "model.bak"), str(made["model"])),
                       "missing model image")

        # the layout never mentions the NVS, and no image reaches it
        check(all(int(r_["offset"], 16) + os.path.getsize(out / r_["binary"]) <= B("NVS") - 0x70000000
                  for r_ in rows[2:] if r_["id"] == "0x4"), "FSBL (the partition before NVS) ends before the NVS")

        # --keep-ota-info drops the OTA line
        r = run_script("--layout-only", "--build-dir", str(build), *obl_args, "--keep-ota-info")
        rows2 = parse_layout(layout)
        check(r.returncode == 0 and [x["id"] for x in rows2] == ["0x1", "0x3", "0x4", "0x6", "0x7", "0x8", "0x9"],
              f"--keep-ota-info: ids {[x['id'] for x in rows2]}")
        run_script("--layout-only", "--build-dir", str(build), *obl_args)

        # ------------------------------------------------------------ 3. the device code programs it
        print("\n[3] the OpenBootloader USB module programs the layout built above (emulator)")
        tests = obl_tests / "test.sh"
        if not tests.is_file():
            print(f"  skipped: {tests} not found (--obl-tests, or $OBL_TESTS)")
        else:
            def device_run(variant, *extra):
                r = run_script("--layout-only", "--build-dir", str(build), *obl_args, *extra)
                if r.returncode != 0:
                    check(False, f"{variant}: the script failed: {r.stderr.strip()[-160:]}")
                    return
                d = subprocess.run(["bash", str(tests), "--layout", str(out)], cwd=str(obl_tests),
                                   capture_output=True, text=True, timeout=900, encoding="utf-8", errors="replace",
                                   # the emulator must be importable by the interpreter test.sh starts
                                   env=dict(os.environ, PYTHON=sys.executable))
                t11 = [ln for ln in d.stdout.split("\n") if ln.startswith("T11") or ln.startswith("  parsed")
                       or ln.startswith("  0x") or "lines programmed" in ln]
                ok = d.returncode == 0 and "T11 ok" in d.stdout and "0 failed check(s)" in d.stdout
                check(ok, f"{variant}: every line programmed at its address by the device code"
                      + ("" if ok else "\n       " + d.stdout[-700:].replace("\n", "\n       ")))
                for ln in t11:
                    print("       " + ln.strip())

            device_run("default layout")
            device_run("--keep-ota-info layout", "--keep-ota-info")

        # ------------------------------------------------------------ 4. the --zip package
        print("\n[4] the --zip package (what a release carries)")
        zpath = tmp / "ne301_USB_flash_v4.3.2_test.zip"
        r = run_script("--layout-only", "--build-dir", str(build), *obl_args, "--zip", str(zpath))
        check(r.returncode == 0, f"--zip succeeds (exit {r.returncode})"
              + ("" if r.returncode == 0 else f"\n{r.stderr}"))
        if r.returncode == 0:
            with zipfile.ZipFile(zpath) as zf:
                names = zf.namelist()
                roots = sorted({n.split("/")[0] for n in names})
                check(len(roots) == 1, f"one root folder in the archive: {roots}")
                if len(roots) == 1:
                    root = roots[0]
                    flat = {n.split("/", 1)[1] for n in names}
                    expect = {r_["binary"] for r_ in rows} | {"FlashLayout.tsv", "README.txt", "flash.bat", "flash.sh"}
                    check(flat == expect,
                          "exactly the layout files and its binaries packed"
                          + ("" if flat == expect else
                             f"\n       extra: {sorted(flat - expect)}\n       missing: {sorted(expect - flat)}"))
                    check(zf.read(root + "/FlashLayout.tsv") == layout.read_bytes(),
                          "the packed layout is the one built above")
                    readme = zf.read(root + "/README.txt").decode("utf-8")
                    check("BOOT0" in readme and "dip" not in readme.lower(),
                          "the README speaks of BOOT0, not of dip switches")
                    bat = zf.read(root + "/flash.bat").decode("ascii")
                    check("FlashLayout.tsv" in bat and "port=USB1" in bat,
                          "flash.bat runs STM32CubeProgrammer on the layout")

        # ------------------------------------------------------------ 5. the sensor extension board variant
        print("\n[5] the --sensor-ext variant")
        se_pkg = build / "ne301_App_signed_v4.3.2.1_SensorExt_pkg.bin"
        shutil.copyfile(made["app"], se_pkg)       # the CI builds it via pkg-app: same package format
        r = run_script("--layout-only", "--build-dir", str(build), *obl_args, "--sensor-ext")
        check(r.returncode == 0, f"--sensor-ext succeeds (exit {r.returncode})"
              + ("" if r.returncode == 0 else f"\n{r.stderr}"))
        if r.returncode == 0:
            se_rows = parse_layout(layout)
            se_app = [x for x in se_rows if x["id"] == "0x6"][0]["binary"]
            check(se_app == se_pkg.name, f"the App line takes the SensorExt package: {se_app}")
            others = [x["binary"] for x in se_rows if x["id"] != "0x6"]
            check(all("SensorExt" not in b for b in others), "the other lines keep the standard packages")
        # the default layout never takes the SensorExt package
        r = run_script("--layout-only", "--build-dir", str(build), *obl_args)
        std_app = [x for x in parse_layout(layout) if x["id"] == "0x6"][0]["binary"]
        check(r.returncode == 0 and std_app == made["app"].name,
              f"the default layout still takes the standard App: {std_app}")
        # the SensorExt package zip, its README saying the variant
        zpath2 = tmp / "ne301_USB_flash_SensorExt_test.zip"
        r = run_script("--layout-only", "--build-dir", str(build), *obl_args, "--sensor-ext", "--zip", str(zpath2))
        ok = r.returncode == 0 and zpath2.is_file()
        if ok:
            with zipfile.ZipFile(zpath2) as zf:
                names = zf.namelist()
                readme = [zf.read(n) for n in names if n.endswith("README.txt")][0].decode("utf-8")
            ok = ("sensor extension board" in readme) and any("SensorExt" in n for n in names)
        check(ok, "the SensorExt zip carries the SensorExt App and its README says so")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print(f"\n{passed[0]} passed, {failed[0]} failed")
    return 0 if failed[0] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
