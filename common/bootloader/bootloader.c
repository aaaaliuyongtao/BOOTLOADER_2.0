/*
 * Copyright (C), 2023, NANOCHAP
 * ENS1 Bootloader 在跳转前校验 MTP 中已提交的 APP 镜像。
 */

#include <stddef.h>
#include "bootloader.h"
#include "CMSDK_CM0.h"
#include "boot_ota.h"

#define ENS1_REMAP_SRAM (3u << CMSDK_SYSCON_REMAP_Pos) /* ENS1A3: only 11b maps SRAM; 10b does not */

/* 编译期确认记录布局，确保与烧录工具生成的元数据格式一致。 */
typedef char BootMetadataSizeCheck[(sizeof(BootMetadata) == 64u &&
    offsetof(BootMetadata, record_crc32) == 60u) ? 1 : -1];

volatile uint32_t g_bootloader_ready;
volatile BootStatus g_bootloader_status;

/* 逐字节计算 CRC32，可用于直接读取 MTP 中的镜像或元数据。 */
uint32_t Boot_Crc32(const volatile uint8_t *bytes, uint32_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t bit;

    while (size-- != 0u) {
        crc ^= *bytes++;
        for (bit = 0u; bit < 8u; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }

    return crc ^ 0xFFFFFFFFu;
}

static int is_app_handler(uint32_t handler, uint32_t image_end)
{
    /* 向量的最低位是 Thumb 标志，去掉该位后再检查入口地址。 */
    uint32_t address = handler & ~1u;
    return (handler & 1u) != 0u &&
           address >= BOOT_APP_START_ADDR + BOOT_APP_VECTOR_SIZE &&
           address <= image_end - sizeof(uint16_t);
}

int Boot_ImageSizeValid(uint32_t size)
{
    return size >= BOOT_APP_VECTOR_SIZE + sizeof(uint16_t) && size <= BOOT_APP_MAX_SIZE;
}

int Boot_AppVectorsValid(const volatile uint32_t *vectors, uint32_t size)
{
    uint32_t msp = vectors[0];
    uint32_t image_end = BOOT_APP_START_ADDR + size;
    uint32_t index;

    /* 初始 MSP 必须 8 字节对齐，并给异常入栈留出至少 32 字节。 */
    if ((msp & 7u) != 0u || msp < BOOT_APP_RAM_START + 32u || msp > BOOT_APP_RAM_END) {
        return 0;
    }
    /* Reset、NMI 和 HardFault 必须有合法入口，其余为零的向量可留空。 */
    for (index = 1u; index < BOOT_APP_VECTOR_SIZE / sizeof(uint32_t); ++index) {
        uint32_t handler = vectors[index];
        if ((index <= 3u || handler != 0u) && !is_app_handler(handler, image_end)) {
            return 0;
        }
    }
    return 1;
}

BootStatus Boot_CheckImage(uint32_t size, uint32_t crc)
{
    const volatile uint32_t *vectors = (const volatile uint32_t *)BOOT_APP_START_ADDR;
    if (!Boot_ImageSizeValid(size)) {
        return BOOT_STATUS_INVALID_LENGTH;
    }
    if (Boot_Crc32((const volatile uint8_t *)vectors, size) != crc) {
        return BOOT_STATUS_IMAGE_CRC_MISMATCH;
    }
    return Boot_AppVectorsValid(vectors, size) ? BOOT_STATUS_HANDOFF : BOOT_STATUS_INVALID_VECTOR;
}

/* START and FINISH share one serial number space, including UINT32 wrap. */
const volatile BootMetadata *Boot_Latest(void)
{
    const volatile BootMetadata *p = (const volatile BootMetadata *)BOOT_META_ADDR;
    const volatile BootMetadata *best = NULL;
    unsigned i;
    for (i = 0; i < BOOT_META_COUNT; ++i, ++p) {
        if (p->magic == BOOT_META_MAGIC && p->state <= BOOT_META_VALID &&
            Boot_ImageSizeValid(p->image_size) &&
            Boot_Crc32((const volatile uint8_t *)p, offsetof(BootMetadata, record_crc32)) == p->record_crc32 &&
            (!best || (int32_t)(p->sequence - best->sequence) > 0)) {
            best = p;
        }
    }
    return best;
}

static BootStatus check_app(const volatile uint32_t *vectors)
{
    const volatile BootMetadata *m = Boot_Latest();
    if (m && m->state == BOOT_META_VALID) {
        return Boot_CheckImage(m->image_size, m->image_crc32);
    }
    return m ? BOOT_STATUS_INVALID_METADATA : BootOta_FactoryCommit(vectors);
}

/* ARMCC5 将参数放在 r0/r1。切换 MSP 后直接跳到 APP 的 Reset_Handler。 */
__asm static void branch_to_app(uint32_t msp, uint32_t reset_handler)
{
    MSR MSP, r0
    BX r1
}

static void jump_to_app(const volatile uint32_t *vectors)
{
    volatile uint32_t *ram_vectors = (volatile uint32_t *)BOOT_VECTOR_RAM_ADDR;
    uint32_t msp = vectors[0];
    uint32_t reset_handler = vectors[1];
    uint32_t index;

    /* 清除 Bootloader 的定时器和中断状态，由 APP 初始化完成后再开中断。 */
    __disable_irq();
    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL = 0u;
    NVIC->ICER[0] = 0xFFFFFFFFu;
    NVIC->ICPR[0] = 0xFFFFFFFFu;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;

    /* 把 APP 向量表复制到 SRAM，再将 CPU 的零地址向量区映射到 SRAM。 */
    for (index = 0u; index < BOOT_APP_VECTOR_SIZE / sizeof(uint32_t); ++index) {
        ram_vectors[index] = vectors[index];
    }

    __DSB();
    CMSDK_SYSCON->SYS_CFG = (CMSDK_SYSCON->SYS_CFG & ~CMSDK_SYSCON_REMAP_Msk) |
                          ENS1_REMAP_SRAM;
    __DSB();
    __ISB();
    if ((CMSDK_SYSCON->SYS_CFG & CMSDK_SYSCON_REMAP_Msk) != ENS1_REMAP_SRAM) {
        g_bootloader_status = BOOT_STATUS_REMAP_FAILED;
        return;
    }

    branch_to_app(msp, reset_handler);
}

int main(void)
{
    const volatile uint32_t *vectors = (const volatile uint32_t *)BOOT_APP_START_ADDR;

    if (!BootClock_Init()) {
        g_bootloader_status = BOOT_STATUS_CLOCK_FAILED;
        for (;;) {
            __NOP();
        }
    }

    /* BootOta_Init() 已提前到 BootClock_Init() 里（HSI 切换之后）。 */

    g_bootloader_ready = 0x424F4F54u;
    g_bootloader_status = check_app(vectors);
    BootOta_Listen(g_bootloader_status == BOOT_STATUS_HANDOFF);
    /* 只有监听结束后状态仍允许跳转，才进入 APP 的复位入口。 */
    if (g_bootloader_status == BOOT_STATUS_HANDOFF) {
        BootOta_PrepareJump();
        jump_to_app(vectors);
        /* 跳转函数返回表示重映射失败，重新进入 UART 恢复监听。 */
        BootOta_Init();
        BootOta_Listen(0);
    }

    for (;;) {
        __NOP();
    }
}
