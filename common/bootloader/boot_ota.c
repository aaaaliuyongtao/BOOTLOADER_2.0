#include <stddef.h>
#include <stdint.h>
#include "CMSDK_CM0.h"
#include "bootloader.h"
#include "ENS1_MTP.h"
#include "boot_ota.h"

#define HEAD            OTA_FRAME_HEAD
#define TAIL            OTA_FRAME_TAIL
#define TRIGGER         OTA_TRIGGER_BYTE
#define DATA_SIZE       256u
#define BOOT_META_SKIP_SLOT0 0  /* 1：只写槽 1～15，0：写槽 0～15 */
#define BOOT_WINDOW_MS  250u  /* APP 有效时的上电监听窗口。 */
#define SESSION_MS      6000u /* 握手后等待 START，或升级中等待后续数据。 */
#define FRAME_GAP_MS    150u  /* 帧内相邻字节的接收超时。 */
#define FINISH_WAIT_MS  3000u /* 提交后保留 FINISH 重发窗口。 */
#define UART_ERRORS     0x1Eu

#ifndef BOOT_OTA_BAUD
#define BOOT_OTA_BAUD   115200u
#endif
#define BOOT_CLOCK_HZ   32000000u
/* 冷启动（POR）后保留的 SWD 烧录窗口，只有调试/产测/返修需要在窗口内连 J-Link。
   量产默认 1 s，缩短上电到 APP 的时间；要长窗口的调试版本在 Keil 的
   Define 里加 BOOT_SWD_WINDOW_MS=4000 即可，不必改代码。 */
#ifndef BOOT_SWD_WINDOW_MS
#define BOOT_SWD_WINDOW_MS      2000u
#endif
/* APP 启动报告用：BL 提交后直接跳 APP（不复位），通过 SRAM 标志告诉 APP 本次是 OTA 启动。 */
#define BOOT_OTA_BOOT_MARK_ADDR   0x20001FB0u
#define BOOT_OTA_BOOT_MARK_MAGIC  0x4F544142u   /* "OTAB" */
volatile uint8_t g_ota_boot_pending = 0u;
#define BOOT_CLOCK_TIMEOUT_MS   1000u  /* 进入 BL 时切钟需要更长时间 */
#define CLOCK_SEL_GPIO          (1u << 5)
#define CLOCK_SEL_ALT_MASK      (3u << (5u * 2u))
#define GPIO0_ALT_MASK          3u
#define GPIO0_ALT_HSE           2u
#define SYSCLK_HSI              0u
#define SYSCLK_HSE              1u
#define UART_DIV        ((BOOT_CLOCK_HZ + BOOT_OTA_BAUD * 8u) / (BOOT_OTA_BAUD * 16u) - 1u)

enum { CMD_START = 1, CMD_DATA, CMD_FINISH, CMD_ABORT };

/* 首次写 APP 之前要提交 START，S26 快照不能覆盖已收齐的 APP 页。 */
static union {
    uint32_t words[MTP_SECTOR_SIZE / 4u];
    uint8_t bytes[MTP_SECTOR_SIZE];
    BootMetadata metadata[BOOT_META_COUNT];
} page, meta_page;

/* 帧格式：AA | 命令 | 序号 2B | 长度 2B | 载荷 | CRC8 | 05。缓冲区跳过 AA。 */
static uint8_t frame[5u + DATA_SIZE + 2u];
static uint32_t image_size, image_crc, image_version, received;
static uint16_t next_seq, last_size;
static uint32_t ticks;
static uint32_t request_length;
static int request_seen;

/* 轮询 SysTick 计数标志，得到监听流程使用的毫秒计数。 */
static uint32_t now(void)
{
    if ((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) != 0u) {
        ++ticks;
    }
    return ticks;
}

static void start_boot_tick(void)
{
    SysTick->CTRL = 0u;
    ticks = 0u;
    SysTick->LOAD = BOOT_CLOCK_HZ / 1000u - 1u;
    SysTick->VAL = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;
}

