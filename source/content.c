#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <switch.h>
#include "content.h"
#include "ns_record.h"
#include "ui.h"

#define RC_NOT_FOUND MAKERESULT(Module_Libnx, LibnxError_NotFound)
#define RC_IO        MAKERESULT(Module_Libnx, LibnxError_IoError)
#define RC_NO_MEM    MAKERESULT(Module_Libnx, LibnxError_OutOfMemory)

typedef struct {
    NcmStorageId id;
    NcmContentStorage cs;
    NcmContentMetaDatabase db;
    bool open;
} Storage;

static Storage g_storages[] = {
    { .id = NcmStorageId_BuiltInUser },
    { .id = NcmStorageId_SdCard },
};
#define NUM_STORAGES (sizeof(g_storages) / sizeof(g_storages[0]))

static bool g_initialized = false;

static Storage *get_storage(NcmStorageId id) {
    for (size_t i = 0; i < NUM_STORAGES; i++) {
        if (g_storages[i].open && g_storages[i].id == id) return &g_storages[i];
    }
    return NULL;
}

static Storage *first_open_storage(void) {
    for (size_t i = 0; i < NUM_STORAGES; i++) {
        if (g_storages[i].open) return &g_storages[i];
    }
    return NULL;
}

const char *storage_name(NcmStorageId storage) {
    return storage == NcmStorageId_SdCard ? "SD card" : "system memory";
}

void format_version(const UpdateEntry *e, char *out, size_t out_size) {
    if (e->display_version[0])
        snprintf(out, out_size, "%s", e->display_version);
    else
        snprintf(out, out_size, "update %u", e->key.version >> 16);
}

static void make_backup_dir(u64 application_id, u32 version, char *out, size_t out_size) {
    snprintf(out, out_size, BACKUP_BASE_PATH "/%016lX/v%u", application_id, version);
}

static void make_nca_path(const char *dir, const NcmContentId *cid, char *out, size_t out_size) {
    const u8 *id = cid->c;
    snprintf(out, out_size,
        "%s/%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x.nca", dir,
        id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7],
        id[8], id[9], id[10], id[11], id[12], id[13], id[14], id[15]);
}

static void ensure_dirs(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static Result write_file(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    if (!f) return RC_IO;
    size_t written = fwrite(data, 1, size, f);
    fclose(f);
    return written == size ? 0 : RC_IO;
}

static Result read_file(const char *path, void **out_data, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return RC_NOT_FOUND;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) { fclose(f); return RC_IO; }

    void *data = malloc(size);
    if (!data) { fclose(f); return RC_NO_MEM; }
    size_t got = fread(data, 1, size, f);
    fclose(f);
    if (got != (size_t)size) { free(data); return RC_IO; }

    *out_data = data;
    *out_size = (size_t)size;
    return 0;
}

static Result open_storage(Storage *s) {
    Result rc = ncmOpenContentStorage(&s->cs, s->id);
    if (R_SUCCEEDED(rc)) {
        rc = ncmOpenContentMetaDatabase(&s->db, s->id);
        if (R_FAILED(rc)) ncmContentStorageClose(&s->cs);
    }
    s->open = R_SUCCEEDED(rc);
    return rc;
}

static void close_storage(Storage *s) {
    if (!s->open) return;
    ncmContentMetaDatabaseClose(&s->db);
    ncmContentStorageClose(&s->cs);
    s->open = false;
}

Result content_init(void) {
    Result rc = ncmInitialize();
    if (R_FAILED(rc)) return rc;

    Result last = 0;
    for (size_t i = 0; i < NUM_STORAGES; i++) {
        rc = open_storage(&g_storages[i]);
        if (R_FAILED(rc)) last = rc;
    }

    if (!first_open_storage()) {
        ncmExit();
        return last;
    }
    g_initialized = true;
    return 0;
}

void content_exit(void) {
    if (!g_initialized) return;
    for (size_t i = 0; i < NUM_STORAGES; i++)
        close_storage(&g_storages[i]);
    ncmExit();
    g_initialized = false;
}

Result content_get_latest_key(u64 id, NcmContentMetaKey *out_key, NcmStorageId *out_storage) {
    bool found = false;
    Result last = RC_NOT_FOUND;

    for (size_t i = 0; i < NUM_STORAGES; i++) {
        Storage *s = &g_storages[i];
        if (!s->open) continue;

        NcmContentMetaKey key;
        Result rc = ncmContentMetaDatabaseGetLatestContentMetaKey(&s->db, &key, id);
        if (R_FAILED(rc)) { last = rc; continue; }

        if (!found || key.version > out_key->version) {
            *out_key = key;
            *out_storage = s->id;
            found = true;
        }
    }
    return found ? 0 : last;
}

