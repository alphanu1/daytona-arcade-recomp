#ifndef DAYTONA_NATIVE_BOOT_SPLASH_H
#define DAYTONA_NATIVE_BOOT_SPLASH_H
/* make NATIVE_SPLASH=1 (local.cfg.mk; the default of a game build): the AICAflow splash at power-on, AICAflow's
 * driver/splash (libaicaflow_splash.a, <aicaflow/splash.h>): its logo and sound play while the first scene loads.
 *
 * The load runs as the scene loader's job (scene_loader.h), as the attract's does in the title's frames: the
 * splash waits for the PVR in pvr_wait_ready, which this build wraps (code/audio/idle_wait.c), so the job gets
 * the idle time of every splash frame and never runs while the splash draws (the store queues, the PVR and the
 * heap are each used by one thread at a time, and dcload's reads, which hold the CPU, fit the waits). The logo
 * stays up until the job is done; START or A fades it out as soon as that is so.
 *
 * AICAflow is the splash's alone while it plays (its DSP program, bank and flow): the caller starts AICAflow
 * before (nm_sound_start), the job must not touch it, and the game's own sound (nm_sound_init: the effects' bank
 * and flows; the music follows from the first scene's commands) loads after the splash has freed its own. */
#include "scene_loader.h"

/* Runs LOAD behind the splash, then starts the game's sound from ASSET_ROOT. The PVR's fog registers and
 * background colour, which the splash sets, are the game's again when it returns. Returns LOAD's result.
 * Before enj_state_run, after nm_loader_init. */
int nm_boot_splash(nm_loader_job_t load, const char *asset_root);
#endif
