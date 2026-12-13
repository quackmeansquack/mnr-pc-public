/* Trophies (trophy.c): sceNpTrophyUnlockTrophy kept in trophies.json in the save folder, names and icons read from the
 * player's own PS3_GAME/TROPDIR/<id>/TROPHY.TRP at run time, and an in-game banner for each unlock. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define TROPHY_ALREADY_UNLOCKED 0x80022915u   /* SCE_NP_TROPHY_ERROR_ALREADY_UNLOCKED (the game logs it and moves on) */
#define TROPHY_INVALID_ID       0x8002290Fu   /* not in the pack (DLC ids 51 / 65): the game logs "failed" */

/* Unlock one trophy (any thread). Returns 0, TROPHY_ALREADY_UNLOCKED or TROPHY_INVALID_ID; *platinum = the platinum's
 * id when this unlock completed the set, else -1. */
uint32_t trophy_unlock(int id, int *platinum);
/* The banner to show now (the renderers ask each frame, through race_banner): 1 with a key ("#A.<id>.<serial>") and
 * its age in ms. */
int trophy_banner(char *key, size_t cap, int *age);
/* Paint the banner for that key into px (w x h, 0xAARRGGBB); 1 if painted. Render thread. */
int trophy_banner_paint(uint32_t *px, int w, int h, const char *key);
