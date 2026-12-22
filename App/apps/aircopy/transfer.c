/* AirCopy overlay transfer leaf.  This deliberately keeps the proven Service
 * protocol shape: a 100-word HASH/DATA frame in the forward direction, an
 * eight-word ACK in the reverse direction, grouped CRC probes and idempotent
 * retries.  It is self-contained in the loaded leaf so a full-Flash receiver
 * can overwrite every external app page and keep going. */

#include "aircopy.h"

/* The same source produces six mutually exclusive RX/TX leaves. Keeping each
 * direction and transport self-contained lets FULL FLASH survive replacement of
 * the stored app pool without spending resident firmware space on AirCopy. */
#define AC_VARIANT_AIR    0
#define AC_VARIANT_CABLE  1
#define AC_VARIANT_FLASH  2
#ifndef AC_VARIANT
#error AC_VARIANT must select the AirCopy transfer leaf
#endif
#if AC_VARIANT < AC_VARIANT_AIR || AC_VARIANT > AC_VARIANT_FLASH
#error invalid AC_VARIANT
#endif
#ifndef AC_TRANSFER_ROLE
#error AC_TRANSFER_ROLE must select RX or TX
#endif
#if AC_TRANSFER_ROLE != 0 && AC_TRANSFER_ROLE != 1
#error invalid AC_TRANSFER_ROLE
#endif
#define AC_IS_AIR   (AC_VARIANT == AC_VARIANT_AIR)
#define AC_IS_FLASH (AC_VARIANT == AC_VARIANT_FLASH)
#define AC_BUILD_RX (AC_TRANSFER_ROLE == 0)
#define AC_BUILD_TX (AC_TRANSFER_ROLE == 1)
#define AC_RX_PHASE_NONE 0
#define AC_RX_PHASE_HASH 1
#define AC_RX_PHASE_DATA 2
#ifndef AC_RX_PHASE
#define AC_RX_PHASE AC_RX_PHASE_NONE
#endif
#if AC_RX_PHASE < AC_RX_PHASE_NONE || AC_RX_PHASE > AC_RX_PHASE_DATA
#error invalid AirCopy RX phase
#endif
#if AC_RX_PHASE != AC_RX_PHASE_NONE && (!AC_BUILD_RX || AC_IS_FLASH)
#error phased RX leaves are only valid for normal reception
#endif

#define AC_TYPE_BASE    0xAC30u /* high nibble is the overlay wire version */
#define AC_TYPE_HASH    (AC_TYPE_BASE + 1u)
#define AC_TYPE_DATA    (AC_TYPE_BASE + 2u)
#define AC_TYPE_ACK     (AC_TYPE_BASE + 3u)
#define AC_TYPE_FLASH_HASH (AC_TYPE_BASE + 4u)
#define AC_TYPE_FLASH_HASH_ACK (AC_TYPE_BASE + 5u)
#define AC_TYPE_FLASH_DATA (AC_TYPE_BASE + 6u)
#define AC_TYPE_FLASH_DATA_ACK (AC_TYPE_BASE + 7u)
#define AC_TYPE_DONE    (AC_TYPE_BASE + 8u)
#define AC_TYPE_DONE_ACK (AC_TYPE_BASE + 9u)
#define AC_END          0x1FCAu
#define AC_CTRL_WORDS   8u
#define AC_DATA_WORDS   AC_FRAME_WORDS
#define AC_TX_WORDS     (AC_BUILD_RX ? AC_CTRL_WORDS : AC_DATA_WORDS)
#define AC_RX_WORDS     (AC_BUILD_TX ? AC_CTRL_WORDS : AC_DATA_WORDS)
#define AC_BLOCK_SIZE   64u
#define AC_BLOCK_WORDS  (AC_BLOCK_SIZE / 2u)
#define AC_BLOCKS_PER_FRAME 3u
#define AC_HASH_GROUP_BLOCKS 24u
#define AC_FLASH_DATA_HEADER_WORDS 4u
#define AC_FLASH_HASH_TOTAL_WORD 50u
#define AC_FLASH_DATA_BYTES \
    ((AC_DATA_WORDS - AC_FLASH_DATA_HEADER_WORDS - 2u) * 2u)
#define AC_REJECT_MASK  0xFFFFFFFFu
#define AC_HDR_BLOCK(h) ((h) & 0x0FFFu)
#define AC_HDR_META(h)  ((h) >> 12)
#define AC_MAKE_HDR(block, meta) \
    ((uint16_t)(((uint16_t)(meta) << 12) | ((block) & 0x0FFFu)))
#define AC_RETRIES      3u
/* Resident Service AirCopy uses 150, 2000 and 500 ticks of 10 ms. Keep the
 * overlay on those proven timings; AC_ACK_MS was accidentally ten times too
 * long, which left ER visible on RX for 15 s before TX reported its retry. */
#define AC_ACK_MS       1500u
#define AC_IDLE_MS      20000u
#define AC_DONE_LINGER_MS 5000u
#if AC_IS_AIR
#define AC_QRP_LOW1     1u
#endif

/* Same whitening sequence as resident Service AirCopy.  Word 0 remains clear
 * for frame recognition and END remains clear for framing; header, payload
 * and CRC are whitened symmetrically. */
static const uint16_t wire_mask[8] = {
    0x6C16u, 0xE614u, 0x912Eu, 0x400Du,
    0x3521u, 0x40D5u, 0x0313u, 0x80E9u
};

static void frame_whiten(aircopy_ctx_t *c, uint8_t words)
{
    for (uint8_t i = 0u; i < words - 2u; i++)
        c->frame[i + 1u] ^= wire_mask[i & 7u];
}

#if AC_IS_AIR
enum { REG_02 = 0x02, REG_0B = 0x0B, REG_0C = 0x0C, REG_30 = 0x30,
       REG_36 = 0x36, REG_37 = 0x37, REG_3F = 0x3F, REG_58 = 0x58,
       REG_59 = 0x59, REG_5C = 0x5C, REG_5D = 0x5D, REG_5E = 0x5E,
       REG_5F = 0x5F, REG_70 = 0x70, REG_72 = 0x72 };
#define IRQ_FIFO_FULL (1u << 12)
#define IRQ_RX_DONE   (1u << 13)
#define FSK_LENGTH(words) \
    ((uint16_t)(((((words) * 2u - 1u) & 0x00FFu) << 8) | \
                ((((words) * 2u - 1u) & 0x0700u) >> 3)))
_Static_assert(FSK_LENGTH(AC_DATA_WORDS) == 0xC700u,
               "100-word FSK length encoding");
_Static_assert(FSK_LENGTH(AC_CTRL_WORDS) == 0x0F00u,
               "8-word FSK length encoding");
