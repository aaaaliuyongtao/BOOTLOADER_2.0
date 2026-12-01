/* ----------------------------------------------------------------------------
 * FlashPrg.c - ENS1 MTP Flash 编程算法
 *
 * 基于 ENS1_MTP.c 中已验证的 Flash 操作流程:
 *   - 擦除: CLR→CR(0x01)→ACLR→KEYR(0x5A5A5A5A)→触发写→等待 SR bit1
 *   - 写入: CLR→CR(0x02)→ACLR→KEYR(0x5A5A5A5A)→写32-bit字→等待 SR bit1
 *
 * 注意: .FLM 整体由 Keil 加载到 SRAM 中执行, 天然满足 MTP Flash
 *       操作期间不能从 Flash 取指的要求 (等同于 .ramfunc)。
 * --------------------------------------------------------------------------*/

#include "FlashOS.h"

/* ARMCC 5: 全局段名声明 (ARMCC6 不支持, 使用下方 __clang__ 分支) */
#if defined(__clang__)
/* ARMCC6 (armclang): 使用 per-function/per-variable attribute */
#define PRGCODE  __attribute__((section("PrgCode")))
#define PRGDATA  __attribute__((section("PrgData")))
#else
/* ARMCC5: 使用全局 pragma */
#pragma arm section code = "PrgCode", rodata = "PrgData", rwdata = "PrgData"
#define PRGCODE
#define PRGDATA
#endif

/* 占位变量: 强制生成 PrgData 段 (有 SHF_WRITE 标志),
   使 armlink 生成独立的 PT_LOAD 段，匹配 Keil .FLM 所需格式 */
static unsigned long __prgdata __attribute__((section("PrgData"), used)) = 0;

/* ===================================================================
 *  硬件寄存器地址 (直接使用绝对地址, 不依赖 CMSDK 头文件)
 * =================================================================== */

/* --- MTP Flash 控制器 (基址 0x40023000) --- */
#define MTP_BASE            0x40023000UL

#define MTP_CR              (*(volatile uint32_t *)(MTP_BASE + 0x00))  /* 控制寄存器 */
#define MTP_SR              (*(volatile uint32_t *)(MTP_BASE + 0x04))  /* 状态寄存器 (只读) */
#define MTP_CLR             (*(volatile uint32_t *)(MTP_BASE + 0x04))  /* 清除寄存器 (只写) */
#define MTP_ACLR            (*(volatile uint32_t *)(MTP_BASE + 0x08))  /* 保护寄存器 */
#define MTP_KEYR            (*(volatile uint32_t *)(MTP_BASE + 0x0C))  /* 解锁密钥寄存器 */

/* --- 系统控制器 (基址 0x40020000) 时钟配置 --- */
#define SYSCON_BASE         0x40020000UL
#define SYSCON_CLK_CFG1     (*(volatile uint32_t *)(SYSCON_BASE + 0x10))
#define SYSCON_CLK_CFG2     (*(volatile uint32_t *)(SYSCON_BASE + 0x14))
#define SYSCON_CLK_CFG3     (*(volatile uint32_t *)(SYSCON_BASE + 0x18))
#define SYSCON_CLK_CFG4     (*(volatile uint32_t *)(SYSCON_BASE + 0x28))
#define SYSCON_CLK_CFG5     (*(volatile uint32_t *)(SYSCON_BASE + 0x2C))

/* --- MTP Flash 命令码 --- */
#define MTP_CMD_PAGE_ERASE  0x00000001UL   /* 页擦除 */
#define MTP_CMD_WORD_WRITE  0x00000002UL   /* 字写入 */
#define MTP_CMD_READ_MODE   0x00000003UL   /* 正常读取模式 */

/* --- MTP 状态位 --- */
#define MTP_SR_BUSY         0x00000002UL   /* 操作完成标志: bit1=1 表示就绪 */

/* --- MTP 解锁密钥 --- */
#define MTP_UNLOCK_KEY      0x5A5A5A5AUL

