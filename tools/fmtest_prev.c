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
struct sp { uint8_t err,band,space,hilo,seekdir,seekth; uint16_t freq; };
#define PU _IOWR(M,0,struct tp*)
#define PD _IOWR(M,1,int32_t*)
#define TU _IOWR(M,2,struct tp*)
#define SE _IOWR(M,3,struct sp*)
#define MU _IOWR(M,6,uint32_t*)
int main(void){
    int fd=open("/dev/fm",O_RDWR|O_CLOEXEC); if(fd<0){perror("open");return 1;}
    struct tp t={0}; t.band=1;t.space=1;t.freq=8900; printf("PU=%d\n",ioctl(fd,PU,&t));
    uint32_t m=0; ioctl(fd,MU,&m);
    struct sp s={0}; s.band=1;s.space=1;s.seekdir=0;s.seekth=4;s.freq=8890;
    int r=ioctl(fd,SE,&s); printf("prev 8890 dir0 ret=%d errno=%d -> %u\n",r,errno,s.freq);
    s.seekdir=1; s.freq=8910; r=ioctl(fd,SE,&s); printf("next 8910 dir1 ret=%d errno=%d -> %u\n",r,errno,s.freq);
    s.seekdir=0; s.freq=8890; r=ioctl(fd,SE,&s); printf("prev 8890 dir0 again ret=%d errno=%d -> %u\n",r,errno,s.freq);
    int32_t mode=0; ioctl(fd,PD,&mode); close(fd); return 0;
}