static int wait_sysclk(uint32_t source)
{
    uint32_t started = now();
    uint32_t expected = source << CMSDK_SYSCON_SYSCLK_SWSTS_Pos;

    while ((CMSDK_SYSCON->CLK_CFG & CMSDK_SYSCON_SYSCLK_SWSTS_Msk) != expected) {
        if (now() - started >= BOOT_CLOCK_TIMEOUT_MS) {
            return 0;
        }
    }
    return 1;
}

static void select_swd(void)
{
    CMSDK_GPIO->DATAOUT &= ~CLOCK_SEL_GPIO;
    CMSDK_GPIO->ALTFL &= ~GPIO0_ALT_MASK;
}

int BootClock_Init(void)
{
    uint32_t reset_flags = CMSDK_SYSCON->RST_FLAG_STS;
    uint32_t started;

    CMSDK_SYSCON->HSI_CTRL = CMSDK_SYSCON_HSI_EN_Msk |
        (3u << CMSDK_SYSCON_HSI_FREQ_Pos);
    CMSDK_SYSCON->CLK_CFG &= ~(CMSDK_SYSCON_SYSCLK_SEL_Msk |
                              CMSDK_SYSCON_AHB_PRES_Msk | CMSDK_SYSCON_APB_PRES_Msk);

    start_boot_tick();
    if (!wait_sysclk(SYSCLK_HSI)) {
        SysTick->CTRL = 0u;
        return 0;
    }

    /* UART/GPIO/APB 时钟必须在切 HSE 之前配好，否则从 APP 进入 BL 时
       START 会没有 ACK。 */
    BootOta_Init();

    /* GPIO5 low routes SWCLK, high routes the oscillator to GPIO0. */
    CMSDK_SYSCON->AHB_CLKEN |= 1u << CMSDK_SYSCON_AHB_PORT_CLKEN_Pos;
    select_swd();
    CMSDK_GPIO->ODEN &= ~CLOCK_SEL_GPIO;
    CMSDK_GPIO->ALTFL &= ~CLOCK_SEL_ALT_MASK;
    CMSDK_GPIO->OE |= CLOCK_SEL_GPIO;

    if ((reset_flags & CMSDK_SYSCON_PORRST_FLAG_Msk) != 0u) {
        started = now();
        while (now() - started < BOOT_SWD_WINDOW_MS) {
            __NOP();
        }
        /* Consume POR only. The App uses SOFTRST for its boot report. */
        CMSDK_SYSCON->RST_FLAG_CLR = CMSDK_SYSCON_PORRST_FLAG_Msk;
    }

#if 1 /* HSE requires a matching APP ClockInit(). Keep 32 MHz HSI and SWD. */
    CMSDK_GPIO->DATAOUT |= CLOCK_SEL_GPIO;
    CMSDK_GPIO->OE &= ~(1u << 0);
    CMSDK_GPIO->IE |= 1u << 0;
    CMSDK_GPIO->ALTFL = (CMSDK_GPIO->ALTFL & ~GPIO0_ALT_MASK) | GPIO0_ALT_HSE;
    CMSDK_SYSCON->CLK_CFG =
        (CMSDK_SYSCON->CLK_CFG & ~CMSDK_SYSCON_SYSCLK_SEL_Msk) |
        (SYSCLK_HSE << CMSDK_SYSCON_SYSCLK_SEL_Pos);

    if (!wait_sysclk(SYSCLK_HSE)) {
        CMSDK_SYSCON->CLK_CFG &= ~CMSDK_SYSCON_SYSCLK_SEL_Msk;
        if (wait_sysclk(SYSCLK_HSI)) {
            select_swd();
        }
        SysTick->CTRL = 0u;
        return 0;
    }
#endif

    /* 不要停 SysTick：BootOta_Listen() 的 250ms/6s/3s 超时全靠 now()。 */
    SystemCoreClock = BOOT_CLOCK_HZ;
    return 1;
}

