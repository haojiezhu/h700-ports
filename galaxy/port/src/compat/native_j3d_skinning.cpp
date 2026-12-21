#include <JSystem/J3DGraphAnimator/J3DMtxBuffer.hpp>
#include <JSystem/J3DGraphAnimator/J3DJointTree.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace {
#if defined(__aarch64__)
inline float32x4_t neon_mtx_row_mul(float32x4_t row, float32x4_t b0, float32x4_t b1, float32x4_t b2,
                                    float32x4_t final_scale) noexcept {
    float32x4_t v = vmulq_laneq_f32(b0, row, 0);
    v = vfmaq_laneq_f32(v, b1, row, 1);
    v = vfmaq_laneq_f32(v, b2, row, 2);
    const float32x4_t v_hi = vfmaq_f32(v, final_scale, row);
    return vcombine_f32(vget_low_f32(v), vget_high_f32(v_hi));
}
inline float32x4_t neon_mtx_concat_row(float32x4_t row, float32x4_t b0, float32x4_t b1, float32x4_t b2,
                                       float32x4_t final_scale) noexcept {
    float32x4_t v = vmulq_laneq_f32(b0, row, 0);
    v = vfmaq_laneq_f32(v, b1, row, 1);
    v = vfmaq_laneq_f32(v, b2, row, 2);
    const float32x4_t v_hi = vfmaq_laneq_f32(v, final_scale, row, 3);
    return vcombine_f32(vget_low_f32(v), vget_high_f32(v_hi));
}
#else
void envelope_product(const Mtx world, const Mtx inverse, Mtx result) {
    for (unsigned row = 0; row < 3; ++row) for (unsigned column = 0; column < 4; ++column) {
        f32 value = inverse[0][column] * world[row][0];
        value = std::fma(inverse[1][column], world[row][1], value);
        value = std::fma(inverse[2][column], world[row][2], value);
        // This PPC path multiplies the final (0,1) lane by (world.z,translation).
        if (column >= 2) value = std::fma(column == 3 ? 1.0f : 0.0f, world[row][column], value);
        result[row][column] = value;
    }
}
#endif
}

void J3DMtxBuffer::calcWeightEnvelopeMtx() {
    const unsigned envelopeCount = mJointTree->getWEvlpMtxNum();
    if (envelopeCount == 0) return;
    const u8* const mixNums = mJointTree->mWEvlpMixMtxNum;
    const u16* const mixIndices = mJointTree->getWEvlpMixMtxIndex();
    const f32* const mixWeights = mJointTree->getWEvlpMixWeight();
    const Mtx* const invJointMtx = mJointTree->mInvJointMtx;
    const Mtx* const anmMtx = mpAnmMtx;
    const u8* const scaleFlags = mpScaleFlagArr;
    u8* const evlpScaleFlags = mpEvlpScaleFlagArr;
    Mtx* const weightEvlpMtx = mpWeightEvlpMtx;
    unsigned cursor = 0;
#if defined(__aarch64__)
    static constexpr float kFinalScale[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const float32x4_t final_scale = vld1q_f32(kFinalScale);
    for (unsigned envelope = 0; envelope < envelopeCount; ++envelope) {
        u8 scale_flag = 1;
        float32x4_t acc0 = vdupq_n_f32(0.0f);
        float32x4_t acc1 = vdupq_n_f32(0.0f);
        float32x4_t acc2 = vdupq_n_f32(0.0f);
        const unsigned count = mixNums[envelope];
        unsigned influence = 0;
        do {
            const auto joint = mixIndices[cursor];
            const f32 weight = mixWeights[cursor++];
            const float32x4_t inv0 = vld1q_f32(invJointMtx[joint][0]);
            const float32x4_t inv1 = vld1q_f32(invJointMtx[joint][1]);
            const float32x4_t inv2 = vld1q_f32(invJointMtx[joint][2]);
            const float32x4_t w0 = vld1q_f32(anmMtx[joint][0]);
            const float32x4_t w1 = vld1q_f32(anmMtx[joint][1]);
            const float32x4_t w2 = vld1q_f32(anmMtx[joint][2]);
            const float32x4_t p0 = neon_mtx_row_mul(w0, inv0, inv1, inv2, final_scale);
            const float32x4_t p1 = neon_mtx_row_mul(w1, inv0, inv1, inv2, final_scale);
            const float32x4_t p2 = neon_mtx_row_mul(w2, inv0, inv1, inv2, final_scale);
            const float32x4_t wv = vdupq_n_f32(weight);
            acc0 = vfmaq_f32(acc0, p0, wv);
            acc1 = vfmaq_f32(acc1, p1, wv);
            acc2 = vfmaq_f32(acc2, p2, wv);
            scale_flag &= scaleFlags[joint];
        } while (++influence < count);
        evlpScaleFlags[envelope] = scale_flag;
        vst1q_f32(weightEvlpMtx[envelope][0], acc0);
        vst1q_f32(weightEvlpMtx[envelope][1], acc1);
        vst1q_f32(weightEvlpMtx[envelope][2], acc2);
    }
#else
    for (unsigned envelope = 0; envelope < envelopeCount; ++envelope) {
        u8 scale_flag = 1;
        Mtx accumulated{};
        const unsigned count = mixNums[envelope];
        unsigned influence = 0;
        do {
            const auto joint = mixIndices[cursor];
            const f32 weight = mixWeights[cursor++];
            Mtx product;
            envelope_product(anmMtx[joint], invJointMtx[joint], product);
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned column = 0; column < 4; ++column)
                    accumulated[row][column] = std::fma(product[row][column], weight, accumulated[row][column]);
            }
            scale_flag &= scaleFlags[joint];
        } while (++influence < count);
        evlpScaleFlags[envelope] = scale_flag;
        std::memcpy(weightEvlpMtx[envelope], accumulated, sizeof(Mtx));
    }
