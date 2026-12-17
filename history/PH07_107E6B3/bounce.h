#ifndef PH107_BOUNCE_H
#define PH107_BOUNCE_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define PH107_BOUNCE_BYTES 4096u
static inline bool ph107_disjoint(const void *a,size_t an,const void *b,size_t bn){
 uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
 return x<=y?y-x>=an:x-y>=bn;
}
/* All checks precede writes; internal bounce buffers supplied by caller. */
static inline bool ph107_bounce_equal(const uint8_t *a,const uint8_t *b,size_t n,uint8_t *tmp,size_t cap){
 if(!a||!b||!tmp||!n||cap<2*PH107_BOUNCE_BYTES||
    !ph107_disjoint(tmp,2*PH107_BOUNCE_BYTES,a,n)||!ph107_disjoint(tmp,2*PH107_BOUNCE_BYTES,b,n))return false;
 for(size_t off=0;off<n;){
  size_t k=n-off;if(k>PH107_BOUNCE_BYTES)k=PH107_BOUNCE_BYTES;
  memcpy(tmp,a+off,k);memcpy(tmp+PH107_BOUNCE_BYTES,b+off,k);
  if(memcmp(tmp,tmp+PH107_BOUNCE_BYTES,k)!=0)return false;
  off+=k;
 }
 return true;
}
static inline bool ph107_bounce_copy(uint8_t *out,const uint8_t *src,size_t n,uint8_t *tmp,size_t cap){
 if(!out||!src||!tmp||!n||cap<PH107_BOUNCE_BYTES||
    !ph107_disjoint(out,n,src,n)||!ph107_disjoint(tmp,PH107_BOUNCE_BYTES,out,n)||
    !ph107_disjoint(tmp,PH107_BOUNCE_BYTES,src,n))return false;
 for(size_t off=0;off<n;){
  size_t k=n-off;if(k>PH107_BOUNCE_BYTES)k=PH107_BOUNCE_BYTES;
  memcpy(tmp,src+off,k);memcpy(out+off,tmp,k);off+=k;
 }
 return true;
}
#endif
