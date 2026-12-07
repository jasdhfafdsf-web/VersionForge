#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>
#include <switch.h>
#include "app_list.h"
#include "content.h"
#include "version_list.h"
#include "update_files.h"

#define NACP_COMPRESSED_LANG_COUNT 32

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
    if (R_SUCCEEDED(content_get_latest_key(patch_id_for(id), &key, &storage))) {
        e->has_update = true;
        e->installed_version = key.version;
        have_key = true;
    } else if (R_SUCCEEDED(content_get_latest_key(id, &key, &storage))) {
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
    if (!e->name_found && !content_load_name(id, e->name, sizeof(e->name)))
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

    const UpdateSource *sources[MAX_UPDATE_SOURCES];
    e->update_file_count = update_files_for(id, sources, MAX_UPDATE_SOURCES);

    // Backups made before names were saved: store it now, while it can still be read.
    if (e->name_found && e->backup_count > 0 && !content_has_saved_name(id))
        content_save_name(id, e->name);
}

static int compare_names(const void *a, const void *b) {
    return strcasecmp(((const AppEntry *)a)->name, ((const AppEntry *)b)->name);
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

    for (s32 i = 0; R_SUCCEEDED(rc) && i < record_count && i < MAX_APPS; i++) {
        if (records[i].application_id == 0) continue;
        AppEntry *e = &out->entries[out->count++];
        e->application_id = records[i].application_id;
        load_entry(e, ctrl, nacp);
    }

    if (avm_ok) avmExit();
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
