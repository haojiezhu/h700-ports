#include <Game/AudioLib/AudSoundNameConverter.hpp>
#include <algorithm>
#include <cstring>
#include <numeric>
#include <stdexcept>

void AudSoundNameConverter::initNativeIndex() {
    if (mNumNameDatas<0 || mNumNameDatas!=mNumItems) throw std::runtime_error("incomplete native sound-name index");
    std::vector<u32> order(mNumNameDatas);
    std::iota(order.begin(),order.end(),0);
    std::sort(order.begin(),order.end(),[this](u32 a,u32 b){
        const auto left=mSoundNameData[a].mHash,right=mSoundNameData[b].mHash;
        return left<right || (left==right && a<b);
    });
    mNativeIndex=std::move(order);
}
JAISoundID AudSoundNameConverter::getSoundID(const char* name,u32 hash) const {
    if (!name) return JAISoundID(UINT32_MAX);
    auto found=std::lower_bound(mNativeIndex.begin(),mNativeIndex.end(),hash,
        [this](u32 index,u32 key){return mSoundNameData[index].mHash<key;});
    for (;found!=mNativeIndex.end() && mSoundNameData[*found].mHash==hash;++found)
        if (!std::strcmp(name,mSoundNameData[*found].mName)) return mSoundNameData[*found].mID;
    return JAISoundID(UINT32_MAX);
}
