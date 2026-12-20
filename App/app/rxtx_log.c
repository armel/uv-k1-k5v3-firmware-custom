/* Copyright 2026
 *
 * Licensed under the Apache License, Version 2.0.
 */

/*
 * RX/TX log: every RX and TX session goes to a ring of 32-byte entries in
 * external flash while the RfLog setting is on. K5Viewer exports it, and the
 * RF Log overlay app reads and clears it through RXTX_LOG_AppCtl (rflog_ctl,
 * API level 7). The firmware has no screen of its own for it.
 */

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG

#include <assert.h>
#include <stddef.h>
#include <string.h>

#include "app/rxtx_log.h"
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
#include "apps/app_api.h"
#endif
#include "driver/bk4819.h"
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
#include "driver/mb_flash.h"
#endif
#include "driver/py25q16.h"
#include "helper/battery.h"
#include "misc.h"
#include "settings.h"
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
#include "ui/multiboot.h"
#endif

#define RXTX_LOG_FLASH_BASE          0x018000u
#define RXTX_LOG_FLASH_SECTOR_SIZE   0x1000u
#define RXTX_LOG_FLASH_SECTOR_COUNT  8u
#define RXTX_LOG_FLASH_SIZE          (RXTX_LOG_FLASH_SECTOR_SIZE * RXTX_LOG_FLASH_SECTOR_COUNT)
#define RXTX_LOG_FLASH_END           (RXTX_LOG_FLASH_BASE + RXTX_LOG_FLASH_SIZE)
#define RXTX_LOG_SLOT_COUNT          (RXTX_LOG_FLASH_SIZE / sizeof(RXTX_LogFlashEntry_t))
#define RXTX_LOG_ENTRY_COMMIT        0xA5u
#define RXTX_LOG_CHANNEL_NONE        0xFFFFu
#define RXTX_LOG_FLAG_TX             (1u << 0)
// (1u << 1) was FLAG_NAMED, retired: names are resolved from the channel.
#define RXTX_LOG_FLAG_MONITOR        (1u << 2)
#define RXTX_LOG_FLAG_SESSION        (1u << 3)
// Bits 5..7 store config bank + 1; zero identifies legacy untagged rows.
#define RXTX_LOG_CONFIG_BANK_SHIFT   5u
#define RXTX_LOG_SMETER_UNKNOWN      0xFFu
// battVolt stores centivolts above 6.00 V, saturating at 8.54 V (254).
#define RXTX_LOG_BATT_UNKNOWN        0xFFu
#define RXTX_LOG_BATT_OFFSET         600u

// The fields written by RXTX_LOG_WriteEntry(), in flash order: the prefix of
// RXTX_LogFlashEntry_t up to and including battVolt, copied in one pass. The
// channel name is not stored: it is resolved from `channel` when exported.
typedef struct {
    uint32_t frequency;
    uint32_t trafficSeq;
    uint16_t durationSeconds;
    uint16_t channel;
    uint8_t  flags;
    uint8_t  sMeter;
    uint8_t  battVolt;
} RXTX_LogEntry_t;

typedef struct __attribute__((packed)) {
    // The fields of RXTX_LogEntry_t come first, so it is copied in one pass.
    // Scan-only fields (sequence) sit past that prefix.
    uint32_t frequency;
    uint32_t trafficSeq;
    uint16_t durationSeconds;
    uint16_t channel;
    uint8_t  flags;
    uint8_t  sMeter;
    uint8_t  battVolt;
    // Padding byte, written as 0xFF like reserved. It keeps sequence 32-bit
    // aligned: Cortex-M0+ forbids unaligned word access, so without it the
    // compiler falls back to byte-wise loads/stores that cost flash.
    uint8_t  pad;
    uint32_t sequence;
    uint8_t  reserved[10];
    uint8_t  crc;
    uint8_t  commit;
} RXTX_LogFlashEntry_t;

