#pragma once

#include <switch.h>
#include "blacklist.h"

#define MAX_APPS 256

typedef enum {
    LOOKUP_NS_STORAGE,
    LOOKUP_NS_V2,
    LOOKUP_NS_CACHE,
    LOOKUP_FS,
    LOOKUP_METHOD_COUNT,
} LookupMethod;

extern const char *const lookup_method_names[LOOKUP_METHOD_COUNT];

typedef struct {
    u64 application_id;
    char name[0x201];
    char display_version[0x10];
    bool has_update;
    bool name_found;
    Result lookup_rc[LOOKUP_METHOD_COUNT];
    u32 installed_version;     // raw version of the installed update, 0 for the base game
    u32 launch_required;       // console's launch-required version (0 if unknown)
    int backup_count;          // complete update backups on the SD card
    char saved_versions[96];   // their versions, newest first, e.g. "1.2.1 / 1.1.2"
    int update_file_count;     // this game's updates copied from a PC (any of the VersionForge folders)
    int dlc_file_count;        // its DLC copied from a PC
    int dlc_installed;         // its DLC installed on the console
    int game_file_count;       // the game itself copied from a PC
    bool base_installed;       // the game itself is installed in system memory or on the SD card
    bool content_found;        // game files found in system memory, on the SD card or on a game card
    bool on_game_card;         // the base game is on the inserted game card
    BlacklistEntry blacklist;
    bool list_found;           // the game has an entry in Nintendo's version list
    u32 list_available;        // newest update the version list knows of (raw version)
} AppEntry;

typedef struct {
    AppEntry entries[MAX_APPS];
    s32 count;
} AppList;

Result app_list_init(void);
void app_list_exit(void);
// Lists every installed game, sorted by name.
Result app_list_get(AppList *out);
// Re-reads one game after its content changed.
void app_entry_refresh(AppEntry *e);

// True when the console's launch-required version is above what is installed.
static inline bool app_needs_launch_fix(const AppEntry *e) {
    return e->launch_required > e->installed_version;
}

// True when the console offers a newer update ("A new update is available") at launch.
static inline bool app_update_offered(const AppEntry *e) {
    return e->list_found && e->list_available > e->installed_version;
}

// True when Nintendo's blacklist stops the installed version from starting.
static inline bool app_blacklisted(const AppEntry *e) {
    return blacklist_blocks(&e->blacklist, e->installed_version);
}
