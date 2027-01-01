/*
 * POCSAG BK - receives POCSAG pager transmissions at 2400, 1200 or 512 bauds
 * with the BK4829's own FSK modem, and keeps the pages: address (RIC), text,
 * function, rate, level, age. Tune the VFO to the paging channel, then launch:
 * the app does not tune (that would turn the modem's rate generator off) and
 * does not show the frequency. It sets FM itself whatever the VFO's
 * modulation (radio_ctl); the loader's RADIO_SetupRegisters puts the VFO's
 * back on exit, and the app turns the modem off and puts REG_43 back first.
 *
 * How it works, in the order a page travels:
 *
 * - Modem set-up (SEQ, arm). POCSAG RX 1.0's set-up at 1200 bauds (Ferrite's
 *   for the RT-950, also a BK4829), at the rate of key 5: REG_72 the bit rate,
 *   REG_58 the FSK RX mode (2.4K at 2400, 1.2K at 1200 and 512), REG_70 the
 *   rate generator, the sync codeword 7CD215D8 after a 16-byte preamble, the
 *   chip's CRC off, a 2040-byte frame (30 batches, each with the next one's
 *   sync codeword), almost full at 4 words. The FIFO holds 8 words of 16 bits,
 *   the first byte off the air in the low half. Turning the modem off and on is
 *   what ends a frame: RX off and on alone does not.
 *
 * - The FIFO read by time (service). At 2400 bauds a FIFO word lasts 6.67 ms
 *   and the FIFO is full in 53 ms (13.3 and 107 ms at 1200, 31.3 and 250 ms at
 *   512). The almost-full interrupt is not always raised (Ferrite's bench), and
 *   a FIFO read empty returns its old words again: valid codewords, nothing
 *   tells them apart. So words are read as they fall due by the 48 MHz cycle
 *   counter (cycles_48mhz), never ahead: the first 4.5 words after the sync,
 *   then one a word period, 4.5 words behind the modem, 3.5 words of slack
 *   either way. While a frame is read the main loop does nothing else but the
 *   keys and the LED.
 *
 * - Calibration (trim). The MCU clock is not the chip's (about 1 %), so the
 *   word period is calibrated: each almost-full interrupt (the 4th word in the
 *   FIFO) re-anchors the next word's deadline and trims the period by 1/16 of
 *   its error, and a whole frame (sync to done, 1020 words) trims it by its
 *   error / 1024. Both stay within 3 % of the rate's period. Until a first trim
 *   a frame that ends early is left on to its done interrupt (ST_WAIT, deaf
 *   meanwhile) for that measure. It starts again at each launch and key 5.
 *
 * - Batches and codewords (batch, codeword). 35 FIFO words: 16 codewords, the
 *   next batch's sync codeword and its first word (kept for the slip check).
 *   That sync tells the polarity (the modem syncs on either); without it the
 *   transmission is over, a sync 1-2 words early or 1 late is a slip, and the
 *   batch's idle words tell the polarity. A frame whose first four codewords
 *   are all past help was a false sync: the modem is set up again. A stale
 *   word (all 0, all 1, or the codeword 8 FIFO words back: an over-read FIFO)
 *   is counted and closes the page.
 *
 * - BCH (fix). One wrong bit per BCH (31,21) codeword is corrected, the even
 *   parity tells a second; a codeword past help marks its characters '?', and
 *   three in a row end the page.
 *
 * - Pages (closePage). An address opens a page, its message codewords fill it,
 *   an idle word, another address or a stale word closes it. Trailing marks
 *   and a numeric page's padding are dropped; a page with more characters lost
 *   than read is dropped, and one without text unless key 4 keeps them.
 *
 * - Function 0 and the dialects (key 6, preferAlpha). POCSAG specifies
 *   function 0 numeric: DAPNET (the default) reads it so. Some networks send
 *   their text pages as function 0: function 0 is assembled as 4-bit digits
 *   and as 7-bit text at once, and in the ASTRID dialect the text is kept when
 *   it reads as text. Functions 1-3 are text in both. The rate is any network's, apart.
 *
 * - History (rec_log, API level 5). The newest HISTORY pages are on app_main's
 *   stack, the record log's RAM queue; FLUSH writes them to the app's two log
 *   sectors once no frame has run for QUIET_MS (an erase takes up to 300 ms,
 *   far past the FIFO's slack), and on EXIT. Pages of an earlier power-on are
 *   read back from the flash, shown without age.
 *
 * - Display (draw) and keys (handleKeys). Keys every 50 ms; the redraw (11-15
 *   ms), the battery, the flash and the idle FIFO clear wait for the frame's
 *   end. The texts are assets (gen_assets.py), read in one block per redraw.
 *   MENU shows the keys and their current values.
 *
 * - USB debug build (USB_DUMP=1 ./build.sh: "POCSAG BK USB"). Every batch as
 *   read goes to the USB-C port too while a host holds it open, decoded by
 *   test/usb_dump.py, to compare with another decoder. Not in the normal build:
 *   it takes the app area's last 52 bytes and the serial service.
 *
 * Keys (UV-K5 and UV-K1): UP/DOWN (K1: RIGHT/LEFT, nav_dir) scroll the text a
 *   row when it overflows; pressed again at either end: the newer / older
 *   page · * normal view / compact view (saved) · 2 clear (the pages in flash
 *   too; between transmissions) · 3 the page's line / the counters · 4 keep
 *   the pages without text (saved) · 5 the rate: 2400, 1200, 512 (saved; not
 *   while a frame is read) · 6 the dialect: DAPNET / ASTRID (saved) · 7
 *   REG_43 7E2C (AIS RX's wide path, the default) / as the VFO left it (saved)
 *   · MENU the keys and their values (the help; 4-7 and * act in it, UP/DOWN,
 *   2 and 3 do not; EXIT or MENU closes it) · EXIT quit.
 *
 * test/emu_rx.py runs the built binary against a model of the modem
 * (test/bk4829_fsk.py).
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../app_api.h"
#include "pocsagbk_assets.h"   /* generated by gen_assets.py */

#define HOUSE_MS       50u     /* keys and screen: a slot every 50 ms            */
#define LED_MS         100u    /* a step of the LED blink                        */
#define LED_STEPS      4u      /* a new page: on, off, on, off                   */
#define REFRESH_SLOTS  100u    /* 100 housekeeping slots = 5 s (battery, age)    */
#define CLEAR_SLOTS    20u     /* the idle FIFO clear: every 20 slots = 1 s      */
#define WAIT_MS        7500u   /* a frame left on to its done: over by then (2400;
                                  as the word: 15 s at 1200, 35.2 s at 512)      */
#define QUIET_MS       1200u   /* no frame for this long: the flash may be written */
#define REDRAW_ON      1u      /* g.redraw: a key or the periodic refresh        */
#define REDRAW_FRAME   2u      /* g.redraw: a page, also wakes the backlight     */
#define ST_FRAME       1u      /* g.st: a frame is read                          */
#define ST_WAIT        2u      /* g.st: left on to its done (ST_FRAME too)       */

