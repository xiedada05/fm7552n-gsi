// SPDX-License-Identifier: Apache-2.0
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define M 0xf5
struct tp { uint8_t err,band,space,hilo; uint16_t freq; };
struct sc { uint8_t rssi_th, snr_th; uint16_t freq_offset_th, pilot_power_th, noise_power_th; } __attribute__((packed));
#define PU _IOWR(M,0,struct tp*)
#define PD _IOWR(M,1,int32_t*)
#define MU _IOWR(M,6,uint32_t*)
#define GETSC _IOWR(M,0x51,struct sc*)
#define SETSC _IOWR(M,0x4F,struct sc*)
int main(int argc, char** argv){
    int fd=open("/dev/fm",O_RDWR|O_CLOEXEC); if(fd<0){perror("open");return 1;}
    struct tp t={0}; t.band=1;t.space=1;t.freq=8900; printf("PU=%d\n",ioctl(fd,PU,&t));
    uint32_t m=0; ioctl(fd,MU,&m);
    struct sc c; memset(&c,0,sizeof(c));
    errno=0; int r=ioctl(fd,GETSC,&c);
    printf("GET ret=%d errno=%d rssi_th=%u snr_th=%u fo_th=%u pilot_th=%u noise_th=%u\n",r,errno,c.rssi_th,c.snr_th,c.freq_offset_th,c.pilot_power_th,c.noise_power_th);
    if(argc>1){ memset(&c,0,sizeof(c)); c.rssi_th=atoi(argv[1]); c.snr_th=atoi(argv[2]); c.freq_offset_th=atoi(argv[3]); c.pilot_power_th=atoi(argv[4]); c.noise_power_th=atoi(argv[5]); errno=0; r=ioctl(fd,SETSC,&c); printf("SET ret=%d errno=%d\n",r,errno); memset(&c,0,sizeof(c)); r=ioctl(fd,GETSC,&c); printf("GET2 ret=%d rssi_th=%u snr_th=%u fo_th=%u pilot_th=%u noise_th=%u\n",r,c.rssi_th,c.snr_th,c.freq_offset_th,c.pilot_power_th,c.noise_power_th); }
    int32_t mode=0; ioctl(fd,PD,&mode); close(fd); return 0;
}
