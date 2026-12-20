#include "platform/native_decomp.hpp"
#include "compat/native_archive.hpp"
#include <JSystem/JKernel/JKRDecomp.hpp>
#include <algorithm>
#include <array>

namespace galaxy::platform {
void decode_yaz0_slice(assets::ByteView source,void* destination,std::size_t capacity,std::uint32_t skip) {
    source.check(0,16);
    if(source.be32(0)!=0x59617a30) throw assets::AssetError("invalid Yaz0 magic");
    const auto size=source.be32(4);
    if(skip>size) throw assets::AssetError("Yaz0 skip exceeds decoded size");
    const auto count=std::min<std::size_t>(capacity,size-skip);
    if(!count) return;
    if(!destination) throw assets::AssetError("null Yaz0 output");
    auto* output=static_cast<std::uint8_t*>(destination);
    std::array<std::uint8_t,4096> history{};
    std::size_t input=16,decoded=0;
    const auto end=std::size_t(skip)+count;
    auto emit=[&](std::uint8_t value){history[decoded%history.size()]=value;if(decoded>=skip)output[decoded-skip]=value;++decoded;};
    while(decoded<end){
        const auto flags=source.u8(input++);
        for(unsigned bit=0;bit<8&&decoded<end;++bit){
            if(flags&(0x80u>>bit)){emit(source.u8(input++));continue;}
            const auto first=source.u8(input++),second=source.u8(input++);
            const std::size_t distance=((first&15u)<<8)+second+1;
            std::size_t run=(first>>4)+2;
            if(!(first>>4))run=source.u8(input++)+18u;
            if(distance>decoded)throw assets::AssetError("Yaz0 reference precedes decoded history");
            run=std::min(run,end-decoded);
            for(std::size_t i=0;i<run;++i)emit(history[(decoded-distance)%history.size()]);
        }
    }
}
}
void JKRDecomp::decodeSZS(u8* source,u8* output,u32 capacity,u32 skip){
    const auto bytes=galaxy::compat::resolve_native_resource_size(source);
    galaxy::platform::decode_yaz0_slice({source,bytes},output,capacity,skip);
}