// The card is opened per call, since it can be inserted or removed while the app runs.
Result content_get_game_card_key(u64 application_id, NcmContentMetaKey *out_key) {
    if (!g_initialized) return RC_NOT_FOUND;
    NcmContentMetaDatabase db;
    Result rc = ncmOpenContentMetaDatabase(&db, NcmStorageId_GameCard);  // fails without a card
    if (R_FAILED(rc)) return rc;
    rc = ncmContentMetaDatabaseGetLatestContentMetaKey(&db, out_key, application_id);
    ncmContentMetaDatabaseClose(&db);
    return rc;
}

static Result read_nacp_from(Storage *s, const NcmContentMetaKey *key, NacpStruct *out);

Result content_read_nacp(const NcmContentMetaKey *key, NcmStorageId storage, NacpStruct *out) {
    Storage *s = get_storage(storage);
    if (s) return read_nacp_from(s, key, out);
    if (storage != NcmStorageId_GameCard || !g_initialized) return RC_NOT_FOUND;

    Storage card = { .id = NcmStorageId_GameCard };
    Result rc = open_storage(&card);
    if (R_FAILED(rc)) return rc;
    rc = read_nacp_from(&card, key, out);
    close_storage(&card);
    return rc;
}

static Result read_nacp_from(Storage *s, const NcmContentMetaKey *key, NacpStruct *out) {
    NcmContentInfo infos[MAX_CONTENT_INFOS];
    s32 info_count = 0;
    Result rc = ncmContentMetaDatabaseListContentInfo(&s->db, &info_count, infos, MAX_CONTENT_INFOS, key, 0);
    if (R_FAILED(rc)) return rc;

    const NcmContentInfo *control = NULL;
    for (s32 i = 0; i < info_count; i++) {
        if (infos[i].content_type == NcmContentType_Control) {
            control = &infos[i];
            break;
        }
    }
    if (!control) return RC_NOT_FOUND;

    // FS validates both of these against the NCA itself, so take them from the content, not the key.
    FsContentAttributes attr = (FsContentAttributes)control->attr;
    u64 program_id = key->id;
    if (hosversionAtLeast(17, 0, 0)) {
        u64 pid = 0;
        if (R_SUCCEEDED(ncmContentStorageGetProgramId(&s->cs, &pid, &control->content_id, attr)) && pid)
            program_id = pid;
    }

    char path[FS_MAX_PATH] = {0};
    rc = ncmContentStorageGetPath(&s->cs, path, sizeof(path), &control->content_id);
    if (R_FAILED(rc)) return rc;

    FsFileSystem fs;
    rc = fsOpenFileSystemWithId(&fs, program_id, FsFileSystemType_ContentControl, path, attr);
    if (R_FAILED(rc) && program_id != (key->id & ~0x800ULL))
        rc = fsOpenFileSystemWithId(&fs, key->id & ~0x800ULL, FsFileSystemType_ContentControl, path, attr);
    if (R_FAILED(rc)) return rc;

    FsFile file;
    rc = fsFsOpenFile(&fs, "/control.nacp", FsOpenMode_Read, &file);
    if (R_SUCCEEDED(rc)) {
        u64 read = 0;
        rc = fsFileRead(&file, 0, out, sizeof(*out), FsReadOption_None, &read);
        if (R_SUCCEEDED(rc) && read != sizeof(*out)) rc = RC_IO;
        fsFileClose(&file);
    }
    fsFsClose(&fs);
    return rc;
}

static void fill_display_version(UpdateEntry *e) {
    NacpStruct *nacp = malloc(sizeof(NacpStruct));
    if (!nacp) return;
    if (R_SUCCEEDED(content_read_nacp(&e->key, e->storage, nacp)))
        snprintf(e->display_version, sizeof(e->display_version), "%.15s", nacp->display_version);
    free(nacp);
}

Result content_list_updates(u64 application_id, UpdateList *out) {
    memset(out, 0, sizeof(*out));
    u64 patch_id = patch_id_for(application_id);
    Result last = 0;

    for (size_t i = 0; i < NUM_STORAGES; i++) {
        Storage *s = &g_storages[i];
        if (!s->open) continue;

        NcmContentMetaKey keys[MAX_UPDATES];
        s32 total = 0, written = 0;

        // NCM compares this id against the patch's owning application ID, not the patch ID.
        Result rc = ncmContentMetaDatabaseList(&s->db, &total, &written, keys, MAX_UPDATES,
            NcmContentMetaType_Patch, application_id, patch_id, patch_id, NcmContentInstallType_Full);
        if (R_SUCCEEDED(rc) && written == 0) {
            rc = ncmContentMetaDatabaseList(&s->db, &total, &written, keys, MAX_UPDATES,
                NcmContentMetaType_Patch, 0, patch_id, patch_id, NcmContentInstallType_Full);
        }
        if (R_FAILED(rc)) { last = rc; continue; }

        for (s32 j = 0; j < written && out->count < MAX_UPDATES; j++) {
            UpdateEntry *e = &out->entries[out->count++];
            e->key = keys[j];
            e->storage = s->id;
            fill_display_version(e);
        }
    }
    return out->count > 0 ? 0 : last;
}

