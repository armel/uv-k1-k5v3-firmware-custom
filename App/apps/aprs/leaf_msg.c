/* APRS message composer.  It owns no frame/modem code: MENU asks the root to
 * load TX for construction and MODEM for the one-shot transmission. */
#include "aprs_app.h"
#include "aprs_assets.h"

#define SETTLE_TICKS   80u
#define BUSY_MAX       60u
#define ACK_WAIT_MS    30000u
#define SEND_ATTEMPTS  3u
#define DEST_MAX       9u
#define TEXT_MAX_LEN   67u
#define ROW_CHARS      18u

enum { FIELD_DEST = 0u, FIELD_TEXT };
enum { MSG_IDLE = 0u, MSG_SENT, MSG_ACK, MSG_NO_ACK, MSG_FAILED,
       MSG_NO_CALL, MSG_BAD_DEST, MSG_EMPTY };

typedef struct __attribute__((may_alias)) {
    const app_api_t *A;
    uint8_t previous, field, mode, busy_for;
    uint8_t pending_key, pending_pos, cycle, status;
    uint16_t pending_ticks;
    uint32_t retry_due;
    bool pending, running, redraw, request_send;
    int32_t rx;
} msg_state_t;

_Static_assert(sizeof(msg_state_t) <= APRS_LEAF_STATE_MAX,
               "APRS message state exceeds the shared leaf slot");
#define m APRS_LEAF_STATE(msg_state_t)

static uint8_t *length(void)
{
    return m.field == FIELD_DEST ? &aprs.w->message.destination_len
                                 : &aprs.w->message.text_len;
}

static char *content(void)
{
    return m.field == FIELD_DEST ? aprs.w->message.destination : aprs.w->message.text;
}

static uint8_t limit(void)
{
    return m.field == FIELD_DEST ? DEST_MAX : TEXT_MAX_LEN;
}

static void settle(void)
{
    m.pending = false;
    m.pending_key = APP_KEY_INVALID;
    m.cycle = 0u;
    m.pending_ticks = 0u;
}

static bool insert(char value)
{
    char *s = content();
    uint8_t *n = length();
    if (*n >= limit()) return false;
    s[(*n)++] = value;
    return true;
}

static void erase(void)
{
    settle();
    char *s = content();
    uint8_t *n = length();
    (void)s;
    if (*n) (*n)--;
}

static void number(uint8_t key)
{
    char *s = content();
    if (m.mode == 2u) {
        settle();
        insert((char)('0' + key));
        return;
    }
    char group[EDIT_KEYMAP_STRIDE];
    m.A->asset_read((uint16_t)(EDIT_KEYMAP + key * EDIT_KEYMAP_STRIDE),
                    group, sizeof group);
    if (m.pending && m.pending_key == key) {
        if (!group[++m.cycle]) m.cycle = 0u;
    } else {
        settle();
        if (!insert(' ')) return;
        m.pending = true;
        m.pending_key = key;
        m.pending_pos = (uint8_t)(*length() - 1u);
    }
    char value = group[m.cycle];
    if (m.field == FIELD_TEXT && m.mode == 1u && value >= 'A' && value <= 'Z')
        value += 'a' - 'A';
    s[m.pending_pos] = value;
    m.pending_ticks = 0u;
}