/* ---- the BK4829 FSK modem ----
 *
 * Talking to the chip. The BK4829 (the UV-K1's and UV-K5 v3's RF chip, a
 * BK4819 successor) sits on a 3-wire serial bus to the MCU (CS, SCL, SDA:
 * GPIOs the resident driver bit-bangs, driver/bk4829.c); the app reaches it
 * through bk_read(reg) / bk_write(reg, value) (app_api.h, the bkw() stub
 * here): one 16-bit register a call. The chip also runs the whole receiver
 * (PLL, LNA, mixer, IF filter, FM discriminator); the app leaves all of that
 * as the VFO set it, but for the FM demodulator (radio_ctl), the IF filter
 * (REG_43) and a restart of the RX chain at launch. Its FSK modem then takes
 * the discriminator's output directly, before any audio filter: the bits
 * never go through the audio path (where POCSAG RX decodes them), which is
 * what makes 2400 bauds possible.
 *
 * The registers written, bit fields as in the BK4819/BK4829 datasheet ("not
 * in the datasheet": a value taken from the stock firmware or AirCopy):
 *
 *   REG_37 9F1F   LDOs (ANA, VCO, RF, PLL), DSP, crystal and band-gap on:
 *                 BK4819_RX_TurnOn's value, launch only
 *   REG_30 0000,  the RX chain off, then on: <15> VCO calibration, <13:10>
 *          BFF1   RX link (LNA/mixer/PGA/ADC), <9> AF DAC, <8> discriminator,
 *                 <7:4> PLL/VCO, <0> RX DSP; TX DSP, mic ADC and PA gain off.
 *                 As the stock firmware before its FSK, launch only
 *   REG_43 7E2C   IF filter (key 7): <14:12> 111 RF bandwidth, <11:9> 111
 *                 the same when the signal is weak, <5:4> 10 25 kHz mode,
 *                 <2> +6 dB after the demodulator (AIS RX's wide path). The
 *                 VFO's own value is read at launch, written back on exit
 *   REG_70 00AC   <7> tone 2 on: it is the FSK modem's rate generator;
 *                 <6:0> 2C its gain (Ferrite's). 0 on exit
 *   REG_72 R72[]  the bit rate, bauds x 10.32444 (13/26 MHz crystal):
 *                 60CA 2400, 3065 1200, 14A6 512
 *   REG_58 00C9 / <0> FSK on, <3:1> RX bandwidth 100 (FSK 2.4K) at 2400, 000
 *          00C1   (FSK 1.2K) at 1200 and 512, <5:4> 00 preamble AA or 55,
 *                 <9:8> RX gain 0, <12:10> RX mode 000 (FSK 1.2K / 2.4K);
 *                 <7:6> 11 not in the datasheet (stock's, AirCopy's)
 *   REG_5A 7CD2,  the 4 sync bytes, sent first to last: POCSAG's sync
 *   REG_5B 15D8   codeword 7CD215D8. The modem also syncs on its inverse
 *   REG_5C 5625   <6> 0: the chip's CRC off (AirCopy's 5665 with bit 6 clear;
 *                 the rest not in the datasheet)
 *   REG_5D F7E0   frame length - 1 = 2039: <15:8> F7 the low 8 bits, <7:5>
 *                 111 the high 3; 2040 bytes = 30 batches, each 16 codewords
 *                 and the next batch's sync codeword (68 bytes)
 *   REG_5E 3204   <2:0> 4: the RX FIFO (8 words) almost full at 4 words;
 *                 <9:3> 64 the TX threshold, unused (AirCopy's value)
 *   REG_59 ...    <14> clear the RX FIFO, <12> RX on, <7:4> F: 16 preamble
 *                 bytes before the sync (with 8 about half the first syncs
 *                 stall: Ferrite's bench), <3> 4-byte sync. 0 = modem idle
 *   REG_3F 3002   interrupt enables: <13> RX finished (the frame's length is
 *                 in), <12> RX FIFO almost full, <1> sync found. 0 = none
 *
 * The order (SEQ, bkSeq): interrupts off, REG_59 0, REG_58 0, REG_02 0 (the
 * modem off: that is what ends a frame; RX off and on alone does not), then
 * REG_70, the rate, the sync, CRC, length, thresholds, REG_72 at the chosen
 * rate, REG_43, REG_58 (on), the FIFO cleared, RX on, REG_02 0, REG_3F.
 *
 * Reading it out. The chip has no interrupt line the app can use: service()
 * polls REG_0C <0> (an interrupt is pending), then writes REG_02 0 and reads
 * REG_02 for the flags (the same bits as REG_3F: <1> sync, <12> almost full,
 * <13> RX finished), up to 8 times a pass. Each read of REG_5F pops one
 * 16-bit FIFO word, the first byte off the air in its low half: two words
 * make a codeword, fifoWord() swaps the bytes back. The FIFO holds 8 words
 * and a read of an empty FIFO returns old words again (valid codewords), so
 * words are read by time, never ahead of the modem (see "The FIFO read by
 * time" above). Between frames, once a second, REG_59 with <14> and <12>
 * clears the FIFO with RX left on (Ferrite's pager_clear): a frame that ran
 * on past a transmission's end filled it with noise.
 *
 * At 1200 bauds this differs from POCSAG RX 1.0 (commit 037d9e86, which
 * decoded 1200 on air with the modem): 1.0 used REG_70 00C3, left REG_43 as
 * the VFO set it and did not re-cycle the RX chain; this app keeps the 2400
 * set's choices at every rate. */
#define REG_02      0x02   /* interrupt flags: write 0, then read             */
#define REG_0C      0x0C   /* <0> = 1: an interrupt is pending                 */
#define REG_3F      0x3F   /* interrupt enables                               */
#define REG_43      0x43   /* RF / AF filters (key 7)                          */
#define REG_58      0x58   /* FSK mode: 0x00C9 = FSK 2.4K RX, 0x00C1 = 1.2K, modem on */
#define REG_72      0x72   /* the FSK rate: bauds x 10.32444                  */
#define REG_59      0x59   /* FSK control: FIFO clear, RX on, preamble, sync length */
#define REG_5F      0x5F   /* FSK FIFO, 16 bits a word                        */
#define REG_70      0x70   /* tone 2: the FSK rate generator                  */
#define IRQ_SYNC    0x0002u /* the sync word was found                         */
#define IRQ_AF      0x1000u /* RX FIFO almost full: REG_5E<5:0> = 4 words      */
#define IRQ_DONE    0x2000u /* the frame (REG_5D) is complete                  */
#define CTRL        0x00F8u /* REG_59: preamble 16 bytes (<7:4>), sync 4 bytes (<3>) */
#define CTRL_RX     0x1000u
#define CTRL_CLR    0x4000u
#define FRAME_BYTES 2040u  /* 30 batches of 68 bytes: 16 codewords and the next sync */
#define FRAME_WORDS (FRAME_BYTES/2u)
#define BATCH_FIFO  34u    /* FIFO words a batch: 16 codewords, the next sync */
#define NEXT_ERR    4u     /* wrong bits tolerated in the next batch's sync   */

/* ---- reading the FIFO by time ---- */
#define W2400       320000u        /* cycles a FIFO word: 16 bits at 2400 bauds, 48 MHz */
/* The rates, in g.rate order: 0 = 2400, so a page record without the rate
 * bits reads as 2400. A FIFO word is W2400 x MUL / 256 cycles: 320000,
 * 640000, 1500000, exact without a division. The calibrated period stays
 * within 3 % of it (trim), the done check takes 32 words (3.1 %), and
 * WAIT_MS scales as the word: w0 x 3 / 128 ms. */
