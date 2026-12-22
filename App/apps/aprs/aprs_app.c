/* APRS big-slot root: one loop, no feature loop in a leaf. A/B cycles the
 * three operational screens; BAND opens the modal profile editor, V/M the
 * modal digipeater. The side keys stand for them on the UV-K1, which lacks
 * them: SIDE1 is A/B, a short SIDE2 press BAND, a long one V/M. */
#include "aprs_app.h"
#include "aprs_assets.h"

struct aprs_root aprs;
aprs_leaf_state_t aprs_leaf_state;

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst; const uint8_t *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int value, size_t n)
{
    uint8_t *d = dst;
    while (n--) *d++ = (uint8_t)value;
    return dst;
}

char *aprs_puti(char *out, int32_t value)
{
    return aprs.A->append_i32(out, value);
}

char *aprs_put(char *out, const char *text)
{
    while (*text) *out++ = *text++;
    return out;
}

_Static_assert(RX_T_TITLE == 0u && TX_T_TITLE == 0u && MSG_T_TITLE == 0u &&
               EDIT_T_TITLE == 0u && DIGI_T_TITLE == 0u,
               "aprs_page_begin() prints the title at ui + 0");

/* The header every page starts from: its UI texts (title at offset 0) read
 * into ui, a blank screen, the title capsule up to title_end, the battery. */
void aprs_page_begin(char *ui, uint16_t offset, uint16_t length, uint8_t title_end)
{
    const app_api_t *A = aprs.A;
    A->asset_read(offset, ui, length);
    A->display_clear();
    A->status_clear();
    A->print_inverse(ui, 2u, 0u, true, true, title_end);
    A->draw_battery();
}

/* RX and Messages poll the resident receiver. Leaving either stops it:
 * nothing polls on TX and Edit, nor during a transmission. */
void aprs_rx_leave(void)
{
    const app_api_t *A = aprs.A;
    A->aprs_ctl(APP_APRS_RX_STOP, 0u, NULL);
    A->set_af(APP_AF_MUTE);
    A->audio_path(false);
}

/* Expand one packed 20x20 monochrome icon directly into three framebuffer
 * pages.  Icons carry no padding: 20 little-endian bits per column, hence
 * exactly 50 bytes. RX/TX use shift 1; Edit uses shift 4 to retain its current
 * vertical placement. The temporary buffer lives on the caller's stack. */
void aprs_draw_symbol(uint8_t symbol, uint8_t overlay_place)
{
    uint8_t packed[SYM_PACKED_BYTES];
    uint8_t x=108u,page=4u,shift=1u;
    if(overlay_place&APRS_SYMBOL_EDIT_FLAG){ x=79u; page=2u; shift=4u; }
    const uint8_t overlay=(uint8_t)(overlay_place&~APRS_SYMBOL_EDIT_FLAG);
    const uint16_t offset =
        (uint16_t)(SYM_BITMAPS + (uint16_t)symbol * SYM_PACKED_BYTES);
    aprs.A->asset_read(offset, packed, sizeof packed);

    const uint8_t *input = packed;
    uint32_t bits = 0u;
    uint8_t valid = 0u;
    for (uint8_t column = 0u; column < SYM_W; column++) {
        while (valid < SYM_BITS_PER_COL) {
            bits |= (uint32_t)*input++ << valid;
            valid = (uint8_t)(valid + 8u);
        }
        uint32_t pixels = (bits & 0xFFFFFu) << shift;
        bits >>= SYM_BITS_PER_COL;
        valid = (uint8_t)(valid - SYM_BITS_PER_COL);
        for (uint8_t out = 0u; out < 3u; out++) {
            aprs.A->fb[page + out][x + column] = (uint8_t)pixels;
            pixels >>= 8;
        }
    }
    if(!overlay) return;
    /* One framed 3x5 qualifier shared by RX, TX and Edit. */
    uint8_t *top=aprs.A->fb[page]+x,*bottom=aprs.A->fb[page+1u]+x;
    aprs.A->asset_read(RX_OVERLAY_BADGE,top,RX_OVERLAY_BADGE_LEN);
    for (uint8_t column=0u;column<RX_OVERLAY_BADGE_LEN;column++)
        bottom[column]=(uint8_t)((bottom[column]&0xF8u)|
                                 ((top[column]|top[column]>>7)&3u));
    aprs.text[0]=(char)overlay; aprs.text[1]='\0';
    aprs.A->print_tiny(aprs.text,(uint8_t)(x+2u),(uint8_t)(page*8u+3u),false,true);
}

