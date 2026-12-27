#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <zlib.h>
#include <switch.h>
#include "app_list.h"
#include "content.h"
#include "version_list.h"
#include "update_files.h"

#define NACP_COMPRESSED_LANG_COUNT 32

// Every game VersionForge has seen, with its name, so a game deleted later keeps its name.
#define KNOWN_GAMES_PATH APP_DATA_PATH "/known_games.txt"
#define MAX_KNOWN 512
// Below this are the console's own programs.
#define FIRST_GAME_ID 0x0100000000010000ULL

typedef struct {
    u64 id;
    char name[128];
} KnownGame;

static KnownGame g_known[MAX_KNOWN];
static int g_known_count;

// One line per game: "0100152000022000 Mario Kart 8 Deluxe".
static void known_load(void) {
    g_known_count = 0;
    FILE *f = fopen(KNOWN_GAMES_PATH, "r");
    if (!f) return;
    char line[256];
    while (g_known_count < MAX_KNOWN && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *end = NULL;
        u64 id = strtoull(line, &end, 16);
        if (!id || end != line + 16 || *end != ' ' || !end[1]) continue;
        KnownGame *k = &g_known[g_known_count++];
        k->id = id;
        snprintf(k->name, sizeof(k->name), "%.127s", end + 1);
    }
    fclose(f);
}

static const char *known_name(u64 id) {
    for (int i = 0; i < g_known_count; i++)
        if (g_known[i].id == id) return g_known[i].name;
    return NULL;
}

// Adds the names read this time; the file is only rewritten when one is new.
static void known_save(const AppList *list) {
    bool changed = false;
    for (int i = 0; i < list->count && g_known_count < MAX_KNOWN; i++) {
        const AppEntry *e = &list->entries[i];
        if (!e->name_found || known_name(e->application_id)) continue;
        KnownGame *k = &g_known[g_known_count++];
        k->id = e->application_id;
        snprintf(k->name, sizeof(k->name), "%.127s", e->name);
        changed = true;
    }
    if (!changed) return;
    FILE *f = fopen(KNOWN_GAMES_PATH, "w");
    if (!f) return;
    for (int i = 0; i < g_known_count; i++)
        fprintf(f, "%016lX %s\n", g_known[i].id, g_known[i].name);
    fclose(f);
}

Result app_list_init(void) {
    return nsInitialize();
}

void app_list_exit(void) {
    nsExit();
}

static bool inflate_titles(const NacpStruct *nacp, NacpLanguageEntry *out, size_t out_size) {
    u16 in_size = nacp->lang_data.compressed_data.buffer_size;
    if (in_size == 0 || in_size > sizeof(nacp->lang_data.compressed_data.buffer)) return false;

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -15) != Z_OK) return false;

    zs.next_in = (Bytef *)nacp->lang_data.compressed_data.buffer;
    zs.avail_in = in_size;
    zs.next_out = (Bytef *)out;
    zs.avail_out = out_size;
    inflate(&zs, Z_FINISH);
    uLong produced = zs.total_out;
    inflateEnd(&zs);

    return produced >= sizeof(NacpLanguageEntry);
}

// Firmware 21.0.0+ may DEFLATE the title table, which nacpGetLanguageEntry can't read.
// Decompress it into a plain-format copy so the normal language selection still applies.
static void nacp_get_name(NacpStruct *nacp, char *out, size_t out_size) {
    out[0] = '\0';
    NacpStruct *plain = nacp;
    NacpStruct *tmp = NULL;
    NacpLanguageEntry *titles = NULL;

    if (nacp->titles_data_format == 1) {
        tmp = malloc(sizeof(NacpStruct));
        titles = calloc(NACP_COMPRESSED_LANG_COUNT, sizeof(NacpLanguageEntry));
        if (!tmp || !titles || !inflate_titles(nacp, titles, NACP_COMPRESSED_LANG_COUNT * sizeof(NacpLanguageEntry))) {
            free(tmp);
            free(titles);
            return;
        }
        memcpy(tmp, nacp, sizeof(NacpStruct));
        memcpy(tmp->lang_data.lang, titles, sizeof(tmp->lang_data.lang));
        tmp->titles_data_format = 0;
        plain = tmp;
    }

    NacpLanguageEntry *lang = NULL;
    if (R_SUCCEEDED(nacpGetLanguageEntry(plain, &lang)) && lang && lang->name[0]) {
        snprintf(out, out_size, "%s", lang->name);
    } else {
        for (int i = 0; i < 16; i++) {
            if (plain->lang_data.lang[i].name[0]) {
                snprintf(out, out_size, "%s", plain->lang_data.lang[i].name);
                break;
            }
        }
    }

    free(tmp);
    free(titles);
}

const char *const lookup_method_names[LOOKUP_METHOD_COUNT] = {
    "NS storage", "NS v2", "NS cache", "FS direct",
};

