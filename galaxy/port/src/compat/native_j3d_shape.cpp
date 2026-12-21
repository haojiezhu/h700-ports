#include "compat/native_j3d_shape.hpp"
#include "compat/native_heap.hpp"
#include <JSystem/J3DGraphBase/J3DShape.hpp>
#include <JSystem/J3DGraphBase/J3DShapeDraw.hpp>
#include "graphics/native_gx_writer.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace galaxy::compat {
void load_j3d_array_base(unsigned attribute, const void* data) {
    if (!galaxy_gx_sdk_guard()) return;
    const unsigned array = attribute==GX_VA_NBT ? 1 : attribute-GX_VA_POS;
    if (array>15) throw std::invalid_argument("invalid J3D array attribute");
    // Zero plus an index could alias a live token; the high sentinel cannot.
    const auto token = data ? galaxy_gx_array_address(array,data) : UINT32_MAX;
    galaxy_gx_write_cp(static_cast<uint8_t>(0xa0 + array), token);
}
void load_j3d_vtx_arrays(const void* pos, const void* nrm, const void* col, bool hasNBT) {
    if (!galaxy_gx_sdk_guard()) return;
    std::uint8_t buf[18];
    std::uint8_t* dst = buf;
    const auto emit = [&](unsigned array, const void* data) {
        const std::uint32_t token = data ? galaxy_gx_array_address(array, data) : UINT32_MAX;
        const std::uint32_t be = __builtin_bswap32(token);
        dst[0] = 0x08;
        dst[1] = static_cast<std::uint8_t>(0xa0 + array);
        std::memcpy(dst + 2, &be, 4);
        dst += 6;
    };
    emit(0, pos);
    if (!hasNBT) emit(1, nrm);
    emit(2, col);
    galaxy_gx_write_bytes(buf, static_cast<std::size_t>(dst - buf));
}
namespace {
constexpr std::size_t byte_limit = 32 * 1024 * 1024;
struct ShapeLayout {
    std::size_t end = 0;
    std::uint32_t vertices = 0;
};
ShapeLayout inspect(assets::ByteView input, std::uint32_t stride) {
    if (!stride || input.size() > byte_limit)
        throw assets::AssetError("invalid shape command stride/size");
    ShapeLayout result;
    for (std::size_t at = 0; at < input.size();) {
        auto command = input.u8(at++);
        if (!command)
            continue;
        switch (command & 0xf8) {
        case 0x80:
        case 0x90:
        case 0x98:
        case 0xa0:
        case 0xa8:
        case 0xb0:
        case 0xb8:
            break;
        default:
            throw assets::AssetError("unsupported command in shape vertex data");
        }
        auto count = input.be16(at);
        at += 2;
        if (count > (input.size() - at) / stride)
            throw assets::AssetError("shape vertex payload outside command list");
        at += std::size_t(count) * stride;
        result.end = at;
        result.vertices += count;
    }
    return result;
}
} // namespace
std::shared_ptr<ShapeCommands> coalesce_shape_commands(assets::ByteView input, std::uint32_t stride) {
    if (!stride || input.size() > byte_limit)
        throw assets::AssetError("invalid shape command stride/size");
    std::size_t commands=0, vertices=0;
    for(std::size_t at=0;at<input.size();){
        const auto opcode=input.u8(at++);if(!opcode)continue;
        if((opcode&7) || (opcode!=0x80 && opcode!=0x90 && opcode!=0x98 && opcode!=0xa0))return {};
        const auto count=input.be16(at);at+=2;
        input.check(at,std::size_t(count)*stride);
        if(count<3 || (opcode==0x80 && count%4) || (opcode==0x90 && count%3))return {};
        const std::size_t triangles=opcode==0x80 ? count/4*2 : opcode==0x90 ? count/3 : count-2;
        if(triangles>(byte_limit-vertices)/3)throw assets::AssetError("coalesced shape exceeds vertex budget");
        vertices+=triangles*3;++commands;at+=std::size_t(count)*stride;
    }
    const auto runs=(vertices+65534)/65535;
    if(commands<2 || runs>=commands)return {};
    if(vertices>(byte_limit-31-runs*3)/stride)throw assets::AssetError("coalesced shape exceeds command budget");
    auto result=std::make_shared<ShapeCommands>();
    HostAllocationScope payload;
    result->bytes.reserve((vertices*stride+runs*3+31)&~std::size_t{31});
    std::size_t header=0;unsigned used=0;
    const auto emit=[&](const std::uint8_t* base,unsigned a,unsigned b,unsigned c){
        if(!used || used==65535){header=result->bytes.size();result->bytes.insert(result->bytes.end(),{0x90,0,0});used=0;}
        for(auto index:{a,b,c})result->bytes.insert(result->bytes.end(),base+std::size_t(index)*stride,base+std::size_t(index+1)*stride);
        used+=3;result->bytes[header+1]=used>>8;result->bytes[header+2]=used;
    };
    for(std::size_t at=0;at<input.size();){
        const auto opcode=input.u8(at++);if(!opcode)continue;
        const auto count=input.be16(at);at+=2;const auto* base=input.data()+at;
        if(opcode==0x80)for(unsigned i=0;i<count;i+=4){emit(base,i,i+1,i+2);emit(base,i,i+2,i+3);}
        else if(opcode==0x90)for(unsigned i=0;i<count;i+=3)emit(base,i,i+1,i+2);
        else for(unsigned i=2;i<count;++i){
            if(opcode==0xa0)emit(base,0,i-1,i);
            else if(i%2)emit(base,i-2,i,i-1);
            else emit(base,i-2,i-1,i);
        }
        at+=std::size_t(count)*stride;
    }
    result->bytes.resize((result->bytes.size()+31)&~std::size_t{31});
    result->source=gx::register_bound_source(result->bytes.data(),result->bytes.size(),gx::SourceEncoding::canonical_big_endian);
    if(!result->source)throw assets::AssetError("coalesced shape GPU registration failed");
    return result;
}
void coalesce_j3d_shape(J3DShape& shape) {
    struct Descriptor:gx::MemoryReader,starlet::gx::CommandSink {
        bool copy(std::uint32_t,std::uint8_t*,std::size_t)override{return false;}
        bool draw(const starlet::gx::State&,const starlet::gx::Draw&,starlet::gx::MemoryReader&)override{return false;}
        bool bp_write(const starlet::gx::State&,std::uint8_t,std::uint32_t)override{return true;}
        bool invalidate_vertices()override{return true;}
    } descriptor;
    starlet::gx::Decoder decoder(descriptor,descriptor);
    if(!decoder.feed({shape.mVcdVatCmd,J3DShape::kVcdVatDLSize}) || !decoder.finish())
        throw assets::AssetError("invalid J3D shape vertex descriptor");
    starlet::gx::VertexLayout layout;std::string error;
    if(!decoder.state().vertex_layout(0,layout,error))throw assets::AssetError(error);
    shape.mHasCachedVcdLo = false;
    shape.mCachedVcdLo = 0;
    shape.mCachedVtxStride = layout.stride;
    if (shape.mVcdVatCmd != nullptr) {
        const std::uint8_t* p = shape.mVcdVatCmd;
        const std::size_t n = J3DShape::kVcdVatDLSize;
        for (std::size_t at = 0; at < n;) {
            const std::uint8_t op = p[at++];
            if (op == 0x00) continue;
            if (op == 0x08) {
                if (at + 5 > n) break;
                const std::uint8_t reg = p[at];
                const std::uint32_t val = (std::uint32_t{p[at + 1]} << 24) | (std::uint32_t{p[at + 2]} << 16) |
                                          (std::uint32_t{p[at + 3]} << 8) | std::uint32_t{p[at + 4]};
                if (reg == 0x50) {
                    shape.mCachedVcdLo = val;
                    shape.mHasCachedVcdLo = true;
                }
                at += 5;
            } else if (op == 0x10) {
                if (at + 4 > n) break;
                const std::uint32_t cnt = ((std::uint32_t{p[at]} << 8) | std::uint32_t{p[at + 1]}) + 1u;
                at += 4 + std::size_t{cnt} * 4u;
            } else if (op == 0x61) {
                at += 4;
            } else {
                break;
            }
        }
    }
    for(unsigned i=0;i<shape.mMtxGroupNum;++i)if(shape.mShapeDraw[i])shape.mShapeDraw[i]->coalesce(layout.stride);
}