Result content_update_size(const UpdateEntry *entry, u64 *out_bytes) {
    *out_bytes = 0;
    Storage *s = get_storage(entry->storage);
    if (!s) return RC_NOT_FOUND;

    NcmContentInfo infos[MAX_CONTENT_INFOS];
    s32 info_count = 0;
    Result rc = ncmContentMetaDatabaseListContentInfo(&s->db, &info_count, infos, MAX_CONTENT_INFOS, &entry->key, 0);
    if (R_FAILED(rc)) return rc;

    for (s32 i = 0; i < info_count; i++) {
        s64 size = 0;
        rc = ncmContentStorageGetSizeFromContentId(&s->cs, &size, &infos[i].content_id);
        if (R_FAILED(rc)) return rc;
        *out_bytes += (u64)size;
    }
    return 0;
}

Result content_sd_free_space(u64 *out_bytes) {
    *out_bytes = 0;
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    if (!sd) return RC_NOT_FOUND;
    s64 free_space = 0;
    Result rc = fsFsGetFreeSpace(sd, "/", &free_space);
    if (R_SUCCEEDED(rc)) *out_bytes = (u64)free_space;
    return rc;
}

Result content_backup_update(u64 application_id, const UpdateEntry *entry) {
    Storage *s = get_storage(entry->storage);
    if (!s) return RC_NOT_FOUND;

    char dir[512], path[1024];
    make_backup_dir(application_id, entry->key.version, dir, sizeof(dir));
    ensure_dirs(dir);

    u64 meta_size = 0;
    Result rc = ncmContentMetaDatabaseGetSize(&s->db, &meta_size, &entry->key);
    if (R_FAILED(rc)) return rc;

    void *meta = malloc(meta_size);
    if (!meta) return RC_NO_MEM;
    u64 actual = 0;
    rc = ncmContentMetaDatabaseGet(&s->db, &entry->key, &actual, meta, meta_size);
    if (R_SUCCEEDED(rc)) {
        snprintf(path, sizeof(path), "%s/meta_record.bin", dir);
        rc = write_file(path, meta, actual);
    }
    free(meta);
    if (R_FAILED(rc)) return rc;

    NcmContentInfo infos[MAX_CONTENT_INFOS];
    s32 info_count = 0;
    rc = ncmContentMetaDatabaseListContentInfo(&s->db, &info_count, infos, MAX_CONTENT_INFOS, &entry->key, 0);
    if (R_FAILED(rc)) return rc;

    snprintf(path, sizeof(path), "%s/content_infos.bin", dir);
    rc = write_file(path, infos, info_count * sizeof(NcmContentInfo));
    if (R_FAILED(rc)) return rc;

    u64 total = 0, done = 0;
    rc = content_update_size(entry, &total);
    if (R_FAILED(rc)) return rc;

    u8 *buf = malloc(NCA_READ_BUFFER_SIZE);
    if (!buf) return RC_NO_MEM;

    for (s32 i = 0; i < info_count; i++) {
        s64 nca_size = 0;
        rc = ncmContentStorageGetSizeFromContentId(&s->cs, &nca_size, &infos[i].content_id);
        if (R_FAILED(rc)) break;

        make_nca_path(dir, &infos[i].content_id, path, sizeof(path));
        FILE *f = fopen(path, "wb");
        if (!f) { rc = RC_IO; break; }

        for (s64 offset = 0; offset < nca_size && R_SUCCEEDED(rc); ) {
            size_t chunk = NCA_READ_BUFFER_SIZE;
            if (offset + (s64)chunk > nca_size) chunk = (size_t)(nca_size - offset);

            rc = ncmContentStorageReadContentIdFile(&s->cs, buf, chunk, &infos[i].content_id, offset);
            if (R_SUCCEEDED(rc) && fwrite(buf, 1, chunk, f) != chunk) rc = RC_IO;

            offset += chunk;
            done += chunk;
            ui_progress(BACKUP_STEP_LABEL, done, total);
        }
        fclose(f);
        if (R_FAILED(rc)) break;
    }
    free(buf);
    if (R_FAILED(rc)) return rc;

    // Written last so only complete backups show up in the restore list.
    snprintf(path, sizeof(path), "%s/entry.bin", dir);
    return write_file(path, entry, sizeof(*entry));
}

Result content_delete_update(u64 application_id, const UpdateEntry *entry) {
    Storage *s = get_storage(entry->storage);
    if (!s) return RC_NOT_FOUND;

    NcmContentInfo infos[MAX_CONTENT_INFOS];
    s32 info_count = 0;
    Result rc = ncmContentMetaDatabaseListContentInfo(&s->db, &info_count, infos, MAX_CONTENT_INFOS, &entry->key, 0);
    if (R_FAILED(rc)) return rc;

    rc = nsrec_remove_key(application_id, &entry->key);
    if (R_FAILED(rc)) return rc;

    rc = ncmContentMetaDatabaseRemove(&s->db, &entry->key);
    if (R_FAILED(rc)) {
        nsrec_add_key(application_id, &entry->key, entry->storage);
        return rc;
    }

    rc = ncmContentMetaDatabaseCommit(&s->db);
    if (R_FAILED(rc)) return rc;

    // A content file that can't be deleted is only leftover space; the update is already gone.
    for (s32 i = 0; i < info_count; i++) {
        bool has = false;
        ncmContentStorageHas(&s->cs, &has, &infos[i].content_id);
        if (has) ncmContentStorageDelete(&s->cs, &infos[i].content_id);
    }
    return 0;
}

