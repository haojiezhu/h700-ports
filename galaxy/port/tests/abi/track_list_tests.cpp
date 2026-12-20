#include <JSystem/JAudio2/JASTrack.hpp>
#include <Game/RhythmLib/AudMeTrack.hpp>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace {
void require(bool value,const char* message) { if(!value) { std::fprintf(stderr,"track list: %s\n",message);std::abort(); } }
template<class Track> struct Storage {
    alignas(Track) std::array<unsigned char,sizeof(Track)> bytes;
    JGadget::TLinkListNode* hook;
    Storage() {
        bytes.fill(0xa5);
        hook=new(bytes.data()+offsetof(Track,mNode)) JGadget::TLinkListNode;
    }
    ~Storage() { hook->~TLinkListNode(); }
    Track* pointer() { return reinterpret_cast<Track*>(bytes.data()); }
    void check() const {
        for(std::size_t i=0;i<bytes.size();++i)
            if(i<offsetof(Track,mNode)||i>=offsetof(Track,mNode)+sizeof(JGadget::TLinkListNode))
                require(bytes[i]==0xa5,"intrusive list must not overwrite native track state");
    }
};
}
template<class Track,class List> void verify(const char* name,unsigned console_hook) {
    std::array<Storage<Track>,3> storage;
    List list;
    for(auto& item:storage) {
        require(List::Element_toNode(item.pointer())==item.hook,"hook matches native member layout");
        require(List::Element_toValue(item.hook)==item.pointer(),"native hook resolves original object address");
        list.Push_back(item.pointer()); item.check();
    }
    require(list.size()==3,"all tracks inserted");
    unsigned index=0;
    for(auto it=list.begin();it!=list.end();++it) require(*it==storage[index++].pointer(),"insertion order and object identity");
    list.Remove(storage[1].pointer());
    auto last=list.end(); --last;
    require(list.size()==2 && *list.begin()==storage[0].pointer() && *last==storage[2].pointer(),"middle removal preserves neighbors");
    list.Push_back(storage[1].pointer());
    last=list.end(); --last;
    require(list.size()==3 && *last==storage[1].pointer(),"removed hook can be reused");
    for(auto& item:storage) { list.Remove(item.pointer());item.check(); }
    require(list.size()==0&&list.begin()==list.end(),"full removal restores empty sentinel");
    std::printf("%s native hook=%zu console hook=%u bytes=%zu list/canaries PASS\n",name,offsetof(Track,mNode),console_hook,sizeof(Track));
}

int main() {
    verify<JASTrack,JASTrack::TList::TrackList>("JASTrack",584);
    verify<AudMeTrack,AudMeTrack::TList>("AudMeTrack",384);
}