static uint8_t screen_leaf(uint8_t screen)
{
    if (screen == APRS_SCREEN_DIGI) return APRS_LEAF_DIGI;
    return screen == APRS_SCREEN_EDIT ? APRS_LEAF_EDIT : screen;
}

static bool build_frame(uint8_t kind)
{
    aprs.build_kind = kind;
    aprs.tx_len = 0u;
    return aprs.A->leaf_load(APRS_LEAF_TRANSPORT) && aprs_ops.service &&
           aprs_ops.service();
}

static bool open_screen(uint8_t screen, uint8_t held, bool resume)
{
    if (screen >= APRS_SCREEN_COUNT)
        return false;
    if (screen == APRS_SCREEN_TX && !resume)
        build_frame(APRS_BUILD_BEACON);   /* no usable MyCall is drawn as Set MyCall */
    if (!aprs.A->leaf_load(screen_leaf(screen)))
        return false;
    aprs.screen = screen;
    aprs.nav_locked = false;
    if (aprs_ops.enter) aprs_ops.enter(held, resume);
    return true;
}

static uint8_t next_screen(uint8_t screen)
{
    if (screen == APRS_SCREEN_RX) return APRS_SCREEN_TX;
    if (screen == APRS_SCREEN_TX) return APRS_SCREEN_MSG;
    return APRS_SCREEN_RX;
}

static bool switch_screen(uint8_t screen, uint8_t held)
{
    if (screen == aprs.screen) return true;
    if (aprs_ops.leave) aprs_ops.leave();
    if (screen >= APRS_SCREEN_EDIT) aprs.return_screen = aprs.screen;
    return open_screen(screen, held, false);
}

/* Build a beacon or a message (kind), or take the digipeater's queued frame
 * (kind 0), send it, then resume the screen that asked: it reads tx_result.
 * The codec may leave NO_CALL in tx_result when it builds no frame. */
static bool transmit(uint8_t kind, uint8_t held)
{
    if (aprs_ops.leave) aprs_ops.leave();
    aprs.tx_result = APRS_TX_RESULT_FAILED;
    if ((kind ? build_frame(kind) : aprs.A->leaf_load(APRS_LEAF_TRANSPORT)) &&
        aprs_modem_send())
        aprs.tx_result = APRS_TX_RESULT_SENT;
    return open_screen(aprs.screen, held, true);
}

/* Send the automatic ACK the firmware holds for a message received on RX or
 * MSG, then carry on: RX shows the newest frame, MSG gets its state and the
 * field being typed back, both overwritten by the transmission. Not inlined:
 * the copies must not stay on the stack while the receiver runs. */
__attribute__((noinline))
static bool send_ack(uint8_t held)
{
    if (aprs.A->aprs_ctl(APP_APRS_TAKE_ACK, 0u, aprs.text) != (int32_t)sizeof(app_aprs_tx_job_t))
        return true;
    aprs_page_workspace_t *const page = &aprs.w->page;
    const aprs_leaf_state_t state = aprs_leaf_state;
    uint8_t field[sizeof page->msg];
    memcpy(field, &page->msg, sizeof field);

    aprs_ops.leave();
    if (aprs.A->leaf_load(APRS_LEAF_TRANSPORT)) (void)aprs_ops.step(0u);
    aprs_leaf_state = state;
    memcpy(&page->msg, field, sizeof field);
    if (!aprs.A->leaf_load(aprs.screen)) return false;
    aprs.tx_result = APRS_TX_RESULT_ACK;
    aprs_ops.enter(held, true);
    aprs.tx_result = APRS_TX_RESULT_NONE;
    return true;
}

