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
/* PH108J: persisted contents only; no write scopes. */
static uint8_t ph108i_byte(unsigned file,size_t pos){
 return ph108_test_byte(pos)^((uint8_t)(file*29u+(pos>>12)));
}
static int ph108i_verify(const char *path,const uint8_t *src,size_t len,unsigned file,bool endurance,uint8_t *buf,unsigned *read_us){
 struct stat st;
 if(stat(path,&st)!=0||st.st_size!=(off_t)len)return -17;
 int fd=open(path,O_RDONLY);if(fd<0)return -12;
 int rc=0;
 for(size_t off=0;off<len;){
  size_t n=len-off>16384?16384:len-off;
  int64_t t=esp_timer_get_time();ssize_t got=read(fd,buf,n);*read_us+=(unsigned)(esp_timer_get_time()-t);
  if(got!=(ssize_t)n){rc=-13;break;}
  for(size_t i=0;i<n;i++)if(buf[i]!=(endurance?ph108i_byte(file,off+i):src?src[off+i]:ph108_test_byte(off+i))){rc=-14;break;}
  if(rc)break;
  off+=n;
 }
 if(rc==0&&read(fd,buf,1)!=0)rc=-15;
 if(close(fd)!=0&&rc==0)rc=-16;
 return rc;
}
static int ph108_fs_workflow(const char *root){
 char dir[256],b[288];struct stat st;
 uint8_t *buf=malloc(16384);if(!buf)return -22;
 int rc=ph108_check_persisted(root);unsigned read_us=0,total=0,files=0;
 if(rc)goto done;
 for(unsigned j=0;j<sizeof(ph108h_assets)/sizeof(ph108h_assets[0]);j++){
  if(snprintf(b,sizeof(b),"%s/PH108H00/%s",root,ph108h_assets[j].name)>=(int)sizeof(b)){rc=-5;goto done;}
  unsigned us=0;
  rc=ph108i_verify(b,ph108h_assets[j].data,ph108h_assets[j].len,j,false,buf,&us);
  printf("[PH108I PRIOR] name=%s bytes=%u rc=%d\n",ph108h_assets[j].name,(unsigned)ph108h_assets[j].len,rc);
  if(rc)goto done;
 }
 if(snprintf(dir,sizeof(dir),"%s/PH108I00",root)>=(int)sizeof(dir)){rc=-5;goto done;}
 if(stat(dir,&st)!=0||!S_ISDIR(st.st_mode)){rc=-2;goto done;}
 for(unsigned j=0;j<16&&rc==0;j++){
  unsigned rus=0;
  if(snprintf(b,sizeof(b),"%s/B%02u.BIN",dir,j)>=(int)sizeof(b)){rc=-5;break;}
  rc=ph108i_verify(b,NULL,65536,j,true,buf,&rus);
  if(rc)break;
  files++;total+=65536;read_us+=rus;
  printf("[PH108J FILE] index=%u bytes=65536 read_us=%u rc=0\n",j,rus);
 }
 if(rc==0){
  DIR *d=opendir(dir);unsigned found=0;
  if(!d)rc=-18;
  else{struct dirent *e;while((e=readdir(d)))if(strcmp(e->d_name,".")&&strcmp(e->d_name,".."))found++;closedir(d);if(found!=16)rc=-19;}
 }
 done:
 free(buf);
 printf("[PH108J FINAL] files=%u bytes=%u read_us=%u rc=%d\n",files,total,read_us,rc);
 return rc;
}
#endif
