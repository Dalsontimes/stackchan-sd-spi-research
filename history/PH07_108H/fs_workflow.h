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
#include "content_fixtures.h"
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
 char dir[256],a[288],b[288];struct stat st;
 if(ph108_check_persisted(root)!=0)return -21;
 int n=snprintf(dir,sizeof(dir),"%s/PH108H00",root);
 if(n<0||n>=(int)sizeof(dir))return -1;
 if(stat(dir,&st)==0){printf("[PH108H EXISTING] no_write=1\n");return -20;}
 if(errno!=ENOENT)return -2;
 uint8_t *buf=malloc(16384);if(!buf)return -22;
 int rc=0;unsigned total=0,files=0,write_us=0,read_us=0;
 if(mkdir(dir,0700)!=0){free(buf);return -3;}
 printf("[PH108H DIR] created=1\n");
 for(unsigned j=0;j<sizeof(ph108h_assets)/sizeof(ph108h_assets[0])&&rc==0;j++){
  const size_t len=ph108h_assets[j].len;
  const uint8_t *src=ph108h_assets[j].data;
  if(snprintf(b,sizeof(b),"%s/%s",dir,ph108h_assets[j].name)>=(int)sizeof(b)||
     snprintf(a,sizeof(a),"%s/T%02u.TMP",dir,j)>=(int)sizeof(a)){rc=-5;break;}
  if(stat(b,&st)==0||errno!=ENOENT){rc=-10;break;}
  int fd=open(a,O_CREAT|O_EXCL|O_WRONLY,0600);if(fd<0){rc=-6;break;}
  unsigned wus=0,rus=0;
  for(size_t off=0;off<len;){
   size_t count=len-off>16384?16384:len-off;
   for(size_t i=0;i<count;i++)buf[i]=src?src[off+i]:ph108_test_byte(off+i);
   int64_t t=esp_timer_get_time();ssize_t got=write(fd,buf,count);wus+=(unsigned)(esp_timer_get_time()-t);
   if(got!=(ssize_t)count){rc=-7;break;}off+=count;
  }
  int64_t t=esp_timer_get_time();
  if(rc==0&&fsync(fd)!=0)rc=-8;
  if(close(fd)!=0&&rc==0)rc=-9;
  wus+=(unsigned)(esp_timer_get_time()-t);
  if(rc)break;
  if(stat(b,&st)==0||errno!=ENOENT||rename(a,b)!=0){rc=-11;break;}
  fd=open(b,O_RDONLY);if(fd<0){rc=-12;break;}
  for(size_t off=0;off<len;){
   size_t count=len-off>16384?16384:len-off;
   t=esp_timer_get_time();ssize_t got=read(fd,buf,count);rus+=(unsigned)(esp_timer_get_time()-t);
   if(got!=(ssize_t)count){rc=-13;break;}
   for(size_t i=0;i<count;i++)if(buf[i]!=(src?src[off+i]:ph108_test_byte(off+i))){rc=-14;break;}
   if(rc)break;
   off+=count;
  }
  if(rc==0&&read(fd,buf,1)!=0)rc=-15;
  if(close(fd)!=0&&rc==0)rc=-16;
  if(rc==0&&(stat(b,&st)!=0||st.st_size!=(off_t)len))rc=-17;
  if(rc)break;
  printf("[PH108H ASSET] name=%s bytes=%u write_us=%u read_us=%u exact=1 sync=1 rename=1\n",ph108h_assets[j].name,(unsigned)len,wus,rus);
  total+=(unsigned)len;files++;write_us+=wus;read_us+=rus;
 }
 if(rc==0){
  DIR *d=opendir(dir);unsigned found=0;
  if(!d)rc=-18;
  else{struct dirent *e;while((e=readdir(d)))for(unsigned j=0;j<sizeof(ph108h_assets)/sizeof(ph108h_assets[0]);j++)if(!strcmp(e->d_name,ph108h_assets[j].name))found++;closedir(d);if(found!=files)rc=-19;}
 }
 free(buf);
 printf("[PH108H FINAL] files=%u bytes=%u write_us=%u read_us=%u rc=%d\n",files,total,write_us,read_us,rc);
 return rc;
}
#endif
