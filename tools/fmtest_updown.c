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
#define FM_IOCTL_RDS_ONOFF _IOWR(FM_IOC_MAGIC, 18, uint16_t*)

static int seek_one(int fd, uint16_t start, uint8_t dir) {
    struct fm_seek_parm sp;
    memset(&sp, 0, sizeof(sp));
    sp.band = 1; sp.space = 1; sp.seekdir = dir; sp.seekth = 4; sp.freq = start;
    errno = 0;
    int ret = ioctl(fd, FM_IOCTL_SEEK, &sp);
    printf("  seek start=%u dir=%u ret=%d errno=%d -> freq=%u\n", start, dir, ret, errno, sp.freq);
    return ret < 0 ? -1 : (int)sp.freq;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    int fd = open("/dev/fm", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open"); return 1; }
    struct fm_tune_parm tp;
    memset(&tp, 0, sizeof(tp));
    tp.band = 1; tp.space = 1; tp.freq = 9750;
    printf("POWERUP=%d\n", ioctl(fd, FM_IOCTL_POWERUP, &tp));
    uint32_t mute = 0; ioctl(fd, FM_IOCTL_MUTE, &mute);
    uint16_t rds = 0; ioctl(fd, FM_IOCTL_RDS_ONOFF, &rds);

    for (int dir = 0; dir <= 1; dir++) {
        printf("--- pass dir=%d ---\n", dir);
        uint16_t cur = 8750;
        for (int i = 0; i < 12 && cur <= 10800; i++) {
            int f = seek_one(fd, cur, (uint8_t)dir);
            if (f <= 0 || f < cur || f > 10800) break;
            cur = (uint16_t)(f + 10);
        }
    }
    int32_t mode = 0; ioctl(fd, FM_IOCTL_POWERDOWN, &mode);
    close(fd);
    return 0;
}
