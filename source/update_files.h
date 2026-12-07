#pragma once

#include <stdio.h>
#include <switch.h>

// Updates copied from a PC: .nsp files, or folders holding an update's unzipped files
// (.nca, .cnmt.nca, .tik, .cert). Folders may sit up to two levels deep in here.
#define UPDATE_FILES_PATH "sdmc:/VersionForge/updates"

#define MAX_UPDATE_SOURCES 32
#define MAX_SOURCE_FILES   64

typedef struct {
    char name[64];   // e.g. "e7b6088c36eb74a78676ac8b8c45f848.nca"
    u64 offset;      // where it starts inside the .nsp (0 for a folder's files)
    u64 size;
} SourceFile;

typedef struct {
    char path[512];   // the .nsp file, or the folder
    char label[96];   // the file or folder name, shown in menus
    bool is_nsp;
    u64 title_id;     // from the ticket's rights ID; 0 without a ticket
    SourceFile files[MAX_SOURCE_FILES];
    int count;
} UpdateSource;

// Reads UPDATE_FILES_PATH (creating it if needed). Results stay until the next scan.
void update_files_scan(void);
// The sources holding an update for this game; returns how many (at most max).
int update_files_for(u64 application_id, const UpdateSource **out, int max);

const SourceFile *update_source_find(const UpdateSource *src, const char *name);
const SourceFile *update_source_find_suffix(const UpdateSource *src, const char *suffix);
// Opens the file positioned at its first byte, or returns NULL.
FILE *update_source_open(const UpdateSource *src, const SourceFile *f);
// Reads a small file (ticket, certificate) whole. Free *out when done.
Result update_source_read(const UpdateSource *src, const SourceFile *f, void **out, size_t *out_size);

// Copies the 16-byte rights ID out of a ticket. False when the ticket can't be read.
bool update_ticket_rights_id(const void *tik, size_t size, u8 *out);
