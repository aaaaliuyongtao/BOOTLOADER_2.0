#ifndef ENS1_OTA_HANDOFF_H
#define ENS1_OTA_HANDOFF_H

#include <stdint.h>

/* Shared with the other Keil project. Both images exclude this 64-byte SRAM area. */
#define OTA_HANDOFF_ADDRESS 0x20001FC0u
#define OTA_HANDOFF_MAGIC 0x31544F45u
#define OTA_TRIGGER_BYTE 0xFEu
#define OTA_FRAME_HEAD 0xAAu
#define OTA_FRAME_TAIL 0x05u
#define OTA_CMD_START 0x01u
#define OTA_START_PAYLOAD_MAX 25u
#define OTA_START_FRAME_MAX (OTA_START_PAYLOAD_MAX + 8u)

typedef struct {
    uint32_t magic;
    uint32_t inverse_magic;
    uint32_t uart_divisor;
    uint32_t frame_length; /* Zero means that APP consumed an 0xFE trigger. */
    uint8_t frame[OTA_START_FRAME_MAX];
} OtaBootRequest;

typedef char OtaBootRequestSizeCheck[(sizeof(OtaBootRequest) <= 64u) ? 1 : -1];

#endif
