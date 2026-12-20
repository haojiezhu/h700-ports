#include <JSystem/J3DGraphAnimator/J3DMtxBuffer.hpp>
#include <JSystem/J3DGraphAnimator/J3DJointTree.hpp>

#include <cmath>
#include <cstring>

namespace {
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
}

void J3DMtxBuffer::calcWeightEnvelopeMtx() {
    unsigned cursor = 0;
    for (unsigned envelope = 0; envelope < mJointTree->getWEvlpMtxNum(); ++envelope) {
        auto& scale_flag = mpEvlpScaleFlagArr[envelope];
        scale_flag = 1;
        Mtx accumulated{};
        const unsigned count = mJointTree->getWEvlpMixMtxNum(envelope);
        unsigned influence = 0;
        do {
            const auto joint = mJointTree->getWEvlpMixMtxIndex()[cursor];
            const f32 weight = mJointTree->getWEvlpMixWeight()[cursor++];
            Mtx product;
            envelope_product(mpAnmMtx[joint], mJointTree->getInvJointMtx(joint), product);
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned column = 0; column < 4; ++column)
                    accumulated[row][column] = std::fma(product[row][column], weight, accumulated[row][column]);
                std::memcpy(mpWeightEvlpMtx[envelope][row], accumulated[row], sizeof(f32) * 2);
            }
            scale_flag &= mpScaleFlagArr[joint];
        } while (++influence < count);
        for (unsigned row = 0; row < 3; ++row)
            std::memcpy(mpWeightEvlpMtx[envelope][row] + 2, accumulated[row] + 2, sizeof(f32) * 2);
    }
}

void J3DPSMtxArrayConcat(Mtx left, Mtx source, Mtx destination, u32 count) {
    auto* inputs = reinterpret_cast<Mtx*>(source);
    auto* outputs = reinterpret_cast<Mtx*>(destination);
    for (u32 index = 0; index < count; ++index)
        PSMTXConcat(left, inputs[index], outputs[index]);
}
