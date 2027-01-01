/* APRS TX page. The codec prepares both the frame and its compact preview. */
#include "aprs_app.h"
#include "aprs_assets.h"

#define LOOP_MS       40u
#define REFRESH_LOOPS 125u
#define LVL_DEF       66u
#define LVL_MIN       10u
#define LVL_MAX       127u
#define LVL_STEP      4u
#define TW_MIN        (-4)
#define TW_MAX        8
#define TX_CAPS_X     40u
#define F_X           70u
#define SCROLL_X      72u

enum { ST_IDLE=0u,ST_TX,ST_DENIED,ST_NOCALL };
static const uint8_t minutes[]={0u,1u,5u,15u,30u,60u};

typedef struct __attribute__((may_alias)) {
    const app_api_t *A;
    uint32_t due,loop_at;
    uint8_t previous,level,status,interval,view,row,limit,tick;
    int8_t twist;
    bool running,redraw,reverse,request_send;
} tx_state_t;

_Static_assert(sizeof(tx_state_t) <= APRS_LEAF_STATE_MAX,
               "APRS TX state exceeds the shared leaf slot");
#define g APRS_LEAF_STATE(tx_state_t)

#define put aprs_put

static void arm(void){ g.due=g.A->ticks_ms()+(uint32_t)minutes[g.interval]*60000u; }

static void preview(void)
{
    const uint8_t length=aprs.w->page.tx.preview_len;
    const char *text=aprs.w->page.tx.preview,*end=text+length;
    char *line=aprs.text;
    while(text<end && *text!='\n') *line++=*text++;
    *line='\0';
    if(line!=aprs.text) g.A->print_bold(aprs.text,0u,0u,0u);
    if(text<end) text++;

    const uint8_t width=g.view?32u:18u,visible=g.view?4u:3u;
    uint8_t row=0u;
    while(text<end){
        const char *start=text;
        while(text<end && *text!='\n' && text-start<width) text++;
        if(row>=g.row && row<(uint8_t)(g.row+visible)){
            line=aprs.text;
            while(start<text) *line++=*start++;
            *line='\0';
            if(g.view) g.A->print_tiny(aprs.text,0u,(uint8_t)(8u+(row-g.row)*6u),false,true);
            else g.A->print_normal(aprs.text,0u,0u,(uint8_t)(1u+row-g.row));
        }
        row++;
        if(text<end && *text=='\n') text++;
    }
    g.limit=row>visible?(uint8_t)(row-visible):0u;
    if(g.row>g.limit) g.row=g.limit;
}

static void draw(void)
{
    char ui[TX_UI_LEN] __attribute__((aligned(4)));
    const app_api_t *A=g.A;
    char *out;
    aprs_page_begin(ui,TX_UI,sizeof ui,30u);
    if(g.status==ST_TX) A->print_inverse(ui+TX_T_TX,TX_CAPS_X,0u,true,true,72u);
    else if(g.interval){
        out=aprs_puti(aprs.text,minutes[g.interval]); *out++='m'; *out='\0';
        A->print_inverse(aprs.text,TX_CAPS_X,0u,true,true,
                         (uint8_t)(TX_CAPS_X+(out-aprs.text)*4u));
    }
    if(aprs.tx_len) preview();
    if(g.reverse) A->asset_read(TX_ICONS,A->status_line+F_X,9u);
    else {
        uint8_t mark=0u;
        if(g.row) mark=1u;
        if(g.row<g.limit) mark=(uint8_t)(mark+2u);
        if(mark) A->asset_read((uint16_t)(TX_ICONS+9u+(mark-1u)*5u),
                               A->status_line+SCROLL_X,5u);
    }

    for(uint8_t x=0u;x<128u;x++) A->fb[3][x]=(uint8_t)((A->fb[3][x]&0x7fu)|((~x&1u)<<7));
    A->draw_frequency(A->tx_freq(),0u,4u);
    aprs_draw_symbol(aprs.tx_symbol,aprs.tx_overlay);

    if(g.status==ST_DENIED || g.status==ST_NOCALL)
        out=put(aprs.text,g.status==ST_DENIED?ui+TX_T_DENIED:ui+TX_T_NOCALL);
    else {
        out=put(aprs.text,ui+TX_T_LVL); out=aprs_puti(out,g.level);
        out=put(out,ui+TX_T_TW); if(g.twist>0) *out++='+'; out=aprs_puti(out,g.twist);
        out=put(out,ui+TX_T_SENT); out=aprs_puti(out,aprs.tx_sent);
    }
    *out='\0'; A->print_tiny(aprs.text,0u,49u,false,true);
    A->blit_status(); A->blit_full();
}

