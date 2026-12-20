// THP video frames decode in starlet::thp; this keeps the decoder's state off the game's heaps and
// reports failures as asset errors, as the patched player expects.
#define STARLET_SDK_TYPES_ONLY
#include "starlet/thp/thp.hpp"
#undef STARLET_SDK_TYPES_ONLY
#include "platform/thp_video_decoder.hpp"
#include "compat/native_heap.hpp"

namespace galaxy::platform {
struct ThpVideoDecoder::Impl {
    starlet::thp::VideoDecoder decoder;
};
ThpVideoDecoder::ThpVideoDecoder() {
    compat::HostAllocationScope host;
    impl_ = std::make_unique<Impl>();
}
ThpVideoDecoder::~ThpVideoDecoder() {
    compat::HostAllocationScope host;
    impl_.reset();
}
void ThpVideoDecoder::reset() { impl_->decoder.reset(); }
void ThpVideoDecoder::decode(assets::ByteView source, unsigned width, unsigned height, std::array<ThpPlane, 3> planes) {
    compat::HostAllocationScope host;
    try {
        impl_->decoder.decode(source.data(), source.size(), width, height,
                              {{{planes[0].data, planes[0].size}, {planes[1].data, planes[1].size}, {planes[2].data, planes[2].size}}});
    } catch (const starlet::thp::Error& error) {
        throw assets::AssetError(error.what());
    }
}
} // namespace galaxy::platform
