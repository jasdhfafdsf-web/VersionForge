#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <switch.h>
#include "update_files.h"
#include "content.h"

#define RC_NOT_FOUND MAKERESULT(Module_Libnx, LibnxError_NotFound)
#define RC_IO        MAKERESULT(Module_Libnx, LibnxError_IoError)
#define RC_NO_MEM    MAKERESULT(Module_Libnx, LibnxError_OutOfMemory)

#define PFS0_MAGIC 0x30534650   // "PFS0", the container format of .nsp files
#define PFS0_ENTRY_SIZE 0x18
#define MAX_SMALL_FILE 0x10000

#define MAX_SKIPPED 16

#define WHY_NSZ   "It's compressed (.nsz). On your PC, unpack it with the nsz tool\n" \
                  "(nsz -D \"file.nsz\"), then copy the .nsp it makes instead."
#define WHY_XCI   "It's a game card image (.xci), which VersionForge can't install.\n" \
                  "Convert it to an .nsp file on your PC, then copy that instead."
#define WHY_SPLIT "It's a split file without its archive bit. On a Windows PC, right-click\n" \
                  "it, choose Properties > Advanced, tick \"Folder is ready for archiving\"."
#define WHY_BAD   "It isn't a readable .nsp file. Copy it to the SD card again; if that\n" \
                  "doesn't help, dump or download it again."

static UpdateSource g_sources[MAX_UPDATE_SOURCES];
static int g_source_count;
static SkippedFile g_skipped[MAX_SKIPPED];
static int g_skipped_count;

static bool ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}

// The title ID in a name, e.g. "Game [0100F2C0115B7001].nsp"; the last one in the path wins.
// Title IDs start with "0" and a non-zero digit: "01" for Switch games, "04" for Switch 2 games.
// A 32-digit run is a rights ID (title ID first); a longer run glued to hex letters of a word
// ("Zelda0100...") is read from its end.
static u64 title_id_from_name(const char *path) {
    u64 found = 0;
    const char *p = path;
    while (*p) {
        if (!isxdigit((unsigned char)*p)) { p++; continue; }
        const char *start = p;
        while (isxdigit((unsigned char)*p)) p++;
        size_t len = (size_t)(p - start);
        if (len < 16) continue;
        const char *id = (len == 16 || len == 32) ? start : start + len - 16;
        if (id[0] != '0' || id[1] == '0') continue;
        char hex[17];
        memcpy(hex, id, 16);
        hex[16] = '\0';
        found = strtoull(hex, NULL, 16);
    }
    return found;
}

const SourceFile *update_source_find(const UpdateSource *src, const char *name) {
    for (int i = 0; i < src->count; i++)
        if (strcasecmp(src->files[i].name, name) == 0) return &src->files[i];
    return NULL;
}

const SourceFile *update_source_find_suffix(const UpdateSource *src, const char *suffix) {
    for (int i = 0; i < src->count; i++)
        if (ends_with(src->files[i].name, suffix)) return &src->files[i];
    return NULL;
}

