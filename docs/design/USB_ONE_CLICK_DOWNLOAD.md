# USB One-Click Download of the N6 Firmware

Program every STM32N6 firmware of the NE301 in **one STM32CubeProgrammer run over USB**,
without ST-LINK: factory programming and recovery of a device that no longer starts.

```bash
make usb-flash          # build + sign + package everything, then download over USB
```

> **Status**: verified on a board: the complete download runs in one STM32CubeProgrammer
> session (9 MB in ~76 s) and the board starts on the new firmware. The device code is
> verified in an emulator as well, on the complete layout built from the real `build/`
> (see [Verification](#verification)); what is left to try on a board is in the
> [checklist](#first-run-on-a-board).

## How it works

The STM32N6 has no internal flash, so the boot ROM's own DFU cannot write the firmware:
it only downloads to RAM. With BOOT0 on at power-up the boot ROM exposes a USB DFU
interface, and STM32CubeProgrammer then runs a *flash layout* (a TSV file) in a single
session:

```
PC ──USB──> STM32N6 boot ROM (USB DFU, 0483:DF11)
              │  1. downloads the OpenBootloader to RAM, starts it
              ▼
            OpenBootloader (in RAM, USB DFU)
              │  2. downloads the external memory loader (MX66UW1G45G) to RAM
              │  3. programs every partition of the layout into the NOR flash
              ▼
            NOR flash:  FSBL | OTA info | APP | model | web | WiFi
```

The ST OpenBootloader programs **one** external memory partition per session. The
OpenBootloader used here is the ST project of the STM32Cube_FW_N6 package, modified to
program every line of a layout (see [The OpenBootloader](#the-openbootloader)).

### The layout

`Script/usb_flash.py` builds `build/usb_flash/FlashLayout.tsv` and puts every binary it
refers to next to it. Partition ids are the alternate settings of the USB DFU interface
that STM32CubeProgrammer selects by the `/0x<id>/` of their string.

| Id   | Partition       | Content                                        | Address       |
|------|-----------------|------------------------------------------------|---------------|
| 0x01 | boot loader     | `ne301_OpenBootloader_signed.stm32` (to RAM)   | —             |
| 0x03 | loader          | `MX66UW1G45G_NE30X-OBL.bin` (to RAM)         | —             |
| 0x04 | FSBL            | `ne301_FSBL_signed.bin`                        | `0x70000000`  |
| 0x05 | OTA info        | reset marker (see below)                       | `0x70090000`  |
| 0x06 | APP, slot A     | `ne301_App_signed_v*_pkg.bin`                  | `0x70100000`  |
| 0x07 | model, slot A   | `ne301_Model_v*_pkg.bin`                       | `0x70900000`  |
| 0x08 | web UI          | `ne301_Web_v*_pkg.bin`                         | `0x71900000`  |
| 0x09 | WiFi firmware   | `flash_header_t` + `.rps` (no OTA header)      | `0x71A00000`  |

What goes into each partition is what the corresponding `make flash-<name>` writes. The
addresses are read from `Custom/Common/Inc/mem_map.h` (through
`ota_bundle_packer.parse_mem_map`), never typed in the script.

Only the firmware is transferred, partition by partition (no padding between them).

### The NVS partition is never written

`NVS` (`0x70080000`) holds the per-device factory data: serial number, MAC address,
manufacturing date (`NVS_FACTORY`). The external loader erases whole 64 KB sectors and
the partition is exactly one sector, so writing anything into it would destroy that data.
The script refuses a layout that programs or overlaps the partition.

### The OTA info is reset

The FSBL starts the slot recorded in the OTA info (`0x70090000`). After a download the
slot just written (A) must be the one started, whatever the device recorded before.
The FSBL rebuilds the OTA info, all slots on A, when its first word is not `SYS_MAGIC`:
line 0x05 writes a 1 KB marker there that begins with anything but `SYS_MAGIC`
(the tag `NE301-USB-FLASH: OTA INFO RESET`, the rest left erased). This is what
`make flash` does with its final `erase-ota`.

The marker is written in the 64 KB sector `0x70090000-0x7009FFFF`, which also holds the
saved clock profile (`SWAP`): the device starts with its default clock profile, as after
`make flash`.

`--keep-ota-info` leaves the OTA info untouched: faster, but a device whose OTA info
points to slot B then starts the old App of slot B.

## Usage

```
make usb-flash             # everything: build, sign, package, download
make usb-flash-layout      # only build build/usb_flash/ (to program it from the
                           # STM32CubeProgrammer GUI: Open File > FlashLayout.tsv > Download)
Script/maker.sh flash-usb [options]
python Script/usb_flash.py [options]
```

```
--obl-dir <dir>        where the OpenBootloader images are (default: $OBL_DIR, else
                       Script/usb_flash of this repository)
--keep-ota-info         do not reset the OTA info
--board-flash 64|128   NOR size of the board for the partition table (default 128)
--port <name>          STM32CubeProgrammer port (default USB1)
--layout-only          build the layout, do not program
--sensor-ext           use the sensor extension board App (*_SensorExt_pkg.bin):
                       the same layout, only the App package differs
--zip <file>           pack the layout with a README and the flash scripts into a
                       zip file (implies --layout-only): the release package
--align                pass -align to STM32CubeProgrammer (2.21 and later, untested)
--programmer <path>    STM32_Programmer_CLI, if not on the PATH
```

`USB_FLASH_ARGS` adds options to the make targets: `make usb-flash USB_FLASH_ARGS=--keep-ota-info`.

### The release package

The firmware workflow (`.github/workflows/main.yml`) packs the layout, its binaries,
a README and the `flash.bat` / `flash.sh` that call STM32CubeProgrammer into
`ne301_USB_flash_<version>.zip`, and its sensor extension board variant
(`--sensor-ext`: the SensorExt App, everything else the same) into
`ne301_USB_flash_SensorExt_<version>.zip`: build artifacts, and attachments of
every release. They are for a machine that has neither this repository nor a
toolchain: extract, start the board with BOOT0 on, run the script, set BOOT0
back.

### Procedure

1. `make usb-flash`. It builds, signs and packages the firmware, the script builds the
   layout, checks it, then starts STM32CubeProgrammer.
2. The board must have been started with **BOOT0 ON** and be connected over USB
   (it shows as `DFU in HS Mode @Device ID /0x486`); connect it before, or at the
   `The board must be started with BOOT0 ON` message.
3. When the download is complete: set the **BOOT0** switch back, power the board off and on.

Nothing of the STM32Cube package is needed: the OpenBootloader images are in
`Script/usb_flash` (see its README to rebuild and update them).

The download is verified by the device: every packet written to the flash is read back
and compared by the external loader, and a mismatch stops the download with an error
(the ST OpenBootloader discarded that error).

## The OpenBootloader

The images the download uses are in `Script/usb_flash` of this repository:
`ne301_OpenBootloader_signed.stm32` and the ST external loader. They are built from
https://github.com/wicevi/ne30x-openbootloader (the ST project of the
STM32Cube_FW_N6 package, modified; the original is the first commit; a local clone
lives at `<Cube repository>/STM32Cube_FW_N6_V1.3.0/Projects/STM32N6570-DK/Applications/OpenBootloader`).

```
make                    # build/ne301_OpenBootloader.bin and ne301_OpenBootloader_signed.stm32
Tests/usb_module/test.sh   # host-side tests (arm-none-eabi-gcc, Python + unicorn)
```

Changes to the ST original:

- **USB transport** (`Modules/USB/openbl_usb_cmd.c`): every line of a flash layout is
  programmed, each at the offset of its own line; erase tracking per line (in the ST
  original a line at a lower address than the previous one is not erased); every 64 KB
  sector is erased for its own, aligned range; several downloads without a reset; the
  data must arrive on the alternate setting of the announced partition; init, write and
  verify failures are reported to the host.
- **Flash layout parser** (`Util/openbl_util.c`): the line counter is no longer static;
  comment lines are skipped (one not at the very first character made the parser loop
  forever); CR, empty lines, a last line without line end and more than six columns are
  handled; an empty layout, a malformed line and a line with a missing column are
  errors; a rejected layout leaves nothing usable behind.
- **DFU class** (`STM32_USB_Device_Library/Class/DFU`): the alternate settings come from
  a table, `usbd_dfu_alt_conf.h` (12 user partitions, ids `0x04`..`0x0F`); a failed write
  puts the device in the DFU error state.
- The CubeIDE, IAR and Keil projects build on the copy of the middleware inside the
  project, the one the Makefile builds.

The OpenBootloader runs from RAM and is never stored on the board: the product firmware
(FSBL, App) is not modified by this feature.

### Constraints of a layout

- At most 15 lines, each partition id used once, user partition ids in `0x04`..`0x0F`.
- The text is at most 768 bytes: STM32CubeProgrammer hands it over in one 1024 byte
  download packet, behind the 256 bytes reserved for a signature (the script checks).
- The first line (id `0x01`) is the boot loader image: the boot ROM loads it, the
  OpenBootloader does not program it.
- Lines with the ip `none` go to RAM (the loader), `nor0` to the external memory.
- An offset that does not stay inside the 128 MB NOR is refused.

## Verification

The device code is executed in a CPU emulator (Unicorn) against a model of the NOR
flash, driven the way STM32CubeProgrammer drives the device. The host side of the tests
takes the lines as the device announces them, and the same test run against the untouched
ST sources passes: what the tests expect is what the ST OpenBootloader does.

```bash
Tests/usb_module/test.sh               # in the OpenBootloader project
python Script/test_usb_flash.py        # in the NE301 project: the host tool
```

The sources under test are the real ones, compiled for a Cortex-M33 (the emulator has no
M55 model; the code is plain integer C). Not covered: the USB peripheral driver, the
boot ROM, the external loader (a precompiled ST binary), STM32CubeProgrammer itself, the
real NOR timings.

`test_usb_flash.py` builds packages with the project's own `ota_packer.py`, runs the
script on them and checks: the layout (ids, offsets against `mem_map.h`, image formats),
that faulty inputs are refused (image too large for its partition, bad OTA header,
missing image), and — end to end — that the device code programs the generated layout:
every `nor0` line of what the script built is found, byte for byte, at its address.
The same run on the layout `make usb-flash-layout` builds from the real `build/` (6
partitions, 9.4 MB, 148 sectors) programs every image at its address:

```
Tests/usb_module/test.sh --layout <NE301>/build/usb_flash    # in the OpenBootloader project
```

### First run on a board

- [x] The boot ROM enumerates as `0483:DF11` with BOOT0 on.
- [x] STM32CubeProgrammer loads `ne301_OpenBootloader_signed.stm32` and the boot ROM
      starts it: it enumerates as `STM32OpenBootloader DFU` (signed with `-t fsbl`,
      binary type field `0x10`).
- [x] The flash layout is downloaded (`Flashlayout Programming ... 100%`).
- [x] STM32CubeProgrammer 2.19.0 — the supported version; other versions untested.
- [x] The precompiled external loader (shipped as `MX66UW1G45G_NE30X-OBL.bin`, built for
      the N6570-DK board: same NOR wiring) initialises the NOR of the NE301.
- [x] Download of the complete layout, then start on the new firmware with the BOOT0
      switch back: the versions of App, web UI, model and WiFi firmware checked on the
      device.
- [ ] Power loss during the download: the board is still in USB boot mode, run again.
- [ ] A device whose OTA info points to slot B starts on slot A after the download.
- [ ] The NVS content (serial number, MAC address) is unchanged after a download.