/* 读取 APP 留在 SRAM 的一次性请求。长度为 0 表示只收到了 0xFE。 */
static uint32_t take_app_request(void)
{
    volatile OtaBootRequest *request = (volatile OtaBootRequest *)OTA_HANDOFF_ADDRESS;
    uint32_t length = request->frame_length;
    uint32_t divisor = request->uart_divisor;
    uint32_t i;

    request_seen = 0;
    request_length = 0u;
    if (request->magic == OTA_HANDOFF_MAGIC && request->inverse_magic == ~OTA_HANDOFF_MAGIC &&
        divisor >= 16u && divisor <= 1666u &&
        (length == 0u || (length >= 17u && length <= OTA_START_FRAME_MAX &&
                         request->frame[0] == OTA_FRAME_HEAD))) {
        request_seen = 1;
        request_length = length;
        /* 跳过帧头，使跨复位收到的 START 与串口收到的帧共用缓冲格式。 */
        for (i = 1u; i < length; ++i) {
            frame[i - 1u] = request->frame[i];
        }
    } else {
        divisor = UART_DIV;
    }
    /* 消费后立即清除标记，后续复位不会再次处理这份请求。 */
    request->magic = 0u;
    request->inverse_magic = 0u;
    __DSB();
    return divisor;
}

void BootOta_Init(void)
{
    uint32_t divisor = take_app_request();

    CMSDK_SYSCON->AHB_CLKEN |= CMSDK_SYSCON_AHB_PORT_CLKEN_Msk;
    CMSDK_SYSCON->APB_CLKEN |= 1u << 1; /* 使能 UART1 外设时钟。 */
    /* GPIO12 接收，GPIO13 发送。UART1 用轮询收发。 */
    CMSDK_GPIO->ALTFL = (CMSDK_GPIO->ALTFL & ~(0xFu << 24)) | (0x5u << 24);
    CMSDK_GPIO->IE |= 1u << 12;
    CMSDK_GPIO->OE |= 1u << 13;
    CMSDK_UART1->IER = 0u;
    CMSDK_UART1->MDR = 0u; /* 16 倍过采样。 */
    CMSDK_UART1->DLL = divisor & 0xFFu;
    CMSDK_UART1->DLH = divisor >> 8;
    CMSDK_UART1->LCR = 3u; /* 8 数据位、无校验、1 停止位。 */
    CMSDK_UART1->MCR = 0u;
    CMSDK_UART1->FCR = 7u; /* 使能并清空收发 FIFO。 */
    start_boot_tick();
}

/* 发送互补字节应答。ACK 为 A5 5A，NAK 为 C3 3C。 */
static void reply(int success)
{
    uint32_t start = now();
    uint32_t value = success ? 0xA5u : 0xC3u;
    unsigned i;
    for (i = 0; i < 2u; ++i) {
        while ((CMSDK_UART1->LSR & CMSDK_UART_LSR_THR_EMPTY_Msk) == 0u) {
            if (now() - start >= FRAME_GAP_MS) {
                return;
            }
        }
        CMSDK_UART1->THR = value;
        value ^= 0xFFu;
    }
}

/* CRC8 初值为 0，多项式为 0x07，覆盖命令字至载荷末尾。 */
static uint8_t frame_crc(const uint8_t *data, unsigned length)
{
    uint8_t crc = 0;
    unsigned bit;
    while (length-- != 0u) {
        crc ^= *data++;
        for (bit = 0; bit < 8u; ++bit) {
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80u) ? 7u : 0u));
        }
    }
    return crc;
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/* 将点分版本号编码为整数，如 1.2.3 编码为 10203。 */
static uint32_t parse_version(const uint8_t *p, unsigned length)
{
    uint32_t value = 0, part = 0;
    unsigned i;
    for (i = 0; i < length && p[i] != 0u; ++i) {
        if (p[i] == '.') {
            value = 100u * value + part;
            part = 0;
        } else if (p[i] >= '0' && p[i] <= '9') {
            part = 10u * part + (p[i] - '0');
        }
    }
    return 100u * value + part;
}