static const uint16_t MUL[3]={256,512,1200};
_Static_assert(WAIT_MS*128u==W2400*3u,"WAIT_MS = W2400 x 3 / 128");
static const uint16_t INV[3]={32768,16384,6991};   /* 2^23 / MUL: ck in 2400's units */
static const uint16_t R72[3]={0x60CA,0x3065,0x14A6};   /* REG_72 */
/* The title, one per dialect and rate in the assets: T_TITLE + 8 x mode
 * (dialect x 4 + rate). Dialects (key 6): 0 DAPNET, function 0 numeric as POCSAG
 * specifies; 1 ASTRID, function 0 shown as text when it reads as text
 * (preferAlpha). */
#define RATES       3u
#define ASTRID      4u     /* mode: the dialect bit (key 6)                    */

/* ---- POCSAG (test/pocsag.py) ---- */
#define SYNC        0x7CD215D8u
#define IDLE        0x7A89C197u
#define GEN         0x769u /* BCH (31,21): x^10 + x^9 + x^8 + x^6 + x^5 + x^3 + 1 */
#define FUNC_NUMERIC 0u    /* by usage: function 0 numeric, the others text */
#define AUTO_MIN_ALPHA 3u  /* func 0: enough alpha text before overriding it */
#define MSG_MAX     80u    /* characters kept per page                      */
#define GAP         0x7Fu  /* a character lost with a bad codeword: shown as '?' */
#define BAD_RUN     3u     /* bad codewords in a row that end a page        */
#define HISTORY     10u    /* pages kept in RAM: 100 B of app_main's stack each
                              (a page_t and its pointer); with the flash log,
                              the newest ones, not written yet */

/* The modem's writes, in order. Off (modemOff): no interrupt, no RX, the
 * modem's frame ended. Then the set-up (arm), with the modem off: REG_70 (tone
 * 2 on: gain 0x2C, Ferrite), the rate (2400 x 10.32444, as AirCopy), the sync
 * codeword, the chip's CRC off (AirCopy's REG_5C, bit 6 clear), the frame
 * length (bytes - 1: <15:8> low byte, <7:5> high bits), the FIFO thresholds
 * (AirCopy's: almost full at 4 words); REG_72 at the rate (key 5), REG_43 (key
 * 7) and REG_58, set by arm() first; the RX FIFO cleared, RX on, the
 * interrupts. Not const: arm() fills in its three entries. */
static uint16_t SEQ[][2]={
    {REG_3F,0},{REG_59,0},{REG_58,0},{REG_02,0},
    {REG_70,0x00ACu},{0x72,0x60CA},{0x5A,SYNC>>16},{0x5B,SYNC&0xFFFFu},{0x5C,0x5625},
    {0x5D,(((FRAME_BYTES-1u)&0xFFu)<<8)|((((FRAME_BYTES-1u)>>8)&7u)<<5)},{0x5E,0x3204},
    {REG_72,0},{REG_43,0},{REG_58,0},
    {REG_59,CTRL|CTRL_CLR},{REG_59,CTRL|CTRL_RX},{REG_02,0},{REG_3F,IRQ_SYNC|IRQ_AF|IRQ_DONE},
};
#define SEQ_OFF     4u     /* the writes of modemOff()                         */
#define SEQ_RATE    11u    /* arm(): REG_72, REG_43, REG_58                      */
#define SEQ_N       (sizeof SEQ/sizeof SEQ[0])

typedef struct {
    uint32_t ric;                      /* 21-bit address                          */
    uint32_t t;                        /* ticks_ms when received                  */
    int16_t  rssi;
    uint8_t  func, alpha;              /* alpha: <0> the 7-bit view of function 0,
                                          <2:1> the rate (g.rate)               */
    uint8_t  len;                      /* characters; the flash log keeps the
                                          page up to here and those (LEN_AT)    */
    char     text[MSG_MAX];            /* text[0] while len = 0: 1 = characters
                                          came but none was read ("Text Lost"),
                                          0 = an address alone ("Tone Only")    */
} page_t;
_Static_assert(sizeof(page_t)==96u && sizeof(page_t)<=APP_LOG_REC_MAX,
               "a page is a 96-byte record of the flash log");
/* The log rounds what it keeps up to 4 bytes: 13 + len, so text[0] (the
 * mark of a page without text) is kept with len = 0. */
_Static_assert(offsetof(page_t,text)%4u!=0u,
               "the flash log must keep text[0] of a page without text");

/* a view of the page being read: its characters so far */
typedef struct {
    uint8_t  len;
    uint8_t  acc, na;                  /* character being assembled, its bits     */
    uint8_t  taint;                    /* that character lost bits with a bad word */
    uint8_t  ctrl;                     /* 7-bit control characters met but NUL (dropped) */
    char     text[MSG_MAX];
} view_t;

/* the page being read */
typedef struct {
    uint32_t ric;
    uint8_t  has;                      /* an address was read: a page is open     */
    uint8_t  func, alpha;
    uint8_t  badrun;                   /* bad codewords in a row inside the page  */
    view_t   v[2];                     /* as its function says; func 0: its 7-bit
                                          view too, kept until closePage chooses */
} msg_t;

/* The app state in one struct: a function loads one base address instead of one
 * literal-pool word per global. Bytes, then halfwords, then words. The loader
 * zeroes the app area (.bss) at every launch. */
static struct {
    uint8_t  prevKey, redraw;
    bool     running;
    uint8_t  mode, rsv, wide;          /* the saved settings, in cfg order: the
                                          dialect (key 6) x 4 + the rate (key 5),
                                          unused, key 7 (wide: REG_43 7E2C, 0:
                                          the VFO's) */
    uint8_t  cw, spk, tones;           /* view (0 normal, CW_COMPACT compact), the
                                          speaker (POCSAG RX's key 1: unused, no room),
                                          key 4: keep the pages without text */
    uint8_t  rate;                     /* mode's: 0 2400, 1 1200, 2 512 (not saved) */
    uint8_t  count;                    /* pages kept in RAM (the log's queue)     */
    uint8_t  refresh;                  /* housekeeping slots since the last redraw */
    uint8_t  clr;                      /* housekeeping slots since the idle FIFO clear */
    uint8_t  top, lim;                 /* first text row shown, its limit         */
    uint8_t  dbg;                      /* key 3: the counters instead of the page's line */
    uint8_t  help;                     /* MENU: the keys and their values shown   */
    uint8_t  led;                      /* steps left of the LED blink             */
    uint8_t  st;                       /* ST_FRAME: the modem found a sync, words to
                                          read; ST_WAIT too: the frame is over, the
                                          modem left on to its done (ST_FRAME kept) */
    uint8_t  cal;                      /* the word period was trimmed at least once */
    uint8_t  first;                    /* the first batch of the frame            */
    uint8_t  inv;                      /* the transmission's polarity (1: inverted) */
    uint8_t  nw;                       /* FIFO words of the batch read so far     */
    uint8_t  afArm;                    /* a word read (or the sync) since the last re-anchor */
    uint8_t  nRead;                    /* words read in service()'s last pass     */
    uint8_t  since;                    /* words read since the last re-anchor, held at 255 */
    uint16_t words;                    /* FIFO words of the frame read so far      */
    uint16_t r43;                      /* REG_43 as the loader left it             */
    uint16_t cur;                      /* page shown (0 = newest)                 */
    uint16_t total;                    /* pages in RAM and in the log: set by
                                          draw() for the keys, as lim             */
    uint16_t nPage;                    /* pages received                          */
    int16_t  rssi;                     /* level at the frame's sync               */
    struct {                           /* the counters: key 2 clears them          */
        uint16_t sync;                 /* sync codewords the modem found           */
        uint16_t fix, bad;             /* codewords put right (one bit) / past help */
        uint16_t stale;                /* all-0 / all-1, or the codeword 4 back again */
        uint16_t slip;                 /* a batch's next sync 1-2 words early or 1 late */
        uint16_t trunc;                /* frames ended by their length, the transmission on */
        uint32_t ok;                   /* codewords right as read                  */
    } n;
    uint32_t w;                        /* cycles a FIFO word, calibrated           */
    uint32_t w0;                       /* the same, uncalibrated, at the rate      */
    uint32_t next;                     /* cycles_48mhz when the next word is due   */
    uint32_t t0;                       /* cycles_48mhz at the frame's sync         */
    uint32_t tMs;                      /* ticks_ms at the frame's sync             */
    uint32_t tArm;                     /* ticks_ms when the modem was last set up  */
    const app_api_t *A;
    char *text;                        /* formatting buffer (app_main's stack)    */
    page_t **history;                  /* newest first; buffers on app_main's stack */
    msg_t *m;                          /* the page being read (app_main's stack)   */
    uint16_t *fifo;                    /* the batch's FIFO words (app_main's stack) */
} g;
_Static_assert(offsetof(__typeof__(g),tones)-offsetof(__typeof__(g),mode)==5u,
               "the 6 saved bytes, in cfg order (cfg_load / cfg_save from &g.mode)");
