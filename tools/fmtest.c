// SPDX-License-Identifier: Apache-2.0
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define FM_IOC_MAGIC 0xf5

struct fm_tune_parm {
    uint8_t err;
    uint8_t band;
    uint8_t space;
    uint8_t hilo;
    uint16_t freq;
};

struct fm_seek_parm {
    uint8_t err;
    uint8_t band;
    uint8_t space;
    uint8_t hilo;
    uint8_t seekdir;
    uint8_t seekth;
    uint16_t freq;
};

#define FM_IOCTL_POWERUP _IOWR(FM_IOC_MAGIC, 0, struct fm_tune_parm*)
#define FM_IOCTL_POWERDOWN _IOWR(FM_IOC_MAGIC, 1, int32_t*)
#define FM_IOCTL_TUNE _IOWR(FM_IOC_MAGIC, 2, struct fm_tune_parm*)
#define FM_IOCTL_SEEK _IOWR(FM_IOC_MAGIC, 3, struct fm_seek_parm*)
#define FM_IOCTL_MUTE _IOWR(FM_IOC_MAGIC, 6, uint32_t*)
#define FM_IOCTL_GETCHIPID _IOWR(FM_IOC_MAGIC, 10, uint16_t*)
#define FM_IOCTL_RDS_ONOFF _IOWR(FM_IOC_MAGIC, 18, uint16_t*)
#define FM_IOCTL_SET_REGION _IOWR(FM_IOC_MAGIC, 0x48, int32_t*)
#define FM_IOCTL_SET_SCAN_STEP _IOWR(FM_IOC_MAGIC, 0x49, int32_t*)

int main(int argc, char** argv) {
    int fd = open("/dev/fm", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("open failed: %s\n", strerror(errno)); return 1; }

    uint32_t chip = 0;
    int ret = ioctl(fd, FM_IOCTL_GETCHIPID, &chip);
    printf("GETCHIPID ret=%d errno=%d chip=0x%x\n", ret, errno, chip);

    struct fm_tune_parm tp;
    memset(&tp, 0, sizeof(tp));
    tp.band = 1; tp.space = 1; tp.freq = 9750;
    errno = 0; ret = ioctl(fd, FM_IOCTL_POWERUP, &tp);
    printf("POWERUP ret=%d errno=%d err=%u band=%u space=%u freq=%u\n", ret, errno, tp.err, tp.band, tp.space, tp.freq);

    uint32_t mute = 0;
    errno = 0; ret = ioctl(fd, FM_IOCTL_MUTE, &mute);
    printf("MUTE ret=%d errno=%d\n", ret, errno);

    uint16_t rds = 0;
    errno = 0; ret = ioctl(fd, FM_IOCTL_RDS_ONOFF, &rds);
    printf("RDS_OFF ret=%d errno=%d\n", ret, errno);

    if (argc > 1 && strcmp(argv[1], "tune") == 0) {
        tp.freq = 9730;
        errno = 0; ret = ioctl(fd, FM_IOCTL_TUNE, &tp);
        printf("TUNE ret=%d errno=%d err=%u freq=%u\n", ret, errno, tp.err, tp.freq);
    }

    uint16_t cur = 8750;
    for (int i = 0; i < 40 && cur <= 10800; i++) {
        struct fm_seek_parm sp;
        memset(&sp, 0, sizeof(sp));
        sp.band = 1; sp.space = 1; sp.seekdir = 0; sp.seekth = 4; sp.freq = cur;
        errno = 0;
        ret = ioctl(fd, FM_IOCTL_SEEK, &sp);
        printf("SEEK[%d] from=%u ret=%d errno=%d -> err=%u band=%u space=%u dir=%u th=%u freq=%u\n",
               i, cur, ret, errno, sp.err, sp.band, sp.space, sp.seekdir, sp.seekth, sp.freq);
        if (ret < 0) break;
        if (sp.freq < cur || sp.freq > 10800) break;
        printf("  station: %.1f MHz (raw %u)\n", sp.freq / 10.0, sp.freq);
        cur = sp.freq + 10;
    }

    int32_t mode = 0;
    errno = 0; ret = ioctl(fd, FM_IOCTL_POWERDOWN, &mode);
    printf("POWERDOWN ret=%d errno=%d\n", ret, errno);
    close(fd);
    return 0;
}