static_assert(sizeof(RXTX_LogFlashEntry_t) == 32);
static_assert(offsetof(RXTX_LogFlashEntry_t, sequence) % 4 == 0);
static_assert((RXTX_LOG_FLASH_BASE % RXTX_LOG_FLASH_SECTOR_SIZE) == 0);
static_assert(RXTX_LOG_FLASH_END == 0x020000u);
// The slot arithmetic of RXTX_LOG_AppWalk() wraps with a mask.
static_assert((RXTX_LOG_SLOT_COUNT & (RXTX_LOG_SLOT_COUNT - 1u)) == 0);
#ifdef PY25Q16_BANK_SHARED_FROM
// Above the config banks: physical and bank-mapped addresses are the same, so
// RXTX_LOG_Clear() may erase with PY25Q16_SectorErasePhysical().
static_assert(RXTX_LOG_FLASH_BASE >= PY25Q16_BANK_SHARED_FROM);
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
static_assert(RXTX_LOG_SLOT_COUNT == APP_RFLOG_SLOTS);
static_assert(RXTX_LOG_FLAG_TX == APP_RFLOG_TX &&
              RXTX_LOG_FLAG_MONITOR == APP_RFLOG_MONITOR &&
              RXTX_LOG_FLAG_SESSION == APP_RFLOG_SESSION);
static_assert(RXTX_LOG_CHANNEL_NONE == APP_RFLOG_NO_CHANNEL &&
              RXTX_LOG_BATT_UNKNOWN == APP_RFLOG_BATT_UNKNOWN);
#endif

#define RXTX_LOG_ENTRY_COPY_SIZE offsetof(RXTX_LogFlashEntry_t, pad)

// RXTX_LogEntry_t (RAM) and RXTX_LogFlashEntry_t must stay byte-identical for
// the copied prefix.
static_assert(RXTX_LOG_ENTRY_COPY_SIZE == offsetof(RXTX_LogEntry_t, battVolt) + sizeof(((RXTX_LogEntry_t *)0)->battVolt));
static_assert(sizeof(RXTX_LogEntry_t) >= RXTX_LOG_ENTRY_COPY_SIZE);
#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
// Both sizes are hardcoded in k5viewer.js (RF_LOG_ROW_SIZE and
// RF_LOG_PACKET_SIZE): pin them so a struct change breaks the build
// instead of the viewer.
static_assert(sizeof(RXTX_LogK5ViewerRow_t) == 25);
static_assert(RXTX_LOG_K5VIEWER_PACKET_SIZE == 1629);
static_assert(RXTX_LOG_K5VIEWER_HISTORY_PACKET_SIZE == 1600);
#endif

static bool            gEnabled;        // the RfLog setting
static bool            gLastIsMarker;   // the newest stored entry is a session marker
static bool            gLogHasTraffic;
static uint32_t        gNextSequence;
static uint32_t        gNextTrafficSequence;
static uint32_t        gNextFlashAddress;

static bool            gSessionActive;
static uint8_t         gSessionFlags;
static uint32_t        gSessionFrequency;
static uint16_t        gSessionChannel;
static uint16_t        gSessionTicks500ms;
static uint8_t         gSessionSMeter;
static uint8_t         gSessionBattVolt;
static bool            gSuspended;

bool RXTX_LOG_IsEnabled(void)
{
    return gEnabled;
}

static void RXTX_LOG_ResetActiveSession(void)
{
    gSessionActive   = false;
    gSessionSMeter   = RXTX_LOG_SMETER_UNKNOWN;
    gSessionBattVolt = RXTX_LOG_BATT_UNKNOWN;
}

static uint8_t RXTX_LOG_Crc8(const void *data, uint16_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    uint8_t crc = 0x5Au;

    while (size-- > 0) {
        crc ^= *p++;
        for (uint8_t bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80u) ? (uint8_t)((crc << 1) ^ 0x31u) : (uint8_t)(crc << 1);
        }
    }

    return crc;
}

static bool RXTX_LOG_IsValidFlashEntry(const RXTX_LogFlashEntry_t *entry)
{
    if (entry->commit != RXTX_LOG_ENTRY_COMMIT ||
        entry->sequence == 0xFFFFFFFFu ||
        entry->frequency == 0xFFFFFFFFu)
        return false;

    return entry->crc == RXTX_LOG_Crc8(entry, sizeof(*entry) - 2);
}

static bool RXTX_LOG_IsBlankFlashEntry(const RXTX_LogFlashEntry_t *entry)
{
    const uint8_t *p = (const uint8_t *)entry;

    for (uint8_t i = 0; i < sizeof(*entry); i++) {
        if (p[i] != 0xFFu)
            return false;
    }

    return true;
}

