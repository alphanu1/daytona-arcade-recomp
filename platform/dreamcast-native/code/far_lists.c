#include "far_lists.h"
#include "nm_mem.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

void nm_far_unload(nm_far_pack_t *pack) {
    if(pack) { free(pack->storage); nm_memset(pack,0,sizeof(*pack)); }
}

int nm_far_load(nm_far_pack_t *pack,const char *path,unsigned slot,unsigned cell_instances) {
    const uint32_t endian=1;
    if(!pack || pack->storage || !path || *(const uint8_t *)&endian!=1) return 0;
    FILE *file=fopen(path,"rb");
    if(!file) return 0;
    uint32_t h[8];
    nm_far_pack_t next={0};
    int ok=fread(h,1,sizeof(h),file)==sizeof(h) && h[0]==NM_FAR_MAGIC && h[2]==slot && h[3] && h[4] &&
        h[5] && h[5]<=4096 && (h[5]+h[4]-1)/h[4]==h[3] && h[6]<=65535 && !h[7] &&
        h[1]==((32u+12u*h[5]+4u*(h[3]+1u)+2u*h[6]+3u)&~3u);
    if(ok) {
        next.storage=nm_alloc(h[1]-32u);
        ok=next.storage && fread(next.storage,1,h[1]-32u,file)==h[1]-32u && fgetc(file)==EOF && !ferror(file);
    }
    if(fclose(file)) ok=0;
    if(ok) {
        const uint8_t *data=next.storage;
        next.slot=h[2]; next.sections=h[3]; next.section_records=h[4]; next.records=h[5]; next.entries=h[6];
        next.points=(const float (*)[3])data;
        next.starts=(const uint32_t *)(data+12u*h[5]);
        next.instances=(const uint16_t *)(data+12u*h[5]+4u*(h[3]+1u));
        for(unsigned i=0;i<next.records && ok;++i)
            for(unsigned a=0;a<3;++a) if(!isfinite(next.points[i][a])) ok=0;
        if(next.starts[0] || next.starts[next.sections]!=next.entries) ok=0;
        for(unsigned s=0;s<next.sections && ok;++s) if(next.starts[s]>next.starts[s+1]) ok=0;
        for(unsigned e=0;e<next.entries && ok;++e) if(next.instances[e]>=cell_instances) ok=0;
    }
    if(!ok) { nm_far_unload(&next); return 0; }
    *pack=next;
    return 1;
}