static s64 file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (s64)st.st_size : -1;
}

// Copies size bytes from f (at its current position) into a new content of s.
// label: the progress bar to update, or NULL for none.
static Result write_content(Storage *s, FILE *f, s64 size, const NcmContentId *cid, u8 *buf,
                            const char *label, u64 *done, u64 total) {
    NcmPlaceHolderId ph;
    Result rc = ncmContentStorageGeneratePlaceHolderId(&s->cs, &ph);
    if (R_SUCCEEDED(rc))
        rc = ncmContentStorageCreatePlaceHolder(&s->cs, cid, &ph, size);
    if (R_FAILED(rc)) return rc;

    for (s64 offset = 0; offset < size && R_SUCCEEDED(rc); ) {
        size_t chunk = NCA_READ_BUFFER_SIZE;
        if (offset + (s64)chunk > size) chunk = (size_t)(size - offset);

        if (fread(buf, 1, chunk, f) != chunk) rc = RC_IO;
        else rc = ncmContentStorageWritePlaceHolder(&s->cs, &ph, offset, buf, chunk);

        offset += chunk;
        *done += chunk;
        if (label) ui_progress(label, *done, total);
    }

    if (R_SUCCEEDED(rc))
        rc = ncmContentStorageRegister(&s->cs, cid, &ph);
    if (R_FAILED(rc))
        ncmContentStorageDeletePlaceHolder(&s->cs, &ph);
    return rc;
}

static Result restore_nca(Storage *s, const char *nca_path, const NcmContentId *cid, u8 *buf,
                          u64 *done, u64 total) {
    FILE *f = fopen(nca_path, "rb");
    if (!f) return RC_NOT_FOUND;

    fseek(f, 0, SEEK_END);
    s64 nca_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    Result rc = write_content(s, f, nca_size, cid, buf, RESTORE_STEP_LABEL, done, total);
    fclose(f);
    return rc;
}

Result content_restore_update(u64 application_id, const UpdateEntry *backup) {
    Storage *s = get_storage(backup->storage);
    if (!s) s = first_open_storage();
    if (!s) return RC_NOT_FOUND;

    char dir[512], path[1024];
    make_backup_dir(application_id, backup->key.version, dir, sizeof(dir));

    void *meta = NULL, *info_data = NULL;
    size_t meta_size = 0, info_size = 0;

    snprintf(path, sizeof(path), "%s/meta_record.bin", dir);
    Result rc = read_file(path, &meta, &meta_size);
    if (R_FAILED(rc)) return rc;

    snprintf(path, sizeof(path), "%s/content_infos.bin", dir);
    rc = read_file(path, &info_data, &info_size);
    if (R_FAILED(rc)) { free(meta); return rc; }

    const NcmContentInfo *infos = info_data;
    s32 info_count = (s32)(info_size / sizeof(NcmContentInfo));

    u8 *buf = malloc(NCA_READ_BUFFER_SIZE);
    if (!buf) { free(meta); free(info_data); return RC_NO_MEM; }

    bool needed[MAX_CONTENT_INFOS] = {0};
    u64 total = 0, done = 0;
    for (s32 i = 0; i < info_count && i < MAX_CONTENT_INFOS; i++) {
        bool has = false;
        ncmContentStorageHas(&s->cs, &has, &infos[i].content_id);
        if (has) continue;
        make_nca_path(dir, &infos[i].content_id, path, sizeof(path));
        s64 size = file_size(path);
        if (size < 0) { rc = RC_NOT_FOUND; break; }
        needed[i] = true;
        total += (u64)size;
    }

    s64 free_space = 0;
    if (R_SUCCEEDED(rc) && R_SUCCEEDED(ncmContentStorageGetFreeSpaceSize(&s->cs, &free_space)) &&
        (u64)free_space < total)
        rc = CONTENT_RC_NO_SPACE;

    for (s32 i = 0; i < info_count && i < MAX_CONTENT_INFOS && R_SUCCEEDED(rc); i++) {
        if (!needed[i]) continue;
        make_nca_path(dir, &infos[i].content_id, path, sizeof(path));
        rc = restore_nca(s, path, &infos[i].content_id, buf, &done, total);
    }
    free(buf);
    free(info_data);

    if (R_SUCCEEDED(rc))
        rc = ncmContentMetaDatabaseSet(&s->db, &backup->key, meta, meta_size);
    free(meta);
    if (R_SUCCEEDED(rc))
        rc = ncmContentMetaDatabaseCommit(&s->db);
    if (R_SUCCEEDED(rc))
        rc = nsrec_add_key(application_id, &backup->key, s->id);
    return rc;
}

