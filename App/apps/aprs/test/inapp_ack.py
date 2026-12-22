#!/usr/bin/env python3
# Copyright 2026 Johan Denoyer (F4WAT) - https://github.com/jdenoy
"""Host test of the automatic ACK taken by the open app (APP_APRS_TAKE_ACK).

Compiles the scheduler and the aprs_ctl service of App/app/aprs.c, as they are,
against stubs of the radio, and drives them with real message frames."""
import os
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[4]
SRC = (ROOT / "App/app/aprs.c").read_text()


def cut(start, end):
    i = SRC.index(start)
    return SRC[i:SRC.index(end, i)]


STUBS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "aprs_profile.h"
#define APP_APRS_FRAME_MAX 330u
typedef struct { uint16_t len; int16_t rssi; uint8_t buf[APP_APRS_FRAME_MAX]; } app_aprs_frame_t;
typedef struct { uint8_t kind, id_len, source[7], id[5]; } app_aprs_tx_job_t;
enum { APP_APRS_POLL, APP_APRS_BUSY, APP_APRS_COUNT, APP_APRS_READ, APP_APRS_CLEAR,
       APP_APRS_TX_JOB, APP_APRS_TX_GUARD, APP_APRS_TX_DONE, APP_APRS_RX_STOP,
       APP_APRS_ACK_ID, APP_APRS_TAKE_ACK };
enum { APP_APRS_TX_JOB_BEACON = 1, APP_APRS_TX_JOB_ACK };
#define APP_APRS_ERROR (-1)
#define APP_APRS_POLL_RESET_RX 1u
#define APP_APRS_POLL_PRESERVE_UNREAD 2u
#define APRS_OPT_ACK 2u
#define APRS_OPT_BEACON 4u
#define APP_SLOT_COUNT 4u
#define APP_OK 0u
#define APP_SLOT_BASE(s) 0u
#define APP_ASSET_OFFSET 0u
#define SETTINGS_MY_CALL_LEN 10u
#define LOG_BASE 0u
#define LOG_SECTOR 4096u
typedef struct { char name[16]; uint16_t asset_size; } app_header_t;
enum { FUNCTION_FOREGROUND, FUNCTION_POWER_SAVE };
enum { MODULATION_FM };
enum { SCAN_OFF };
enum { BK4819_REG_0C = 0x0C, BK4819_REG_67 = 0x67 };
struct vfo { struct { uint32_t Frequency; } *pTX; bool TX_LOCK; int Modulation; };
static uint32_t now_ms = 1000u;
static uint16_t squelch;            /* REG_0C: bit 1 set while open */
static bool persist = true, ptt, busy, s_held = true, gAprsRxActive = true;
static struct { uint32_t Frequency; } txf;
static struct vfo vfo_s = { (void *)&txf, false, MODULATION_FM }, *gTxVfo = &vfo_s;
static int gCurrentFunction = FUNCTION_FOREGROUND, gScanStateDir = SCAN_OFF;
static uint8_t gBatteryDisplayLevel = 5u, s_options = APRS_OPT_ACK, s_message_ack;
static uint16_t gBatterySaveCountdown_10ms, s_rx, s_seen, s_message_rx;
static bool gPttIsPressed, gSchedulePowerSave, gUpdateStatus, s_message_unread;
static struct { uint32_t cur; uint16_t count, count_old; } s_log;
static unsigned silent_runs;
static uint32_t aprs_ms(void) { return now_ms; }
static uint16_t BK4819_ReadRegister(int r)
{ return r == BK4819_REG_0C ? squelch : (uint16_t)(now_ms ^ (persist ? 0u : 0xFFu)); }
static bool GPIO_IsPttPressed(void) { return ptt; }
static bool SerialConfigInProgress(void) { return false; }
static bool SCANNER_IsScanning(void) { return false; }
static int TX_freq_check(uint32_t f) { (void)f; return 0; }
static bool FUNCTION_IsRx(void) { return false; }
static void FUNCTION_Select(int f) { gCurrentFunction = f; }
static bool APRS_IsBusy(void) { return busy; }
static void BACKLIGHT_TurnOn(void) {}
static uint8_t APP_SlotRevision(void) { return 1u; }
static uint8_t APP_ValidateSlot(uint8_t s, app_header_t *h)
{ (void)s; memset(h, 0, sizeof *h); strcpy(h->name, APRS_APP_NAME); h->asset_size = 0xFFFFu; return APP_OK; }
static void PY25Q16_ReadBuffer(uint32_t a, void *b, uint32_t n)
{ (void)a; memset(b, 0, n); const uint32_t magic = APRS_PROFILE_MAGIC; memcpy(b, &magic, 4u);
  if (n > APRS_PROFILE_ROUTE) ((uint8_t *)b)[APRS_PROFILE_ROUTE] = 7u; }
static void PY25Q16_SectorErasePhysical(uint32_t a) { (void)a; }
static void APP_MyCall(char *o, uint32_t n) { (void)n; strcpy(o, "F4WAT"); }
static void APRS_RxStop(void) {}
static void aprs_rx_start(void) {}
static void aprs_drain(void) {}
static bool aprs_busy_elsewhere(void) { return false; }
static int32_t log_read(uint32_t b, app_aprs_frame_t *o) { (void)b; (void)o; return -1; }
int32_t APRS_Ctl(uint8_t op, uint32_t arg, void *out);
static uint8_t APP_RunSilentService(uint8_t slot)
{ (void)slot; app_aprs_tx_job_t j; silent_runs++;
  assert(APRS_Ctl(APP_APRS_TX_JOB, 0u, &j) == (int32_t)sizeof j && j.kind == APP_APRS_TX_JOB_ACK);
  assert(!memcmp(j.id, "77", 2u) && j.id_len == 2u);
  APRS_Ctl(APP_APRS_TX_DONE, 1u, NULL); return APP_OK; }
