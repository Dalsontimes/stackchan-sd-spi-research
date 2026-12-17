#ifndef PH108G_TOKEN_TIMER
#define PH108G_TOKEN_TIMER
#include <stdint.h>
#include <stdbool.h>
#define PH108G_TOKEN_US 100000LL
#define PH108G_TRANSACTION_US 1000000LL
typedef struct {int64_t start,peak;bool active;} ph108g_timer;
static inline bool ph108g_wait(ph108g_timer *t,int64_t now,bool waiting){
 if(!waiting){t->active=false;return true;}
 if(!t->active){t->active=true;t->start=now;}
 int64_t elapsed=now-t->start;
 if(elapsed>t->peak)t->peak=elapsed;
 return elapsed<PH108G_TOKEN_US;
}
#endif