Result content_list_backups(u64 application_id, UpdateList *out) {
    memset(out, 0, sizeof(*out));

    char app_dir[512];
    snprintf(app_dir, sizeof(app_dir), BACKUP_BASE_PATH "/%016lX", application_id);

    DIR *d = opendir(app_dir);
    if (!d) return 0;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && out->count < MAX_UPDATES) {
        if (ent->d_name[0] != 'v') continue;

        char path[1024];
        snprintf(path, sizeof(path), "%s/%s/entry.bin", app_dir, ent->d_name);

        void *data = NULL;
        size_t size = 0;
        if (R_FAILED(read_file(path, &data, &size))) continue;
        if (size == sizeof(UpdateEntry)) {
            const UpdateEntry *e = data;
            if (e->key.id == patch_id_for(application_id))
                out->entries[out->count++] = *e;
        }
        free(data);
    }
    closedir(d);
    return 0;
}

static void make_name_path(u64 application_id, char *out, size_t out_size) {
    snprintf(out, out_size, BACKUP_BASE_PATH "/%016lX/name.txt", application_id);
}

void content_save_name(u64 application_id, const char *name) {
    char dir[256], path[256];
    snprintf(dir, sizeof(dir), BACKUP_BASE_PATH "/%016lX", application_id);
    make_name_path(application_id, path, sizeof(path));
    ensure_dirs(dir);
    write_file(path, name, strlen(name));
}

bool content_has_saved_name(u64 application_id) {
    char path[256];
    struct stat st;
    make_name_path(application_id, path, sizeof(path));
    return stat(path, &st) == 0;
}

bool content_load_name(u64 application_id, char *out, size_t out_size) {
    char path[256];
    make_name_path(application_id, path, sizeof(path));
    void *data = NULL;
    size_t size = 0;
    if (R_FAILED(read_file(path, &data, &size))) return false;
    size_t n = size < out_size - 1 ? size : out_size - 1;
    memcpy(out, data, n);
    out[n] = '\0';
    free(data);
    return out[0] != '\0';
}

#define MAX_MIGRATE_ENTRIES 256

// Names in dir, skipping "." and "..". Collected first so renames don't disturb readdir.
static int list_names(const char *dir, char names[][64], int max) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && n < max) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        if (strlen(ent->d_name) >= 64) continue;  // not a backup folder (title IDs and versions are short)
        snprintf(names[n++], 64, "%.63s", ent->d_name);
    }
    closedir(d);
    return n;
}

int content_migrate_backups(void) {
    static char games[MAX_MIGRATE_ENTRIES][64];
    static char versions[MAX_MIGRATE_ENTRIES][64];
    int game_count = list_names(OLD_BACKUP_BASE_PATH, games, MAX_MIGRATE_ENTRIES);
    if (game_count == 0) {
        rmdir(OLD_BACKUP_BASE_PATH);
        rmdir(OLD_APP_DATA_PATH);
        return 0;
    }

    ensure_dirs(BACKUP_BASE_PATH);
    int moved = 0;
    char src[128], dst[128];

    for (int i = 0; i < game_count; i++) {
        snprintf(src, sizeof(src), OLD_BACKUP_BASE_PATH "/%.63s", games[i]);
        snprintf(dst, sizeof(dst), BACKUP_BASE_PATH "/%.63s", games[i]);
        if (rename(src, dst) == 0) {
            moved++;
            continue;
        }

        // The game already has a folder in the new place: move its versions one by one.
        // A version that exists in both places stays where it is.
        mkdir(dst, 0755);
        int version_count = list_names(src, versions, MAX_MIGRATE_ENTRIES);
        for (int j = 0; j < version_count; j++) {
            char vsrc[200], vdst[200];
            snprintf(vsrc, sizeof(vsrc), "%.127s/%.63s", src, versions[j]);
            snprintf(vdst, sizeof(vdst), "%.127s/%.63s", dst, versions[j]);
            if (rename(vsrc, vdst) == 0) moved++;
        }
        rmdir(src);
    }

    // Only removed when empty, so anything else in the old folder is left alone.
    rmdir(OLD_BACKUP_BASE_PATH);
    rmdir(OLD_APP_DATA_PATH);
    return moved;
}

// ---------------------------------------------------------------------------
// Updates copied from a PC (.nsp files or their unzipped folders)
// ---------------------------------------------------------------------------

// The .cnmt file inside an update's metadata NCA starts with this header.
typedef struct {
    u64 id;
    u32 version;
    u8 type;
    u8 platform;
    u16 extended_header_size;
    u16 content_count;
    u16 content_meta_count;
    u8 attributes;
    u8 storage_id;
    u8 install_type;
    u8 committed;
    u32 required_download_system_version;
    u8 reserved[4];
} PackagedMetaHeader;
_Static_assert(sizeof(PackagedMetaHeader) == 0x20, "packaged content meta header");

