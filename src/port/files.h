/* Guest paths on the host (files.c). */
#ifndef WA_FILES_H
#define WA_FILES_H

#include <stddef.h>
#include <stdint.h>

#define GPATH_MAX 520

enum { PATH_NONE, PATH_FILE, PATH_DIR };

extern char g_cur_dir[GPATH_MAX];   /* guest current directory, absolute */

/* Absolute, normalized guest path ("C:\WA\User"). 0 if unusable. */
int path_guest_abs(const char *in, char *out, size_t n);
/* Host path of an existing guest path (overlay first, then the game folder);
 * returns its type. With PATH_NONE, host holds the overlay path. */
int path_lookup(const char *gabs, char *host, size_t n);
/* Host path in the overlay (where writes go), whether or not it exists. */
void path_overlay(const char *gabs, char *host, size_t n);
/* Type of the path in the game folder (and its host path there). */
int path_in_game(const char *gabs, char *host, size_t n);
int path_parent_exists(const char *gabs);
/* Deletes a file: the overlay copy goes, a game folder file is whited out.
 * 1 if there was one, 0 if not, -1 if the host refused. */
int path_remove(const char *gabs);
void path_whiteout(const char *gabs);
void path_make_overlay_parent(const char *gabs);
int path_type(const char *host);

/* Matching and names. */
int path_wild_match(const char *pattern, const char *name);
int path_name_eq(const char *a, const char *b);
void path_host_to_guest_name(const char *utf8, char *out, size_t n);

typedef struct {
    char name[260];
    int is_dir;
    uint64_t size;
    int64_t mtime, ctime;    /* SDL_Time: ns since 1970 */
} PathEntry;
/* Entries of a guest directory matching pattern; free *out with SDL_free. */
int path_list(const char *gabs_dir, const char *pattern, PathEntry **out);

#endif