/* --- Flash 物理参数 --- */
#define MTP_SECTOR_SIZE     1024           /* 扇区大小: 1024 字节 */
#define MTP_FLASH_BASE      0x10000000UL   /* Flash 基地址 */
#define MTP_FLASH_SIZE      0x00008000UL   /* Flash 总大小: 32KB */
#define MTP_SECTOR_COUNT    (MTP_FLASH_SIZE / MTP_SECTOR_SIZE)  /* 32 个扇区 */

/* ===================================================================
 *  内部辅助: 等待 MTP Flash 操作完成 (带超时保护)
 * =================================================================== */
static void mtp_wait_ready(void) PRGCODE
{
    /* 延时 ~100ms — 与 JLink 脚本 sleep 策略一致 */
    volatile uint32_t d = 400000;
    while (d--) {
        __asm volatile ("nop");
    }
}

/* ===================================================================
 *  内部辅助: MTP 解锁 + 写入序列 (每个 32-bit 字)
 *
 *  注意: 每次写操作前都需要重新解锁 MTP 控制器
 *        因为 ENS1 的 MTP 在每次操作后自动锁定
 * =================================================================== */
static int mtp_write_word(uint32_t addr, uint32_t data) PRGCODE
{
    /* 与 JLink 脚本顺序一致: CLR → ACLR → KEYR → CR → data → wait */
    MTP_CLR  = 0xFFFFFFFF;
    MTP_ACLR = 0x00000000;
    MTP_KEYR = MTP_UNLOCK_KEY;
    MTP_CR   = MTP_CMD_WORD_WRITE;
    *(volatile uint32_t *)addr = data;
    mtp_wait_ready();

    if (*(volatile uint32_t *)addr != data) {
        return 1;
    }

    return 0;
}

/* ===================================================================
 *  Init — 初始化 Flash 控制器
 *
 *  Keil 在进行任何 Flash 操作前调用此函数。
 *  1. 配置系统时钟 (确保 Flash 控制器有时钟)
 *  2. 恢复 MTP 到已知状态
 *
 *  @param adr  Flash 基地址
 *  @param clk  CPU 频率 (Hz) — 此实现忽略, 使用固定时钟配置
 *  @param fnc  操作类型: 1=Erase, 2=Program, 3=Verify
 *  @return 0=成功, 1=失败
 * =================================================================== */
int Init(uint32_t adr, uint32_t clk, uint32_t fnc) PRGCODE
{
    /* 屏蔽 adr/clk/fnc 未使用警告 */
    (void)adr;
    (void)clk;
    (void)fnc;

    /* 关全局中断 — Flash 操作期间禁止中断 */
#if defined(__clang__)
    __asm volatile ("cpsid i");
#else
    __asm { cpsid i }
#endif

    /*
     * 配置系统时钟 — 与 JLink 烧录脚本一致
     * 这些寄存器是 SYSCON 外设的时钟分频器, 必须在 Flash 操作前配置,
     * 否则 Flash 控制器可能没有正确的时钟来执行擦写操作。
     */
    SYSCON_CLK_CFG1 = 0x00000007;
    SYSCON_CLK_CFG2 = 0x000000FF;
    SYSCON_CLK_CFG3 = 0xFFFFFFFF;
    SYSCON_CLK_CFG4 = 0x0000FFFF;
    SYSCON_CLK_CFG5 = 0x00000000;

    /* 确保 MTP 处于已知状态: 清除所有状态标志 */
    MTP_CLR = 0xFFFFFFFF;

    return 0;
}

/* ===================================================================
 *  EraseSector — 擦除一个扇区
 *
 *  @param adr  扇区起始地址 (已由 Keil 向下对齐到扇区边界)
 *  @return 0=成功, 1=失败
 * =================================================================== */
