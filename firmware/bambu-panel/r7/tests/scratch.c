#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
static void *surface;
static size_t capacity;
struct ScMemOpsS {
    void *(*palloc)(int,void *,void *);
    void (*pfree)(void *,void *,void *);
    void *(*ve_get_phyaddr)(void *), *(*ve_get_viraddr)(void *);
    void *(*cpu_get_phyaddr)(void *), *(*cpu_get_viraddr)(void *);
};
#include "scratch.inc"
static unsigned requests;
static void *allocate(int n,void *v,void *s)
{
    (void)v;(void)s;
    ++requests;
    return malloc(n);
}
static void release(void *p,void *v,void *s)
{
    (void)v;(void)s;
    free(p);
}
static void *other(void *p) {(void)p;return NULL;}
int main(void)
{
    struct ScMemOpsS standard={allocate,release,other,other,other,other};
    original=&standard;
    capacity=3134464;
    surface=malloc(capacity);
    scratch=malloc(IDR_SCRATCH);
    assert(panel_ve_get_phyaddr(surface)==surface);
    assert(panel_ve_get_viraddr(scratch+100)==scratch+100);
    assert(!panel_cpu_get_phyaddr(scratch+IDR_SCRATCH));
    assert(!panel_cpu_get_viraddr(&standard));
    for (int i=0;i<2;i++) {
        mv_bytes=i?522240:458752;
        submitted=false;
        void *independent=idr_alloc(mv_bytes,NULL,NULL);
        assert(independent!=scratch);
        idr_free(independent,NULL,NULL);
        submitted=true;
        assert(idr_alloc(mv_bytes,NULL,NULL)==scratch);
        assert(idr_alloc(mv_bytes,NULL,NULL)==scratch);
        independent=idr_alloc(mv_bytes,NULL,NULL);
        assert(independent!=scratch);
        idr_free(independent,NULL,NULL);
        idr_free(scratch,NULL,NULL);
        idr_free(scratch,NULL,NULL);
        assert(!mv_slots);
    }
    assert(requests==4);
    free(scratch);free(surface);
    puts("PASS borrowed DMA ranges and two IDR slots");
}
