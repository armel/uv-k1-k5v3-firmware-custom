/* Stateless AX.25 builder shared by visible and silent APRS transmissions. */
#include "aprs_app.h"
#include "aprs_assets.h"

#define LVL_DEF     66u
#define LVL_MIN     10u
#define LVL_MAX     127u
#define TW_MIN      (-4)
#define TW_MAX      8
#define LAT_DIGITS  6u
static bool profile_ok(const uint8_t *p)
{
    uint32_t magic;
    memcpy(&magic,p,sizeof magic);
    if(magic!=APRS_PROFILE_MAGIC || p[APRS_PROFILE_COMMENT_LEN]>APRS_COMMENT_MAX ||
       (p[APRS_PROFILE_ROUTE]>>4)>APRS_PATH_MAX || p[APRS_PROFILE_SYMBOL]>=SYM_COUNT ||
       (p[APRS_PROFILE_HEMI]>>APRS_OVERLAY_SHIFT)>APRS_OVERLAY_MAX) return false;
    return true;
}

static uint8_t header(const uint8_t *p)
{
    uint8_t *f=aprs.w->page.tx.frame;
    char call[APP_MY_CALL_MAX+1u];
    uint8_t n=0;
    aprs.A->my_call(call,sizeof call);       /* the radio's MyCall */
    while(call[n]) n++;
    if(!n || n>APRS_CALL_MAX){ aprs.tx_result=APRS_TX_RESULT_NO_CALL; return 0u; }
    for(uint8_t i=0;i<n;i++)
        if(!((call[i]>='A'&&call[i]<='Z')||(call[i]>='0'&&call[i]<='9'))){
            aprs.tx_result=APRS_TX_RESULT_NO_CALL; return 0u;
        }

    aprs.A->asset_read(AX25_DESTINATION,f,AX25_DESTINATION_LEN);
    for(uint8_t i=0;i<6u;i++) f[7u+i]=(uint8_t)((i<n?call[i]:' ')<<1);
    const uint8_t route=p[APRS_PROFILE_ROUTE], path=(uint8_t)(route>>4);
    f[13]=(uint8_t)(0x60u|((route&15u)<<1)|(path?0u:1u));
    uint8_t hops=path,at=0u;
    if(hops>=APRS_PATH_ARISS){
        at=(uint8_t)((hops-1u)*7u);
        hops=(uint8_t)(1u+(hops==APRS_PATH_WIDE1_1_WIDE2_2));
    }
    uint8_t k=(uint8_t)(14u+hops*7u);
    if(hops){
        aprs.A->asset_read((uint16_t)(AX25_PATHS+at),f+14u,(uint16_t)(k-14u));
        f[k-1u]|=1u;
    }
    f[k++]=0x03u; f[k++]=0xf0u;
    return k;
}

static void finish(uint8_t k)
{
    uint8_t *f=aprs.w->page.tx.frame;
    uint16_t crc=0xffffu;
    for(uint8_t i=0;i<k;i++){
        crc^=f[i];
        for(uint8_t bit=0;bit<8u;bit++)
            crc=(crc&1u)?(uint16_t)((crc>>1)^0x8408u):(uint16_t)(crc>>1);
    }
    crc^=0xffffu;
    f[k++]=(uint8_t)crc; f[k++]=(uint8_t)(crc>>8);
    aprs.tx_len=k;
}

static uint8_t subtract(uint32_t *value,uint32_t unit)
{
    uint8_t digit=0u;
    while(*value>=unit){ *value-=unit; digit++; }
    return digit;
}

static void coordinate(uint8_t *out,uint32_t cas,bool longitude)
{
    const uint32_t rounded=cas+30u;
    const uint32_t units=(uint32_t)aprs.A->uidivmod(rounded,60u);
    const uint64_t split=aprs.A->uidivmod(units,6000u);
    uint32_t degrees=(uint32_t)split,minutes=(uint32_t)(split>>32);
    if(longitude){
        *out++=subtract(&degrees,100u);
        *out++=subtract(&degrees,10u);
    }else *out++=subtract(&degrees,10u);
    *out++=(uint8_t)degrees;
    *out++=subtract(&minutes,1000u);
    *out++=subtract(&minutes,100u);
    *out++=subtract(&minutes,10u);
    *out=(uint8_t)minutes;
}

static uint8_t *put_coordinate(uint8_t *out,const uint8_t *digits,uint8_t count,char hemi)
{
    for(uint8_t i=0;i<count;i++){
        if(i==count-2u) *out++='.';
        *out++=(uint8_t)('0'+digits[i]);
    }
    *out++=(uint8_t)hemi;
    return out;
}