// name[11]: up to 10 characters and the NUL.
static void RXTX_LOG_FetchChannelName(char *name, uint16_t channel, uint8_t flags)
{
    name[0] = 0;

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    const uint8_t storedBank = flags >> RXTX_LOG_CONFIG_BANK_SHIFT;
    if (storedBank != 0) {
        const uint8_t bank = storedBank - 1u;
        if (bank >= MB_BANK_COUNT || !IS_MR_CHANNEL(channel))
            return;

        PY25Q16_ReadBufferPhysical(MB_BankBase(bank) + 0x004000u + (uint32_t)channel * 16u,
                                   name, 10u);
        uint8_t i;
        for (i = 0; i < 10u && name[i] >= 32 && name[i] <= 127; i++)
            ;
        while (i > 0 && name[i - 1u] == ' ')
            i--;
        name[i] = 0;
        return;
    }
#else
    (void)flags;
#endif

    SETTINGS_FetchChannelName(name, channel);
}

static bool RXTX_LOG_IsTrafficFlags(uint8_t flags)
{
    return (flags & RXTX_LOG_FLAG_SESSION) == 0;
}

// Traffic rows older than the RXTX_LOG_VISIBLE_COUNT newest are not shown.
// inline: a build with neither K5Viewer nor overlay apps does not use it.
static inline bool RXTX_LOG_IsPastVisible(const RXTX_LogFlashEntry_t *entry)
{
    return RXTX_LOG_IsTrafficFlags(entry->flags) &&
           (gNextTrafficSequence - 1u - entry->trafficSeq) >= RXTX_LOG_VISIBLE_COUNT;
}

static void RXTX_LOG_UpdateSessionMeters(void)
{
    if (!gSessionActive)
        return;

    // Track the lowest battery voltage seen during the session: under TX
    // load this is the sag, which rebounds as soon as the PA keys off.
    const uint16_t volt = gBatteryVoltageAverage;
    const uint8_t battVolt = volt <= RXTX_LOG_BATT_OFFSET
        ? 0
        : (uint8_t)MIN(volt - RXTX_LOG_BATT_OFFSET, 254u);
    if (battVolt < gSessionBattVolt)
        gSessionBattVolt = battVolt;

    if ((gSessionFlags & RXTX_LOG_FLAG_TX) != 0)
        return;

    const int16_t rssiDbm =
        BK4819_GetRSSI_dBm()
        + dBmCorrTable[gRxVfo->Band];
    const uint8_t sMeter = rssiDbm >= -93
        ? (uint8_t)(9u + MIN((uint8_t)(rssiDbm + 93), 40u))
        : (rssiDbm < -141 ? 0 : (uint8_t)((rssiDbm + 147) / 6));

    if (gSessionSMeter == RXTX_LOG_SMETER_UNKNOWN || sMeter > gSessionSMeter)
        gSessionSMeter = sMeter;
}

static uint32_t RXTX_LOG_SlotToAddress(uint16_t slot)
{
    return RXTX_LOG_FLASH_BASE + ((uint32_t)slot * sizeof(RXTX_LogFlashEntry_t));
}

static uint16_t RXTX_LOG_AddressToSlot(uint32_t address)
{
    return (uint16_t)((address - RXTX_LOG_FLASH_BASE) / sizeof(RXTX_LogFlashEntry_t));
}

