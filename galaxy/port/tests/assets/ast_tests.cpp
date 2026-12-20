#include "assets/ast.hpp"
#include <algorithm>
#include <climits>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <vector>
using namespace galaxy::assets;
namespace {
using Buffer=std::vector<std::uint8_t>;
void require(bool value,const char* text){if(!value)throw std::runtime_error(text);}
template<class F> void rejected(F action){bool failed=false;try{action();}catch(const AssetError&){failed=true;}require(failed,"invalid AST was admitted");}
void word(Buffer& b,unsigned at,std::uint32_t value){for(unsigned i=0;i<4;++i)b.at(at+i)=value>>(24-8*i);}
void half(Buffer& b,unsigned at,std::uint16_t value){b.at(at)=value>>8;b.at(at+1)=value;}
Buffer fixture(){
    Buffer b(208);word(b,0,0x5354524d);word(b,4,144);half(b,8,1);half(b,10,16);half(b,12,2);half(b,14,65535);
    word(b,16,32000);word(b,20,20);word(b,24,2);word(b,28,20);word(b,32,32);b[40]=127;
    word(b,64,0x424c434b);word(b,68,32);half(b,72,65535);half(b,74,32767);half(b,76,32768);half(b,78,31);
    word(b,160,0x424c434b);word(b,164,8);return b;
}
void fixtures(){
    auto b=fixture(),original=b;auto h=decode_ast_header(ByteView(b.data(),b.size()),b.size());
    require(h.channels==2&&h.format==1&&h.rate==32000&&h.samples==20&&h.loop&&h.loop_start==2&&h.loop_end==20&&h.volume==127,"metadata scalar decode");
    validate_ast_buffers(h,32,2,128);
    const auto first=plan_ast_read(b.size(),32,2,0,1,128),last=plan_ast_read(b.size(),32,2,1,1,128);
    require(first.offset==64&&first.size==96&&last.offset==160&&last.size==48,"bounded full and final block plans");
    auto block=decode_ast_block(ByteView(b.data(),b.size()).subview(first.offset,first.size),2,32);
    require(block.channel_bytes==32&&block.history[0][0]==-1&&block.history[0][1]==32767&&block.history[1][0]==-32768&&block.history[1][1]==31,"signed block histories");
    decode_ast_block(ByteView(b.data(),b.size()).subview(last.offset,last.size),2,32,true);require(b==original,"metadata decode leaves sample bytes unchanged");
    for(unsigned size=0;size<64;++size)rejected([&]{decode_ast_header({b.data(),size},b.size());});
    for(unsigned at:{0u,4u,16u,20u,24u,28u,32u}){auto bad=b;word(bad,at,UINT32_MAX);rejected([&]{decode_ast_header(ByteView(bad.data(),bad.size()),bad.size());});}
    for(unsigned channels:{0u,7u,512u,65535u}){auto bad=b;half(bad,12,channels);rejected([&]{decode_ast_header(ByteView(bad.data(),bad.size()),bad.size());});}
    for(unsigned format:{2u,65535u}){auto bad=b;half(bad,8,format);rejected([&]{decode_ast_header(ByteView(bad.data(),bad.size()),bad.size());});}
    auto bad=b;half(bad,10,8);rejected([&]{decode_ast_header(ByteView(bad.data(),bad.size()),bad.size());});
    rejected([&]{validate_ast_buffers(h,64,2,256);});rejected([&]{validate_ast_buffers(h,32,1,256);});rejected([&]{validate_ast_buffers(h,32,2,127);});
    rejected([&]{plan_ast_read(5694208,10080,512,0,1,20224);});
    rejected([&]{plan_ast_read(b.size(),32,2,0,1,95);});rejected([&]{plan_ast_read(b.size(),32,2,2,1,128);});
    rejected([&]{plan_ast_read(INT_MAX,UINT32_MAX,6,UINT32_MAX,UINT32_MAX,SIZE_MAX);});
    rejected([&]{decode_ast_block({b.data()+64,31},2,32);});
    bad=b;word(bad,68,33);rejected([&]{decode_ast_block(ByteView(bad.data(),bad.size()).subview(64,96),2,32);});
    bad=b;word(bad,64,0);rejected([&]{decode_ast_block(ByteView(bad.data(),bad.size()).subview(64,96),2,32);});
    const auto short_tail=decode_ast_block(ByteView(b.data(),b.size()).subview(160,47),2,32,true);
    require(short_tail.zero_tail_bytes==1,"bounded final alignment tail is explicit");
    rejected([&]{decode_ast_block(ByteView(b.data(),b.size()).subview(160,47),2,32);});
    auto short_loop=b;half(short_loop,14,0);word(short_loop,24,UINT32_MAX);decode_ast_header(ByteView(short_loop.data(),short_loop.size()),short_loop.size());
    auto afc=b;afc.resize(168);word(afc,4,104);half(afc,8,0);word(afc,20,64);word(afc,24,0);word(afc,28,64);word(afc,32,36);
    require(decode_ast_header(ByteView(afc.data(),afc.size()),afc.size()).format==0,"AFC metadata domain");
}
void original(const char* path){
    std::ifstream file(path,std::ios::binary|std::ios::ate);require(bool(file),"AST open");const auto length=file.tellg();require(length>=64&&length<INT_MAX,"AST extent");
    Buffer head(64);file.seekg(0);require(bool(file.read(reinterpret_cast<char*>(head.data()),head.size())),"AST header read");
    const auto h=decode_ast_header(ByteView(head.data(),head.size()),length);validate_ast_buffers(h,h.block_bytes,6,h.block_bytes*h.channels*2);
    const unsigned samples=h.format==0?h.block_bytes*16/9:h.block_bytes/2,last=(h.samples-1)/samples;
    const std::size_t capacity=(std::size_t(h.block_bytes)+32)*6;unsigned blocks=0;
    for(unsigned index=0;index<=last;++index){const auto plan=plan_ast_read(length,h.block_bytes,h.channels,index,last,capacity);Buffer b(plan.size);file.seekg(plan.offset);require(bool(file.read(reinterpret_cast<char*>(b.data()),b.size())),"AST block read");auto v=decode_ast_block(ByteView(b.data(),b.size()),h.channels,h.block_bytes,index==last);require(v.channel_bytes<=h.block_bytes,"original channel block size");++blocks;}
    std::printf("original AST format=%u channels=%u rate=%u samples=%u blocks=%u bytes=%lld\n",h.format,h.channels,h.rate,h.samples,blocks,static_cast<long long>(length));
}
}
int main(int argc,char**argv){try{fixtures();for(int i=1;i<argc;++i)original(argv[i]);std::puts("bounded AST metadata/read plans passed");return 0;}catch(const std::exception&e){std::fprintf(stderr,"AST: %s\n",e.what());return 1;}}
