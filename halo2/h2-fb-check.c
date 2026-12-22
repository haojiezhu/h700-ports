/* Synthetic exercise, no graphics hardware or game files. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static uint32_t screen[1440][720];
static uint32_t input[480][656]; /* extra padding at the end of each row */
static unsigned origin;
static int opens, invalid;

static int mock_open(const char *path, int flags) {
    assert(strcmp(path, "/dev/fb0") == 0);
    assert((flags & O_ACCMODE) == O_RDWR);
    ++opens;
    return 1001;
}
static int mock_close(int desc) {
    assert(desc == 1001);
    return 0;
}
static int mock_info(int desc, unsigned long cmd, void *arg) {
    assert(desc == 1001);
    if (cmd == FBIOGET_VSCREENINFO) {
        struct fb_var_screeninfo *mode = arg;
        *mode = (struct fb_var_screeninfo){.xres = 720,
                                           .yres = 720,
                                           .xres_virtual = 720,
                                           .yres_virtual = 1440,
                                           .yoffset = origin,
                                           .bits_per_pixel = 32,
                                           .red = {16, 8, 0},
                                           .green = {8, 8, 0},
                                           .blue = {0, 8, 0}};
        if (invalid)
            mode->red.offset = 0;
    } else {
        assert(cmd == FBIOGET_FSCREENINFO);
        *(struct fb_fix_screeninfo *)arg =
            (struct fb_fix_screeninfo){.line_length = 720 * 4, .smem_len = sizeof screen};
    }
    return 0;
}
static void *mock_map(void *addr, size_t length, int prot, int flags, int desc, off_t off) {
    assert(!invalid && desc == 1001 && !off && !addr && length == sizeof screen);
    assert((prot & PROT_WRITE) && flags == MAP_SHARED);
    return screen;
}
int __real_port_window_present(const void *a, unsigned b, unsigned c, unsigned d, unsigned e) {
    assert(a == input && b == 640 && c == 480 && d == sizeof input[0] && e == 0x12);
    return 37;
}
#define open mock_open
#define close mock_close
#define ioctl mock_info
#define mmap mock_map
#include "h2-fb.c"
#undef open
#undef close
#undef ioctl
#undef mmap
int main(int argc, char **argv) {
    assert(argc == 2);
    unsetenv("HALO2_PORT_WINDOW_STATE_FILE");
    unsetenv("HALO2_CUBEXX_VIDEO");
    assert(__wrap_port_window_present(input, 640, 480, sizeof input[0], 0x12) == 37 && !opens);
    setenv("HALO2_CUBEXX_VIDEO", "1", 1);
    invalid = !strcmp(argv[1], "reject");
    origin = !strcmp(argv[1], "front") ? 0 : 720;
    if (invalid) {
        assert(!__wrap_port_window_present(input, 640, 480, sizeof input[0], 0x12));
        assert(opens == 1);
        return 0;
    }
    if (!strcmp(argv[1], "badpitch")) {
        assert(!__wrap_port_window_present(input, 640, 480, 2556, 0x12) && !opens);
        return 0;
    }
    for (unsigned pass = 0; pass < 2; pass++) {
        for (unsigned y = 0; y < 480; y++)
            for (unsigned x = 0; x < 656; x++)
                input[y][x] = ((pass + 1) << 20) + y * 656 + x;
        assert(__wrap_port_window_present(input, 640, 480, sizeof input[0], pass ? 0x1e : 0x12));
        assert(opens == 1);
        for (unsigned y = 0; y < 1440; y++)
            for (unsigned x = 0; x < 720; x++) {
                uint32_t expected = 0;
                if (y >= origin && y < origin + 720) {
                    expected = 0xff000000u;
                    if (y >= origin + 90 && y < origin + 630)
                        expected |= input[((y - origin - 90) * 8 + 4) / 9][(x * 8 + 4) / 9];
                }
                assert(expected == screen[y][x]);
            }
    }
    return 0;
}
