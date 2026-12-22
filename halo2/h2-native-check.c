#include "h2-native.h"
#include <stdio.h>
#include <limits.h>
#include <assert.h>
#include <math.h>
#include <fenv.h>
int main(void) {
    h2_mask_faults();
    assert(h2_nearest(0.5f)==0 && h2_nearest(1.5f)==2 && h2_nearest(-2.5f)==-2);
    assert(h2_product(1.5f,3.f)==4 && h2_product(-1.5f,5.f)==-8);
    assert(h2_nearest(2147483648.f)==INT_MIN && h2_trunc(-2147483648.f)==INT_MIN);
    assert(h2_trunc(NAN)==INT_MIN && h2_nearest(INFINITY)==INT_MIN);
    assert(h2_trunc(-1.9f)==-1 && h2_trunc(2.9f)==2);
    assert(h2_bsf(0)==-1 && h2_bsr(0)==-1);
    for(unsigned i=0;i<32;i++) {
        assert(h2_bsf(1u<<i)==(int)i && h2_bsr(1u<<i)==(int)i);
        assert(h2_bsf((1u<<i)|1u)==0 && h2_bsr((1u<<i)|1u)==(int)i);
    }
    volatile lanes q={4.f,-3.f,0.f,100.f};
    lanes r=h2_rsqrtss(q);
    assert(r[0]==0.5f && r[1]==-3.f && r[2]==0.f && r[3]==100.f);
    assert(isinf(h2_rsqrt(0)) && signbit(h2_rsqrt(-0.f)) && isnan(h2_rsqrt(-1.f)));
    bits z={.u=1};
    assert(isinf(h2_rsqrt(z.f)) && isinf(h2_rcp(z.f)));
    assert(h2_rcp(4.f)==.25f && h2_rsqrt(INFINITY)==0);
    assert(feraiseexcept(FE_INVALID|FE_DIVBYZERO)==0);
    assert(fetestexcept(FE_INVALID|FE_DIVBYZERO)!=0);
    h2_clear_flags();
    assert(fetestexcept(FE_ALL_EXCEPT)==0);
    u64 first=h2_time(), p=first;
    for (int n=0;n<2000;++n) {
        u64 c=h2_time();
        assert(c>=p);
        p=c;
    }
    assert(p>first);
    puts("PASS ARM scalar, lanes, exceptions, bit scans and 2000 timer reads");
}
