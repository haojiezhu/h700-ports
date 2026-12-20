#include "platform/sdl_video_output.hpp"
#include "compat/native_heap.hpp"
#include "starlet/gx/gles/renderer.hpp"
#include "graphics/native_gx_sdk.hpp"
#include <SDL.h>
#include <stdexcept>

namespace galaxy::platform {
SdlVideoOutput::SdlVideoOutput(SDL_Window *window, starlet::gx::GlesRenderer &renderer)
    : window_(window), renderer_(renderer) {
    if (!window)
        throw std::invalid_argument("native VI needs an SDL window");
}
void SdlVideoOutput::retrace(const VideoOutput &output) {
    galaxy::compat::HostAllocationScope host;
    SDL_Event event;
    while (SDL_PollEvent(&event))
        if (event.type == SDL_QUIT)
            throw std::runtime_error("native SDL window closed");
    int width = 0, height = 0;
    SDL_GL_GetDrawableSize(window_, &width, &height);
    starlet::gx::FramebufferView frame;
    const bool black = !output.configured || output.black;
    if (!black) {
        if (output.mode.aa || output.mode.field_rendering)
            throw std::runtime_error("native VI AA/field rendering is not implemented");
        frame = gx::bound_framebuffer(output.framebuffer);
        if (frame.width != output.mode.fbWidth || frame.height != output.mode.xfbHeight)
            throw std::runtime_error("native XFB copy extent does not match VI mode");
    }
    if (renderer_.present_framebuffer(frame, width, height, black))
        SDL_GL_SwapWindow(window_);
}
} // namespace galaxy::platform
