#include "compat/native_j3d_animation.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/J3DGraphAnimator/J3DAnimation.hpp>
#include <algorithm>
#include <cstring>
#include <map>

namespace galaxy::compat {
namespace {
using assets::ByteView;using assets::AssetError;
constexpr u32 tag(char a,char b,char c,char d){return u32(u8(a))<<24|u32(u8(b))<<16|u32(u8(c))<<8|u8(d);}
struct Region {u32 offset;unsigned unit;std::size_t minimum;};
void native16(u8* out,ByteView in,std::size_t at){auto v=in.be16(at);std::memcpy(out+at,&v,2);}
void native32(u8* out,ByteView in,std::size_t at){auto v=in.be32(at);std::memcpy(out+at,&v,4);}
void block(u8* out,ByteView in){
    const auto type=in.be32(0);native32(out,in,0);native32(out,in,4);
    std::vector<Region> regions;std::size_t header=0;
    auto half=[&](unsigned a,unsigned end){for(auto i=a;i<end;i+=2)native16(out,in,i);};
    auto region=[&](unsigned field,unsigned unit,u32 count=UINT32_MAX){const auto offset=in.be32(field);native32(out,in,field);if(count!=UINT32_MAX&&count&&!offset)throw AssetError("missing J3D animation data");if(offset&&count)regions.push_back({offset,unit,count==UINT32_MAX?0:std::size_t(count)*(unit==9?8:unit)});};
    switch(type){
    case tag('A','N','K','1'):case tag('A','N','F','1'):
        header=0x24;half(10,20);region(20,2,u32(in.be16(12))*(type==tag('A','N','K','1')?27:18));region(24,4,in.be16(14));region(28,2,in.be16(16));region(32,4,in.be16(18));break;
    case tag('P','A','K','1'):case tag('P','A','F','1'):
        header=0x34;half(12,24);region(24,2,u32(in.be16(14))*(type==tag('P','A','K','1')?12:8));region(28,2,in.be16(14));region(32,0);for(unsigned n=0;n<4;++n)region(36+n*4,type==tag('P','A','K','1')?2:1,in.be16(16+n*2));break;
    case tag('C','L','K','1'):case tag('C','L','F','1'):
        header=0x18;half(10,16);region(16,2,u32(in.be16(12))*(type==tag('C','L','K','1')?3:2));region(20,4,in.be16(14));break;
    case tag('V','A','F','1'):
        header=0x18;half(10,16);region(16,2,u32(in.be16(12))*2);region(20,1,in.be16(14));break;
    case tag('T','P','T','1'):
        header=0x20;half(10,16);region(16,8,in.be16(12));region(20,2,in.be16(14));region(24,2,in.be16(12));region(28,0);break;
    case tag('T','R','K','1'):
        header=0x58;half(10,32);region(32,28,in.be16(12));region(36,28,in.be16(14));region(40,2,in.be16(12));region(44,2,in.be16(14));region(48,0);region(52,0);for(unsigned n=0;n<8;++n)region(56+n*4,2,in.be16(16+n*2));break;
    case tag('T','T','K','1'):
        header=0x60;half(10,20);half(52,60);native32(out,in,92);
        region(20,2,u32(in.be16(12))*9);region(24,2,in.be16(12)/3);region(28,0);region(32,1,in.be16(12)/3);region(36,4,in.be16(12));region(40,4,in.be16(14));region(44,2,in.be16(16));region(48,4,in.be16(18));
        region(60,2,u32(in.be16(52))*9);region(64,2,in.be16(52)/3);region(68,0);region(72,1,in.be16(52)/3);region(76,4,in.be16(52));region(80,4,in.be16(54));region(84,2,in.be16(56));region(88,4,in.be16(58));break;
    case tag('V','C','F','1'):case tag('V','C','K','1'):
        header=0x40;half(10,24);region(24,2,u32(in.be16(12))*(type==tag('V','C','K','1')?12:8));region(28,2,u32(in.be16(14))*(type==tag('V','C','K','1')?12:8));region(32,9,in.be16(12));region(36,9,in.be16(14));region(40,2,in.be16(12));region(44,2,in.be16(14));for(unsigned n=0;n<4;++n)region(48+n*4,type==tag('V','C','K','1')?2:1,in.be16(16+n*2));break;
    default:throw AssetError("unsupported J3D animation block");
    }
    in.check(0,header);
    auto keys=[&](unsigned field,u32 rows,unsigned stride,unsigned components,const std::vector<u16>& counts){
        const auto at=in.be32(field);in.check(at,std::size_t(rows)*stride);
        for(u32 row=0;row<rows;++row)for(unsigned c=0;c<components;++c){
            const auto key=at+std::size_t(row)*stride+c*6;const auto count=in.be16(key),offset=in.be16(key+2),tangent=in.be16(key+4);
            if(!count)continue;
            if(count>1&&tangent>1)throw AssetError("unsupported J3D animation tangent layout");
            const auto needed=count==1?1u:u32(count)*(tangent?4:3);
            const auto values=counts[c%counts.size()];if(offset>values||needed>u32(values)-offset)throw AssetError("J3D keyframe samples exceed declared values");
        }
    };
    if(type==tag('A','N','K','1'))keys(20,u32(in.be16(12))*3,18,3,{in.be16(14),in.be16(16),in.be16(18)});
    if(type==tag('T','T','K','1')){keys(20,in.be16(12),18,3,{in.be16(14),in.be16(16),in.be16(18)});if(in.be16(52))keys(60,in.be16(52),18,3,{in.be16(54),in.be16(56),in.be16(58)});}
    if(type==tag('P','A','K','1'))keys(24,in.be16(14),24,4,{in.be16(16),in.be16(18),in.be16(20),in.be16(22)});
    if(type==tag('T','R','K','1')){keys(32,in.be16(12),28,4,{in.be16(16),in.be16(18),in.be16(20),in.be16(22)});keys(36,in.be16(14),28,4,{in.be16(24),in.be16(26),in.be16(28),in.be16(30)});}
    if(type==tag('V','C','K','1')){keys(24,in.be16(12),24,4,{in.be16(16),in.be16(18),in.be16(20),in.be16(22)});keys(28,in.be16(14),24,4,{in.be16(16),in.be16(18),in.be16(20),in.be16(22)});}
    if(type==tag('C','L','K','1'))keys(16,in.be16(12),6,1,{in.be16(14)});

    std::sort(regions.begin(),regions.end(),[](auto a,auto b){return a.offset<b.offset;});
    for(std::size_t i=0;i<regions.size();++i){
        const auto current=regions[i];
        if(current.offset<header||current.offset>in.size())throw AssetError("J3D animation offset outside block");
        auto next=i+1;while(next<regions.size()&&regions[next].offset==current.offset)++next;
        const auto end=next<regions.size()?std::size_t(regions[next].offset):in.size();
        if(end<current.offset||end>in.size())throw AssetError("J3D animation region exceeds block");
        const auto bytes=end-current.offset;
        if(current.minimum>bytes)throw AssetError("J3D animation declared array exceeds its region");
if(i&&regions[i-1].offset==current.offset){if(regions[i-1].unit!=current.unit)throw AssetError("conflicting J3D animation regions");continue;}
        if(current.unit==1)continue;
        if(current.unit==0){
            const auto names=in.subview(current.offset,bytes);const auto count=names.be16(0);names.check(0,4+std::size_t(count)*4);
            native16(out,in,current.offset);native16(out,in,current.offset+2);
            for(unsigned n=0;n<count;++n){const auto at=current.offset+4+n*4;native16(out,in,at);native16(out,in,at+2);const auto name=names.be16(6+n*4);names.check(name,1);(void)names.cstring(name,names.size()-name);}continue;
        }
        const auto stride=current.unit==9?8:current.unit;
        if(current.offset%(stride==4?4:2))throw AssetError("unaligned J3D animation numeric region");
        for(std::size_t at=current.offset;at+stride<=end;at+=stride){
            if(current.unit==4)native32(out,in,at);
            else if(current.unit==9){native16(out,in,at);native16(out,in,at+2);native32(out,in,at+4);}
            else if(current.unit==28){for(unsigned field=0;field<24;field+=2)native16(out,in,at+field);}
            else if(current.unit==8){native16(out,in,at);native16(out,in,at+2);native16(out,in,at+6);}
            else native16(out,in,at);
        }
    }
}
}
std::shared_ptr<NativeAnimationResource> native_animation_resource(ByteView source){
    source.check(0,32);if(source.be32(0)!=tag('J','3','D','1'))throw AssetError("invalid J3D animation magic");
    const auto size=source.be32(8),count=source.be32(12);source=source.subview(0,size);source.check(0,32);
    if(!count||count>(size-32)/8)throw AssetError("invalid J3D animation block count");
    auto result=std::make_shared<NativeAnimationResource>();HostAllocationScope payload;result->size=size;result->words.resize((std::size_t(size)+7)/8);
    auto* out=reinterpret_cast<u8*>(result->data());std::memcpy(out,source.data(),size);
    for(unsigned at:{0u,4u,8u,12u,28u})native32(out,source,at);
    std::size_t at=32;
    for(u32 i=0;i<count;++i){
        source.check(at,8);auto bytes=source.be32(at+4);
        if(bytes<8)throw AssetError("invalid J3D animation block size");
        // The last block of original files can claim up to 31 padding bytes past the file end.
        if(bytes>source.size()-at){
            if(i+1!=count||bytes-(source.size()-at)>31)throw AssetError("J3D animation block exceeds physical input");
            bytes=source.size()-at;
        }
        block(out+at,source.subview(at,bytes));
        std::memcpy(out+at+4,&bytes,4);
        at=assets::checked_add(at,bytes);
    }
    return result;
}
void native_animation_indices(J3DAnmVtxColor& animation,const void* data,u32 bytes,const u32 records[2],const u32 indices[2]){
    const auto* base=static_cast<const u8*>(data);
    for(unsigned group=0;group<2;++group){
        const auto count=animation.mAnmTableNum[group];
        if(records[group]>bytes||std::size_t(count)*8>bytes-records[group]||indices[group]>bytes||(indices[group]&1))throw AssetError("J3D vertex-color table exceeds block");
        u32 end=bytes;
        for(unsigned field=24;field<64;field+=4){u32 offset;std::memcpy(&offset,base+field,4);if(offset>indices[group])end=std::min(end,offset);}
        auto& native=animation.mNativeIndices[group];native.resize(count);
        for(unsigned i=0;i<count;++i){u16 length;u32 offset;std::memcpy(&length,base+records[group]+i*8,2);std::memcpy(&offset,base+records[group]+i*8+4,4);
            if(offset>(end-indices[group])/2||length>(end-indices[group])/2-offset)throw AssetError("J3D vertex-color index span exceeds block");
            native[i].mNum=length;native[i].mpData=const_cast<u8*>(base+indices[group]+std::size_t(offset)*2);
        }
        animation.mAnmVtxColorIndexData[group]=native.data();
    }
}
}
