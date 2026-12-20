#include <JSystem/JKernel/JKRUnitHeap.hpp>
#include "compat/native_heap.hpp"
#include <algorithm>
#include <climits>
#include <cstring>
#include <new>

namespace {
struct Lock { JKRHeap& heap; explicit Lock(JKRHeap& h):heap(h){heap.lock();}~Lock(){heap.unlock();} };
u8 mask(u32 index){return u8(0x80u>>(index&7));}
struct Run {s32 start=-1;u32 length=0;};
Run largest(const JKRUnitHeap& heap){
    Run result;u32 start=0,length=0;
    for(u32 i=0;i<heap.mUnitCount;++i){
        if(!heap.isUnitUsed(i)){if(!length)start=i;if(++length>result.length)result={s32(start),length};}else length=0;
    }
    return result;
}
s32 find_run(const JKRUnitHeap& heap,u32 count,bool reverse){
    if(!count)return largest(heap).length;
    Run best;u32 length=0;
    for(u32 step=0;step<heap.mUnitCount;++step){
        const auto i=reverse?heap.mUnitCount-step-1:step;
        if(!heap.isUnitUsed(i)){
            ++length;
            if(heap.mAllocMode==1&&length==count)return reverse?i:i+1-count;
        }
        if(heap.isUnitUsed(i)||step+1==heap.mUnitCount){
            const u32 start=reverse?i+(heap.isUnitUsed(i)?1:0):i+1-length-(heap.isUnitUsed(i)?1:0);
            if(length>=count){
                const auto chosen=reverse?start+length-count:start;
                if(heap.mAllocMode==1)return chosen;
                if(best.start<0||length<best.length)best={s32(chosen),length};
            }
            length=0;
        }
    }
    return best.start;
}
}
JKRUnitHeap* JKRUnitHeap::create(u32 unit,u32 size,u32 alignment,JKRHeap* parent,bool error){
    if(alignment&&(alignment&(alignment-1)))return nullptr;
    alignment=std::max<u32>(alignment?alignment:4,alignof(void*));
    if(!unit||(alignment&(alignment-1)))return nullptr;
    const std::uint64_t stride=(std::uint64_t(std::max(unit,alignment))+alignment-1)&~std::uint64_t(alignment-1);
    if(stride>INT_MAX)return nullptr;
    if(!parent)parent=sRootHeap;
    if(!parent)return nullptr;
    if(size==UINT32_MAX)size=parent->getMaxAllocatableSize(alignof(JKRUnitHeap));
    if(size<=sizeof(JKRUnitHeap))return nullptr;
    const auto possible=(std::uint64_t(size-sizeof(JKRUnitHeap))*8)/(stride*8+1);
    if(!possible)return nullptr;
    auto* memory=static_cast<u8*>(parent->alloc(size,alignof(JKRUnitHeap)));
    if(!memory)return nullptr;
    auto* bitmap=memory+sizeof(JKRUnitHeap);
    const auto bitmap_bytes=((possible+7)/8+3)&~std::uint64_t(3);
    const auto start=(reinterpret_cast<uintptr_t>(bitmap)+bitmap_bytes+alignment-1)&~uintptr_t(alignment-1);
    const auto end=reinterpret_cast<uintptr_t>(memory)+size;
    const auto count=start<end?std::min<std::uint64_t>(possible,(end-start)/stride):0;
    if(!count){parent->free(memory);return nullptr;}
    return new(memory) JKRUnitHeap(bitmap,reinterpret_cast<u8*>(start),stride,count,stride*count,alignment,parent,error);
}
JKRUnitHeap::JKRUnitHeap(u8* bitmap,u8* units,u32 stride,u32 count,u32,u32 alignment,JKRHeap* parent,bool error)
    :JKRHeap(units,stride*count,parent,error),mUnitSize(stride),mUnitCount(count),mAlignment(alignment),mBat(bitmap),mUnits(units),mTotalFreeSize(stride*count),mAllocMode(1){clearBatArea();}