#define str g.text

/* the help's values (gen_assets.py HELP, the same order): the bytes of the
 * rate (key 5), the mode (key 6), keys 4 and 7, the view */
static const uint8_t HELP_OF[HELP_ROWS]={
    offsetof(__typeof__(g),rate),offsetof(__typeof__(g),mode),
    offsetof(__typeof__(g),tones),offsetof(__typeof__(g),wide),offsetof(__typeof__(g),cw),
};

/* ---- tiny freestanding helpers: GCC may turn the zeroing / copy loops into calls ---- */
void *memset(void *d, int c, size_t n) {
    uint8_t *p = d; while (n) p[--n] = (uint8_t)c; return d;
}
void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *p = d; const uint8_t *q = s;
    while (n) { --n; p[n] = q[n]; } return d;
}

/* ---- formatting ---- */
__attribute__((noinline))
static char *put(char *o,const char *s){ while(*s)*o++=*s++; return o; }
/* Formatting by repeated subtraction: no division. Values printed stay below
 * 10000000 (a RIC is 21 bits: 2097151). */
static unsigned sub(uint32_t *v,uint32_t d){ unsigned q=0; while(*v>=d){ *v-=d; q++; } return q; }
/* The resident formatter (API level 3). One local stub keeps every call a
 * plain bl: the service lies past the ldr immediate range of the table. */
__attribute__((noinline))
static char *puti(char *o,int32_t v){ return g.A->append_i32(o,v); }
/* ticks_ms, through one stub too: it lies past the ldr range as well. */
__attribute__((noinline))
static uint32_t ms(void){ return g.A->ticks_ms(); }
/* The record log (rec_log, API level 5), through one stub as well. */
__attribute__((noinline))
static int32_t lg(uint8_t op,uint32_t arg,void *rec){ return g.A->rec_log(op,arg,rec); }
static char *put2(char *o,uint32_t v){ *o++=(char)('0'+sub(&v,10u)); *o++=(char)('0'+v); return o; }
/* a counter of the debug rows: its label, then its value held at max */
__attribute__((noinline))
static char *field(char *o,const char *label,uint32_t v,uint32_t max){
    return puti(put(o,label),(int32_t)(v>max?max:v));
}
/* str, up to o, on a tiny row at y */
__attribute__((noinline))
static void tiny(char *o,unsigned y){
    *o='\0';
    g.A->print_tiny(str,0,(uint8_t)y,false,true);
}

#define SPK_X       59u    /* speaker icon (FoxHunt's, x = 59-68), then the scroll
                              marks at x = 72-76, as in APRS RX, before the battery
                              text (x >= 83): BMP_TAIL in the assets, both in one
                              read */
#define TONE_X      45u    /* key 4 on: the bell (BMP_TONE, x = 45-52), between
                              the title capsule (x <= 26) and SPK_X */
#define NOTEXT_X    ((128u-7u*NOTEXT_CHARS)/2u)   /* "Tone Only" / "Text Lost"
                              centred (7 px a character): text from x = 32 */
#define CAPS_END    127u   /* last column of the capsules at the right of the
                              address (x >= 81 with "65535" and "10/10") */
/* The text under the address, in one of two views (key *), as APRS RX:
 * - normal (g.cw = 0): 18 characters per row on lines 1-5 (4 with key 3: the
 *   counters take line 5), scrolled by rows: a page of 80 fits;
 * - compact (g.cw = CW_COMPACT): 32 tiny characters per row, 6 px apart from
 *   y = 8: the 80 characters of a page fit in 3 rows, no scroll. */
#define ROW_CHARS   18u
#define CW_COMPACT  14u    /* compact rows: ROW_CHARS + 14 = 32 characters */
#define ROWS        5u     /* rows shown in the normal view */

/* Function 0 is numeric in the POCSAG recommendation, but some networks put
 * their 7-bit text behind it, digits and punctuation included.
 * A numeric page read as 7-bit gives control characters (one in four, about)
 * and few letters: the alpha view wins when it has at most one control
 * character in 16 (NUL, the padding, aside) and a letter in 4. */
__attribute__((noinline))
static bool preferAlpha(const msg_t *m){
    const view_t *a=&m->v[1];
    if(!(g.mode&ASTRID) || m->func!=FUNC_NUMERIC || a->len<AUTO_MIN_ALPHA) return false;
    unsigned letters=0;
    for(unsigned i=0;i<a->len;i++)
        letters+=((uint8_t)a->text[i]|32u)-'a'<26u;
    return a->ctrl*16u<=a->len && letters*4u>=a->len;
}

/* ---- a page is over: chosen view of a function-0 page, trailing marks and
 * padding dropped, then kept as the newest in RAM (the log's queue: the
 * oldest there goes when it is full). ---- */
static void closePage(msg_t *m){
    if(!m->has) return;
    m->has=0;
    view_t *v=&m->v[0];
    m->alpha=(uint8_t)preferAlpha(m);
    if(m->alpha) v++;
    const uint8_t *t=(const uint8_t *)v->text;
    unsigned n=v->len, gaps=0, lost=0;
    /* the marks of bad words after the last character were the end of the page
     * itself; so is the padding of a numeric page. Nothing left after a mark:
     * the text was lost, not absent. */
    while(n && (t[n-1u]==GAP || (m->func==FUNC_NUMERIC && t[n-1u]==' '))) lost|=t[--n]==GAP;
    for(unsigned i=0;i<n;i++) gaps+=t[i]==GAP;
    /* A page without text is dropped unless key 4 keeps them, and one with
     * more characters lost than read is always dropped; one with nothing read
     * at all is a page without text ("Text Lost"). */
    if((!n && !g.tones) || 2u*gaps>n) return;
    g.redraw|=REDRAW_FRAME;
    page_t *p=g.history[HISTORY-1u];
    for(unsigned k=HISTORY-1u;k;k--) g.history[k]=g.history[k-1u];
    g.history[0]=p;
    if(g.count<HISTORY) g.count++;
    g.nPage++;                             /* wraps after 65535: five digits in its capsule */
    p->rssi=g.rssi;                        /* the level at the frame's sync */
    p->ric=m->ric;
    p->func=m->func;
    p->alpha=(uint8_t)(m->alpha|g.rate<<1);
    p->t=ms();
    p->len=(uint8_t)n;
    memcpy(p->text,t,n);
    if(!n) p->text[0]=(char)lost;          /* which of the two draw() shows */
    g.cur=0;                               /* show it, from its first row */
    g.led=LED_STEPS;                       /* and blink: app_main() steps it */
    g.top=0;
}