struct InstancedShapeCache {
    bool eligible = false;
    std::uint32_t stride = 0;
    std::uint32_t triVerts = 0;
    std::uint32_t maxBatch = 0;
    std::vector<std::uint8_t> triBytes;
    std::array<InstancedShapeDL, 9> dls{}; // slots for count = 2..10
};

std::shared_ptr<InstancedShapeCache> prepare_instanced_shape_cache(assets::ByteView input, std::uint32_t stride) {
    HostAllocationScope host;
    auto cache = std::make_shared<InstancedShapeCache>();
    if (!stride || input.size() == 0 || input.size() > byte_limit) return cache;
    std::size_t totalVerts = 0;
    for (std::size_t at = 0; at < input.size();) {
        const auto opcode = input.u8(at++);
        if (!opcode) continue;
        if ((opcode & 7) != 0 || (opcode != 0x80 && opcode != 0x90 && opcode != 0x98 && opcode != 0xA0)) {
            return cache;
        }
        if (at + 2 > input.size()) return cache;
        const auto count = input.be16(at);
        at += 2;
        if (std::size_t{count} * stride > input.size() - at) return cache;
        if (count < 3 || (opcode == 0x80 && (count % 4)) || (opcode == 0x90 && (count % 3))) return cache;
        const std::size_t tris = (opcode == 0x80) ? (count / 4 * 2) : (opcode == 0x90) ? (count / 3) : (count - 2);
        totalVerts += tris * 3;
        if (totalVerts > 1200) return cache;
        at += std::size_t{count} * stride;
    }
    if (totalVerts < 3) return cache;
    const std::uint32_t maxBatch = std::min<std::uint32_t>(10u, static_cast<std::uint32_t>(4800u / totalVerts));
    if (maxBatch < 2) return cache;

    cache->stride = stride;
    cache->triVerts = static_cast<std::uint32_t>(totalVerts);
    cache->maxBatch = maxBatch;
    cache->triBytes.resize(totalVerts * stride);
    std::uint8_t* dst = cache->triBytes.data();
    auto emit_tri = [&](const std::uint8_t* base, unsigned a, unsigned b, unsigned c) {
        std::memcpy(dst, base + std::size_t{a} * stride, stride);
        dst += stride;
        std::memcpy(dst, base + std::size_t{b} * stride, stride);
        dst += stride;
        std::memcpy(dst, base + std::size_t{c} * stride, stride);
        dst += stride;
    };
    for (std::size_t at = 0; at < input.size();) {
        const auto opcode = input.u8(at++);
        if (!opcode) continue;
        const auto count = input.be16(at);
        at += 2;
        const auto* base = input.data() + at;
        if (opcode == 0x80) {
            for (unsigned i = 0; i < count; i += 4) {
                emit_tri(base, i, i + 1, i + 2);
                emit_tri(base, i, i + 2, i + 3);
            }
        } else if (opcode == 0x90) {
            for (unsigned i = 0; i < count; i += 3) {
                emit_tri(base, i, i + 1, i + 2);
            }
        } else {
            for (unsigned i = 2; i < count; ++i) {
                if (opcode == 0xA0) emit_tri(base, 0, i - 1, i);
                else if (i % 2) emit_tri(base, i - 2, i, i - 1);
                else emit_tri(base, i - 2, i - 1, i);
            }
        }
        at += std::size_t{count} * stride;
    }
    cache->eligible = true;
    return cache;
}