"""

DRIVER = r"""
static void message(const char *to, const char *text, uint16_t fcs)
{
    uint8_t f[128]; uint16_t n = 0u;
    const char *const calls = "APFW00F4HWN ";
    for (uint8_t i = 0u; i < 12u; i++) {
        f[n++] = (uint8_t)(calls[i] << 1);
        if (i == 5u) f[n++] = 0x60u;
    }
    f[n++] = 0x63u; f[n++] = 0x03u; f[n++] = 0xF0u;
    n = (uint16_t)(n + (uint16_t)sprintf((char *)f + n, ":%-9s:%s", to, text));
    f[n++] = (uint8_t)fcs; f[n++] = (uint8_t)(fcs >> 8);
    rx_message(f, n, fcs);
    s_rx++;
}
static app_aprs_tx_job_t job;
static bool take(void) { return APRS_Ctl(APP_APRS_TAKE_ACK, 0u, &job) == (int32_t)sizeof job; }
/* The root asks every 10 ms: milliseconds until it gets the ACK, or limit. */
static uint32_t wait_ack(uint32_t limit)
{
    const uint32_t start = now_ms;
    while (now_ms - start < limit) { if (take()) return now_ms - start; now_ms += 10u; }
    return limit;
}

int main(void)
{
    assert(!take());                                   /* nothing received */
    message("F4WAT-7", "hello{12", 1u);
    assert(!take());                                   /* the channel must be clear 300 ms */
    assert(wait_ack(5000u) == 300u);
    assert(job.kind == APP_APRS_TX_JOB_ACK && job.id_len == 2u && !memcmp(job.id, "12", 2u));
    assert(job.source[0] == 'F' << 1 && job.source[4] == 'N' << 1 && job.source[6] == 0x63u);
    assert(!take());                                   /* handed over once */

    now_ms += 10000u; message("F4WAT-7", "hello{12", 1u);
    assert(wait_ack(5000u) == 5000u);                  /* a digipeated copy: not again */
    now_ms += 20000u; message("F4WAT-7", "hello{12", 1u);
    assert(wait_ack(5000u) == 300u);                   /* the sender's retry, 30 s later */

    message("F4WAT", "other ssid{13", 2u);    assert(wait_ack(2000u) == 2000u);
    message("F4WAT-7", "no identifier", 3u);  assert(wait_ack(2000u) == 2000u);
    message("F4WAT-7", "ack05", 4u);          assert(wait_ack(2000u) == 2000u);
    assert(APRS_Ctl(APP_APRS_ACK_ID, 0u, NULL) == 5);

    message("F4WAT-7", "busy{14", 5u);                 /* squelch open, then a frame */
    squelch = 2u; assert(wait_ack(3000u) == 3000u);
    squelch = 0u; busy = true; assert(wait_ack(1000u) == 1000u);
    busy = false; const uint32_t t = wait_ack(5000u); assert(t >= 280u && t <= 300u);

    message("F4WAT-7", "slot{15", 6u);                 /* persistence: next slot */
    persist = false; assert(wait_ack(2000u) == 2000u); persist = true;
    assert(wait_ack(5000u) <= 100u);

    message("F4WAT-7", "ptt{16", 7u);
    ptt = true; assert(wait_ack(2000u) == 2000u); ptt = false;
    assert(wait_ack(5000u) == 0u);

    /* The defect: an ACK that expired in an app refused every later one. */
    message("F4WAT-7", "old{17", 8u); now_ms += 31000u;
    message("F4WAT-7", "new{18", 9u);
    assert(wait_ack(5000u) == 300u && !memcmp(job.id, "18", 2u));
    message("F4WAT-7", "late{19", 10u); now_ms += 31000u;
    assert(!take() && wait_ack(2000u) == 2000u);       /* expired: not sent late */

    s_options = 0u; message("F4WAT-7", "off{20", 11u); /* AprsAk off */
    assert(wait_ack(2000u) == 2000u); s_options = APRS_OPT_ACK;

    /* No app: the resident scheduler still sends it through the silent app. */
    s_held = false; message("F4WAT-7", "bg{77", 12u);
    for (unsigned i = 0u; i < 100u; i++) { tx_poll(); now_ms += 10u; }
    assert(silent_runs == 1u && !s_tx.ack_pending && !s_tx.worker_kind);
    puts("APRS in-app ACK: taken once after 300 ms clear; busy, PTT, expiry, "
         "repeat and background paths exact");
    return 0;
}
"""

body = cut("#define TX_CLEAR_MS", "#endif /* ENABLE_FEAT_F4HWN_OVERLAY_APPS */") + \
    cut("/* The aprs_ctl service", "uint8_t APRS_Unread")
with tempfile.TemporaryDirectory() as tmp:
    c = pathlib.Path(tmp) / "t.c"
    c.write_text(STUBS + body + DRIVER)
    exe = pathlib.Path(tmp) / "t"
    subprocess.run([os.environ.get("HOST_CC", "cc"), "-std=gnu11", "-Wall", "-Wno-unused",
                    "-I", str(ROOT / "App/apps"), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
