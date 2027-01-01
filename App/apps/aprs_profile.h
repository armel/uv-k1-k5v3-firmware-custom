#ifndef APPS_APRS_PROFILE_H
#define APPS_APRS_PROFILE_H

/* Mutable APRS station profile.  The paged APRS app owns this fixed layout;
 * its editor and codec consume the same bytes. The callsign is not in it:
 * every APRS app uses the radio's MyCall (app_api my_call). */
#define APRS_PROFILE_MAGIC        0x38435041u /* "APC8": no callsign */
#define APRS_PROFILE_LEN          110u
#define APRS_COMMENT_MAX          89u
#define APRS_POS_DIGITS           13u
/* An AX.25 address holds six characters, A-Z and 0-9, plus the SSID: a
 * longer MyCall, or one with a '/', cannot be an APRS source. */
#define APRS_CALL_MAX             6u

/* Stored path indices are append-only: existing profiles keep their meaning. */
#define APRS_PATH_DIRECT          0u
#define APRS_PATH_WIDE1_1         1u
#define APRS_PATH_WIDE1_1_WIDE2_1 2u
#define APRS_PATH_ARISS           3u
#define APRS_PATH_WIDE2_2         4u
#define APRS_PATH_WIDE1_1_WIDE2_2 5u
#define APRS_PATH_MAX             5u

/* Five operational bytes stored immediately after the station profile. */
#define APRS_TX_CFG_MAGIC          0xAAu
#define APRS_TX_CFG_LEN            5u
#define APRS_TX_CFG_LEVEL          1u
#define APRS_TX_CFG_TWIST          2u
#define APRS_TX_CFG_VIEW           3u
#define APRS_TX_CFG_INTERVAL       4u
#define APRS_TX_INTERVAL_COUNT     6u

/* APRS_TX_CFG_VIEW used to hold just 0 or 14. Keep those values in the
 * low bits so existing profiles start in RX with W1 selected. */
#define APRS_TX_VIEW_COMPACT       14u
#define APRS_CFG_DIGI_W12          0x40u
#define APRS_CFG_DIGI_ACTIVE       0x80u
#define APRS_CFG_DIGI_MASK         (APRS_CFG_DIGI_ACTIVE | APRS_CFG_DIGI_W12)

/* One self-owned mutable asset.  The 28-byte generic proxy descriptor stays
 * at asset offset zero and points at this block. */
#define APRS_APP_NAME              "APRS"
#define APRS_STORE_ASSET_OFFSET    28u
#define APRS_STORE_PROFILE         0u
#define APRS_STORE_CONFIG          110u
#define APRS_STORE_LEN             115u

#define APRS_PROFILE_COMMENT_LEN  4u
#define APRS_PROFILE_ROUTE        5u  /* path in bits 5:4, SSID in bits 3:0 */
#define APRS_PROFILE_SYMBOL       6u
#define APRS_PROFILE_HEMI         7u  /* low 2 bits: S/W; high 6: symbol overlay */
#define APRS_PROFILE_POS          8u
#define APRS_PROFILE_COMMENT      21u

/* Optional APRS symbol-table overlay packed into APRS_PROFILE_HEMI without
 * changing the persistent profile layout. Zero means none, 1..10 are 0..9,
 * and 11..36 are A..Z. Existing profiles only used the two hemisphere bits. */
#define APRS_HEMI_MASK             0x03u
#define APRS_OVERLAY_SHIFT         2u
#define APRS_OVERLAY_MAX           36u
#define APRS_OVERLAY_CHAR(value) \
    ((char)((value) <= 10u ? ('0' + (value) - 1u) : \
                             ('A' + (value) - 11u)))

/* APRS overlay hand-off protocol.  TX asks the editor to return after saving;
 * the profile itself stays in the configuration proxy, not in the mailbox. */
#define APRS_TX_APP_NAME          "APRS TX"
#define APRS_EDIT_APP_NAME        "APRS Edit"
#define APRS_HANDOFF_EDIT_RETURN  1u

_Static_assert(APRS_PROFILE_POS + APRS_POS_DIGITS == APRS_PROFILE_COMMENT &&
               APRS_PROFILE_COMMENT + APRS_COMMENT_MAX == APRS_PROFILE_LEN,
               "APRS profile layout must match its declared length");
_Static_assert(APRS_STORE_CONFIG == APRS_PROFILE_LEN &&
               APRS_STORE_LEN == APRS_PROFILE_LEN + APRS_TX_CFG_LEN,
               "APRS store layout must match profile plus TX settings");

#endif