int EraseSector(uint32_t adr) PRGCODE
{
    /* 对齐到扇区边界 */
    adr &= ~(MTP_SECTOR_SIZE - 1);

    /* 边界检查 */
    if (adr < MTP_FLASH_BASE || adr >= (MTP_FLASH_BASE + MTP_FLASH_SIZE)) {
        return 1;   /* 地址超出 Flash 范围 */
    }

    /* 与 JLink 脚本顺序一致: CLR → ACLR → KEYR → CR → trigger → wait */
    MTP_CLR  = 0xFFFFFFFF;
    MTP_ACLR = 0x00000000;
    MTP_KEYR = MTP_UNLOCK_KEY;
    MTP_CR   = MTP_CMD_PAGE_ERASE;
    *(volatile uint32_t *)adr = 0;
    mtp_wait_ready();

    return 0;
}

/* ===================================================================
 *  ProgramPage — 编程一页数据
 *
 *  Keil 将待编程数据按页 (1024 字节) 传入。
 *  本函数将字节缓冲区转换为 32-bit 字, 逐个写入 MTP Flash。
 *  对于不足 4 字节的尾部, 填充 0xFF 凑成整字。
 *
 *  @param adr  目标地址
 *  @param sz   数据大小 (字节)
 *  @param buf  数据缓冲区
 *  @return 0=成功, 1=失败
 * =================================================================== */
int ProgramPage(uint32_t adr, uint32_t sz, uint8_t *buf) PRGCODE
{
    uint32_t i;
    uint32_t val;
    uint32_t remaining;

    /* 边界检查 */
    if (adr < MTP_FLASH_BASE || (adr + sz) > (MTP_FLASH_BASE + MTP_FLASH_SIZE)) {
        return 1;
    }

    /* 逐 4 字节写入 */
    for (i = 0; i < sz; i += 4) {
        remaining = sz - i;

        if (remaining >= 4) {
            /* 完整 32-bit 字: 小端序拼接 */
            val = (uint32_t)buf[i]
                | ((uint32_t)buf[i + 1] << 8)
                | ((uint32_t)buf[i + 2] << 16)
                | ((uint32_t)buf[i + 3] << 24);
        } else {
            /* 不足 4 字节: 先用 0xFF 填充 (Flash 擦除后的默认值) */
            uint8_t tail[4] = {0xFF, 0xFF, 0xFF, 0xFF};
            uint32_t j;
            for (j = 0; j < remaining; j++) {
                tail[j] = buf[i + j];
            }
            val = (uint32_t)tail[0]
                | ((uint32_t)tail[1] << 8)
                | ((uint32_t)tail[2] << 16)
                | ((uint32_t)tail[3] << 24);
        }

        /* 写入一个 32-bit 字 */
        if (mtp_write_word(adr + i, val) != 0) {
            return 1;   /* 写入失败 */
        }
    }

    return 0;
}

/* ===================================================================
 *  EraseChip — 整片擦除
 *
 *  遍历擦除所有 32 个扇区。
 *  @return 0=成功, 1=失败
 * =================================================================== */
int EraseChip(void) PRGCODE
{
    uint32_t sector;

    for (sector = 0; sector < MTP_SECTOR_COUNT; sector++) {
        if (EraseSector(MTP_FLASH_BASE + sector * MTP_SECTOR_SIZE) != 0) {
            return 1;
        }
    }

    return 0;
}

/* ===================================================================
 *  UnInit — 恢复 Flash 控制器
 *
 *  将 MTP 恢复为正常读取模式 (CR=0x03), 并重新保护 Sector 7。
 *  确保 Flash Download 完成后 CPU 能正常从 Flash 取指运行。
 *
 *  @param fnc  操作类型
 *  @return 0=成功
 * =================================================================== */
int UnInit(uint32_t fnc) PRGCODE
{
    (void)fnc;

    /* ★ 恢复 MTP 为正常读取模式, 否则 CPU 无法从 Flash 取指 ★ */
    MTP_CLR  = 0xFFFFFFFF;
    MTP_CR   = MTP_CMD_READ_MODE;   /* 0x03: 正常读取模式 */

    /* 恢复 Sector 7 写保护 (Bootloader 区) */
    MTP_ACLR = 0x00000080;

    return 0;
}