JKRUnitHeap::~JKRUnitHeap(){dispose();}
void JKRUnitHeap::do_destroy(){auto* parent=getParent();this->~JKRUnitHeap();if(parent)parent->free(this);}
void JKRUnitHeap::clearBatArea(){
    std::memset(mBat,0,(mUnitCount+7)/8);
    if(mUnitCount&7)mBat[mUnitCount/8]|=u8(0xffu>>(mUnitCount&7));
}
BOOL JKRUnitHeap::isUnitUsed(int i)const{return i>=0&&u32(i)<mUnitCount&&(mBat[u32(i)/8]&mask(i));}
void JKRUnitHeap::setUnitUsed(int i){if(i>=0&&u32(i)<mUnitCount)mBat[u32(i)/8]|=mask(i);}
s32 JKRUnitHeap::find1FreeBlock(int direction){return find_run(*this,1,direction<0);}
s32 JKRUnitHeap::findFreeBlock(int direction,u32 count){return find_run(*this,count,direction<0);}
s32 JKRUnitHeap::findFreeBlock_fromHead(u32 count){return find_run(*this,count,false);}
s32 JKRUnitHeap::findFreeBlock_fromTail(u32 count){return find_run(*this,count,true);}
void* JKRUnitHeap::do_alloc(u32 size,int alignment){
    if(alignment==INT_MIN)return nullptr;
    const auto requested=u32(alignment<0?-alignment:alignment);
    if(requested&&((requested&(requested-1))||requested>mAlignment))return nullptr;
    Lock lock(*this);const auto count=(std::uint64_t(std::max<u32>(size,1))+mUnitSize-1)/mUnitSize;
    if(count>mUnitCount)return nullptr;
    const auto index=findFreeBlock(alignment,count);if(index<0)return nullptr;
    for(u32 n=0;n<count;++n)setUnitUsed(index+n);
    mTotalFreeSize-=count*mUnitSize;return indexToAddress(index);
}
void JKRUnitHeap::do_free(void* pointer){
    Lock lock(*this);const auto index=addressToIndex(pointer);
    if(isUnitUsed(index)){mBat[u32(index)/8]&=u8(~mask(index));mTotalFreeSize+=mUnitSize;}
}
void* JKRUnitHeap::indexToAddress(int index){return index>=0&&u32(index)<mUnitCount?mUnits+std::size_t(index)*mUnitSize:nullptr;}
s32 JKRUnitHeap::addressToIndex(void* pointer){
    const auto address=reinterpret_cast<uintptr_t>(pointer),base=reinterpret_cast<uintptr_t>(mUnits);
    if(address<base||address-base>=std::size_t(mUnitCount)*mUnitSize||(address-base)%mUnitSize)return -1;
    return (address-base)/mUnitSize;
}
void JKRUnitHeap::do_freeAll(){clearBatArea();mTotalFreeSize=mUnitSize*mUnitCount;}
void JKRUnitHeap::do_freeTail(){}
void JKRUnitHeap::do_fillFreeArea(){}
s32 JKRUnitHeap::do_resize(void*,u32){return -1;}
s32 JKRUnitHeap::do_getSize(void* p){return isUnitUsed(addressToIndex(p))?mUnitSize:0;}
s32 JKRUnitHeap::do_getFreeSize(){return largest(*this).length*mUnitSize;}
void* JKRUnitHeap::do_getMaxFreeBlock(){return indexToAddress(largest(*this).start);}
s32 JKRUnitHeap::do_getTotalFreeSize(){return mTotalFreeSize;}
u32 JKRUnitHeap::getHeapType(){return 'UNIT';}
bool JKRUnitHeap::check(){
    Lock lock(*this);u32 free=0;for(u32 i=0;i<mUnitCount;++i)if(!isUnitUsed(i))free+=mUnitSize;
    return free==u32(mTotalFreeSize);
}
bool JKRUnitHeap::dump(){galaxy::compat::heap_report("Unit heap: %u of %u bytes free\n",mTotalFreeSize,mUnitSize*mUnitCount);return check();}
void JKRUnitHeap::state_register(TState* state,u32 id)const{
    setState_u32ID_(state,id);setState_uUsedSize_(state,mUnitSize*mUnitCount-mTotalFreeSize);u32 sum=0;
    for(u32 i=0;i<(mUnitCount+7)/8;++i)sum=(sum*33)^mBat[i];setState_u32CheckCode_(state,sum);
}
bool JKRUnitHeap::state_compare(const TState& a,const TState& b)const{return a.getCheckCode()==b.getCheckCode()&&a.getUsedSize()==b.getUsedSize();}