static bool apply_action(uint8_t action, uint8_t held)
{
    if (action == APRS_ACT_NONE) return true;
    if (action == APRS_ACT_EDIT_REDRAW) {
        if (!aprs.A->leaf_load(APRS_LEAF_EDIT_RENDER)) return false;
        (void)aprs_ops.service();
        return aprs.A->leaf_load(APRS_LEAF_EDIT);
    }
    if (action == APRS_ACT_EXIT) return false;
    if (action == APRS_ACT_SEND) return transmit(APRS_BUILD_BEACON, held);
    if (action == APRS_ACT_RX) return switch_screen(APRS_SCREEN_RX, held);
    if (action == APRS_ACT_MSG) return switch_screen(APRS_SCREEN_MSG, held);
    if (action == APRS_ACT_TX) return switch_screen(APRS_SCREEN_TX, held);
    if (action == APRS_ACT_SEND_MSG) return transmit(APRS_BUILD_MESSAGE, held);
    if (action == APRS_ACT_DIGI_SEND) return transmit(0u, held);
    return false;
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    if (api->api_size < offsetof(app_api_t, aprs_ctl) + sizeof api->aprs_ctl ||
        !api->aprs_ctl || !api->leaf_load)
        return;

    aprs_workspace_t workspace;
    char text[APRS_TEXT_MAX];
    uint8_t intent = APRS_SCREEN_RX;

    memset(&workspace, 0, sizeof workspace);
    aprs.A = api;
    aprs.w = &workspace;
    aprs.text = text;
    aprs.running = true;
    aprs.return_screen = APRS_SCREEN_COUNT;

    /* The transport bank loads the settings and runs a silent launch's one
     * job (clearing aprs.running) before anything touches the UI: that code
     * then takes no root bytes, which stay resident beside every page. A bank
     * that does not load answers a silent job as not sent; TX_DONE without
     * a taken job is refused harmlessly by the firmware. */
    if (!api->leaf_load(APRS_LEAF_TRANSPORT)) {
        api->aprs_ctl(APP_APRS_TX_DONE, 0u, NULL);
        return;
    }
    aprs_ops.enter(0u, false);
    if (!aprs.running) return;

    if (api->handoff_read(&intent, sizeof intent, NULL) < 1 ||
        intent >= APRS_SCREEN_COUNT)
        intent = APRS_SCREEN_RX;

    api->backlight_on();
    aprs.previous_key = api->get_key();
    /* A side key may still be down from a long-press shortcut that launched
     * the app: it must not count as a press of the app's own. */
    if (aprs.previous_key == APP_KEY_SIDE1) aprs.previous_key = APP_KEY_K10_AB;
    aprs.side_hold = APRS_SIDE_LONG;
    if (!open_screen(intent, aprs.previous_key, false)) return;

    while (aprs.running) {
        uint8_t key = api->get_key();
        /* The side keys stand for the UV-K10 Pro keys a UV-K1 lacks: SIDE1
         * is A/B, SIDE2 is BAND when released within APRS_SIDE_LONG loop
         * passes, V/M once held that long. */
        if (key == APP_KEY_SIDE1) key = APP_KEY_K10_AB;
        else if (key == APP_KEY_SIDE2) {
            key = APP_KEY_INVALID;
            if (aprs.side_hold < APRS_SIDE_LONG && ++aprs.side_hold == APRS_SIDE_LONG)
                key = APP_KEY_K10_VM;
        } else {
            if (aprs.side_hold && aprs.side_hold < APRS_SIDE_LONG) key = APP_KEY_K10_BAND;
            aprs.side_hold = 0u;
        }
        const bool pressed = key != APP_KEY_INVALID && key != aprs.previous_key;
        if (pressed && !aprs.nav_locked) {
            uint8_t target = APRS_SCREEN_COUNT;
            if (aprs.screen == APRS_SCREEN_DIGI) {
                /* Back where V/M came from; launched straight into the
                 * digipeater, there is none and EXIT reaches the leaf. */
                if (key == APP_KEY_K10_VM || key == APP_KEY_EXIT)
                    target = aprs.return_screen;
            } else if (aprs.screen != APRS_SCREEN_EDIT) {
                if (key == APP_KEY_K10_AB) target = next_screen(aprs.screen);
                else if (key == APP_KEY_K10_BAND) target = APRS_SCREEN_EDIT;
                else if (key == APP_KEY_K10_VM) target = APRS_SCREEN_DIGI;
            }
            if (target < APRS_SCREEN_COUNT) {
                if (!switch_screen(target, key)) break;
                aprs.previous_key = key;
                api->delay_ms(10u);
                continue;
            }
        }
        aprs.previous_key = key;
        const uint8_t action = aprs_ops.step ? aprs_ops.step(key) : APRS_ACT_EXIT;
        if (!apply_action(action, key)) break;
        /* Between two keys: the transmission takes most of a second. */
        if (aprs.screen <= APRS_SCREEN_MSG && key >= APP_KEY_INVALID && !send_ack(key)) break;
        api->delay_ms(10u);
    }
    if (aprs_ops.leave) aprs_ops.leave();
}