// Each content listed in a .cnmt file: its SHA-256 hash, then the NcmContentInfo NCM stores.
#define PACKAGED_INFO_SIZE      0x38
#define PACKAGED_INFO_HASH_SIZE 0x20
// Offset of extended_data_size in a patch's extended header.
#define PATCH_EXT_DATA_SIZE_OFFSET 0xC

// ES (ticket service) commands; libnx doesn't wrap this service.
#define ES_CMD_IMPORT_TICKET      1
#define ES_CMD_COUNT_COMMON       9
#define ES_CMD_COUNT_PERSONALIZED 10
#define ES_CMD_LIST_COMMON        11
#define ES_CMD_LIST_PERSONALIZED  12
#define RIGHTS_ID_SIZE            16

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "ef79...4334.cnmt.nca": NCA file names start with the content ID.
static bool parse_content_id(const char *name, NcmContentId *out) {
    for (int i = 0; i < 16; i++) {
        int hi = hex_value(name[i * 2]);
        int lo = hi < 0 ? -1 : hex_value(name[i * 2 + 1]);
        if (lo < 0) return false;
        out->c[i] = (u8)(hi << 4 | lo);
    }
    return name[32] == '.';
}

static void nca_name(const NcmContentId *cid, char *out, size_t out_size) {
    char path[64];
    make_nca_path("", cid, path, sizeof(path));
    snprintf(out, out_size, "%s", path + 1);  // without the leading "/"
}

static bool es_listed(Service *es, u32 count_cmd, u32 list_cmd, const u8 *rights_id) {
    u32 count = 0;
    if (R_FAILED(serviceDispatchOut(es, count_cmd, count)) || count == 0) return false;
    u8 *ids = malloc((size_t)count * RIGHTS_ID_SIZE);
    if (!ids) return false;

    u32 written = 0;
    bool found = false;
    Result rc = serviceDispatchOut(es, list_cmd, written,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { ids, (size_t)count * RIGHTS_ID_SIZE } });
    for (u32 i = 0; R_SUCCEEDED(rc) && i < written && i < count && !found; i++)
        found = memcmp(ids + i * RIGHTS_ID_SIZE, rights_id, RIGHTS_ID_SIZE) == 0;
    free(ids);
    return found;
}

// Adds the update's ticket unless the console already has it (it usually does when the update
// was installed before). An update without a .tik file doesn't need one.
static Result install_ticket(const UpdateSource *src, InstallResult *res) {
    const SourceFile *tik_file = update_source_find_suffix(src, ".tik");
    if (!tik_file) return 0;

    void *tik = NULL, *cert = NULL;
    size_t tik_size = 0, cert_size = 0;
    u8 rights_id[RIGHTS_ID_SIZE];
    Result rc = update_source_read(src, tik_file, &tik, &tik_size);
    if (R_SUCCEEDED(rc) && !update_ticket_rights_id(tik, tik_size, rights_id)) rc = RC_IO;
    if (R_FAILED(rc)) {
        free(tik);
        res->ticket_failed = true;
        return rc;
    }

    Service es;
    if (R_FAILED(smGetService(&es, "es"))) {
        free(tik);
        res->ticket_unchecked = true;
        return 0;
    }

    if (!es_listed(&es, ES_CMD_COUNT_COMMON, ES_CMD_LIST_COMMON, rights_id) &&
        !es_listed(&es, ES_CMD_COUNT_PERSONALIZED, ES_CMD_LIST_PERSONALIZED, rights_id)) {
        const SourceFile *cert_file = update_source_find_suffix(src, ".cert");
        rc = cert_file ? update_source_read(src, cert_file, &cert, &cert_size) : RC_NOT_FOUND;
        if (R_SUCCEEDED(rc))
            rc = serviceDispatch(&es, ES_CMD_IMPORT_TICKET,
                .buffer_attrs = {
                    SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                    SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
                },
                .buffers = { { tik, tik_size }, { cert, cert_size } });
        if (R_FAILED(rc)) res->ticket_failed = true;
    }
    serviceClose(&es);
    free(tik);
    free(cert);
    return rc;
}

