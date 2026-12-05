/* Real driver/k10_ble.c + app/k10_stream.c against a model of our module
 * firmware and of the phone. 100 us steps. */
#include "host.h"
void *g_lastptr;
/* 64 bit host: catch the pointers before they are cut to 32 bit */
#define memcpy_ memcpy
#include "app/k10_stream.h"
#include "driver/k10_ble.h"
#undef LL_DMA_SetMemoryAddress
#define LL_DMA_SetMemoryAddress(d,ch,a) dma_mem(ch, (ch)==3 ? (void*)txptr(a) : (void*)sRaw)
static uint8_t *base32; static uint8_t *txptr(uint32_t a);
#include "../../App/driver/k10_ble.c"
#include "../../App/app/k10_stream.c"
static uint8_t cache[4096]; static int cacheInv;
static uint8_t *txptr(uint32_t a){ uint8_t *c[]={cache,sCtl,sSmall}; size_t n[]={4096,sizeof sCtl,sizeof sSmall}; for(int i=0;i<3;i++){uint32_t d=a-(uint32_t)(uintptr_t)c[i]; if(d<n[i])return c[i]+d;} abort(); }
usart_t U3; uint8_t gSetting_k10_ble=1; bool gUpdateStatus, gWakeUp; int8_t dBmCorrTable[7]; static FREQ_t fr={14564000}; static VFO_Info_t vfo={&fr,0,0}; VFO_Info_t *gRxVfo=&vfo;
static uint32_t tick; uint32_t SCHEDULER_GetTick10ms(void){return tick;} int16_t BK4819_GetRSSI_dBm(void){return -87;} static bool af; bool K10_AF_IsOn(void){return af;}
uint8_t *PY25Q16_OverlayBuffer(void){return cache;} void PY25Q16_InvalidateCache(void){cacheInv++;}
/* DMA */
static struct { uint8_t *p; uint32_t n,left; bool on; } D[8];
void LL_DMA_Init(int d,int ch,LL_DMA_InitTypeDef*i){ if(ch==6){D[6].p=BLE_DMA_Buffer;D[6].n=D[6].left=i->NbData;} }
void LL_DMA_DisableChannel(int d,int ch){D[ch].on=false;} void LL_DMA_EnableChannel(int d,int ch){D[ch].on=true;}
void dma_mem(int ch,void*p){D[ch].p=p;} void dma_len(int ch,uint32_t n){D[ch].n=D[ch].left=n;}
uint32_t LL_DMA_GetDataLength(int d,int ch){return D[ch].left;} bool LL_DMA_IsEnabledChannel(int d,int ch){return D[ch].on;}
/* wires */
static uint8_t toM[70000], toR[70000]; static uint32_t mH,mT,rH,rT; static double P_err;
static void mput(uint8_t b){ if(rand()<P_err*RAND_MAX)b^=8; toM[mH++%70000]=b; } void uart_tx(uint8_t b){mput(b);}
/* ---- module ---- */
static bool mSw; static bool mOn,mFast,mStock,linked,sub; static int mBoot=-1,mIdle,mBeat; static uint8_t mb[600]; static int mn; static uint8_t mSeq,mBlocked; static int mBad,mDrop; static char mName[32];
static uint8_t air[16][182]; static int airn[16],nair,airBlock; static double evT; static long gotFrames;
static void rput(const void*p,int n){const uint8_t*b=p;while(n--){uint8_t x=*b++; if(rand()<P_err*RAND_MAX)x^=2; toR[rH++%70000]=x;}}
static uint16_t c8408(const uint8_t*p,int n){uint16_t c=0xFFFF;while(n--){c^=*p++;for(int i=0;i<8;i++)c=c&1?c>>1^0x8408:c>>1;}return ~c;}
static uint16_t cm(const uint8_t*p,int n){uint16_t c=0xFFFF;while(n--){c^=*p++;for(int i=0;i<8;i++)c=c&1?c>>1^0xA001:c>>1;}return c;}
static void ms(const uint8_t*p,int n){uint8_t h[4]={0xAB,0xCD,n,n>>8};uint16_t c=c8408(p,n);uint8_t t[4]={c,c>>8,0xDC,0xBA};rput(h,4);rput(p,n);rput(t,4);}
static void mf(uint8_t t,const uint8_t*p,int n){uint8_t b[260]={0xA5,t,0,n};memcpy(b+4,p,n);uint16_t c=cm(b+1,n+3);b[4+n]=c;b[5+n]=c>>8;rput(b,n+6);}
static void mst(void){uint8_t s[10]={mSeq,linked|sub<<1|mBlocked<<2,182,0,12,0,mDrop,0,mBad,0};mf(0x82,s,10);mBeat=0;}
void K10_BlePower(bool on){mOn=on;mFast=mSw=false;mn=0;nair=0;if(on){mBoot=170;}else{linked=sub=false;}}
/* phone side */
static uint8_t ph[8][300]; static long audio,agap,adup,abad; static int alast=-1; static double *pcm; static long npcm; static long firstNo=-1; static int proto,statmsg; static uint8_t lastproto[256]; static int lastn; static uint8_t pbuf[1024]; static int pbn; static int lastflags=-1;
static void phone(const uint8_t*p,int n){
  if(n==182&&p[0]>=0xC0){int c=(p[0]&0x3F)<<8|p[1]; if(alast>=0){int d=(c-alast)&0x3FFF; if(d==0)adup++; else if(d>1&&d<0x2000)agap+=d-1; else if(d>=0x2000)abad++;} if(firstNo<0)firstNo=c; alast=c; audio++;
    for(int i=0;i<60;i++){const uint8_t*q=p+2+i*3; int a=q[0]|(q[1]&15)<<8,b=q[1]>>4|q[2]<<4; if(npcm+2<12000000){pcm[npcm++]=a;pcm[npcm++]=b;}} return; }
  memcpy(pbuf+pbn,p,n);pbn+=n; for(int i=0;i+8<=pbn;){ if(pbuf[i]==0xAB&&pbuf[i+1]==0xCD){int l=pbuf[i+2]|pbuf[i+3]<<8; if(i+l+8>pbn)break; if(c8408(pbuf+i+4,l)==(pbuf[i+4+l]|pbuf[i+5+l]<<8)){int id=pbuf[i+4]|pbuf[i+5]<<8; if(id==0x7E2){statmsg++;lastflags=pbuf[i+8];}else{proto++;memcpy(lastproto,pbuf+i+4,l);lastn=l;} i+=l+8; memmove(pbuf,pbuf+i,pbn-i);pbn-=i;i=0;continue;}} i++; } }
