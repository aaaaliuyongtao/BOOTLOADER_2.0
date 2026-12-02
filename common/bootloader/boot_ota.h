#ifndef BOOT_OTA_H
#define BOOT_OTA_H

#include "bootloader.h"

/* Leave the cold-boot SWD window, then select the board's external clock. */
int BootClock_Init(void);
/* Consume the retained OTA request and initialize UART1 and SysTick. */
void BootOta_Init(void);
/* A valid App bounds the listener window. An invalid App waits for recovery. */
void BootOta_Listen(int app_valid);
/* Clear the OTA boot mark before a normal hand-off to the App. */
void BootOta_PrepareJump(void);

/* Factory support: commit a valid APP that was programmed without S26 metadata. */
BootStatus BootOta_FactoryCommit(const volatile uint32_t *vectors);

#endif