// Reads the .cnmt file out of an installed metadata NCA.
static Result read_packaged_meta(Storage *s, const NcmContentId *cid, u64 patch_id, void **out, size_t *out_size) {
    char path[FS_MAX_PATH] = {0};
    Result rc = ncmContentStorageGetPath(&s->cs, path, sizeof(path), cid);
    if (R_FAILED(rc)) return rc;

    u64 program_id = patch_id;
    if (hosversionAtLeast(17, 0, 0)) {
        u64 pid = 0;
        if (R_SUCCEEDED(ncmContentStorageGetProgramId(&s->cs, &pid, cid, FsContentAttributes_None)) && pid)
            program_id = pid;
    }

    FsFileSystem fs;
    rc = fsOpenFileSystemWithId(&fs, program_id, FsFileSystemType_ContentMeta, path, FsContentAttributes_None);
    if (R_FAILED(rc))
        rc = fsOpenFileSystemWithId(&fs, 0, FsFileSystemType_ContentMeta, path, FsContentAttributes_None);
    if (R_FAILED(rc)) return rc;

    static FsDirectoryEntry ent;
    bool found = false;
    FsDir dir;
    rc = fsFsOpenDirectory(&fs, "/", FsDirOpenMode_ReadFiles, &dir);
    if (R_SUCCEEDED(rc)) {
        s64 n = 0;
        while (!found && R_SUCCEEDED(fsDirRead(&dir, &n, 1, &ent)) && n > 0) {
            size_t len = strlen(ent.name);
            found = len > 5 && strcasecmp(ent.name + len - 5, ".cnmt") == 0;
        }
        fsDirClose(&dir);
        if (!found) rc = RC_NOT_FOUND;
    }

    static char file_path[FS_MAX_PATH + 2];
    FsFile file;
    if (R_SUCCEEDED(rc)) {
        snprintf(file_path, sizeof(file_path), "/%s", ent.name);
        rc = fsFsOpenFile(&fs, file_path, FsOpenMode_Read, &file);
    }
    if (R_SUCCEEDED(rc)) {
        s64 size = 0;
        void *data = NULL;
        u64 got = 0;
        rc = fsFileGetSize(&file, &size);
        if (R_SUCCEEDED(rc) && (size < (s64)sizeof(PackagedMetaHeader) || size > 0x100000)) rc = RC_IO;
        if (R_SUCCEEDED(rc) && !(data = malloc(size))) rc = RC_NO_MEM;
        if (R_SUCCEEDED(rc)) rc = fsFileRead(&file, 0, data, size, FsReadOption_None, &got);
        if (R_SUCCEEDED(rc) && got != (u64)size) rc = RC_IO;
        if (R_SUCCEEDED(rc)) {
            *out = data;
            *out_size = (size_t)size;
        } else {
            free(data);
        }
        fsFileClose(&file);
    }
    fsFsClose(&fs);
    return rc;
}

// Next to the game when it's installed; otherwise (game cards) on the SD card.
static Storage *install_storage(u64 application_id) {
    NcmContentMetaKey key;
    NcmStorageId id;
    Storage *s = NULL;
    if (R_SUCCEEDED(content_get_latest_key(application_id, &key, &id))) s = get_storage(id);
    if (!s) s = get_storage(NcmStorageId_SdCard);
    return s ? s : first_open_storage();
}

