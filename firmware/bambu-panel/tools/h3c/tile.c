#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static int pool_ops;
static uint8_t memory[4096];
static void *bb_surface_get(unsigned n,int align){assert(align==4096);return n<=sizeof(memory)?memory:NULL;}
static unsigned bb_reserved_video_bytes(void){return sizeof(memory);}
static void hal_dcache_invalidate(unsigned long p,unsigned n){assert(p && n==64);}
static void hal_dcache_clean_invalidate(unsigned long p,unsigned n){assert(p && n==64);}
static int bb_surface_put(void *ptr){return ptr==memory;}
#include "tile.inc"
int main(void){
 assert(!panel_tile_buffer(NULL,1024));
 assert(!panel_tile_buffer(&pool_ops,4096));
 assert(!panel_tile_buffer(&pool_ops,1001));
 assert(panel_tile_buffer(&pool_ops,1024)==memory);
 assert(panel_tile_buffer(&pool_ops,0)==memory);
 assert(panel_tile_buffer(&pool_ops,512)==memory);
 assert(!panel_tile_buffer(&pool_ops,1056));
 memset(memory,0,1024);assert(tile_intact());
 memory[1024]=0;assert(!tile_intact());
 pool_detach();assert(!tile && !tile_bytes);
 assert(panel_tile_buffer(&pool_ops,2048)==memory);
 assert(tile_intact());
 puts("PASS tile bounds, reuse, guard, release");
}
