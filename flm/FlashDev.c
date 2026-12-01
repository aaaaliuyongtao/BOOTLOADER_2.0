/* ----------------------------------------------------------------------------
 * FlashDev.c - ENS1 MTP Flash Device Description for Keil MDK
 *
 * 描述 ENS1 芯片 MTP Flash 的物理参数:
 *   - 基地址: 0x10000000
 *   - 总大小: 32KB (0x8000)
 *   - 扇区大小: 1024 字节 (共 32 个扇区)
 *   - 编程页大小: 1024 字节
 *
 * 注意: DevName 使用 ASCII 紧凑格式 (每 uint16 存 2 个 ASCII 字符),
 *       与 NNC_ENS1 .FLM 格式兼容. Vers 使用 0x0101 (Keil 传统格式).
 * --------------------------------------------------------------------------*/

#include "FlashOS.h"

/* 辅助宏: 将两个 ASCII 字符打包为一个 uint16 (小端序) */
#define P2(a, b)  (((uint16_t)(uint8_t)(b) << 8) | (uint16_t)(uint8_t)(a))

/*
 * FlashDevice 结构体 — Keil IDE 通过 DevDscr 段名识别此结构体
 * 注意: ARMCC5 不支持 C99 指定初始化器, 必须按结构体字段顺序初始化
 */
struct FlashDevice const FlashDevice __attribute__((section("DevDscr"))) = {
    /* Vers */      0x0101,
    /* DevName */   {
        P2('E','N'), P2('S','1'), P2('_','M'), P2('T','P'),
        P2('_','3'), P2('2','K'), P2('B',  0),
        0
    },
    /* DevType */   1,
    /* DevAdr  */   0x10000000,     /* Flash 基地址 */
    /* szDev   */   0x00008000,     /* 总大小: 32KB */
    /* szPage  */   0x00000400,     /* 编程页大小: 1024 字节 */
    /* Res     */   0x00000000,     /* 保留 */
    /* valEmpty*/   0xFF,           /* 擦除后的默认值 */
    /* toProg  */   100,            /* 编程超时 (ms) */
    /* toErase */   1000,           /* 擦除超时 (ms) */
    /* szSector*/   0x00000400,     /* 扇区大小: 1024 字节 */
};

/* Keil 标准 FLM 要求 DevDscr 段恰好 0x10A0 (4256) 字节 */
static const unsigned char __pad_dscr[0xFFC] __attribute__((section("DevDscr"), used)) = {0};