std::uint32_t instanced_shape_max_batch(const InstancedShapeCache* cache) noexcept {
    return (cache && cache->eligible) ? cache->maxBatch : 0u;
}

const InstancedShapeDL* get_instanced_shape_dl(InstancedShapeCache* cache, std::uint32_t count) {
    if (!cache || !cache->eligible || count < 2 || count > cache->maxBatch) return nullptr;
    auto& dl = cache->dls[count - 2];
    if (dl.source) return &dl;
    HostAllocationScope host;
    const std::uint32_t stride = cache->stride;
    const std::uint32_t triVerts = cache->triVerts;
    const std::uint32_t outVerts = count * triVerts;
    const std::size_t rawBytes = 3u + std::size_t{outVerts} * (stride + 1u);
    const std::size_t paddedBytes = (rawBytes + 31u) & ~std::size_t{31};
    dl.bytes.assign(paddedBytes, 0u);
    std::uint8_t* dst = dl.bytes.data();
    dst[0] = 0x90;
    dst[1] = static_cast<std::uint8_t>(outVerts >> 8);
    dst[2] = static_cast<std::uint8_t>(outVerts);
    dst += 3;
    const std::uint8_t* const srcBase = cache->triBytes.data();
    for (std::uint32_t k = 0; k < count; ++k) {
        const std::uint8_t mtxIdx = static_cast<std::uint8_t>(k * 3u);
        const std::uint8_t* src = srcBase;
        for (std::uint32_t v = 0; v < triVerts; ++v) {
            *dst++ = mtxIdx;
            std::memcpy(dst, src, stride);
            dst += stride;
            src += stride;
        }
    }
    dl.source = gx::register_bound_source(dl.bytes.data(), dl.bytes.size(),
                                          gx::SourceEncoding::canonical_big_endian);
    if (!dl.source) {
        dl.bytes.clear();
        return nullptr;
    }
    return &dl;
}
std::uint32_t shape_vertex_count(assets::ByteView input, std::uint32_t stride) {
    return inspect(input, stride).vertices;
}
std::shared_ptr<ShapeCommands> add_shape_texture_matrix(assets::ByteView input, std::uint32_t stride,
                                                        std::uint32_t offset, std::uint32_t base) {
    const auto layout = inspect(input, stride);
    if (offset > stride || layout.end + layout.vertices > byte_limit - 31)
        throw assets::AssetError("invalid expanded shape command size/offset");
    auto result = std::make_shared<ShapeCommands>();
    HostAllocationScope payload;
    result->bytes.resize(std::max(std::size_t{32}, (layout.end + layout.vertices + 31) & ~std::size_t{31}));
    auto *out = result->bytes.data();
    for (std::size_t at = 0; at < layout.end;) {
        const auto command = input.u8(at);
        if (!command) {
            *out++ = 0;
            ++at;
            continue;
        }
        const auto count = input.be16(at + 1);
        std::memcpy(out, input.data() + at, 3);
        out += 3;
        at += 3;
        for (unsigned v = 0; v < count; ++v) {
            const auto *vertex = input.data() + at;
            std::memcpy(out, vertex, offset);
            out += offset;
            *out++ = static_cast<std::uint8_t>(base + *vertex);
            std::memcpy(out, vertex + offset, stride - offset);
            out += stride - offset;
            at += stride;
        }
    }
    result->source = gx::register_bound_source(result->bytes.data(), result->bytes.size(),
                                               gx::SourceEncoding::canonical_big_endian);
    if (!result->source)
        throw assets::AssetError("expanded shape command GPU registration failed");
    return result;
}
} // namespace galaxy::compat
