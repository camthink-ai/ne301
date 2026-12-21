# USB OpenBootloader for the NE301

The two images `make usb-flash` (see [usb_flash.py](../usb_flash.py))
hands to STM32CubeProgrammer. They are kept here so that a download needs nothing but
this repository and STM32CubeProgrammer.

| File                                      | Role                                                              |
|-------------------------------------------|-------------------------------------------------------------------|
| `ne301_OpenBootloader_signed.stm32`       | The OpenBootloader, loaded by the STM32N6 boot ROM into RAM and started (signed FSBL, header v2.3) |
| `MX66UW1G45G_NE30X-OBL.bin`            | The external memory loader, the OpenBootloader hands it the NOR flash to program (the ST `MX66UW1G45G_STM32N6570-DK-OBL.bin`, unmodified, renamed for the NE30X: the N6570-DK and the NE30X wire the same NOR) |

Neither is ever stored on the board: both run from RAM while a download is in progress.

The OpenBootloader here is **not** the ST original: the ST one programs a single
external memory partition per session, this one every partition of a flash layout. Its
sources are the ST project of the STM32Cube_FW_N6 package, modified and put under git:
https://github.com/wicevi/ne30x-openbootloader (the first commit is the untouched ST project). A local clone of it, where
`make` below runs:

```
<STM32Cube repository>/STM32Cube_FW_N6_V1.3.0/Projects/STM32N6570-DK/Applications/OpenBootloader
```

(`STM32_SigningTool_CLI` signs the image; no key: `-nk`.)

## Rebuilding and updating these files

```
make                        # in the OpenBootloader project: build/ne301_OpenBootloader_signed.stm32
Tests/usb_module/test.sh    # its host-side tests (arm-none-eabi-gcc, Python + unicorn)
```

then copy the result here (the loader changes only with the STM32Cube package):

```
cp <OpenBootloader project>/build/ne301_OpenBootloader_signed.stm32  Script/usb_flash/
cp <OpenBootloader project>/Binaries/NOR_Binary/MX66UW1G45G_STM32N6570-DK-OBL.bin  Script/usb_flash/MX66UW1G45G_NE30X-OBL.bin
```

To try a freshly built OpenBootloader without updating this directory, point the script
at its build directory: `python Script/usb_flash.py --obl-dir <OpenBootloader project>/build`
(the loader is then taken from the project, under the name it ships it).

## Checksums (SHA-256)

```
42b6ce980f9095cd7e4f4e82bb3d4db130f7325cbdc678917322ff7ebb9e044c  ne301_OpenBootloader.bin        (the payload, see below)
98563bde70f56ca08999d9a0fd11027870f7e981b6e13b8d11acab98e2d81ac2  MX66UW1G45G_NE30X-OBL.bin
```

The `.stm32` is a 1 KB header plus the `.bin`: two builds of the same sources give the
same `.bin`, but the signature the tool puts in the header changes at every signing. So
the file to check is the payload, the `.stm32` without its first 1024 bytes.

## License

Both files contain STMicroelectronics software, licensed under the BSD 3-Clause license
of the STM32Cube_FW_N6 package (`License.md` of the package). The OpenBootloader sources
carry the same license in every file.
