/* pcsettings.h: pc_settings.ini (mnr_settings_path()), the PC build's own settings (volume, push to talk, microphone).
 * Windows: exactly the Win32 calls the runtime always made (GetPrivateProfileIntA / GetPrivateProfileStringA /
 * WritePrivateProfileStringA on mnr_settings_path()). Elsewhere: a small INI reader/writer with the same rules for what
 * the runtime uses: [section] and key=value lines, section and key names case-insensitive, blanks around names and
 * values ignored, a value in matching quotes loses them, lines starting with ';' are comments; a write replaces the key's
 * line in place (or adds the key at the end of its section, or the section at the end of the file) and keeps every other
 * line as it was. */
#pragma once
#include <stddef.h>

/* GetPrivateProfileIntA: the key's value as a decimal integer (leading digits, optional sign); def if the key is
 * missing or empty; 0 if the value has no digits. */
int  pcs_get_int(const char *section, const char *key, int def);
/* GetPrivateProfileStringA: the key's value (def if missing) into out[cap], truncated to cap - 1 bytes. */
void pcs_get_str(const char *section, const char *key, const char *def, char *out, size_t cap);
/* WritePrivateProfileStringA: set key = value (created with its section if missing). 1 ok, 0 failure. */
int  pcs_set_str(const char *section, const char *key, const char *value);

/* The same on any INI file (tests and tools); the functions above use mnr_settings_path(). */
int  pcs_get_int_in(const char *path, const char *section, const char *key, int def);
void pcs_get_str_in(const char *path, const char *section, const char *key, const char *def, char *out, size_t cap);
int  pcs_set_str_in(const char *path, const char *section, const char *key, const char *value);
