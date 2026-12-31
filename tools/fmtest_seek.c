// SPDX-License-Identifier: Apache-2.0
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define FM_IOC_MAGIC 0xf5
struct fm_tune_parm { uint8_t err, band, space, hilo; uint16_t freq; };
struct fm_seek_parm { uint8_t err, band, space, hilo, seekdir, seekth; uint16_t freq; };
#define FM_IOCTL_POWERUP _IOWR(FM_IOC_MAGIC, 0, struct fm_tune_parm*)
#define FM_IOCTL_POWERDOWN _IOWR(FM_IOC_MAGIC, 1, int32_t*)
#define FM_IOCTL_TUNE _IOWR(FM_IOC_MAGIC, 2, struct fm_tune_parm*)
#define FM_IOCTL_SEEK _IOWR(FM_IOC_MAGIC, 3, struct fm_seek_parm*)
#define FM_IOCTL_MUTE _IOWR(FM_IOC_MAGIC, 6, uint32_t*)

static int do_seek(int fd, uint16_t start, uint8_t dir, uint8_t th) {
    struct fm_seek_parm sp;
    memset(&sp, 0, sizeof(sp));
    sp.band = 1; sp.space = 1; sp.seekdir = dir; sp.seekth = th; sp.freq = start;
    errno = 0;
    int ret = ioctl(fd, FM_IOCTL_SEEK, &sp);
    printf("SEEK start=%u dir=%u th=%u ret=%d errno=%d -> freq=%u err=%u\n",
           start, dir, th, ret, errno, sp.freq, sp.err);
    return ret;
}

int main(void) {
    int fd = open("/dev/fm", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open"); return 1; }
    struct fm_tune_parm tp;
    memset(&tp, 0, sizeof(tp));
    tp.band = 1; tp.space = 1; tp.freq = 9750;
    printf("POWERUP=%d\n", ioctl(fd, FM_IOCTL_POWERUP, &tp));
    uint32_t mute = 0;
    ioctl(fd, FM_IOCTL_MUTE, &mute);

    uint16_t starts[] = {8750, 9000, 9500, 9700, 9800, 10000, 10500};
    for (unsigned i = 0; i < sizeof(starts)/sizeof(starts[0]); i++) {
        do_seek(fd, starts[i], 0, 4);
    }
    for (unsigned i = 0; i < sizeof(starts)/sizeof(starts[0]); i++) {
        do_seek(fd, starts[i], 1, 4);
    }
    // Continuous upward scan using +10 after each result (device dir=1 is up)
    printf("--- continuous scan (dir=1) ---\n");
    uint16_t cur = 8750;
    for (int i = 0; i < 40 && cur <= 10800; i++) {
        struct fm_seek_parm sp;
        memset(&sp, 0, sizeof(sp));
        sp.band = 1; sp.space = 1; sp.seekdir = 1; sp.seekth = 4; sp.freq = cur;
        errno = 0;
        int ret = ioctl(fd, FM_IOCTL_SEEK, &sp);
        printf("scan from=%u ret=%d errno=%d -> freq=%u\n", cur, ret, errno, sp.freq);
        if (ret < 0 || sp.freq == 0 || sp.freq < cur || sp.freq > 10800) break;
        cur = sp.freq + 10;
    }
    int32_t mode = 0;
    ioctl(fd, FM_IOCTL_POWERDOWN, &mode);
    close(fd);
    return 0;
}