static double P_ev; static void module100us(void){
  if(!mOn)return; if(mBoot>=0){static int k;if(++k>=10){k=0;if(mBoot--==0){uint8_t e[26]={0x20,3,0x16,0};memcpy(e+4,"1.00.12",7);ms(e,26);}}}
  static int f; if(++f>=20){f=0; if(mFast){ if(++mIdle>1500){mFast=false;mn=0;} if(++mBeat>=25)mst(); }}
  if(mSw&&rT==rH){mSw=false;mFast=true;mIdle=mBeat=0;mT=mH;mn=0;}
  while(mT!=mH){ if(mn<600)mb[mn++]=toM[mT++%70000]; else mT++; }
  if(!mFast){ if(linked){mn=0;return;}
    for(int i=0;i+8<=mn;){ if(mb[i]==0xAB&&mb[i+1]==0xCD){int l=mb[i+2]|mb[i+3]<<8; if(l>64){i++;continue;} if(i+l+8>mn)break; if(c8408(mb+i+4,l)==(mb[i+4+l]|mb[i+5+l]<<8)){uint8_t*q=mb+i+4;int id=q[0]|q[1]<<8; i+=l+8;
        if(id==0x321){strncpy(mName,(char*)q+4,20);uint8_t r[5]={0x22,3,1,0,0};ms(r,5);}
        if(id==0x330&&!mStock){uint8_t r[10]={0x31,3,6,0,0,1,0x90,1,182,2};ms(r,10);mSw=true;mSeq=0;mIdle=mBeat=0;mBlocked=0;mn=0;return;}
        memmove(mb,mb+i,mn-i);mn-=i;i=0;continue;}} i++; if(i>300){memmove(mb,mb+i,mn-i);mn-=i;i=0;} }
    return; }
  /* at most two frames may be under way: 400 B ring */
  if(mn>400){printf("模块缓冲溢出 %d\n",mn);exit(1);}
  int i=0; while(mn-i>=6){ if(mb[i]!=0xA5||mb[i+3]>182){i++;continue;} int l=mb[i+3]; if(mn-i<l+6)break; if(cm(mb+i+1,l+3)!=(mb[i+4+l]|mb[i+5+l]<<8)){mBad++;i++;continue;} mIdle=0;
    if(mb[i+1]==1){ if(mb[i+2]!=(uint8_t)(mSeq+1))mst(); else { if(l&&linked&&sub){ if(nair>=4){mBlocked=1;break;} memcpy(air[nair],mb+i+4,l);airn[nair++]=l;} else if(l)mDrop++; mBlocked=0;mSeq++;mst(); } }
    else if(mb[i+1]==2)mst(); i+=l+6; } memmove(mb,mb+i,mn-i);mn-=i; }
