# ENS1 Bootloader

`test.uvprojx` contains the **Bootloader** target for Keil MDK and ARMCC5.
`bootloader_p0.sct` places the vectors and Flash load region at
`0x10000000`, with a 4 KiB budget (S0–3). The APP is built separately in
`ENS001-OTA_NEXT` at `0x10001000`, with a 22 KiB budget (S4–25).

Build outputs are `Objects/bootloader_p0.axf`, `Objects/bootloader_p0.hex`,
`Bin/bootloader_p0.bin` and `Listings/bootloader_p0.map`.

Bootloader checks the 64-byte committed metadata record at `0x10006800`,
the APP's Flash CRC32 and its initial vectors. On success it copies the
APP vector table to the first 256-byte SRAM reservation, switches ENS1
SRAM REMAP, and transfers to the APP reset handler. Use the matching APP
build, which reserves that memory and enables interrupts after initialization.

Generate the SWD command files with `ENS001-OTA_NEXT/tools/New-P0FlashScript.ps1`
using `-Partition Bootloader`, `-Partition App` and `-Partition AppMetadata`.
Use the same APP BIN for the last two and program the metadata sector after APP.
The Keil algorithm under `flm/` is a separate tool.

If the loader remains active, inspect `g_bootloader_status` in Watch.
The enum values are in `common/bootloader/bootloader.h`.

## UART recovery

UART1 uses GPIO12 RX and GPIO13 TX, 9600 baud, 8N1 by default.
The valid-APP boot window is 250 ms. A received 0xFE holds the loader
for up to 6 seconds before START. An invalid APP stays in recovery.
After a valid START, a failed or interrupted transfer requires the full
APP BIN again from START.

From the ENS001-OTA_NEXT workspace, use:

    .\tools\Invoke-Ens1UartOta.ps1 -Port COM3

Replace COM3 with the USB serial port. With the APP running, 0xFE makes
it reset into Bootloader, which keeps the APP UART rate for the session.
A valid START sent directly is also carried across reset.
Use the default 9600 baud for a blank or invalid APP. If the firmware was
built with a different UART rate, pass that rate with `-Baud`.
Supply only the APP BIN linked at 0x10001000. The loader writes the
corresponding S26 metadata
after checking the APP from Flash. The host retries the existing 256-byte
protocol frames; the loader holds the final ACK briefly for retry before
reset. APP business UART settings are configured separately.
