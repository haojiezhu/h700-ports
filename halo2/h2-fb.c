/* Optional presenter for the Knulli RG CubeXX framebuffer.
 * The caller owns the display for the lifetime of the process.
 * Keep its current mode and pan origin. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
static int fd = -1, failed;
static unsigned char *fb;
static struct fb_var_screeninfo v;
static struct fb_fix_screeninfo f;
static unsigned xmap[720];
static uint32_t row[720];
static int state(int good, const char *msg) {
    const char *file = getenv("HALO2_PORT_WINDOW_STATE_FILE");
    FILE *out = file ? fopen(file, "w") : NULL;
    if (out) {
        fprintf(out, "%s: %s\n", good ? "open" : "none", msg);
        fclose(out);
    }
    fprintf(stderr, "CubeXX window: %s\n", msg);
    if (!good) {
        failed = 1;
        if (fd >= 0) {
            close(fd);
            fd = -1;
        }
    }
    return good;
}
static int init(void) {
    fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f))
        return state(0, "framebuffer query failed");
    if (v.xres != 720 || v.yres != 720 || v.xoffset || v.yoffset > 720 ||
        v.yres_virtual < 720 + v.yoffset || v.bits_per_pixel != 32 || v.red.offset != 16 ||
        v.green.offset != 8 || v.blue.offset || v.red.length != 8 || v.green.length != 8 ||
        v.blue.length != 8 || f.line_length != 2880 || f.smem_len < (720 + v.yoffset) * 2880 ||
        f.smem_len > 32u * 1024 * 1024)
        return state(0, "unexpected mode");
    fb = mmap(NULL, f.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fb == MAP_FAILED)
        return state(0, "framebuffer map failed");
    for (unsigned x = 0; x < 720; x++)
        xmap[x] = (x * 640 + 320) / 720;
    for (unsigned x = 0; x < 720; x++)
        row[x] = 0xff000000u;
    for (unsigned y = 0; y < 720; y++)
        if (y < 90 || y >= 630)
            memcpy(fb + (v.yoffset + y) * 2880, row, 2880);
    return state(1, "720x720 BGRA, 640x480 source scaled to 720x540");
}
int __real_port_window_present(const void *, unsigned, unsigned, unsigned, unsigned);
int __wrap_port_window_present(const void *frame, unsigned w, unsigned h, unsigned pitch, unsigned format) {
    const char *enable = getenv("HALO2_CUBEXX_VIDEO");
    if (!enable || strcmp(enable, "1"))
        return __real_port_window_present(frame, w, h, pitch, format);
    if (failed)
        return 0;
    if (!frame || ((uintptr_t)frame & 3u) || (pitch & 3u) || w != 640 || h != 480 || pitch < 2560 ||
        pitch > 8192 || (format != 0x12 && format != 0x1e))
        return state(0, "unexpected frame");
    if (!fb && !init())
        return 0;
    for (unsigned y = 0; y < 540; y++) {
        const uint32_t *in = (const uint32_t *)((const char *)frame + pitch * ((y * 480 + 240) / 540));
        for (unsigned x = 0; x < 720; x++)
            row[x] = in[xmap[x]] | 0xff000000;
        memcpy(fb + (v.yoffset + 90 + y) * 2880, row, 2880);
    }
    return 1;
}