static void airEvent(void){ if(airBlock){airBlock--;return;} if(rand()<P_ev*RAND_MAX)return; int n=nair>2?2:nair; for(int i=0;i<n;i++)phone(air[i],airn[i]); memmove(air,air+n,sizeof(air[0])*(16-n));memmove(airn,airn+n,sizeof(int)*(16-n));nair-=n; }
static void phoneWrite(const uint8_t*p,int n){ if(mFast)mf(0x81,p,n); else rput(p,n); }
static void cmd(uint16_t id,const uint8_t*d,int n){uint8_t b[200]={id,id>>8,n,n>>8};memcpy(b+4,d,n);uint8_t h[4]={0xAB,0xCD,n+4,0};uint16_t c=c8408(b,n+4);uint8_t t[4]={c,c>>8,0xDC,0xBA},o[260];memcpy(o,h,4);memcpy(o+4,b,n+4);memcpy(o+8+n,t,4);phoneWrite(o,n+12);}
/* radio main loop: command parser model (app/uart.c) */
static uint8_t rr; static uint8_t rq[600]; static int rqn; static int cmds; static int stall; static bool clearRange;
static void mainloop10ms(void){ K10_BLE_Service10ms(); K10_STREAM_Service10ms(); if(!K10_BLE_IsEnabled())return; uint8_t w=K10_BLE_RxPos(); while(rr!=w&&rqn<600)rq[rqn++]=BLE_DMA_Buffer[rr++];
  for(int i=0;i+8<=rqn;){ if(rq[i]==0xAB&&rq[i+1]==0xCD){int l=rq[i+2]|rq[i+3]<<8; if(l>250){i++;continue;} if(i+l+8>rqn)break; if(c8408(rq+i+4,l)==(rq[i+4+l]|rq[i+5+l]<<8)){uint8_t*q=rq+i+4;int id=q[0]|q[1]<<8;
      if(id==0x7E0){cmds++;uint8_t r[12]={0xE1,7,8,0,K10_STREAM_Set(q[4]),120,12,0};K10_BLE_SendFrame(r,12);} if(id==0x51B){cmds++;uint8_t r[140];memset(r,0,140);r[0]=0x1C;r[1]=5;r[2]=136;for(int k=4;k<140;k++)r[k]=k;K10_BLE_SendFrame(r,140);}
      i+=l+8;memmove(rq,rq+i,rqn-i);rqn-=i;i=0;continue;}} i++; } if(rqn>500)rqn=0; }
