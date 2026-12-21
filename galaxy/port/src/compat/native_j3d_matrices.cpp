#include <JSystem/J3DGraphAnimator/J3DMtxBuffer.hpp>
#include "compat/native_heap.hpp"
#undef gx
#include "graphics/native_gx_sdk.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>

namespace galaxy::compat {
struct NativeMatrixSources {
    struct Range {
        const void* data;
        std::size_t bytes;
        std::shared_ptr<const gx::NativeSource> lease;
    };
    std::vector<Range> ranges;
};
}

void J3DMtxBuffer::bindNativeSources(Mtx33* normal) {
    if (!mNativeMatrixCount || mCurrentViewNo >= mNativeViewCount || !mpDrawMtxArr[1] || !normal)
        throw std::invalid_argument("invalid native J3D draw-matrix storage");
    auto* position = mpDrawMtxArr[1][mCurrentViewNo];
    if (!position) throw std::invalid_argument("missing native J3D position matrices");
    const std::size_t posBytes = std::size_t(mNativeMatrixCount) * sizeof(Mtx);
    const std::size_t nrmBytes = std::size_t(mNativeMatrixCount) * sizeof(Mtx33);
    // A held lease keeps its range registered, so binding the same arrays again needs no registry call or HostAllocationScope.
    if (mNativeSources) {
        const auto& ranges = mNativeSources->ranges;
        bool hasPos = false;
        bool hasNrm = false;
        for (const auto& range : ranges) {
            if (range.data == position && range.bytes >= posBytes) hasPos = true;
            if (range.data == normal && range.bytes >= nrmBytes) hasNrm = true;
        }
        if (hasPos && hasNrm) return;
    }
    galaxy::compat::HostAllocationScope allocation;
    if (!mNativeSources) mNativeSources = std::make_shared<galaxy::compat::NativeMatrixSources>();
    auto& ranges = mNativeSources->ranges;
    std::array<galaxy::compat::NativeMatrixSources::Range, 2> added{};
    const std::array<std::pair<const void*, std::size_t>, 2> inputs{{
        {position, posBytes},
        {normal, nrmBytes}}};
    std::size_t needed = 0;
    for (unsigned i=0;i<inputs.size();++i) {
        const auto& input = inputs[i];
        const auto found = std::find_if(ranges.begin(),ranges.end(),
            [&](const auto& range){return range.data==input.first;});
        if (found!=ranges.end() && found->bytes<input.second)
            throw std::logic_error("native J3D matrix allocation changed size");
        if (found==ranges.end()) ++needed;
        auto lease = galaxy::gx::share_bound_untracked_source(input.first,input.second,galaxy::gx::SourceEncoding::native_f32);
        if (!lease) throw std::runtime_error("native J3D matrix registration failed");
        added[i] = {input.first,input.second,std::move(lease)};
    }
    ranges.reserve(ranges.size()+needed);
    for (auto& range : added) {
        const auto found = std::find_if(ranges.begin(),ranges.end(),
            [&](const auto& existing){return existing.data==range.data;});
        if (found==ranges.end()) ranges.push_back(std::move(range));
        else found->lease = std::move(range.lease);
    }
}

void J3DMtxBuffer::reserveNativeMatrices(const void* data, std::size_t bytes) {
    galaxy::compat::HostAllocationScope allocation;
    if (!data || !bytes || bytes%sizeof(f32)) throw std::invalid_argument("invalid native J3D matrix storage");
    if (!mNativeSources) mNativeSources = std::make_shared<galaxy::compat::NativeMatrixSources>();
    auto lease = galaxy::gx::share_bound_untracked_source(data,bytes,galaxy::gx::SourceEncoding::native_f32);
    if (!lease) throw std::runtime_error("native J3D matrix reservation failed");
    auto& ranges = mNativeSources->ranges;
    const auto found = std::find_if(ranges.begin(),ranges.end(),[&](const auto& range){return range.data==data;});
    if (found==ranges.end()) ranges.push_back({data,bytes,std::move(lease)});
    else { found->bytes = std::max(found->bytes,bytes); found->lease = std::move(lease); }
}
