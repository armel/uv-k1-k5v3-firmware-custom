/* APRS message composer, laid out and driven as APRS Edit: an index of three
 * entries on the left, the selected one on the right. MENU opens To or Text,
 * where MENU confirms and EXIT cancels, and transmits on Send.  It owns no
 * frame/modem code: Send asks the root to load TX for construction and MODEM
 * for the one-shot transmission.  The draft is kept in the app's record log. */
#include "aprs_app.h"
#include "aprs_assets.h"

#define SETTLE_TICKS   80u
#define HOLD_TICKS     40u    /* a held number key inserts its digit, as in Edit */
#define REPEAT_TICKS   32u    /* a held LEFT/RIGHT then repeats every 8 passes   */
#define BUSY_MAX       60u
#define ACK_WAIT_MS    30000u
#define SEND_ATTEMPTS  3u
#define DEST_MAX       9u
#define TEXT_MAX_LEN   67u
#define TEXT_CHARS     11u    /* normal-font characters per pane row            */
#define TEXT_ROWS      6u     /* rows above the bottom capsules, while editing  */
#define INDEX_SEP_X    48u    /* the layout of APRS Edit                        */
#define PANE_X         50u
#define PANE_W         (128u - PANE_X)
#define RATIO_X        54u
#define MODE_X         115u
#define TRY_X          99u    /* "TRY 0/3", ending where the mode capsule does  */
#define STATE_X        40u    /* state capsule in the status bar, as RX and TX  */

enum { ITEM_TO = 0u, ITEM_TEXT, ITEM_SEND, ITEM_COUNT };
enum { MSG_IDLE = 0u, MSG_TX, MSG_SENT, MSG_ACK, MSG_NO_ACK, MSG_FAILED, MSG_NO_CALL };

typedef struct __attribute__((may_alias)) {
    const app_api_t *A;
    uint8_t held_key, item, mode, busy_for;
    uint8_t pending_key, pending_pos, cycle, status;
    uint16_t pending_ticks, held_ticks;
    uint32_t retry_due;
    uint8_t cursor;
    bool pending, long_fired, running, redraw, request_send, edit, bad;
    int32_t rx;
} msg_state_t;

_Static_assert(sizeof(msg_state_t) <= APRS_LEAF_STATE_MAX,
               "APRS message state exceeds the shared leaf slot");
#define m APRS_LEAF_STATE(msg_state_t)

static uint8_t *length(void)
{
    return m.item == ITEM_TO ? &aprs.w->message.destination_len
                               : &aprs.w->message.text_len;
}

static char *content(void)
{
    return m.item == ITEM_TO ? aprs.w->message.destination : aprs.w->message.text;
}

static uint8_t limit(void)
{
    return m.item == ITEM_TO ? DEST_MAX : TEXT_MAX_LEN;
}

/* number() sets the rest of the multi-tap state when a character starts. */
static void settle(void)
{
    m.pending = false;
}

/* Open the selected field with the cursor at its end, in ABC mode. The page
 * union is free here: it keeps the field as it was, for EXIT. */
static void open_field(void)
{
    settle();
    m.edit = true;
    m.mode = 0u;
    m.cursor = *length();
    aprs.w->page.msg.len = m.cursor;
    memcpy(aprs.w->page.msg.text, content(), limit());
}

static void cancel_field(void)
{
    settle();
    m.edit = false;
    *length() = aprs.w->page.msg.len;
    memcpy(content(), aprs.w->page.msg.text, limit());
}

/* Both shifts carry one character from cell to cell: GCC would turn a plain
 * copy loop into a call to memmove(), which the root does not provide. */
static bool insert(char value)
{
    char *s = content();
    uint8_t *n = length();
    if (*n >= limit()) return false;
    for (uint8_t i = m.cursor; i <= *n; i++) {
        const char next = s[i];
        s[i] = value;
        value = next;
    }
    (*n)++;
    m.cursor++;
    return true;
}

/* Erase the character before the cursor. */
static void erase(void)
{
    settle();
    if (!m.cursor) return;
    char *s = content();
    uint8_t *n = length();
    char value = s[--(*n)];
    m.cursor--;
    for (uint8_t i = *n; i > m.cursor; i--) {
        const char next = s[i - 1u];
        s[i - 1u] = value;
        value = next;
    }
}

