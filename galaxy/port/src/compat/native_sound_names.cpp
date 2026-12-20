#include <JSystem/JAudio2/JAUSoundTable.hpp>
#include "compat/native_audio_resource.hpp"
#include "compat/native_archive.hpp"
#include "assets/byte_view.hpp"
#include <map>
#include <string>
#include <vector>

namespace galaxy::compat {
struct NativeSoundNames {
    struct Group {
        JAUSoundNameTableGroup header{};
        const char* category = "";
        std::vector<const char*> items;
    };
    struct Section { std::vector<Group*> groups; };
    std::vector<Section*> sections;
    std::map<u32,Section> section_storage;
    std::map<u32,Group> group_storage;
    std::map<u32,std::string> strings;

    const Group* group(unsigned section, unsigned index) const {
        if (section >= sections.size() || !sections[section] || index >= sections[section]->groups.size()) return nullptr;
        return sections[section]->groups[index];
    }
};
}
namespace {
using galaxy::assets::AssetError;
using galaxy::assets::ByteView;
using galaxy::compat::NativeSoundNames;
class Reader {
    ByteView bytes;
    NativeSoundNames& output;
    std::size_t used_slots = 0, string_bytes = 0;
    void slots(std::size_t count) {
        if (count > bytes.size()/4-used_slots) throw AssetError("overlapping or excessive BSTN offset tables");
        used_slots += count;
    }
    const char* text(u32 at) {
        if (!at) return nullptr;
        const auto found=output.strings.find(at);
        if (found!=output.strings.end()) return found->second.c_str();
        if (at < 16) throw AssetError("BSTN string overlaps header");
        bytes.check(at,1);
        const auto value=bytes.cstring(at,bytes.size()-at);
        if (value.size()+1 > galaxy::compat::native_archive_byte_limit-string_bytes)
            throw AssetError("BSTN decoded strings exceed resource limit");
        auto result=output.strings.emplace(at,std::string(value));
        string_bytes += value.size()+1;
        return result.first->second.c_str();
    }
    NativeSoundNames::Group* group(u32 at) {
        if (!at) return nullptr;
        auto existing=output.group_storage.find(at);
        if (existing!=output.group_storage.end()) return &existing->second;
        if (at<16) throw AssetError("BSTN group overlaps header");
        const auto count=bytes.be32(at), category=bytes.be32(std::size_t(at)+4);
        if (count>65536) throw AssetError("BSTN item count exceeds sound identity");
        bytes.check(std::size_t(at)+8,std::size_t(count)*4);slots(count);
        auto& result=output.group_storage[at];
        result.header.mNumItems=count;result.header.mCategoryNameOffset=category;
        if (category) result.category=text(category);
        result.items.reserve(count);
        for (u32 i=0;i<count;++i) result.items.push_back(text(bytes.be32(std::size_t(at)+8+i*4)));
        return &result;
    }
    NativeSoundNames::Section* section(u32 at) {
        if (!at) return nullptr;
        auto existing=output.section_storage.find(at);
        if (existing!=output.section_storage.end()) return &existing->second;
        if (at<16) throw AssetError("BSTN section overlaps header");
        const auto count=bytes.be32(at);
        if (count>256) throw AssetError("BSTN group count exceeds sound identity");
        bytes.check(std::size_t(at)+4,4);bytes.check(std::size_t(at)+8,std::size_t(count)*4);slots(count);
        auto& result=output.section_storage[at];result.groups.reserve(count);
        for (u32 i=0;i<count;++i) result.groups.push_back(group(bytes.be32(std::size_t(at)+8+i*4)));
        return &result;
    }
public:
    Reader(ByteView input,NativeSoundNames& result):bytes(input),output(result){}
    void decode() {
        if (bytes.size()<16 || bytes.size()>galaxy::compat::native_archive_byte_limit || bytes.be32(0)!=0x4253544e)
            throw AssetError("invalid bounded BSTN header");
        const auto root=bytes.be32(12);
        if (root<16) throw AssetError("BSTN root overlaps header");
        const auto count=bytes.be32(root);
        if (count>256) throw AssetError("BSTN section count exceeds sound identity");
        bytes.check(std::size_t(root)+4,std::size_t(count)*4);slots(count);output.sections.reserve(count);
        for (u32 i=0;i<count;++i) output.sections.push_back(section(bytes.be32(std::size_t(root)+4+i*4)));
    }
};
}
void JAUSoundNameTable::init(const void* data,std::size_t size) {
    if (!data) {
        if (size) throw AssetError("null BSTN with nonzero extent");
        mNative.reset();return;
    }
    const auto bytes=size?ByteView(data,size):galaxy::compat::audio_resource_view(data);
    auto result=std::make_shared<NativeSoundNames>();Reader(bytes,*result).decode();mNative=std::move(result);
}
int JAUSoundNameTable::getNumGroups_inSection(u8 section) const {
    if (!mNative || section>=mNative->sections.size() || !mNative->sections[section]) return -1;
    return mNative->sections[section]->groups.size();
}
int JAUSoundNameTable::getNumItems_inGroup(u8 section,u8 index) const {
    const auto* group=mNative?mNative->group(section,index):nullptr;
    return group?static_cast<int>(group->items.size()):-1;
}
const char* JAUSoundNameTable::getName(JAISoundID id) const {
    if (id.isAnonymous()) return "<Anonymous>";
    const auto* group=mNative?mNative->group(id.getSectionID(),id.getGroupID()):nullptr;
    if (!group) return "";
    return id.getWaveID()<group->items.size()?group->items[id.getWaveID()]:nullptr;
}
const char* JAUSoundNameTable::getGroupName(JAISoundID id) const {
    const auto* group=mNative?mNative->group(id.getSectionID(),id.getGroupID()):nullptr;
    return group?group->category:"";
}
const char* JAUSoundNameTable::getItem(const JAUSoundNameTableGroup* header,int index) const {
    if (mNative && header && index>=0)
        for (const auto& entry:mNative->group_storage)
            if (&entry.second.header==header)
                return unsigned(index)<entry.second.items.size()?entry.second.items[index]:nullptr;
    return nullptr;
}
