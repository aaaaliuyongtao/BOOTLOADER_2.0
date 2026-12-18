/*
 * Copyright (C), 2023, NANOCHAP
 * ENS1 MTP sector operations for the Bootloader.
 */

#include <stddef.h>
#include "bootloader.h"
#include "ENS1_MTP.h"
#include "CMSDK_CM0.h"

#define MTP_RAMFUNC __attribute__((section(".ramfunc")))
#define MTP_MODE_WRITE   2u
#define MTP_MODE_READ    3u
#define MTP_MODE_MASK    3u
#define MTP_STATUS_DONE  0x02u
#define MTP_UNLOCK_KEY   0x5A5A5A5Au

/* Poll budgets, to be timed with the selected system clock on the bench.
   MTP 按 64 字节页批量编程，低电量下单页编程时间可能超过 20 ms，
   预算按 ~250 ms 给足，避免把"慢"当成"卡死"。 */
#define MTP_WORD_POLL_LIMIT    1000000u

/* 临界写入：单元刚写完时可能读对、稍后才回弹成 1。
   整扇区写完先稳定 ~2 ms 再回读校验；
   校验失败时整扇区重写一次（写模式可以把位写回 1）。 */
#define MTP_SECTOR_SETTLE_LOOPS 16000u
#define MTP_WRITE_ATTEMPTS      2u

volatile MtpDiagnostic g_mtp_diagnostic;

static MTP_RAMFUNC void mtp_settle(uint32_t loops)
{
    volatile uint32_t i;
    for (i = 0u; i < loops; ++i) {
        __NOP();
    }
}

/* 供上层做“写完等一会儿再自检”用。 */
MTP_RAMFUNC void mtp_settle_ms(uint32_t ms)
{
    while (ms-- != 0u) {
        mtp_settle(8000u); /* ~1 ms @32 MHz */
    }
}

typedef char MtpPartitionCheck[
    (BOOT_APP_START_ADDR + BOOT_APP_MAX_SIZE == BOOT_META_ADDR &&
     BOOT_META_SIZE == MTP_SECTOR_SIZE &&
     BOOT_META_ADDR + BOOT_META_SIZE == BOOT_CALIB_ADDR &&
     ((BOOT_APP_START_ADDR | BOOT_META_ADDR | BOOT_CALIB_ADDR) &
      (MTP_SECTOR_SIZE - 1u)) == 0u) ? 1 : -1];

static MTP_RAMFUNC int is_app_sector(uint32_t address)
{
    return (address & (MTP_SECTOR_SIZE - 1u)) == 0u &&
           address >= BOOT_APP_START_ADDR &&
           address <= BOOT_META_ADDR - MTP_SECTOR_SIZE;
}

static MTP_RAMFUNC int is_sector_buffer(const uint8_t *data, uint32_t size)
{
    uintptr_t address = (uintptr_t)data;

    return size == MTP_SECTOR_SIZE &&
           address >= BOOT_APP_RAM_START &&
           address <= BOOT_APP_RAM_END - MTP_SECTOR_SIZE;
}