static void number(uint8_t key, bool hold)
{
    if (hold || m.mode == 2u) {
        settle();
        insert((char)('0' + key));
        return;
    }
    if (m.item == ITEM_TO && key < 2u) {   /* a callsign: no space, "-" alone */
        settle();
        if (key) insert('-');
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
        m.cycle = 0u;
        m.pending_pos = (uint8_t)(m.cursor - 1u);
    }
    char value = group[m.cycle];
    if (m.mode == 1u && value >= 'A' && value <= 'Z') value += 'a' - 'A';
    content()[m.pending_pos] = value;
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

/* The draft kept in the app's record log (--log-sectors 1): the newest whole
 * record. One a switch-off cut short reads as zeros: its id is refused and the
 * one before it is taken. Without a log, the draft lasts as long as the app. */
static void draft_load(void)
{
    aprs_message_draft_t *draft = &aprs.w->message;
    aprs_message_log_t *log = &aprs.w->message_log;
    if (log->open) return;
    log->open = true;
    log->record = draft;
    log->queue.rec = &log->record;
    log->queue.count = &log->count;
    const int32_t n = m.A->rec_log(APP_LOG_OPEN, sizeof *draft, &log->queue);
    for (int32_t i = 0; i < n; i++) {
        m.A->rec_log(APP_LOG_READ, (uint32_t)i, draft);
        if (draft->id && draft->id <= 99u && draft->destination_len <= DEST_MAX &&
            draft->text_len <= TEXT_MAX_LEN) return;
    }
    memset(draft, 0, sizeof *draft);
    draft->id = 1u;
}

static void draft_save(void)
{
    aprs.w->message_log.count = 1u;
    m.A->rec_log(APP_LOG_FLUSH, 0u, NULL);
}

/* MENU in a field: a destination may be left empty, not wrong. */
static void commit_field(void)
{
    settle();
    m.bad = m.item == ITEM_TO && *length() && !destination_ok();
    if (m.bad) return;
    m.edit = false;
    draft_save();
}

/* Two digits of a value below 100, without a division. */
__attribute__((noinline))
static void two_digits(char *out, uint8_t value)
{
    out[0] = '0';
    while (value >= 10u) { value = (uint8_t)(value - 10u); out[0]++; }
    out[1] = (char)('0' + value);
}

/* A string centred in the right pane. */
static void pane(const char *s, uint8_t line)
{
    m.A->print_normal(s, PANE_X, 127u, line);
}

/* A capsule of the bottom line, from x to end. */
__attribute__((noinline))
static void capsule(const char *s, uint8_t x, uint8_t end)
{
    m.A->print_inverse(s, x, 6u, false, true, end);
}

/* The cursor at x, once its row is drawn: the character there again, in bold,
 * as Edit's callsign; an insertion mark on a space or past the end (NUL). */
__attribute__((noinline))
static void draw_cursor(char c, uint8_t x, uint8_t line)
{
    if (c > ' ') {
        const char one[2] = { c, '\0' };
        m.A->print_bold(one, x, 0u, line);
        return;
    }
    const int16_t y = (int16_t)(line * 8u + 7u);
    m.A->draw_line(m.A->fb, x, y, (int16_t)(x + 5), y, true);
}

/* The cursor, as in Edit: on the multi-tap character until it settles, then
 * on the next cell. */
static uint8_t text_cursor(void)
{
    return m.pending ? m.pending_pos : m.cursor;
}

/* The index has room for the whole text; the editor gives its last line to
 * the capsules and scrolls by one row when the cursor goes below them. */
static void draw_text(char *row)
{
    const char *text = aprs.w->message.text;
    const uint8_t n = aprs.w->message.text_len;
    const uint8_t cursor = text_cursor();
    uint8_t line = 0u, col = cursor, rows = TEXT_ROWS + 1u, start = 0u;
    if (m.edit) {
        rows = TEXT_ROWS;
        while (col >= TEXT_CHARS) { col = (uint8_t)(col - TEXT_CHARS); line++; }
        if (line >= TEXT_ROWS) { line--; start = TEXT_CHARS; }
    }
    for (uint8_t i = 0u; i < rows; i++) {
        uint8_t count = 0u;
        while (count < TEXT_CHARS && start < n) row[count++] = text[start++];
        row[count] = '\0';
        m.A->print_normal(row, PANE_X, 0u, i);
    }
    if (m.edit) draw_cursor(cursor < n ? text[cursor] : '\0',
                            (uint8_t)(PANE_X + col * 7u), line);
}

/* To, centred; or Send: what MENU is about to send, or what is missing. */
static void draw_to_send(char *ui, char *row)
{
    const aprs_message_draft_t *draft = &aprs.w->message;
    const uint8_t n = draft->destination_len;
    memcpy(row, draft->destination, n);
    row[n] = '\0';
    if (m.item == ITEM_TO) {
        pane(row, 2u);   /* centred as the cursor's x below */
        const uint8_t cursor = text_cursor();   /* row[n] is the NUL */
        if (m.edit) draw_cursor(row[cursor], (uint8_t)(PANE_X + (PANE_W - n * 7u) / 2u +
                                                       cursor * 7u), 2u);
        return;
    }
    if (!n || !draft->text_len) {
        pane(ui + (n ? MSG_T_NO_TEXT : MSG_T_NO_TO), 2u);
        return;
    }
    pane(row, 1u);

    /* "14480000" (10 Hz units), then the point in front of the last five. */
    char *end = aprs_puti(row, (int32_t)m.A->tx_freq());
    char carry = '.';
    for (char *p = end - 5; p < end; p++) { const char next = *p; *p = carry; carry = next; }
    *end++ = carry; *end = '\0';
    pane(row, 3u);

    /* "ID 00" and "TRY 0/3", in place of the editor's two capsules. */
    two_digits(ui + MSG_T_ID + 3u, draft->id);
    ui[MSG_T_TRY + 4u] = (char)('0' + draft->attempts);
    capsule(ui + MSG_T_ID, RATIO_X, RATIO_X + 20u);
    capsule(ui + MSG_T_TRY, TRY_X, TRY_X + 28u);
}

static void draw(void)
{
    const app_api_t *A = m.A;
    char ui[MSG_UI_LEN] __attribute__((aligned(4)));
    char row[TEXT_CHARS + 1u];
    A->battery_sample();
    aprs_page_begin(ui, MSG_UI, sizeof ui, 34u);

    if (m.status) {   /* (offset, length) of each state's capsule */
        const uint8_t *info = (const uint8_t *)ui + MSG_T_STATES + (m.status - 1u) * 2u;
        A->print_inverse(ui + info[0], STATE_X, 0u, true, true,
                         (uint8_t)(STATE_X + info[1] * 4u));
    }

    /* The entries before, on and after the selected one: the asset repeats
     * the last one in front and the first one behind. */
    const char *menu = ui + MSG_T_MENU + m.item * MSG_T_MENU_STRIDE;
    A->print_normal(menu, 0u, 0u, 1u);
    A->print_string(menu + MSG_T_MENU_STRIDE, 0u, 0u, 2u, 8u);
    A->print_normal(menu + 2u * MSG_T_MENU_STRIDE, 0u, 0u, 4u);
    ui[MSG_T_COUNT] = (char)('1' + m.item);
    A->print_normal(ui + MSG_T_COUNT, 6u, 0u, 6u);
    A->draw_line(A->fb, INDEX_SEP_X, 0, INDEX_SEP_X, 55, true);
    for (uint8_t x = 0u; x < INDEX_SEP_X; x += 2u) A->fb[5][x] = 0x40u;

    if (m.item == ITEM_TEXT) draw_text(row);
    else draw_to_send(ui, row);

    if (m.edit) {
        if (m.bad) A->print_tiny(ui + MSG_T_INVALID, PANE_X, 48u, false, true);
        else {
            char *ratio = ui + MSG_T_RATIO + m.item * MSG_T_MENU_STRIDE;
            two_digits(ratio, *length());
            capsule(ratio, RATIO_X, RATIO_X + 20u);
        }
        A->asset_read((uint16_t)(EDIT_UI + EDIT_T_MODE_UP + m.mode * 4u), row, 4u);
        capsule(row, MODE_X, MODE_X + 12u);
    }
    A->blit_status(); A->blit_full();
}

/* v moved one step in direction d within 0..n-1, wrapping at both ends. */
static uint8_t wrap(uint8_t v, int8_t d, uint8_t n)
{
    if (d > 0) return (uint8_t)(v + 1u < n ? v + 1u : 0u);
    return (uint8_t)(v ? v - 1u : n - 1u);
}

/* A new message, or a change to it, ends the pending one. */
static void drop_pending(void)
{
    if (m.status == MSG_SENT) finish_pending();
    m.status = MSG_IDLE;
}

static void index_key(uint8_t key)
{
    const aprs_message_draft_t *draft = &aprs.w->message;
    const int8_t d = m.A->nav_dir(key);
    if (d) {
        m.item = wrap(m.item, d, ITEM_COUNT);
        aprs.w->message_log.item = m.item;   /* kept across a transmission */
    } else if (key == APP_KEY_EXIT) m.running = false;
    else if (key == APP_KEY_MENU) {
        if (m.item != ITEM_SEND) { drop_pending(); open_field(); }
        else if (draft->destination_len && draft->text_len) {
            drop_pending();
            m.request_send = true;
        }
    }
}

/* hold: a number key held long enough for its digit. */
static void field_key(uint8_t key, bool hold)
{
    m.bad = false;
    if (key <= APP_KEY_9) number(key, hold);
    else if (key == APP_KEY_MENU) commit_field();
    else if (key == APP_KEY_EXIT) cancel_field();
    else if (key == APP_KEY_F) erase();
    else if (key == APP_KEY_STAR) {
        settle();
        if (m.item == ITEM_TO) m.mode = m.mode == 2u ? 0u : 2u;
        else if (++m.mode >= 3u) m.mode = 0u;
    } else {
        settle();
        m.cursor = wrap(m.cursor, m.A->nav_dir(key), (uint8_t)(*length() + 1u));
    }
}

static void press(uint8_t key, bool hold)
{
    if (key >= APP_KEY_PTT) return;    /* A/B, BAND and V/M are the root's */
    m.redraw = true;
    if (m.edit) field_key(key, hold);
    else index_key(key);
}

/* Edit's key timing: LEFT/RIGHT act when pressed and repeat, the other keys
 * act when released, unless a number key was held for its digit. */
static void keypad(uint8_t key)
{
    const bool nav = m.A->nav_dir(key) != 0;
    if (key != m.held_key) {
        const uint8_t released = m.held_key;
        const bool act = !m.long_fired;
        m.held_key = key;
        m.held_ticks = 0u;
        m.long_fired = nav || key >= APP_KEY_INVALID;
        if (released >= APP_KEY_SAVER) m.redraw = true;   /* the screen is ours again */
        if (act) press(released, false);
        if (nav) press(key, false);
    } else if (nav) {
        if (++m.held_ticks >= REPEAT_TICKS && !(m.held_ticks & 7u)) press(key, false);
    } else if (!m.long_fired && m.edit && key <= APP_KEY_9 && ++m.held_ticks >= HOLD_TICKS) {
        m.long_fired = true;
        press(key, true);
    }
}

static void msg_open(uint8_t held_key, bool resume)
{
    aprs_message_draft_t *draft = &aprs.w->message;
    memset(&m, 0, sizeof m);
    m.A = aprs.A;
    m.held_key = held_key;
    m.long_fired = true;   /* a key held since before is not one of ours */
    m.running = true;
    m.redraw = true;
    m.item = aprs.w->message_log.item;
    draft_load();
    if (!resume && draft->attempts) finish_pending();
    if (resume) {
        m.status = aprs.tx_result == APRS_TX_RESULT_SENT ? MSG_SENT :
                   aprs.tx_result == APRS_TX_RESULT_NO_CALL ? MSG_NO_CALL : MSG_FAILED;
        if (aprs.tx_result == APRS_TX_RESULT_SENT) {
            if (draft->attempts < SEND_ATTEMPTS) draft->attempts++;
            /* Kept with its id: the next launch takes a new one. */
            if (draft->attempts == 1u) draft_save();
            m.retry_due = m.A->ticks_ms() + ACK_WAIT_MS;
        } else if (draft->attempts) finish_pending();
        aprs.tx_result = APRS_TX_RESULT_NONE;
    }
}

static void msg_enter(uint8_t held_key, bool resume)
{
    /* After an automatic ACK the root has put the state back as it was. */
    if (aprs.tx_result != APRS_TX_RESULT_ACK) msg_open(held_key, resume);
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
    /* Match APRS RX: do not spend a frame's 53 ms sample-ring margin on
     * display or ADC work while a slicer is receiving a plausible frame. Typing
     * comes first though: a short press must not be lost to a busy channel. */
    const bool typing = key < APP_KEY_INVALID || m.held_key < APP_KEY_INVALID || m.pending;
    if (!typing && m.A->aprs_ctl(APP_APRS_BUSY, 0u, NULL) && ++m.busy_for < BUSY_MAX) {
        m.A->backlight_update();
        return APRS_ACT_NONE;
    }
    m.busy_for = 0u;
    keypad(key);
    if (!m.running) return APRS_ACT_EXIT;
    if (m.pending && ++m.pending_ticks >= SETTLE_TICKS) { settle(); m.redraw = true; }
    aprs.nav_locked = m.edit;   /* confirm or cancel first, as in Edit */
    if (m.request_send) m.status = MSG_TX;
    if (m.redraw) { m.redraw = false; draw(); }
    m.A->backlight_update();
    if (m.request_send) return APRS_ACT_SEND_MSG;
    if (m.status == MSG_SENT &&
        (int32_t)(m.A->ticks_ms() - m.retry_due) >= 0) {
        if (aprs.w->message.attempts < SEND_ATTEMPTS) {
            m.status = MSG_TX;
            draw();
            return APRS_ACT_SEND_MSG;
        }
        finish_pending();
        m.status = MSG_NO_ACK; m.redraw = true; m.A->backlight_on();
    }
    return APRS_ACT_NONE;
}

const aprs_leaf_ops_t aprs_msg_ops APRS_LEAF_OPS = {
    .enter = msg_enter, .step = msg_step, .leave = aprs_rx_leave, .service = NULL
};
