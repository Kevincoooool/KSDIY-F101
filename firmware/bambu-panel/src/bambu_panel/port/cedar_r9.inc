/* R9 SDK Cedar bridge. Only the exclusive thumbnail worker uses this pool.
 * Keep the adapter valid through DestroyVideoDecoder, including failed opens. */
extern void *bb_surface_get(unsigned,int);
extern int bb_surface_put(void *);
extern int bb_pool_contains(void *);
extern unsigned bb_reserved_video_bytes(void);
static struct ScMemOpsS pool_ops, *system_ops;
static void *tile;
static unsigned tile_bytes;
enum { TILE_GUARD=64 };
static bool tile_intact(void)
{
    if(!tile)return true;
    const uint8_t *end=(const uint8_t *)tile+tile_bytes;
    hal_dcache_invalidate((unsigned long)end,TILE_GUARD);
    for(unsigned i=0;i<TILE_GUARD;i++)if(end[i]!=0xa5)return false;
    return true;
}
static struct { uint8_t *end; void *p; } hd_guard[4];
static bool hd_intact(void)
{
    for(unsigned i=0;i<4;i++) if(hd_guard[i].p) {
        uint8_t *g=hd_guard[i].end;
        hal_dcache_invalidate((unsigned long)g,64);
        for(unsigned k=0;k<64;k++) if(g[k]!=0xa5) return false;
    }
    return true;
}
static void *pool_alloc(int bytes,void *ve,void *self)
{
    if(bytes<=0)return NULL;
    if (hd_active) {
        if (bytes>3081216) {hd_trace[2]=23;hd_trace[3]=bytes;return NULL;}
        unsigned n=((unsigned)bytes+31)&~31u;
        unsigned i=0;
        if (n>=600000) {
            while (i<4 && hd_guard[i].p) i++;
            if(i>=2 || (bytes!=2767872 && bytes!=3081216))return NULL;
        }
        unsigned j=hd_trace[32]++;
        if (j<21) hd_trace[33+j]=bytes;
        void *p=bb_surface_get(n+(n>=600000?64:0),4096);
        if (!p) {hd_trace[2]=24;hd_trace[3]=bytes;return NULL;}
        if (n>=600000) {
            uint8_t *g=(uint8_t*)p+n;
            memset(g,0xa5,64);
            hal_dcache_clean_invalidate((unsigned long)g,64);
            hd_guard[i].end=g;
            hd_guard[i].p=p;
        }
        return p;
    }
    void *p=bb_surface_get(bytes,4096);
    if(!p){
        p=system_ops->palloc(bytes,ve,self);
        printf("[H3C] pool miss=%d heap_ok=%d\n",bytes,p!=NULL);
    }
    return p;
}
static void pool_free(void *p,void *ve,void *self)
{
    if (hd_active && p) for(unsigned i=0;i<4;i++)
        if(hd_guard[i].p==p)hd_guard[i].p=NULL;
    if(p && !bb_surface_put(p))system_ops->pfree(p,ve,self);
}
#define POOL_ADDR(fn) static void *pool_##fn(void *p) { return bb_pool_contains(p)?p:system_ops->fn(p); }
POOL_ADDR(ve_get_phyaddr)
POOL_ADDR(ve_get_viraddr)
POOL_ADDR(cpu_get_phyaddr)
POOL_ADDR(cpu_get_viraddr)
#undef POOL_ADDR
unsigned panel_tile_capacity(const void *ops)
{
    return ops==&pool_ops ? bb_reserved_video_bytes()/2 : 0;
}
void *panel_tile_buffer(const void *ops,unsigned bytes)
{
    if(ops!=&pool_ops)return NULL;
    if(!bytes)return tile; /* FBM uses a zero-length ownership query. */
    if(tile)return bytes<=tile_bytes?tile:NULL;
    unsigned reserved=bb_reserved_video_bytes();
    if((bytes&31) || reserved<TILE_GUARD || bytes>reserved-TILE_GUARD)return NULL;
    tile=bb_surface_get(bytes+TILE_GUARD,4096);
    if(tile){
        tile_bytes=bytes;
        uint8_t *end=(uint8_t *)tile+bytes;
        memset(end,0xa5,TILE_GUARD);
        hal_dcache_clean_invalidate((unsigned long)end,TILE_GUARD);
    }
    return tile;
}
static void pool_attach(VConfig *cfg)
{
    system_ops=cfg->memops;
    pool_ops=*system_ops;
    pool_ops.palloc=pool_alloc;
    pool_ops.pfree=pool_free;
    pool_ops.ve_get_phyaddr=pool_ve_get_phyaddr;
    pool_ops.ve_get_viraddr=pool_ve_get_viraddr;
    pool_ops.cpu_get_phyaddr=pool_cpu_get_phyaddr;
    pool_ops.cpu_get_viraddr=pool_cpu_get_viraddr;
    cfg->memops=&pool_ops;
}
static void pool_detach(void)
{
    if(tile)bb_surface_put(tile);
    tile=NULL;tile_bytes=0;
}
void panel_video_stats(void)
{
    printf("[H3C] sessions=%u decoded=%u published=%u\n",bb_sessions,bb_decoded,bb_published);
}
