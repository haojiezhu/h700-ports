#include <JSystem/JAudio2/JAUSoundTable.hpp>
#include "assets/byte_view.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_audio_resource.hpp"
#include <map>
#include <vector>

namespace galaxy::compat {
struct NativeSoundTable {
    struct Item {
        u8 kind = 0;
        JAUSoundTableItem header{};
        JAUSoundTableSe se{};
        JAUSoundTableBgm bgm{};
        JAUSoundTableStream stream{};
        const char* path = nullptr;
        void* data() {
            switch (kind) {
            case 0x50: return &se;
            case 0x60: return &bgm;
            case 0x70: return &stream;
            default: return &header;
            }
        }
    };
    struct Slot { u8 type = 0; Item* item = nullptr; };
    struct Group { JAUSoundTableGroup header{}; std::vector<Slot> items; };
    struct Section { std::vector<Group*> groups; };
    std::vector<u8> resource;
    std::vector<Section*> sections;
    std::map<u32,Section> section_storage;
    std::map<u32,Group> group_storage;
    std::map<u32,Item> item_storage;
    const Group* group(unsigned section,unsigned index) const {
        if (section>=sections.size() || !sections[section] || index>=sections[section]->groups.size()) return nullptr;
        return sections[section]->groups[index];
    }
    const Slot* slot(JAISoundID id) const {
        if (id.isAnonymous()) return nullptr;
        const auto* g=group(id.getSectionID(),id.getGroupID());
        return g && id.getWaveID()<g->items.size() ? &g->items[id.getWaveID()] : nullptr;
    }
};
}
namespace {
using galaxy::assets::AssetError;
using galaxy::assets::ByteView;
using galaxy::compat::NativeSoundTable;
class Reader {
    ByteView bytes;
    NativeSoundTable& output;
    std::size_t slots = 0, payload = sizeof(NativeSoundTable);
    void charge(std::size_t count) {
        if (count>galaxy::compat::native_archive_byte_limit-payload) throw AssetError("BST native metadata limit");
        payload+=count;
    }
    void table(u32 at,std::size_t prefix,u32 count,u32 maximum) {
        if (at<16 || count>maximum) throw AssetError("invalid BST table location or count");
        bytes.check(at,prefix);bytes.check(std::size_t(at)+prefix,std::size_t(count)*4);
        if (count>bytes.size()/4-slots) throw AssetError("BST offset work exceeds input extent");
        slots+=count;
    }
    NativeSoundTable::Item* item(u32 at,u8 kind) {
        if (!at) return nullptr;
        auto found=output.item_storage.find(at);
        if (found!=output.item_storage.end()) {
            if (found->second.kind!=kind) throw AssetError("conflicting BST item types");
            return &found->second;
        }
        if (at<16 || (kind!=0x40 && kind!=0x50 && kind!=0x60 && kind!=0x70))
            throw AssetError("unsupported BST item type or location");
        bytes.check(at,kind==0x40?4:kind==0x50?6:8);
        charge(sizeof(NativeSoundTable::Item));
        auto& result=output.item_storage[at];result.kind=kind;
        const auto priority=bytes.u8(at),volume=bytes.u8(at+1);
        const auto resource=bytes.be16(at+2);
        result.header.mPriority=priority;result.header.mVolume=volume;result.header.mResourceId=resource;
        if (kind==0x50) {
            result.se.mPriority=priority;result.se.mVolume=volume;result.se.mAudibleSw=resource;
            result.se.mSoundSw=bytes.be16(at+4);
        } else if (kind==0x60) {
            result.bgm.mPriority=priority;result.bgm.mVolume=volume;result.bgm.mResourceId=resource;
            result.bgm.mChordResId=bytes.be16(at+4);result.bgm.mSoundSw=bytes.be16(at+6);
        } else if (kind==0x70) {
            result.stream.mPriority=priority;result.stream.mVolume=volume;result.stream.mChannelCtrl=resource;
            const auto text=bytes.be32(at+4);result.stream.mStreamFileNameOffset=text;
            if (text<16) throw AssetError("BST stream filename overlaps header");
            bytes.check(text,1);bytes.cstring(text,bytes.size()-text);
            result.path=reinterpret_cast<const char*>(output.resource.data()+text);
        }
        return &result;
    }
    NativeSoundTable::Group* group(u32 at) {
        if (!at) return nullptr;
        const auto found=output.group_storage.find(at);
        if (found!=output.group_storage.end()) return &found->second;
        const auto count=bytes.be32(at);table(at,8,count,65536);
        charge(sizeof(NativeSoundTable::Group)+std::size_t(count)*sizeof(NativeSoundTable::Slot));
        auto& result=output.group_storage[at];result.header.mNumItems=count;
        result.header.mGlobalOffset=bytes.be32(at+4);result.items.reserve(count);
        for (u32 i=0;i<count;++i) {
            const auto word=bytes.be32(std::size_t(at)+8+i*4);
            result.items.push_back({u8(word>>24),item(word&0xffffff,u8((word>>24)&0xf0))});
        }
        return &result;
    }
    NativeSoundTable::Section* section(u32 at) {
        if (!at) return nullptr;
        const auto found=output.section_storage.find(at);
        if (found!=output.section_storage.end()) return &found->second;
        const auto count=bytes.be32(at);table(at,4,count,256);
        charge(sizeof(NativeSoundTable::Section)+std::size_t(count)*sizeof(NativeSoundTable::Group*));
        auto& result=output.section_storage[at];result.groups.reserve(count);
        for (u32 i=0;i<count;++i) result.groups.push_back(group(bytes.be32(std::size_t(at)+4+i*4)));
        return &result;
    }
public:
    Reader(ByteView input,NativeSoundTable& result):bytes(input),output(result) {}
    void decode() {
        if (bytes.size()<16 || bytes.size()>galaxy::compat::native_archive_byte_limit || bytes.be32(0)!=0x42535420)
            throw AssetError("invalid bounded BST header");
        charge(bytes.size());output.resource.assign(bytes.data(),bytes.data()+bytes.size());
        const auto root=bytes.be32(12),count=bytes.be32(root);table(root,4,count,256);
        charge(std::size_t(count)*sizeof(NativeSoundTable::Section*));output.sections.reserve(count);
        for (u32 i=0;i<count;++i) output.sections.push_back(section(bytes.be32(std::size_t(root)+4+i*4)));
    }
};
}
void JAUSoundTable::init(const void* data,std::size_t size) {
    if (!data) {
        if (size) throw AssetError("null BST source has nonzero extent");
        mNative.reset();return;
    }
    const auto bytes=size?ByteView(data,size):galaxy::compat::audio_resource_view(data);
    auto result=std::make_shared<NativeSoundTable>();Reader(bytes,*result).decode();mNative=std::move(result);
}
u8 JAUSoundTable::getTypeID(JAISoundID id) const {
    const auto* slot=mNative?mNative->slot(id):nullptr;
    return slot?slot->type:u8(-1);
}
void* JAUSoundTable::getData(JAISoundID id) const {
    const auto* slot=mNative?mNative->slot(id):nullptr;
    return slot && slot->item?slot->item->data():nullptr;
}
const JAUSoundTableItem* JAUSoundTable::getHeader(JAISoundID id) const {
    const auto* slot=mNative?mNative->slot(id):nullptr;
    return slot && slot->item?&slot->item->header:nullptr;
}
const char* JAUSoundTable::getStreamFilePath(JAISoundID id) const {
    const auto* slot=mNative?mNative->slot(id):nullptr;
    return slot && slot->item && (slot->type&0xf0)==0x70?slot->item->path:nullptr;
}
int JAUSoundTable::getNumGroups_inSection(u8 section) const {
    return mNative && section<mNative->sections.size() && mNative->sections[section] ?
        static_cast<int>(mNative->sections[section]->groups.size()):-1;
}
int JAUSoundTable::getNumItems_inGroup(u8 section,u8 index) const {
    const auto* group=mNative?mNative->group(section,index):nullptr;
    return group?static_cast<int>(group->items.size()):-1;
}
void* JAUSoundTable::getItem(const JAUSoundTableGroup* header,int index) const {
    if (mNative && header && index>=0) for (const auto& entry:mNative->group_storage) {
        if (&entry.second.header==header && unsigned(index)<entry.second.items.size()) {
            auto* item=entry.second.items[index].item;return item?item->data():nullptr;
        }
    }
    return nullptr;
}
const void* JAUSoundTable::getResource() const {return mNative?mNative->resource.data():nullptr;}
