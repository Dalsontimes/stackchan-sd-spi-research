#include "token_timer.h"
#include <assert.h>
#include <stdio.h>
int main(void){
 ph108g_timer t={0};
 assert(ph108g_wait(&t,500,true));
 assert(ph108g_wait(&t,100499,true));
 assert(!ph108g_wait(&t,100500,true));
 assert(t.peak==100000);
 assert(ph108g_wait(&t,100501,false));
 assert(ph108g_wait(&t,200000,true));
 assert(ph108g_wait(&t,299999,true));
 assert(!ph108g_wait(&t,300000,true));
 puts("PASS: monotonic 100ms per-token boundary, immediate reset after token, peak tracking.");
}
