/* Guest paths (R3): the guest always sees Windows paths ("C:\Program Files\SquareEnix\...",
 * relative paths, doubled separators, "/" or "\"). vfs keeps the
 * guest's current directory itself - the host's is never consulted - normalises every path to an
 * absolute Windows form, and maps it to a host path through a mount table:
 *   Windows x64: no mounts needed; the normalised path is the host path.
 *   macOS: the player's install mounted where the retail installer put it, e.g.
 *          "C:\Program Files\SquareEnix\FINAL FANTASY XIV" -> "/Users/x/FINAL FANTASY XIV 1.23b".
 * Guest strings are code page 1252 (k32.c); host paths are UTF-8. */
#pragma once

#include <stddef.h>

void vfs_init(const char* guest_cwd);
/* Adds a mapping: guest paths under guest_prefix live under host_prefix. Longest prefix wins. */
void vfs_mount(const char* guest_prefix, const char* host_prefix);

/* The absolute, normalised guest form of a guest path (GetFullPathNameA). 0 if it does not fit. */
int vfs_full_path(const char* guest, char* out, size_t n);
/* 1 for a folder above a mount point that maps nowhere itself ("C:\", "C:\users" over
 * "C:\users\Player"): it exists, as on Windows, though nothing can be made in it. */
int vfs_is_mount_ancestor(const char* guest);
/* The host path for a guest path. 0 if it maps nowhere. */
int vfs_host_path(const char* guest, char* host, size_t n);

/* A folder whose files never change while the game runs (the install's game data). Files found
 * missing under it are remembered, so the game's repeated checks for optional files it never
 * shipped are answered from memory: no disk access and no log line. */
void vfs_set_static(const char* guest_prefix);
/* 1 if the guest path lies under the static folder. */
int vfs_is_static(const char* guest);
/* A file under the static folder already found missing: 1 (the file) or 2 (a folder on the way);
 * 0 if not known missing. */
int vfs_known_missing(const char* guest);
/* Remembers a missing file under the static folder (ignored elsewhere); path_missing: a folder on
 * the way was missing. */
void vfs_note_missing(const char* guest, int path_missing);

/* The guest is about to make or write a file or folder: under the static folder, the missing
 * files remembered are forgotten. */
void vfs_changed(const char* guest);

const char* vfs_cwd(void);
/* Changes the guest's current directory (it must exist). */
int vfs_set_cwd(const char* guest);