static void build_beacon(const uint8_t *p,uint8_t k)
{
    uint8_t *f=aprs.w->page.tx.frame,position[APRS_POS_DIGITS],hemi=p[APRS_PROFILE_HEMI];
    memcpy(position,p+APRS_PROFILE_POS,sizeof position);
    app_gps_position_t gps;
    if(aprs.A->gps_position && aprs.A->gps_position(&gps)){
        const uint32_t lat=gps.lat_cas<0?(uint32_t)-gps.lat_cas:(uint32_t)gps.lat_cas;
        const uint32_t lon=gps.lon_cas<0?(uint32_t)-gps.lon_cas:(uint32_t)gps.lon_cas;
        coordinate(position,lat,false);
        coordinate(position+LAT_DIGITS,lon,true);
        hemi=(uint8_t)((hemi&~APRS_HEMI_MASK)|(gps.lat_cas<0?1u:0u)|
                       (gps.lon_cas<0?2u:0u));
    }
    uint8_t symbol[2];
    aprs.A->asset_read((uint16_t)(SYM_CODES+p[APRS_PROFILE_SYMBOL]*2u),symbol,2u);
    const uint8_t overlay=(uint8_t)(p[APRS_PROFILE_HEMI]>>APRS_OVERLAY_SHIFT);
    if(symbol[0]=='\\' && overlay){
        symbol[0]=(uint8_t)APRS_OVERLAY_CHAR(overlay);
        aprs.tx_overlay=symbol[0];
    }
    f[k++]='!';
    k=(uint8_t)(put_coordinate(f+k,position,LAT_DIGITS,(hemi&1u)?'S':'N')-f);
    f[k++]=symbol[0];
    k=(uint8_t)(put_coordinate(f+k,position+LAT_DIGITS,
                               APRS_POS_DIGITS-LAT_DIGITS,(hemi&2u)?'W':'E')-f);
    f[k++]=symbol[1];
    const uint8_t n=p[APRS_PROFILE_COMMENT_LEN];
    memcpy(f+k,p+APRS_PROFILE_COMMENT,n); k=(uint8_t)(k+n);
    finish(k);
}

static void addressee(char out[9],const uint8_t address[7])
{
    uint8_t n=0u;
    for(uint8_t i=0;i<6u;i++){
        const char c=(char)(address[i]>>1);
        if(c!=' ') out[n++]=c;
    }
    uint8_t ssid=(uint8_t)((address[6]>>1)&15u);
    if(ssid){
        out[n++]='-';
        if(ssid>=10u){ out[n++]='1'; ssid=(uint8_t)(ssid-10u); }
        out[n++]=(char)('0'+ssid);
    }
    while(n<9u) out[n++]=' ';
}

static void make_preview(void)
{
    uint8_t *f=aprs.w->page.tx.frame;
    char *out=aprs.w->page.tx.preview,tmp[9];
    uint8_t n=0u,address=0u,end=13u;
    addressee(tmp,f+7u);
    while(n<sizeof tmp && tmp[n]!=' ') *out++=tmp[n++];
    *out++='\n'; *out++='>';
    addressee(tmp,f);
    n=0u; while(n<sizeof tmp && tmp[n]!=' ') *out++=tmp[n++];
    while(!(f[end]&1u)){
        *out++=','; address=(uint8_t)(end+1u);
        addressee(tmp,f+address);
        n=0u; while(n<sizeof tmp && tmp[n]!=' ') *out++=tmp[n++];
        end=(uint8_t)(address+6u);
    }
    *out++='\n';
    const uint8_t info=(uint8_t)(end+3u),frame_end=(uint8_t)(aprs.tx_len-2u);
    memcpy(out,f+info,(uint8_t)(frame_end-info)); out+=frame_end-info;
    aprs.w->page.tx.preview_len=(uint8_t)(out-aprs.w->page.tx.preview);
}

static bool build_message(uint8_t k)
{
    aprs_message_draft_t *m=&aprs.w->message;
    if(!m->destination_len || m->destination_len>sizeof m->destination ||
       !m->text_len || m->text_len>sizeof m->text) return false;
    uint8_t hyphens=0u;
    for(uint8_t i=0;i<m->destination_len;i++){
        const char c=m->destination[i];
        if(c=='-'){ if(!i || i+1u==m->destination_len || ++hyphens>1u) return false; }
        else if(!((c>='A'&&c<='Z')||(c>='0'&&c<='9'))) return false;
    }
    uint8_t *f=aprs.w->page.tx.frame;
    f[k++]=':';
    const uint8_t end=(uint8_t)(k+9u);
    memcpy(f+k,m->destination,m->destination_len); k=(uint8_t)(k+m->destination_len);
    while(k<end) f[k++]=' ';
    f[k++]=':';
    memcpy(f+k,m->text,m->text_len); k=(uint8_t)(k+m->text_len);
    f[k++]='{';
    uint8_t units=m->id?m->id:1u,tens=0u;
    while(units>=10u){ units=(uint8_t)(units-10u); tens++; }
    f[k++]=(uint8_t)('0'+tens); f[k++]=(uint8_t)('0'+units);
    finish(k);
    return true;
}

