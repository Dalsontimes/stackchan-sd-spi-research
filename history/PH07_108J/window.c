#include "window.h"
#include <string.h>
#include <stdint.h>
static bool overlaps(const void *a,size_t an,const void *b,size_t bn){
 uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
 return x<=y?y-x<an:x-y<bn;
}
static ph107_stream_status reject(ph107_window *w,ph107_stream_status st){
 w->status=st;
 if(w->scratch && w->requested && w->requested<=PH107_WINDOW_MAX_BLOCKS)
  memset(w->scratch,0,(size_t)w->requested*512);
 memset(&w->inner,0,sizeof(w->inner));
 return st;
}
ph107_stream_status ph107_window_init(ph107_window *w,unsigned count,size_t firstbit,uint8_t *scratch,size_t capacity){
 if(!w)return PH107_STREAM_STATE;
 if(!scratch||!count||count>PH107_WINDOW_MAX_BLOCKS||capacity<(size_t)count*512||
    firstbit>SIZE_MAX-(size_t)count*(PH108G_PRODUCTION_GAP_GUARD_BITS+8+514*8)-128||
    overlaps(w,sizeof(*w),scratch,(size_t)count*512))return PH107_STREAM_STATE;
 memset(w,0,sizeof(*w));
 w->scratch=scratch;w->scratch_size=capacity;w->requested=count;w->gap_limit=PH107_STREAM_MAX_GAP_BITS;
 return ph107_stream_init(&w->inner,count<8?count:8,firstbit);
}
ph107_stream_status ph107_window_feed(ph107_window *w,const uint8_t *p,size_t bytes,size_t start,size_t bits,size_t *consumed){
 if(consumed)*consumed=0;
 if(!w||!consumed)return PH107_STREAM_STATE;
 if(w->status!=PH107_STREAM_MORE)return w->status;
 if(!w->scratch||!w->requested||(!p&&bits)||bytes>SIZE_MAX/8||
    start>bytes*8||bits>bytes*8-start||
    (bits&&overlaps(p,bytes,w->scratch,(size_t)w->requested*512)))
  return reject(w,PH107_STREAM_STATE);
 while(*consumed<bits){
  size_t used=0;
  ph107_stream_status st=ph107_stream_feed(&w->inner,p,bytes,start+*consumed,bits-*consumed,&used);
  *consumed+=used;
  if(w->inner.peak_gap>w->peak_gap)w->peak_gap=w->inner.peak_gap;
  if(st<0){w->fail_block=w->staged+w->inner.completed;w->fail_bit=w->inner.stream_bit;w->fail_crc_wire=w->inner.fail_crc_wire;w->fail_crc_calc=w->inner.fail_crc_calc;return reject(w,st);}
  if(st==PH107_STREAM_MORE){if(*consumed!=bits)return reject(w,PH107_STREAM_STATE);break;}
  unsigned n=w->inner.requested;
  if(!n||w->staged+n>w->requested)return reject(w,PH107_STREAM_STATE);
  memcpy(w->scratch+(size_t)w->staged*512,w->inner.staged,(size_t)n*512);
  w->staged+=n;
  if(w->staged==w->requested){w->status=PH107_STREAM_READY;return w->status;}
  size_t nextbit=w->inner.stream_bit;
  unsigned remain=w->requested-w->staged;
  if(ph107_stream_init(&w->inner,remain<8?remain:8,nextbit)!=PH107_STREAM_MORE)
   return reject(w,PH107_STREAM_STATE);
  w->inner.gap_limit=w->gap_limit;
 }
 return w->status;
}
ph107_stream_status ph107_window_commit(ph107_window *w,bool stop_ok,bool idle_ok,uint8_t *out,size_t capacity){
 if(!w||w->committed||w->status!=PH107_STREAM_READY)return PH107_STREAM_STATE;
 size_t n=(size_t)w->requested*512;
 if(!stop_ok||!idle_ok||!out||capacity<n||overlaps(out,n,w->scratch,n)||overlaps(out,n,w,sizeof(*w)))
  return reject(w,PH107_STREAM_STATE);
 memcpy(out,w->scratch,n);w->committed=true;return PH107_STREAM_READY;
}
