/* ----------------------------------------------------------------------------
 * FlashOS.h - Keil Flash Algorithm 接口定义 (精简版)
 *
 * 定义 Keil Flash Download 机制所需的函数原型和 FlashDevice 结构体
 * 注意: .FLM 不能链接标准库, 所以这里不 #include 任何标准库头文件
 * --------------------------------------------------------------------------*/

#ifndef FLASH_OS_H
#define FLASH_OS_H

/* ===== 基础类型定义 ===== */
typedef unsigned char  uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int   uint32_t;

/* ===== FlashDevice 结构体 ===== */
struct FlashDevice {
    uint16_t Vers;              /* 版本号 */
    uint16_t DevName[64];       /* 设备名称 (Unicode) */
    uint16_t DevType;           /* 设备类型: 1=片上Flash */
    uint32_t DevAdr;            /* Flash 基地址 */
    uint32_t szDev;             /* Flash 总大小 */
    uint32_t szPage;            /* 编程页大小 */
    uint32_t Res;               /* 保留 */
    uint8_t  valEmpty;          /* 擦除后的默认值 */
    uint32_t toProg;            /* 编程超时 (ms) */
    uint32_t toErase;           /* 擦除超时 (ms) */
    uint32_t szSector;          /* 扇区大小 (V2 格式, 统一扇区) */
};

/* ===== Flash Algorithm API (Keil 回调) ===== */

/**
 * @brief 初始化 Flash 控制器
 * @param adr  Flash 基地址
 * @param clk  CPU 时钟频率 (Hz)
 * @param fnc  操作类型: 1=Erase, 2=Program, 3=Verify
 * @return 0=成功, 1=失败
 */
int Init(uint32_t adr, uint32_t clk, uint32_t fnc);

/**
 * @brief 擦除一个扇区
 * @param adr  扇区起始地址 (已对齐)
 * @return 0=成功, 1=失败
 */
int EraseSector(uint32_t adr);

/**
 * @brief 编程一页数据
 * @param adr  目标地址
 * @param sz   数据大小 (字节)
 * @param buf  数据缓冲区
 * @return 0=成功, 1=失败
 */
int ProgramPage(uint32_t adr, uint32_t sz, uint8_t *buf);

/**
 * @brief 恢复 Flash 控制器为正常读取模式
 * @param fnc  操作类型
 * @return 0=成功, 1=失败
 */
int UnInit(uint32_t fnc);

/**
 * @brief 整片擦除 (可选)
 * @return 0=成功, 1=失败
 */
int EraseChip(void);

#endif /* FLASH_OS_H */
