#ifndef ENS1_BOOTLOADER_H
#define ENS1_BOOTLOADER_H

#include <stdint.h>
#include "ota_handoff.h"

/* MTP 分区：S0–S3 为 Bootloader，S4–S25 为 APP，S26 存元数据，S27 存校准数据。 */
#define BOOT_LOADER_ADDR     0x10000000u
#define BOOT_LOADER_SIZE     0x00001000u
#define BOOT_APP_START_ADDR  0x10001000u
#define BOOT_APP_MAX_SIZE    0x00005800u
#define BOOT_META_ADDR       0x10006800u
#define BOOT_META_SIZE       0x00000400u
#define BOOT_CALIB_ADDR      0x10006C00u
#define BOOT_RESERVED_ADDR   0x10007000u

/* SRAM 底部 256 B 用于向量表重映射，顶部另有 64 B 用于跨复位 OTA 请求。 */
#define BOOT_VECTOR_RAM_ADDR 0x20000000u
#define BOOT_VECTOR_RAM_SIZE 0x00000100u
#define BOOT_APP_RAM_START   (BOOT_VECTOR_RAM_ADDR + BOOT_VECTOR_RAM_SIZE)
#define BOOT_APP_RAM_END     OTA_HANDOFF_ADDRESS
#define BOOT_APP_VECTOR_SIZE 0x000000C0u

#define BOOT_META_MAGIC      0x31534E45u /* 按小端字节顺序存放的 "ENS1" 标记。 */
#define BOOT_META_VALID      1u

/* S26 中的 64 字节提交记录。新镜像写完并校验通过后，由 OTA 流程写入。 */
typedef struct {
    uint32_t magic;
    uint32_t sequence;
    uint32_t state;       /* BOOT_META_VALID 表示记录已提交。 */
    uint32_t image_size;  /* APP 镜像的实际长度，单位为字节。 */
    uint32_t image_crc32; /* 校验范围从 APP 起始地址到实际镜像末尾。 */
    uint32_t version;     /* 由主版本、次版本、修订号编码成整数。 */
    uint32_t minimum_bootloader;
    uint32_t build_id;
    uint32_t flags;
    uint32_t boot_attempts;
    uint32_t reserved[5];
    uint32_t record_crc32; /* 对记录的前 60 字节计算 CRC32。 */
} BootMetadata;

#define BOOT_META_COUNT (BOOT_META_SIZE / sizeof(BootMetadata))
const volatile BootMetadata *Boot_Latest(void);

/* 启动检查结果，可在 Keil Watch 中查看 g_bootloader_status。 */
typedef enum {
    BOOT_STATUS_CHECKING = 0,
    BOOT_STATUS_INVALID_METADATA = 1,
    BOOT_STATUS_INVALID_LENGTH = 2,
    BOOT_STATUS_IMAGE_CRC_MISMATCH = 3,
    BOOT_STATUS_INVALID_VECTOR = 4,
    BOOT_STATUS_REMAP_FAILED = 5,
    BOOT_STATUS_HANDOFF = 6,
    BOOT_STATUS_CLOCK_FAILED = 7
} BootStatus;

uint32_t Boot_Crc32(const volatile uint8_t *bytes, uint32_t size);
int Boot_ImageSizeValid(uint32_t size);
int Boot_AppVectorsValid(const volatile uint32_t *vectors, uint32_t size);
/* 从 MTP 检查 APP 的长度、整包 CRC32 和向量表。 */
BootStatus Boot_CheckImage(uint32_t size, uint32_t crc);

extern volatile uint32_t g_bootloader_ready;
extern volatile BootStatus g_bootloader_status;

#endif