static void request_send(void)
{
    arm();
    if(!aprs.tx_len){ g.status=ST_NOCALL; g.redraw=true; return; }
    g.status=ST_TX; draw(); g.request_send=true;
}

static void enter(uint8_t held,bool resume)
{
    memset(&g,0,sizeof g); g.A=aprs.A; g.previous=held; g.running=true; g.redraw=true;
    g.level=aprs.tx_level;
    if(g.level<LVL_MIN || g.level>LVL_MAX) g.level=LVL_DEF;
    g.twist=aprs.tx_twist;
    if(g.twist<TW_MIN || g.twist>TW_MAX) g.twist=0;
    g.view=aprs.tx_view;
    g.interval=aprs.tx_interval<sizeof minutes?aprs.tx_interval:0u;
    g.status=aprs.tx_len?ST_IDLE:ST_NOCALL;
    if(resume) g.status=aprs.tx_result==1u?ST_IDLE:ST_DENIED;
    aprs.tx_result=0u; g.loop_at=g.A->ticks_ms(); arm(); g.A->backlight_on();   /* open_screen() unlocked the navigation */
}

static uint8_t step(uint8_t key)
{
    const app_api_t *A=g.A;
    if(A->ticks_ms()-g.loop_at<LOOP_MS) return APRS_ACT_NONE;
    g.loop_at=A->ticks_ms();
    const int8_t move=(key==APP_KEY_DOWN)-(key==APP_KEY_UP);
    if((move<0&&g.row)||(move>0&&g.row<g.limit)){
        g.row=(uint8_t)(g.row+move); g.redraw=true;
    }
    if(key!=APP_KEY_INVALID && key!=g.previous){
        g.redraw=true; A->backlight_on();
        if(key==APP_KEY_F){ g.reverse=!g.reverse; g.previous=key; return APRS_ACT_NONE; }
        const bool reverse=g.reverse; g.reverse=false;
        if(key==APP_KEY_EXIT) g.running=false;
        else if(key==APP_KEY_MENU) request_send();
        else if(key==APP_KEY_1){
            if(reverse){ if(g.level>=LVL_MIN+LVL_STEP) g.level=(uint8_t)(g.level-LVL_STEP); }
            else if(g.level<=LVL_MAX-LVL_STEP) g.level=(uint8_t)(g.level+LVL_STEP);
        }else if(key==APP_KEY_2){
            if(reverse){ if(g.twist>TW_MIN) g.twist--; }
            else if(g.twist<TW_MAX) g.twist++;
        }else if(key==APP_KEY_3){
            g.interval=(reverse||g.interval>=sizeof minutes-1u)?0u:(uint8_t)(g.interval+1u); arm();
        }else if(key==APP_KEY_STAR){ g.view^=APRS_TX_VIEW_COMPACT; g.row=0u; }
    }
    g.previous=key;

    const bool changed=aprs.tx_level!=g.level || aprs.tx_twist!=g.twist ||
                       aprs.tx_view!=g.view || aprs.tx_interval!=g.interval;
    aprs.tx_level=g.level; aprs.tx_twist=g.twist; aprs.tx_view=g.view;
    aprs.tx_interval=g.interval;
    if(changed){
        uint8_t *config=aprs.w->store.config;
        config[0]=APRS_TX_CFG_MAGIC; config[APRS_TX_CFG_LEVEL]=g.level;
        config[APRS_TX_CFG_TWIST]=(uint8_t)g.twist;
        config[APRS_TX_CFG_VIEW]=(config[APRS_TX_CFG_VIEW] & APRS_CFG_DIGI_W12) | g.view;
        config[APRS_TX_CFG_INTERVAL]=g.interval;
        A->cfg_save((uint8_t *)&aprs.w->store,sizeof aprs.w->store);
    }
    if(!g.running) return APRS_ACT_EXIT;
    if(g.request_send){ g.request_send=false; return APRS_ACT_SEND; }
    if(g.interval && (int32_t)(A->ticks_ms()-g.due)>=0){ request_send(); g.redraw=true; }
    if(++g.tick>=REFRESH_LOOPS) g.redraw=true;
    if(g.redraw){ g.redraw=false; g.tick=0u; draw(); }
    A->battery_sample(); A->backlight_update();
    return APRS_ACT_NONE;
}

const aprs_leaf_ops_t aprs_tx_ops APRS_LEAF_OPS={
    .enter=enter,.step=step,.leave=NULL,.service=NULL
};
