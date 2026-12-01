#ifndef BOOT_OTA_H
#define BOOT_OTA_H

#include "bootloader.h"

/* 读取 APP 的跨复位请求并初始化 UART1 和毫秒计时。成功返回 1，时钟切换超时返回 0。 */
int BootOta_Init(void);
/* APP 有效时，监听超时后返回给启动流程。APP 无效时，持续等待重刷。 */
void BootOta_Listen(int app_valid);

/* Factory support: commit a valid APP that was programmed without S26 metadata. */
BootStatus BootOta_FactoryCommit(const volatile uint32_t *vectors);

#endif