#endif

static void bytes_clear(void *buffer, uint16_t size)
{
    uint8_t *p = buffer;
    while (size--) *p++ = 0u;
}

#if AC_BUILD_TX
static void bytes_copy(void *to, const void *from, uint16_t size)
{
    uint8_t *d = to;
    const uint8_t *s = from;
    while (size--) *d++ = *s++;
}
#endif

static uint16_t crc16_update(uint16_t crc, const void *buffer, uint16_t size)
{
    const uint8_t *p = buffer;
    while (size--) {
        crc ^= (uint16_t)*p++ << 8;
        for (uint8_t bit = 0u; bit < 8u; bit++)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u)
                                  : (uint16_t)(crc << 1);
    }
    return crc;
}

static uint16_t crc16(const void *buffer, uint16_t size)
{
    return crc16_update(0u, buffer, size);
}

static void frame_begin(aircopy_ctx_t *c, uint16_t type)
{
    bytes_clear(c->frame, AC_TX_WORDS * sizeof(uint16_t));
    c->frame[0] = type;
}

static void frame_finish(aircopy_ctx_t *c)
{
    c->frame[AC_TX_WORDS - 2u] = crc16(
        c->frame, (AC_TX_WORDS - 2u) * sizeof(uint16_t));
    c->frame[AC_TX_WORDS - 1u] = AC_END;
    frame_whiten(c, AC_TX_WORDS);
}

static bool frame_valid(aircopy_ctx_t *c)
{
    if ((c->frame[0] & 0xFFF0u) != AC_TYPE_BASE ||
        c->frame[AC_RX_WORDS - 1u] != AC_END)
        return false;
    frame_whiten(c, AC_RX_WORDS);
    return c->frame[AC_RX_WORDS - 2u] ==
           crc16(c->frame, (AC_RX_WORDS - 2u) * sizeof(uint16_t));
}