/* audio */
static double tone=1200; static double adcT; static uint16_t ab[128]; static int abi; static double aph;
static long t100; static double uM,uR; static double uartBaudR(void){return 48000000.0/U3.BRR;}
static void step(void){ t100++;
  /* MCU DMA TX */
  if(D[3].on&&D[3].left){uM+=uartBaudR()/10/10000; while(uM>=1&&D[3].left){mput(D[3].p[D[3].n-D[3].left]);D[3].left--;uM-=1;}} else uM=0;
  /* module -> MCU */
  if(rT!=rH&&D[6].on){double b=mFast?500000:115200; if(mFast&&U3.BRR!=96){rT++;} uR+=b/10/10000; while(uR>=1&&rT!=rH){uR-=1; D[6].p[D[6].n-D[6].left]=toR[rT++%70000]; if(--D[6].left==0)D[6].left=D[6].n;}} else {uR=0; if(!D[6].on)rT=rH;}
  module100us(); if(linked){evT+=0.1; if(evT>=15){evT-=15;airEvent();}}
  if(af){adcT+=1.32013; while(adcT>=1){adcT-=1; aph+=2*M_PI*tone/13201.32; ab[abi++]=(uint16_t)(2048+1500*sin(aph)+0.5); if(abi==64)K10_STREAM_Block(ab,0); if(abi==128){abi=0;K10_STREAM_Block(ab,64);}}}
  if(t100%100==0){tick++;K10_BLE_Isr10ms(); if(stall)stall--; else mainloop10ms();} }
