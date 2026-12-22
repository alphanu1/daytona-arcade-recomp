/* Host check of the world spans loader (include/world_spans.h, code/world_spans.c): the file loads, and copies with
 * one byte changed are refused or load without a read outside the file (run under the address sanitiser): every
 * count, index and offset of the tables is checked by nm_ws_open; a changed position, u, v or cone bit is valid data.
 * After a copy loads, every span's strips are walked as the renderer walks them.
 * (The path itself, its TA words and its picture are checked in the submission simulator: tests/stream_sim,
 * build_sim.py -DNM_WORLD_SPANS=1, SIM_SPANS=FILE.)
 *
 * usage: world_spans_host FILE.dws COURSE [STAGE]
 * Build: cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -DNM_WORLD_SPANS=1 -Iinclude
 *   tests/world_spans_host.c code/world_spans.c -lm */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "world_spans.h"
#include "nm_mem.h"

static uint64_t walk(const nm_ws_pack_t *pack) {
    uint64_t sum=0;
    for(unsigned k=0;k<pack->spans;++k) {
        const nm_ws_span_t *const span=pack->span+k;
        uint32_t offset=span->offset;
        for(unsigned n=0;n<span->strips;++n) {
            const nm_fd_strip_t *const strip=(const nm_fd_strip_t *)(const void *)(pack->stream+offset);
            const uint8_t *const body=(const uint8_t *)(strip+1);
            const uint32_t bytes=nm_ws_strip_bytes(pack,strip->count)-8u;
            for(uint32_t b=0;b<bytes;++b) sum+=body[b];
            offset+=nm_ws_strip_bytes(pack,strip->count);
        }
        sum+=pack->header[span->header].binding+pack->cell[span->flags>>NM_WS_CELL_SHIFT].mesh;
    }
    for(unsigned c=0;c<pack->cells;++c) {
        const nm_ws_cell_t *const cell=pack->cell+c;
        const nm_ws_cluster_t *cluster=pack->cluster+cell->cluster_first-1;
        for(unsigned k=0;k<(unsigned)cell->op_spans+cell->pt_spans;++k) {
            if(!(pack->span[cell->span_first+k].flags&NM_WS_SAME)) ++cluster;
            sum+=(uint64_t)(cluster->bounds[0]<cluster->bounds[3]);
        }
        for(unsigned g=0;g<cell->lod_count;++g) {
            const nm_ws_lod_t *const lod=pack->lod+cell->lod_first+g;
            unsigned at=lod->span_first;
            for(unsigned level=0;level<3;++level) for(unsigned list=0;list<2;++list) for(unsigned k=0;k<lod->count[level][list];++k) sum+=pack->span[at++].vertices;
        }
    }
    return sum;
}

int main(int argc,char **argv) {
    if(argc<3) { puts("usage: world_spans_host FILE.dws COURSE [STAGE]"); return 2; }
    const unsigned course=(unsigned)atoi(argv[2]),stage=argc>3 ? (unsigned)atoi(argv[3]) : 5u;
    nm_ws_pack_t pack={0};
    if(!nm_ws_load(&pack,argv[1],course,stage)) { printf("FAIL: %s refused\n",argv[1]); return 1; }
    const uint32_t size=((const uint32_t *)pack.storage)[1];
    printf("%s: %u cells, %u headers, %u clusters, %u spans, %u level-of-detail groups, %u strips, %u vertices, %s; sum %llu\n",argv[1],
        pack.cells,pack.headers,pack.clusters,pack.spans,pack.lods,pack.strips,pack.vertices,pack.flags&NM_FD_INDEXED ? "indexed" : "linear",
        (unsigned long long)walk(&pack));
    /* copies with one byte changed: every 997th byte of the tables and the stream's start, and every byte of the header */
    const size_t tables=(size_t)(pack.stream-(uint8_t *)pack.storage)+65536u<size ? (size_t)(pack.stream-(uint8_t *)pack.storage)+65536u : size;
    unsigned tries=0,refused=0;
    for(size_t at=0;at<tables;at+=at<64u ? 1u : 997u) for(unsigned bit=0;bit<8;bit+=at<64u ? 1u : 3u) {
        uint8_t *const copy=nm_alloc(size);
        if(!copy) { puts("FAIL: memory"); return 1; }
        memcpy(copy,pack.storage,size);
        copy[at]^=(uint8_t)(1u<<bit);
        nm_ws_pack_t other={0};
        ++tries;
        if(!nm_ws_open(&other,copy,size,course,stage)) { ++refused; continue; } /* (the storage is freed by the refusal) */
        (void)walk(&other);
        nm_ws_unload(&other);
    }
    printf("copies with one bit changed: %u of %u refused, the others walked without a read outside the file\n",refused,tries);
    nm_ws_unload(&pack);
    return 0;
}
