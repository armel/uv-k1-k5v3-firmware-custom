/* AirCopy selection/confirmation leaf. It is replaced by the selected
 * transfer leaf after MENU, so this ready-screen code consumes no active RAM
 * budget while AIR or K-plug transfer code and its progress gauge run. */

#include "aircopy.h"
#include "aircopy_assets.h"

#define C (&g_aircopy)
#define A (C->api)
#define TXT(offset) (C->ui + (offset))

static void wait_key_release(void)
{
    for (uint8_t stable = 0u; stable < 5u;) {
        if (A->get_key() == APP_KEY_INVALID) stable++; else stable = 0u;
        A->delay_ms(10u);
    }
}

static bool start_allowed(void)
{
    int32_t flash_flags = APP_FLASH_OK;
    if (C->selection == AC_FLASH_SELECTION)
        flash_flags = A->flash_ctl(APP_FLASH_SECTOR_FLAGS,
                                   C->flash.scratch_base, NULL, 0u);
    if ((C->selection == AC_FLASH_SELECTION && C->link != AC_LINK_KPLUG) ||
        (C->selection == AC_FLASH_SELECTION &&
         (C->flash.size == 0u || C->flash.size > APP_FLASH_MAX_SIZE ||
          (C->flash.size & (APP_FLASH_SECTOR_SIZE - 1u)) != 0u ||
          C->flash.sector_size != APP_FLASH_SECTOR_SIZE ||
          flash_flags == APP_FLASH_ERROR ||
          (flash_flags & APP_FLASH_SECTOR_PRESERVE) == 0)) ||
        (C->link == AC_LINK_AIR &&
         (A->rx_freq() != AC_AIR_FREQUENCY ||
          A->tx_freq() != AC_AIR_FREQUENCY || A->tx_state() != 0u))) {
        A->play_tone(500u, 60u);
        return false;
    }
    wait_key_release();
    return true;
}

static void draw_selection(const char *range)
{
    const char *const role = TXT(T_ROLE + C->role * T_ROLE_STRIDE);
    const char *const link = TXT(T_LINK + C->link * T_LINK_STRIDE);
    A->print_inverse(role, 2u, 5u, false, true, 10u);
    A->print_inverse(link, 15u, 5u, false, true,
                     C->link == AC_LINK_AIR ? 27u : 31u);
    A->print_inverse(range, 2u, 6u, false, true,
                     (uint8_t)(2u + C->ui[RANGE_WIDTH + C->selection]));
    A->print_normal(TXT(C->link == AC_LINK_AIR ? T_AIR_FREQ : T_UART),
                    C->link == AC_LINK_AIR ? 63u : 49u, 0u, 6u);
}

void aircopy_ui_draw(void)
{
    /* Both strings reserve one digit for the capacity reported by the host.
     * Keep the asset pack common to K1 (2 MiB) and K10 Pro (4 MiB). */
    const char flash_mib = (char)('0' + (C->flash.size >> 20));
    C->ui[T_REPLACE_ALL + 13u] = flash_mib;
    C->ui[T_RANGE + AC_FLASH_SELECTION * T_RANGE_STRIDE + 6u] = flash_mib;
    const char *const range = TXT(T_RANGE + C->selection * T_RANGE_STRIDE);
    C->draw = aircopy_ui_draw;

    A->display_clear();
    A->status_clear();
    A->print_inverse(TXT(T_TITLE), 2u, 0u, true, true, 30u);
    A->draw_battery();

    if (C->status == AC_READY) {
        draw_selection(range);
    } else if (C->status == AC_CONFIRM) {
        A->print_inverse(TXT(T_FLASH_CONTEXT), 38u, 0u, true, true, 66u);
        A->print_normal(TXT(T_REPLACE_ALL), 2u, 125u, 1u);
        A->print_inverse(TXT(T_RESTART_AFTER),
                         10u, 3u, false, true, 118u);
        A->print_inverse(TXT(T_EXIT), 4u, 6u, false, true, 20u);
        A->print_tiny(TXT(T_CANCEL), 25u, 49u, false, true);
        A->print_inverse(TXT(T_MENU), 78u, 6u, false, true, 94u);
        A->print_tiny(TXT(T_STATUS + AC_CONFIRM * T_STATUS_STRIDE),
                      99u, 49u, false, true);
    } else {
        A->print_bold(TXT(T_STATUS + AC_FAILED * T_STATUS_STRIDE),
                      2u, 125u, 0u);
        A->print_normal(range, 2u, 125u, 2u);
        draw_selection(range);
    }
    A->blit_status();
    A->blit_full();
}

/* Returns true only when the root must replace this UI leaf by a transfer
 * leaf.  Keeping the complete ready/confirm key map here leaves resident root
 * space for the normal-RX leaf orchestrator. */
bool aircopy_ui_key(uint8_t key)
{
    if (C->status == AC_CONFIRM) {
        if (key == APP_KEY_MENU) {
            C->status = AC_READY;
            return start_allowed();
        }
        if (key == APP_KEY_EXIT) {
            C->status = AC_READY;
            C->dirty = true;
        }
        return false;
    }
    switch (key) {
    case APP_KEY_1:
        C->role ^= 1u;
        C->dirty = true;
        break;
    case APP_KEY_2:
        if (C->selection != AC_FLASH_SELECTION) {
            C->link ^= 1u;
            C->dirty = true;
        } else {
            C->api->play_tone(500u, 60u);
        }
        break;
    case APP_KEY_UP:
    case APP_KEY_DOWN:
        {
            const int8_t direction = A->nav_dir(key);
            const uint8_t count = C->link == AC_LINK_AIR
                                ? AC_FLASH_SELECTION : AC_SELECTIONS;
            if (direction > 0)
                C->selection = C->selection + 1u < count
                             ? C->selection + 1u : 0u;
            else if (direction < 0)
                C->selection = C->selection == 0u
                             ? count - 1u : C->selection - 1u;
            C->dirty = direction != 0;
        }
        break;
    case APP_KEY_MENU:
        if (C->selection == AC_FLASH_SELECTION && C->role == AC_ROLE_RX) {
            C->status = AC_CONFIRM;
            C->dirty = true;
            break;
        }
        return start_allowed();
    case APP_KEY_EXIT:
        C->running = false;
        break;
    case APP_KEY_PTT:
        break;
    default:
        C->api->play_tone(500u, 60u);
        break;
    }
    return false;
}