static Result ns_control(LookupMethod method, u64 application_id, NsApplicationControlData *ctrl) {
    u64 size = 0;
    u32 unk = 0;
    Result rc;

    switch (method) {
        case LOOKUP_NS_STORAGE:
            rc = nsGetApplicationControlData(NsApplicationControlSource_Storage,
                application_id, ctrl, sizeof(*ctrl), &size);
            break;
        case LOOKUP_NS_V2:
            if (hosversionBefore(19, 0, 0))
                return MAKERESULT(Module_Libnx, LibnxError_IncompatSysVer);
            rc = nsGetApplicationControlData2(NsApplicationControlSource_Storage,
                application_id, ctrl, sizeof(*ctrl), 0, 0, &size, &unk);
            break;
        default:
            rc = nsGetApplicationControlData(NsApplicationControlSource_CacheOnly,
                application_id, ctrl, sizeof(*ctrl), &size);
            break;
    }
    if (R_SUCCEEDED(rc) && size < sizeof(NacpStruct))
        rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    return rc;
}

static bool load_nacp(AppEntry *e, const NcmContentMetaKey *latest_key, NcmStorageId latest_storage,
                      NsApplicationControlData *ctrl, NacpStruct *out) {
    for (int m = LOOKUP_NS_STORAGE; m <= LOOKUP_NS_CACHE; m++) {
        e->lookup_rc[m] = ns_control(m, e->application_id, ctrl);
        if (R_SUCCEEDED(e->lookup_rc[m])) {
            memcpy(out, &ctrl->nacp, sizeof(NacpStruct));
            return true;
        }
    }

    // Last resort: read control.nacp straight out of the newest installed control NCA.
    e->lookup_rc[LOOKUP_FS] = latest_key
        ? content_read_nacp(latest_key, latest_storage, out)
        : MAKERESULT(Module_Libnx, LibnxError_NotFound);
    return R_SUCCEEDED(e->lookup_rc[LOOKUP_FS]);
}

// Fills everything but application_id. avm must be initialized by the caller (failures leave 0).
static void load_entry(AppEntry *e, NsApplicationControlData *ctrl, NacpStruct *nacp) {
    u64 id = e->application_id;
    memset(e, 0, sizeof(*e));
    e->application_id = id;

    NcmContentMetaKey key;
    NcmStorageId storage = NcmStorageId_BuiltInUser;
    bool have_key = false;
    NcmContentMetaKey base_key;
    NcmStorageId base_storage;
    e->base_installed = R_SUCCEEDED(content_get_latest_key(id, &base_key, &base_storage));
    if (R_SUCCEEDED(content_get_latest_key(patch_id_for(id), &key, &storage))) {
        e->has_update = true;
        e->installed_version = key.version;
        have_key = true;
    } else if (e->base_installed) {
        key = base_key;
        storage = base_storage;
        have_key = true;
    } else if (R_SUCCEEDED(content_get_game_card_key(id, &key))) {
        // A downgraded physical game: the card holds the only content left, and NS
        // lookups can fail for it, so the name and version come from the card itself.
        have_key = true;
        storage = NcmStorageId_GameCard;
        e->on_game_card = true;
    }

    if (load_nacp(e, have_key ? &key : NULL, storage, ctrl, nacp)) {
        nacp_get_name(nacp, e->name, sizeof(e->name));
        snprintf(e->display_version, sizeof(e->display_version), "%.15s", nacp->display_version);
    }

    e->name_found = e->name[0] != '\0';
    const char *known = e->name_found ? NULL : known_name(id);
    if (known)
        snprintf(e->name, sizeof(e->name), "%s", known);
    else if (!e->name_found && !content_load_name(id, e->name, sizeof(e->name)) &&
             !update_files_name(id, e->name, sizeof(e->name)))
        snprintf(e->name, sizeof(e->name), "%016lX", id);

    // NS storage lookups read the game's actual content (game cards included); the cache-only
    // lookup doesn't prove the files are there. NS v2 only goes untried (left at 0) when the
    // NS storage lookup already succeeded.
    e->content_found = have_key
        || R_SUCCEEDED(e->lookup_rc[LOOKUP_NS_STORAGE]) || R_SUCCEEDED(e->lookup_rc[LOOKUP_NS_V2]);
    blacklist_lookup(id, &e->blacklist);

    if (R_FAILED(avmGetLaunchRequiredVersion(id, &e->launch_required)))
        e->launch_required = 0;

    AvmVersionListEntry list_entry;
    if (R_SUCCEEDED(version_list_get(id, &list_entry))) {
        e->list_found = true;
        e->list_available = list_entry.version;
    }

    static UpdateList backups;
    content_list_backups(id, &backups);
    e->backup_count = backups.count;
    for (int i = 0; i < backups.count; i++) {
        char ver[32];
        format_version(&backups.entries[i], ver, sizeof(ver));
        size_t len = strlen(e->saved_versions);
        snprintf(e->saved_versions + len, sizeof(e->saved_versions) - len, "%s%s", i ? " / " : "", ver);
    }

    const UpdateSource *sources[MAX_UPDATE_SOURCES];
    e->update_file_count = update_files_for(id, UPDATE_KIND_UPDATE, sources, MAX_UPDATE_SOURCES);
    e->dlc_file_count = update_files_for(id, UPDATE_KIND_DLC, sources, MAX_UPDATE_SOURCES);
    e->game_file_count = update_files_for(id, UPDATE_KIND_GAME, sources, MAX_UPDATE_SOURCES);
    static UpdateList dlc;
    content_list_dlc(id, &dlc);
    e->dlc_installed = dlc.count;

    // Keeps the name with the backups, while it can still be read, and names their folder
    // after the game (folders made before 2.6.0 are just the title ID).
    char id_text[17];
    snprintf(id_text, sizeof(id_text), "%016lX", id);
    if (e->backup_count > 0 && strcmp(e->name, id_text))
        content_save_name(id, e->name);
}

