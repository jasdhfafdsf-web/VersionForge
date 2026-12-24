#pragma once

#include <switch.h>
#include "update_files.h"

#define APP_DATA_PATH    "sdmc:/VersionForge"
#define BACKUP_BASE_PATH APP_DATA_PATH "/backups"

// Before 2.1.0 the data lived in /switch, where the folder showed up in the homebrew menu.
#define OLD_APP_DATA_PATH    "sdmc:/switch/VersionForge"
#define OLD_BACKUP_BASE_PATH OLD_APP_DATA_PATH "/backups"
#define MAX_CONTENT_INFOS 64
#define MAX_UPDATES 128   // also the most DLC listed for one game
#define NCA_READ_BUFFER_SIZE (1024 * 1024)

typedef struct {
    NcmContentMetaKey key;
    NcmStorageId storage;
    char display_version[0x10];
} UpdateEntry;

typedef struct {
    UpdateEntry entries[MAX_UPDATES];
    s32 count;
} UpdateList;

static inline u64 patch_id_for(u64 application_id) {
    return application_id | 0x800;
}

// A game's DLC IDs are its ID + 0x1000 + n, with n from 1.
static inline bool dlc_belongs_to(u64 dlc_id, u64 application_id) {
    return (dlc_id & ~0xFFFULL) == (application_id & ~0xFFFULL) + 0x1000 && (dlc_id & 0xFFF) != 0;
}

// Labels the progress bars use; main.c finishes the same step lines with ui_step_done.
#define BACKUP_STEP_LABEL  "Saving the update to your SD card"
#define RESTORE_STEP_LABEL "Reinstalling the update"
#define INSTALL_STEP_LABEL "Installing from your SD card"
#define SAVE_UPDATE_STEP_LABEL "Saving the update (.nsp) to your SD card"
#define SAVE_DLC_STEP_LABEL "Saving the DLC to your SD card"

// Returned by content_restore_update when the target storage is too full.
#define CONTENT_RC_NO_SPACE MAKERESULT(Module_Libnx, 4000)
// Returned by content_install_update.
#define CONTENT_RC_WRONG_GAME    MAKERESULT(Module_Libnx, 4001)  // not an update for this game
#define CONTENT_RC_MISSING_FILE  MAKERESULT(Module_Libnx, 4002)  // a file the update lists is absent
#define CONTENT_RC_ALREADY_INSTALLED MAKERESULT(Module_Libnx, 4003)  // this version or newer is installed
#define CONTENT_RC_COMPRESSED    MAKERESULT(Module_Libnx, 4004)  // the files are .ncz (from an .nsz)
#define CONTENT_RC_ALREADY_SAVED MAKERESULT(Module_Libnx, 4005)  // content_save_dlc: it's on the SD card already

typedef struct {
    UpdateEntry entry;        // the installed update; entry.storage is set even on failure
    char missing[64];         // with CONTENT_RC_MISSING_FILE: the file that's absent
    bool ticket_failed;       // the console refused the update's ticket; nothing was installed
    bool ticket_unchecked;    // the ticket service couldn't be reached, so the ticket wasn't checked
    bool meta_failed;         // the .cnmt.nca couldn't be read; nothing was installed
    bool record_failed;       // the console's game list refused it; the install was undone
    int replaced;             // older versions removed after the new one went in
    bool replace_failed;      // an older version couldn't be removed and is still installed
} InstallResult;

// Tickets on the console (the licenses that unlock a game's encrypted files).
#define TICKET_NONE         0
#define TICKET_COMMON       1   // works for anyone
#define TICKET_PERSONALIZED 2   // tied to an account on this console (bought on the eShop)
typedef struct {
    u8 game;     // TICKET_*
    u8 update;   // TICKET_*
    int dlc;     // how many of the game's DLC have a ticket
} TicketStatus;

// Reads which tickets the console has for this game, its update and its DLC.
Result content_ticket_status(u64 application_id, TicketStatus *out);

// "3.0.3", or "update 7" when the update's own version string is unknown.
void format_version(const UpdateEntry *e, char *out, size_t out_size);
const char *storage_name(NcmStorageId storage);

Result content_init(void);
void content_exit(void);

Result content_get_latest_key(u64 id, NcmContentMetaKey *out_key, NcmStorageId *out_storage);
// Read-only lookup on the inserted game card. Game cards are never written to.
Result content_get_game_card_key(u64 application_id, NcmContentMetaKey *out_key);

// The game's name, kept next to its backups so it still shows once the update
// (which may be the only installed content, e.g. for game cards) is gone. Also names the
// game's backup folder "<title ID> <name>", renaming it if it has an older name.
void content_save_name(u64 application_id, const char *name);
bool content_load_name(u64 application_id, char *out, size_t out_size);
Result content_read_nacp(const NcmContentMetaKey *key, NcmStorageId storage, NacpStruct *out);

Result content_list_updates(u64 application_id, UpdateList *out);
Result content_update_size(const UpdateEntry *entry, u64 *out_bytes);
Result content_sd_free_space(u64 *out_bytes);
Result content_backup_update(u64 application_id, const UpdateEntry *entry);
Result content_delete_update(u64 application_id, const UpdateEntry *entry);
Result content_restore_update(u64 application_id, const UpdateEntry *backup);
Result content_list_backups(u64 application_id, UpdateList *out);
// Installs an update, DLC or the game itself copied from a PC (.nsp file or unzipped folder),
// ticket included. Older versions of what it installs are removed afterwards.
// With application_id 0 it installs any game, and adds it to the console.
// skip_ticket: leave the ticket out, for when the console already has the license.
Result content_install_update(u64 application_id, const UpdateSource *src, bool skip_ticket, InstallResult *res);

// Saves an installed update as a single .nsp (PFS0) file in UPDATE_FILES_PATH/ without
// removing it from the console. Includes a .cnmt.xml with SHA-256 hashes for full compatibility
// with VersionForge and PC tools (including ShareBridge). Writes out_path when non-NULL.
Result content_save_update_nsp(u64 application_id, const UpdateEntry *entry, const char *game_name,
                               char *out_path, size_t out_path_size);

// The game's DLC installed on the console (system memory and SD card).
Result content_list_dlc(u64 application_id, UpdateList *out);
// Copies one installed DLC to DLC_FILES_PATH/<game name> [<DLC ID>] v<version>/ (without the
// name when game_name is NULL) as its .nca files and .cnmt.nca, the unzipped layout
// content_install_update reads. No ticket is copied: the console keeps its own, so the copy
// reinstalls on this console. done/total: progress bytes.
Result content_save_dlc(const UpdateEntry *dlc, const char *game_name, u64 *done, u64 total);
// A saved update's folder, its size, and deleting it (with the game's folder once no saved
// update is left in it).
void content_backup_path(u64 application_id, u32 version, char *out, size_t out_size);
u64 content_backup_size(u64 application_id, u32 version);
Result content_delete_backup(u64 application_id, u32 version);

// Moves backups from OLD_BACKUP_BASE_PATH to BACKUP_BASE_PATH. Returns how many folders moved.
int content_migrate_backups(void);
