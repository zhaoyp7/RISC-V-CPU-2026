#include "Vlsq_age_compare32.h"
#include "verilated.h"
#include <cstdint>
#include <cstdio>
int main(int argc,char** argv){
 Verilated::commandArgs(argc,argv);Vlsq_age_compare32 d;uint64_t checked=0,fail=0;
 auto check=[&](uint32_t a,uint32_t b){d.a=a;d.b=b;d.eval();++checked;if(bool(d.older)!=(a<b)){if(fail<5)std::printf("FAIL %08x %08x\n",a,b);++fail;}};
 uint32_t edges[]={0,1,0xff,0x100,0x101,0xffff,0x10000,0x10001,0xffffff,0x1000000,0x7fffffff,0x80000000,0xfffffffe,0xffffffff};
 for(auto a:edges)for(auto b:edges)check(a,b);
 for(unsigned bit=0;bit<32;++bit){uint32_t x=uint32_t(1)<<bit;check(x-1,x);check(x,x-1);check(x,x);check(~x,x);check(x,~x);}
 uint32_t state=0x79d132a5;auto next=[&](){state^=state<<13;state^=state>>17;state^=state<<5;return state;};
 for(unsigned i=0;i<1000000;++i){uint32_t a=next(),b=next();check(a,b);check(a,a);check(a,a^uint32_t(1u<<(i%32)));}
 std::printf("AGE_COMPARE32 checked=%llu failures=%llu\n",(unsigned long long)checked,(unsigned long long)fail);return fail?1:0;
}