#endif
}

void J3DPSMtxArrayConcat(Mtx left, Mtx source, Mtx destination, u32 count) {
    if (count == 0) return;
    auto* inputs = reinterpret_cast<Mtx*>(source);
    auto* outputs = reinterpret_cast<Mtx*>(destination);
#if defined(__aarch64__)
    const auto leftAddr = reinterpret_cast<std::uintptr_t>(left);
    const auto outBegin = reinterpret_cast<std::uintptr_t>(outputs);
    const auto outEnd = outBegin + std::size_t{count} * sizeof(Mtx);
    if (leftAddr + sizeof(Mtx) <= outBegin || leftAddr >= outEnd) {
        static constexpr float kFinalScale[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        const float32x4_t final_scale = vld1q_f32(kFinalScale);
        const float32x4_t a0 = vld1q_f32(left[0]);
        const float32x4_t a1 = vld1q_f32(left[1]);
        const float32x4_t a2 = vld1q_f32(left[2]);
        for (u32 index = 0; index < count; ++index) {
            if (index + 1 < count) {
                __builtin_prefetch(&inputs[index + 1], 0, 1);
            }
            const float32x4_t b0 = vld1q_f32(inputs[index][0]);
            const float32x4_t b1 = vld1q_f32(inputs[index][1]);
            const float32x4_t b2 = vld1q_f32(inputs[index][2]);
            const float32x4_t r0 = neon_mtx_concat_row(a0, b0, b1, b2, final_scale);
            const float32x4_t r1 = neon_mtx_concat_row(a1, b0, b1, b2, final_scale);
            const float32x4_t r2 = neon_mtx_concat_row(a2, b0, b1, b2, final_scale);
            vst1q_f32(outputs[index][0], r0);
            vst1q_f32(outputs[index][1], r1);
            vst1q_f32(outputs[index][2], r2);
        }
        return;
    }
#endif
    for (u32 index = 0; index < count; ++index)
        PSMTXConcat(left, inputs[index], outputs[index]);
}

void J3DPSMtxIndexedArrayConcat(const Mtx left, const Mtx* source, const u16* indices, Mtx* destination, u32 count) {
    if (count == 0) return;
#if defined(__aarch64__)
    const auto leftAddr = reinterpret_cast<std::uintptr_t>(left);
    const auto outBegin = reinterpret_cast<std::uintptr_t>(destination);
    const auto outEnd = outBegin + std::size_t{count} * sizeof(Mtx);
    if (leftAddr + sizeof(Mtx) <= outBegin || leftAddr >= outEnd) {
        static constexpr float kFinalScale[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        const float32x4_t final_scale = vld1q_f32(kFinalScale);
        const float32x4_t a0 = vld1q_f32(left[0]);
        const float32x4_t a1 = vld1q_f32(left[1]);
        const float32x4_t a2 = vld1q_f32(left[2]);
        for (u32 index = 0; index < count; ++index) {
            if (index + 1 < count) {
                __builtin_prefetch(&source[indices[index + 1]], 0, 1);
            }
            const Mtx& src = source[indices[index]];
            const float32x4_t b0 = vld1q_f32(src[0]);
            const float32x4_t b1 = vld1q_f32(src[1]);
            const float32x4_t b2 = vld1q_f32(src[2]);
            const float32x4_t r0 = neon_mtx_concat_row(a0, b0, b1, b2, final_scale);
            const float32x4_t r1 = neon_mtx_concat_row(a1, b0, b1, b2, final_scale);
            const float32x4_t r2 = neon_mtx_concat_row(a2, b0, b1, b2, final_scale);
            vst1q_f32(destination[index][0], r0);
            vst1q_f32(destination[index][1], r1);
            vst1q_f32(destination[index][2], r2);
        }
        return;
    }
#endif
    for (u32 index = 0; index < count; ++index) {
        PSMTXConcat(left, source[indices[index]], destination[index]);
    }
}