FILE *update_source_open(const UpdateSource *src, const SourceFile *f) {
    char path[640];
    if (src->is_nsp) snprintf(path, sizeof(path), "%s", src->path);
    else snprintf(path, sizeof(path), "%s/%s", src->path, f->name);

    FILE *fp = fopen(path, "rb");
    if (fp && f->offset && fseek(fp, (long)f->offset, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    return fp;
}

Result update_source_read(const UpdateSource *src, const SourceFile *f, void **out, size_t *out_size) {
    if (f->size == 0 || f->size > MAX_SMALL_FILE) return RC_IO;
    FILE *fp = update_source_open(src, f);
    if (!fp) return RC_NOT_FOUND;
    void *data = malloc(f->size);
    if (!data) { fclose(fp); return RC_NO_MEM; }
    size_t got = fread(data, 1, f->size, fp);
    fclose(fp);
    if (got != f->size) { free(data); return RC_IO; }
    *out = data;
    *out_size = f->size;
    return 0;
}

bool update_ticket_rights_id(const void *tik, size_t size, u8 *out) {
    const u8 *p = tik;
    u32 sig_type;
    if (size < sizeof(sig_type)) return false;
    memcpy(&sig_type, p, sizeof(sig_type));

    // The ticket body follows the signature and its padding; the rights ID is 0x160 into it.
    size_t body;
    switch (sig_type) {
        case 0x10000: case 0x10003: body = 4 + 0x200 + 0x3C; break;  // RSA-4096
        case 0x10001: case 0x10004: body = 4 + 0x100 + 0x3C; break;  // RSA-2048
        case 0x10002: case 0x10005: body = 4 + 0x3C + 0x40; break;   // ECDSA
        default: return false;
    }
    if (size < body + 0x160 + 16) return false;
    memcpy(out, p + body + 0x160, 16);
    return true;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void add_skipped(const char *path, const char *why) {
    if (g_skipped_count >= MAX_SKIPPED) return;
    SkippedFile *k = &g_skipped[g_skipped_count++];
    snprintf(k->path, sizeof(k->path), "%.511s", path);
    snprintf(k->label, sizeof(k->label), "%s", base_name(path));
    k->title_id = title_id_from_name(path);
    k->why = why;
}

// A FAT32 split file is a folder of parts named 00, 01, ... With its archive bit set the
// console reads it as one file; without it, it shows up as a folder.
static bool is_split_dir(const char *dir) {
    char part[648];
    struct stat st;
    snprintf(part, sizeof(part), "%s/00", dir);
    return stat(part, &st) == 0 && S_ISREG(st.st_mode);
}

// Claims the next free slot; it only counts once finish_source keeps it.
static UpdateSource *new_source(const char *path, bool is_nsp) {
    if (g_source_count >= MAX_UPDATE_SOURCES) return NULL;
    UpdateSource *s = &g_sources[g_source_count];
    memset(s, 0, sizeof(*s));
    snprintf(s->path, sizeof(s->path), "%s", path);
    snprintf(s->label, sizeof(s->label), "%s", base_name(path));
    s->is_nsp = is_nsp;
    return s;
}

static void add_file(UpdateSource *s, const char *name, u64 offset, u64 size) {
    if (s->count >= MAX_SOURCE_FILES || strlen(name) >= sizeof(s->files[0].name)) return;
    SourceFile *f = &s->files[s->count++];
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->offset = offset;
    f->size = size;
}

// Keeps the source only when it holds an update's metadata (.cnmt.nca).
static void finish_source(UpdateSource *s) {
    if (!update_source_find_suffix(s, ".cnmt.nca")) return;

    // Rights IDs start with the title ID, big-endian.
    const SourceFile *tik = update_source_find_suffix(s, ".tik");
    void *data = NULL;
    size_t size = 0;
    u8 rights_id[16];
    if (tik && R_SUCCEEDED(update_source_read(s, tik, &data, &size))) {
        if (update_ticket_rights_id(data, size, rights_id))
            for (int i = 0; i < 8; i++) s->title_id = (s->title_id << 8) | rights_id[i];
        free(data);
    }
    if (!s->title_id) s->title_id = title_id_from_name(s->path);
    g_source_count++;
}

static void add_folder(const char *dir) {
    UpdateSource *s = new_source(dir, false);
    if (!s) return;
    DIR *d = opendir(dir);
    if (!d) return;

    struct dirent *ent;
    char path[640];
    struct stat st;
    while ((ent = readdir(d)) != NULL) {
        snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
            add_file(s, ent->d_name, 0, (u64)st.st_size);
    }
    closedir(d);
    finish_source(s);
}

static void add_nsp(const char *path) {
    UpdateSource *s = new_source(path, true);
    if (!s) return;
    FILE *f = fopen(path, "rb");
    if (!f) { add_skipped(path, WHY_BAD); return; }

    struct { u32 magic, file_count, string_size, reserved; } hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1 || hdr.magic != PFS0_MAGIC || hdr.file_count == 0 ||
        hdr.file_count > MAX_SOURCE_FILES || hdr.string_size > MAX_SMALL_FILE) {
        fclose(f);
        add_skipped(path, WHY_BAD);
        return;
    }

    size_t table = hdr.file_count * PFS0_ENTRY_SIZE;
    u8 *buf = malloc(table + hdr.string_size + 1);
    if (!buf || fread(buf, 1, table + hdr.string_size, f) != table + hdr.string_size) {
        free(buf);
        fclose(f);
        return;
    }
    fclose(f);
    buf[table + hdr.string_size] = '\0';

    u64 data_start = sizeof(hdr) + table + hdr.string_size;
    for (u32 i = 0; i < hdr.file_count; i++) {
        const u8 *e = buf + i * PFS0_ENTRY_SIZE;
        u64 offset, size;
        u32 name_offset;
        memcpy(&offset, e, 8);
        memcpy(&size, e + 8, 8);
        memcpy(&name_offset, e + 16, 4);
        if (name_offset < hdr.string_size)
            add_file(s, (const char *)buf + table + name_offset, data_start + offset, size);
    }
    free(buf);
    finish_source(s);
}

// A folder counts when it holds the update's files itself; folders inside it and .nsp
// files are looked at too, so an unzipped "0100.../0100.../" folder still works.
static void scan_dir(const char *dir, int depth) {
    add_folder(dir);

    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *ent;
    char path[640];
    struct stat st;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (is_split_dir(path)) add_skipped(path, ends_with(ent->d_name, ".nsz") ? WHY_NSZ : WHY_SPLIT);
            else if (depth < 2) scan_dir(path, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            if (ends_with(ent->d_name, ".nsp")) add_nsp(path);
            else if (ends_with(ent->d_name, ".nsz")) add_skipped(path, WHY_NSZ);
            else if (ends_with(ent->d_name, ".xci") || ends_with(ent->d_name, ".xcz")) add_skipped(path, WHY_XCI);
        }
    }
    closedir(d);
}

void update_files_scan(void) {
    g_source_count = 0;
    g_skipped_count = 0;
    mkdir(APP_DATA_PATH, 0755);
    mkdir(UPDATE_FILES_PATH, 0755);
    mkdir(DLC_FILES_PATH, 0755);
    mkdir(GAME_FILES_PATH, 0755);
    scan_dir(UPDATE_FILES_PATH, 0);
    scan_dir(DLC_FILES_PATH, 0);
    scan_dir(GAME_FILES_PATH, 0);
}

int update_files_for(u64 application_id, UpdateKind kind, const UpdateSource **out, int max) {
    int n = 0;
    for (int i = 0; i < g_source_count && n < max; i++) {
        u64 id = g_sources[i].title_id;
        // Game IDs end in 0x0000 or 0x2000-steps: updates add 0x800, DLC 0x1000 and more.
        // For "Install a game", a source without any ID is offered too; the install checks what it is.
        bool any_game = id == 0 || (id & 0x1FFF) == 0;
        bool match = kind == UPDATE_KIND_DLC  ? dlc_belongs_to(id, application_id)
                   : kind == UPDATE_KIND_GAME ? (application_id ? id == application_id : any_game)
                   : id == patch_id_for(application_id);
        if (match) out[n++] = &g_sources[i];
    }
    return n;
}

// "Mario Kart 8 Deluxe [0100152000022000][v0].nsp" -> "Mario Kart 8 Deluxe". False when no
// name is left, e.g. a folder named only by its title ID.
static bool name_from_label(const char *label, bool is_file, char *out, size_t size) {
    snprintf(out, size, "%s", label);
    char *cut = strpbrk(out, "[(");
    if (cut) *cut = '\0';
    else if (is_file && (cut = strrchr(out, '.')) != NULL) *cut = '\0';
    size_t len = strlen(out);
    while (len > 0 && strchr(" _-.", out[len - 1])) out[--len] = '\0';
    return len > 0 && !title_id_from_name(out);
}

bool update_files_name(u64 application_id, char *out, size_t size) {
    // The game's own files first, then its update's, then any of its DLC's.
    const u64 ids[2] = { application_id, patch_id_for(application_id) };
    for (int pass = 0; pass < 3; pass++) {
        for (int i = 0; i < g_source_count; i++) {
            u64 id = g_sources[i].title_id;
            bool match = pass < 2 ? id == ids[pass] : (id & ~0x1FFFULL) == (application_id & ~0x1FFFULL);
            if (match && name_from_label(g_sources[i].label, g_sources[i].is_nsp, out, size)) return true;
        }
    }
    for (int i = 0; i < g_skipped_count; i++) {
        u64 id = g_skipped[i].title_id;
        if (id && (id & ~0x1FFFULL) == (application_id & ~0x1FFFULL) &&
            name_from_label(g_skipped[i].label, true, out, size))
            return true;
    }
    out[0] = '\0';
    return false;
}

int update_files_skipped(u64 application_id, const SkippedFile **out, int max) {
    int n = 0;
    for (int i = 0; i < g_skipped_count && n < max; i++) {
        u64 id = g_skipped[i].title_id;
        // The game, its update (+0x800) and its DLC (+0x1000 and up) share the bits above 0x1FFF.
        if (!application_id || !id || (id & ~0x1FFFULL) == (application_id & ~0x1FFFULL))
            out[n++] = &g_skipped[i];
    }
    return n;
}

int update_files_all(const UpdateSource **out, int max) {
    int n = 0;
    for (int i = 0; i < g_source_count && n < max; i++) out[n++] = &g_sources[i];
    return n;
}

// ---------------------------------------------------------------------------
// Sizes and deleting
// ---------------------------------------------------------------------------

static bool is_package(const char *name) {
    return ends_with(name, ".nsp") || ends_with(name, ".nsz") || ends_with(name, ".xci") || ends_with(name, ".xcz");
}

u64 sd_path_size(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return (u64)st.st_size;
    DIR *d = opendir(path);
    if (!d) return 0;
    u64 total = 0;
    struct dirent *ent;
    char child[768];
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        total += sd_path_size(child);
    }
    closedir(d);
    return total;
}

