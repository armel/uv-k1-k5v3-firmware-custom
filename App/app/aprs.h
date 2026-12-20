/* Compact resident APRS service: RX, and beacon/ACK scheduling.
 *
 * Software Bell 202 AFSK 1200 bauds / AX.25 UI-frame receiver, ported from the
 * overlay app App/apps/aprsrx/aprsrx_app.c (Armel F4HWN) into resident firmware
 * and driven in the BACKGROUND: a TIM14 interrupt samples the BK4829 RX audio
 * (PA4) at 9.6 kHz into a ring buffer, and APRS_BgPoll() runs the integer
 * demodulator from the main loop. Decode keeps running on the current VFO /
 * channel while the radio is used normally. Set the channel to the APRS
 * frequency in FM (e.g. 144.800 MHz) first.
 *
 * Every frame goes to the APRS log, two sectors of the external flash. The
 * APRS RX overlay app shows that log and keeps this demodulator running while
 * it is open, through the aprs_ctl service (API levels 5 and 6, APP_APRS_*).
 * With overlay apps enabled, the service also detects direct messages and can
 * auto-ACK them or continue APRS's saved beacon interval in the background.
 */
#ifndef APP_APRS_H
#define APP_APRS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef ENABLE_FEAT_F4HWN_APRS

extern bool gAprsRxActive;     /* true while background RX is armed */
extern bool gAprsAutoListen;   /* saved setting (menu AprsRx): listen from power-on */

void APRS_Init(void);              /* load the saved options and the log, once at boot */
void APRS_SetAutoListen(bool on);  /* menu: save the setting and apply it now */
bool APRS_GetAutoAck(void);        /* menu: acknowledge numbered direct messages */
void APRS_SetAutoAck(bool on);
bool APRS_GetBackgroundBeacon(void); /* menu: use APRS's saved interval when closed */
void APRS_SetBackgroundBeacon(bool on);
void APRS_LoadSetting(void);       /* the active config bank's options, applied now */
void APRS_RxStart(void);     /* arm background Bell 202 RX on the current VFO */
void APRS_RxStop(void);      /* disarm, give PA4/ADC/DAC back to the firmware */
void APRS_Suspend(void);     /* an overlay app runs: stop sampling */
void APRS_Resume(bool rearm_beacon); /* app returned; true only for visible APRS */
void APRS_BgPoll(void);      /* drain the sample ring + demod; call from main loop */
bool APRS_IsBusy(void);      /* a plausible preamble/frame is being decoded */
bool APRS_AdcYield(void);    /* mask the sampler + free ADC ch8 for a battery read */
void APRS_AdcResume(void);   /* re-arm ch4 sampling after a battery read */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
void APRS_AppSlotsChanged(void); /* invalidate the cached APRS app slot */
int32_t APRS_Ctl(uint8_t op, uint32_t arg, void *out);   /* the aprs_ctl service */
uint8_t APRS_Unread(void);   /* frames logged since APRS RX last polled and still in
                                the log, 99 at most; 0 without APRS RX installed
                                (status bar) */
uint8_t APRS_MessageUnread(void); /* direct messages for us since APRS RX was opened */
void ACTION_Aprs(void);      /* side-key action wrapper, defined in action.c */
#endif

#else

static inline void APRS_BgPoll(void) {}   /* no-op when the feature is disabled */

#endif

#endif
