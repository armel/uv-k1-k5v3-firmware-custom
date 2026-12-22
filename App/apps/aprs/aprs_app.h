/* Copyright 2026 Armel F4HWN
 * https://github.com/armel
 *
 * APRS big-slot shell.  The root owns the only event loop; leaves are code
 * banks and process one sample of input at a time.  The large, mutually
 * exclusive work buffers live in one union on app_main's stack, not once per
 * feature in the 4 KiB overlay. */
#ifndef APRS_BIG_APP_H
#define APRS_BIG_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../app_api.h"
#include "../aprs_profile.h"
#include "../geonav_handoff.h"

enum {
    APRS_SCREEN_RX = 0u,
    APRS_SCREEN_MSG,
    APRS_SCREEN_TX,
    APRS_SCREEN_EDIT,        /* modal: BAND from RX, MSG or TX */
    APRS_SCREEN_DIGI,        /* modal: V/M from RX, MSG or TX */
    APRS_SCREEN_COUNT
};

/* Code-bank order in the packed image. TRANSPORT is not a screen: the root
 * loads it briefly to build and optionally transmit one frame. */
enum {
    APRS_LEAF_RX = 0u,
    APRS_LEAF_MSG,
    APRS_LEAF_TX,
    APRS_LEAF_TRANSPORT,
    APRS_LEAF_EDIT,
    APRS_LEAF_EDIT_RENDER,
    APRS_LEAF_DIGI,
    APRS_LEAF_COUNT
};

enum {
    APRS_ACT_NONE = 0u,
    APRS_ACT_EXIT,
    APRS_ACT_SEND,
    APRS_ACT_RX,
    APRS_ACT_MSG,
    APRS_ACT_TX,
    APRS_ACT_SEND_MSG,
    APRS_ACT_EDIT_REDRAW,
    APRS_ACT_DIGI_SEND       /* send the digipeater's queued frame as it is */
};

enum {
    APRS_BUILD_BEACON = 1u,
    APRS_BUILD_MESSAGE,
    APRS_BUILD_ACK
};

enum {
    APRS_TX_RESULT_NONE = 0u,
    APRS_TX_RESULT_SENT,
    APRS_TX_RESULT_FAILED,
    APRS_TX_RESULT_NO_CALL,
    APRS_TX_RESULT_ACK       /* enter() after an automatic ACK: carry on */
};

#define APRS_BIG_FRAME_MAX 160u
#define APRS_TEXT_MAX 34u          /* aprs.text, scratch between two calls */
/* Loop passes (10 ms each, plus the screen's own step) a SIDE2 hold takes to
 * stand for V/M rather than BAND: about half a second. */
#define APRS_SIDE_LONG 50u
#define APRS_LEAF_STATE_MAX 48u
#define APRS_DIGI_FRAME_MAX 255u   /* aprs.tx_len is a byte */
#define APRS_DIGI_DUPES     8u

/* Digipeater state. It lives in the page union, not in the 48-byte leaf
 * slot: it must survive the transport bank, loaded to send the queued frame
 * (the modem uses that slot). The frame opens the union, like tx.frame. */
typedef struct {
    uint8_t frame[APRS_DIGI_FRAME_MAX];
    uint8_t state;
    uint32_t hash[APRS_DIGI_DUPES], heard[APRS_DIGI_DUPES];
    uint32_t pending_at, free_at, slot;
    uint16_t hold_ms, seen, rx, digi, dupes, drops;
    int16_t rssi;
    uint8_t own[7];
    char call[9];
    uint8_t mode, previous, refresh, busy_for, dupe_next;
} aprs_digi_t;

typedef union {
    struct {
        app_aprs_frame_t frame;
        geonav_handoff_t target;
    } rx;
    struct {
        uint8_t frame[APRS_BIG_FRAME_MAX];
        app_aprs_tx_job_t job;
        char preview[180];
        uint8_t preview_len;
    } tx;
    struct {
        uint8_t backup[APRS_PROFILE_LEN];
        char custom[APRS_COMMENT_MAX];
        char call[APP_MY_CALL_MAX + 1u];   /* MyCall while EDIT shows it */
    } edit;
    struct {
        char text[67];                     /* the MSG field being typed, as opened */
        uint8_t len;
    } msg;
    aprs_digi_t digi;
} aprs_page_workspace_t;

