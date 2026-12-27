/* SPDX-License-Identifier: GPL-3.0-or-later
 * Symphony 12 / Philharmonic 12 cartridge emulation for VCC.
 * Hardware interface derived from the published schematics and programming
 * example. No ROM, external libraries or VCC host changes required.
 * AY digital synthesis is an independent implementation of the register
 * model; analog levels/filtering are approximations.
 */
#if defined(_MSC_VER)
#define EXPORT __declspec(dllexport)
#define CALL __cdecl
#define STDCALL __stdcall
#else
#define EXPORT
#define CALL
#define STDCALL __attribute__((stdcall))
#endif
#ifndef S12_CLOCK_HZ
#define S12_CLOCK_HZ 894886u
#endif
#ifndef S12_NAME
#if defined(S12_PHILHARMONIC)
#define S12_NAME "Philharmonic 12 (fixed clock)"
#elif S12_CLOCK_HZ > 1000000
#define S12_NAME "Symphony 12 (double clock)"
#else
#define S12_NAME "Symphony 12 (normal clock)"
#endif
#endif
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long uptr; /* Windows Win32 only, native test does not use it */
typedef struct {
    u8 reg[16], address, valid, tone[3], noise, env_step, env_attack, env_hold;
    u32 tone_count[3], noise_count, lfsr, env_count;
} PSG;
typedef struct { u8 out, ddr, ctrl; } Port;
static PSG chips[4];
static Port pa,pb;
static u32 rate, samples, lines;
static u32 frac;
static int dc[2];
static const u16 volume[16]={0,12,18,26,38,54,77,109,154,218,308,435,615,730,870,1024};
static const u8 masks[16]={255,15,255,15,255,15,31,255,31,31,31,255,255,15,255,255};

static void reset_chip(PSG *p) {
    unsigned i;
    for(i=0;i<16;i++) p->reg[i]=0;
    p->address=0; p->valid=1; p->noise=1; p->lfsr=1;
    p->noise_count=p->env_count=0;
    p->env_step=15; p->env_attack=0; p->env_hold=0;
    for(i=0;i<3;i++){p->tone[i]=0;p->tone_count[i]=0;}
}
static void reset(void) {
    unsigned i;
    pa.out=pa.ddr=pa.ctrl=pb.out=pb.ddr=pb.ctrl=0;
    for(i=0;i<4;i++) reset_chip(&chips[i]);
    frac=0; rate=44125; lines=samples=0;dc[0]=dc[1]=0;
}
static unsigned mode(unsigned i) {return ((pb.out & pb.ddr) >> (2*i)) & 3u;}
static void latch(PSG *p,u8 data) {
    p->valid=(data & 0xf0)==0; p->address=data&15;
}
static void data_write(PSG *p,u8 data) {
    unsigned a=p->address;
    if(!p->valid) return;
    p->reg[a]=data & masks[a];
    if(a==13){p->env_step=15; p->env_attack=(data&4)?15:0; p->env_hold=0; p->env_count=0;}
}
static u8 data_read(PSG *p) {
    if(!p->valid)return 255;
    /* AY GPIO pins are unconnected. An input port reads high. */
    if(p->address==14 && !(p->reg[7]&64))return 255;
    if(p->address==15 && !(p->reg[7]&128))return 255;
    return p->reg[p->address];
}
/* The example changes A while BDIR/BC1 is asserted, as well as before
 * asserting it. Respond to both transactions; a falling BDIR ends it.
 * PIA direction is applied before pins are driven. */
static void bus_a_changed(void) {
    unsigned i; u8 data=pa.out & pa.ddr;
    for(i=0;i<4;i++) {
        if(mode(i)==3)latch(&chips[i],data);
        else if(mode(i)==2)data_write(&chips[i],data);
    }
}
static void bus_b_changed(u8 old) {
    unsigned i; u8 data=pa.out & pa.ddr;
    for(i=0;i<4;i++) {
        unsigned m=mode(i);
        if(m==((old>>(2*i))&3u))continue;
        if(m==3)latch(&chips[i],data);
        else if(m==2)data_write(&chips[i],data);
    }
}
static u8 read_a(void) {
    unsigned i;u8 input=255;
    for(i=0;i<4;i++)if(mode(i)==1)input &= data_read(&chips[i]);
    return (pa.out & pa.ddr)|(input & ~pa.ddr);
}

