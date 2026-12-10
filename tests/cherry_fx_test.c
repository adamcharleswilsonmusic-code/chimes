/* SPDX-License-Identifier: GPL-3.0-only */
#include "../firmware/src/dsp/cherry_fx.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { RATE = 44100, BLOCK = 113, SAMPLES = 5*RATE };
static float l[SAMPLES], r[SAMPLES];
static void tick(unsigned frames)
{
    for (unsigned i=0; i<frames;) {
        unsigned n = frames-i < BLOCK ? frames-i : BLOCK;
        cherry_fx_process(l+i,r+i,n);
        i += n;
    }
}
static void zero(void) { memset(l,0,sizeof l); memset(r,0,sizeof r); }
static double energy(const float *a, unsigned i, unsigned n)
{
    double total = 0;
    for (; n; --n,++i) { assert(isfinite(a[i])); total += (double)a[i]*a[i]; }
    return total;
}
static void prepare(unsigned send, unsigned time, unsigned room, unsigned decay)
{
    cherry_fx_init();
    cherry_fx_set(send,time,room,decay);
    zero();
    tick(RATE/5);
    zero();
}
static void echo_test(unsigned time)
{
    prepare(100,time,0,55);
    l[100] = 0.6f;
    tick(SAMPLES);
    unsigned repeat = (unsigned)round(RATE*cherry_fx_delay_ms(time)/1000.);
    assert(l[100] == 0.6f && energy(l,101,repeat-4) == 0);
    assert(energy(l,100+repeat-4,12)>0.008);
    assert(energy(r,100+repeat-4,12)==0);
    assert(energy(r,100+repeat*2-6,40)>0.0002);
    assert(energy(l,100+repeat*3-8,64)>0.000006);
}
static double room_tail(unsigned decay)
{
    prepare(0,45,100,decay);
    for (unsigned i=0;i<512;++i)
        l[i] = 0.36f*(float)sin(i*0.056);
    tick(SAMPLES);
    assert(energy(r,1200,RATE/2)>0.25);
    return energy(l,RATE*2,RATE)+energy(r,RATE*2,RATE);
}
static double filtered_repeat(unsigned setting, unsigned hz)
{
    prepare(100,0,0,0);
    cherry_fx_set_detail(0,setting,42,75);
    for (unsigned i=0;i<1000;++i)
        l[i]=(float)(.35*sin(6.283185307*hz*i/RATE));
    tick(RATE/4);
    /* The dry attack is untouched. With zero feedback there is one repeat. */
    assert(fabs(l[83]-.35*sin(6.283185307*hz*83/RATE))<1e-6);
    assert(energy(l,6200,1200)<1e-14 && energy(r,0,RATE/4)==0);
    return energy(l,3000,650);
}
static double room_treble(unsigned damping, unsigned width)
{
    prepare(0,45,100,90);
    cherry_fx_set_detail(41,75,damping,width);
    l[101]=.75f;
    tick(RATE);
    double difference=0, stereo=0;
    for (unsigned i=RATE/4;i<RATE;++i) {
        double d=l[i]-l[i-1], s=l[i]-r[i];
        difference += d*d;
        stereo += s*s;
    }
    if (!width) assert(stereo == 0);
    else assert(stereo>0.00001);
    return difference;
}
int main(void)
{
    assert(cherry_fx_delay_ms(0)==65 && cherry_fx_delay_ms(100)==800);
    assert(cherry_fx_decay_ms(0)==700 && cherry_fx_decay_ms(100)==8000);
    for (unsigned i=1;i<=100;++i) {
        assert(cherry_fx_delay_ms(i)>=cherry_fx_delay_ms(i-1));
        assert(cherry_fx_decay_ms(i)>=cherry_fx_decay_ms(i-1));
    }
    cherry_fx_init();
    for (unsigned i=0;i<SAMPLES;++i) {
        l[i] = (int)(i%5) * 0.125f;
        r[i] = -(int)(i%7)*0.0625f;
    }
    tick(SAMPLES);
    for (unsigned i=0;i<SAMPLES;++i) {
        assert(l[i]==(int)(i%5)*0.125f && r[i]==-(int)(i%7)*0.0625f);
    }
    echo_test(0); echo_test(45); echo_test(100);
    assert(cherry_fx_filter_hz(0)==250 && cherry_fx_filter_hz(100)==8350);
    double dark_high = filtered_repeat(0,5100), open_high = filtered_repeat(100,5100);
    double dark_low = filtered_repeat(0,100), open_low = filtered_repeat(100,100);
    assert(dark_high < open_high*.02 && dark_low>open_low*.65);
    assert(room_treble(90,75) < room_treble(0,75)*.2);
    (void)room_treble(42,0);
    double short_energy = room_tail(0), long_energy = room_tail(100);
    assert(long_energy>0.001 && long_energy>short_energy*1000);
    /* Fully bypass and reopen both sends, with no input. Echoes from the
     * previous phrase must be gone even if a long reverb had been ringing. */
    cherry_fx_set(0,45,0,55); zero(); tick(RATE);
    cherry_fx_set(100,0,100,55); zero(); tick(RATE*2);
    assert(energy(r,0,2*RATE)<1e-16 && energy(l,0,2*RATE)<1e-16);
    /* Changing echo time during a sustained repeat crossfades the read heads. */
    prepare(90,25,0,0);
    double max_jump=0;
    for (unsigned i=0; i<2*RATE; ++i) {
        l[i] = r[i] = (float)(0.3*sin(6.2831853*180*i/RATE));
        if (i >= RATE && i%257==0) cherry_fx_set(90,(i/257)%101,0,55);
        cherry_fx_process(l+i,r+i,1);
        if (i) { double jump=fabs(l[i]-l[i-1]); if (jump>max_jump) max_jump=jump; }
    }
    assert(max_jump<0.035);
    printf("FX bypass, stereo repeats, tail range, silent reset and smooth time changes passed (largest adjustment step %.4f).\n",max_jump);
    return 0;
}
