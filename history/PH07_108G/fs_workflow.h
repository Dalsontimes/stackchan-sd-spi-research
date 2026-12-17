#ifndef PH108_FS_WORKFLOW_H
#define PH108_FS_WORKFLOW_H
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdlib.h>
#include "esp_timer.h"
static uint8_t ph108_test_byte(size_t n){return (uint8_t)((n*73u+(n>>8)*19u+0x51u)^((n>>3)&255u));}
static int ph108_check_persisted(const char *root){
 char path[288];uint8_t buf[512];int n=snprintf(path,sizeof(path),"%s/PH108W00/VERIFY.BIN",root);
 if(n<0||n>=(int)sizeof(path))return -1;
 int fd=open(path,O_RDONLY);if(fd<0)return -2;
 int rc=0;
 for(unsigned j=0;j<64;j++){
  if(read(fd,buf,512)!=512){rc=-3;break;}
  for(unsigned k=0;k<512;k++)if(buf[k]!=ph108_test_byte(j*512+k)){rc=-4;break;}
  if(rc)break;
 }
 if(rc==0&&read(fd,buf,1)!=0)rc=-5;
 if(close(fd)!=0&&rc==0)rc=-6;
 printf("[PH108C PERSIST] prior_file=1 rc=%d bytes=32768\n",rc);
 return rc;
}
static int ph108d_read_stress(const char *root){
 char path[288];uint8_t *buf=malloc(16384);
 if(!buf)return -1;
 int rc=0;unsigned long total=0;uint32_t read_us=0;
 for(unsigned trial=0;trial<1024&&rc==0;trial++){
  for(unsigned file=0;file<2&&rc==0;file++){
   int n=snprintf(path,sizeof(path),"%s/PH108W%02u/VERIFY.BIN",root,(trial&1)?1-file:file);
   if(n<0||n>=(int)sizeof(path)){rc=-2;break;}
   int fd=open(path,O_RDONLY);
   if(fd<0){rc=-3;break;}
   for(unsigned j=0;j<2;j++){
    int64_t t=esp_timer_get_time();ssize_t got=read(fd,buf,16384);
    read_us+=(uint32_t)(esp_timer_get_time()-t);
    if(got!=16384){rc=-4;break;}
    for(unsigned k=0;k<16384;k++)if(buf[k]!=ph108_test_byte(j*16384+k)){rc=-5;break;}
    if(rc)break;
    total+=16384;
   }
   if(rc==0&&read(fd,buf,1)!=0)rc=-6;
   if(close(fd)!=0&&rc==0)rc=-7;
  }
  if((trial+1)%32==0||rc)printf("[PH108D STRESS] round=%u bytes=%lu read_us=%u rc=%d\n",trial+1,total,(unsigned)read_us,rc);
 }
 free(buf);
 printf("[PH108D FINAL] bytes=%lu read_us=%u rc=%d\n",total,(unsigned)read_us,rc);
 return rc;
}
static int ph108_fs_workflow(const char *root){
 char dir[256],a[288],b[288];uint8_t buf[512];
 if(ph108_check_persisted(root)!=0)return -21;
 struct stat st;
 int n=snprintf(dir,sizeof(dir),"%s/PH108W01",root);
 if(n<0||n>=(int)sizeof(dir))return -1;
 if(stat(dir,&st)==0){printf("[PH108B FILE] existing_test_dir=1 no_write=1\n");return -20;}
 if(errno!=ENOENT)return -2;
 if(mkdir(dir,0700)!=0)return -3;
 printf("[PH108 FILE] mkdir=1 dir=PH108W01\n");
 if(snprintf(a,sizeof(a),"%s/TEST.BIN",dir)>=(int)sizeof(a)||
    snprintf(b,sizeof(b),"%s/VERIFY.BIN",dir)>=(int)sizeof(b))return -5;
 int fd=open(a,O_CREAT|O_EXCL|O_WRONLY,0600);
 if(fd<0)return -6;
 int rc=0;
 uint8_t *batch=malloc(16384);
 if(!batch){close(fd);return -22;}
 int64_t begin=esp_timer_get_time();
 for(unsigned block=0;block<2;block++){
  for(unsigned i=0;i<16384;i++)batch[i]=ph108_test_byte((size_t)block*16384+i);
  if(write(fd,batch,16384)!=16384){rc=-7;break;}
 }
 unsigned write_us=(unsigned)(esp_timer_get_time()-begin);
 free(batch);
 printf("[PH108C FILETIME] write_us=%u bytes=32768 rc=%d\n",write_us,rc);
 if(rc==0&&fsync(fd)!=0)rc=-8;
 if(close(fd)!=0&&rc==0)rc=-9;
 if(rc)return rc;
 printf("[PH108 FILE] write=1 bytes=32768 sync=1\n");
 if(stat(b,&st)==0||errno!=ENOENT)return -10;
 if(rename(a,b)!=0)return -11;
 printf("[PH108 FILE] rename=1\n");
 fd=open(b,O_RDONLY);if(fd<0)return -12;
 batch=malloc(16384);
 if(!batch){close(fd);return -22;}
 begin=esp_timer_get_time();
 unsigned read_us=0;
 for(unsigned block=0;block<2;block++){
  int64_t t=esp_timer_get_time();
  ssize_t got=read(fd,batch,16384);
  read_us+=(unsigned)(esp_timer_get_time()-t);
  if(got!=16384){rc=-13;break;}
  for(unsigned i=0;i<16384;i++)if(batch[i]!=ph108_test_byte((size_t)block*16384+i)){rc=-14;break;}
  if(rc)break;
 }
 free(batch);
 printf("[PH108C FILETIME] read_us=%u bytes=32768 rc=%d\n",read_us,rc);
 if(rc==0&&read(fd,buf,1)!=0)rc=-15;
 if(close(fd)!=0&&rc==0)rc=-16;
 if(rc)return rc;
 if(stat(b,&st)!=0||st.st_size!=32768)return -17;
 DIR *d=opendir(dir);if(!d)return -18;
 bool found=false;struct dirent *ent;
 while((ent=readdir(d)))if(!strcmp(ent->d_name,"VERIFY.BIN"))found=true;
 closedir(d);
 if(!found)return -19;
 printf("[PH108 FILE] read=1 bytes=32768 exact=1 list=1 size=32768 complete=1\n");
 return 0;
}
#endif
