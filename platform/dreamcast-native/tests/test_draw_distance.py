"""The draw distance (include/render/scene/draw_distance.h) and the debug menu (code/debug_menu.c): render only."""
from pathlib import Path
import re

root = Path(__file__).resolve().parents[1]
code = root / "code"
# Only the render scene and the menu name the setting: no gameplay unit reads it.
readers = sorted(str(p.relative_to(code)) for p in code.rglob("*.c") if "nm_draw_distance" in p.read_text())
assert readers == ["debug_menu.c", "render/scene/practice.c"], readers
for name in ("practice.c", "drive.c", "contact.c", "road.c", "path.c", "visibility.c", "gameplay/results.c"):
    assert "draw_distance" not in (code / name).read_text(), name

render = (code / "render/scene/practice.c").read_text()
scenery = render.split("int nm_practice_render_scenery(", 1)[1].split("\nint nm_practice_render_check_transform", 1)[0]
# One answer a frame for the section, the far objects and the far blocks; nothing of far direct outside it.
assert scenery.count("practice_far_on(scene)") == 1
assert "if(far_on) {" in scenery and "far_section=nm_fd_section(" in scenery
assert "if(far_on && scene->far_direct.object_cells) {" in scenery
assert "if(far_on) practice_far_direct(scene,far_section);" in scenery
assert "far_direct.storage" not in scenery
rule = render.split("static inline int practice_far_on(", 1)[1].split("\n}", 1)[0]
assert "nm_draw_distance!=NM_DRAW_DISTANCE_ARCADE" in rule and "scene->far_direct.storage" in rule
assert "int nm_draw_distance=NM_DRAW_DISTANCE_ENHANCED;" in render  # Enhanced at power-on

# The renderer: a frame without a far frame queues no far list and leaves no far TA count to the next one.
sub = (root / "include/render/models/model_submission.h").read_text()
prepare = sub.split("static void sq_fd_prepare(void) {", 1)[1].split("\n}\n", 1)[0]
head = prepare.split("if(!wanted) {", 1)
assert head[0].strip().startswith("sq_fd_frame.spans[0]=sq_fd_frame.spans[1]=0; sq_fd_frame.ready=0;")
assert "sq_fd_last_vertices=0;" in head[1].split("}", 1)[0]
assert "if(sq_fd_frame.spans[0]) enj_render_list_add(PVR_LIST_OP_POLY,sq_fd_submit" in sub

# The menu: only with NM_DEBUG_MENU, its row the setting, Enhanced and Arcade its labels.
menu = (code / "debug_menu.c").read_text()
assert menu.lstrip().split("\n")[2].startswith("#ifdef NM_DEBUG_MENU") or "#ifdef NM_DEBUG_MENU" in menu.split("#include", 1)[0]
assert '{"Arcade", "Enhanced"}' in menu and ".value = &nm_draw_distance" in menu
# The steering rows: only where the pad is read, applied on the menu's close (between frames), power-on = the build's.
steer = menu.split("#if !defined(NATIVE_RACE_SCRIPT) && !defined(NATIVE_DRIVING_TEST)", 1)[1].split("#else", 1)[0]
assert "steer_curve = (float)NM_STEER_CURVE;" in steer and "steer_deadzone = NM_STEER_DEADZONE;" in steer
assert menu.count(".on_change = steer_change,\n     .apply_on_close = 1}") == 2
game = (code / "practice.c").read_text()
assert "nm_steer_table_build(practice_steer_table,(double)curve,deadzone);" in game
hooks = game.split("#ifdef NM_DEBUG_MENU\n/* The debug menu (include/debug_menu.h", 1)[1].split("\n#endif\n#ifdef NM_SPLASH", 1)[0]
assert "nm_practice_render_enqueue(&practice)" in hooks
assert "practice.frame_clock=(nm_frame_clock_t){0}" in hooks and "practice.last_us=0" in hooks
assert not re.search(r"practice\.(race|intro|state)\.[a-z_]+\s*=", hooks), "the menu writes no simulation state"
# The rows' saved values (debug_menu.h nm_debug_menu_settings_boot): applied once at boot right after the save's load,
# only where the menu is registered; written only from the menu's close and only when a value changed.
boot = game.split("int nm_practice_run(const char *root) {", 1)[1].split("\n}\n", 1)[0]
load = boot.split("nm_game_save_boot(nm_race_record_seeds,1);\n#endif\n", 1)[1]
assert load.startswith("#if defined(NM_DEBUG_MENU) && !defined(NATIVE_RACE_SCRIPT) && !defined(NATIVE_DRIVING_TEST)\n"
                       "    nm_debug_menu_settings_boot();"), load[:200]
assert game.count("nm_debug_menu_settings_boot") == 1
applied = menu.split("void nm_debug_menu_settings_boot(void) {", 1)[1].split("\n}\n", 1)[0]
assert "status.boot != NM_SAVE_OK) return;" in applied and "nm_practice_menu_steer(" in applied
assert menu.count("nm_game_save_request()") == 1
close = menu.split("static void menu_close(void *data) {", 1)[1].split("\n}\n", 1)[0]
assert "if (memcmp(&s, nm_game_settings(), sizeof(s)) && nm_game_settings_set(&s)) nm_game_save_request();" in close
assert menu.split("#if NM_MENU_STEERING\n/* The player's settings", 1)[0].count("nm_game_settings") == 0
config = (root / "local.cfg.mk").read_text()
assert "NATIVE_DEBUG_MENU ?= 1" in config and "ENJ_DEBUG_MENU := 1" in config
print("PASS: draw distance: render scene and menu only, one far answer a frame, no stale far frame, Enhanced at "
      "power-on; menu hooks hold the frame and restart the clock without simulation writes; the rows' saved values applied at boot "
      "in menu builds only, written from the menu's close only")
