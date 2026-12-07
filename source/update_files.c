#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <switch.h>
#include "update_files.h"
#include "content.h"

#define RC_NOT_FOUND MAKERESULT(Module_Libnx, LibnxError_NotFound)
#define RC_IO        MAKERESULT(Module_Libnx, LibnxError_IoError)
#define RC_NO_MEM    MAKERESULT(Module_Libnx, LibnxError_OutOfMemory)

#define PFS0_MAGIC 0x30534650   // "PFS0", the container format of .nsp files
#define PFS0_ENTRY_SIZE 0x18
#define MAX_SMALL_FILE 0x10000

static UpdateSource g_sources[MAX_UPDATE_SOURCES];
static int g_source_count;

static bool ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}

static bool contains_nocase(const char *s, const char *needle) {
    size_t n = strlen(needle);
    for (; *s; s++)
        if (strncasecmp(s, needle, n) == 0) return true;
    return false;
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
    if (!f) return;

    struct { u32 magic, file_count, string_size, reserved; } hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1 || hdr.magic != PFS0_MAGIC || hdr.file_count == 0 ||
        hdr.file_count > MAX_SOURCE_FILES || hdr.string_size > MAX_SMALL_FILE) {
        fclose(f);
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
        if (S_ISDIR(st.st_mode) && depth < 2) scan_dir(path, depth + 1);
        else if (S_ISREG(st.st_mode) && ends_with(ent->d_name, ".nsp")) add_nsp(path);
    }
    closedir(d);
}

void update_files_scan(void) {
    g_source_count = 0;
    mkdir(APP_DATA_PATH, 0755);
    mkdir(UPDATE_FILES_PATH, 0755);
    scan_dir(UPDATE_FILES_PATH, 0);
}

int update_files_for(u64 application_id, const UpdateSource **out, int max) {
    u64 patch_id = patch_id_for(application_id);
    char hex[17];
    snprintf(hex, sizeof(hex), "%016lX", patch_id);

    // The ticket names the update; without one, the file or folder name has to.
    int n = 0;
    for (int i = 0; i < g_source_count && n < max; i++) {
        const UpdateSource *s = &g_sources[i];
        if (s->title_id == patch_id || contains_nocase(s->path, hex))
            out[n++] = s;
    }
    return n;
}
