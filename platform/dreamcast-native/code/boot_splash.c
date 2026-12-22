/* The AICAflow splash at power-on: see include/boot_splash.h. Outside the LTO unit (Makefile); nothing of it is
 * compiled without NATIVE_SPLASH=1. */
#ifdef NM_SPLASH
#include "boot_splash.h"
#include "audio/sound.h"
#include <aicaflow/splash.h>
#include <enDjinn/enj_enDjinn.h>
#include <arch/timer.h>
#include <dc/pvr.h>
#include <stdint.h>
#include <stdio.h>

#define FOG_TABLE_WORDS 128u

static bool load_done(void *unused) { (void)unused; return !nm_loader_busy(); }

int nm_boot_splash(nm_loader_job_t load, const char *asset_root) {
    /* The splash writes the fog colour, density and table: the registers as they are now come back after it. */
    uint32_t fog_table[FOG_TABLE_WORDS];
    const uint32_t fog_color = PVR_GET(PVR_FOG_TABLE_COLOR), fog_density = PVR_GET(PVR_FOG_DENSITY);
    for (unsigned i = 0; i < FOG_TABLE_WORDS; ++i) fog_table[i] = PVR_GET(PVR_FOG_TABLE_BASE + 4u * i);

    const uint64_t begin = timer_us_gettime64();
    /* Without a loader thread the job runs here, at once, and the splash plays after it. */
    const int started = nm_loader_start(load, NULL, "boot");
    afx_splash_options_t options = AFX_SPLASH_DEFAULTS;
    options.sound = nm_sound_start() != 0; /* AICAflow did not start: the picture alone */
    options.ready = load_done;
    const int sound = afx_splash_run(&options);
    /* The splash returns only once the job is done; this is the job's result (and its rest, should that change). */
    const int loaded = started ? nm_loader_finish() : load(NULL);
    const uint64_t end = timer_us_gettime64();

    PVR_SET(PVR_FOG_TABLE_COLOR, fog_color);
    PVR_SET(PVR_FOG_DENSITY, fog_density);
    for (unsigned i = 0; i < FOG_TABLE_WORDS; ++i) PVR_SET(PVR_FOG_TABLE_BASE + 4u * i, fog_table[i]);
#ifdef NM_DIAG_NO_SKY
    pvr_set_bg_color(0.31f, 0.50f, 0.75f); /* as code/main.c */
#else
    const enj_color_t background = enj_state_get()->video.bg_color; /* as enj_state_startup set it */
    pvr_set_bg_color(background.r / 255.0f, background.g / 255.0f, background.b / 255.0f);
#endif
    /* One empty frame in the game's background colour: a skipped splash leaves its last, nearly faded frame on
     * the screen, and the game's sound loads before the first scene draws. */
    pvr_wait_ready();
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_OP_POLY);
    pvr_list_finish();
    pvr_scene_finish();

    /* The splash has freed its bank, flow and DSP program: the game's sound from here. */
    (void)nm_sound_init(asset_root);
    printf("Native splash: %lu ms%s; the game's sound started %lu ms after it\n", (unsigned long)((end - begin) / 1000u),
           !options.sound ? ", silent (AICAflow not started)" : sound ? ", silent (its sound was refused)" : "",
           (unsigned long)((timer_us_gettime64() - end) / 1000u));
    if (sound && options.sound) printf("Native splash: AICAflow refused its sound (%d)\n", sound);
    return loaded;
}
#endif
