/* make NATIVE_WORLD_SPANS=1 only (a =0 build stays as it was); host checks define NM_WORLD_SPANS. */
#if NM_WORLD_SPANS
#include "world_spans.h"
#include "nm_mem.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

void nm_ws_unload(nm_ws_pack_t *pack) {
    if(pack) { free(pack->storage); nm_memset(pack,0,sizeof(*pack)); }
}

static size_t ws_align(size_t at) { return (at+31u)&~(size_t)31u; }

static int ws_finite(float value) {
    uint32_t bits;
    nm_memcpy(&bits,&value,sizeof(bits));
    return (bits&0x7f800000u)!=0x7f800000u;
}

/* Every index and offset of the file (include/world_spans.h): the tables in order, the stream strip by strip, each
 * span on strip boundaries with the vertices it states, each cell's and group's spans in their list. */
int nm_ws_open(nm_ws_pack_t *pack,void *storage,size_t size,unsigned slot,unsigned stage) {
    const uint32_t endian=1;
    nm_ws_pack_t next={0};
    next.storage=storage;
    int ok=pack && !pack->storage && storage && size>=64 && *(const uint8_t *)&endian==1 && !((uintptr_t)storage&31u);
    const uint32_t *h=storage;
    ok=ok && h[0]==NM_WS_MAGIC && h[1]==size && h[2]==slot && h[3]==stage && h[4]<=NM_FD_INDEXED && h[5] && h[5]<=65535 &&
        h[7] && h[7]<=h[5] && h[8] && h[8]<=65535 && h[9] && h[9]<(1u<<24) && h[10]<(1u<<24) && h[15]<=h[9] && h[7]<(1u<<(16-NM_WS_CELL_SHIFT));
    if(!ok) { free(storage); return 0; }
    next.slot=h[2]; next.stage=h[3]; next.flags=h[4]; next.pack_meshes=h[5]; next.pack_faces=h[6]; next.cells=h[7];
    next.headers=h[8]; next.spans=h[9]; next.lods=h[10]; next.strips=h[11]; next.vertices=h[12]; next.pack_vertices=h[14]; next.clusters=h[15];
    uint8_t *const data=storage;
    size_t at=64;
    const size_t map=at; at=ws_align(at+2u*(size_t)next.pack_meshes);
    const size_t cells=at; at=ws_align(at+32u*(size_t)next.cells);
    const size_t lods=at; at=ws_align(at+16u*(size_t)next.lods);
    const size_t headers=at; at=ws_align(at+8u*(size_t)next.headers);
    const size_t clusters=at; at=ws_align(at+24u*(size_t)next.clusters);
    const size_t spans=at; at=ws_align(at+32u*(size_t)next.spans);
    const size_t stream=at;
    const uint64_t stream_bytes=h[13];
    ok=stream_bytes<UINT32_MAX && ws_align(stream+(size_t)stream_bytes)==size &&
        (next.flags&NM_FD_INDEXED || stream_bytes==8u*(uint64_t)next.strips+16u*(uint64_t)next.vertices);
    if(ok) {
        next.mesh_cell=(const uint16_t *)(void *)(data+map);
        next.cell=(const nm_ws_cell_t *)(void *)(data+cells);
        next.lod=(const nm_ws_lod_t *)(void *)(data+lods);
        next.header=(const nm_fd_header_t *)(void *)(data+headers);
        next.cluster=(const nm_ws_cluster_t *)(void *)(data+clusters);
        next.span=(const nm_ws_span_t *)(void *)(data+spans);
        next.stream=data+stream; next.stream_bytes=(uint32_t)stream_bytes;
    }
    for(unsigned k=0;ok && k<next.headers;++k) {
        const nm_fd_header_t *const header=next.header+k;
        if(header->list>1 || header->cull>1 || header->zero || header->zero2) ok=0;
    }
    /* The stream, strip by strip: every strip offset a span may name is one of these. */
    uint8_t *starts=ok ? nm_alloc_zeroed((next.stream_bytes>>5)+1u) : NULL; /* a bit a 4-byte word */
    if(ok && !starts) ok=0;
    {
        uint32_t offset=0,strips=0,vertices=0;
        while(ok && offset<next.stream_bytes) {
            const nm_fd_strip_t *const strip=(const nm_fd_strip_t *)(void *)(next.stream+offset);
            if(next.stream_bytes-offset<8u || strip->count<3 || strip->argb || nm_ws_strip_bytes(&next,strip->count)>next.stream_bytes-offset) { ok=0; break; }
            starts[offset>>5]|=(uint8_t)(1u<<((offset>>2)&7u));
            if(!(next.flags&NM_FD_INDEXED)) {
                const nm_fd_vertex_t *const vertex=(const nm_fd_vertex_t *)(void *)(strip+1);
                for(unsigned v=0;v<strip->count && ok;++v)
                    if(!ws_finite(vertex[v].x) || !ws_finite(vertex[v].y) || !ws_finite(vertex[v].z)) ok=0;
            } /* indexed: the renderer checks each index against its mesh (sq_ws_attach) */
            offset+=nm_ws_strip_bytes(&next,strip->count); ++strips; vertices+=strip->count;
        }
        if(strips!=next.strips || vertices!=next.vertices) ok=0;
    }
    /* Every span: finite bounds and cone, strip boundaries, the vertices it states. */
    for(unsigned k=0;ok && k<next.spans;++k) {
        const nm_ws_span_t *const span=next.span+k;
        if(span->flags&NM_WS_LIVE) { if((span->flags&NM_WS_CONE) || span->live.side>1u || span->live.zero || span->live.face>=65536u) ok=0; }
        else for(unsigned a=0;a<3;++a) if(!ws_finite(span->apex[a])) ok=0;
        if(!ok || (unsigned)(span->flags>>NM_WS_CELL_SHIFT)>=next.cells || span->header>=next.headers || !span->strips ||
           span->offset>=next.stream_bytes || (span->offset&3u) || !(starts[span->offset>>5]>>((span->offset>>2)&7u)&1u)) { ok=0; break; }
        /* a cone only under a culled header, its cutoff a cosine not below zero, its axis not zero */
        if((span->flags&NM_WS_CONE) && (!next.header[span->header].cull || span->cutoff<0 || span->cutoff>=32767 ||
           !(span->axis[0]|span->axis[1]|span->axis[2]))) { ok=0; break; }
        uint32_t offset=span->offset,vertices=0;
        for(unsigned n=0;ok && n<span->strips;++n) {
            if(offset>=next.stream_bytes) { ok=0; break; }
            const nm_fd_strip_t *const strip=(const nm_fd_strip_t *)(void *)(next.stream+offset);
            vertices+=strip->count; offset+=nm_ws_strip_bytes(&next,strip->count);
        }
        if(vertices!=span->vertices) ok=0;
    }
    free(starts);
    for(unsigned k=0;ok && k<next.clusters;++k) {
        const float *const b=next.cluster[k].bounds;
        for(unsigned a=0;a<6;++a) if(!ws_finite(b[a])) ok=0;
        for(unsigned a=0;a<3;++a) if(b[a]>b[a+3]) ok=0;
    }
    /* The mesh map and the cells: one cell a mesh, its spans and groups in range and in their list. */
    unsigned mapped=0;
    for(unsigned m=0;ok && m<next.pack_meshes;++m) {
        const unsigned c=next.mesh_cell[m];
        if(c==NM_WS_NONE) continue;
        if(c>=next.cells || next.cell[c].mesh!=m) ok=0;
        ++mapped;
    }
    if(mapped!=next.cells) ok=0;
    for(unsigned c=0;ok && c<next.cells;++c) {
        const nm_ws_cell_t *const cell=next.cell+c;
        if(cell->mesh>=next.pack_meshes || next.mesh_cell[cell->mesh]!=c ||
           (uint64_t)cell->span_first+cell->op_spans+cell->pt_spans>next.spans ||
           (uint64_t)cell->lod_first+cell->lod_count>next.lods) { ok=0; break; }
        unsigned taken=0; /* the clusters its plain spans take: a list's first span starts one */
        for(unsigned k=0;ok && k<(unsigned)cell->op_spans+cell->pt_spans;++k) {
            const nm_ws_span_t *const span=next.span+cell->span_first+k;
            if(next.header[span->header].list!=(k>=cell->op_spans) || (unsigned)(span->flags>>NM_WS_CELL_SHIFT)!=c) ok=0;
            if(span->flags&NM_WS_SAME) { if(!k || k==cell->op_spans) ok=0; }
            else ++taken;
        }
        if((uint64_t)cell->cluster_first+taken>next.clusters) ok=0;
        for(unsigned g=0;ok && g<cell->lod_count;++g) {
            const nm_ws_lod_t *const lod=next.lod+cell->lod_first+g;
            unsigned at_span=lod->span_first;
            if(lod->zero || (g && lod->group<=lod[-1].group)) { ok=0; break; }
            for(unsigned level=0;ok && level<3;++level) for(unsigned list=0;ok && list<2;++list)
                for(unsigned k=0;ok && k<lod->count[level][list];++k,++at_span)
                    if(at_span>=next.spans || next.header[next.span[at_span].header].list!=list ||
                       (unsigned)(next.span[at_span].flags>>NM_WS_CELL_SHIFT)!=c || (next.span[at_span].flags&(NM_WS_SAME|NM_WS_LIVE))) ok=0;
        }
    }
    if(!ok) { free(storage); return 0; }
    *pack=next;
    return 1;
}

int nm_ws_load(nm_ws_pack_t *pack,const char *path,unsigned slot,unsigned stage) {
    if(!pack || pack->storage || !path) return 0;
    FILE *file=fopen(path,"rb");
    if(!file) return 0;
    uint32_t h[2];
    int ok=fread(h,1,sizeof(h),file)==sizeof(h) && h[0]==NM_WS_MAGIC && h[1]>=64u && h[1]<=(16u<<20);
    uint8_t *storage=ok ? nm_alloc(h[1]) : NULL;
    if(ok && storage) {
        nm_memcpy(storage,h,sizeof(h));
        ok=fread(storage+sizeof(h),1,h[1]-sizeof(h),file)==h[1]-sizeof(h) && fgetc(file)==EOF && !ferror(file);
    } else ok=0;
    if(fclose(file)) ok=0;
    if(!ok) { free(storage); return 0; }
    return nm_ws_open(pack,storage,h[1],slot,stage);
}
#endif
