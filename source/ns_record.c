#include <string.h>
#include <switch.h>
#include "ns_record.h"

// IApplicationManagerInterface commands not wrapped by libnx/libounce.
#define NS_CMD_PUSH_APPLICATION_RECORD          16
#define NS_CMD_LIST_APPLICATION_RECORD_CONTENT  17
#define NS_CMD_DELETE_APPLICATION_RECORD        27

#define NS_EVENT_INSTALLED 3
#define MAX_RECORDS 64

typedef struct {
    NcmContentMetaKey key;
    u8 storage_id;
    u8 padding[7];
} ContentStorageRecord;

static Result list_records(Service *srv, u64 application_id, ContentStorageRecord *out, s32 *out_count) {
    const struct {
        u64 offset;
        u64 application_id;
    } in = { 0, application_id };
    u32 count = 0;

    Result rc = serviceDispatchInOut(srv, NS_CMD_LIST_APPLICATION_RECORD_CONTENT, in, count,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { out, MAX_RECORDS * sizeof(ContentStorageRecord) } });

    *out_count = (s32)count;
    return rc;
}

static Result delete_record(Service *srv, u64 application_id) {
    return serviceDispatchIn(srv, NS_CMD_DELETE_APPLICATION_RECORD, application_id);
}

static Result push_record(Service *srv, u64 application_id, const ContentStorageRecord *records, s32 count) {
    const struct {
        u8 last_modified_event;
        u8 padding[7];
        u64 application_id;
    } in = { NS_EVENT_INSTALLED, {0}, application_id };

    return serviceDispatchIn(srv, NS_CMD_PUSH_APPLICATION_RECORD, in,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
        .buffers = { { records, count * sizeof(ContentStorageRecord) } });
}

static Result replace_record(Service *srv, u64 application_id,
                             const ContentStorageRecord *old_recs, s32 old_count,
                             const ContentStorageRecord *new_recs, s32 new_count) {
    Result rc = delete_record(srv, application_id);
    if (R_FAILED(rc)) return rc;

    rc = push_record(srv, application_id, new_recs, new_count);
    if (R_FAILED(rc))
        push_record(srv, application_id, old_recs, old_count);
    return rc;
}

static bool same_key(const NcmContentMetaKey *a, const NcmContentMetaKey *b) {
    return a->id == b->id && a->version == b->version && a->type == b->type;
}

static ContentStorageRecord g_old_recs[MAX_RECORDS], g_new_recs[MAX_RECORDS];

static Result remove_key(Service *srv, u64 application_id, const NcmContentMetaKey *key) {
    s32 count = 0, kept = 0;
    Result rc = list_records(srv, application_id, g_old_recs, &count);
    if (R_FAILED(rc)) return rc;

    for (s32 i = 0; i < count; i++) {
        if (!same_key(&g_old_recs[i].key, key))
            g_new_recs[kept++] = g_old_recs[i];
    }
    if (kept == count) return 0;

    return replace_record(srv, application_id, g_old_recs, count, g_new_recs, kept);
}

// Whether the console's game list has this game at all (archived games have an empty record).
static Result find_game(u64 application_id, bool *found) {
    static NsApplicationRecord recs[64];
    *found = false;
    for (s32 offset = 0;;) {
        s32 n = 0;
        Result rc = nsListApplicationRecord(recs, 64, offset, &n);
        if (R_FAILED(rc)) return rc;
        if (n <= 0) return 0;
        for (s32 i = 0; i < n; i++) {
            if (recs[i].application_id == application_id) {
                *found = true;
                return 0;
            }
        }
        offset += n;
    }
}

static Result add_key(Service *srv, u64 application_id, const NcmContentMetaKey *key, NcmStorageId storage) {
    s32 count = 0;
    Result rc = list_records(srv, application_id, g_old_recs, &count);
    if (R_FAILED(rc) || count == 0) {
        // Only a game the console doesn't know, or an empty (archived) record, gets a new
        // record. A record that exists but can't be read is never replaced.
        bool known = false;
        Result find_rc = find_game(application_id, &known);
        if (R_FAILED(find_rc)) return R_FAILED(rc) ? rc : find_rc;
        if (known && R_FAILED(rc)) return rc;

        memset(&g_new_recs[0], 0, sizeof(ContentStorageRecord));
        g_new_recs[0].key = *key;
        g_new_recs[0].storage_id = (u8)storage;
        return known ? replace_record(srv, application_id, g_old_recs, 0, g_new_recs, 1)
                     : push_record(srv, application_id, g_new_recs, 1);
    }

    for (s32 i = 0; i < count; i++) {
        if (!same_key(&g_old_recs[i].key, key)) continue;
        if (g_old_recs[i].storage_id == (u8)storage) return 0;
        // Same content somewhere else, e.g. a digital copy of a game card game: the record
        // has to point at the new copy, or the console keeps asking for the card.
        memcpy(g_new_recs, g_old_recs, count * sizeof(ContentStorageRecord));
        g_new_recs[i].storage_id = (u8)storage;
        return replace_record(srv, application_id, g_old_recs, count, g_new_recs, count);
    }
    if (count >= MAX_RECORDS) return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);

    memcpy(g_new_recs, g_old_recs, count * sizeof(ContentStorageRecord));
    memset(&g_new_recs[count], 0, sizeof(ContentStorageRecord));
    g_new_recs[count].key = *key;
    g_new_recs[count].storage_id = (u8)storage;

    return replace_record(srv, application_id, g_old_recs, count, g_new_recs, count + 1);
}

Result nsrec_remove_key(u64 application_id, const NcmContentMetaKey *key) {
    Service srv;
    Result rc = nsGetApplicationManagerInterface(&srv);
    if (R_FAILED(rc)) return rc;
    rc = remove_key(&srv, application_id, key);
    serviceClose(&srv);
    return rc;
}

Result nsrec_add_key(u64 application_id, const NcmContentMetaKey *key, NcmStorageId storage) {
    Service srv;
    Result rc = nsGetApplicationManagerInterface(&srv);
    if (R_FAILED(rc)) return rc;
    rc = add_key(&srv, application_id, key, storage);
    serviceClose(&srv);
    return rc;
}