/* number of 1 bits */
__attribute__((noinline))
static unsigned ones(uint32_t v){
    unsigned n=0;
    for(;v;v&=v-1u) n++;
    return n;
}

/* Remainder of the 31 upper bits by the generator: 0 for a valid codeword. */
static uint32_t syndrome(uint32_t cw){
    uint32_t r=cw>>1;
    for(unsigned i=30;i>=10u;i--) if(r&(1u<<i)) r^=GEN<<(i-10u);
    return r;
}

/* The codeword with one wrong bit corrected; false when more are wrong. The
 * syndrome of a single wrong bit i (1..31) is x^(i-1) modulo the generator:
 * the powers of x are walked until one matches. The parity then tells a second
 * wrong bit or, with a null syndrome, that the parity bit itself is wrong. */
static unsigned fix(uint32_t *pcw){   /* 0 = bad, 1 = it was right, 2 = one bit corrected */
    uint32_t cw=*pcw, s=syndrome(cw);
    unsigned q=1;
    if(s){
        uint32_t t=1;
        unsigned i=1;
        while(t!=s){
            t<<=1;
            if(t&0x400u) t^=GEN;
            if(++i>31u) return 0;
        }
        cw^=1u<<i;
        q=2;
    }
    if(ones(cw)&1u){
        if(s) return 0;
        cw^=1u;
        q=2;
    }
    *pcw=cw;
    return q;
}

/* numeric pages: 4 bits per character */
static const char NUMERIC[16]={'0','1','2','3','4','5','6','7','8','9','*','U',' ','-',')','('};

/* a character of the page being read */
static void addc(view_t *v,unsigned ch){
    if(v->len<MSG_MAX) v->text[v->len++]=(char)ch;
}

/* The 20 message bits of cw into a view, nb bits a character (4: numeric),
 * least significant bit first, running across the fields. bad: the codeword
 * was past help, the characters its bits held are marked (GAP), so what
 * follows stays in place. */
static void feed(view_t *v,uint32_t cw,unsigned nb,bool bad){
    for(unsigned i=30;i>10u;i--){
        v->acc|=(uint8_t)(((cw>>i)&1u)<<v->na);
        if(++v->na==nb){
            unsigned ch=v->acc;
            if(nb==4u) ch=(uint8_t)NUMERIC[ch];
            if(v->taint || bad) ch=GAP;
            else if(ch-32u>=95u){                  /* a control character: dropped */
                if(ch && v->ctrl<255u) v->ctrl++;  /* NUL: the padding */
                ch=0;
            }
            if(ch) addc(v,ch);
            v->taint=0;
            v->acc=v->na=0;
        }
    }
    if(bad) v->taint=v->na!=0u;   /* the character left half read lost bits too */
}

/* the message bits into the page's views: function 0's 7-bit view too */
static void feedAll(msg_t *m,uint32_t cw,bool bad){
    bool num=m->func==FUNC_NUMERIC;
    feed(&m->v[0],cw,num?4u:7u,bad);
    if(num) feed(&m->v[1],cw,7u,bad);
}

/* ---- the modem ---- */
__attribute__((noinline))
static void bkw(uint8_t reg,uint16_t v){ g.A->bk_write(reg,v); }

/* the first n writes of SEQ; the modem is off: no frame */
__attribute__((noinline))
static void bkSeq(unsigned n){
    for(unsigned i=0;i<n;i++) bkw(SEQ[i][0],SEQ[i][1]);
    g.st=0;
}
#define modemOff()  bkSeq(SEQ_OFF)

/* set up and listening for a sync. Turning the modem off and on is what ends
 * a frame: RX off and on alone does not (Ferrite's bench). REG_58 last, as
 * 1.0 at 1200 bauds (Ferrite writes it first): FSK RX, bandwidth 100 (2.4K) /
 * 000 (1.2K: 1200, and 512 untested), gain 0, modem on. */
static void arm(void){
    SEQ[SEQ_RATE][1]=R72[g.rate];
    SEQ[SEQ_RATE+1u][1]=g.wide?0x7E2Cu:g.r43;
    SEQ[SEQ_RATE+2u][1]=g.rate?0x00C1u:0x00C9u;
    bkSeq(SEQ_N);
    g.tArm=ms();
}

/* the rate of mode, the word period at that rate, not calibrated (at
 * launch, key 5) */
static void setRate(void){
    g.rate=g.mode&3u;
    g.w=g.w0=W2400*MUL[g.rate]>>8;
    g.cal=0;
}

/* the word period corrected by e cycles, unless that leaves the 3 % */
static void trim(int32_t e){
    uint32_t w=g.w+(uint32_t)e, w0=g.w0;
    if(w-(w0-w0/32u)<=w0/16u){ g.w=w; g.cal=1; }
}

/* The transmission is over (or the frame): its page, and listen
 * again. Until the period was trimmed once (no almost-full interrupt came
 * yet), a frame over before its end is left on to its done, nothing more
 * read: its sync-to-done time trims it. Deaf meanwhile, once. */
static void frameEnd(void){
    if(!(g.st&ST_WAIT)) closePage(g.m);
    g.redraw|=REDRAW_ON;
    if(!g.cal && !(g.st&ST_WAIT) && g.words<FRAME_WORDS){ g.st|=ST_WAIT; return; }
    arm();
}

/* FIFO words i, i+1 as a codeword: each word's bytes swapped back */
static uint32_t fifoWord(unsigned i){
    uint32_t c=((uint32_t)g.fifo[i]<<16)|g.fifo[i+1u];
    return ((c>>8)&0x00FF00FFu)|((c<<8)&0xFF00FF00u);
}

/* the sync codeword at FIFO word i: 1 as sent, 2 inverted, 0 not there */
static unsigned syncAt(unsigned i){
    unsigned e=ones(fifoWord(i)^SYNC);   /* inverted: 32 - e wrong bits */
    if(e<=NEXT_ERR) return 1;
    return e>=32u-NEXT_ERR?2u:0u;
}

/* ---- the codeword at FIFO word k of a batch, at position k/2 (0-15): an
 * address opens a page, the message words that follow fill it (7-bit
 * characters, or 4-bit ones for a numeric page, least significant bit first,
 * running across the 20-bit fields), an idle word or another address closes
 * it. The all-0 and all-1 words (what a modem reads on a steady level, and
 * what some networks fill with) and a repeat of the codeword 4 back (8 FIFO
 * words, the FIFO's size: an over-read FIFO gives its old words again) that
 * is not an idle word (2 wrong bits at most) are counted apart, and close the
 * page as an idle word. ---- */
