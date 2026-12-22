#ifndef DAYTONA_NATIVE_DRAW_DISTANCE_H
#define DAYTONA_NATIVE_DRAW_DISTANCE_H
/* Draw distance (make NATIVE_FAR_DIRECT=1; the debug menu's row, code/debug_menu.c). Render only: no gameplay code
 * reads it. Enhanced (the default at power-on): the arcade's 5x5 window of cells, and far direct's blocks of the
 * camera's road section plus the world objects of the cells that section sees past the window (include/far_direct.h).
 * Arcade: the window alone and the world objects by the arcade's bitmaps only, the arcade's picture. The course's .dfd
 * stays resident either way; a change shows from the next frame (code/render/scene/practice.c). */
#define NM_DRAW_DISTANCE_ARCADE 0
#define NM_DRAW_DISTANCE_ENHANCED 1
#if NM_FAR_DIRECT
extern int nm_draw_distance;
#endif
#endif