typedef struct {
    uint8_t profile[APRS_PROFILE_LEN];
    uint8_t config[APRS_TX_CFG_LEN];
} aprs_store_t;

typedef struct {
    char destination[9];
    char text[67];
    uint8_t destination_len;
    uint8_t text_len;
    uint8_t id;              /* 1..99, rendered as two digits */
    uint8_t attempts;        /* successful sends of the pending message, 0..3 */
} aprs_message_draft_t;

/* The draft's record log (rec_log): its one-record queue, which must outlive
 * the leaf, and the MSG index entry, which must outlive a transmission. */
typedef struct {
    app_log_queue_t queue;
    void *record;            /* the draft: rec[0] of the queue */
    uint8_t count;
    uint8_t item;
    bool open;
} aprs_message_log_t;

/* A single leaf is resident at a time.  Its short-lived state therefore has
 * one shared slot instead of consuming external-flash bytes in every leaf's
 * .bss image.  Four-byte alignment covers all current state structures. */
typedef union {
    uint32_t align;
    uint8_t bytes[APRS_LEAF_STATE_MAX];
} aprs_leaf_state_t;

typedef struct {
    aprs_store_t store;
    aprs_message_draft_t message;
    aprs_message_log_t message_log;
    aprs_page_workspace_t page;
} aprs_workspace_t;

_Static_assert(sizeof(aprs_message_draft_t) == 80u &&
               sizeof(aprs_store_t) == APRS_STORE_LEN &&
               sizeof(aprs_page_workspace_t) == 368u &&
               sizeof(aprs_leaf_state_t) == APRS_LEAF_STATE_MAX &&
               sizeof(aprs_message_log_t) == 16u &&
               sizeof(aprs_workspace_t) == 580u,
               "APRS big app workspace grew unexpectedly");
_Static_assert(offsetof(aprs_page_workspace_t, tx.frame) == 0u &&
               offsetof(aprs_page_workspace_t, digi.frame) == 0u,
               "the modem sends the frame that opens the page union");

extern aprs_leaf_state_t aprs_leaf_state;
#define APRS_LEAF_STATE(type) \
    (*(type *)(void *)aprs_leaf_state.bytes)

/* Every leaf starts with this table at the leaf-window VMA. */
typedef struct {
    void    (*enter)(uint8_t held_key, bool resume);
    uint8_t (*step)(uint8_t key);
    void    (*leave)(void);
    bool    (*service)(void);
} aprs_leaf_ops_t;

#define APRS_LEAF_OPS __attribute__((section(".aprs_ops"), used))
extern aprs_leaf_ops_t aprs_ops;

extern struct aprs_root {
    const app_api_t *A;
    aprs_workspace_t *w;
    char *text;
    uint8_t screen;
    uint8_t return_screen;
    uint8_t previous_key;
    uint8_t side_hold;       /* loop passes SIDE2 has been held, APRS_SIDE_LONG at most */
    bool running;
    bool nav_locked;

    uint8_t rx_view;
    uint8_t rx_speaker;

    /* Handoff between the TX UI and the short-lived transport leaf. */
    uint8_t tx_len;
    uint8_t tx_level;
    int8_t tx_twist;
    uint8_t tx_interval;
    uint8_t tx_result;       /* APRS_TX_RESULT_* */
    uint8_t tx_view;
    uint8_t tx_symbol;
    uint8_t build_kind;
    uint8_t tx_overlay;      /* actual table overlay used by the built beacon */
    uint16_t tx_sent;
} aprs;

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int value, size_t n);
char *aprs_puti(char *out, int32_t value);
char *aprs_put(char *out, const char *text);
void aprs_page_begin(char *ui, uint16_t offset, uint16_t length, uint8_t title_end);
void aprs_rx_leave(void);
/* Bit 7 selects Edit's placement; bits 0..6 carry an optional ASCII overlay. */
#define APRS_SYMBOL_EDIT_FLAG 0x80u
void aprs_draw_symbol(uint8_t symbol, uint8_t overlay_place);
/* Sends aprs.tx_len bytes from the start of the page union: tx.frame, or
 * digi.frame. Counts a send in aprs.tx_sent. */
bool aprs_modem_send(void);

#endif