static void codeword(unsigned k){
    msg_t *m=g.m;
    uint32_t raw=fifoWord(k), cw=raw^(g.inv?0xFFFFFFFFu:0u);
    if(cw+1u<2u || (k>=8u && raw==fifoWord(k-8u) && ones(cw^IDLE)>2u)){
        g.n.stale++;
        closePage(m);
        return;
    }
    unsigned good=fix(&cw);
    if(!good){
        g.n.bad++;
        /* A bad word inside a page: most likely one of its message words, its
         * characters marked. Three in a row: the page is over. */
        if(!m->has) return;
        if(++m->badrun>=BAD_RUN){ closePage(m); return; }
        feedAll(m,cw,true);
        return;
    }
    if(good==2u) g.n.fix++; else g.n.ok++;
    if(cw==IDLE){ closePage(m); return; }
    if(cw>>31){
        if(!m->has) return;
        m->badrun=0;
        feedAll(m,cw,false);
        return;
    }
    closePage(m);
    memset(m,0,sizeof *m);
    /* the 3 low bits of the address are the frame the word came in */
    m->ric=(((cw>>13)&0x3FFFFu)<<3)|(k>>2);
    m->func=(uint8_t)((cw>>11)&3u);
    m->has=1;
}

/* ---- the USB debug build (USB_DUMP): every batch's 35 FIFO words as read,
 * behind a 4-byte header (A5 5A, the polarity, 1 in a frame's first batch),
 * to the USB-C port while a host has it open (test/usb_dump.py decodes them);
 * nothing without one. About 2 ms a batch, within the FIFO's 3.5 words of
 * slack. The normal build has no serial call at all. ---- */
#ifdef USB_DUMP
static void dump(void){
    const app_api_t *A=g.A;
    if(!(A->serial_ctl(APP_SERIAL_USB,0)&APP_SERIAL_HOST)) return;
    const uint8_t h[4]={0xA5,0x5A,g.inv,g.first};
    A->serial_write(APP_SERIAL_USB,h,4);
    A->serial_write(APP_SERIAL_USB,g.fifo,(BATCH_FIFO+1u)*2u);
}
#else
#define dump()
#endif

/* ---- a batch is in: 16 codewords, the next batch's sync codeword, and the
 * next batch's first word (read for the slip check, kept). That sync tells
 * the polarity (the modem syncs on either); without it the transmission is
 * over, and the idle words of the batch tell the polarity. ---- */
static void batch(void){
    unsigned p=syncAt(32u);
    bool more=p!=0u;
    if(more) g.inv=(uint8_t)(p-1u);
    else {
        /* the next sync one or two words early (words lost to a full FIFO) or
         * one late (a word read too many): a slip, the end of the frame too */
        if(syncAt(30u) || syncAt(31u) || (g.nw>BATCH_FIFO && syncAt(33u))) g.n.slip++;
        int vote=0;
        for(unsigned k=0;k<32u;k+=2u){
            unsigned e=ones(fifoWord(k)^IDLE);
            if(e<=2u) vote--;
            if(e>=30u) vote++;
        }
        if(vote) g.inv=(uint8_t)(vote>0);
    }
    dump();
    for(unsigned k=0;k<32u;k+=2u) codeword(k);
    g.first=0;
    if(g.words>=FRAME_WORDS){ g.n.trunc+=more; more=false; }   /* the frame's last batch */
    if(!more){ frameEnd(); return; }
    g.fifo[0]=g.fifo[BATCH_FIFO];
    g.nw=1;
}

/* A FIFO word into the batch, when it is due (service). The first 8 words
 * of a frame (4 codewords) decide whether the sync was a real one. */
static void readWord(void){
    g.words++;
    g.fifo[g.nw++]=g.A->bk_read(REG_5F);
    g.afArm=1;
    if(g.since<255u) g.since++;
    if(g.first && g.nw==8u){
        /* the frame's first four codewords all past help: a false sync */
        bool any=false;
        for(unsigned k=0;k<8u;k+=2u) any|=!syndrome(fifoWord(k));
        if(!any){ arm(); return; }
    }
    if(g.nw==BATCH_FIFO+1u || g.words==FRAME_WORDS) batch();
}

/* The modem's interrupts, then the words due. A sync starts a frame: its 4th
 * word is in the FIFO 4 words later, the first read half a word after that.
 * An almost-full interrupt means the 4th unread word just came, unless a word
 * was read since the last look (then the 4th may be an older one): the next
 * word is due half a word later, and the time since the last deadline trims
 * the period (one word apart only; a far one is a late look, not the clock).
 * The first after a read only: a chip that raises it again while the FIFO
 * stays almost full does not hold the deadline back. Done: the whole frame is
 * in, read what is left (8 at most), and its duration trims the period. A
 * frame left on to its done (frameEnd) reads nothing. */
__attribute__((noinline))
static void service(void){
    const app_api_t *A=g.A;
    uint32_t now=A->cycles_48mhz();
    for(unsigned k=0;k<8u && (A->bk_read(REG_0C)&1u);k++){
        bkw(REG_02,0);
        unsigned f=A->bk_read(REG_02);
        if(f&IRQ_SYNC){
            closePage(g.m);                /* a frame inside a frame: a new one */
            g.st|=ST_FRAME;
            g.first=g.afArm=1;
            g.nw=0; g.words=0; g.since=0;
            g.t0=now;
            g.next=now+4u*g.w+(g.w>>1);
            g.tMs=ms();
            g.rssi=A->rssi_dbm();
            g.n.sync++;
        }
        if((f&IRQ_AF) && g.st && g.afArm && !g.nRead){
            int32_t e=(int32_t)(now+(g.w>>1)-g.next);
            if(g.since==1u && (uint32_t)(e+(int32_t)(g.w>>3))<(g.w>>2)) trim(e>>4);
            g.next=now+(g.w>>1);
            g.afArm=0; g.since=0;
        }
        if((f&IRQ_DONE) && g.st){
            int32_t e=(int32_t)(now-g.t0-FRAME_WORDS*g.w);
            if((uint32_t)e+(g.w0<<5)<(g.w0<<6)) trim(e>>10);   /* / 1024 for / 1020 */
            for(unsigned n=0;n<8u && g.st==ST_FRAME;n++) readWord();
            if(g.st) frameEnd();
        }
    }
    if((g.st&ST_WAIT) && ms()-g.tMs>=(g.w0*3u>>7)) frameEnd();   /* no done */
    unsigned n=0;
    for(;n<8u && g.st==ST_FRAME && app_cycles_reached(now,g.next);n++){
        readWord();
        g.next+=g.w;
    }
    g.nRead=(uint8_t)n;
}

/* ---- display ---- */
/* str, up to o, in a capsule on line 0 that ends at column end: its text from
 * end - 4n (n characters); where it starts */
__attribute__((noinline))
static unsigned caps(char *o,unsigned end){
    *o='\0';
    unsigned x=end-4u*(unsigned)(o-str);
    g.A->print_inverse(str,(uint8_t)x,0,false,true,(uint8_t)end);
    return x;
}