static bool service(void)
{
    const uint8_t *p=aprs.w->store.profile;
    aprs.tx_len=0u;
    if(aprs.build_kind==APRS_BUILD_BEACON) aprs.tx_overlay=0u;
    aprs.w->page.tx.preview_len=0u;
    if(!profile_ok(p)) return false;
    uint8_t k=header(p);
    if(!k) return false;

    if(aprs.build_kind==APRS_BUILD_BEACON){ build_beacon(p,k); make_preview(); }
    else if(aprs.build_kind==APRS_BUILD_MESSAGE){ if(!build_message(k)) return false; }
    else if(aprs.build_kind==APRS_BUILD_ACK){
        const app_aprs_tx_job_t *job=&aprs.w->page.tx.job;
        if(!job->id_len || job->id_len>sizeof job->id) return false;
        uint8_t *f=aprs.w->page.tx.frame;
        f[k++]=':'; addressee((char *)(f+k),job->source); k=(uint8_t)(k+9u);
        f[k++]=':'; f[k++]='a'; f[k++]='c'; f[k++]='k';
        memcpy(f+k,job->id,job->id_len); k=(uint8_t)(k+job->id_len);
        finish(k);
    }else return false;

    if(aprs.tx_level<LVL_MIN || aprs.tx_level>LVL_MAX) aprs.tx_level=LVL_DEF;
    if(aprs.tx_twist<TW_MIN || aprs.tx_twist>TW_MAX) aprs.tx_twist=0;
    aprs.tx_symbol=p[APRS_PROFILE_SYMBOL];
    return aprs.tx_len!=0u;
}

/* Only a foreground launch consumes a hand-off or changes the resume flag. */
static void initial_screen(aprs_store_t *store)
{
    const app_api_t *A=aprs.A;
    uint8_t *view=&store->config[APRS_TX_CFG_VIEW];
    const uint8_t base=(uint8_t)(*view & ~APRS_CFG_DIGI_MASK);
    /* Never interpret an erased or unknown view as a request to repeat. */
    if(store->config[0]==APRS_TX_CFG_MAGIC && (!base || base==APRS_TX_VIEW_COMPACT))
        aprs.tx_view=base;
    else
        *view=0u;

    const int16_t len=A->handoff_read(&aprs.screen,sizeof aprs.screen,NULL);
    if(len<0 && (*view & APRS_CFG_DIGI_ACTIVE)){
        aprs.screen=APRS_SCREEN_DIGI;
        aprs.return_screen=APRS_SCREEN_RX;
        return;
    }

    /* A hand-off to another screen supersedes the saved DIGI session. */
    if(len<1 || aprs.screen>=APRS_SCREEN_COUNT) aprs.screen=APRS_SCREEN_RX;
    if(aprs.screen!=APRS_SCREEN_DIGI && (*view & APRS_CFG_DIGI_ACTIVE)){
        *view &= (uint8_t)~APRS_CFG_DIGI_ACTIVE;
        A->cfg_save((uint8_t *)store,sizeof *store);
    }
}

/* Launch, before any screen (the root's code is resident with every page, this
 * bank only now): the profile and TX settings, then the silent service job the
 * firmware may have queued. That job is the whole run: aprs.running cleared,
 * app_main returns without touching the UI. */
static void boot(uint8_t held_key,bool resume)
{
    (void)held_key; (void)resume;
    const app_api_t *A=aprs.A;
    aprs_workspace_t *w=aprs.w;
    w->message.id=1u;
    aprs.tx_level=LVL_DEF;
    /* Asset offset zero points back into this app's profile + TX settings. */
    A->cfg_load((uint8_t *)&w->store,sizeof w->store);
    const uint8_t *c=w->store.config;
    if(c[0]==APRS_TX_CFG_MAGIC){
        aprs.tx_level=c[APRS_TX_CFG_LEVEL];
        aprs.tx_twist=(int8_t)c[APRS_TX_CFG_TWIST];
        aprs.tx_interval=c[APRS_TX_CFG_INTERVAL];
    }

    const app_aprs_tx_job_t *job=&w->page.tx.job;
    if(A->aprs_ctl(APP_APRS_TX_JOB,0u,(void *)job)!=(int32_t)sizeof(*job)){
        initial_screen(&w->store);
        return;
    }
    aprs.running=false;
    aprs.build_kind=job->kind==APP_APRS_TX_JOB_BEACON?APRS_BUILD_BEACON:
                    job->kind==APP_APRS_TX_JOB_ACK?APRS_BUILD_ACK:0u;
    bool sent=false;
    if(service() && A->aprs_ctl(APP_APRS_TX_GUARD,0u,NULL)>0)
        sent=aprs_modem_send();
    A->aprs_ctl(APP_APRS_TX_DONE,sent?1u:0u,NULL);
}

/* The automatic ACK the root took from the firmware, its job in aprs.text. */
_Static_assert(sizeof(app_aprs_tx_job_t)<=APRS_TEXT_MAX,"the ACK job exceeds aprs.text");
static uint8_t send_ack(uint8_t key)
{
    (void)key;
    memcpy(&aprs.w->page.tx.job,aprs.text,sizeof(app_aprs_tx_job_t));
    aprs.build_kind=APRS_BUILD_ACK;
    /* The modem counts a beacon of APRS TX: this is not one. */
    if(service() && aprs_modem_send()) aprs.tx_sent--;
    return APRS_ACT_NONE;
}

const aprs_leaf_ops_t aprs_transport_ops APRS_LEAF_OPS={
    .enter=boot,.step=send_ack,.leave=NULL,.service=service
};