/* Both phases write the complete RAM snapshot and verify all 16 slots. */
static int metadata_flush(void)
{
    const volatile uint32_t *src = (const volatile uint32_t *)BOOT_META_ADDR;
    unsigned i, attempt;
    for (attempt = 0; attempt < 2u; ++attempt) {
        if (flash_metadata_write(meta_page.bytes, sizeof(meta_page.bytes)) != MTP_OK) {
            return 0; /* Driver already retried timeout / immediate readback. */
        }
        mtp_settle_ms(20u);
        for (i = 0; i < BOOT_META_SIZE / 4u; ++i) {
            uint32_t actual = src[i];
            if (actual != meta_page.words[i]) {
                g_mtp_diagnostic.address = BOOT_META_ADDR + i * 4u;
                g_mtp_diagnostic.expected = meta_page.words[i];
                g_mtp_diagnostic.actual = actual;
                g_mtp_diagnostic.result = MTP_ERROR_VERIFY;
                break;
            }
        }
        if (i == BOOT_META_SIZE / 4u) return 1;
    }
    return 0;
}

/* Snapshot S26 once. Retries must not advance the ring or reload torn data. */
static int metadata_append(uint32_t size, uint32_t crc, uint32_t version, uint32_t state)
{
    const volatile uint32_t *src = (const volatile uint32_t *)BOOT_META_ADDR;
    const volatile BootMetadata *last = Boot_Latest();
    BootMetadata *m = meta_page.metadata;
    uint32_t sequence = last ? last->sequence + 1u : 1u;
    unsigned i, offset;
    for (i = 0; i < BOOT_META_SIZE / 4u; ++i) {
        meta_page.words[i] = src[i];
    }
    if (last) {
        m += (last - (const volatile BootMetadata *)BOOT_META_ADDR + 1u) % BOOT_META_COUNT;
    }
#if BOOT_META_SKIP_SLOT0
    if (m == meta_page.metadata) ++m;
#endif
    /* Prewrite FF only in the target slot, including torn or invalid records.
       A blank slot needs no extra sector write. Never advance on failure. */
    offset = (unsigned)(m - meta_page.metadata) * sizeof(*m);
    for (i = 0; i < sizeof(*m); ++i) {
        if (meta_page.bytes[offset + i] != 0xFFu) break;
    }
    if (i != sizeof(*m)) {
        for (; i < sizeof(*m); ++i) meta_page.bytes[offset + i] = 0xFFu;
        if (!metadata_flush()) return 0;
    }
    m->magic = BOOT_META_MAGIC;
    m->sequence = sequence;
    m->state = state;
    m->image_size = size;
    m->image_crc32 = crc;
    m->version = version;
    m->minimum_bootloader = m->build_id = m->flags = m->boot_attempts = 0;
    for (i = 0; i < 5u; ++i) {
        m->reserved[i] = 0xFFFFFFFFu;
    }
    m->record_crc32 = Boot_Crc32((const uint8_t *)m, offsetof(BootMetadata, record_crc32));
    return metadata_flush();
}

/* Only a completely blank S26 permits establishing the factory CRC baseline. */
BootStatus BootOta_FactoryCommit(const volatile uint32_t *vectors)
{
    unsigned i;
    const volatile uint32_t *src = (const volatile uint32_t *)BOOT_META_ADDR;
    for (i = 0; i < BOOT_META_SIZE / 4u; ++i) {
        if (src[i] != 0xFFFFFFFFu) return BOOT_STATUS_INVALID_METADATA;
    }
    if (Boot_AppVectorsValid(vectors, BOOT_APP_MAX_SIZE) &&
        metadata_append(BOOT_APP_MAX_SIZE, Boot_Crc32((const volatile uint8_t *)vectors,
                        BOOT_APP_MAX_SIZE), 0u, BOOT_META_VALID)) {
        return BOOT_STATUS_HANDOFF;
    }
    return BOOT_STATUS_INVALID_METADATA;
}

/* DATA 和 FINISH 共用此入口，镜像不足 1 KiB 时由 FINISH 写第一页。 */
static int write_page(uint32_t offset)
{
    uint32_t address = BOOT_APP_START_ADDR + offset;
    if (offset == 0u) {
        /* 一旦开始改写 S26，即使回读失败也不能再沿用旧的启动许可。 */
        g_bootloader_status = BOOT_STATUS_INVALID_METADATA;
        if (!metadata_append(image_size, image_crc, image_version, 0u)) return 0;
    }
    if (flash_erase_page(address) != MTP_OK) {
        return 0;
    }
    return flash_sector_write(address, page.bytes, sizeof(page.bytes)) == MTP_OK;
}