static bool destination_ok(void)
{
    const char *s = aprs.w->message.destination;
    const uint8_t n = aprs.w->message.destination_len;
    if (!n || n > DEST_MAX || s[0] == '-' || s[n - 1u] == '-') return false;
    uint8_t hyphens = 0u;
    for (uint8_t i = 0u; i < n; i++) {
        const char c = s[i];
        if (c == '-') { if (++hyphens > 1u) return false; }
        else if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

static bool newest_is_ack(void)
{
    return m.A->aprs_ctl(APP_APRS_ACK_ID, 0u, NULL) == aprs.w->message.id;
}

/* End one acknowledged, exhausted or user-cancelled retry sequence. */
static void finish_pending(void)
{
    aprs_message_draft_t *draft = &aprs.w->message;
    draft->attempts = 0u;
    if (++draft->id > 99u) draft->id = 1u;
}

static void draw(void)
{
    const app_api_t *A = m.A;
    char ui[MSG_UI_LEN] __attribute__((aligned(4)));
    char row[ROW_CHARS + 1u];
    A->battery_sample();
    aprs_page_begin(ui, MSG_UI, sizeof ui, 34u);

    row[0] = 'T'; row[1] = 'O'; row[2] = ':';
    uint8_t n = aprs.w->message.destination_len;
    for (uint8_t i = 0u; i < n; i++) row[3u + i] = aprs.w->message.destination[i];
    row[3u + n] = '\0';
    (m.field == FIELD_DEST ? A->print_bold : A->print_normal)(row, 0u, 0u, 0u);

    const char *text = aprs.w->message.text;
    n = aprs.w->message.text_len;
    for (uint8_t line = 0u; line < 4u; line++) {
        const uint8_t start = (uint8_t)(line * ROW_CHARS);
        uint8_t count = 0u;
        while (count < ROW_CHARS && start + count < n) {
            row[count] = text[start + count]; count++;
        }
        row[count] = '\0';
        (m.field == FIELD_TEXT ? A->print_bold : A->print_normal)
            (row, 0u, 0u, (uint8_t)(line + 1u));
    }

    /* A small insertion mark; the destination starts after "TO:". */
    if (m.field == FIELD_DEST) {
        const int16_t x = (int16_t)((3u + aprs.w->message.destination_len) * 7u);
        A->draw_line(A->fb, x, 7, (int16_t)(x + 5), 7, true);
    } else {
        uint8_t line = 0u, col = aprs.w->message.text_len;
        while (col >= ROW_CHARS) { col = (uint8_t)(col - ROW_CHARS); line++; }
        const int16_t y = (int16_t)((line + 2u) * 8u - 1u);
        A->draw_line(A->fb, (int16_t)(col * 7u), y,
                     (int16_t)(col * 7u + 5u), y, true);
    }

    /* States 1..7 map to slots 0..6; idle uses the two field-hint slots. */
    const uint8_t bottom_index = m.status ? (uint8_t)(m.status - 1u) :
                                            (uint8_t)(MSG_EMPTY + m.field);
    const uint8_t *bottom_info = (const uint8_t *)ui + MSG_T_BOTTOM +
                                 bottom_index * 2u;
    uint8_t x = 2u;
    if (!m.status) {   /* idle: MENU's own capsule, then the field hint */
        const uint8_t *send = (const uint8_t *)ui + MSG_T_BOTTOM +
                              MSG_T_BOTTOM_SEND * 2u;
        x = (uint8_t)(2u + send[1] * 4u);
        A->print_inverse(ui + send[0], 2u, 6u, false, true, x);
        x = (uint8_t)(x + 4u);
    }
    A->print_inverse(ui + bottom_info[0], x, 6u, false, true,
                     (uint8_t)(x + bottom_info[1] * 4u));
    A->asset_read((uint16_t)(EDIT_UI + EDIT_T_MODE_UP + m.mode * 4u),
                  row, 4u);
    A->print_inverse(row, 115u, 6u, false, true, 127u);
    A->blit_status(); A->blit_full();
}

static void press(uint8_t key)
{
    if (key == APP_KEY_PTT) return;
    if (m.status == MSG_SENT) finish_pending();
    m.status = MSG_IDLE;
    if (key == APP_KEY_EXIT) m.running = false;
    else if (key == APP_KEY_UP) {     /* V/M is the root's: the digipeater */
        settle(); m.field = FIELD_DEST; m.mode = 0u;
    } else if (key == APP_KEY_DOWN) {
        settle(); m.field = FIELD_TEXT; m.mode = 0u;
    } else if (key == APP_KEY_MENU) {
        settle();
        if (!destination_ok()) m.status = MSG_BAD_DEST;
        else if (!aprs.w->message.text_len) m.status = MSG_EMPTY;
        else { m.status = MSG_IDLE; m.request_send = true; }
    } else if (key == APP_KEY_F) erase();
    else if (key == APP_KEY_STAR) {
        settle();
        if (m.field == FIELD_DEST) m.mode = m.mode == 2u ? 0u : 2u;
        else if (++m.mode >= 3u) m.mode = 0u;
    } else if (key <= APP_KEY_9) number(key);
    m.redraw = true;
}

static void msg_enter(uint8_t held_key, bool resume)
{
    aprs_message_draft_t *draft = &aprs.w->message;
    memset(&m, 0, sizeof m);
    m.A = aprs.A;
    m.previous = held_key;
    m.running = true;
    m.request_send = false;
    m.redraw = true;
    if (!resume && draft->attempts) finish_pending();
    if (resume) {
        m.status = aprs.tx_result == APRS_TX_RESULT_SENT ? MSG_SENT :
                   aprs.tx_result == APRS_TX_RESULT_NO_CALL ? MSG_NO_CALL : MSG_FAILED;
        if (aprs.tx_result == APRS_TX_RESULT_SENT) {
            if (draft->attempts < SEND_ATTEMPTS) draft->attempts++;
            m.retry_due = m.A->ticks_ms() + ACK_WAIT_MS;
        } else if (draft->attempts) finish_pending();
        aprs.tx_result = APRS_TX_RESULT_NONE;
        m.field = FIELD_TEXT;
    }
    /* APRS RX explicitly selects the FM discriminator output before sampling
     * PA4. TX leaves its tone path selected, so Messages must do the same on
     * every entry, especially when returning from the modem. */
    m.A->set_af(APP_AF_FM);
    m.A->delay_ms(50u);
    /* The first poll starts RX clean, after both the target leaf and the AF path
     * are live: the previous screen stopped it when it left. */
    m.rx = m.A->aprs_ctl(APP_APRS_POLL, 0u, NULL);
    m.A->backlight_on();   /* open_screen() unlocked the navigation */
}

static uint8_t msg_step(uint8_t key)
{
    const int32_t rx = m.A->aprs_ctl(APP_APRS_POLL, 0u, NULL);
    if (rx != m.rx) {
        m.rx = rx;
        if (m.status == MSG_SENT && newest_is_ack()) {
            finish_pending();
            m.status = MSG_ACK; m.redraw = true; m.A->backlight_on();
        }
    }
    /* Match APRS RX: do not spend a frame's 53 ms sample-ring margin on key,
     * display or ADC work while a slicer is receiving a plausible frame. */
    if (m.A->aprs_ctl(APP_APRS_BUSY, 0u, NULL) && ++m.busy_for < BUSY_MAX) {
        m.A->backlight_update();
        return APRS_ACT_NONE;
    }
    m.busy_for = 0u;
    if (m.redraw) { m.redraw = false; draw(); }
    if (key != APP_KEY_INVALID && key != m.previous) press(key);
    m.previous = key;
    if (m.pending && ++m.pending_ticks >= SETTLE_TICKS) { settle(); m.redraw = true; }
    m.A->backlight_update();
    if (!m.running) return APRS_ACT_EXIT;
    if (m.request_send) { m.request_send = false; return APRS_ACT_SEND_MSG; }
    if (m.status == MSG_SENT &&
        (int32_t)(m.A->ticks_ms() - m.retry_due) >= 0) {
        if (aprs.w->message.attempts < SEND_ATTEMPTS) return APRS_ACT_SEND_MSG;
        finish_pending();
        m.status = MSG_NO_ACK; m.redraw = true; m.A->backlight_on();
    }
    return APRS_ACT_NONE;
}

const aprs_leaf_ops_t aprs_msg_ops APRS_LEAF_OPS = {
    .enter = msg_enter, .step = msg_step, .leave = aprs_rx_leave, .service = NULL
};