EXPORT void CALL PakWritePort(u8 port,u8 value) {
    u8 old;
    switch(port) {
    case 0x60:
        if(pa.ctrl&4)pa.out=value;else pa.ddr=value;
        bus_a_changed();break;
    case 0x61:pa.ctrl=value&63;break;
    case 0x62:
        old=pb.out & pb.ddr;
        if(pb.ctrl&4)pb.out=value;else pb.ddr=value;
        bus_b_changed(old);break;
    case 0x63:pb.ctrl=value&63;break;
    }
}
EXPORT u8 CALL PakReadPort(u8 port) {
    switch(port) {
    case 0x60:return (pa.ctrl&4)?read_a():pa.ddr;
    case 0x61:return pa.ctrl;
    case 0x62:return (pb.ctrl&4)?(pb.out & pb.ddr):pb.ddr;
    case 0x63:return pb.ctrl;
    default:return 0; /* VCC MPI uses zero as no response. */
    }
}
/* One internal period is 8 master clocks. AY noise LFSR and 16-step
 * envelope use a further divide by two. All counters are free-running. */
static void tick(PSG *p) {
    unsigned i,n;
    for(i=0;i<3;i++){
        n=p->reg[i*2]|((unsigned)p->reg[i*2+1]<<8);if(!n)n=1;
        if(++p->tone_count[i]>=n){p->tone_count[i]=0;p->tone[i]^=1;}
    }
    n=p->reg[6];if(!n)n=1;
    if(++p->noise_count>=n*2){
        p->noise_count=0;
        p->lfsr = (p->lfsr>>1)|(((p->lfsr^(p->lfsr>>3))&1u)<<16);
        p->noise=(u8)(p->lfsr&1);
    }
    n=p->reg[11]|((unsigned)p->reg[12]<<8);
    /* Zero envelope period advances twice as fast as period one. */
    n=n?n*2:1;
    if(++p->env_count>=n) {
        p->env_count=0;
        if(!p->env_hold){
            if(p->env_step)p->env_step--;
            else {
                unsigned shape=p->reg[13];
                if(!(shape&8)){p->env_attack=0;p->env_hold=1;}
                else if(shape&1){if(shape&2)p->env_attack^=15;p->env_hold=1;}
                else {if(shape&2)p->env_attack^=15;p->env_step=15;}
            }
        }
    }
}
static int output(PSG *p) {
    unsigned i;int mix=0;
    for(i=0;i<3;i++){
        unsigned a=p->reg[8+i];
        if(!((p->reg[7]&(1u<<i))||p->tone[i]))continue;
        if(!((p->reg[7]&(8u<<i))||p->noise))continue;
        mix+=volume[(a&16)?(p->env_step^p->env_attack):(a&15)];
    }
    return mix;
}
static unsigned dac(int raw,unsigned side) {
    /* AC coupling: remove DC with a slow first-order filter. 6 voices
     * per side with headroom for concurrent MPI audio. */
    int x=raw*16;
    dc[side]+=(x-dc[side])/256;
    x=128+(x-dc[side])/900;
    if(x<1)x=1; if(x>255)x=255;
    return (unsigned)x;
}
EXPORT u16 CALL PakSampleAudio(void) {
    unsigned ticks,i;int l=0,r=0;
    samples++;
    frac += S12_CLOCK_HZ;
    ticks=frac/(rate*8u);
    frac%=rate*8u;
    if(!ticks){l=output(&chips[0])+output(&chips[1]);r=output(&chips[2])+output(&chips[3]);}
    else {
        for(i=0;i<ticks;i++){
            tick(&chips[0]);tick(&chips[1]);tick(&chips[2]);tick(&chips[3]);
            l+=output(&chips[0])+output(&chips[1]);
            r+=output(&chips[2])+output(&chips[3]);
        }
        l/=(int)ticks;r/=(int)ticks;
    }
    return (u16)((dac(l,0)<<8)|dac(r,1));
}
EXPORT void CALL PakProcessHorizontalSync(void) {
    if(++lines==256){
        /* VCC samples at configured host audio rate, not necessarily HSYNC.
         * Estimate from 256 emulated NTSC scanlines (15700 Hz approx).
         * Ignore muted windows and implausible discontinuities. */
        unsigned measured=(samples*15700u+128u)/256u;
        if(measured>=7000 && measured<=192000 &&
           (measured>rate+rate/50 || measured+rate/50<rate)){
            rate=measured;frac=0;
        }
        samples=lines=0;
    }
}
EXPORT const char * CALL PakGetName(void){return S12_NAME;}
EXPORT const char * CALL PakGetCatalogId(void){return S12_NAME;}
EXPORT const char * CALL PakGetDescription(void){return "Four AY-3-891x PSGs, 12 voices, stereo";}
EXPORT void CALL PakInitialize(uptr slot,const char *cfg,void *wnd,const void *callbacks){
    (void)slot;(void)cfg;(void)wnd;(void)callbacks;reset();
}
EXPORT void CALL PakReset(void){reset();}
EXPORT void CALL PakPowerOnReset(void){reset();}
EXPORT void CALL PakTerminate(void){reset();}
#if !defined(S12_NATIVE_TEST) && !defined(_MSC_VER)
/* No Windows CRT, no static constructors or imported functions. */
int STDCALL DllEntry(void *instance,unsigned reason,void *reserved){
    (void)instance;(void)reason;(void)reserved;return 1;
}
#endif
