/* Offline driving-camera poses along the opponent routes (host only, render data): every STEP-th record of each route,
 * the four race views (VR1..VR4), the car at -20, 0 and +20 degrees to its travel, each with the arcade's cell
 * window (nm_scenery_select, as the race selects it). tools/far_direct.py and far_lod.py read them (POSES): a
 * section's eyes, the faces whose back every pose of a section sees. The recipe makes poses-drv-cC.txt with STEP 4.
 *
 * usage: far_poses drive.dnd scenery.dnv course step out.txt route0.dnp [route1.dnp ...]
 * out lines: "course c route r rec i vw v yaw y view h0..h11 cells w0..w15" (the view matrix and the window's
 *   16 bitmap words in hex; the view's words are the floats' bits)
 * Host build (from platform/dreamcast-native):
 *   cc -std=c11 -O2 -fno-fast-math -ffp-contract=off -Iinclude -I<headers>/race-start-data tools/far_poses.c
 *      code/{drive,visibility,path,contact}.c -lm */
#include "race_view.h"
#include "visibility.h"
#include "path.h"
#include "race_start_data.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc,char **argv) {
    if(argc<7) return 2;
    nm_drive_params_t *p=nm_drive_load(argv[1]);
    nm_scenery_pack_t sc={0};
    if(!p || !nm_scenery_load(&sc,argv[2])) { fprintf(stderr,"load\n"); return 1; }
    const unsigned course=(unsigned)atoi(argv[3]), step=(unsigned)atoi(argv[4]);
    FILE *out=fopen(argv[5],"w");
    static const int16_t yaw_off[3]={-3641,0,3641}; /* -20, 0, +20 degrees */
    unsigned poses=0, bad=0;
    for(int a=6;a<argc;++a) {
        nm_path_pack_t path={0};
        if(!nm_path_load(&path,argv[a])) { fprintf(stderr,"route %s\n",argv[a]); return 1; }
        for(unsigned i=0;i<path.count;i+=step) {
            const nm_path_row_t *row=path.rows+i, *next=path.rows+(i+1<path.count?i+1:0);
            /* the row's angle fields are a quarter of the car's; heading from travel (yaw = -atan2(dx,dz)) */
            const double dx=next->xyz[0]-row->xyz[0], dz=next->xyz[2]-row->xyz[2];
            const int16_t travel=(int16_t)lround(-atan2(dx,dz)/(2*M_PI)*65536.0);
            for(unsigned v=0;v<4;++v) for(unsigned y=0;y<3;++y) {
                const nm_race_view_preset_t *pr=nm_race_view_presets+v;
                int16_t angles[3];
                const int pitch=row->pitch*4;
                angles[0]=(int16_t)(pitch<0 ? -((-pitch+1)/2) : pitch/2);
                angles[1]=nm_yaw_angle((uint32_t)((int)travel+yaw_off[y]));
                angles[2]=(int16_t)(row->roll*4);
                float eye[3]={0,nm_force_float(pr->words[0]),nm_race_view_eye_z(nm_force_float(pr->words[1]),v,0)};
                (void)nm_race_view_eye_turn(p,course,v,angles[0],eye);
                const int16_t authored[3]={pr->pitch,0,0};
                float view[12];
                if(!nm_car_relative_view_spin(p,row->xyz,angles,0,eye,authored,view)) { ++bad; continue; }
                /* scenery origin: the eye forward word, as nm_race_view_scenery_origin */
                const float distance=-nm_force_float(pr->words[1])+10.0f;
                const int16_t heading=angles[1];
                const float x=nm_drive_sine(p,(uint16_t)heading)*distance+row->xyz[0];
                const float z=row->xyz[2]-nm_drive_sine(p,(uint16_t)(heading+16384))*distance;
                uint16_t cell; nm_scenery_cells_t cells; uint32_t bits[16];
                unsigned profile=i<sc.profiles ? i : 0; /* road profiles and route records are one to one */
                if(!nm_contact_scenery_cell(x,z,&cell) ||
                   !nm_scenery_select(&sc,p,cell,profile,x,z,heading,&cells) ||
                   !nm_scenery_bitmaps(&cells,bits)) { ++bad; continue; }
                fprintf(out,"course %u route %u rec %u vw %u yaw %u view",course,path.route,i,v,y);
                for(unsigned k=0;k<12;++k) { uint32_t u; memcpy(&u,view+k,4); fprintf(out," %x",u); }
                fprintf(out," cells");
                for(unsigned k=0;k<16;++k) fprintf(out," %x",bits[k]);
                fprintf(out,"\n"); ++poses;
            }
        }
        nm_path_unload(&path);
    }
    fclose(out);
    fprintf(stderr,"course %u: %u poses, %u skipped, %u profiles\n",course,poses,bad,sc.profiles);
    return 0;
}
