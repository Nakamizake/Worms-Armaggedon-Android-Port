/* Settings store (settings.c): registry keys by full path, win.ini sections. */
#ifndef WA_SETTINGS_H
#define WA_SETTINGS_H

#include <stddef.h>
#include <stdint.h>

/* Registry. Paths are full: "HKEY_CURRENT_USER\\Software\\...". Results are
 * Win32 error codes (0, 2 = not found, 234 = more data, 259 = no more items). */
const char *reg_root_path(uint32_t hkey);
int reg_join(const char *base, const char *sub, char *out, size_t n);
int reg_key_exists(const char *path);
void reg_key_create(const char *path);
int reg_key_delete(const char *path);
int reg_value_get(const char *path, const char *name, uint32_t *type, void *data, uint32_t *size);
void reg_value_set(const char *path, const char *name, uint32_t type, const void *data, uint32_t size);
int reg_value_delete(const char *path, const char *name);
int reg_enum_subkey(const char *path, uint32_t index, char *out, size_t n);

/* win.ini */
int ini_get(const char *sec, const char *key, char *out, size_t n);
void ini_set(const char *sec, const char *key, const char *value);   /* value NULL: delete */
void ini_delete_section(const char *sec);

#endif