__attribute__((noinline))
static void draw(void){
    const app_api_t *A=g.A;
    /* The UI texts live in the assets: one read into this word-aligned stack
     * block, so each text costs a 2-byte sp-relative add instead of a literal
     * and its pool word (gen_assets.py keeps every offset aligned). */
    char s[UI_SIZE] __attribute__((aligned(4)));
    char *o;
    /* The page shown, from the record log: the pages in RAM (its queue, the
     * newest), then those in flash. fresh: it came since this power-on, its
     * age can be told. The log may have dropped the page shown (a sector
     * erased): the newest then. */
    page_t buf;
    const page_t *p=&buf;                /* read only when there is a page */
    unsigned total=(unsigned)lg(APP_LOG_COUNT,0,0);
    if(g.cur>=total) g.cur=0;
    g.total=(uint16_t)total;
    unsigned fresh=lg(APP_LOG_READ,g.cur,&buf)>=APP_LOG_THIS_BOOT;
    unsigned lim=0;
    A->asset_read(0,s,UI_SIZE);
    A->display_clear();
    A->status_clear();
    A->print_inverse(s+T_TITLE+((g.help?KEYS_TITLE:g.mode)<<3),2,0,true,true,
                     (uint8_t)(2u+T_TITLE_CHARS*4u));   /* "DP1200", the help's "KEYS" */
    A->draw_battery();
    if(g.help){
        /* MENU: a key and its value on each of lines 0-4, the value one of 4
         * picked by the setting's byte (held at 3: ASTRID's modes, the
         * compact view), read a row at a time; then the other keys */
        for(unsigned r=0;r<HELP_ROWS;r++){
            unsigned v=((const uint8_t *)&g)[HELP_OF[r]];
            if(v>3u) v=3u;
            A->asset_read((uint16_t)(HELP+(r*4u+v)*HELP_STRIDE),str,HELP_STRIDE);
            A->print_normal(str,0,0,(uint8_t)r);
        }
        A->print_tiny(s+T_HKEYS,0,42,false,true);
        A->print_normal(s+T_HBACK,0,0,6);
        return;
    }
    if(g.tones) A->asset_read(BMP_TONE,A->status_line+TONE_X,BMP_TONE_LEN);   /* key 4 on */

    if(total){
        /* the address in bold on line 0, and at its right two capsules as in
         * APRS RX: once several pages are kept, "2/10" at the edge (the page
         * shown / the pages kept, 1 = newest), left of it the pages received.
         * A capsule of n characters starts its text at end - 4n. */
        *puti(str,(int32_t)p->ric)='\0';
        A->print_bold(str,0,0,0);
        unsigned capsEnd=CAPS_END;
        if(total>1u){
            o=puti(str,g.cur+1); *o++='/';
            capsEnd=caps(puti(o,(int32_t)total),CAPS_END)-4u;   /* and a blank column */
        }
        caps(puti(str,g.nPage),capsEnd);

        /* the text, wrapped every 18 or 32 characters; row r of the text goes
         * to screen row r - top, shown when that is one of the rows the view
         * has (the compact view never scrolls: top = 0) */
        unsigned w=ROW_CHARS+g.cw, rows=0, nr=ROWS-g.dbg;   /* key 3: row 5 the counters' */
        for(unsigned i=0;i<p->len;i+=w,rows++){
            unsigned n=p->len-i, r=rows-g.top;       /* wraps above the screen */
            if(n>w) n=w;
            for(unsigned j=0;j<n;j++){        /* a character lost: '?' */
                char ch=p->text[i+j];
                str[j]=(uint8_t)ch==GAP?'?':ch;
            }
            str[n]='\0';
            if(g.cw){ if(r<4u) A->print_tiny(str,0,(uint8_t)(8u+r*6u),false,true); }
            else if(r<nr) A->print_normal(str,0,0,(uint8_t)(1u+r));
        }
        /* No text: "Tone Only" (an address alone) or "Text Lost" (characters
         * came, none was read) in the normal font, centred under the address
         * (no capsule around it: no room) */
        if(!p->len) A->print_normal(s+(p->text[0]?T_LOST:T_TONE),NOTEXT_X,0,2);
        if(!g.cw && rows>nr) lim=rows-nr;
    }
    else A->print_normal(s+T_HINT,0,127,2);   /* no page yet: "MENU: keys", centred */
    g.lim=(uint8_t)lim;
    /* Status bar from SPK_X (never the speaker icon: no key 1): an up mark
     * while rows or a newer page hide above, a down mark while rows or an
     * older page hide below: UP / DOWN has something to show. */
    unsigned t=0;
    if(g.top || g.cur) t+=2u;
    if(g.top<lim || g.cur+1u<total) t+=4u;
    A->asset_read((uint16_t)(BMP_TAIL+t*TAIL_W),A->status_line+SPK_X,TAIL_W);

    if(total && !g.dbg){
        /* bottom line: "-89dBm  f3  2400  2m15", the level of the page
         * shown (at its frame's sync), its function (0-3), its rate, the time
         * since it came in minutes and seconds ("135m07" past two hours; at
         * most 27 characters). A page of an earlier power-on (from the flash
         * log) has no age: its time counts from another start of the clock. */
        o=puti(str,p->rssi); o=put(o,s+T_DBM);
        *o++=(char)('0'+p->func);
        o=put(o,s+T_SEP);
        o=put(o,s+T_TITLE+2u+(p->alpha<<2&24u));   /* the rate: DAPNET's titles from
                                                      their 3rd character ("2400") */
        if(fresh){
            uint32_t age=ms()-p->t;
            o=put(o,s+T_SEP);
            o=puti(o,(int32_t)sub(&age,60000u)); *o++='m';
            o=put2(o,sub(&age,1000u));
        }
        tiny(o,49);
        return;
    }
    /* No page yet, or key 3: two tiny rows of counters.
     * "S12 ok4500 fx40 bad12": sync codewords (the false ones included),
     * codewords right, put right, past help; the values held */
    o=field(str,s+T_S,g.n.sync,999u);
    o=field(o,s+T_OK,g.n.ok,99999u);
    o=field(o,s+T_FX,g.n.fix,9999u);
    o=field(o,s+T_BAD,g.n.bad,9999u);
    tiny(o,43);

    /* "st0 sl0 tr0 ck+42": stale, slip, truncated, the word period's offset
     * in 0.01 % at every rate (32 cycles at 2400; + the MCU fast) */
    o=field(str,s+T_ST,g.n.stale,999u);
    o=field(o,s+T_SL,g.n.slip,99u);
    o=field(o,s+T_TR,g.n.trunc,99u);
    o=put(o,s+T_CK);
    int32_t ck=((int32_t)(g.w-g.w0)*INV[g.rate])>>20;
    if(ck>=0) *o++='+';
    tiny(puti(o,ck),49);
}

/* no frame for QUIET_MS: the flash may be written (an erase takes 35-300 ms) */
__attribute__((always_inline))
static inline bool quiet(void){
    return !g.st && ms()-g.tArm>=QUIET_MS;
}

