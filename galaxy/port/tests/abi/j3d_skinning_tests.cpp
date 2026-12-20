#include <JSystem/J3DGraphAnimator/J3DMtxBuffer.hpp>
#include <JSystem/J3DGraphAnimator/J3DJointTree.hpp>
#include <JSystem/J3DGraphBase/J3DTevs.hpp>
#include <JSystem/JKernel/JKRExpHeap.hpp>
#include "compat/native_heap.hpp"

#undef gx
#include "graphics/native_gx_sdk.hpp"
#include "starlet/gx/texture.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
void require(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "%s\n", message); std::abort(); }
}
void near(f32 actual, long double expected, const char* message) {
    require(std::isfinite(actual) && std::fabs(actual - expected) <= 1e-5L + std::fabs(expected) * 1e-6L, message);
}
void reference_concat(const Mtx left, const Mtx right, Mtx output) {
    Mtx result;
    for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column) {
        long double value = column == 3 ? left[row][3] : 0;
        for (unsigned k = 0; k < 3; ++k) value += static_cast<long double>(left[row][k]) * right[k][column];
        result[row][column] = static_cast<f32>(value);
    }
    std::memcpy(output, result, sizeof(result));
}
void matrix_near(const Mtx actual, const Mtx expected, const char* message) {
    for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column)
        near(actual[row][column], expected[row][column], message);
}
struct Fixture {
    J3DJointTree tree;
    J3DMtxBuffer buffer;
    std::array<Mtx, 3> animated{}, inverse{};
    std::array<Mtx, 5> output{};
    std::array<u8, 3> counts{1, 2, 3}, scale_flags{1, 1, 1};
    std::array<u16, 6> indices{2, 0, 1, 1, 2, 0};
    std::array<f32, 6> weights{1, .25f, .75f, .5f, 0, -.25f};
    std::array<u8, 5> envelope_flags{0xa5, 0xcc, 0xcc, 0xcc, 0x5a};
    Fixture() {
        require(!buffer.mJointTree && !buffer.mpAnmMtx && !buffer.mpWeightEvlpMtx && buffer.mMtxNum == 1,
                "actual J3DMtxBuffer initialization");
        for (unsigned joint = 0; joint < 3; ++joint) for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column) {
            animated[joint][row][column] = float((joint + 1) * (row + 1)) + float(column) - 2;
            inverse[joint][row][column] = column == 3 ? float(int(joint) - int(row)) :
                row == column ? float(joint + 1) : .25f * float(int(row) - int(column));
        }
        for (auto& matrix : output) for (auto& row : matrix) for (auto& value : row) value = 12345;
        tree.mJointNum = 3; tree.mWEvlpMtxNum = 3;
        tree.mWEvlpMixMtxNum = counts.data(); tree.mWEvlpMixMtxIndex = indices.data();
        tree.mWEvlpMixWeight = weights.data(); tree.mInvJointMtx = inverse.data();
        buffer.mJointTree = &tree; buffer.mpAnmMtx = animated.data(); buffer.mpScaleFlagArr = scale_flags.data();
        buffer.mpWeightEvlpMtx = output.data() + 1; buffer.mpEvlpScaleFlagArr = envelope_flags.data() + 1;
    }
    void check() {
        const auto before_animated = animated, before_inverse = inverse;
        buffer.calcWeightEnvelopeMtx();
        unsigned cursor = 0;
        for (unsigned envelope = 0; envelope < tree.mWEvlpMtxNum; ++envelope) {
            const unsigned count = counts[envelope] ? counts[envelope] : 1;
            u8 flag = 1;
            for (unsigned influence = 0; influence < count; ++influence) flag &= scale_flags[indices[cursor + influence]];
            require(buffer.getEnvScaleFlag(envelope) == flag, "envelope flags must bitwise-AND every influence");
            for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column) {
                long double expected = 0;
                for (unsigned influence = 0; influence < count; ++influence) {
                    const auto joint = indices[cursor + influence];
                    long double product = column == 3 ? animated[joint][row][3] : 0;
                    for (unsigned k = 0; k < 3; ++k)
                        product += static_cast<long double>(animated[joint][row][k]) * inverse[joint][k][column];
                    expected += product * weights[cursor + influence];
                }
                near(buffer.mpWeightEvlpMtx[envelope][row][column], expected, "weighted affine matrix sum");
            }
            cursor += count;
        }
        for (unsigned edge : {0u, 4u}) for (const auto& row : output[edge]) for (auto value : row)
            require(value == 12345, "envelope matrix canary");
        require(envelope_flags.front() == 0xa5 && envelope_flags.back() == 0x5a, "envelope flag canary");
        require(std::memcmp(before_animated.data(), animated.data(), sizeof(animated)) == 0 &&
                std::memcmp(before_inverse.data(), inverse.data(), sizeof(inverse)) == 0, "envelope altered input matrices");
    }
};
void default_texture() {
    using namespace galaxy::gx;
    using namespace starlet::gx;
    struct Sink : CommandSink {
        bool draw(const State&,const Draw&,MemoryReader&) override { return false; }
        bool bp_write(const State&,std::uint8_t,std::uint32_t) override { return true; }
        bool invalidate_vertices() override { return true; }
    } sink;
    for(unsigned lifetime=0;lifetime<2;++lifetime) {
        NativeGx context(sink);NativeGxBinding binding(context);
        for(unsigned repeat=0;repeat<2;++repeat) {
            j3dSys.reinitTexture();GXFlush();require(context.finish(),"J3D default texture stream");
            require(context.source_count()==1 && context.source_bytes()==32,"one complete retained J3D IA8 tile");
            for(unsigned map=0;map<8;++map) {
                auto image=capture_texture(context.state(),map,context);require(bool(image),"bounded J3D texture slot");
                require(image.snapshot->descriptor().width==4 && image.snapshot->descriptor().height==4,"J3D texture geometry");
                for(auto value:image.snapshot->levels()[0].rgba)require(value==0,"original transparent black J3D default tile");
            }
        }
    }
}
void matrix_sources() {
    using namespace galaxy::gx;
    using namespace starlet::gx;
    struct Sink : CommandSink {
        bool draw(const State&,const Draw&,MemoryReader&) override { return false; }
        bool bp_write(const State&,std::uint8_t,std::uint32_t) override { return true; }
        bool invalidate_vertices() override { return true; }
    } sink;
    void* arena=nullptr;require(!posix_memalign(&arena,64,4*1024*1024),"matrix arena");
    require(galaxy::compat::configure_heap_arena(arena,4*1024*1024),"matrix arena configuration");
    auto* root=JKRExpHeap::createRoot(1,false);require(root,"matrix root");
    auto* scene=JKRExpHeap::create(2*1024*1024,root,false);require(scene,"matrix scene");
    J3DModelData model;model.getJointTree().mDrawMtxData.mEntryNum=2;
    const auto initial_free=scene->getFreeSize();
    for(unsigned repeat=0;repeat<3;++repeat) {
        NativeGx context(sink);NativeGxBinding binding(context);
        galaxy::compat::HeapAllocationScope game(scene);
        auto* buffer=new J3DMtxBuffer;
        require(buffer->createDoubleDrawMtx(&model,2)==kJ3DError_Success &&
            buffer->mNativeMatrixCount==2 && buffer->mNativeViewCount==2,"actual draw-matrix allocation bounds");
        for(unsigned slot=0;slot<2;++slot)for(unsigned view=0;view<2;++view) {
            auto* positions=buffer->mpDrawMtxArr[slot][view];auto* normals=buffer->mpNrmMtxArr[slot][view];
            for(unsigned matrix=0;matrix<2;++matrix)for(unsigned row=0;row<3;++row) {
                for(unsigned col=0;col<4;++col) positions[matrix][row][col]=slot*1000+view*100+matrix*10+row+col*.125f;
                for(unsigned col=0;col<3;++col) normals[matrix][row][col]=-positions[matrix][row][col];
            }
        }
        auto verify=[&] {
            buffer->bindNativeSources(buffer->getNrmMtxPtr());
            GXSetArray(GX_POS_MTX_ARRAY,buffer->getDrawMtxPtr(),sizeof(Mtx));
            GXSetArray(GX_NRM_MTX_ARRAY,buffer->getNrmMtxPtr(),sizeof(Mtx33));
            j3dSys.loadPosMtxIndx(0,1);j3dSys.loadNrmMtxIndx(0,1);GXFlush();
            require(context.finish(),"actual indexed matrix commands");
            for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col) {
                u32 bits;std::memcpy(&bits,&buffer->getDrawMtxPtr()[1][row][col],4);
                require(context.state().xf(row*4+col)==bits,"native float position matrix indexed upload");
            }
            for(unsigned row=0;row<3;++row)for(unsigned col=0;col<3;++col) {
                u32 bits;std::memcpy(&bits,&buffer->getNrmMtxPtr()[1][row][col],4);
                require(context.state().xf(0x400+row*3+col)==bits,"native float normal matrix indexed upload");
            }
        };
        for(unsigned view=0;view<2;++view) {
            buffer->mCurrentViewNo=view;verify();verify();buffer->swapDrawMtx();buffer->swapNrmMtx();verify();
            buffer->getDrawMtxPtr()[1][0][3]+=17.25f;verify();
        }
        require(context.source_count()==8 && context.source_bytes()==4*2*(sizeof(Mtx)+sizeof(Mtx33)),"two slots and views registered once");
        auto* a=new J3DMtxBuffer;auto* b=new J3DMtxBuffer;a->setNoUseDrawMtx();b->setNoUseDrawMtx();
        a->bindNativeSources(a->getNrmMtxPtr());b->bindNativeSources(b->getNrmMtxPtr());
        require(context.source_count()==10,"static fallback matrices shared across models");
        delete a;require(context.source_count()==10,"shared fallback remains until last owner");
        delete b;require(context.source_count()==8,"last fallback owner releases leases");
        {
            // Mario's models bind one model's extra matrix buffers with smaller matrix counts.
            J3DModelData single;single.getJointTree().mDrawMtxData.mEntryNum=1;
            auto* storage=new (0x20) Mtx[64];
            for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col)storage[1][row][col]=row*4+col+.5f;
            auto* owner=new J3DMtxBuffer;auto* user=new J3DMtxBuffer;
            require(owner->createDoubleDrawMtx(&model,1)==kJ3DError_Success&&user->createDoubleDrawMtx(&single,1)==kJ3DError_Success,
                    "extra matrix buffer users");
            owner->reserveNativeMatrices(storage,64*sizeof(Mtx));
            user->mpDrawMtxArr[1][0]=storage;user->bindNativeSources(user->getNrmMtxPtr());
            owner->mpDrawMtxArr[1][0]=storage;owner->bindNativeSources(owner->getNrmMtxPtr());
            require(context.error()==NativeError::none&&context.source_count()==11,"smaller matrix counts share the reserved buffer");
            GXSetArray(GX_POS_MTX_ARRAY,storage,sizeof(Mtx));j3dSys.loadPosMtxIndx(0,1);GXFlush();
            require(context.finish(),"indexed load from the reserved buffer");
            for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col) {
                u32 bits;std::memcpy(&bits,&storage[1][row][col],4);
                require(context.state().xf(row*4+col)==bits,"reserved buffer matrix upload");
            }
            delete user;delete owner;require(context.source_count()==8,"reserved buffer released with its users");
            delete[] storage;
        }
        scene->freeAll();
        require(context.source_count()==0 && context.source_bytes()==0 && scene->getFreeSize()==initial_free,"scene disposal releases all matrix leases and host payloads");
    }
    scene->destroy();root->destroy();std::free(arena);
}
void normal_matrix_paths() {
    J3DJointTree tree;
    J3DMtxBuffer buffer;
    std::array<u8,4> flags{0,1,0,1};
    std::array<u16,4> indices{0,0,1,1};
    std::array<u8,2> scales{1,0}, envelope_scales{1,0};
    tree.mDrawMtxData.mEntryNum=4;
    tree.mDrawMtxData.mDrawMtxFlag=flags.data();
    tree.mDrawMtxData.mDrawMtxIndex=indices.data();
    std::array<Mtx,4> draw{};
    for(unsigned i=0;i<2;++i)for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col)
        draw[i][row][col]=float(100*i+10*row+col+1);
    for(unsigned i=2;i<4;++i){PSMTXIdentity(draw[i]);draw[i][0][0]=2;draw[i][1][1]=4;draw[i][2][2]=8;}
    struct Guarded { u32 before; Mtx33 normal[4];u32 after; } output{};
    output.before=0x12345678;output.after=0x90abcdef;
    for(auto& m:output.normal)for(auto& row:m)for(auto& x:row)x=12345;
    Mtx* draw_views[1]{draw.data()};Mtx33* normal_views[1]{output.normal};
    buffer.mJointTree=&tree;buffer.mpScaleFlagArr=scales.data();buffer.mpEvlpScaleFlagArr=envelope_scales.data();
    buffer.mpDrawMtxArr[1]=draw_views;buffer.mpNrmMtxArr[1]=normal_views;
    buffer.calcNrmMtx();
    for(unsigned i=0;i<4;++i)for(unsigned row=0;row<3;++row)for(unsigned col=0;col<3;++col){
        const float expected=i<2?draw[i][row][col]:row==col?1.0f/draw[i][row][col]:0.0f;
        require(output.normal[i][row][col]==expected,"actual J3D unscaled joint/envelope and inverse normal paths");
    }
    require(output.before==0x12345678&&output.after==0x90abcdef,"compact normal copy bounds");
    Mtx alias={{1,2,3,4},{5,6,7,8},{9,10,11,12}};
    const Mtx33 expected={{1,2,3},{5,6,7},{9,10,11}};
    normal_views[0]=reinterpret_cast<Mtx33*>(&alias);buffer.setNrmMtx(0,alias);
    require(!std::memcmp(&alias,expected,sizeof(expected)),"normal copy loads all source rows before overlapping stores");
}
void weighted_envelopes() {
    Fixture fixture; fixture.check();
    fixture.scale_flags = {3, 2, 0xff}; fixture.check();
    fixture.scale_flags = {1, 0, 1}; fixture.check();
    fixture.counts = {2, 1, 1}; fixture.indices = {0, 1, 2, 0, 0, 0};
    fixture.weights = {1, 0, 1, .25f, 0, 0}; fixture.check();
    require(fixture.buffer.getEnvScaleFlag(0) == 0, "zero-weight joint still affects scale flag");
    fixture.animated[0][0][3] += 17; fixture.check();
    fixture.tree.mWEvlpMtxNum = 1; fixture.counts[0] = 0; fixture.check();
    J3DJointTree empty_tree; J3DMtxBuffer empty;
    empty.mJointTree = &empty_tree; empty.calcWeightEnvelopeMtx();
    require(!empty.mpWeightEvlpMtx && !empty.mpEvlpScaleFlagArr, "zero envelopes must not access absent arrays");
}
void texture_command_indices() {
    for (u8 reg : {0x94, 0x95, 0x96, 0x97, 0xb4, 0xb5, 0xb6, 0xb7})
        for (u16 index : {0, 1, 255, 256, 65535}) {
            std::array<u8, 7> command{0xa5, 0x61, reg, 0, u8(index >> 8), u8(index), 0x5a};
            const auto original = command;
            require(isTexNoReg(command.data() + 1), "canonical texture image register detection");
            require(getTexNoReg(command.data() + 1) == index, "big-endian unaligned texture command index");
            require(command == original, "reading a texture command must not modify it");
        }
}
void envelope_alias() {
    Fixture fixture; fixture.tree.mWEvlpMtxNum = 1; fixture.counts[0] = 2;
    fixture.indices = {0, 0, 0, 0, 0, 0}; fixture.weights = {.5f, .5f, 0, 0, 0, 0};
    PSMTXIdentity(fixture.inverse[0]);
    Mtx before; std::memcpy(before, fixture.animated[0], sizeof(before));
    fixture.buffer.mpWeightEvlpMtx = fixture.animated.data();
    fixture.buffer.calcWeightEnvelopeMtx();
    for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column)
        near(fixture.animated[0][row][column], before[row][column] * (column < 2 ? .75L : 1.0L),
             "envelope alias must preserve per-influence first-pair stores and final last-pair stores");
}
void array_concat() {
    const Mtx left = {{2, -1, 3, 11}, {0, 4, -2, -7}, {1, 0, 5, 13}};
    std::array<Mtx, 9> source{}, output{}, expected{};
    for (unsigned i = 0; i < source.size(); ++i) for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column)
        source[i][row][column] = float(i * 12 + row * 4 + column + 1);
    for (u32 count : {0u, 1u, 2u, 7u}) {
        for (auto& matrix : output) for (auto& row : matrix) for (auto& value : row) value = 12345;
        for (unsigned i = 1; i <= count; ++i) reference_concat(left, source[i], expected[i]);
        Mtx mutable_left; std::memcpy(mutable_left, left, sizeof(left));
        J3DPSMtxArrayConcat(mutable_left, source[1], output[1], count);
        for (unsigned i = 1; i <= count; ++i) matrix_near(output[i], expected[i], "matrix-array affine product");
        for (unsigned edge : {0u, count + 1}) for (const auto& row : output[edge]) for (auto value : row)
            require(value == 12345, "matrix-array output canary");
        auto in_place = source;
        J3DPSMtxArrayConcat(mutable_left, in_place[1], in_place[1], count);
        for (unsigned i = 1; i <= count; ++i) matrix_near(in_place[i], expected[i], "matrix-array in-place source alias");
        require(std::memcmp(in_place[0], source[0], sizeof(Mtx)) == 0 &&
                std::memcmp(in_place[count + 1], source[count + 1], sizeof(Mtx)) == 0, "matrix-array in-place canaries");
    }
    std::array<Mtx, 2> aliased{}, sequential{};
    std::memcpy(aliased[0], left, sizeof(left));
    reference_concat(left, source[1], sequential[0]); reference_concat(sequential[0], source[2], sequential[1]);
    J3DPSMtxArrayConcat(aliased[0], source[1], aliased[0], 2);
    matrix_near(aliased[0], sequential[0], "array left alias first product");
    matrix_near(aliased[1], sequential[1], "array left operand must reload after each destination write");
    J3DPSMtxArrayConcat(nullptr, nullptr, nullptr, 0);
}
}
int main() {
    texture_command_indices(); default_texture();matrix_sources();normal_matrix_paths(); weighted_envelopes(); envelope_alias(); array_concat();
    std::puts("J3D actual-buffer weighted envelopes, scale flags and matrix-array concatenation passed");
}
