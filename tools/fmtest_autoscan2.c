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
#define SE _IOWR(M,3,struct sp*)
#define MU _IOWR(M,6,uint32_t*)
int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    int delay = argc>1 ? atoi(argv[1]) : 0;
    int fd=open("/dev/fm",O_RDWR|O_CLOEXEC); if(fd<0){perror("open");return 1;}
    struct tp t={0}; t.band=1;t.space=1;t.freq=10000; printf("PU=%d\n",ioctl(fd,PU,&t));
    uint32_t m=0; ioctl(fd,MU,&m);
    uint16_t cur=8750; int n=0;
    for(int i=0;i<30 && cur<=10800;i++){
        struct sp s={0}; s.band=1;s.space=1;s.seekdir=1;s.seekth=4;s.freq=cur;
        errno=0; int ret=ioctl(fd,SE,&s);
        printf("seek from=%u ret=%d errno=%d -> freq=%u\n",cur,ret,errno,s.freq);
        if(ret!=0 || s.freq==0 || s.freq<cur || s.freq>10800) break;
        printf("station=%u\n",s.freq); n++;
        cur=(uint16_t)(s.freq+10);
        if(delay>0) usleep(delay*1000);
    }
    printf("TOTAL=%d\n",n);
    int32_t mode=0; ioctl(fd,PD,&mode); close(fd); return 0;
}