Result content_install_update(u64 application_id, const UpdateSource *src, InstallResult *res) {
    memset(res, 0, sizeof(*res));
    const u64 patch_id = patch_id_for(application_id);

    const SourceFile *meta_file = update_source_find_suffix(src, ".cnmt.nca");
    NcmContentId meta_id;
    if (!meta_file || !parse_content_id(meta_file->name, &meta_id)) return CONTENT_RC_WRONG_GAME;

    Storage *s = install_storage(application_id);
    if (!s) return RC_NOT_FOUND;
    res->entry.storage = s->id;

    // The ticket first: if the console refuses it, nothing has been written yet.
    Result rc = install_ticket(src, res);
    if (R_FAILED(rc)) return rc;

    u8 *buf = malloc(NCA_READ_BUFFER_SIZE);
    if (!buf) return RC_NO_MEM;

    static NcmContentInfo infos[MAX_CONTENT_INFOS];
    static const SourceFile *files[MAX_CONTENT_INFOS];
    bool written[MAX_CONTENT_INFOS] = {0};
    memset(files, 0, sizeof(files));
    s32 count = 0;
    void *meta = NULL, *record = NULL;
    size_t meta_size = 0;
    u64 done = 0, total = 0;
    bool meta_written = false, recorded = false;

    // The metadata NCA lists the update's other files and its version.
    bool has = false;
    ncmContentStorageHas(&s->cs, &has, &meta_id);
    if (!has) {
        FILE *f = update_source_open(src, meta_file);
        rc = f ? write_content(s, f, (s64)meta_file->size, &meta_id, buf, NULL, &done, 0) : RC_NOT_FOUND;
        if (f) fclose(f);
        meta_written = R_SUCCEEDED(rc);
    }
    if (R_SUCCEEDED(rc))
        rc = read_packaged_meta(s, &meta_id, patch_id, &meta, &meta_size);

    const PackagedMetaHeader *h = meta;
    const u8 *m = meta;
    size_t ext_off = sizeof(PackagedMetaHeader), info_off = 0, cmi_off = 0, data_off = 0;
    u32 ext_data_size = 0;
    if (R_SUCCEEDED(rc)) {
        if (h->id != patch_id || h->type != NcmContentMetaType_Patch) {
            rc = CONTENT_RC_WRONG_GAME;
        } else {
            info_off = ext_off + h->extended_header_size;
            cmi_off = info_off + (size_t)h->content_count * PACKAGED_INFO_SIZE;
            data_off = cmi_off + (size_t)h->content_meta_count * sizeof(NcmContentMetaInfo);
            if (h->extended_header_size >= PATCH_EXT_DATA_SIZE_OFFSET + 4 && info_off <= meta_size)
                memcpy(&ext_data_size, m + ext_off + PATCH_EXT_DATA_SIZE_OFFSET, 4);
            if (data_off + ext_data_size > meta_size) rc = RC_IO;
        }
    }

    // The metadata itself comes first in the record, as the console's own installs do.
    if (R_SUCCEEDED(rc)) {
        NcmContentInfo *mi = &infos[count++];
        memset(mi, 0, sizeof(*mi));
        mi->content_id = meta_id;
        mi->size_low = (u32)meta_file->size;
        mi->size_high = (u8)(meta_file->size >> 32);
        mi->content_type = NcmContentType_Meta;
    }

    // Delta fragments only patch older updates in place; installs leave them out.
    for (u16 i = 0; R_SUCCEEDED(rc) && i < h->content_count; i++) {
        NcmContentInfo ci;
        memcpy(&ci, m + info_off + (size_t)i * PACKAGED_INFO_SIZE + PACKAGED_INFO_HASH_SIZE, sizeof(ci));
        if (ci.content_type == NcmContentType_DeltaFragment) continue;
        if (!memcmp(&ci.content_id, &meta_id, sizeof(meta_id))) continue;
        if (count >= MAX_CONTENT_INFOS) { rc = RC_NO_MEM; break; }
        infos[count++] = ci;
    }

    for (s32 i = 1; R_SUCCEEDED(rc) && i < count; i++) {
        has = false;
        ncmContentStorageHas(&s->cs, &has, &infos[i].content_id);
        if (has) continue;
        char name[48];
        nca_name(&infos[i].content_id, name, sizeof(name));
        files[i] = update_source_find(src, name);
        if (!files[i]) {
            snprintf(res->missing, sizeof(res->missing), "%s", name);
            rc = CONTENT_RC_MISSING_FILE;
        } else {
            total += files[i]->size;
        }
    }

    s64 free_space = 0;
    if (R_SUCCEEDED(rc) && R_SUCCEEDED(ncmContentStorageGetFreeSpaceSize(&s->cs, &free_space)) &&
        (u64)free_space < total)
        rc = CONTENT_RC_NO_SPACE;

    for (s32 i = 1; R_SUCCEEDED(rc) && i < count; i++) {
        if (!files[i]) continue;
        FILE *f = update_source_open(src, files[i]);
        if (!f) { rc = RC_NOT_FOUND; break; }
        rc = write_content(s, f, (s64)files[i]->size, &infos[i].content_id, buf, INSTALL_STEP_LABEL, &done, total);
        fclose(f);
        written[i] = R_SUCCEEDED(rc);
    }
    free(buf);

    // NCM's record: header, extended header, content infos, content meta infos, extended data.
    size_t record_size = 0;
    if (R_SUCCEEDED(rc)) {
        record_size = sizeof(NcmContentMetaHeader) + h->extended_header_size + count * sizeof(NcmContentInfo)
            + (data_off - cmi_off) + ext_data_size;
        record = calloc(1, record_size);
        if (!record) rc = RC_NO_MEM;
    }
    if (R_SUCCEEDED(rc)) {
        NcmContentMetaHeader mh = {
            .extended_header_size = h->extended_header_size,
            .content_count = (u16)count,
            .content_meta_count = h->content_meta_count,
            .attributes = h->attributes,
            .storage_id = 0,
        };
        u8 *p = record;
        memcpy(p, &mh, sizeof(mh));                           p += sizeof(mh);
        memcpy(p, m + ext_off, h->extended_header_size);      p += h->extended_header_size;
        memcpy(p, infos, count * sizeof(NcmContentInfo));     p += count * sizeof(NcmContentInfo);
        memcpy(p, m + cmi_off, data_off - cmi_off);           p += data_off - cmi_off;
        memcpy(p, m + data_off, ext_data_size);

        NcmContentMetaKey key;
        memset(&key, 0, sizeof(key));
        key.id = patch_id;
        key.version = h->version;
        key.type = NcmContentMetaType_Patch;
        key.install_type = NcmContentInstallType_Full;

        rc = ncmContentMetaDatabaseSet(&s->db, &key, record, record_size);
        if (R_SUCCEEDED(rc)) rc = ncmContentMetaDatabaseCommit(&s->db);
        if (R_SUCCEEDED(rc)) {
            recorded = true;
            res->entry.key = key;
            rc = nsrec_add_key(application_id, &key, s->id);
        }
    }
    free(record);
    free(meta);

    // Until the record is written, nothing points at the new files, so remove them again.
    if (R_FAILED(rc) && !recorded) {
        if (meta_written) ncmContentStorageDelete(&s->cs, &meta_id);
        for (s32 i = 1; i < count; i++)
            if (written[i]) ncmContentStorageDelete(&s->cs, &infos[i].content_id);
    }
    if (recorded) fill_display_version(&res->entry);
    return rc;
}
