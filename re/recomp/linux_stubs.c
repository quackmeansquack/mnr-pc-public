/* (empty) The TEMPORARY headless stubs for the Linux build are all gone: present (present_sdl.c, step 3.1), input
 * (input_sdl.c, 3.3), audio (audio_core.c + audio_sdl.c, 3.2) and voice (voice_core.c + voice_sdl.c, 3.2) have their
 * real files. This file stays in build.py's HOST_FILES, empty, only so it overwrites the older copy in existing output
 * directories (a full build compiles every .c there, and the old stubs would define audio_* / voice_* twice). Delete it
 * and its HOST_FILES entry once nobody has such an output directory left. */