// Games on the console first, then the ones that aren't (deleted, archived, card not inserted).
static int compare_names(const void *a, const void *b) {
    const AppEntry *x = a, *y = b;
    if (x->content_found != y->content_found) return x->content_found ? -1 : 1;
    return strcasecmp(x->name, y->name);
}

// A game that isn't in the console's game list any more, e.g. deleted in System Settings.
static void add_past_game(AppList *out, u64 id, NsApplicationControlData *ctrl, NacpStruct *nacp) {
    if (id < FIRST_GAME_ID || (id & 0x1FFF) || out->count >= MAX_APPS) return;
    for (s32 i = 0; i < out->count; i++)
        if (out->entries[i].application_id == id) return;
    AppEntry *e = &out->entries[out->count++];
    e->application_id = id;
    load_entry(e, ctrl, nacp);
}

// Deleting a game keeps its save data (unless that's deleted too), its VersionForge backups,
// and its name in KNOWN_GAMES_PATH.
static void add_past_games(AppList *out, NsApplicationControlData *ctrl, NacpStruct *nacp) {
    for (int i = 0; i < g_known_count; i++)
        add_past_game(out, g_known[i].id, ctrl, nacp);

    FsSaveDataInfoReader reader;
    if (R_SUCCEEDED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User))) {
        static FsSaveDataInfo infos[32];
        s64 got = 0;
        while (R_SUCCEEDED(fsSaveDataInfoReaderRead(&reader, infos, 32, &got)) && got > 0) {
            for (s64 i = 0; i < got; i++) {
                u8 type = infos[i].save_data_type;
                if (type == FsSaveDataType_Account || type == FsSaveDataType_Device)
                    add_past_game(out, infos[i].application_id, ctrl, nacp);
            }
        }
        fsSaveDataInfoReaderClose(&reader);
    }

    DIR *d = opendir(BACKUP_BASE_PATH);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            char *end = NULL;
            u64 id = strtoull(ent->d_name, &end, 16);
            if (end == ent->d_name + 16 && (*end == '\0' || *end == ' '))  // "<ID>" or "<ID> <name>"
                add_past_game(out, id, ctrl, nacp);
        }
        closedir(d);
    }

    // Also include games that have an update .nsp/folder waiting in updates/, so updates for a
    // game card can be installed while another game card is running kaiHEN (even before the card
    // has ever been inserted).
    const UpdateSource *sources[MAX_UPDATE_SOURCES];
    int src_count = update_files_all(sources, MAX_UPDATE_SOURCES);
    for (int i = 0; i < src_count; i++) {
        u64 tid = sources[i]->title_id;
        if (tid >= FIRST_GAME_ID && (tid & 0x1FFFULL) == 0x800ULL)
            add_past_game(out, tid & ~0x1FFFULL, ctrl, nacp);
    }
}

Result app_list_get(AppList *out) {
    memset(out, 0, sizeof(*out));

    NsApplicationRecord *records = calloc(MAX_APPS, sizeof(NsApplicationRecord));
    NsApplicationControlData *ctrl = malloc(sizeof(NsApplicationControlData));
    NacpStruct *nacp = malloc(sizeof(NacpStruct));
    if (!records || !ctrl || !nacp) {
        free(records);
        free(ctrl);
        free(nacp);
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }

    s32 record_count = 0;
    Result rc = nsListApplicationRecord(records, MAX_APPS, 0, &record_count);
    bool avm_ok = R_SUCCEEDED(avmInitialize());
    known_load();

    for (s32 i = 0; R_SUCCEEDED(rc) && i < record_count && i < MAX_APPS; i++) {
        if (records[i].application_id == 0) continue;
        AppEntry *e = &out->entries[out->count++];
        e->application_id = records[i].application_id;
        load_entry(e, ctrl, nacp);
    }
    if (R_SUCCEEDED(rc)) add_past_games(out, ctrl, nacp);

    if (avm_ok) avmExit();
    known_save(out);
    qsort(out->entries, out->count, sizeof(AppEntry), compare_names);

    free(records);
    free(ctrl);
    free(nacp);
    return rc;
}

void app_entry_refresh(AppEntry *e) {
    NsApplicationControlData *ctrl = malloc(sizeof(NsApplicationControlData));
    NacpStruct *nacp = malloc(sizeof(NacpStruct));
    if (ctrl && nacp) {
        bool avm_ok = R_SUCCEEDED(avmInitialize());
        load_entry(e, ctrl, nacp);
        if (avm_ok) avmExit();
    }
    free(ctrl);
    free(nacp);
}
