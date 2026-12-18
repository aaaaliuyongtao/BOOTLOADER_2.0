# ENS1 Bootloader

`test.uvprojx` contains the **Bootloader** target for Keil MDK and ARMCC5.
`bootloader_p0.sct` places the vectors and Flash load region at
`0x10000000`, with a 4 KiB budget (S0–3). The APP is built separately in
`ENS001_OTA_2.0` at `0x10001000`, with a 22 KiB budget (S4–25).

Build outputs are `Objects/bootloader_p0.axf`, `Objects/bootloader_p0.hex`,
`Bin/bootloader_p0.bin` and `Listings/bootloader_p0.map`.

## S26 metadata and commissioning

S26 contains 16 records of 64 bytes at 0x10006800 through 0x10006BC0.
The loader selects the newest CRC-valid sequence (modulo 2^32), including
START. Only a committed record with matching image CRC and valid vectors
allows handoff. For a nonblank target, the loader first sets only the
target 64 bytes to FF in RAM and writes the entire 1 KiB snapshot. After
verification it writes the snapshot with the new record. An already blank
target skips the first write. Both phases verify the entire sector again
after 20 ms. A delayed mismatch retries the same snapshot once. Inspect
g_mtp_diagnostic before reset or APP handoff. Logical rotation does not
guarantee less wear. The J-Link writer remains a separate direct-write path.

For factory programming, verify the APP binary against the board and leave
all 1024 bytes of S26 at FF. First boot checks vectors and records the full
22 KiB CRC with version zero in slot 0. This establishes a baseline and
cannot detect an incomplete factory image with valid vectors. An accidental
all-FF sector is indistinguishable from a new unit. Nonblank S26 with no
valid record stays in recovery. Do not clear S26 to recover a partial APP.

Use the matching APP and Bootloader. In the APP project, tools/M0_OTA_Tool.py
status lists the ring. flash-app appends START, verifies APP, then commits.
write-s26 compares the selected BIN with the board before appending VALID.
Offline test with Unicorn installed: python tools/check_s26.py after building
both Keil targets with their map files in adjacent project directories.
Use --snapshot with the original 1024-byte seq 62 dump to replay the
slot 14 failure. Otherwise the test synthesizes the damaged record.
At 0x10006BBC expect 0x21C66001, then 0xFFFFFFFF, then 0xA9C66081
only for the same seq 63 START, version 1.0.4 and B image CRC 0xFB5009D1.

## Bench checks

- On a verified factory board, reboot twice and check slot 0 sequence 1.
  Run 20 successful OTA rounds alternating two distinct images. Verify each
  reboot, version and CRC. Check slot 0 sequence 17 and 33 after rounds 8
  and 16, and slot 8 sequence 41 after round 20 (no extra START sessions).
- On a test unit, interrupt power during factory init, START, APP and FINISH.
  Read S26 and verify the actual APP against the known BIN before accepting
  handoff. START or invalid image requires retransmission from START.
- For a bench-only build define MTP_TRACE_S26 in Keil and rebuild. Watch
  g_s26_polls[0..255] after a successful S26 write before the next write.
  Index 15 corresponds to 0x1000683C. Compare counts for changed and
  unchanged words against the previous snapshot over multiple writes.
  Zero means timeout on the failing word, later entries may be stale.
  DONE poll counts cannot establish bit-level pulse suppression or endurance.
  Remove the define and rebuild for production.

If the loader remains active, inspect `g_bootloader_status` in Watch.
The enum values are in `common/bootloader/bootloader.h`.

## UART recovery

UART1 uses GPIO12 RX and GPIO13 TX, 115200 baud, 8N1 by default.
The valid-APP boot window is 250 ms. A received 0xFE holds the loader
for up to 6 seconds before START. An invalid APP stays in recovery.
After a valid START, a failed or interrupted transfer requires the full
APP BIN again from START.

Supply the APP BIN linked at 0x10001000. START persists the pending state
before accepting DATA. FINISH commits only after verifying the APP from MTP.
Duplicate START before DATA and FINISH in the ACK window reuse the record.
