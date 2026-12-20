#include "compat/native_sequence_collection.hpp"
#include "compat/native_archive.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/JAudio2/JAUSeqCollection.hpp>
#include <algorithm>
#include <vector>

namespace galaxy::compat {
void initialize_sequence_collection(JAUSeqCollection& collection, assets::ByteView source) {
    HostAllocationScope host;
    if (source.size() > native_archive_byte_limit || source.u8(0) != 'S' || source.u8(1) != 'C')
        throw assets::AssetError("invalid sequence collection header");
    const auto groups = source.be16(2);
    const auto size = source.be32(4);
    const std::size_t header = 8 + std::size_t(groups)*4;
    const auto bytes = source.subview(0,size);
    bytes.check(0,header);
    std::vector<std::uint32_t> tables;
    tables.reserve(groups);
    for (unsigned group = 0; group < groups; ++group) tables.push_back(bytes.be32(8+group*4));
    std::sort(tables.begin(),tables.end());
    tables.erase(std::unique(tables.begin(),tables.end()),tables.end());
    struct Interval { std::size_t begin, end; };
    std::vector<Interval> metadata;
    metadata.reserve(tables.size());
    std::size_t previous_end = header;
    for (auto table : tables) {
        if (table < previous_end) throw assets::AssetError("sequence collection metadata overlaps");
        const auto count = bytes.be32(table);
        const auto entries = std::size_t(table)+4;
        bytes.check(entries,std::size_t(count)*4);
        const auto end = entries+std::size_t(count)*4;
        metadata.push_back({table,end}); previous_end = end;
    }
    for (auto table : tables) {
        const auto count = bytes.be32(table);
        for (unsigned wave = 0; wave < count; ++wave) {
            const auto offset = bytes.be32(std::size_t(table)+4+std::size_t(wave)*4);
            bytes.check(offset,1);
            if (offset < header) throw assets::AssetError("sequence offset overlaps collection header");
            const auto after = std::upper_bound(metadata.begin(),metadata.end(),offset,
                [](std::size_t value,const Interval& region) { return value < region.begin; });
            if (after != metadata.begin() && offset < (after-1)->end)
                throw assets::AssetError("sequence offset overlaps metadata");
        }
    }
    collection.mGroupNum = groups;
    collection.mFileSize = size;
    collection.mCollectionData = reinterpret_cast<const JAUSeqCollectionData*>(bytes.data());
    collection.mSoundTableOffsets = reinterpret_cast<const u32*>(bytes.data()+8);
}

bool collection_sequence(const JAUSeqCollection& collection, int group, int wave, JAISeqData* output) {
    if (!output || !collection.mCollectionData || group < 0 || wave < 0 || group >= collection.mGroupNum) return false;
    const assets::ByteView bytes(collection.mCollectionData,collection.mFileSize);
    const auto table = bytes.be32(8+std::size_t(group)*4);
    if (static_cast<unsigned>(wave) >= bytes.be32(table)) return false;
    const auto offset = bytes.be32(std::size_t(table)+4+std::size_t(wave)*4);
    bytes.check(offset,1);
    // BMS jumps remain relative to the canonical collection base.
    output->set(bytes.data(),offset);
    return true;
}
}
