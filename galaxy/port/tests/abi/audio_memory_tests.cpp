#include <JSystem/JAudio2/JASCalc.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"JAS memory: %s\n",why);std::abort();}}
void copies(){
    std::array<u8,256> input,output;
    for(unsigned i=0;i<input.size();++i)input[i]=static_cast<u8>(i*37+13);
    for(unsigned source=0;source<8;++source)for(unsigned dest=0;dest<8;++dest)for(unsigned size=0;size<130;++size)for(unsigned fast=0;fast<2;++fast){
        output.fill(0xcd);if(fast)JASCalc::bcopyfast(input.data()+source,output.data()+16+dest,size);else JASCalc::bcopy(input.data()+source,output.data()+16+dest,size);
        const auto written=fast?(size/16)*16:size;
        for(unsigned i=0;i<output.size();++i){const auto expected=i>=16+dest&&i<16+dest+written?input[source+i-16-dest]:u8{0xcd};require(output[i]==expected,"copy extent/alignment/sentinel");}
    }
}
void zeros(){
    std::array<u8,256> output;
    for(unsigned dest=0;dest<64;++dest)for(unsigned size=0;size<130;++size)for(unsigned fast=0;fast<2;++fast){
        output.fill(0xcd);if(fast)JASCalc::bzerofast(output.data()+16+dest,size);else JASCalc::bzero(output.data()+16+dest,size);
        const auto written=fast?(size/16)*16:size;
        for(unsigned i=0;i<output.size();++i)require(output[i]==(i>=16+dest&&i<16+dest+written?0:u8{0xcd}),"zero extent/alignment/sentinel");
    }
}
}
int main(){
    JASCalc::bcopy(nullptr,nullptr,0);JASCalc::bcopyfast(nullptr,nullptr,0);JASCalc::bzero(nullptr,0);JASCalc::bzerofast(nullptr,0);
    copies();zeros();
    std::vector<u8> source((1<<20)+1,0x71),destination((1<<20)+1,0xa3);JASCalc::bcopy(source.data(),destination.data(),source.size());require(source==destination,"large unaligned byte-count copy");
    std::array<s16,4> left{-32768,-1,0,32767},right{32767,0,-1,-32768};std::array<s16,8> stereo;JASCalc::imixcopy(left.data(),right.data(),stereo.data(),left.size());
    for(unsigned i=0;i<left.size();++i)require(stereo[i*2]==left[i]&&stereo[i*2+1]==right[i],"actual stereo interleave signed samples");
    std::puts("native JAS memory extents, misalignment and stereo sample layout passed; no playback");
}