static uint16_t RXTX_LOG_PreviousSlot(uint16_t slot)
{
    return slot == 0 ? (uint16_t)(RXTX_LOG_SLOT_COUNT - 1u) : (uint16_t)(slot - 1u);
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
static uint16_t RXTX_LOG_NextSlot(uint16_t slot)
{
    return (uint16_t)(slot + 1u) >= RXTX_LOG_SLOT_COUNT ? 0 : (uint16_t)(slot + 1u);
}

// The log is empty after RXTX_LOG_Clear (the RF Log app only).
static void RXTX_LOG_ResetLogCounters(void)
{
    gLogHasTraffic       = false;
    gLastIsMarker        = false;
    gNextSequence        = 0;
    gNextTrafficSequence = 0;
    gNextFlashAddress    = RXTX_LOG_FLASH_BASE;
}
#endif

static bool RXTX_LOG_SlotIsBlank(uint32_t address)
{
    RXTX_LogFlashEntry_t entry;

    PY25Q16_ReadBuffer(address, &entry, sizeof(entry));

    return RXTX_LOG_IsBlankFlashEntry(&entry);
}

static void RXTX_LOG_PrepareNextSlot(void)
{
    if (gNextFlashAddress >= RXTX_LOG_FLASH_END)
        gNextFlashAddress = RXTX_LOG_FLASH_BASE;

    if (!RXTX_LOG_SlotIsBlank(gNextFlashAddress)) {
        if ((gNextFlashAddress % RXTX_LOG_FLASH_SECTOR_SIZE) != 0) {
            gNextFlashAddress += RXTX_LOG_FLASH_SECTOR_SIZE - (gNextFlashAddress % RXTX_LOG_FLASH_SECTOR_SIZE);
            if (gNextFlashAddress >= RXTX_LOG_FLASH_END)
                gNextFlashAddress = RXTX_LOG_FLASH_BASE;
        }

        if (!RXTX_LOG_SlotIsBlank(gNextFlashAddress)) {
            const uint32_t sector = gNextFlashAddress - (gNextFlashAddress % RXTX_LOG_FLASH_SECTOR_SIZE);
            PY25Q16_SectorErase(sector);
        }
    }
}

static void RXTX_LOG_AdvanceFlashAddress(void)
{
    gNextFlashAddress += sizeof(RXTX_LogFlashEntry_t);
    if (gNextFlashAddress >= RXTX_LOG_FLASH_END)
        gNextFlashAddress = RXTX_LOG_FLASH_BASE;
}

static void RXTX_LOG_WriteEntry(const RXTX_LogEntry_t *src)
{
    RXTX_LogFlashEntry_t entry;
    uint8_t commit = RXTX_LOG_ENTRY_COMMIT;

    memset(&entry, 0xFF, sizeof(entry));
    memcpy(&entry, src, RXTX_LOG_ENTRY_COPY_SIZE);
    entry.sequence = gNextSequence++;
    entry.crc = RXTX_LOG_Crc8(&entry, sizeof(entry) - 2);

    RXTX_LOG_PrepareNextSlot();

    PY25Q16_WriteBuffer(gNextFlashAddress, &entry, sizeof(entry), false);
    PY25Q16_WriteBuffer(gNextFlashAddress + sizeof(entry) - 1u, &commit, 1, false);
    RXTX_LOG_AdvanceFlashAddress();
    gLastIsMarker = (src->flags & RXTX_LOG_FLAG_SESSION) != 0;
}

// A separator before the first row of a power-on or of a RfLog switch-on.
// Skipped when the log already ends with one (repeated reboots with no RX/TX
// in between), to avoid stacking empty separators.
static void RXTX_LOG_WriteSessionMarker(void)
{
    if (gLastIsMarker)
        return;

    RXTX_LogEntry_t entry;

    memset(&entry, 0, sizeof(entry));
    // Markers share the ordinal of the next traffic row. Their flash
    // sequence remains unique and is used to order them in K5Viewer.
    entry.trafficSeq = gNextTrafficSequence;
    entry.channel  = RXTX_LOG_CHANNEL_NONE;
    entry.flags    = RXTX_LOG_FLAG_SESSION;
    entry.sMeter   = RXTX_LOG_SMETER_UNKNOWN;
    entry.battVolt = RXTX_LOG_BATT_UNKNOWN;

    RXTX_LOG_WriteEntry(&entry);
}

#ifdef ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER
static uint32_t RXTX_LOG_K5ViewerMix(uint32_t hash, uint32_t value)
{
    hash ^= value & 0xFFu;
    hash *= 16777619u;
    hash ^= (value >> 8) & 0xFFu;
    hash *= 16777619u;
    hash ^= (value >> 16) & 0xFFu;
    hash *= 16777619u;
    hash ^= (value >> 24) & 0xFFu;
    hash *= 16777619u;
    return hash;
}

uint32_t RXTX_LOG_K5ViewerSignature(void)
{
    uint32_t hash = 2166136261u;

    hash = RXTX_LOG_K5ViewerMix(hash, RXTX_LOG_IsEnabled());
    hash = RXTX_LOG_K5ViewerMix(hash, gSessionActive);
    hash = RXTX_LOG_K5ViewerMix(hash, gLogHasTraffic);
    hash = RXTX_LOG_K5ViewerMix(hash, gNextTrafficSequence);
    hash = RXTX_LOG_K5ViewerMix(hash, gSessionFlags);
    hash = RXTX_LOG_K5ViewerMix(hash, gSessionFrequency);
    hash = RXTX_LOG_K5ViewerMix(hash, gSessionChannel);
    // Mix the exported seconds, not the raw ticks: two consecutive ticks
    // map to the same durationSeconds, hashing them would resend an
    // identical packet every 500 ms during an active session.
    hash = RXTX_LOG_K5ViewerMix(hash, (uint32_t)((gSessionTicks500ms + 1u) / 2u));
    hash = RXTX_LOG_K5ViewerMix(hash, gSessionSMeter);
    hash = RXTX_LOG_K5ViewerMix(hash, gSessionBattVolt);

    return hash;
}

static void RXTX_LOG_SetK5ViewerChannelName(RXTX_LogK5ViewerRow_t *row,
                                             uint16_t channel,
                                             uint8_t flags)
{
    memset(row->channelName, 0, sizeof(row->channelName));

    if (channel == RXTX_LOG_CHANNEL_NONE)
        return;

    char name[RXTX_LOG_K5VIEWER_NAME_LENGTH + 1u];
    RXTX_LOG_FetchChannelName(name, channel, flags);
    for (uint8_t i = 0; i < RXTX_LOG_K5VIEWER_NAME_LENGTH && name[i] != 0; i++)
        row->channelName[i] = name[i];
}

static void RXTX_LOG_CopyK5ViewerRow(RXTX_LogK5ViewerRow_t *dst, const RXTX_LogFlashEntry_t *src)
{
    dst->frequency       = src->frequency;
    dst->trafficSeq      = src->sequence;
    dst->durationSeconds = src->durationSeconds;
    dst->channel         = src->channel;
    dst->flags           = src->flags;
    dst->meter           = src->sMeter;
    dst->battVolt        = src->battVolt;
    RXTX_LOG_SetK5ViewerChannelName(dst, src->channel, src->flags);
}

// Send up to `count` rows whose flash sequence is below `beforeSeq`, newest
// first, scanning the ring backwards from the write head and zero-padding
// past the last valid entry. Returns the sequence of the oldest row
// sent when more visible history remains below it, 0 otherwise: feeding
// that value back as the next `beforeSeq` pages through the whole
// visible history without duplicating or skipping rows, even while new
// traffic keeps landing between pages (new entries sit above the bound).
static uint32_t RXTX_LOG_SendK5ViewerRows(uint32_t beforeSeq, uint8_t count,
                                          void (*send)(const uint8_t *data, uint16_t size))
{
    RXTX_LogK5ViewerRow_t row;
    uint8_t rowsSent = 0;
    uint32_t nextBefore = 0;
    bool trafficLimitReached = false;

    if (gLogHasTraffic && beforeSeq > 0) {
        uint16_t slot = RXTX_LOG_AddressToSlot(gNextFlashAddress);

        for (uint16_t scanned = 0; scanned < RXTX_LOG_SLOT_COUNT && rowsSent < count; scanned++) {
            RXTX_LogFlashEntry_t flashEntry;

            slot = RXTX_LOG_PreviousSlot(slot);
            PY25Q16_ReadBuffer(RXTX_LOG_SlotToAddress(slot), &flashEntry, sizeof(flashEntry));

            if (RXTX_LOG_IsBlankFlashEntry(&flashEntry))
                break;
            if (!RXTX_LOG_IsValidFlashEntry(&flashEntry))
                continue;

            if (RXTX_LOG_IsPastVisible(&flashEntry)) {
                trafficLimitReached = true;
                break;
            }

            if (flashEntry.sequence < beforeSeq) {
                RXTX_LOG_CopyK5ViewerRow(&row, &flashEntry);
                send((const uint8_t *)&row, sizeof(row));
                rowsSent++;
                nextBefore = flashEntry.sequence;
            }
        }
    }

    // A short page means the log ran out. Reaching 512 traffic rows is
    // equally final; session markers never consume one of those rows.
    if (rowsSent < count || trafficLimitReached)
        nextBefore = 0;

    memset(&row, 0, sizeof(row));
    while (rowsSent++ < count)
        send((const uint8_t *)&row, sizeof(row));

    return nextBefore;
}

// Stream the whole packet through `send` without ever holding it in RAM:
// peak stack stays at one row plus one flash entry. The row area is always
// full-length; rowCount is not known before scanning, so the header
// announces every slot and padding rows are all-zero (the viewer already
// skips rows with frequency == 0).
void RXTX_LOG_SendK5ViewerPacket(void (*send)(const uint8_t *data, uint16_t size))
{
    RXTX_LogK5ViewerRow_t row;

    uint8_t header[4] = {RXTX_LOG_K5VIEWER_VERSION, 0, RXTX_LOG_K5VIEWER_ROW_COUNT, 0};
    if (!RXTX_LOG_IsEnabled()) {
        header[1] = RXTX_LOG_K5VIEWER_STATUS_DISABLED;
        header[2] = 0;
        send(header, sizeof(header));
        return;
    }

    if (gSessionActive)
        header[1] |= RXTX_LOG_K5VIEWER_STATUS_ACTIVE;
    if (gLogHasTraffic)
        header[1] |= RXTX_LOG_K5VIEWER_STATUS_HAS_TRAFFIC;
    send(header, sizeof(header));

    row.frequency       = gSessionFrequency;
    row.trafficSeq      = gNextSequence;
    row.durationSeconds = (gSessionTicks500ms + 1u) / 2u;
    row.channel         = gSessionChannel;
    row.flags           = gSessionFlags;
    row.meter           = gSessionSMeter;
    row.battVolt        = gSessionBattVolt;
    RXTX_LOG_SetK5ViewerChannelName(&row, gSessionChannel, gSessionFlags);
    send((const uint8_t *)&row, sizeof(row));
    RXTX_LOG_SendK5ViewerRows(gNextSequence, RXTX_LOG_K5VIEWER_ROW_COUNT, send);
}

uint32_t RXTX_LOG_SendK5ViewerHistoryPage(uint32_t beforeSeq, void (*send)(const uint8_t *data, uint16_t size))
{
    // Flash sequence counts every stored row, including session markers,
    // so subtracting the live page size lands directly below that page.
    if (beforeSeq == RXTX_LOG_K5VIEWER_HISTORY_START)
        beforeSeq = gNextSequence > RXTX_LOG_K5VIEWER_ROW_COUNT
                        ? gNextSequence - RXTX_LOG_K5VIEWER_ROW_COUNT
                        : 0;

    return RXTX_LOG_SendK5ViewerRows(beforeSeq, RXTX_LOG_K5VIEWER_HISTORY_ROW_COUNT, send);
}
#endif

static void RXTX_LOG_CaptureSession(uint8_t flags, const VFO_Info_t *vfo)
{
    if (gSuspended || !gEnabled || vfo == NULL)
        return;

    const uint32_t frequency = (flags & RXTX_LOG_FLAG_TX) ? vfo->pTX->Frequency : vfo->pRX->Frequency;
    const bool isMemoryChannel = IS_MR_CHANNEL(vfo->CHANNEL_SAVE);
    const uint16_t channel = isMemoryChannel ? vfo->CHANNEL_SAVE : RXTX_LOG_CHANNEL_NONE;

    if (gSessionActive &&
        gSessionFlags == flags &&
        gSessionFrequency == frequency &&
        gSessionChannel == channel)
        return;

    RXTX_LOG_EndActive();

    gSessionActive     = true;
    gSessionFlags      = flags;
    gSessionFrequency  = frequency;
    gSessionChannel    = channel;
    gSessionTicks500ms = 0;
    // TX sessions repurpose the sMeter byte to store the TX power level
    // (OUTPUT_POWER, indexes gSubMenu_TXP); RX sessions track the S-meter.
    gSessionSMeter     = (flags & RXTX_LOG_FLAG_TX) ? vfo->OUTPUT_POWER : RXTX_LOG_SMETER_UNKNOWN;
    gSessionBattVolt   = RXTX_LOG_BATT_UNKNOWN;
    RXTX_LOG_UpdateSessionMeters();
}

void RXTX_LOG_Init(void)
{
    uint32_t maxSequence = 0;
    uint32_t maxAddress = RXTX_LOG_FLASH_BASE;
    uint32_t maxTrafficSeq = 0;
    uint8_t lastEntryFlags = 0;
    bool found = false;
    bool foundTraffic = false;

    gEnabled          = SETTINGS_FetchRfLog();
    gSessionActive    = false;
    gSuspended        = false;
    gSessionSMeter    = RXTX_LOG_SMETER_UNKNOWN;
    gSessionBattVolt  = RXTX_LOG_BATT_UNKNOWN;
    gLogHasTraffic    = false;
    gNextFlashAddress = RXTX_LOG_FLASH_BASE;

    for (uint32_t address = RXTX_LOG_FLASH_BASE; address < RXTX_LOG_FLASH_END; address += sizeof(RXTX_LogFlashEntry_t)) {
        RXTX_LogFlashEntry_t flashEntry;

        PY25Q16_ReadBuffer(address, &flashEntry, sizeof(flashEntry));
        if (!RXTX_LOG_IsValidFlashEntry(&flashEntry))
            continue;

        if (RXTX_LOG_IsTrafficFlags(flashEntry.flags)) {
            gLogHasTraffic = true;
            if (!foundTraffic || flashEntry.trafficSeq > maxTrafficSeq) {
                foundTraffic = true;
                maxTrafficSeq = flashEntry.trafficSeq;
            }
        }

        if (!found || flashEntry.sequence > maxSequence) {
            found = true;
            maxSequence = flashEntry.sequence;
            maxAddress = address;
            lastEntryFlags = flashEntry.flags;
        }
    }

    if (found) {
        gNextSequence = maxSequence + 1u;
        gNextFlashAddress = maxAddress + sizeof(RXTX_LogFlashEntry_t);
        if (gNextFlashAddress >= RXTX_LOG_FLASH_END)
            gNextFlashAddress = RXTX_LOG_FLASH_BASE;
    } else {
        gNextSequence = 0;
    }

    gNextTrafficSequence = foundTraffic ? maxTrafficSeq + 1u : 0;
    gLastIsMarker = found && (lastEntryFlags & RXTX_LOG_FLAG_SESSION) != 0;

    if (gEnabled)
        RXTX_LOG_WriteSessionMarker();
}

// Switching off logs the session in progress first; switching on starts a
// new session (a marker).
static void RXTX_LOG_Switch(bool on)
{
    if (!on)
        RXTX_LOG_EndActive();

    gEnabled = on;

    if (on)
        RXTX_LOG_WriteSessionMarker();
}

// RfLog menu.
void RXTX_LOG_SetEnabled(bool on)
{
    if (on == gEnabled)
        return;

    SETTINGS_SaveRfLog(on);
    RXTX_LOG_Switch(on);
}

// RfLog belongs to the config bank: SetCfg reloads it with the new bank.
void RXTX_LOG_ReloadSetting(void)
{
    const bool on = SETTINGS_FetchRfLog();

    if (on != gEnabled)
        RXTX_LOG_Switch(on);
}

void RXTX_LOG_BeginRx(const VFO_Info_t *vfo, FUNCTION_Type_t function)
{
    uint8_t flags = 0;
    if (function == FUNCTION_MONITOR)
        flags |= RXTX_LOG_FLAG_MONITOR;

    RXTX_LOG_CaptureSession(flags, vfo);
}

void RXTX_LOG_BeginTx(const VFO_Info_t *vfo)
{
    RXTX_LOG_CaptureSession(RXTX_LOG_FLAG_TX, vfo);
}

void RXTX_LOG_EndActive(void)
{
    if (!gSessionActive)
        return;

    if (!gEnabled) {
        RXTX_LOG_ResetActiveSession();
        return;
    }

    RXTX_LOG_UpdateSessionMeters();

    RXTX_LogEntry_t entry;
    memset(&entry, 0, sizeof(entry));

    entry.trafficSeq      = gNextTrafficSequence++;
    entry.frequency       = gSessionFrequency;
    entry.durationSeconds = (gSessionTicks500ms + 1u) / 2u;
    entry.channel         = gSessionChannel;
    entry.flags           = gSessionFlags;
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    entry.flags          |= (uint8_t)((MB_GetActiveBank() + 1u) << RXTX_LOG_CONFIG_BANK_SHIFT);
#endif
    entry.sMeter          = gSessionSMeter;
    entry.battVolt        = gSessionBattVolt;

    if (entry.durationSeconds == 0)
        entry.durationSeconds = 1;

    RXTX_LOG_WriteEntry(&entry);
    gLogHasTraffic = true;

    RXTX_LOG_ResetActiveSession();
}

void RXTX_LOG_Suspend(void)
{
    RXTX_LOG_EndActive();
    gSuspended = true;
}

void RXTX_LOG_Resume(void)
{
    gSuspended = false;
}

void RXTX_LOG_Tick500ms(void)
{
    if (gSessionActive) {
        RXTX_LOG_UpdateSessionMeters();
        if (gSessionTicks500ms < 0xFFFEu)
            gSessionTicks500ms++;
    }
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
/* Erase the whole log. Called by the RF Log app, which runs from the sector
 * cache: the physical erase never touches it (the log lies above the config
 * banks, see the static_assert). No session marker is written back, since no
 * flash may be programmed under a running app; the next RX or TX starts the
 * log again. */
static void RXTX_LOG_Clear(void)
{
    for (uint8_t i = 0; i < RXTX_LOG_FLASH_SECTOR_COUNT; i++)
        PY25Q16_SectorErasePhysical(RXTX_LOG_FLASH_BASE + (uint32_t)i * RXTX_LOG_FLASH_SECTOR_SIZE);

    RXTX_LOG_ResetActiveSession();
    RXTX_LOG_ResetLogCounters();
}

static void RXTX_LOG_FillAppEntry(app_rflog_entry_t *out, const RXTX_LogFlashEntry_t *entry)
{
    memset(out, 0, sizeof(*out));
    out->frequency  = entry->frequency;
    out->duration_s = entry->durationSeconds;
    out->channel    = entry->channel;
    out->flags      = entry->flags & (RXTX_LOG_FLAG_TX | RXTX_LOG_FLAG_MONITOR | RXTX_LOG_FLAG_SESSION);
    out->meter      = entry->sMeter;
    out->batt       = entry->battVolt;
    out->number     = RXTX_LOG_IsTrafficFlags(entry->flags)
                        ? (uint16_t)(gNextTrafficSequence - 1u - entry->trafficSeq)
                        : APP_RFLOG_NO_NUMBER;
    if (entry->channel != RXTX_LOG_CHANNEL_NONE)
        RXTX_LOG_FetchChannelName(out->name, entry->channel, entry->flags);
}

/* The next valid entry older (or newer) than slot `from`, or than the write
 * head for OLDER from APP_RFLOG_HEAD. The ring is walked at most once: OLDER
 * down to the head slot (the oldest entry once the ring is full), NEWER up to
 * the slot before it. OLDER stops at an erased slot and at the first RX/TX
 * row past the RXTX_LOG_VISIBLE_COUNT newest, like the K5Viewer export. */
static int32_t RXTX_LOG_AppWalk(uint32_t from, bool older, app_rflog_entry_t *out)
{
    const uint16_t head = RXTX_LOG_AddressToSlot(gNextFlashAddress);
    uint16_t slot = (uint16_t)from;
    uint16_t count;

    if (out == NULL || gNextSequence == 0)
        return APP_RFLOG_END;

    if (older && from == APP_RFLOG_HEAD) {
        slot  = head;
        count = RXTX_LOG_SLOT_COUNT;
    } else if (from >= RXTX_LOG_SLOT_COUNT) {
        return APP_RFLOG_END;
    } else if (older) {
        count = (uint16_t)((slot - head) & (RXTX_LOG_SLOT_COUNT - 1u));
    } else {
        count = (uint16_t)((head - slot - 1u) & (RXTX_LOG_SLOT_COUNT - 1u));
    }

    while (count-- > 0) {
        RXTX_LogFlashEntry_t entry;

        slot = older ? RXTX_LOG_PreviousSlot(slot) : RXTX_LOG_NextSlot(slot);
        PY25Q16_ReadBuffer(RXTX_LOG_SlotToAddress(slot), &entry, sizeof(entry));

        if (RXTX_LOG_IsBlankFlashEntry(&entry)) {
            if (older)
                break;
            continue;
        }
        if (!RXTX_LOG_IsValidFlashEntry(&entry))
            continue;
        if (older && RXTX_LOG_IsPastVisible(&entry))
            break;

        RXTX_LOG_FillAppEntry(out, &entry);
        return slot;
    }

    return APP_RFLOG_END;
}

/* The rflog_ctl service (API level 7, APP_RFLOG_* in app_api.h). */
int32_t RXTX_LOG_AppCtl(uint8_t op, uint32_t arg, void *out)
{
    switch (op) {
    case APP_RFLOG_STATE:
        return (gEnabled ? APP_RFLOG_STATE_ON : 0) |
               (gLogHasTraffic ? APP_RFLOG_STATE_TRAFFIC : 0);
    case APP_RFLOG_OLDER:
    case APP_RFLOG_NEWER:
        return RXTX_LOG_AppWalk(arg, op == APP_RFLOG_OLDER, out);
    case APP_RFLOG_CLEAR:
        RXTX_LOG_Clear();
        return 0;
    default:
        return APP_RFLOG_END;
    }
}
#endif

#endif