static bool expired(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

static bool cancelled(aircopy_ctx_t *c)
{
    /* Once a full-clone receiver has erased its first sector, returning to the
     * firmware would expose a deliberately half-replaced external image. Keep
     * the worker resident until DONE or a physical power cycle. */
    if (c->reboot_required)
        return false;
    if (c->api->get_key() != APP_KEY_EXIT)
        return false;
    c->status = AC_CANCELLED;
    c->dirty = true;
    return true;
}

static void transfer_error(aircopy_ctx_t *c)
{
    if (c->errors < 99u) c->errors++;
    c->dirty = true;
    aircopy_draw();
}

#if AC_RX_PHASE != AC_RX_PHASE_HASH
static void mark_copied(aircopy_ctx_t *c, uint16_t item)
{
    if (c->total == 0u) return;
    const uint32_t first = (uint32_t)(c->api->uidivmod(
        (uint32_t)item * AC_BAR_WIDTH, c->total) & 0xFFFFFFFFu);
    const uint32_t last = (uint32_t)(c->api->uidivmod(
        ((uint32_t)item + 1u) * AC_BAR_WIDTH + c->total - 1u,
        c->total) & 0xFFFFFFFFu);
    for (uint8_t col = (uint8_t)first; col < last && col < AC_BAR_WIDTH; col++)
        c->copied_pixels[col / 8u] |= 1u << (col % 8u);
}
#endif

#if AC_IS_AIR
static void fsk_reset(aircopy_ctx_t *c)
{
    const app_api_t *a = c->api;
    a->bk_write(REG_3F, 0u);
    a->bk_write(REG_59, 0x0068u);
    a->delay_ms(30u);
    a->bk_write(REG_30, 0u);
}

static void fsk_setup(aircopy_ctx_t *c)
{
    const app_api_t *a = c->api;
    a->bk_write(REG_70, 0x00C3u);
    a->bk_write(REG_72, 0x3065u);
    a->bk_write(REG_58, 0x00C1u);
    a->bk_write(REG_5C, 0x5665u);
    a->bk_write(REG_5E, 0x3204u);
}

static void fsk_rx_start(aircopy_ctx_t *c)
{
    const app_api_t *a = c->api;
    c->rx_bytes = 0u; /* word index for AIR */
    fsk_reset(c);
    a->bk_write(REG_5D, FSK_LENGTH(AC_RX_WORDS));
    a->bk_write(REG_02, 0u);
    a->bk_write(REG_3F, 0u);
    a->bk_write(REG_37, 0x9F1Fu);
    a->bk_write(REG_30, 0u);
    a->bk_write(REG_30, 0xBFF1u);
    a->bk_write(REG_3F, IRQ_FIFO_FULL | IRQ_RX_DONE);
    a->bk_write(REG_59, 0x4068u);
    a->bk_write(REG_59, 0x3068u);
}

static void fsk_send(aircopy_ctx_t *c)
{
    const app_api_t *a = c->api;
    fsk_reset(c);
    a->bk_write(REG_5D, FSK_LENGTH(AC_TX_WORDS));
    a->tx_power(AC_QRP_LOW1);
    a->tx_set_params();
    /* tx_end() plus the FSK restore takes longer in an overlay than in the
     * former resident AirCopy path. Keep the peer's preamble behind that
     * turnaround so ACKs and the following DATA frame are not missed. */
    a->delay_ms(100u);
    a->bk_write(REG_3F, 0x8000u);
    a->bk_write(REG_59, 0x8068u);
    a->bk_write(REG_59, 0x0068u);
    for (uint8_t i = 0u; i < AC_TX_WORDS; i++)
        a->bk_write(REG_5F, c->frame[i]);
    a->delay_ms(20u);
    a->bk_write(REG_59, 0x2868u);
    for (uint16_t t = 500u; t && !(a->bk_read(REG_0C) & 1u); t--)
        a->delay_ms(5u);
    a->bk_write(REG_02, 0u);
    a->delay_ms(30u);
    fsk_reset(c);
    a->bk_write(REG_36, 0x0088u);
    a->tx_end();
    fsk_setup(c);
    fsk_rx_start(c);
}

static bool fsk_poll(aircopy_ctx_t *c)
{
    const app_api_t *a = c->api;
    while (a->bk_read(REG_0C) & 1u) {
        a->bk_write(REG_02, 0u);
        const uint16_t irq = a->bk_read(REG_02);
        if (irq & (IRQ_FIFO_FULL | IRQ_RX_DONE)) {
            uint16_t left = AC_RX_WORDS - c->rx_bytes;
            uint8_t words = (irq & IRQ_RX_DONE) ? (uint8_t)left : 4u;
            while (words--) {
                const uint16_t word = a->bk_read(REG_5F);
                if (c->rx_bytes < AC_RX_WORDS)
                    c->frame[c->rx_bytes++] = word;
            }
        }
    }
    if (c->rx_bytes < AC_RX_WORDS)
        return false;
    const bool ok = (a->bk_read(REG_0B) & 0x0010u) == 0u;
    fsk_rx_start(c);
    if (!ok) transfer_error(c);
    return ok;
}
#else

static bool cable_poll(aircopy_ctx_t *c)
{
    uint8_t input[32];
    const uint16_t count = c->api->serial_read(APP_SERIAL_KPLUG,
                                               input, sizeof(input));
    uint8_t *frame = (uint8_t *)c->frame;
    for (uint16_t i = 0u; i < count; i++) {
        const uint8_t byte = input[i];
        /* Frame types are 0xAC31..0xAC39.  Keeping the version and marker in
         * the type word gives the compact Service layout a byte-stream sync
         * point without spending another word in every AIR frame. */
        const bool type_low = (byte & 0xF0u) == 0x30u &&
                              (byte & 0x0Fu) >= 1u &&
                              (byte & 0x0Fu) <= 9u;
        if (c->rx_bytes == 0u && !type_low)
            continue;
        if (c->rx_bytes == 1u && byte != 0xACu) {
            c->rx_bytes = type_low ? 1u : 0u;
            if (type_low) frame[0] = byte;
            continue;
        }
        frame[c->rx_bytes++] = byte;
        if (c->rx_bytes == AC_RX_WORDS * sizeof(uint16_t)) {
            c->rx_bytes = 0u;
            return true;
        }
    }
    return false;
}
#endif

static bool transport_poll(aircopy_ctx_t *c)
{
#if AC_IS_AIR
    return fsk_poll(c);
#else
    return cable_poll(c);
#endif
}

static bool transport_send(aircopy_ctx_t *c)
{
#if AC_IS_AIR
    fsk_send(c);
    return true;
#else
    c->rx_bytes = 0u;
    return c->api->serial_write(APP_SERIAL_KPLUG, c->frame,
                                AC_TX_WORDS * sizeof(uint16_t));
#endif
}

static bool wait_frame(aircopy_ctx_t *c, uint32_t timeout)
{
    const uint32_t deadline = c->api->ticks_ms() + timeout;
    while (!expired(c->api->ticks_ms(), deadline)) {
        if (cancelled(c)) return false;
        if (transport_poll(c)) {
            if (frame_valid(c)) return true;
            transfer_error(c);
        }
        c->api->delay_ms(5u);
        c->api->backlight_update();
    }
    return false;
}

#if AC_BUILD_TX
static bool exchange(aircopy_ctx_t *c, uint16_t ack_type, uint16_t key)
{
    uint16_t saved[AC_TX_WORDS];
    bytes_copy(saved, c->frame, sizeof(saved));
    for (uint8_t retry = 0u; retry < AC_RETRIES; retry++) {
        bytes_copy(c->frame, saved, sizeof(saved));
        if (!transport_send(c)) {
            transfer_error(c);
            continue;
        }
        if (wait_frame(c, AC_ACK_MS) && c->frame[0] == ack_type &&
            c->frame[1] == key) {
            c->errors = 0u;
            return true;
        }
        if (c->status == AC_CANCELLED)
            return false;
        transfer_error(c);
    }
    return false;
}
#endif

static void progress(aircopy_ctx_t *c)
{
    c->dirty = true;
    aircopy_draw();
    if ((c->done & 63u) == 0u)
        c->api->battery_sample();
}

#if AC_RX_PHASE != AC_RX_PHASE_DATA
static uint32_t crc32_update(uint32_t crc, const void *buffer, uint16_t size)
{
    const uint8_t *p = buffer;
    while (size--) {
        crc ^= *p++;
        for (uint8_t bit = 0u; bit < 8u; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static uint8_t group_count(uint16_t start, uint16_t total)
{
    const uint16_t left = total - start;
    return (uint8_t)(left < AC_HASH_GROUP_BLOCKS ? left
                                                 : AC_HASH_GROUP_BLOCKS);
}
#endif

static uint16_t next_pending(uint16_t start, uint8_t count, uint32_t mask)
{
    for (uint8_t i = 0u; i < count; i++)
        if (mask & (1u << i)) return start + i;
    return start + count;
}

#if !AC_IS_FLASH
#if AC_RX_PHASE != AC_RX_PHASE_DATA
static uint16_t normal_total(uint8_t selection)
{
    if (selection < AC_BANKS) return AC_BANK_BLOCKS;
    if (selection == AC_BANKS) return AC_SETTINGS_BLOCKS;
    return AC_ALL_BLOCKS;
}
#endif

static uint32_t normal_address(uint8_t selection, uint16_t block)
{
    uint8_t bank = selection;
    if (selection == 9u) {
        bank = 0u;
        while (bank < AC_BANKS && block >= AC_BANK_BLOCKS) {
            block -= AC_BANK_BLOCKS;
            bank++;
        }
    }
    if (bank == AC_BANKS) {
        if (block < 6u) return 0xA000u + (uint32_t)block * 64u;
        if (block < 8u) return 0x880Eu + (uint32_t)(block - 6u) * 64u;
        if (block < 12u) return 0x9000u + (uint32_t)(block - 8u) * 64u;
        return 0xA180u;
    }
    if (block < 32u) return (uint32_t)bank * 0x800u + block * 64u;
    if (block < 64u) return 0x4000u + (uint32_t)bank * 0x800u +
                             (uint32_t)(block - 32u) * 64u;
    return 0x8000u + (uint32_t)bank * 0x100u +
           (uint32_t)(block - 64u) * 64u;
}

#if AC_RX_PHASE != AC_RX_PHASE_DATA
static bool normal_read(aircopy_ctx_t *c, uint16_t block, uint8_t *data)
{
    const uint32_t logical = normal_address(c->selection, block);
    const uint32_t physical = logical < 0x10000u ? c->flash.bank_base + logical
                                                 : logical;
    if (c->api->flash_ctl(APP_FLASH_READ, physical, data, 64u) != APP_FLASH_OK)
        return false;
    if (logical == 0xA180u) {
        data[11] = data[12] = data[13] = 0xFFu; /* per-radio BatCal */
        for (uint8_t i = 28u; i < 64u; i++) data[i] = 0xFFu;
    }
    return true;
}
#endif

#if AC_BUILD_TX
static bool send_normal(aircopy_ctx_t *c)
{
    const uint16_t total = normal_total(c->selection);
    c->total = total;
    for (uint16_t group = 0u; group < total;) {
        const uint8_t count = group_count(group, total);
        frame_begin(c, AC_TYPE_HASH);
        c->frame[1] = AC_MAKE_HDR(group, c->selection);
        for (uint8_t i = 0u; i < count; i++) {
            uint8_t block[AC_BLOCK_SIZE];
            if (!normal_read(c, group + i, block)) return false;
            const uint32_t crc = crc32_update(0xFFFFFFFFu, block,
                                              sizeof(block)) ^ 0xFFFFFFFFu;
            c->frame[2u + 2u * i] = (uint16_t)crc;
            c->frame[3u + 2u * i] = (uint16_t)(crc >> 16);
        }
        frame_finish(c);
        if (!exchange(c, AC_TYPE_ACK, group) || c->frame[4] != 0u)
            return false;
        uint32_t pending = (uint32_t)c->frame[2] |
                           ((uint32_t)c->frame[3] << 16);
        const uint32_t valid = (1u << count) - 1u;
        if ((pending & ~valid) != 0u || pending == AC_REJECT_MASK)
            return false;
        c->done = next_pending(group, count, pending);
        progress(c);

        while (pending != 0u) {
            const uint16_t start = next_pending(group, count, pending);
            const uint8_t bit = (uint8_t)(start - group);
            const uint32_t sector = normal_address(c->selection, start) &
                                    ~(APP_FLASH_SECTOR_SIZE - 1u);
            uint8_t blocks = 1u;
            while (blocks < AC_BLOCKS_PER_FRAME && bit + blocks < count &&
                   (pending & (1u << (bit + blocks))) &&
                   (normal_address(c->selection, start + blocks) &
                    ~(APP_FLASH_SECTOR_SIZE - 1u)) == sector)
                blocks++;
            frame_begin(c, AC_TYPE_DATA);
            c->frame[1] = AC_MAKE_HDR(start, blocks);
            for (uint8_t i = 0u; i < blocks; i++)
                if (!normal_read(c, start + i,
                        (uint8_t *)&c->frame[2u + i * AC_BLOCK_WORDS]))
                    return false;
            frame_finish(c);
            if (!exchange(c, AC_TYPE_ACK, start) || c->frame[4] != 0u)
                return false;
            const uint32_t sent = ((1u << blocks) - 1u) << bit;
            pending &= ~sent;
            for (uint8_t i = 0u; i < blocks; i++) mark_copied(c, start + i);
            c->done = next_pending(group, count, pending);
            progress(c);
        }
        group += count;
        c->done = group;
        progress(c);
    }
    return true;
}
#endif
#else

static int32_t flash_sector_flags(aircopy_ctx_t *c, uint16_t sector)
{
    return c->api->flash_ctl(APP_FLASH_SECTOR_FLAGS,
        (uint32_t)sector * APP_FLASH_SECTOR_SIZE, NULL, 0u);
}

static bool flash_sector_protected(int32_t flags)
{
    if (flags == APP_FLASH_ERROR ||
        (flags & APP_FLASH_SECTOR_PRESERVE) != 0)
        return true;
#if AC_BUILD_RX
    /* Preserve the receiver's bootstrap app, not the sender's allocation. The
     * resident service captured the current header + mapped pages before the
     * clone could replace the page map itself. */
    return (flags & APP_FLASH_SECTOR_APP) != 0;
#else
    return false;
#endif
}

/* The per-radio bytes of an APP_FLASH_SECTOR_KEEP sector (UV-K10 Pro: the
 * BatCal record of each config bank) read as 0xFF in every sector CRC and
 * every DATA frame: the receiver keeps its own. */
static void flash_keep_fill(int32_t flags, uint16_t at, uint8_t *data,
                            uint16_t size)
{
    if (flags == APP_FLASH_ERROR || (flags & APP_FLASH_SECTOR_KEEP) == 0)
        return;
    uint16_t from = APP_FLASH_KEEP_OFFSET(flags);
    const uint16_t end = from + APP_FLASH_KEEP_SIZE(flags);
    for (; from < end; from++)
        if (from >= at && (uint16_t)(from - at) < size)
            data[from - at] = 0xFFu;
}

static bool flash_sector_crc(aircopy_ctx_t *c, uint16_t sector,
                             int32_t flags, uint32_t *out)
{
    uint8_t chunk[128];
    uint32_t crc = 0xFFFFFFFFu;
    const uint32_t base = (uint32_t)sector * APP_FLASH_SECTOR_SIZE;
    for (uint16_t offset = 0u; offset < APP_FLASH_SECTOR_SIZE;
         offset += sizeof(chunk)) {
        if (c->api->flash_ctl(APP_FLASH_READ, base + offset, chunk,
                              sizeof(chunk)) != APP_FLASH_OK)
            return false;
        flash_keep_fill(flags, offset, chunk, sizeof(chunk));
        crc = crc32_update(crc, chunk, sizeof(chunk));
    }
    *out = crc ^ 0xFFFFFFFFu;
    return true;
}

#if AC_BUILD_TX
static bool send_flash(aircopy_ctx_t *c)
{
    const uint16_t total = AC_FLASH_SECTORS(c);
    c->total = total;
    for (uint16_t group = 0u; group < total;) {
        const uint8_t count = group_count(group, total);
        frame_begin(c, AC_TYPE_FLASH_HASH);
        c->frame[1] = group;
        for (uint8_t i = 0u; i < count; i++) {
            uint32_t crc = 0u;
            const uint16_t sector = group + i;
            const int32_t flags = flash_sector_flags(c, sector);
            if (!flash_sector_protected(flags) &&
                !flash_sector_crc(c, sector, flags, &crc))
                return false;
            c->frame[2u + 2u * i] = (uint16_t)crc;
            c->frame[3u + 2u * i] = (uint16_t)(crc >> 16);
        }
        /* Fail closed before any erase if two radios expose different chips
         * (for example a 4 MiB K10 Pro and a 2 MiB K1). */
        c->frame[AC_FLASH_HASH_TOTAL_WORD] = total;
        frame_finish(c);
        if (!exchange(c, AC_TYPE_FLASH_HASH_ACK, group) || c->frame[4] != 0u)
            return false;
        uint32_t pending = (uint32_t)c->frame[2] |
                           ((uint32_t)c->frame[3] << 16);
        if ((pending & ~((1u << count) - 1u)) != 0u) return false;
        c->done = next_pending(group, count, pending);
        progress(c);

        while (pending != 0u) {
            const uint16_t sector = next_pending(group, count, pending);
            const int32_t flags = flash_sector_flags(c, sector);
            bool stored = false;
            for (uint8_t attempt = 0u; attempt < AC_RETRIES && !stored;
                 attempt++) {
                uint16_t offset = 0u;
                bool restart = false;
                while (offset < APP_FLASH_SECTOR_SIZE) {
                    const uint16_t left = APP_FLASH_SECTOR_SIZE - offset;
                    const uint16_t size = left < AC_FLASH_DATA_BYTES
                                        ? left : AC_FLASH_DATA_BYTES;
                    frame_begin(c, AC_TYPE_FLASH_DATA);
                    c->frame[1] = sector;
                    c->frame[2] = offset;
                    c->frame[3] = size;
                    if (c->api->flash_ctl(APP_FLASH_READ,
                            (uint32_t)sector * APP_FLASH_SECTOR_SIZE + offset,
                            &c->frame[AC_FLASH_DATA_HEADER_WORDS], size) !=
                            APP_FLASH_OK)
                        return false;
                    flash_keep_fill(flags, offset,
                        (uint8_t *)&c->frame[AC_FLASH_DATA_HEADER_WORDS], size);
                    frame_finish(c);
                    if (!exchange(c, AC_TYPE_FLASH_DATA_ACK, sector))
                        return false;
                    if (c->frame[3] != 0u) {
                        transfer_error(c);
                        restart = true;
                        break;
                    }
                    if (c->frame[2] != offset + size) return false;
                    offset += size;
                }
                stored = !restart;
            }
            if (!stored) return false;
            const uint8_t bit = (uint8_t)(sector - group);
            pending &= ~(1u << bit);
            mark_copied(c, sector);
            c->done = next_pending(group, count, pending);
            progress(c);
        }
        group += count;
        c->done = group;
        progress(c);
    }
    return true;
}
#endif
#endif

#if AC_BUILD_TX
static bool send_done(aircopy_ctx_t *c)
{
    frame_begin(c, AC_TYPE_DONE);
    c->frame[1] = c->selection;
    frame_finish(c);
    return exchange(c, AC_TYPE_DONE_ACK, c->selection);
}
#endif

#if AC_BUILD_RX
/* Stay available long enough to acknowledge a retried DONE when the first
 * final ACK was lost. Without this short linger the receiver would already be
 * back in its UI while the sender reported an otherwise successful copy as a
 * failure. */
#if AC_RX_PHASE != AC_RX_PHASE_DATA
static void receive_done_linger(aircopy_ctx_t *c, uint8_t selection)
{
    uint32_t deadline = c->api->ticks_ms() + AC_DONE_LINGER_MS;
    while (!expired(c->api->ticks_ms(), deadline)) {
        if (c->api->get_key() == APP_KEY_EXIT) {
            /* The root reloads the setup leaf after this active leaf returns.
             * Loading it here would overwrite the code still executing. */
            c->setup_requested = true;
            return;
        }
        if (transport_poll(c) && frame_valid(c) &&
            c->frame[0] == AC_TYPE_DONE && c->frame[1] == selection) {
            frame_begin(c, AC_TYPE_DONE_ACK);
            c->frame[1] = selection;
            frame_finish(c);
            transport_send(c);
            deadline = c->api->ticks_ms() + AC_DONE_LINGER_MS;
        }
        c->api->delay_ms(5u);
        c->api->backlight_update();
    }
}
#endif

#if AC_IS_FLASH
static bool flash_store_chunk(aircopy_ctx_t *c, uint16_t sector,
                              uint16_t offset, uint16_t size, int32_t flags)
{
    uint8_t *const data = (uint8_t *)&c->frame[AC_FLASH_DATA_HEADER_WORDS];
    /* 0xFF over the per-radio bytes programs nothing: the receiver's own,
     * programmed back right after the erase, stay. No read-back here: the
     * sector CRC, checked once the sector is complete, verifies every chunk
     * and restarts the sector like a failed chunk would. */
    flash_keep_fill(flags, offset, data, size);
    return c->api->flash_ctl(APP_FLASH_PROGRAM,
        (uint32_t)sector * APP_FLASH_SECTOR_SIZE + offset, data, size) ==
        APP_FLASH_OK;
}

static bool send_control(aircopy_ctx_t *c, uint16_t type, uint16_t key,
                         uint16_t value_low, uint16_t value_high,
                         uint16_t status)
{
    frame_begin(c, type);
    c->frame[1] = key;
    c->frame[2] = value_low;
    c->frame[3] = value_high;
    c->frame[4] = status;
    frame_finish(c);
    return transport_send(c);
}

static bool receive_all(aircopy_ctx_t *c)
{
    uint32_t expected_crc[AC_HASH_GROUP_BLOCKS];
    uint16_t next_group = 0u;
    uint16_t group_start = 0u;
    uint16_t current_sector = 0xFFFFu;
    uint16_t current_offset = 0u;
    uint32_t pending = 0u;
    uint32_t last_mask = 0u;
    int32_t sector_flags = APP_FLASH_OK;
    uint8_t count = 0u;
    bool group_seen = false;
    const uint16_t total = AC_FLASH_SECTORS(c);
    c->selection = AC_FLASH_SELECTION;
    c->total = total;

    for (;;) {
        if (!wait_frame(c, AC_IDLE_MS)) return false;
        const uint16_t type = c->frame[0];
        if (type == AC_TYPE_DONE && c->frame[1] == AC_FLASH_SELECTION) {
            if (next_group != total || pending != 0u ||
                current_offset != 0u)
                continue;
            if (!send_control(c, AC_TYPE_DONE_ACK, AC_FLASH_SELECTION,
                              0u, 0u, 0u))
                return false;
            c->done = c->total;
            c->reboot_required = true;
            c->ui_suspended = false;
            c->status = AC_REBOOT;
            c->dirty = true;
            aircopy_draw();
            receive_done_linger(c, AC_FLASH_SELECTION);
            return true;
        }

        if (type == AC_TYPE_FLASH_HASH) {
            const uint16_t start = c->frame[1];
            if (c->frame[AC_FLASH_HASH_TOTAL_WORD] != total) {
                send_control(c, AC_TYPE_FLASH_HASH_ACK, start,
                             0u, 0u, 1u);
                return false;
            }
            if (group_seen && start == group_start) {
                if (!send_control(c, AC_TYPE_FLASH_HASH_ACK, start,
                                  (uint16_t)last_mask,
                                  (uint16_t)(last_mask >> 16), 0u))
                    return false;
                continue;
            }
            if (start != next_group || pending != 0u ||
                start >= total) {
                transfer_error(c);
                continue;
            }
            group_start = start;
            count = group_count(start, total);
            pending = 0u;
            for (uint8_t i = 0u; i < count; i++) {
                const uint16_t sector = start + i;
                const uint32_t sent = (uint32_t)c->frame[2u + 2u * i] |
                    ((uint32_t)c->frame[3u + 2u * i] << 16);
                expected_crc[i] = sent;
                const int32_t flags = flash_sector_flags(c, sector);
                if (!flash_sector_protected(flags)) {
                    uint32_t local;
                    if (!flash_sector_crc(c, sector, flags, &local))
                        return false;
                    if (local != sent) pending |= 1u << i;
                }
            }
            last_mask = pending;
            group_seen = true;
            current_sector = 0xFFFFu;
            current_offset = 0u;
            c->done = next_pending(group_start, count, pending);
            if (pending == 0u) next_group = group_start + count;
            c->errors = 0u;
            progress(c);
            if (!send_control(c, AC_TYPE_FLASH_HASH_ACK, start,
                              (uint16_t)pending,
                              (uint16_t)(pending >> 16), 0u))
                return false;
            continue;
        }

        if (type != AC_TYPE_FLASH_DATA) continue;
        const uint16_t sector = c->frame[1];
        const uint16_t offset = c->frame[2];
        const uint16_t size = c->frame[3];
        if (!group_seen || sector < group_start ||
            sector >= group_start + count || size == 0u ||
            size > AC_FLASH_DATA_BYTES || offset >= APP_FLASH_SECTOR_SIZE ||
            size > APP_FLASH_SECTOR_SIZE - offset) {
            transfer_error(c);
            continue;
        }
        const uint8_t bit = (uint8_t)(sector - group_start);
        if ((pending & (1u << bit)) == 0u) {
            /* The final DATA ACK was lost; the committed sector must not be
             * erased or programmed a second time. */
            if (!send_control(c, AC_TYPE_FLASH_DATA_ACK, sector,
                              APP_FLASH_SECTOR_SIZE, 0u, 0u))
                return false;
            continue;
        }
        if (sector != next_pending(group_start, count, pending)) {
            transfer_error(c);
            continue;
        }
        if (current_sector == 0xFFFFu) current_sector = sector;
        if (sector != current_sector) {
            transfer_error(c);
            continue;
        }
        if (offset < current_offset) {
            if (!send_control(c, AC_TYPE_FLASH_DATA_ACK, sector,
                              current_offset, 0u, 0u))
                return false;
            continue;
        }
        if (offset != current_offset) {
            transfer_error(c);
            continue;
        }

        if (offset == 0u) {
            c->reboot_required = true;
            const uint32_t base = (uint32_t)sector * APP_FLASH_SECTOR_SIZE;
            sector_flags = flash_sector_flags(c, sector);
            if (sector_flags == APP_FLASH_ERROR) return false;
            if ((sector_flags & APP_FLASH_SECTOR_UI_ASSET) != 0)
                c->ui_suspended = true;
            /* Keep this radio's own bytes (BatCal): read them before the
             * erase and program them back at once. A restarted sector reads
             * them back from there. */
            uint8_t kept[APP_FLASH_KEEP_MAX];
            const uint8_t kept_size =
                (sector_flags & APP_FLASH_SECTOR_KEEP) != 0
                ? APP_FLASH_KEEP_SIZE(sector_flags) : 0u;
            const uint32_t kept_at = base + APP_FLASH_KEEP_OFFSET(sector_flags);
            if (kept_size != 0u &&
                c->api->flash_ctl(APP_FLASH_READ, kept_at, kept,
                                  kept_size) != APP_FLASH_OK)
                return false;
            if (c->api->flash_ctl(APP_FLASH_ERASE, base, NULL, 0u) !=
                    APP_FLASH_OK ||
                (kept_size != 0u &&
                 c->api->flash_ctl(APP_FLASH_PROGRAM, kept_at, kept,
                                   kept_size) != APP_FLASH_OK)) {
                if (!send_control(c, AC_TYPE_FLASH_DATA_ACK, sector,
                                  0u, 0u, 1u))
                    return false;
                continue;
            }
        }
        if (!flash_store_chunk(c, sector, offset, size, sector_flags)) {
            current_offset = 0u;
            transfer_error(c);
            if (!send_control(c, AC_TYPE_FLASH_DATA_ACK, sector,
                              0u, 0u, 1u))
                return false;
            continue;
        }
        current_offset = offset + size;

        if (current_offset == APP_FLASH_SECTOR_SIZE) {
            uint32_t crc;
            if (!flash_sector_crc(c, sector, sector_flags, &crc) ||
                crc != expected_crc[bit]) {
                current_offset = 0u;
                transfer_error(c);
                if (!send_control(c, AC_TYPE_FLASH_DATA_ACK, sector,
                                  0u, 0u, 1u))
                    return false;
                continue;
            }
            pending &= ~(1u << bit);
            mark_copied(c, sector);
            current_sector = 0xFFFFu;
            current_offset = 0u;
            c->done = next_pending(group_start, count, pending);
            if (pending == 0u) next_group = group_start + count;
            progress(c);
        }
        c->errors = 0u;
        if (!send_control(c, AC_TYPE_FLASH_DATA_ACK, sector,
                          offset + size, 0u, 0u))
            return false;
    }
}
#else
static bool send_control(aircopy_ctx_t *c, uint16_t type, uint16_t key,
                         uint16_t value_low, uint16_t value_high,
                         uint16_t status)
{
    frame_begin(c, type);
    c->frame[1] = key;
    c->frame[2] = value_low;
    c->frame[3] = value_high;
    c->frame[4] = status;
    frame_finish(c);
    return transport_send(c);
}

#if AC_RX_PHASE == AC_RX_PHASE_HASH
static bool receive_hash(aircopy_ctx_t *c, aircopy_normal_rx_t *s)
{
    const uint16_t total = normal_total(c->selection);
    c->total = total;

    for (;;) {
        if (!wait_frame(c, AC_IDLE_MS)) return false;
        const uint16_t type = c->frame[0];
        if (type == AC_TYPE_DONE) {
            if (c->frame[1] != c->selection || s->next_group != total ||
                s->pending != 0u)
                continue;
            if (!send_control(c, AC_TYPE_DONE_ACK, c->selection,
                              0u, 0u, 0u))
                return false;
            c->done = c->total;
            c->status = c->reboot_required ? AC_REBOOT : AC_COMPLETE;
            c->dirty = true;
            aircopy_draw();
            receive_done_linger(c, c->selection);
            s->finished = true;
            return true;
        }

        if (type == AC_TYPE_DATA) {
            const uint16_t start = AC_HDR_BLOCK(c->frame[1]);
            const uint8_t blocks = (uint8_t)AC_HDR_META(c->frame[1]);
            if (start == s->last_data && blocks == s->last_data_count &&
                !send_control(c, AC_TYPE_ACK, start, 0u, 0u, 0u))
                return false;
            continue;
        }

        if (type == AC_TYPE_HASH) {
            const uint16_t start = AC_HDR_BLOCK(c->frame[1]);
            const uint8_t selection = (uint8_t)AC_HDR_META(c->frame[1]);
            if (selection != c->selection) {
                send_control(c, AC_TYPE_ACK, start, 0xFFFFu, 0xFFFFu, 1u);
                return false;
            }
            if (s->group_seen && start == s->group_start) {
                if (!send_control(c, AC_TYPE_ACK, start,
                                  (uint16_t)s->last_mask,
                                  (uint16_t)(s->last_mask >> 16), 0u))
                    return false;
                return true;
            }
            if (start != s->next_group || s->pending != 0u || start >= total) {
                transfer_error(c);
                continue;
            }
            s->group_start = start;
            s->count = group_count(start, total);
            s->pending = 0u;
            for (uint8_t i = 0u; i < s->count; i++) {
                uint8_t block[AC_BLOCK_SIZE];
                if (!normal_read(c, start + i, block)) return false;
                const uint32_t local = crc32_update(0xFFFFFFFFu, block,
                    sizeof(block)) ^ 0xFFFFFFFFu;
                const uint32_t sent = (uint32_t)c->frame[2u + 2u * i] |
                    ((uint32_t)c->frame[3u + 2u * i] << 16);
                if (local != sent) s->pending |= 1u << i;
            }
            s->last_mask = s->pending;
            s->group_seen = true;
            s->last_data = 0xFFFFu;
            c->done = next_pending(s->group_start, s->count, s->pending);
            if (s->pending == 0u)
                s->next_group = s->group_start + s->count;
            c->errors = 0u;
            if (!send_control(c, AC_TYPE_ACK, start, (uint16_t)s->pending,
                              (uint16_t)(s->pending >> 16), 0u))
                return false;
            /* With DATA pending, return to the root immediately so it can
             * replace this HASH leaf and arm the DATA leaf before the sender
             * finishes processing the ACK.  The first DATA ACK will redraw
             * both gauges in sync. */
            if (s->pending == 0u) progress(c); else c->dirty = true;
            return true;
        }
    }
}
#endif

#if AC_RX_PHASE == AC_RX_PHASE_DATA
static uint32_t normal_physical(const aircopy_ctx_t *c, uint32_t logical)
{
    return logical < 0x10000u ? c->flash.bank_base + logical : logical;
}

static bool stage_copy(aircopy_ctx_t *c, uint32_t sector,
                       uint16_t from, uint16_t to)
{
    uint8_t chunk[APP_FLASH_CHUNK_MAX];
    while (from < to) {
        uint16_t size = APP_FLASH_CHUNK_MAX -
                        (from & (APP_FLASH_CHUNK_MAX - 1u));
        if (size > to - from) size = to - from;
        if (c->api->flash_ctl(APP_FLASH_READ, sector + from, chunk, size) !=
                APP_FLASH_OK ||
            c->api->flash_ctl(APP_FLASH_PROGRAM,
                c->flash.scratch_base + from, chunk, size) != APP_FLASH_OK)
            return false;
        from += size;
    }
    return true;
}

static bool stage_blocks(aircopy_ctx_t *c, uint32_t sector, uint16_t *filled,
                         uint16_t start, uint8_t count, const uint8_t *data)
{
    for (uint8_t i = 0u; i < count; i++) {
        const uint32_t logical = normal_address(c->selection, start + i);
        const uint32_t address = normal_physical(c, logical);
        if ((address & ~(APP_FLASH_SECTOR_SIZE - 1u)) != sector)
            return false;
        const uint16_t offset = (uint16_t)(address - sector);
        if (offset < *filled || !stage_copy(c, sector, *filled, offset))
            return false;
        const uint8_t *source = data + (uint16_t)i * AC_BLOCK_SIZE;
        if (logical == 0xA180u) {
            uint8_t preserved[AC_BLOCK_SIZE];
            if (c->api->flash_ctl(APP_FLASH_READ, address, preserved,
                                  sizeof(preserved)) != APP_FLASH_OK)
                return false;
            for (uint8_t j = 0u; j < 11u; j++) preserved[j] = source[j];
            for (uint8_t j = 14u; j < 28u; j++) preserved[j] = source[j];
            source = preserved;
            if (c->api->flash_ctl(APP_FLASH_PROGRAM,
                    c->flash.scratch_base + offset, (void *)source,
                    AC_BLOCK_SIZE) != APP_FLASH_OK)
                return false;
        } else if (c->api->flash_ctl(APP_FLASH_PROGRAM,
                       c->flash.scratch_base + offset, (void *)source,
                       AC_BLOCK_SIZE) != APP_FLASH_OK) {
            return false;
        }
        *filled = offset + AC_BLOCK_SIZE;
    }
    return true;
}

static bool stage_commit(aircopy_ctx_t *c, uint32_t sector, uint16_t filled)
{
    uint8_t chunk[APP_FLASH_CHUNK_MAX];
    if (!stage_copy(c, sector, filled, APP_FLASH_SECTOR_SIZE)) return false;
    uint16_t expected = 0u;
    for (uint16_t offset = 0u; offset < APP_FLASH_SECTOR_SIZE;
         offset += sizeof(chunk)) {
        if (c->api->flash_ctl(APP_FLASH_READ,
                c->flash.scratch_base + offset, chunk, sizeof(chunk)) !=
                APP_FLASH_OK)
            return false;
        expected = crc16_update(expected, chunk, sizeof(chunk));
    }
    if (c->selection >= AC_BANKS) c->reboot_required = true;
    if (c->api->flash_ctl(APP_FLASH_ERASE, sector, NULL, 0u) != APP_FLASH_OK)
        return false;
    uint16_t actual = 0u;
    for (uint16_t offset = 0u; offset < APP_FLASH_SECTOR_SIZE;
         offset += sizeof(chunk)) {
        if (c->api->flash_ctl(APP_FLASH_READ,
                c->flash.scratch_base + offset, chunk, sizeof(chunk)) !=
                APP_FLASH_OK ||
            c->api->flash_ctl(APP_FLASH_PROGRAM, sector + offset, chunk,
                              sizeof(chunk)) != APP_FLASH_OK ||
            c->api->flash_ctl(APP_FLASH_READ, sector + offset, chunk,
                              sizeof(chunk)) != APP_FLASH_OK)
            return false;
        actual = crc16_update(actual, chunk, sizeof(chunk));
    }
    return actual == expected;
}

static bool receive_data(aircopy_ctx_t *c, aircopy_normal_rx_t *s)
{
    uint32_t staged_sector = 0u;
    uint16_t staged_to = 0u;
    bool staging = false;
    for (;;) {
        if (!wait_frame(c, AC_IDLE_MS)) return false;
        const uint16_t type = c->frame[0];
        if (type == AC_TYPE_HASH) {
            const uint16_t start = AC_HDR_BLOCK(c->frame[1]);
            if (s->group_seen && start == s->group_start &&
                !send_control(c, AC_TYPE_ACK, start,
                              (uint16_t)s->last_mask,
                              (uint16_t)(s->last_mask >> 16), 0u))
                return false;
            continue;
        }
        if (type != AC_TYPE_DATA) continue;
        const uint16_t start = AC_HDR_BLOCK(c->frame[1]);
        const uint8_t blocks = (uint8_t)AC_HDR_META(c->frame[1]);
        if (start == s->last_data && blocks == s->last_data_count) {
            if (!send_control(c, AC_TYPE_ACK, start, 0u, 0u, 0u))
                return false;
            continue;
        }
        if (!s->group_seen || blocks == 0u ||
            blocks > AC_BLOCKS_PER_FRAME || start < s->group_start ||
            start + blocks > s->group_start + s->count) {
            transfer_error(c);
            continue;
        }
        const uint8_t bit = (uint8_t)(start - s->group_start);
        const uint32_t frame_mask = ((1u << blocks) - 1u) << bit;
        if (start != next_pending(s->group_start, s->count, s->pending) ||
            (s->pending & frame_mask) != frame_mask) {
            transfer_error(c);
            continue;
        }
        if (c->selection >= AC_BANKS && !c->resume_disarmed) {
                if (c->api->flash_ctl(APP_FLASH_DISARM_RESUME, 0u, NULL, 0u) !=
                        APP_FLASH_OK)
                    return false;
                c->resume_disarmed = true;
        }
        const uint8_t *const received = (const uint8_t *)&c->frame[2];
        const uint32_t sector = normal_physical(c,
            normal_address(c->selection, start)) &
            ~(APP_FLASH_SECTOR_SIZE - 1u);
        if (!staging) {
            if (c->api->flash_ctl(APP_FLASH_ERASE, c->flash.scratch_base,
                                  NULL, 0u) != APP_FLASH_OK) {
                c->errors = 91u;
                return false;
            }
            staged_sector = sector;
            staged_to = 0u;
            staging = true;
        }
        if (sector != staged_sector ||
            !stage_blocks(c, staged_sector, &staged_to,
                          start, blocks, received)) {
            c->errors = 92u;
            return false;
        }
        s->pending &= ~frame_mask;
        s->last_data = start;
        s->last_data_count = blocks;
        const uint16_t next = next_pending(s->group_start, s->count,
                                           s->pending);
        const bool sector_done = s->pending == 0u ||
            (normal_physical(c, normal_address(c->selection, next)) &
             ~(APP_FLASH_SECTOR_SIZE - 1u)) != staged_sector;
        if (sector_done) {
            if (!stage_commit(c, staged_sector, staged_to)) {
                c->errors = 93u;
                return false;
            }
            staging = false;
        }
        for (uint8_t i = 0u; i < blocks; i++) mark_copied(c, start + i);
        c->done = next;
        if (s->pending == 0u) s->next_group = s->group_start + s->count;
        c->errors = 0u;
        if (!send_control(c, AC_TYPE_ACK, start, 0u, 0u, 0u))
            return false;
        progress(c);
        if (s->pending == 0u) return true;
    }
}
#endif
#endif

#endif /* AC_BUILD_RX */

#if AC_VARIANT == AC_VARIANT_AIR && AC_RX_PHASE == AC_RX_PHASE_HASH
#define AC_TRANSFER_ENTRY aircopy_transfer_air_rx_hash
#define AC_PHASED_RX 1
#elif AC_VARIANT == AC_VARIANT_AIR && AC_RX_PHASE == AC_RX_PHASE_DATA
#define AC_TRANSFER_ENTRY aircopy_transfer_air_rx_data
#define AC_PHASED_RX 1
#elif AC_VARIANT == AC_VARIANT_AIR
#define AC_TRANSFER_ENTRY aircopy_transfer_air_tx
#elif AC_VARIANT == AC_VARIANT_CABLE && AC_RX_PHASE == AC_RX_PHASE_HASH
#define AC_TRANSFER_ENTRY aircopy_transfer_cable_rx_hash
#define AC_PHASED_RX 1
#elif AC_VARIANT == AC_VARIANT_CABLE && AC_RX_PHASE == AC_RX_PHASE_DATA
#define AC_TRANSFER_ENTRY aircopy_transfer_cable_rx_data
#define AC_PHASED_RX 1
#elif AC_VARIANT == AC_VARIANT_CABLE
#define AC_TRANSFER_ENTRY aircopy_transfer_cable_tx
#elif AC_BUILD_RX
#define AC_TRANSFER_ENTRY aircopy_transfer_flash_rx
#else
#define AC_TRANSFER_ENTRY aircopy_transfer_flash_tx
#endif

#ifdef AC_PHASED_RX
bool AC_TRANSFER_ENTRY(aircopy_ctx_t *c, aircopy_normal_rx_t *state)
#else
bool AC_TRANSFER_ENTRY(aircopy_ctx_t *c)
#endif
{
    c->draw = aircopy_transfer_draw;
#ifndef AC_PHASED_RX
    aircopy_draw();
#endif
#if AC_IS_AIR
    fsk_setup(c);
    fsk_rx_start(c);
#else
    if (!(c->api->serial_ctl(APP_SERIAL_KPLUG, 460800u) & APP_SERIAL_OK))
        return false;
    c->rx_bytes = 0u;
#if AC_IS_FLASH && AC_BUILD_RX
    if (c->api->flash_ctl(APP_FLASH_DISARM_RESUME, 0u, NULL, 0u) != APP_FLASH_OK)
        return false;
    c->resume_disarmed = true;
#endif
#endif

#if AC_RX_PHASE == AC_RX_PHASE_HASH
    if (!state->group_seen) aircopy_draw();
#endif

#if AC_RX_PHASE == AC_RX_PHASE_HASH
    const bool ok = receive_hash(c, state);
#elif AC_RX_PHASE == AC_RX_PHASE_DATA
    const bool ok = receive_data(c, state);
#elif AC_BUILD_RX
    const bool ok = receive_all(c);
#elif AC_IS_FLASH
    const bool ok = send_flash(c) && send_done(c);
#else
    const bool ok = send_normal(c) && send_done(c);
#endif
#if AC_IS_AIR
    fsk_reset(c);
#endif
    return ok;
}
