#include <Game/Speaker/SpkData.hpp>
#include "compat/native_audio_resource.hpp"
#include <Game/Speaker/SpkTable.hpp>
#include <Game/Speaker/SpkWave.hpp>
#include "assets/byte_view.hpp"
#include "compat/native_archive.hpp"
#include <climits>
#include <stdexcept>

namespace {
galaxy::assets::ByteView resource(const void* data){
    return galaxy::compat::audio_resource_view(data);
}
}
SpkTable::SpkTable():mInitialized(false),mResourceCount(0),mParameters(nullptr),mNames(nullptr){}
void SpkTable::setResource(void* data){
    const auto bytes=resource(data);
    const auto count=bytes.be32(0),parameters=bytes.be32(4),names=bytes.be32(8);
    if(count>INT_MAX||bytes.be32(12))throw galaxy::assets::AssetError("invalid serialized speaker table");
    bytes.check(parameters,std::size_t(count)*8);bytes.check(names,std::size_t(count)*4);
    std::vector<SpkParameters> native(count);std::vector<std::string> storage(count);std::vector<const char*> pointers(count);
    for(std::size_t i=0;i<count;++i){
        const auto at=parameters+i*8;
        native[i]={bytes.be16(at),bytes.u8(at+2),bytes.u8(at+3),bytes.be16(at+4),bytes.be16(at+6)};
        const auto name=bytes.be32(names+i*4);bytes.check(name,1);storage[i]=bytes.cstring(name,bytes.size()-name);pointers[i]=storage[i].c_str();
    }
    mNativeParameters=std::move(native);mNativeNameStorage=std::move(storage);mNativeNames=std::move(pointers);
    mResourceCount=count;mParameters=mNativeParameters.data();mNames=mNativeNames.data();mInitialized=true;
}
SpkWave::SpkWave():mResource(nullptr){}
void SpkWave::setResource(void* data){
    const auto source=resource(data);const auto bytes=source.subview(0,source.be32(0));const auto count=bytes.be32(4);
    bytes.check(8,std::size_t(count)*4);
    std::vector<WaveData> waves(count);std::vector<std::vector<s16>> samples(count);
    for(std::size_t i=0;i<count;++i){
        const auto at=bytes.be32(8+i*4);bytes.check(at,12);
        const auto size=bytes.be32(at),start=bytes.be32(at+4),end=bytes.be32(at+8);
        if(size>INT_MAX||(size&1)||((start!=UINT32_MAX||end!=UINT32_MAX)&&(start>=end||end>size/2)))
            throw galaxy::assets::AssetError("invalid speaker wave length or loop");
        const auto pcm=bytes.subview(std::size_t(at)+12,size);samples[i].resize(size/2);
        for(std::size_t n=0;n<samples[i].size();++n){const auto value=pcm.be16(n*2);samples[i][n]=value<0x8000?value:int(value)-65536;}
        waves[i]={size,start,end,samples[i].data()};
    }
    // mResource is an identity only, not a relocated wire image.
    mNativeWaves=std::move(waves);mNativeSamples=std::move(samples);mResource=data;
}
WaveData* SpkWave::getWaveData(s32 index) const{
    if(index<0||std::size_t(index)>=mNativeWaves.size())throw std::out_of_range("speaker wave index");
    return const_cast<WaveData*>(&mNativeWaves[index]);
}
s32 SpkWave::getWaveSize(s32 index)const{return mResource?getWaveData(index)->mSize:0;}
u32 SpkWave::getLoopStartPos(s32 index)const{return mResource?getWaveData(index)->mLoopStartPos:0;}
u32 SpkWave::getLoopEndPos(s32 index)const{return mResource?getWaveData(index)->mLoopEndPos:0;}
s16* SpkWave::getWave(s32 index)const{return mResource?getWaveData(index)->mWave:nullptr;}

void SpkData::loadTable(u16 id) {
    if (!mArchive) throw galaxy::assets::AssetError("speaker archive is missing");
    const auto bytes = galaxy::compat::original_archive_resource(*mArchive, id);
    galaxy::compat::AudioResourceScope scope(bytes);
    mTable.setResource(const_cast<u8*>(bytes.data()));
}
void SpkData::loadWave(u16 id) {
    if (!mArchive) throw galaxy::assets::AssetError("speaker archive is missing");
    const auto bytes = galaxy::compat::original_archive_resource(*mArchive, id);
    galaxy::compat::AudioResourceScope scope(bytes);
    mWave.setResource(const_cast<u8*>(bytes.data()));
}
