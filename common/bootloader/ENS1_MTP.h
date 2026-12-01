#ifndef ENS1_MTP_H
#define ENS1_MTP_H

#include <stdint.h>

#define MTP_SECTOR_SIZE 0x400u

typedef enum {
    MTP_OK = 0,
    MTP_ERROR_ADDRESS = -1,
    MTP_ERROR_BUFFER = -2,
    MTP_ERROR_TIMEOUT = -3,
    MTP_ERROR_VERIFY = -4
} MtpResult;

typedef struct {
    MtpResult result;
    uint32_t address;    /* Sector base on success, failing word address on error. */
    uint32_t control;    /* CR read before the first data write. */
    uint32_t access;     /* ACLR read before the first data write. */
    uint32_t status;     /* SR at timeout, zero if the writes completed. */
    uint32_t expected;
    uint32_t actual;     /* Actual word on a readback mismatch. */
} MtpDiagnostic;

extern volatile MtpDiagnostic g_mtp_diagnostic;

/* 写完等待单元稳定用的毫秒级延时（供 S26 记录自检使用）。 */
void mtp_settle_ms(uint32_t ms);

/* APP operations accept only an aligned sector address in S4-S25. */
MtpResult flash_erase_page(uint32_t address);
MtpResult flash_sector_write(uint32_t address, const uint8_t *data, uint32_t size);

/* Metadata is always S26. A write takes one complete sector in SRAM. */
MtpResult flash_metadata_erase(void);
MtpResult flash_metadata_write(const uint8_t *data, uint32_t size);

#endif
