#ifndef HOST_H
#define HOST_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#define __disable_irq()
#define __enable_irq()
#define __NOP()
typedef struct { uint32_t BRR, DR; } usart_t; extern usart_t U3; 
#define USART3 (&U3)
#define DMA1 0
#define GPIOB 0
#define LL_DMA_CHANNEL_3 3
#define LL_DMA_CHANNEL_6 6
#define E(n) enum { n = 1 }
enum { LL_GPIO_PIN_10=1,LL_GPIO_PIN_11=2,LL_GPIO_MODE_ALTERNATE,LL_GPIO_MODE_INPUT,LL_GPIO_AF4_USART3,LL_GPIO_SPEED_FREQ_HIGH,LL_GPIO_OUTPUT_PUSHPULL,LL_GPIO_PULL_UP,
 LL_DMA_DIRECTION_PERIPH_TO_MEMORY,LL_DMA_DIRECTION_MEMORY_TO_PERIPH,LL_DMA_MODE_CIRCULAR,LL_DMA_PERIPH_NOINCREMENT,LL_DMA_MEMORY_INCREMENT,LL_DMA_PDATAALIGN_BYTE,LL_DMA_MDATAALIGN_BYTE,LL_DMA_PRIORITY_MEDIUM,
 LL_USART_DIRECTION_TX_RX,LL_SYSCFG_DMA_MAP_USART3_RD,LL_SYSCFG_DMA_MAP_USART3_WR,LL_APB1_GRP1_PERIPH_USART3,LL_AHB1_GRP1_PERIPH_DMA1,LL_APB1_GRP2_PERIPH_SYSCFG };
typedef struct { uint32_t Pin,Mode,Alternate,Speed,OutputType,Pull; } LL_GPIO_InitTypeDef;
typedef struct { uint32_t Direction,Mode,PeriphOrM2MSrcAddress,PeriphOrM2MSrcIncMode,PeriphOrM2MSrcDataSize; uint32_t MemoryOrM2MDstAddress; uint32_t MemoryOrM2MDstIncMode,MemoryOrM2MDstDataSize,NbData,Priority; } LL_DMA_InitTypeDef;
typedef struct { uint32_t BaudRate,TransferDirection; } LL_USART_InitTypeDef;
#define LL_GPIO_StructInit(x) memset(x,0,sizeof(*(x)))
#define LL_DMA_StructInit(x) memset(x,0,sizeof(*(x)))
#define LL_USART_StructInit(x) memset(x,0,sizeof(*(x)))
#define LL_GPIO_Init(a,b)
#define LL_APB1_GRP1_EnableClock(a)
#define LL_AHB1_GRP1_EnableClock(a)
#define LL_APB1_GRP2_EnableClock(a)
#define LL_APB1_GRP1_ForceReset(a)
#define LL_APB1_GRP1_ReleaseReset(a)
#define LL_SYSCFG_SetDMARemap(a,b,c)
#define LL_USART_DMA_GetRegAddr(a) 0
#define LL_USART_EnableDMAReq_RX(a)
#define LL_USART_EnableDMAReq_TX(a)
#define LL_USART_Enable(a)
#define LL_USART_Disable(a)
#define LL_USART_IsActiveFlag_TXE(a) 1
void uart_tx(uint8_t b);
#define LL_USART_TransmitData8(a,b) uart_tx(b)
void LL_DMA_Init(int d,int ch,LL_DMA_InitTypeDef*p); void LL_DMA_DisableChannel(int d,int ch); void LL_DMA_EnableChannel(int d,int ch);
void dma_mem(int ch,void*p); void dma_len(int ch,uint32_t n);
#define LL_DMA_SetMemoryAddress(d,ch,a) dma_mem(ch,(void*)(uintptr_t)(g_lastptr))
extern void *g_lastptr;
#define LL_DMA_SetDataLength(d,ch,n) dma_len(ch,n)
uint32_t LL_DMA_GetDataLength(int d,int ch); bool LL_DMA_IsEnabledChannel(int d,int ch);
static inline void LL_USART_Init(void*u,LL_USART_InitTypeDef*p){U3.BRR=48000000u/p->BaudRate;}
void K10_BlePower(bool on);
extern uint8_t gSetting_k10_ble; extern bool gUpdateStatus;
extern int8_t dBmCorrTable[7]; typedef struct { uint32_t Frequency; } FREQ_t; typedef struct { FREQ_t *pRX; uint8_t Modulation, Band; } VFO_Info_t; extern VFO_Info_t *gRxVfo;
uint32_t SCHEDULER_GetTick10ms(void); int16_t BK4819_GetRSSI_dBm(void); bool K10_AF_IsOn(void);
uint8_t *PY25Q16_OverlayBuffer(void); void PY25Q16_InvalidateCache(void);
#endif