static int handle_start(const uint8_t *data, unsigned length)
{
    uint32_t size;
    if (length < 9u || data[8] > 16u || length != 9u + data[8]) {
        return 0;
    }
    size = read_be32(data);
    if (!Boot_ImageSizeValid(size)) {
        return 0;
    }
    /* START 只准备 RAM 会话。重发 START 同样从 DATA 0 开始，不写 S26。 */
    image_size = size;
    image_crc = read_be32(data + 4);
    image_version = parse_version(data + 9, data[8]);
    received = 0;
    next_seq = 0;
    return 1;
}

static int handle_data(const uint8_t *data, unsigned length, unsigned seq)
{
    uint32_t offset = received & (MTP_SECTOR_SIZE - 1u);
    uint32_t remaining;
    unsigned i;

    if (image_size == 0u || length == 0u) {
        return 0;
    }
    /* 主机可能因 ACK 丢失重发上一包，先对比序号、长度与缓存内容。 */
    if (next_seq != 0u && seq == next_seq - 1u && length == last_size) {
        offset = (received - length) & (MTP_SECTOR_SIZE - 1u);
        for (i = 0; i < length; ++i) {
            if (data[i] != page.bytes[offset + i]) {
                return 0;
            }
        }
        return 1; /* 内容一致则补发 ACK，无需再次写入 MTP。 */
    }

    /* DATA 从序号 0 开始。常规包为 256 B，最后一包可更短。 */
    remaining = image_size - received;
    if (seq != next_seq || length != (remaining < DATA_SIZE ? remaining : DATA_SIZE)) {
        return 0;
    }
    for (i = 0; i < length; ++i) {
        page.bytes[offset + i] = data[i];
    }
    /* 首包包含全部向量表，在写入 APP 页前先检查向量的入口与栈指针。 */
    if (received == 0u && !Boot_AppVectorsValid(page.words, image_size)) {
        image_size = 0;
        return 0;
    }

    /* 缓冲区凑满一页时写入 MTP，未满的最后一页留给 FINISH。 */
    if (offset + length == MTP_SECTOR_SIZE && !write_page(received - offset)) {
        image_size = 0;
        return 0;
    }
    received += length;
    last_size = (uint16_t)length;
    ++next_seq;
    return 1;
}

static int handle_finish(const uint8_t *data, unsigned length, int committed)
{
    uint32_t offset = received & (MTP_SECTOR_SIZE - 1u);
    unsigned i;

    /* FINISH 载荷为 4 字节镜像长度和 4 字节 CRC32，均按大端排列。 */
    if (length != 8u || image_size == 0u || received != image_size ||
        read_be32(data) != image_size || read_be32(data + 4) != image_crc) {
        return 0;
    }
    if (committed) {
        return 1; /* 最终 ACK 丢失时只补发应答，避免重复提交。 */
    }
    /* 尾页未满时用擦除值 0xFF 补齐，再写入 MTP。 */
    if (offset != 0u) {
        for (i = offset; i < sizeof(page.bytes); ++i) {
            page.bytes[i] = 0xFFu;
        }
        if (!write_page(received - offset)) {
            image_size = 0;
            return 0;
        }
    }
    /* 从 MTP 回读实际镜像并校验，通过后才提交 S26。 */
    if (Boot_CheckImage(image_size, image_crc) != BOOT_STATUS_HANDOFF) {
        image_size = 0;
        return 0;
    }

    if (!metadata_append(image_size, image_crc, image_version, BOOT_META_VALID)) {
        image_size = 0;
        return 0;
    }
    return 1;
}

