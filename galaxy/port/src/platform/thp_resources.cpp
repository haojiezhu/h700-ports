// THP metadata and audio come from starlet::thp. Its header goes first, types only: Petari's
// declares the SDK's THP calls with its own types.
#define STARLET_SDK_TYPES_ONLY
#include "starlet/thp/thp.hpp"
#undef STARLET_SDK_TYPES_ONLY
#include "platform/thp_resources.hpp"
#include "compat/native_heap.hpp"
#include <cstring>

namespace galaxy::platform {
namespace {
namespace sdk = starlet::sdk;
static_assert(sizeof(THPHeader) == sizeof(sdk::THPHeader) && sizeof(THPFrameCompInfo) == sizeof(sdk::THPFrameCompInfo) &&
                  sizeof(THPVideoInfo) == sizeof(sdk::THPVideoInfo) && sizeof(THPAudioInfo) == sizeof(sdk::THPAudioInfo),
              "Petari's THP types match Starlet's");
static_assert(thp_audio_sample_limit == starlet::thp::audio_sample_limit);
template <class To, class From> To same(const From& from) {
    static_assert(sizeof(To) == sizeof(From));
    To to;
    std::memcpy(&to, &from, sizeof to);
    return to;
}
template <class F> auto asset(F f) -> decltype(f()) {
    try {
        return f();
    } catch (const starlet::thp::Error& error) {
        throw assets::AssetError(error.what());
    }
}
} // namespace
THPHeader read_thp_header(assets::ByteView b, std::uint64_t file_bytes) {
    return asset([&] { return same<THPHeader>(starlet::thp::read_header(b.data(), b.size(), file_bytes)); });
}
THPFrameCompInfo read_thp_components(assets::ByteView b) {
    return asset([&] { return same<THPFrameCompInfo>(starlet::thp::read_components(b.data(), b.size())); });
}
THPVideoInfo read_thp_video_info(assets::ByteView b) {
    return asset([&] { return same<THPVideoInfo>(starlet::thp::read_video_info(b.data(), b.size())); });
}
THPAudioInfo read_thp_audio_info(assets::ByteView b) {
    return asset([&] { return same<THPAudioInfo>(starlet::thp::read_audio_info(b.data(), b.size())); });
}
std::array<std::uint32_t, 16> read_thp_frame_sizes(assets::ByteView b, const THPFrameCompInfo& c, unsigned tracks) {
    return asset([&] { return starlet::thp::read_frame_sizes(b.data(), b.size(), same<sdk::THPFrameCompInfo>(c), tracks); });
}
unsigned decode_thp_audio(assets::ByteView source, std::int16_t* output, std::size_t capacity, unsigned max_samples, bool planar) {
    compat::HostAllocationScope host;
    return asset([&] { return starlet::thp::decode_audio(source.data(), source.size(), output, capacity, max_samples, planar); });
}
} // namespace galaxy::platform