static MTP_RAMFUNC uint32_t sector_word(const volatile uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

/* Optional bench build: poll counts per word of the last S26 attempt.
   Counts measure DONE latency, not programming pulses or endurance. */
#ifdef MTP_TRACE_S26
volatile uint32_t g_s26_polls[MTP_SECTOR_SIZE / 4u];
#endif
static MTP_RAMFUNC uint32_t mtp_wait_done(uint32_t limit)
{
    while (limit-- != 0u) {
        if ((CMSDK_MTPREG->MTP_SR & MTP_STATUS_DONE) != 0u) {
#ifdef MTP_TRACE_S26
            return MTP_WORD_POLL_LIMIT - limit;
#else
            return 1;
#endif
        }
    }
    return 0;
}

static MTP_RAMFUNC void mtp_restore_read_mode(void)
{
    CMSDK_MTPREG->MTP_CLR = 0xFFFFFFFFu;
    CMSDK_MTPREG->MTP_CR = MTP_MODE_READ;
    __DSB();
    __ISB();

    if ((CMSDK_MTPREG->MTP_CR & MTP_MODE_MASK) != MTP_MODE_READ) {
        /* A return into Flash is unsafe while the controller is not in read mode. */
        SCB->AIRCR = (0x5FAu << SCB_AIRCR_VECTKEY_Pos) | SCB_AIRCR_SYSRESETREQ_Msk;
        __DSB();
        for (;;) {
            __NOP();
        }
    }
}

/* The callers enforce partition and SRAM buffer limits before touching MTP. */
static MTP_RAMFUNC MtpResult mtp_sector_operation(uint32_t address, const uint8_t *data)
{
    volatile uint32_t *flash = (volatile uint32_t *)address;
    uint32_t primask = __get_PRIMASK();
    MtpResult result = MTP_OK;
    uint32_t offset;
    uint32_t attempt;

    __disable_irq();
    g_mtp_diagnostic.address = address;
    g_mtp_diagnostic.status = 0u;
    g_mtp_diagnostic.expected = 0u;
    g_mtp_diagnostic.actual = 0u;

    for (attempt = 0u; attempt < MTP_WRITE_ATTEMPTS; ++attempt) {
        result = MTP_OK;

        /* ENS1A3 main MTP is rewritten as a full sector, starting at word zero.
           NULL requests a blank sector by programming 0xFFFFFFFF into every word. */
        CMSDK_MTPREG->MTP_CLR = 0xFFFFFFFFu;
        CMSDK_MTPREG->MTP_CR = MTP_MODE_WRITE;
        CMSDK_MTPREG->MTP_ACLR = 0x00000081u; /* lock block0/7, unlock APP/meta */
        CMSDK_MTPREG->MTP_KEYR = MTP_UNLOCK_KEY;
        g_mtp_diagnostic.control = CMSDK_MTPREG->MTP_CR;
        g_mtp_diagnostic.access = CMSDK_MTPREG->MTP_ACLR;

        for (offset = 0u; offset < MTP_SECTOR_SIZE; offset += sizeof(uint32_t)) {
            uint32_t expected = data == NULL ? 0xFFFFFFFFu : sector_word(data + offset);
            uint32_t polls;
            flash[offset / sizeof(uint32_t)] = expected;
            polls = mtp_wait_done(MTP_WORD_POLL_LIMIT);
#ifdef MTP_TRACE_S26
            if (address == BOOT_META_ADDR) g_s26_polls[offset / 4u] = polls;
#endif
            if (!polls) {
                g_mtp_diagnostic.address = address + offset;
                g_mtp_diagnostic.expected = expected;
                g_mtp_diagnostic.status = CMSDK_MTPREG->MTP_SR;
                result = MTP_ERROR_TIMEOUT;
                break;
            }
            CMSDK_MTPREG->MTP_CLR = 0xFFFFFFFFu;
        }

        mtp_restore_read_mode();
        if (result != MTP_OK) {
            /* 超时也重试一次：MTP 按 64 字节页批量编程，低电量下单页
               可能比轮询预算还长，重来一次通常能过。 */
            continue;
        }
        mtp_settle(MTP_SECTOR_SETTLE_LOOPS);

        for (offset = 0u; offset < MTP_SECTOR_SIZE; offset += sizeof(uint32_t)) {
            uint32_t expected = data == NULL ? 0xFFFFFFFFu : sector_word(data + offset);
            uint32_t actual = flash[offset / sizeof(uint32_t)];
            if (actual != expected) {
                g_mtp_diagnostic.address = address + offset;
                g_mtp_diagnostic.expected = expected;
                g_mtp_diagnostic.actual = actual;
                result = MTP_ERROR_VERIFY;
                break;
            }
        }
        if (result == MTP_OK) {
            break;
        }
        /* 回读不符：整扇区重写一次再校验。 */
    }

    g_mtp_diagnostic.result = result;
    __set_PRIMASK(primask);
    return result;
}

MTP_RAMFUNC MtpResult flash_erase_page(uint32_t address)
{
    if (!is_app_sector(address)) {
        return MTP_ERROR_ADDRESS;
    }
    return mtp_sector_operation(address, NULL);
}

MTP_RAMFUNC MtpResult flash_sector_write(uint32_t address, const uint8_t *data, uint32_t size)
{
    if (!is_app_sector(address)) {
        return MTP_ERROR_ADDRESS;
    }
    if (!is_sector_buffer(data, size)) {
        return MTP_ERROR_BUFFER;
    }
    return mtp_sector_operation(address, data);
}

MTP_RAMFUNC MtpResult flash_metadata_erase(void)
{
    return mtp_sector_operation(BOOT_META_ADDR, NULL);
}

MTP_RAMFUNC MtpResult flash_metadata_write(const uint8_t *data, uint32_t size)
{
    if (!is_sector_buffer(data, size)) {
        return MTP_ERROR_BUFFER;
    }
    return mtp_sector_operation(BOOT_META_ADDR, data);
}
