#pragma once

#include <stdio.h>
#include <switch.h>

// Updates and DLC copied from a PC: .nsp files, or folders holding an update's unzipped files
// (.nca, .cnmt.nca, .tik, .cert). Folders may sit up to two levels deep in here.
#define UPDATE_FILES_PATH "sdmc:/VersionForge/updates"
// DLC goes here. Both folders are read the same way and sorted by title ID, so a file
// in the "wrong" one still shows up under the right game.
#define DLC_FILES_PATH    "sdmc:/VersionForge/dlc"
#define GAME_FILES_PATH   "sdmc:/VersionForge/games"

// Shared by updates/, dlc/ and games/ together.
#define MAX_UPDATE_SOURCES 128
#define MAX_SOURCE_FILES   64

typedef enum {
    UPDATE_KIND_UPDATE,   // the game's update (patch)
    UPDATE_KIND_DLC,      // one of the game's DLC packs (add-on content)
    UPDATE_KIND_GAME,     // a whole game (application); application_id is ignored
} UpdateKind;

typedef struct {
    char name[64];   // e.g. "e7b6088c36eb74a78676ac8b8c45f848.nca"
    u64 offset;      // where it starts inside the .nsp (0 for a folder's files)
    u64 size;
} SourceFile;

typedef struct {
    char path[512];   // the .nsp file, or the folder
    char label[96];   // the file or folder name, shown in menus
    bool is_nsp;
    u64 title_id;     // from the ticket, else from the file or folder name; 0 if neither has one
    SourceFile files[MAX_SOURCE_FILES];
    int count;
} UpdateSource;

// Files found in the folders that can't be installed as they are (.nsz, .xci, split files
// without their archive bit, unreadable .nsp files).
typedef struct {
    char path[512];    // where it is
    char label[96];    // the file or folder name
    u64 title_id;      // from the name; 0 if it has none
    const char *why;   // two lines: what's wrong and what to do on the PC
} SkippedFile;

// Reads the updates, dlc and games folders (creating them if needed). Results stay until the next scan.
void update_files_scan(void);
// The sources holding this game's update, its DLC, or the game itself; returns how many (at most max).
// With UPDATE_KIND_GAME and application_id 0: every game found, for games the console doesn't have.
int update_files_for(u64 application_id, UpdateKind kind, const UpdateSource **out, int max);
// A name for the game from one of its files' names ("Game [0100...].nsp" -> "Game"), for games
// whose own name can't be read. False when none has one.
bool update_files_name(u64 application_id, char *out, size_t size);
// Skipped files that may belong to this game (or have no title ID); application_id 0 means all.
int update_files_skipped(u64 application_id, const SkippedFile **out, int max);
// Every source found.
int update_files_all(const UpdateSource **out, int max);

// The space a source takes, and deleting it: the .nsp file, or the folder's own files (another
// .nsp sitting in the same folder stays). Folders left empty are removed too, up to the
// updates, dlc or games folder. False when something couldn't be deleted.
u64 update_source_size(const UpdateSource *src);
bool update_source_delete(const UpdateSource *src);
u64 update_skipped_size(const SkippedFile *k);
bool update_skipped_delete(const SkippedFile *k);

// A file's size, or the size of everything in a folder.
u64 sd_path_size(const char *path);
// Deletes a file, or a folder with everything in it.
bool sd_delete_tree(const char *path);

const SourceFile *update_source_find(const UpdateSource *src, const char *name);
const SourceFile *update_source_find_suffix(const UpdateSource *src, const char *suffix);
// Opens the file positioned at its first byte, or returns NULL.
FILE *update_source_open(const UpdateSource *src, const SourceFile *f);
// Reads a small file (ticket, certificate) whole. Free *out when done.
Result update_source_read(const UpdateSource *src, const SourceFile *f, void **out, size_t *out_size);

// Copies the 16-byte rights ID out of a ticket. False when the ticket can't be read.
bool update_ticket_rights_id(const void *tik, size_t size, u8 *out);
