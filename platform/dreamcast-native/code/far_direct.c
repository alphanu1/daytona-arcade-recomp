/* make NATIVE_FAR_DIRECT=1 only (a NATIVE_FAR_DIRECT=0 build stays as it was); host checks define NM_FAR_DIRECT. */
#if NM_FAR_DIRECT
#include "far_direct.h"
#include "nm_mem.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

void nm_fd_unload(nm_fd_pack_t *pack) {
    if(pack) { free(pack->storage); nm_memset(pack,0,sizeof(*pack)); }
}

static size_t fd_align(size_t at) { return (at+31u)&~(size_t)31u; }

static int fd_finite(float value) {
    uint32_t bits;
    nm_memcpy(&bits,&value,sizeof(bits));
    return (bits&0x7f800000u)!=0x7f800000u;
}

/* Every index and offset of the file (include/far_direct.h): the tables in order, the stream strip by strip, each
 * span on strip boundaries of its block's stream with the vertices it states. */
int nm_fd_open(nm_fd_pack_t *pack,void *storage,size_t size,unsigned slot,unsigned stage) {
    const uint32_t endian=1;
    nm_fd_pack_t next={0};
    next.storage=storage;
    int ok=pack && !pack->storage && storage && size>=64 && *(const uint8_t *)&endian==1 && !((uintptr_t)storage&31u);
    const uint32_t *h=storage;
    ok=ok && h[0]==NM_FD_MAGIC && h[1]==size && h[2]==slot && h[3] && h[4] && h[5] && h[5]<=65536 &&
        (h[5]+h[4]-1u)/h[4]==h[3] && h[6] && h[6]<=65535 && h[7] && h[7]<=65535 && h[12]==stage && h[13]<=(NM_FD_INDEXED|NM_FD_OBJECTS) && h[8]<=65535;
    if(!ok) { free(storage); return 0; }
    next.slot=h[2]; next.sections=h[3]; next.section_records=h[4]; next.records=h[5]; next.blocks=h[6];
    next.headers=h[7]; next.spans=h[8]; next.strips=h[9]; next.vertices=h[10]; next.entries=h[11]; next.stage=h[12];
    next.flags=h[13]; next.refs=h[15];
    uint8_t *const data=storage;
    size_t at=64;
    const size_t points=at; at=fd_align(at+12u*(size_t)next.records);
    const size_t sections=at; at=fd_align(at+16u*(size_t)next.sections);
    const size_t entries=at; at=fd_align(at+4u*(size_t)next.entries);
    const size_t blocks=at; at=fd_align(at+32u*(size_t)next.blocks);
    const size_t headers=at; at=fd_align(at+8u*(size_t)next.headers);
    const size_t spans=at; at=fd_align(at+12u*(size_t)next.spans);
    const size_t refs=at; at=fd_align(at+2u*(size_t)next.refs);
    const size_t stream=at;
    const uint64_t stream_bytes=h[14];
    const size_t objects=fd_align(stream+(size_t)stream_bytes);
    ok=stream_bytes<UINT32_MAX && objects+(next.flags&NM_FD_OBJECTS ? 32u*(size_t)next.sections : 0u)==size &&
        (next.flags&NM_FD_INDEXED || stream_bytes==8u*(uint64_t)next.strips+16u*(uint64_t)next.vertices);
    if(ok) {
        next.points=(const float (*)[3])(void *)(data+points);
        next.section=(const nm_fd_section_t *)(void *)(data+sections);
        next.entry=(const nm_fd_entry_t *)(void *)(data+entries);
        next.block=(const nm_fd_block_t *)(void *)(data+blocks);
        next.header=(const nm_fd_header_t *)(void *)(data+headers);
        next.span=(const nm_fd_span_t *)(void *)(data+spans);
        next.ref=(const uint16_t *)(void *)(data+refs);
        next.stream=data+stream; next.stream_bytes=(uint32_t)stream_bytes;
        next.object_cells=next.flags&NM_FD_OBJECTS ? (const uint32_t (*)[8])(void *)(data+objects) : NULL;
    }
    for(unsigned i=0;ok && i<next.records;++i)
        for(unsigned a=0;a<3;++a) if(!fd_finite(next.points[i][a])) ok=0;
    for(unsigned b=0;ok && b<next.blocks;++b) {
        const nm_fd_block_t *const block=next.block+b;
        for(unsigned a=0;a<6;++a) if(!fd_finite(block->bounds[a])) ok=0;
        for(unsigned a=0;a<3;++a) if(block->bounds[a]>block->bounds[a+3]) ok=0;
        if(block->cell>=256 || (!(next.flags&NM_FD_INDEXED) && (block->mesh || block->vertex_first))) ok=0;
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
            if(strip->count<3 || strip->argb || offset+nm_fd_strip_bytes(&next,strip->count)>next.stream_bytes) { ok=0; break; }
            starts[offset>>5]|=(uint8_t)(1u<<((offset>>2)&7u));
            if(!(next.flags&NM_FD_INDEXED)) {
                const nm_fd_vertex_t *const vertex=(const nm_fd_vertex_t *)(void *)(strip+1);
                for(unsigned v=0;v<strip->count && ok;++v)
                    if(!fd_finite(vertex[v].x) || !fd_finite(vertex[v].y) || !fd_finite(vertex[v].z)) ok=0;
            } /* indexed: the renderer checks each index against its block's mesh (nm_render_far_direct_attach) */
            offset+=nm_fd_strip_bytes(&next,strip->count); ++strips; vertices+=strip->count;
        }
        if(strips!=next.strips || vertices!=next.vertices) ok=0;
    }
    /* Every span on strip boundaries with the vertices it states. */
    for(unsigned k=0;ok && k<next.spans;++k) {
        const nm_fd_span_t *const span=next.span+k;
        if(span->block>=next.blocks || span->header>=next.headers || !span->strips || span->offset>=next.stream_bytes ||
           (span->offset&3u) || !(starts[span->offset>>5]>>((span->offset>>2)&7u)&1u)) { ok=0; break; }
        uint32_t offset=span->offset,vertices=0;
        for(unsigned n=0;ok && n<span->strips;++n) {
            if(offset>=next.stream_bytes) { ok=0; break; }
            const nm_fd_strip_t *const strip=(const nm_fd_strip_t *)(void *)(next.stream+offset);
            vertices+=strip->count; offset+=nm_fd_strip_bytes(&next,strip->count);
        }
        if(vertices!=span->vertices) ok=0;
    }
    for(unsigned s=0;ok && s<next.sections;++s) {
        const nm_fd_section_t *const section=next.section+s;
        if(section->zero || (uint64_t)section->block_first+section->block_count>next.entries ||
           (uint64_t)section->span_first+section->op_spans+section->pt_spans>next.refs) { ok=0; break; }
        for(unsigned e=section->block_first;ok && e<section->block_first+section->block_count;++e)
            if(next.entry[e].block>=next.blocks) ok=0;
        for(unsigned k=section->span_first;ok && k<section->span_first+section->op_spans+section->pt_spans;++k) {
            if(next.ref[k]>=next.spans) { ok=0; break; }
            const nm_fd_span_t *const span=next.span+next.ref[k];
            const int pt=k>=section->span_first+section->op_spans;
            /* its list, and its block one the section lists */
            int listed=0;
            for(unsigned e=section->block_first;e<section->block_first+section->block_count;++e) listed|=next.entry[e].block==span->block;
            if(!listed || next.header[span->header].list!=(unsigned)pt) ok=0;
        }
    }
    free(starts);
    if(!ok) { free(storage); return 0; }
    *pack=next;
    return 1;
}

int nm_fd_load(nm_fd_pack_t *pack,const char *path,unsigned slot,unsigned stage) {
    if(!pack || pack->storage || !path) return 0;
    FILE *file=fopen(path,"rb");
    if(!file) return 0;
    uint32_t h[2];
    int ok=fread(h,1,sizeof(h),file)==sizeof(h) && h[0]==NM_FD_MAGIC && h[1]>=64u && h[1]<=(16u<<20);
    uint8_t *storage=ok ? nm_alloc(h[1]) : NULL;
    if(ok && storage) {
        nm_memcpy(storage,h,sizeof(h));
        ok=fread(storage+sizeof(h),1,h[1]-sizeof(h),file)==h[1]-sizeof(h) && fgetc(file)==EOF && !ferror(file);
    } else ok=0;
    if(fclose(file)) ok=0;
    if(!ok) { free(storage); return 0; }
    return nm_fd_open(pack,storage,h[1],slot,stage);
}
#endif