bool sd_delete_tree(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0;
    // One entry at a time, re-reading the folder each time, so deleting doesn't upset readdir.
    char child[768];
    for (;;) {
        DIR *d = opendir(path);
        if (!d) return false;
        bool found = false;
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
            snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
            found = true;
            break;
        }
        closedir(d);
        if (!found) break;
        if (!sd_delete_tree(child)) return false;
    }
    return rmdir(path) == 0;
}

static bool is_top_folder(const char *dir) {
    return !strcmp(dir, UPDATE_FILES_PATH) || !strcmp(dir, DLC_FILES_PATH) || !strcmp(dir, GAME_FILES_PATH);
}

// Removes dir and the folders above it while they're empty, stopping at the updates, dlc
// and games folders. Only folders inside VersionForge's own folder are touched.
static void remove_empty_dirs(const char *dir) {
    char p[512];
    snprintf(p, sizeof(p), "%s", dir);
    while (!is_top_folder(p) && !strncmp(p, APP_DATA_PATH "/", strlen(APP_DATA_PATH "/")) && rmdir(p) == 0) {
        char *slash = strrchr(p, '/');
        if (!slash) break;
        *slash = '\0';
    }
}

static void remove_parent_dirs(const char *path) {
    char parent[512];
    snprintf(parent, sizeof(parent), "%s", path);
    char *slash = strrchr(parent, '/');
    if (!slash) return;
    *slash = '\0';
    remove_empty_dirs(parent);
}

u64 update_source_size(const UpdateSource *src) {
    if (src->is_nsp) return sd_path_size(src->path);
    u64 total = 0;
    for (int i = 0; i < src->count; i++)
        if (!is_package(src->files[i].name)) total += src->files[i].size;
    return total;
}

bool update_source_delete(const UpdateSource *src) {
    if (src->is_nsp) {
        bool ok = remove(src->path) == 0 || sd_delete_tree(src->path);
        remove_parent_dirs(src->path);
        return ok;
    }
    bool ok = true;
    char path[640];
    for (int i = 0; i < src->count; i++) {
        if (is_package(src->files[i].name)) continue;
        snprintf(path, sizeof(path), "%s/%s", src->path, src->files[i].name);
        if (remove(path) != 0) ok = false;
    }
    remove_empty_dirs(src->path);
    return ok;
}

u64 update_skipped_size(const SkippedFile *k) {
    return sd_path_size(k->path);
}

bool update_skipped_delete(const SkippedFile *k) {
    bool ok = sd_delete_tree(k->path);
    remove_parent_dirs(k->path);
    return ok;
}
