#include "compat/native_heap.hpp"
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include <JSystem/JKernel/JKRUnitHeap.hpp>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
namespace{void require(bool ok,const char* why){if(!ok){std::fprintf(stderr,"unit heap: %s\n",why);std::abort();}}}
int main(){
    alignas(64)static u8 arena[2<<20];require(galaxy::compat::configure_heap_arena(arena,sizeof(arena)),"arena");auto* root=JKRExpHeap::createRoot(-1,false);
    for(u32 size:{4096u,8191u,65536u})for(u32 alignment:{8u,32u,256u}){
        auto* heap=JKRUnitHeap::create(24,size,alignment,root,false);require(heap,"create native unit heap");const auto initial=heap->getTotalFreeSize();
        require(heap->getMaxFreeBlock()==heap->mUnits&&heap->getFreeSize()==initial,"largest initial run address and extent");
        std::vector<void*> live;
        for(unsigned i=0;;++i){auto* p=heap->alloc(1,i&1?-int(alignment):int(alignment));if(!p)break;
            require(reinterpret_cast<uintptr_t>(p)%alignment==0,"native pointer alignment");require(std::find(live.begin(),live.end(),p)==live.end(),"no bitmap alias or duplicate live address");std::memset(p,u8(i),heap->mUnitSize);live.push_back(p);require(heap->check(),"bitmap/free-size agreement");}
        require(live.size()==heap->mUnitCount&&heap->getTotalFreeSize()==0,"every unit allocates exactly once");
        for(unsigned i=0;i<live.size();i+=2)heap->free(live[i]);
        for(unsigned i=0;i<live.size();i+=2)require(heap->alloc(1,alignment),"fragmented units reusable");
        heap->freeAll();require(heap->getTotalFreeSize()==initial,"freeAll");
        for(int direction:{int(alignment),-int(alignment)}){
            auto* p=static_cast<u8*>(heap->alloc(heap->mUnitSize*3,direction));require(p,"contiguous three-unit run");
            const auto expected=direction>0?heap->mUnits:heap->mUnits+(heap->mUnitCount-3)*heap->mUnitSize;require(p==expected,"head/tail run policy");
            for(unsigned n=0;n<3;++n)heap->free(p+n*heap->mUnitSize);require(heap->check()&&heap->getTotalFreeSize()==initial,"per-unit free semantics");
        }
        require(!heap->alloc(UINT32_MAX,alignment)&&heap->check(),"overflow/exhaustion rejected");heap->destroy();
    }
    require(!JKRUnitHeap::create(0,4096,8,root,false)&&!JKRUnitHeap::create(24,4096,3,root,false),"invalid construction");root->destroy();require(galaxy::compat::reset_heap_arena_configuration(),"teardown");std::puts("native unit heap bitmap, head/tail runs, alignment and reuse passed");
}