static void run(double ms){for(long n=(long)(ms*10);n>0;n--)step();}
static void squelch(bool o){ if(o&&!af){abi=0;adcT=0;K10_STREAM_Gap();} af=o; }
static int fails; 
#define CK(c,...) do{bool ok_=(c);printf("  %s ",ok_?"通过":"失败");printf(__VA_ARGS__);printf("\n");fails+=!ok_;}while(0)
static void areset(void){audio=agap=adup=abad=0;alast=-1;npcm=0;firstNo=-1;}
static double snr(long from,long n,double f){ double fs=8000.8,a=0,b=0,c=0,e=0,p=0; for(long i=0;i<n;i++){double x=pcm[from+i],w=2*M_PI*f*i/fs;a+=x*sin(w);b+=x*cos(w);c+=x;} a*=2.0/n;b*=2.0/n;c/=n; for(long i=0;i<n;i++){double w=2*M_PI*f*i/fs,y=a*sin(w)+b*cos(w);e+=pow(pcm[from+i]-c-y,2);p+=y*y;} return 10*log10(p/e); }
int main(void){ pcm=malloc(12000000*8+64); srand(4); base32=cache;
  printf("原厂模块\n"); mStock=true; run(900); CK(mOn&&!K10_BLE_Fast()&&!strcmp(mName,"UV-K10Pro-F4HWN"),"改名 %s,不进快速模式",mName);
  linked=sub=true;{uint8_t e[5]={0x23,3,1,0,1};ms(e,5);} run(50); CK(K10_BLE_Linked(),"连接状态"); CK(K10_STREAM_Set(true)==1,"推流请求答 1(模块不支持)");
  printf("自制模块\n"); gSetting_k10_ble=0; run(100); mStock=false; gSetting_k10_ble=1; for(int i=0;i<10;i++){run(100); if(getenv("D"))printf("%d ms on%d sAsk%d sw%d fast%d mFast%d linked%d BRR%u mn%d gRd%d pos%d len%d name %d\n",i*100,gOn,sAsk,sSwitch,sFast,mFast,gBleLinked,U3.BRR,mn,gRd,K10_BLE_RxPos(),gMfLen,gNameDue);} CK(K10_BLE_Fast()&&U3.BRR==96&&mFast,"进了快速模式"); run(5000); CK(mFast,"空闲 5 s 心跳不断");
  CK(K10_STREAM_Set(true)==2,"没手机时答 2"); linked=sub=true; run(100); CK(K10_BLE_Linked(),"连接状态");
  for(int i=0;i<20;i++){uint8_t z[8]={0};cmd(0x51B,z,8);run(60);} CK(proto==20&&lastn==140&&lastproto[139]==139,"写频读 20 次,答 %d 次,内容对",proto);
  uint8_t on=1,off=0; areset(); cmd(0x7E0,&on,1); run(100); CK(K10_STREAM_On()&&lastproto[0]==0xE1&&lastproto[4]==0,"手机开推流"); run(1000); CK(audio==0&&statmsg>=1&&lastflags==0,"静噪关着不发音频,状态 %d 条",statmsg);
  squelch(true); run(60000); CK(agap==0&&adup==0&&abad==0&&audio>3985,"60 s:%ld 帧 缺 %ld 重 %ld",audio,agap,adup); CK(lastflags==1,"状态里静噪开"); CK(firstNo>=70&&firstNo<=76,"开始的帧号 %ld(已过约 1.1 s)",firstNo);
  for(double f=400;f<=3000;f+=650){tone=f;areset();run(3000);double s=snr(2000,8000,f);CK(s>45,"%.0f Hz 重采样后信噪比 %.1f dB",f,s);} tone=1200;
  P_ev=0.08; areset(); run(60000); CK(agap==0&&adup==0,"空中 8%% 失败 60 s:缺 %ld 重 %ld",agap,adup);
  P_err=2e-5; areset(); run(60000); P_err=0; CK(agap==0&&adup==0&&abad==0,"串口误码:缺 %ld 重 %ld 坏帧 %d",agap,adup,mBad);
  areset(); airBlock=13; run(3000); CK(agap==0,"空中停 0.2 s:缺 %ld",agap); airBlock=40; run(3000); CK(agap>0&&agap<30&&sDropped==agap,"空中停 0.6 s:缺 %ld 帧,丢弃计数 %d,之后恢复",agap,sDropped); areset(); run(5000); CK(agap==0,"恢复后缺 %ld",agap);
  areset(); for(int i=0;i<200;i++){uint8_t z[8]={0};cmd(0x51B,z,8);run(100);} CK(proto==221&&agap==0,"推流时写频读 200 次,答 %d,音频缺 %ld",proto-21,agap);
  areset(); for(int i=0;i<10;i++){K10_STREAM_Pause();memset(cache,0xEE,4096);stall=5;run(60);memset(cache,0x55,4096);K10_STREAM_Resume();run(2000);} CK(agap>0&&abad==0&&adup==0&&agap<120,"写 flash 10 次(各 60 ms):共缺 %ld 帧,无坏帧",agap);{int b=0;for(long i=0;i<npcm;i++)if(pcm[i]<500||pcm[i]>3600)b++;CK(b==0,"没有混入 flash 数据(%d)",b);}
  areset(); stall=800; run(8000); CK(mFast&&agap==0,"主循环停 8 s(小程序、频谱):推流不断,缺 %ld",agap); run(200);
  squelch(false); run(3000); squelch(true); areset(); run(2000); CK(agap==0,"静噪关 3 s 再开"); long dt=(SCHEDULER_GetTick10ms()-sT0)*2/3; CK(labs((dt&0x3FFF)-alast)<14,"帧号跟着实际时间:%d 对 %ld",alast,dt&0x3FFF);
  linked=sub=false; run(200); CK(!K10_STREAM_On(),"手机断开自动停"); linked=sub=true; run(100);
  cmd(0x7E0,&on,1); run(500); mFast=false; mn=0; linked=sub=false; run(6000); CK(K10_BLE_Fast()&&mFast&&!K10_STREAM_On(),"模块自己退回后,重新上电并恢复快速模式");
  gSetting_k10_ble=0; run(700); gSetting_k10_ble=1; run(250); linked=sub=true; {uint8_t e[5]={0x23,3,1,0,1};ms(e,5);} run(3000); CK(!K10_BLE_Fast()&&!mFast&&K10_BLE_Linked()&&K10_STREAM_Set(true)==1,"手机抢先连上:留在慢速,推流答 1");
  linked=sub=false; {uint8_t e[5]={0x23,3,1,0,0};ms(e,5);} run(1000); CK(K10_BLE_Fast()&&mFast,"手机断开后再申请,进快速模式");
  printf(fails?"失败 %d 处\n":"全部通过\n",fails); return fails!=0; }