/* 正常跳 APP 前清掉 OTA 标志，避免上次的记录被误读。 */
void BootOta_PrepareJump(void)
{
    if (g_ota_boot_pending == 0u) {
        *(volatile uint32_t *)BOOT_OTA_BOOT_MARK_ADDR = 0u;
    }
}
void BootOta_Listen(void)
{
    unsigned count = 0, length = 0;
    uint32_t last = now();
    uint32_t boot_wait_started = last;
    uint32_t idle = BOOT_WINDOW_MS;
    uint32_t committed_at = 0;
    int committed = 0;

    /* 接续 APP 消费的 0xFE，或重新校验 APP 保存的完整 START。 */
    if (request_seen) {
        int ok = request_length == 0u;
        if (!ok) {
            unsigned payload_size = request_length - 8u;
            if (frame[0] == CMD_START &&
                (((unsigned)frame[3] << 8) | frame[4]) == payload_size &&
                frame[payload_size + 6u] == TAIL &&
                frame[payload_size + 5u] == frame_crc(frame, payload_size + 5u)) {
                ok = handle_start(&frame[5], payload_size);
            }
        }
        request_seen = 0;
        idle = SESSION_MS;
        reply(ok);
        boot_wait_started = last = now();
    }

    for (;;) {
        uint32_t time = now();
        uint32_t status = CMSDK_UART1->LSR;
        uint8_t byte;

        /* 给主机留下重发 FINISH 的时间，尽量等 UART 发送完成后再复位。 */
        if (committed && time - committed_at >= FINISH_WAIT_MS &&
            ((status & CMSDK_UART_LSR_TX_EMPTY_Msk) != 0u ||
             time - committed_at >= FINISH_WAIT_MS + FRAME_GAP_MS)) {
            /* 本芯片实测 NVIC_SystemReset() 不能可靠复位，改为直接跳新 APP。 */
            *(volatile uint32_t *)BOOT_OTA_BOOT_MARK_ADDR = BOOT_OTA_BOOT_MARK_MAGIC;
            g_ota_boot_pending = 1u;
            g_bootloader_status = BOOT_STATUS_HANDOFF;
            return;
        }
        /* START 后按接收活动计时，首写前仍允许返回原先通过校验的 APP。 */
        if (!committed && time - (image_size ? last : boot_wait_started) >= idle) {
            image_size = 0;
            if (g_bootloader_status == BOOT_STATUS_HANDOFF) {
                return;
            }
            boot_wait_started = time;
            idle = SESSION_MS;
        }
        if (count != 0u && time - last >= FRAME_GAP_MS) {
            count = 0;
            reply(0);
        }
        if ((status & 1u) == 0u) {
            continue;
        }
        byte = (uint8_t)CMSDK_UART1->RBR;
        if ((status & UART_ERRORS) != 0u) {
            count = 0;
            continue;
        }
        if (count == 0u) {
            if (byte == TRIGGER) {
                if (!committed) {
                    image_size = 0; /* 重新握手后，需要从 START 重发整包。 */
                }
                idle = SESSION_MS;
                last = now();
                boot_wait_started = last;
                reply(1);
            } else if (byte == HEAD) {
                count = 1;
                last = time;
            }
            continue;
        }

        frame[count++ - 1u] = byte;
        last = time;
        if (count == 6u) {
            length = ((unsigned)frame[3] << 8) | frame[4];
            if (length > DATA_SIZE) {
                count = 0;
                reply(0);
            }
        }
        /* 整帧收齐并通过帧尾和 CRC8 检查后，再按命令分发。 */
        if (count >= 8u && count == length + 8u) {
            const uint8_t *data = &frame[5];
            unsigned seq = ((unsigned)frame[1] << 8) | frame[2];
            int ok = 0;
            count = 0;
            if (byte == TAIL && frame[5u + length] == frame_crc(frame, 5u + length)) {
                switch (frame[0]) {
                case CMD_START:
                    if (!committed) {
                        ok = handle_start(data, length);
                        if (ok) { idle = SESSION_MS; }
                    }
                    break;
                case CMD_DATA:
                    if (!committed) {
                        ok = handle_data(data, length, seq);
                    }
                    break;
                case CMD_FINISH:
                    ok = handle_finish(data, length, committed);
                    if (ok && !committed) {
                        committed = 1;
                        committed_at = now();
                    }
                    break;
                case CMD_ABORT:
                    if (!committed && length == 0u) {
                        image_size = 0;
                        /* 留出 ACK 发送时间。已开始写入时仍留在恢复模式。 */
                        idle = FRAME_GAP_MS;
                        ok = 1;
                    }
                    break;
                }
            }
            reply(ok);
            last = now();
            if (ok) boot_wait_started = last;
        }
    }
}
