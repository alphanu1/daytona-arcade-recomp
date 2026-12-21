/* SDL's CMake build skips its iOS main(); this is the same three lines as SDL_uikit_main.c.
   It starts UIApplication, which then calls our SDL_main (the renamed main() in main.cpp). */
#include "SDL.h"
#ifdef main
#undef main
#endif
extern int SDL_UIKitRunApp(int argc, char *argv[], int (*mainFunction)(int, char *[]));
int main(int argc, char *argv[])
{
    return SDL_UIKitRunApp(argc, argv, SDL_main);
}
