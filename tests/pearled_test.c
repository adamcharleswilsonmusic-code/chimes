/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../firmware/src/dsp/cherry_audio.c"

static void known_codes(void)
{
    /* Start at +1000, then codes 0,7,8,15,4,12. The two sides of the
     * waveform exercise each nibble position and both directions. */
    static const uint8_t block[]={232,3,0,0,0x70,0xf8,0xc4};
    static const int expected[]={1000,1000,1011,1009,984,1018,977};
    PearledReader rd={.cursor=block,.frames_left=7};
    for (unsigned i=0;i<7;++i) assert(pearled_next(&rd)==expected[i]);
    assert(pearled_next(&rd)==expected[6] && !rd.frames_left);
}

static void all_blocks(void)
{
    for (unsigned z=0; z<PEARLED_ROOT_COUNT; ++z) {
        const uint8_t *raw=pearled_bank_data+z*PEARLED_ROOT_BYTES;
        PearledReader rd={.cursor=raw,.frames_left=PEARLED_FRAMES};
        double sum=0;
        for (unsigned j=0;j<PEARLED_FRAMES;++j) {
            unsigned b=j/PEARLED_BLOCK_FRAMES;
            if (!(j%PEARLED_BLOCK_FRAMES)) {
                const uint8_t *hdr=raw+b*PEARLED_BLOCK_BYTES;
                assert(rd.cursor==hdr);
                assert(hdr[2]<=88u && hdr[3]==0);
                assert(pearled_next(&rd)==(int16_t)(hdr[0] | hdr[1]<<8));
            } else {
                float f=pearled_next(&rd)*(1.f/32768.f);
                sum+=f*f;
            }
        }
        assert(!rd.frames_left && rd.cursor<=raw+PEARLED_ROOT_BYTES && sum>1);
    }
}

static void note_zones(void)
{
    double worst=0;
    for (unsigned n=CHERRY_LOWEST_NOTE; n<=CHERRY_HIGHEST_NOTE; ++n) {
        pearled_init();
        pearled_strike(n,96,.5f,1.f);
        PearledNote *v=&pearled_notes[0];
        size_t offset=(size_t)(v->reader.cursor-4-pearled_bank_data);
        assert(offset%PEARLED_ROOT_BYTES==0);
        unsigned root=PEARLED_FIRST_NOTE+PEARLED_NOTE_STEP*(unsigned)(offset/PEARLED_ROOT_BYTES);
        int delta=(int)n-(int)root;
        assert(delta>=-3 && delta<=3);
        double hz_ratio=v->step*(44100./(24000.*65536.));
        double error=fabs(1200.*log2(hz_ratio)-100*delta);
        assert(error<.033);
        if (error>worst) worst=error;
        assert((uint64_t)(v->remaining-1u)*v->step<=(uint64_t)(PEARLED_FRAMES-1u)*PEARLED_FRAC);
        assert((uint64_t)v->remaining*v->step>(uint64_t)(PEARLED_FRAMES-1u)*PEARLED_FRAC);
    }
    printf("All 73 note zones cover C2–C8; worst digital transposition error %.3f cents.\n",worst);
}

static void raw_render(float *left,float *right,unsigned n)
{
    memset(left,0,n*sizeof *left); memset(right,0,n*sizeof *right);
    while (n) {
        unsigned size=n>SPAN_SIZE ? SPAN_SIZE : n;
        pearled_mix(left,right,size);
        n-=size;left+=size;right+=size;
    }
}

static void unison_strikes(void)
{
    enum { GAP=2333, FRAMES=8000 };
    static float ref[FRAMES],pair[FRAMES],right[FRAMES];
    pearled_init();pearled_strike(74,96,.31f,1.f);
    raw_render(ref,right,FRAMES);
    pearled_init();pearled_strike(74,96,.31f,1.f);
    raw_render(pair,right,GAP);
    pearled_strike(74,96,.31f,1.f);
    assert(pearled_active==3u);
    raw_render(pair+GAP,right+GAP,FRAMES-GAP);
    double sum=0;
    for (unsigned i=0;i<FRAMES;++i) {
        assert(fabsf(pair[i]-ref[i]-(i>=GAP ? ref[i-GAP] : 0))<2e-6f);
        sum+=ref[i]*ref[i];
    }
    assert(sum>.01);
}

static void saturation_and_release(void)
{
    enum { N=353 };
    float l[N],r[N];
    pearled_init();
    for (unsigned i=0;i<32;++i) {
        pearled_strike((uint8_t)(CHERRY_LOWEST_NOTE+3*i%(CHERRY_HIGHEST_NOTE-CHERRY_LOWEST_NOTE+1u)),120,.5f,1.f);
        raw_render(l,r,N);
        for (unsigned j=0;j<N;++j) assert(isfinite(l[j]) && isfinite(r[j]));
    }
    assert(pearled_active==((1u<<PEARLED_POLYPHONY)-1));
    for (unsigned i=0;i<500;++i) raw_render(l,r,N);
    assert(!pearled_active && !pearled_stolen_l && !pearled_stolen_r);
    for (unsigned i=0;i<N;++i) assert(l[i]==0 && r[i]==0);
}

int main(void)
{
    pearled_init();
    known_codes(); all_blocks(); note_zones(); unison_strikes(); saturation_and_release();
    puts("All sample block headers, independent same-note rings, eight-note stealing and finite release passed.");
    return 0;
}