/* ---- input ---- */
__attribute__((noinline))
static void handleKeys(void){
    const app_api_t *A=g.A;
    uint8_t key=A->get_key();
    if(key==APP_KEY_INVALID||key==g.prevKey){ g.prevKey=key; return; }
    g.prevKey=key;
    g.redraw|=REDRAW_ON;
    int d=-A->nav_dir(key);
    if(key==APP_KEY_MENU) g.help^=1u;      /* the keys and their values */
    else if(key==APP_KEY_EXIT){ g.running=g.help; g.help=0; }   /* in the help: closes it */
    else if(key==APP_KEY_4) g.tones^=1u;   /* keep the pages without text (saved) */
    else if(key==APP_KEY_STAR){ g.cw^=CW_COMPACT; g.top=0; }   /* the view */
    else if(key==APP_KEY_5){
        /* the next rate. Not while a frame is read; one left on to its
         * done (wait) has its page already, it is dropped. The period starts
         * again uncalibrated (no ratio kept: no room) */
        if(g.st==ST_FRAME) return;
        g.mode=(uint8_t)(g.rate+1u>=RATES?g.mode&ASTRID:g.mode+1u);
        setRate();
        arm();
    }
    else if(key==APP_KEY_6) g.mode^=ASTRID;   /* the dialect: from the next page on */
    else if(key==APP_KEY_7){
        g.wide^=1u;                        /* REG_43 7E2C / as the VFO left it */
        closePage(g.m);                    /* set up again: the frame being read ends */
        arm();
    }
    else if(g.help) return;                /* UP/DOWN, 2, 3: not in the help */
    else if(d){
        /* UP/DOWN: the text a row up / down while it overflows; at an end: the
         * newer (UP) or older (DOWN) page, from its first row. UV-K1: RIGHT /
         * LEFT (nav_dir). */
        unsigned top=(unsigned)(g.top+d);  /* wraps past the first row */
        if(top<=g.lim) g.top=(uint8_t)top;
        else if((unsigned)(g.cur+d)<g.total){ g.cur=(uint16_t)(g.cur+d); g.top=0; }
    }
    else if(key==APP_KEY_2){
        /* the pages in flash too: two erases, 0.1 s (0.6 s at worst), so only
         * between transmissions */
        if(!quiet()) return;
        g.cur=0; g.nPage=0; g.top=0;
        lg(APP_LOG_CLEAR,0,0);
        memset(&g.n,0,sizeof g.n);
    }
    else if(key==APP_KEY_3){ g.dbg^=1u; g.top=0; }   /* the page's line / the counters (a row less) */
    A->cfg_save(&g.mode,6);       /* staged after each key: kept across a switch-off */
}

/* ---- keys every 50 ms; while words are read nothing else (a redraw takes
 * 11-15 ms, two FIFO words): the screen, the battery, the flash and the idle
 * FIFO clear wait for the frame's end. The record log (rec_log): the pages in
 * RAM are its queue; FLUSH writes them to the app's log sectors (about 1.5 ms
 * a page, 35-300 ms more when a sector must be erased first), once no frame
 * has run for QUIET_MS: a preamble lasts 240 ms. ---- */
static void house(void){
    const app_api_t *A=g.A;
    handleKeys();
    A->backlight_update();     /* normal BLTime timeout; keys re-arm it in get_key() */
    if(!g.running || g.st==ST_FRAME) return;
    if(quiet()) lg(APP_LOG_FLUSH,0,0);
    /* Between frames the FIFO is emptied with RX left on (Ferrite's
     * pager_clear), but not under a sync just raised: its first words would
     * go. Once a second: should the clear restart the chip's preamble search
     * (16 bytes, 53 ms), it costs a sync now and then, not every one. */
    if(++g.clr>=CLEAR_SLOTS && !g.st && !(A->bk_read(REG_0C)&1u)){
        g.clr=0;
        bkw(REG_59,CTRL|CTRL_CLR|CTRL_RX);
        bkw(REG_59,CTRL|CTRL_RX);
    }
    if(g.redraw&REDRAW_FRAME) A->backlight_on();   /* wake on a new page */
    if(++g.refresh>=REFRESH_SLOTS) g.redraw|=REDRAW_ON;
    if(!g.redraw) return;
    g.redraw=0;
    g.refresh=0;
    A->battery_sample();
    draw();
    A->blit_status();
    A->blit_full();
}

/* ---- the entry: the big buffers on the stack (the app area holds code and
 * .bss in 4 KiB), the settings and the log opened, FM and the RX chain set,
 * then service() as often as it can run, house() every 50 ms ---- */
__attribute__((section(".text.entry"),used))
void app_main(const app_api_t *api){
    page_t pages[HISTORY];      /* on the stack: the 4 KiB app area also holds .bss */
    page_t *history[HISTORY];
    for(unsigned k=0;k<HISTORY;k++) history[k]=&pages[k];
    msg_t m;
    uint16_t fifo[BATCH_FIFO+1u];
    char text[34];
    m.has=0;
    g.A=api;
    g.text=text;
    g.history=history;
    g.m=&m;
    g.fifo=fifo;
    /* The app loader zeroes g; the first idle key scan records APP_KEY_INVALID. */

    api->backlight_on();
    api->cfg_load(&g.mode,6);    /* keys 6, 5 and 7, the view, tone-only pages;
                                    erased flash (0xFF) or junk: DAPNET, 1200,
                                    REG_43 7E2C, normal view, tone-only pages
                                    dropped */
    if((g.mode|ASTRID)>ASTRID+2u) g.mode=1u;   /* a rate past 512 or junk: DAPNET 1200 */
    setRate();
    g.wide=(uint8_t)(g.wide!=0u);
    if(g.cw!=CW_COMPACT) g.cw=0;
    g.tones=(uint8_t)(g.tones==1u);
    /* The record log, the pages in RAM as its queue: it keeps them in the
     * app's log sectors as well (without them, NO_AREA: RAM only). */
    const app_log_queue_t q={(void *const *)history,&g.count};
    lg(APP_LOG_OPEN,sizeof(page_t)|APP_LOG_LEN_AT(offsetof(page_t,len)),(void *)&q);
    /* FM whatever the VFO's modulation (AM: its demodulator, filters, AFC
     * off and AGC table; USB: REG_3D 0). RADIO_SetModulation only, the VFO
     * is not changed: the loader's RADIO_SetupRegisters puts it back on
     * exit. REG_43 read after it: on an AM VFO, the AM filter (key 7). */
    api->radio_ctl(APP_RADIO_MODULATION,0,0);   /* MODULATION_FM */
    g.r43=api->bk_read(REG_43);
    api->set_af(APP_AF_FM);      /* as 1.0 at 1200 bauds */
    /* The RX chain re-cycled before the modem, as stock does before its FSK
     * (BK4819_RX_TurnOn): LDOs and DSP on, then RX link, DSP and PLL/VCO. */
    bkw(0x37,0x9F1F); bkw(0x30,0); bkw(0x30,0xBFF1);
    api->delay_ms(50);

    g.running=true;
    arm();
    g.redraw=REDRAW_ON;
    uint32_t tHouse=ms(), tLed=tHouse;
    while(g.running){
        service();
        uint32_t now=ms();
        /* green LED: on while words are read, two blinks for a new page (a
         * step every 100 ms, ending off) */
        if(now-tLed>=LED_MS){
            tLed=now;
            if(g.led) g.led--;
            api->led(g.st==ST_FRAME || (g.led&1u));
        }
        if(now-tHouse<HOUSE_MS) continue;
        tHouse=now;
        house();
    }
    closePage(&m);
    modemOff();
    bkw(REG_70,0);                         /* tone 2 off */
    bkw(REG_43,g.r43);
    api->set_af(APP_AF_MUTE);
    api->led(false);             /* not left on in the middle of a blink */
    lg(APP_LOG_FLUSH,0,0);       /* the pages still in RAM, to the flash */
}
