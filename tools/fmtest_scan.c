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
#define FM_IOCTL_POWERUP _IOWR(FM_IOC_MAGIC, 0, struct fm_tune_parm*)
#define FM_IOCTL_POWERDOWN _IOWR(FM_IOC_MAGIC, 1, int32_t*)
#define FM_IOCTL_TUNE _IOWR(FM_IOC_MAGIC, 2, struct fm_tune_parm*)
#define FM_IOCTL_MUTE _IOWR(FM_IOC_MAGIC, 6, uint32_t*)
#define FM_IOCTL_GETRSSI _IOWR(FM_IOC_MAGIC, 7, int32_t*)
#define FM_IOCTL_RDS_ONOFF _IOWR(FM_IOC_MAGIC, 18, uint16_t*)

int main(void) {
    int fd = open("/dev/fm", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open"); return 1; }
    struct fm_tune_parm tp;
    memset(&tp, 0, sizeof(tp));
    tp.band = 1; tp.space = 1; tp.freq = 10000;
    printf("POWERUP=%d\n", ioctl(fd, FM_IOCTL_POWERUP, &tp));
    uint32_t mute = 0;
    ioctl(fd, FM_IOCTL_MUTE, &mute);
    uint16_t rds = 0;
    ioctl(fd, FM_IOCTL_RDS_ONOFF, &rds);

    int peaks = 0;
    for (uint16_t f = 8750; f <= 10800; f += 10) {
        struct fm_tune_parm p;
        memset(&p, 0, sizeof(p));
        p.band = 1; p.space = 1; p.freq = f;
        errno = 0;
        int r = ioctl(fd, FM_IOCTL_TUNE, &p);
        if (r < 0) { printf("TUNE %u failed errno=%d\n", f, errno); continue; }
        int32_t rssi = -999;
        errno = 0;
        int rr = ioctl(fd, FM_IOCTL_GETRSSI, &rssi);
        printf("%u r=%d rr=%d rssi=%d\n", f, r, rr, rssi);
        if (rr == 0 && rssi >= 20) peaks++;
    }
    printf("peaks(rssi>=20)=%d\n", peaks);
    int32_t mode = 0;
    ioctl(fd, FM_IOCTL_POWERDOWN, &mode);
    close(fd);
    return 0;
}
