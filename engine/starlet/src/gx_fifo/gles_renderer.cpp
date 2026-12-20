#include "starlet/gx_fifo/gles_renderer.hpp"

#include <cstdio>

namespace starlet::gx_fifo {

void GlesBackend::draw(const gx::State& state, const gx::Draw& draw, gx::MemoryReader& memory) {
    renderer_.draw_direct(state, draw, memory, cmpr_);
}

void GlesBackend::wait_until_idle() { renderer_.wait_until_idle(); }

void GlesBackend::copy_display(const gx::DisplayCopy& copy, std::uint8_t* destination, std::size_t bytes) {
    renderer_.copy_display(copy, destination, bytes);
}

void GlesBackend::copy_texture(const gx::TextureCopy& copy, std::uint8_t* destination, std::size_t bytes, std::uint32_t address) {
    renderer_.copy_texture_resident(copy, destination, bytes, address);
}
void GlesBackend::copy_texture_with_contents(const gx::TextureCopy& copy, std::uint8_t* destination, std::size_t bytes,
                                             std::uint32_t address, const std::uint8_t* contents) {
    renderer_.copy_texture_known(copy, destination, bytes, address, contents);
}

std::uint32_t GlesBackend::peek_depth(int x, int y) { return renderer_.peek_depth(x, y); }
std::uint32_t GlesBackend::peek_color(int x, int y) { return renderer_.peek_color(x, y); }

bool GlesBackend::resident_in(const void* data, std::size_t bytes) const { return renderer_.resident_in(data, bytes); }
void GlesBackend::before_dma_read(const void* data, std::size_t bytes) { renderer_.before_dma_read(data, bytes); }
void GlesBackend::before_dma_write(const void* data, std::size_t bytes) { renderer_.before_dma_write(data, bytes); }
void GlesBackend::write_back(std::uint32_t address, std::size_t bytes, bool on) { renderer_.write_back(address, bytes, on); }
std::uint64_t GlesBackend::write_backs_issued() const { return renderer_.write_backs_issued(); }
bool GlesBackend::land_write_backs(std::uint64_t through, bool wait) { return renderer_.land_write_backs(through, wait); }

int GlesBackend::snapshot_efb(const gx::EfbRegion& region) { return renderer_.snapshot_efb(region); }
int GlesBackend::snapshot_efb_exact(const gx::EfbRegion& region) { return renderer_.snapshot_efb_exact(region); }
bool GlesBackend::snapshot_ready(int index) const { return renderer_.snapshot_ready(index); }
void GlesBackend::wait_snapshot(int index) { renderer_.wait_snapshot(index); }
bool GlesBackend::peek_depth_snapshot(int index, int x, int y, std::uint32_t& value) const {
    return renderer_.peek_depth_snapshot(index, x, y, value);
}
bool GlesBackend::peek_color_snapshot(int index, int x, int y, std::uint32_t& value) const {
    return renderer_.peek_color_snapshot(index, x, y, value);
}
void GlesBackend::select_snapshot(int index) { renderer_.select_snapshot(index); }
void GlesBackend::release_snapshot(int index) { renderer_.release_snapshot(index); }
void GlesBackend::retain_snapshot(int index) { renderer_.retain_snapshot(index); }
int GlesBackend::request_depth_readback() { return renderer_.request_depth_readback(); }
bool GlesBackend::depth_readback_value(int handle, int x, int y, std::uint32_t& value) const {
    return renderer_.depth_readback_value(handle, x, y, value);
}
void GlesBackend::wait_depth_readback(int handle) { renderer_.wait_depth_readback(handle); }
void GlesBackend::release_depth_readback(int handle) { renderer_.release_depth_readback(handle); }

void GlesBackend::set_frame_ahead(bool ahead) { renderer_.set_frames_in_flight(ahead ? 2 : 1); }

bool GlesBackend::present(const gx::FramebufferView& frame, int drawable_width, int drawable_height, bool black) {
    return renderer_.present_framebuffer(frame, drawable_width, drawable_height, black);
}

std::vector<std::uint8_t> GlesBackend::readback() { return renderer_.readback(); }

void GlesBackend::print_stats(const GpuCounters& gpu) {
    const auto s = renderer_.stats();
    std::printf("gpu: %u retraces, presented=%d xfb=%p known=%d, draws %llu, display copies %llu, texture copies %llu (merged %llu), "
                "presentations %llu, programs %llu, decoded %llu bytes; direct draws %llu zero-area %llu culled %llu unready %llu "
                "submissions %llu batched %llu instanced %llu skipped %u; program waits %llu/%llu/%llu/%llu/%llu "
                "(33/67/133/267 ms/longer) max %llu ms, GL-thread links %llu max %llu ms; resident copies %llu hits %llu "
                "crops %llu palettes %llu materialized %llu written back %llu dropped %llu waited %llu (GL %llu + %llu ms) known %llu overwritten by DMA %llu settled DMA %llu; batched with zero alpha %llu, vertex fog %llu; uniform blocks %llu shared %llu bytes %llu; "
                "peeks %llu live %llu waited %llu snapshots refused %llu region misses %llu late %llu; stream reused %llu updated %llu verified %llu; state hits %llu misses %llu; state reused %llu raster hits %llu texture plan hits %llu; state snapshots %llu bytes %llu; program hits %llu misses %llu; vertex bytes %llu; texture upload bytes rgba8 %llu r8 %llu rg8 %llu rgb565 %llu rgb5a1 %llu astc4x4 %llu\n",
                gpu.retraces, gpu.presented, gpu.frame_buffer, gpu.known_frame_buffer, (unsigned long long)s.draws,
                (unsigned long long)s.display_copies, (unsigned long long)s.texture_copies, (unsigned long long)s.merged_copies,
                (unsigned long long)s.presentations, (unsigned long long)s.shader_compiles,
                (unsigned long long)gpu.decoded_bytes, (unsigned long long)s.direct.draws,
                (unsigned long long)s.direct.zero_area, (unsigned long long)s.direct.culled_draws,
                (unsigned long long)s.direct.unready_draws, (unsigned long long)s.direct.submissions,
                (unsigned long long)s.direct.batched_draws, (unsigned long long)s.direct.instanced_draws, gpu.skipped_draws,
                (unsigned long long)s.direct.program_waits[0], (unsigned long long)s.direct.program_waits[1],
                (unsigned long long)s.direct.program_waits[2], (unsigned long long)s.direct.program_waits[3],
                (unsigned long long)s.direct.program_waits[4], (unsigned long long)s.direct.program_wait_max_ms,
                (unsigned long long)s.direct.fallback_links, (unsigned long long)s.direct.fallback_link_max_ms,
                (unsigned long long)s.direct.resident_copies, (unsigned long long)s.direct.resident_hits,
                (unsigned long long)s.direct.resident_crops, (unsigned long long)s.direct.resident_palettes,
                (unsigned long long)s.direct.materialized,
                (unsigned long long)s.write_backs, (unsigned long long)s.write_backs_dropped, (unsigned long long)s.write_back_waits,
                (unsigned long long)(s.write_back_issue_us / 1000), (unsigned long long)(s.write_back_copy_us / 1000), (unsigned long long)s.known_copies,
                (unsigned long long)s.direct.dma_overwritten, (unsigned long long)s.direct.dma_settled,
                (unsigned long long)s.direct.zero_alpha_draws,
                (unsigned long long)s.direct.vertex_fog_draws, (unsigned long long)s.direct.uniform_blocks,
                (unsigned long long)s.direct.shared_blocks, (unsigned long long)s.direct.uniform_bytes,
                (unsigned long long)s.peeks, (unsigned long long)s.live_peeks, (unsigned long long)s.peek_waits,
                (unsigned long long)s.refused_snapshots, (unsigned long long)s.region_misses, (unsigned long long)gpu.late_reads,
                (unsigned long long)s.direct.stream_reuses, (unsigned long long)s.direct.stream_updates,
                (unsigned long long)s.direct.stream_verified, (unsigned long long)s.direct.state_hits,
                (unsigned long long)s.direct.state_misses, (unsigned long long)s.direct.state_reuses,
                (unsigned long long)s.direct.raster_plan_hits, (unsigned long long)s.direct.texture_plan_hits,
                (unsigned long long)s.direct.raster_snapshots,
                (unsigned long long)s.direct.state_snapshot_bytes,
                (unsigned long long)s.direct.program_hits,
                (unsigned long long)s.direct.program_misses, (unsigned long long)s.direct.vertex_bytes,
                (unsigned long long)s.direct.texture_upload_bytes[static_cast<std::size_t>(gx::GlesTextureFormat::rgba8)],
                (unsigned long long)s.direct.texture_upload_bytes[static_cast<std::size_t>(gx::GlesTextureFormat::r8)],
                (unsigned long long)s.direct.texture_upload_bytes[static_cast<std::size_t>(gx::GlesTextureFormat::rg8)],
                (unsigned long long)s.direct.texture_upload_bytes[static_cast<std::size_t>(gx::GlesTextureFormat::rgb565)],
                (unsigned long long)s.direct.texture_upload_bytes[static_cast<std::size_t>(gx::GlesTextureFormat::rgb5_a1)],
                (unsigned long long)s.direct.texture_upload_bytes[static_cast<std::size_t>(gx::GlesTextureFormat::astc_4x4)]);
}

}
