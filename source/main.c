#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <switch.h>
#include "ui.h"
#include "app_list.h"
#include "content.h"
#include "blacklist.h"
#include "launch_check.h"
#include "version_list.h"
#include "update_files.h"

#define FIX_STEP_LABEL "Allowing this version to start"
#define HIDE_STEP_LABEL "Updating the version list"
#define REPORT_PATH    APP_DATA_PATH "/report.txt"
#define LAST_GAME_PATH APP_DATA_PATH "/last_game.txt"

static AppList g_apps;

// False when the game's name is only its title ID (its real name couldn't be found).
static bool has_name(const AppEntry *a) {
    char id[17];
    snprintf(id, sizeof(id), "%016lX", a->application_id);
    return strcmp(a->name, id) != 0;
}

// ---------------------------------------------------------------------------
// Menus
// ---------------------------------------------------------------------------

typedef struct {
    const char *title;
    const char **items;
    int count;
    int sel;
    const int *tabs;
    void (*info)(void *ctx);   // drawn above the items, every frame
    void *ctx;
    const char *hints;
    u64 buttons;               // extra buttons that close the menu (A and B always do)
} Menu;

// Runs the menu until A, B or one of m->buttons is pressed; returns that button.
static u64 menu_run(Menu *m) {
    int hold = 0;
    while (appletMainLoop()) {
        ui_screen(m->title);
        if (m->info) m->info(m->ctx);

        int rows = ui_rows_left();
        if (rows < 3) rows = 3;
        if (m->sel >= m->count) m->sel = m->count - 1;
        if (m->sel < 0) m->sel = 0;
        int start = m->sel - rows / 2;
        if (start > m->count - rows) start = m->count - rows;
        if (start < 0) start = 0;
        int end = start + rows < m->count ? start + rows : m->count;

        ui_set_tabs(m->tabs);
        for (int i = start; i < end; i++)
            ui_printf("%s%s\n", i == m->sel ? UI_SELECTED : "", m->items[i]);
        ui_set_tabs(NULL);

        char pos[32] = "";
        if (m->count > rows) snprintf(pos, sizeof(pos), "%d / %d", m->sel + 1, m->count);
        ui_footer(m->hints, pos);
        ui_present();

        padUpdate(&g_pad);
        u64 down = padGetButtonsDown(&g_pad);
        u64 held = padGetButtons(&g_pad);

        // Holding up/down scrolls after a short delay.
        u64 nav = down;
        if (held & (HidNpadButton_AnyUp | HidNpadButton_AnyDown)) {
            if (++hold > 24 && hold % 4 == 0) nav |= held & (HidNpadButton_AnyUp | HidNpadButton_AnyDown);
        } else {
            hold = 0;
        }

        if (nav & HidNpadButton_AnyUp) m->sel = m->sel > 0 ? m->sel - 1 : m->count - 1;
        if (nav & HidNpadButton_AnyDown) m->sel = m->sel < m->count - 1 ? m->sel + 1 : 0;
        if (down & HidNpadButton_AnyLeft) m->sel = m->sel - rows > 0 ? m->sel - rows : 0;
        if (down & HidNpadButton_AnyRight) m->sel = m->sel + rows < m->count - 1 ? m->sel + rows : m->count - 1;

        u64 pressed = down & (m->buttons | HidNpadButton_A | HidNpadButton_B);
        if (pressed & HidNpadButton_A) return HidNpadButton_A;
        if (pressed & HidNpadButton_B) return HidNpadButton_B;
        if (pressed) return pressed;
    }
    return HidNpadButton_B;
}

static void text_info(void *ctx) {
    ui_printf("%s\n\n", (const char *)ctx);
}

static int pick_update(const char *title, const char *heading, const UpdateList *list) {
    if (list->count == 1) return 0;

    const char *items[MAX_UPDATES];
    static char labels[MAX_UPDATES][96];
    for (int i = 0; i < list->count; i++) {
        char ver[32];
        format_version(&list->entries[i], ver, sizeof(ver));
        snprintf(labels[i], sizeof(labels[i]), "Update %s  " COLOR_MUTED "(%s)",
            ver, storage_name(list->entries[i].storage));
        items[i] = labels[i];
    }

    Menu m = {
        .title = title, .items = items, .count = list->count,
        .info = text_info, .ctx = (void *)heading,
        .hints = BTN_A " Select      " BTN_B " Cancel",
    };
    return menu_run(&m) == HidNpadButton_A ? m.sel : -1;
}

// ---------------------------------------------------------------------------
// Shared checks
// ---------------------------------------------------------------------------

// kaiHEN starts homebrew by taking over a game; that game's content must not be touched.
static bool is_host_game(u64 application_id) {
    u64 program_id = 0;
    if (R_FAILED(svcGetInfo(&program_id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)))
        return false;
    return (program_id & ~0xFFFULL) == (application_id & ~0xFFFULL);
}

static bool refuse_host_game(AppEntry *app) {
    if (!is_host_game(app->application_id)) return false;
    ui_screen(app->name);
    ui_warn("This game can't be changed right now.");
    ui_printf("\n");
    ui_text("kaiHEN is running through this game, so its files are in use.");
    ui_text("Close it, start kaiHEN from a different game, and try again.");
    ui_wait_ok();
    return true;
}

static void heading(const char *text) {
    ui_printf(COLOR_ACCENT "%s" COLOR_RESET "\n\n", text);
}

// A screen saying why an action can't run, and what to do instead.
static void explain(const char *title, const char *head, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void explain(const char *title, const char *head, const char *fmt, ...) {
    static char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    ui_screen(title);
    heading(head);
    ui_printf("%s\n", text);
    ui_wait_ok();
}

static const char *kind_folder(UpdateKind kind) {
    return kind == UPDATE_KIND_DLC ? DLC_FILES_PATH : kind == UPDATE_KIND_GAME ? GAME_FILES_PATH : UPDATE_FILES_PATH;
}

// The first file found that can't be used, and what to do about it. Four lines.
static void show_skipped(u64 application_id) {
    const SkippedFile *skipped[16];
    int n = update_files_skipped(application_id, skipped, 16);
    if (n == 0) return;
    char more[24] = "";
    if (n > 1) snprintf(more, sizeof(more), " (and %d more)", n - 1);
    ui_printf("\n" COLOR_YELLOW "Found %s%s, but can't use it:" COLOR_RESET "\n", skipped[0]->label, more);
    ui_printf("%s\n", skipped[0]->why);
}

// What to copy where, when no files were found for an install. At most 11 lines.
static void explain_no_files(const char *title, UpdateKind kind, u64 application_id) {
    ui_screen(title);
    if (kind == UPDATE_KIND_GAME && !application_id) {
        heading("No game files found");
        ui_text("   1.  Copy the game's .nsp file, or its unzipped folder, to");
        ui_text("        " GAME_FILES_PATH "/ on your SD card.");
        ui_text("   2.  Open VersionForge again and press X on the game list.");
        ui_printf("\n");
        ui_warn("Only install games you own: your own game card dumps, or games you bought.");
    } else {
        const char *what = kind == UPDATE_KIND_DLC ? "DLC" : kind == UPDATE_KIND_GAME ? "game" : "update";
        char head[48];
        snprintf(head, sizeof(head), "No %s files found", what);
        heading(head);
        ui_printf("Copy the %s's .nsp file or unzipped folder to\n", what);
        ui_printf("%s/ on your SD card, then open VersionForge again.\n\n", kind_folder(kind));
        ui_text("VersionForge finds it by its ticket (.tik file), or by its title ID in the");
        if (kind == UPDATE_KIND_DLC)
            ui_printf("file or folder name. This game's DLC IDs start with %013lX.\n", (application_id + 0x1000) >> 12);
        else
            ui_printf("file or folder name, which for this %s is %016lX.\n", what,
                kind == UPDATE_KIND_UPDATE ? patch_id_for(application_id) : application_id);
    }
    show_skipped(application_id);
    ui_wait_ok();
}

// A code mod (exefs) only works with the version it was made for; with another one the
// game usually won't start. Two lines, only when the game has one.
static void warn_code_mod(u64 application_id) {
    char path[96];
    struct stat st;
    snprintf(path, sizeof(path), "sdmc:/kaihen/contents/%016lx/exefs", application_id);
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    ui_warn("A mod replaces this game's code. If it won't start, rename or delete:");
    ui_printf("%s/\n", path);
}

// Updates and DLC need the game itself on the console first.
static bool refuse_not_installed(AppEntry *app, const char *head) {
    if (app->content_found) return false;
    explain(app->name, head,
        "This game isn't on the console, so there's nothing to add this to.\n\n"
        "Put the game back first: choose \"Install this game from SD card\",\n"
        "redownload it from the Nintendo eShop, or insert its game card.\n"
        "Then open VersionForge again.");
    return true;
}

static void do_hide_notice(AppEntry *app, bool after_downgrade);

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

static bool run_launch_fix(AppEntry *app) {
    ui_step_start(FIX_STEP_LABEL);
    u32 before = 0, after = 0;
    Result rc = launch_required_reset(app->application_id, &before, &after);
    bool ok = R_SUCCEEDED(rc) && after == 0;
    ui_step_done(FIX_STEP_LABEL, ok);
    if (R_FAILED(rc)) ui_error_code(rc);
    return ok;
}

static void do_downgrade(AppEntry *app) {
    if (!app->has_update) {
        explain(app->name, "Downgrade / remove update",
            "No update is installed, so there's nothing to downgrade.\n"
            "This game is on its original version%s%s%s.\n\n%s",
            app->display_version[0] ? " (" : "", app->display_version, app->display_version[0] ? ")" : "",
            app->backup_count > 0 ? "To put a saved update back, choose \"Restore saved update\"."
                                  : "To install an update from your PC, choose \"Install update from SD card\".");
        return;
    }
    if (refuse_host_game(app)) return;

    ui_screen(app->name);
    ui_note("Looking for the installed update...");
    ui_present();

    static UpdateList updates;
    Result rc = content_list_updates(app->application_id, &updates);
    if (updates.count == 0) {
        ui_screen(app->name);
        ui_error("VersionForge couldn't find an installed update for this game.");
        if (R_FAILED(rc)) ui_error_code(rc);
        ui_wait_ok();
        return;
    }

    int idx = pick_update(app->name, "Which update should be removed?", &updates);
    if (idx < 0) return;
    UpdateEntry *entry = &updates.entries[idx];

    char ver[32], size_text[32] = "", free_text[32] = "";
    format_version(entry, ver, sizeof(ver));
    u64 size = 0, free_space = 0;
    bool size_known = R_SUCCEEDED(content_update_size(entry, &size));
    bool free_known = R_SUCCEEDED(content_sd_free_space(&free_space));
    ui_format_size(size, size_text, sizeof(size_text));
    ui_format_size(free_space, free_text, sizeof(free_text));

    // Checked first, on its own screen: the summary below already uses all 11 rows.
    if (size_known && free_known && free_space < size + 16 * 1024 * 1024) {
        ui_screen(app->name);
        heading("Not enough free space");
        ui_error("There isn't enough free space on your SD card to save the update.");
        ui_printf("It needs %s, but only %s is free.\n\n", size_text, free_text);
        ui_text("Free up space on the SD card, then try again.");
        ui_wait_ok();
        return;
    }

    // At most 11 lines: that's all the console shows above the footer.
    bool blacklisted = blacklist_blocks(&app->blacklist, 0);
    ui_screen(app->name);
    heading("Downgrade to 1.0.0?");
    if (size_known)
        ui_printf("   1.  Update %s is saved to your SD card " COLOR_MUTED "(%s)" COLOR_RESET ".\n", ver, size_text);
    else
        ui_printf("   1.  Update %s is saved to your SD card.\n", ver);
    ui_text("   2.  The update is removed from the console.");
    if (blacklisted)
        ui_text("   3.  The update prompt is cleared, but Nintendo's blacklist still blocks 1.0.0.");
    else
        ui_text("   3.  The game is allowed to start on 1.0.0 without asking for the update.");
    ui_printf("\n");
    ui_text("You can put the update back any time with \"Restore saved update\".");
    ui_printf("\n");
    ui_warn("Save data from a newer version may not work on 1.0.0.");
    ui_warn("Back up your saves first, for example with JKSV.");
    if (blacklisted)
        ui_warn("Clear its blacklist entry with a blacklist tool, or 1.0.0 won't start.");

    if (!ui_confirm("Downgrade", "Cancel")) return;

    ui_screen(app->name);
    heading("Downgrading to 1.0.0");
    ui_footer(COLOR_MUTED "Please don't close VersionForge or turn off the console.", NULL);

    // Without the update a physical game may have no readable name, so keep it with the backup.
    if (app->name_found) content_save_name(app->application_id, app->name);

    ui_step_start(BACKUP_STEP_LABEL);
    rc = content_backup_update(app->application_id, entry);
    ui_step_done(BACKUP_STEP_LABEL, R_SUCCEEDED(rc));
    if (R_FAILED(rc)) {
        ui_printf("\n");
        ui_error("The update couldn't be saved, so nothing was changed.");
        ui_text("Check that your SD card has free space and is working.");
        ui_error_code(rc);
        ui_wait_ok();
        return;
    }

    ui_step_start("Removing the update");
    rc = content_delete_update(app->application_id, entry);
    ui_step_done("Removing the update", R_SUCCEEDED(rc));
    if (R_FAILED(rc)) {
        ui_printf("\n");
        ui_error("The update couldn't be removed. The game hasn't changed.");
        ui_text("The backup on your SD card is complete, so you can try again.");
        ui_error_code(rc);
        app_entry_refresh(app);
        ui_wait_ok();
        return;
    }

    bool fixed = run_launch_fix(app);
    app_entry_refresh(app);

    ui_printf("\n");
    ui_success("Done! The game is back on version 1.0.0.");
    if (app_blacklisted(app)) {
        ui_warn("It won't start until its Nintendo blacklist entry is cleared.");
    } else if (fixed) {
        ui_note("If it still asks for an update, restart your console.");
    } else {
        ui_warn("The game may still ask for the update when you start it.");
        ui_text("Restart your console, then choose \"Let this version start\" here.");
    }
    warn_code_mod(app->application_id);
    ui_wait_ok();

    // Asked on its own screen: the result above already fills most of the console's 11 rows.
    // Not for blacklisted games, which won't start until the blacklist entry is cleared anyway.
    if (app_update_offered(app) && !app_blacklisted(app))
        do_hide_notice(app, true);
}

static void do_restore(AppEntry *app) {
    if (refuse_not_installed(app, "Restore saved update")) return;
    if (app->has_update) {
        explain(app->name, "Restore saved update",
            "An update (%s) is installed now, so a saved one can't go on top of it.\n\n"
            "To switch to a saved update, first choose \"Downgrade / remove update\"\n"
            "(it saves the installed update too), then \"Restore saved update\".",
            app->display_version[0] ? app->display_version : "unknown version");
        return;
    }

    static UpdateList backups;
    content_list_backups(app->application_id, &backups);
    if (backups.count == 0) {
        explain(app->name, "Restore saved update",
            "There are no saved updates for this game on your SD card.\n\n"
            "VersionForge saves an update when you downgrade the game. They're kept in\n"
            BACKUP_BASE_PATH "/%016lX <game name>/.\n\n"
            "To install an update from your PC, choose \"Install update from SD card\".",
            app->application_id);
        return;
    }
    if (refuse_host_game(app)) return;

    int idx = pick_update(app->name, "Which update should be restored?", &backups);
    if (idx < 0) return;
    UpdateEntry *entry = &backups.entries[idx];

    char ver[32];
    format_version(entry, ver, sizeof(ver));

    ui_screen(app->name);
    char title[64];
    snprintf(title, sizeof(title), "Restore update %s?", ver);
    heading(title);
    ui_text("The saved update is reinstalled from your SD card.");
    ui_text("The copy on your SD card is kept, so you can downgrade again later.");
    if (!ui_confirm("Restore", "Cancel")) return;

    ui_screen(app->name);
    snprintf(title, sizeof(title), "Restoring update %s", ver);
    heading(title);
    ui_footer(COLOR_MUTED "Please don't close VersionForge or turn off the console.", NULL);

    ui_step_start(RESTORE_STEP_LABEL);
    Result rc = content_restore_update(app->application_id, entry);
    ui_step_done(RESTORE_STEP_LABEL, R_SUCCEEDED(rc));
    app_entry_refresh(app);

    ui_printf("\n");
    if (rc == CONTENT_RC_NO_SPACE) {
        ui_error("There isn't enough free space to reinstall the update.");
        ui_printf("Free up space in %s and try again.\n", storage_name(entry->storage));
    } else if (R_FAILED(rc)) {
        ui_error("The update couldn't be reinstalled.");
        ui_text("Your saved copy on the SD card hasn't changed, so you can try again.");
        ui_error_code(rc);
    } else {
        ui_printf(COLOR_GREEN "Done! The game is on version %s again." COLOR_RESET "\n", ver);
        warn_code_mod(app->application_id);
    }
    ui_wait_ok();
}

// app is NULL when installing a whole game the console doesn't have yet.
// Returns the game's ID when a game was installed, else 0.
static u64 do_install(AppEntry *app, UpdateKind kind) {
    const char *what = kind == UPDATE_KIND_DLC ? "DLC" : kind == UPDATE_KIND_GAME ? "game" : "update";
    const char *title = app ? app->name : "Install a game";
    u64 application_id = app ? app->application_id : 0;
    static char text[96];

    if (app && kind != UPDATE_KIND_GAME &&
        refuse_not_installed(app, kind == UPDATE_KIND_DLC ? "Install DLC from SD card" : "Install update from SD card"))
        return 0;
    if (app && kind == UPDATE_KIND_GAME && app->base_installed) {
        NcmContentMetaKey key;
        NcmStorageId storage = NcmStorageId_SdCard;
        content_get_latest_key(application_id, &key, &storage);
        explain(title, "Install this game from SD card",
            "This game is already installed in %s, so there's nothing to install.\n\n"
            "To add its update or DLC, choose \"Install update from SD card\" or\n"
            "\"Install DLC from SD card\".", storage_name(storage));
        return 0;
    }

    const UpdateSource *sources[MAX_UPDATE_SOURCES];
    int count = update_files_for(application_id, kind, sources, MAX_UPDATE_SOURCES);
    if (count == 0) {
        explain_no_files(title, kind, application_id);
        return 0;
    }
    if (app && refuse_host_game(app)) return 0;

    int idx = 0;
    if (count > 1) {
        const char *items[MAX_UPDATE_SOURCES];
        for (int i = 0; i < count; i++) items[i] = sources[i]->label;
        snprintf(text, sizeof(text), "Which %s should be installed?", what);
        Menu m = {
            .title = title, .items = items, .count = count,
            .info = text_info, .ctx = text,
            .hints = BTN_A " Select      " BTN_B " Cancel",
        };
        if (menu_run(&m) != HidNpadButton_A) return 0;
        idx = m.sel;
    }
    const UpdateSource *src = sources[idx];

    ui_screen(title);
    snprintf(text, sizeof(text), "Install this %s?", what);
    heading(text);
    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("%s\t%s\n", src->is_nsp ? "File" : "Folder", src->label);
    ui_set_tabs(NULL);
    ui_printf("\n");
    ui_printf("The %s is installed from your SD card, like a normal download.\n", what);
    ui_text("Afterwards, VersionForge asks whether to delete the copy on your SD card.");
    if (app && kind == UPDATE_KIND_UPDATE && app->has_update) {
        ui_printf("\n");
        ui_printf("Update %s is installed now. If this one is newer, it replaces it.\n",
            app->display_version[0] ? app->display_version : "");
    }
    ui_printf("\n");
    ui_warn("Only install games and DLC you own. Don't use VersionForge for piracy.");
    if (!ui_confirm("Install", "Cancel")) return 0;

    ui_screen(title);
    snprintf(text, sizeof(text), "Installing the %s", what);
    heading(text);
    ui_footer(COLOR_MUTED "Please don't close VersionForge or turn off the console.", NULL);

    static InstallResult res;
    ui_step_start(INSTALL_STEP_LABEL);
    Result rc = content_install_update(application_id, src, false, &res);
    ui_step_done(INSTALL_STEP_LABEL, R_SUCCEEDED(rc));

    // A refused ticket isn't the end when the console already has the license (bought on an
    // account here, or its virtual game card loaded here): the files can go in without it.
    bool skipped = false;
    if (res.ticket_failed) {
        ui_printf("\n");
        ui_error("The console didn't accept the ticket (.tik file) in these files.");
        ui_text("If you own this on an account on this console, the license is already here,");
        ui_text("and the files can be installed without the ticket.");
        ui_warn("Without that license it won't start until you redownload it from the eShop.");
        ui_warn("Only do this for games and DLC you own.");
        ui_error_code(rc);
        if (!ui_confirm("Install without it", "Cancel")) return 0;

        ui_screen(title);
        heading(text);
        ui_footer(COLOR_MUTED "Please don't close VersionForge or turn off the console.", NULL);
        ui_step_start(INSTALL_STEP_LABEL);
        rc = content_install_update(application_id, src, true, &res);
        ui_step_done(INSTALL_STEP_LABEL, R_SUCCEEDED(rc));
        skipped = true;
    }
    if (app) app_entry_refresh(app);
    else if (R_SUCCEEDED(rc)) app_list_get(&g_apps);

    ui_printf("\n");
    if (rc == CONTENT_RC_NO_SPACE) {
        ui_error("There isn't enough free space to install it.");
        ui_printf("Free up space in %s and try again.\n", storage_name(res.entry.storage));
    } else if (rc == CONTENT_RC_WRONG_GAME) {
        ui_error(!app ? "This isn't a game, so nothing was installed."
                 : kind == UPDATE_KIND_GAME ? "These files are a different game, so nothing was installed."
                 : "This doesn't belong to this game, so nothing was installed.");
        ui_printf("Check which file you copied to %s/.\n", kind_folder(kind));
    } else if (rc == CONTENT_RC_ALREADY_INSTALLED) {
        if (kind == UPDATE_KIND_UPDATE) ui_text("This update, or a newer one, is already installed.");
        else ui_printf("This %s is already installed.\n", what);
    } else if (rc == CONTENT_RC_COMPRESSED) {
        ui_error("These files are compressed (.ncz, from an .nsz), so nothing was installed.");
        ui_text("On your PC, unpack the .nsz with the nsz tool (nsz -D \"file.nsz\"), then");
        ui_printf("copy the .nsp it makes to %s/.\n", kind_folder(kind));
    } else if (rc == CONTENT_RC_MISSING_FILE) {
        ui_error("A file is missing, so nothing was installed:");
        ui_printf("%s\n", res.missing);
        ui_printf("Copy the whole folder or .nsp file to %s/ again.\n", kind_folder(kind));
    } else if (res.meta_failed) {
        ui_error("VersionForge couldn't read the .cnmt.nca file, so nothing was installed.");
        ui_printf("Copy the files to %s/ again, then try again.\n", kind_folder(kind));
        ui_error_code(rc);
    } else if (res.record_failed) {
        ui_error("The console's game list didn't take it, so the install was undone.");
        ui_text("Restart the console and try again.");
        ui_error_code(rc);
    } else if (res.ticket_failed) {
        ui_error("The console didn't accept the ticket (.tik file), so nothing was installed.");
        if (kind != UPDATE_KIND_UPDATE) ui_text("A ticket from another console or account can't be used here.");
        ui_error_code(rc);
    } else if (R_FAILED(rc)) {
        snprintf(text, sizeof(text), "The %s couldn't be installed.", what);
        ui_error(text);
        ui_error_code(rc);
    } else if (kind == UPDATE_KIND_UPDATE) {
        char ver[32];
        format_version(&res.entry, ver, sizeof(ver));
        ui_printf(COLOR_GREEN "Done! The game is on version %s now." COLOR_RESET "\n", ver);
    } else {
        ui_printf(COLOR_GREEN "Done! The %s is installed." COLOR_RESET "\n", what);
        if (kind == UPDATE_KIND_GAME) ui_text("It's on your HOME menu and in VersionForge's game list.");
    }
    if (R_SUCCEEDED(rc) && res.replaced > 0)
        ui_text("The older version was removed.");
    if (R_SUCCEEDED(rc) && res.replace_failed)
        ui_warn(kind == UPDATE_KIND_UPDATE ? "The old update is still there: remove it with \"Downgrade / remove update\"."
                                           : "The older version is still installed next to it.");
    if (R_SUCCEEDED(rc) && skipped)
        ui_note("Installed without its ticket. If it won't start, redownload it from the eShop.");
    if (R_SUCCEEDED(rc) && res.ticket_unchecked) {
        ui_warn("VersionForge couldn't check the ticket.");
        ui_text(kind == UPDATE_KIND_UPDATE ? "If the game shows an error when it starts, downgrade it here again."
                                           : "If it doesn't work, the console is missing its ticket.");
    }
    if (R_SUCCEEDED(rc) && kind == UPDATE_KIND_UPDATE) warn_code_mod(application_id);

    // Once it's on the console, the copy on the SD card is only taking up space.
    if (R_SUCCEEDED(rc) || rc == CONTENT_RC_ALREADY_INSTALLED) {
        if (ui_rows_left() < 2) {
            ui_wait_ok();
            ui_screen(title);
        }
        ui_printf("\n");
        ui_printf("Delete the %s from your SD card? It's installed, so it isn't needed now.\n",
            src->is_nsp ? "file" : "folder");
        if (ui_confirm("Delete", "Keep")) {
            char where[512];
            snprintf(where, sizeof(where), "%s", src->path + strlen("sdmc:"));
            u64 game_id = app ? application_id : res.entry.key.id;
            bool ok = update_source_delete(src);
            update_files_scan();
            for (int i = 0; i < g_apps.count; i++)
                if (g_apps.entries[i].application_id == game_id) app_entry_refresh(&g_apps.entries[i]);
            if (!ok)
                explain(title, "Not all of it could be deleted",
                    "Delete the rest on a PC: put the SD card in your PC (or connect the\n"
                    "console over USB) and delete:\n%s", where);
        }
    } else {
        ui_wait_ok();
    }
    return R_SUCCEEDED(rc) && kind == UPDATE_KIND_GAME ? res.entry.key.id : 0;
}

// Saves the game's installed update as a single .nsp file in UPDATE_FILES_PATH/ without
// removing it from the console, so "Install update from SD card" (or PC tools) can use it later.
static void do_save_update_nsp(AppEntry *app) {
    if (!app->has_update) {
        explain(app->name, "Save update to SD card (.nsp)",
            "No update is installed for this game, so there's nothing to save.\n\n"
            "To install an update from your SD card, choose \"Install update from SD card\".");
        return;
    }

    static UpdateList updates;
    content_list_updates(app->application_id, &updates);
    if (updates.count == 0) {
        explain(app->name, "Save update to SD card (.nsp)",
            "No installed update could be found in storage for this game.");
        return;
    }

    int idx = pick_update(app->name, "Which update should be saved as .nsp?", &updates);
    if (idx < 0) return;
    UpdateEntry *entry = &updates.entries[idx];

    u64 size = 0, free_space = 0;
    content_update_size(entry, &size);
    char ver[32], size_text[32], free_text[32];
    format_version(entry, ver, sizeof(ver));
    ui_format_size(size, size_text, sizeof(size_text));

    if (R_SUCCEEDED(content_sd_free_space(&free_space)) && free_space < size + 16 * 1024 * 1024) {
        ui_format_size(free_space, free_text, sizeof(free_text));
        explain(app->name, "Not enough free space",
            "There isn't enough free space on your SD card to save the update.\n"
            "It needs %s, but only %s is free.\n\n"
            "Free up space on the SD card, then try again.", size_text, free_text);
        return;
    }

    ui_screen(app->name);
    heading("Save update as .nsp?");
    ui_printf("Update %s " COLOR_MUTED "(%s)" COLOR_RESET " is saved as an .nsp file in\n", ver, size_text);
    ui_text(UPDATE_FILES_PATH "/. The update stays installed on the console.");
    ui_printf("\n");
    ui_text("You can copy it to your PC or reinstall it later with \"Install update from SD card\".");
    if (!ui_confirm("Save .nsp", "Cancel")) return;

    ui_screen(app->name);
    heading("Saving the update (.nsp)");
    ui_footer(COLOR_MUTED "Please don't close VersionForge or turn off the console.", NULL);
    ui_step_start(SAVE_UPDATE_STEP_LABEL);

    char saved_path[256];
    Result rc = content_save_update_nsp(app->application_id, entry,
        has_name(app) ? app->name : NULL, saved_path, sizeof(saved_path));
    ui_step_done(SAVE_UPDATE_STEP_LABEL, R_SUCCEEDED(rc) || rc == CONTENT_RC_ALREADY_SAVED);

    update_files_scan();
    app_entry_refresh(app);

    const char *shown_path = !strncmp(saved_path, "sdmc:", 5) ? saved_path + 5 : saved_path;
    ui_printf("\n");
    if (rc == CONTENT_RC_ALREADY_SAVED) {
        ui_text("This update .nsp is already on your SD card:");
        ui_printf("%s\n", shown_path);
    } else if (rc == CONTENT_RC_NO_SPACE) {
        ui_error("There isn't enough free space on your SD card.");
        ui_text("Free up space on the SD card, then try again.");
    } else if (R_FAILED(rc)) {
        ui_error("The update .nsp couldn't be saved.");
        ui_text("Nothing on the console was changed, so you can try again.");
        ui_error_code(rc);
    } else {
        ui_success("Done! Update saved as .nsp:");
        ui_printf("%s\n", shown_path);
        ui_note("Includes .cnmt.xml with SHA-256 hashes for VersionForge and PC tools.");
    }
    ui_wait_ok();
}

// Copies the game's installed DLC to DLC_FILES_PATH, where "Install DLC from SD card" finds it.
static void do_save_dlc(AppEntry *app) {
    static UpdateList dlc;
    content_list_dlc(app->application_id, &dlc);
    if (dlc.count == 0) {
        explain(app->name, "Save DLC to SD card",
            "No DLC for this game is installed on the console, so there's nothing to save.\n\n"
            "To install DLC copied from your PC, choose \"Install DLC from SD card\".");
        return;
    }

    u64 total = 0, free_space = 0;
    for (int i = 0; i < dlc.count; i++) {
        u64 size = 0;
        content_update_size(&dlc.entries[i], &size);
        total += size;
    }
    char size_text[32], free_text[32];
    ui_format_size(total, size_text, sizeof(size_text));
    if (R_SUCCEEDED(content_sd_free_space(&free_space)) && free_space < total + 16 * 1024 * 1024) {
        ui_format_size(free_space, free_text, sizeof(free_text));
        explain(app->name, "Not enough free space",
            "There isn't enough free space on your SD card to save the DLC.\n"
            "It needs %s, but only %s is free.\n\n"
            "Free up space on the SD card, then try again.", size_text, free_text);
        return;
    }

    ui_screen(app->name);
    heading("Save DLC to SD card?");
    ui_printf("%d DLC " COLOR_MUTED "(%s)" COLOR_RESET " %s copied to " DLC_FILES_PATH "/,\n",
        dlc.count, size_text, dlc.count == 1 ? "is" : "are");
    ui_text("one folder each. The DLC stays installed.");
    ui_printf("\n");
    ui_text("To put it back later, choose \"Install DLC from SD card\".");
    ui_note("The console keeps the DLC's license, so the copy reinstalls on this console.");
    ui_note("No ticket is copied, so it won't work on another console.");
    if (!ui_confirm("Save", "Cancel")) return;

    ui_screen(app->name);
    heading("Saving the DLC");
    ui_footer(COLOR_MUTED "Please don't close VersionForge or turn off the console.", NULL);
    ui_step_start(SAVE_DLC_STEP_LABEL);
    u64 done = 0;
    int saved = 0, already = 0;
    Result rc = 0;
    for (int i = 0; i < dlc.count && R_SUCCEEDED(rc); i++) {
        Result one = content_save_dlc(&dlc.entries[i], has_name(app) ? app->name : NULL, &done, total);
        if (one == CONTENT_RC_ALREADY_SAVED) already++;
        else if (R_SUCCEEDED(one)) saved++;
        else rc = one;
    }
    ui_step_done(SAVE_DLC_STEP_LABEL, R_SUCCEEDED(rc));

    // The new folders count as DLC files now.
    update_files_scan();
    app_entry_refresh(app);

    ui_printf("\n");
    if (R_FAILED(rc)) {
        ui_error("Not all of the DLC could be saved.");
        ui_text("Choose \"Save DLC to SD card\" again: it carries on where it stopped.");
        ui_text("If it stops again, restart the console, then try once more.");
        ui_error_code(rc);
    } else {
        ui_printf(COLOR_GREEN "Done! %d DLC saved to " DLC_FILES_PATH "/." COLOR_RESET "\n", saved);
        if (already > 0) ui_printf("%d DLC %s already there, so %s skipped.\n", already,
            already == 1 ? "was" : "were", already == 1 ? "it was" : "they were");
        ui_text("To reinstall it later, choose \"Install DLC from SD card\".");
    }
    ui_wait_ok();
}

static void do_launch_fix(AppEntry *app) {
    ui_screen(app->name);
    heading("Let this version start");
    if (app_needs_launch_fix(app)) {
        ui_text("This game was played with a newer update on this console, so the");
        ui_text("console now asks for that update before the game can start.");
        ui_printf("\n");
        ui_text("VersionForge can clear that, so the installed version starts normally.");
        ui_note("Playing with the newer update again brings the prompt back.");
        if (!ui_confirm("Allow it", "Cancel")) return;
    } else {
        // The console's value can't always be read, so clearing it is still offered.
        ui_text("The console isn't asking for a newer update before this game starts,");
        ui_text("so there's nothing to clear.");
        ui_printf("\n");
        ui_text("If the game still says an update is required, restart the console.");
        ui_text("If it keeps asking, come back here and press A to clear it anyway.");
        if (!ui_confirm("Clear it anyway", "Back")) return;
    }

    ui_screen(app->name);
    heading("Let this version start");
    bool ok = run_launch_fix(app);
    app_entry_refresh(app);

    ui_printf("\n");
    if (ok) {
        ui_success("Done! The game should start now.");
        ui_note("If it still asks for an update, restart your console.");
    } else {
        ui_error("The console didn't accept the change.");
        ui_text("Restart your console and try again.");
    }
    ui_wait_ok();
}

// "needs update 6", or "listed (type)" when the entry names no version.
static void blacklist_text(const BlacklistEntry *bl, char *out, size_t out_size) {
    if (bl->required_version > 0)
        snprintf(out, out_size, "needs update %ld", bl->required_version >> 16);
    else
        snprintf(out, out_size, "listed (%s)", bl->type);
}

// after_downgrade: asked right after a downgrade instead of picked from the game's menu.
static void do_hide_notice(AppEntry *app, bool after_downgrade) {
    if (!app_update_offered(app)) {
        explain(app->name, "Hide the update notice", "%s\n\n"
            "If a notice still shows when the game starts, restart the console and\n"
            "open VersionForge again.",
            app->list_found ? "The console doesn't know of an update newer than the installed one,\n"
                              "so there's no update notice to hide."
                            : "This game isn't in the console's version list, so there's no update\n"
                              "notice to hide.");
        return;
    }
    ui_screen(app->name);
    heading(after_downgrade ? "Also hide the update notice?" : "Hide the update notice?");
    ui_printf("When this game starts, the console offers update %u, because Nintendo's\n",
        app->list_available >> 16);
    ui_text("version list says it exists. VersionForge can edit that list so the");
    ui_text("console sees the installed version as the newest.");
    ui_printf("\n");
    ui_note("Only this game's entry changes. A copy of the original list is saved");
    ui_note("to your SD card first.");
    ui_warn("Connecting to Nintendo's servers may bring the notice back.");
    ui_warn("You can hide it again here when that happens.");
    if (!ui_confirm("Hide it", after_downgrade ? "Not now" : "Cancel")) return;

    ui_screen(app->name);
    heading("Hiding the update notice");
    ui_step_start(HIDE_STEP_LABEL);
    Result rc = version_list_hide_update(app->application_id, app->installed_version);
    ui_step_done(HIDE_STEP_LABEL, R_SUCCEEDED(rc));
    app_entry_refresh(app);

    ui_printf("\n");
    if (R_SUCCEEDED(rc)) {
        ui_success("Done! The console no longer knows about the newer update.");
        ui_note("If the notice still shows, restart your console.");
    } else if (rc == VERSION_LIST_RC_NOT_LISTED) {
        ui_text("This game isn't in the version list, so there's no notice to hide.");
    } else {
        ui_error("The version list couldn't be changed.");
        ui_text("The console gets a fresh list the next time it connects to Nintendo's servers.");
        ui_note("The list from before is saved in " VERSION_LIST_BACKUP_PATH ".");
        ui_error_code(rc);
    }
    ui_wait_ok();
}

static void print_blacklist_line(const BlacklistEntry *bl) {
    char text[80];
    if (!bl->readable) {
        ui_printf("Nintendo blacklist\t" COLOR_MUTED "couldn't be read" COLOR_RESET "\n");
    } else if (!bl->listed) {
        ui_printf("Nintendo blacklist\tnot listed\n");
    } else {
        blacklist_text(bl, text, sizeof(text));
        ui_printf("Nintendo blacklist\t" COLOR_YELLOW "%s" COLOR_RESET "\n", text);
    }
}

// One line however many there are, so the details screen fits the console's 11 rows.
static void print_versions(const char *label, const UpdateList *list, bool with_storage) {
    if (list->count == 0) {
        ui_printf("%s\tnone\n", label);
        return;
    }
    char ver[32];
    format_version(&list->entries[0], ver, sizeof(ver));
    if (list->count == 1) {
        if (with_storage)
            ui_printf("%s\t%s " COLOR_MUTED "(v%u, %s)" COLOR_RESET "\n", label, ver,
                list->entries[0].key.version, storage_name(list->entries[0].storage));
        else
            ui_printf("%s\t%s " COLOR_MUTED "(v%u)" COLOR_RESET "\n", label, ver, list->entries[0].key.version);
        return;
    }
    char all[128] = "";
    for (int i = 0; i < list->count; i++) {
        format_version(&list->entries[i], ver, sizeof(ver));
        size_t len = strlen(all);
        snprintf(all + len, sizeof(all) - len, "%s%s", i ? ", " : "", ver);
    }
    ui_printf("%s\t%s\n", label, all);
}

// Game cards need no ticket: their files aren't locked to an account.
static const char *ticket_word(u8 ticket, bool game_card) {
    return ticket == TICKET_PERSONALIZED ? "yes (account)"
         : ticket == TICKET_COMMON       ? "yes"
         : game_card                     ? "not needed (card)"
         : "none";
}

static void do_details(AppEntry *app) {
    ui_screen(app->name);
    ui_note("Reading game details...");
    ui_present();

    static UpdateList updates, backups;
    content_list_updates(app->application_id, &updates);
    content_list_backups(app->application_id, &backups);
    LaunchStatus ls;
    launch_status_get(app->application_id, &ls);
    TicketStatus tickets;
    Result tickets_rc = content_ticket_status(app->application_id, &tickets);

    // No heading: the console shows 11 rows, and these 11 lines fill them.
    ui_screen(app->name);
    ui_set_tabs(UI_TABS_LABEL);
    // The IDs files for this game carry in their tickets and names. DLC: the game's ID
    // + 0x1000 + its number, so they all start the same.
    ui_printf("Title IDs\tgame %016lX, update %016lX, DLC %013lXxxx\n", app->application_id,
        patch_id_for(app->application_id), (app->application_id + 0x1000) >> 12);
    ui_printf("Version\t%s\n", app->display_version[0] ? app->display_version : "unknown");

    print_versions(updates.count > 1 ? "Installed updates" : "Installed update", &updates, true);
    print_versions("Saved updates", &backups, false);

    // No blank line here: with the tickets line, these can take all 11 rows.
    if (R_SUCCEEDED(ls.check_rc))
        ui_printf("Start check\t" COLOR_GREEN "OK" COLOR_RESET "\n");
    else
        // Informational only: this fails on downgraded games too, even when they start fine.
        ui_printf("Start check\t" COLOR_MUTED "didn't pass (%04u-%04u)" COLOR_RESET "\n",
            2000 + R_MODULE(ls.check_rc), R_DESCRIPTION(ls.check_rc));

    if (R_FAILED(ls.launch_rc))
        ui_printf("Played with\t" COLOR_MUTED "unknown" COLOR_RESET "\n");
    else if (ls.launch_required == 0)
        ui_printf("Played with\tno update recorded\n");
    else
        ui_printf("Played with\tupdate %u " COLOR_MUTED "(v%u)" COLOR_RESET "\n",
            ls.launch_required >> 16, ls.launch_required);

    if (R_FAILED(ls.list_rc))
        ui_printf("Nintendo version list\tnot listed\n");
    else if (ls.list_required > 0)
        ui_printf("Nintendo version list\tnewest update %u, requires update %u\n",
            ls.list_latest >> 16, ls.list_required >> 16);
    else if (ls.list_latest > 0)
        ui_printf("Nintendo version list\tnewest update %u\n", ls.list_latest >> 16);
    else
        ui_printf("Nintendo version list\tno updates\n");

    print_blacklist_line(&app->blacklist);

    if (app->on_game_card)
        ui_printf("Game files\ton the game card\n");
    else if (app->content_found)
        ui_printf("Game files\tfound\n");
    else
        ui_printf("Game files\t" COLOR_YELLOW "not found" COLOR_RESET "\n");

    if (R_FAILED(tickets_rc))
        ui_printf("Tickets\t" COLOR_MUTED "couldn't be read (%04u-%04u)" COLOR_RESET "\n",
            2000 + R_MODULE(tickets_rc), R_DESCRIPTION(tickets_rc));
    else
        ui_printf("Tickets\tgame %s, update %s, %d DLC\n",
            ticket_word(tickets.game, app->on_game_card), ticket_word(tickets.update, false), tickets.dlc);

    // Only the title ID could be shown: say how to give the game a name.
    char id_text[17];
    snprintf(id_text, sizeof(id_text), "%016lX", app->application_id);
    if (!strcmp(app->name, id_text))
        ui_printf("Name\t" COLOR_YELLOW "unknown." COLOR_RESET " Add \"%s Name\" to VersionForge/known_games.txt\n", id_text);
    ui_set_tabs(NULL);

    ui_footer(BTN_B " Back", NULL);
    ui_present();
    while (appletMainLoop()) {
        padUpdate(&g_pad);
        if (padGetButtonsDown(&g_pad) & (HidNpadButton_A | HidNpadButton_B)) break;
        svcSleepThread(16000000);
    }
}

// ---------------------------------------------------------------------------
// Game screen
// ---------------------------------------------------------------------------

static void append_count(char *out, size_t size, int n, const char *one, const char *many) {
    if (n <= 0) return;
    size_t len = strlen(out);
    snprintf(out + len, size - len, "%s%d %s", len ? ", " : "", n, n == 1 ? one : many);
}

// Always two lines, so all nine actions fit below it in the console's 11 rows.
// NS's own launch check isn't used here: it keeps failing on downgraded games that start fine
// once the launch version is reset. The real blockers each have their own status.
static void game_info(void *ctx) {
    AppEntry *a = ctx;
    const char *status =
          a->has_update           ? "Update installed"
        : !a->content_found       ? COLOR_YELLOW "Not installed, or its game card isn't inserted"
        : app_needs_launch_fix(a) ? COLOR_YELLOW "Asks for an update before it starts"
        : app_blacklisted(a)      ? COLOR_YELLOW "Blocked from starting"
        : a->backup_count > 0     ? COLOR_GREEN "Downgraded, ready to play"
        : a->on_game_card         ? "Original version, on the game card"
        : "Original version";

    char files[160] = "";
    if (a->backup_count > 0)
        snprintf(files, sizeof(files), "saved update%s %s", a->backup_count == 1 ? "" : "s", a->saved_versions);
    append_count(files, sizeof(files), a->update_file_count, "update file", "update files");
    append_count(files, sizeof(files), a->dlc_file_count, "DLC file", "DLC files");
    append_count(files, sizeof(files), a->game_file_count, "game file", "game files");

    char blacklist[112] = "";
    if (a->blacklist.listed) {
        char text[80];
        blacklist_text(&a->blacklist, text, sizeof(text));
        snprintf(blacklist, sizeof(blacklist), "   " COLOR_YELLOW "Blacklist: %s", text);
    }

    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("Version\t%s   %s%s" COLOR_RESET "\n", a->display_version[0] ? a->display_version : "unknown",
        status, blacklist);
    ui_printf("On your SD card\t%s\n", files[0] ? files : COLOR_MUTED "nothing for this game" COLOR_RESET);
    ui_set_tabs(NULL);
}

enum {
    ACT_DOWNGRADE, ACT_RESTORE, ACT_INSTALL, ACT_SAVE_UPDATE, ACT_INSTALL_DLC, ACT_SAVE_DLC,
    ACT_INSTALL_GAME, ACT_FIX, ACT_HIDE_NOTICE, ACT_DETAILS, ACT_COUNT
};

static const char *const action_names[ACT_COUNT] = {
    "Downgrade / remove update",
    "Restore saved update",
    "Install update from SD card",
    "Save update to SD card (.nsp)",
    "Install DLC from SD card",
    "Save DLC to SD card",
    "Install this game from SD card",
    "Let this version start",
    "Hide the update notice",
    "Details",
};

// Every action is always listed. The ones that can't run right now are greyed out, and
// picking one explains why and what to do.
static void show_game(AppEntry *app) {
    static char labels[ACT_COUNT][160];
    int sel = 0;

    while (appletMainLoop()) {
        bool ready[ACT_COUNT] = {
            [ACT_DOWNGRADE]    = app->has_update,
            [ACT_RESTORE]      = app->backup_count > 0 && !app->has_update && app->content_found,
            [ACT_INSTALL]      = app->update_file_count > 0 && app->content_found,
            [ACT_SAVE_UPDATE]  = app->has_update,
            [ACT_INSTALL_DLC]  = app->dlc_file_count > 0 && app->content_found,
            [ACT_SAVE_DLC]     = app->dlc_installed > 0,
            [ACT_INSTALL_GAME] = app->game_file_count > 0 && !app->base_installed,
            [ACT_FIX]          = app_needs_launch_fix(app),
            [ACT_HIDE_NOTICE]  = app_update_offered(app),
            [ACT_DETAILS]      = true,
        };
        const char *items[ACT_COUNT];
        for (int i = 0; i < ACT_COUNT; i++) {
            snprintf(labels[i], sizeof(labels[i]), "%s%s", ready[i] ? "" : COLOR_MUTED, action_names[i]);
            items[i] = labels[i];
        }
        // Every saved version, on the full-width row (the info line above can run out of room).
        if (app->saved_versions[0])
            snprintf(labels[ACT_RESTORE], sizeof(labels[ACT_RESTORE]), "%s%s " COLOR_MUTED "(%s)",
                ready[ACT_RESTORE] ? "" : COLOR_MUTED, action_names[ACT_RESTORE], app->saved_versions);

        Menu m = {
            .title = app->name, .items = items, .count = ACT_COUNT, .sel = sel,
            .info = game_info, .ctx = app,
            .hints = BTN_A " Select      " BTN_B " Back",
        };
        if (menu_run(&m) != HidNpadButton_A) return;
        sel = m.sel;

        switch (m.sel) {
            case ACT_DOWNGRADE: do_downgrade(app); break;
            case ACT_RESTORE: do_restore(app); break;
            case ACT_INSTALL: do_install(app, UPDATE_KIND_UPDATE); break;
            case ACT_SAVE_UPDATE: do_save_update_nsp(app); break;
            case ACT_INSTALL_DLC: do_install(app, UPDATE_KIND_DLC); break;
            case ACT_SAVE_DLC: do_save_dlc(app); break;
            case ACT_INSTALL_GAME: do_install(app, UPDATE_KIND_GAME); break;
            case ACT_FIX: do_launch_fix(app); break;
            case ACT_HIDE_NOTICE: do_hide_notice(app, false); break;
            case ACT_DETAILS: do_details(app); break;
        }
    }
}

// ---------------------------------------------------------------------------
// On your SD card: everything VersionForge keeps there, what it takes up, and deleting it
// ---------------------------------------------------------------------------

typedef enum { SD_BACKUP, SD_FILE, SD_SKIPPED } SdKind;

typedef struct {
    SdKind kind;
    AppEntry *app;              // the game it belongs to, when it's on the game list
    const char *game;           // the game's name, or the file name without a game
    const UpdateSource *src;    // SD_FILE
    const SkippedFile *skip;    // SD_SKIPPED
    UpdateEntry backup;         // SD_BACKUP
    u64 size;
    bool installed;             // the console has it, so this copy isn't needed to install it
    bool update_file;           // an update copied from a PC (its version is often unknown)
    char what[40];
    char status[40];
} SdItem;

#define MAX_SD_ITEMS 512
#define SD_TITLE "On your SD card"
static SdItem g_sd[MAX_SD_ITEMS];
static int g_sd_count;
static bool g_sd_by_game;
static char g_sd_message[192];
static const int TABS_SD[] = { 500, 790, 930, 0 };

static AppEntry *app_for_title(u64 title_id) {
    if (!title_id) return NULL;
    for (int i = 0; i < g_apps.count; i++) {
        AppEntry *a = &g_apps.entries[i];
        u64 id = a->application_id;
        if (title_id == id || title_id == patch_id_for(id) || dlc_belongs_to(title_id, id)) return a;
    }
    return NULL;
}

// What the console has of the game: "Game on 1.2.0", or "Not installed".
static void game_state(const AppEntry *a, char *out, size_t size) {
    if (!a || !a->content_found) snprintf(out, size, "Not installed");
    else snprintf(out, size, "Game on %s", a->display_version[0] ? a->display_version : "?");
}

// The version in a file name like "Game [0100...800][v393216].nsp", or -1 when it has none.
static s64 version_in_label(const char *label) {
    const char *p = strstr(label, "[v");
    if (!p || !isdigit((unsigned char)p[2])) return -1;
    return strtoll(p + 2, NULL, 10);
}

static SdItem *sd_add(SdKind kind, AppEntry *app, const char *label) {
    if (g_sd_count >= MAX_SD_ITEMS) return NULL;
    SdItem *it = &g_sd[g_sd_count++];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    it->app = app;
    it->game = app && has_name(app) ? app->name : label;
    return it;
}

static int sd_compare(const void *a, const void *b) {
    const SdItem *x = a, *y = b;
    if (g_sd_by_game) {
        int c = strcasecmp(x->game, y->game);
        return c ? c : strcmp(x->what, y->what);
    }
    return x->size < y->size ? 1 : x->size > y->size ? -1 : 0;
}

static void sd_collect(void) {
    g_sd_count = 0;

    static UpdateList list;
    for (int i = 0; i < g_apps.count; i++) {
        AppEntry *a = &g_apps.entries[i];
        if (a->backup_count == 0) continue;
        content_list_backups(a->application_id, &list);
        for (int j = 0; j < list.count; j++) {
            SdItem *it = sd_add(SD_BACKUP, a, a->name);
            if (!it) break;
            it->backup = list.entries[j];
            it->size = content_backup_size(a->application_id, it->backup.key.version);
            char ver[32];
            format_version(&it->backup, ver, sizeof(ver));
            snprintf(it->what, sizeof(it->what), "Saved update %.24s", ver);
            it->installed = a->has_update && a->installed_version == it->backup.key.version;
            if (it->installed) snprintf(it->status, sizeof(it->status), "Installed");
            else game_state(a, it->status, sizeof(it->status));
        }
    }

    const UpdateSource *srcs[MAX_UPDATE_SOURCES];
    int n = update_files_all(srcs, MAX_UPDATE_SOURCES);
    for (int i = 0; i < n; i++) {
        const UpdateSource *s = srcs[i];
        u64 id = s->title_id;
        AppEntry *a = app_for_title(id);
        SdItem *it = sd_add(SD_FILE, a, s->label);
        if (!it) break;
        it->src = s;
        it->size = update_source_size(s);
        if (!id) {
            snprintf(it->what, sizeof(it->what), "File, no title ID");
            snprintf(it->status, sizeof(it->status), "?");
        } else if ((id & 0x1FFF) == 0) {
            snprintf(it->what, sizeof(it->what), "Game file");
            it->installed = a && a->base_installed;
            snprintf(it->status, sizeof(it->status), it->installed ? "Installed" : "Not installed");
        } else if ((id & 0xFFF) == 0x800) {
            snprintf(it->what, sizeof(it->what), "Update file");
            it->update_file = true;
            s64 ver = version_in_label(s->label);
            it->installed = a && a->has_update && ver >= 0 && (u64)ver <= a->installed_version;
            if (it->installed) snprintf(it->status, sizeof(it->status), "Installed");
            else game_state(a, it->status, sizeof(it->status));
        } else {
            snprintf(it->what, sizeof(it->what), "DLC file %03lX", id & 0xFFF);
            if (a) {
                static UpdateList dlc;
                content_list_dlc(a->application_id, &dlc);
                for (int j = 0; j < dlc.count; j++)
                    if (dlc.entries[j].key.id == id) it->installed = true;
            }
            snprintf(it->status, sizeof(it->status), it->installed ? "Installed" : "Not installed");
        }
    }

    const SkippedFile *skipped[32];
    n = update_files_skipped(0, skipped, 32);
    for (int i = 0; i < n; i++) {
        SdItem *it = sd_add(SD_SKIPPED, app_for_title(skipped[i]->title_id), skipped[i]->label);
        if (!it) break;
        it->skip = skipped[i];
        it->size = update_skipped_size(skipped[i]);
        snprintf(it->what, sizeof(it->what), "File it can't use");
        snprintf(it->status, sizeof(it->status), "Can't install");
    }

    qsort(g_sd, g_sd_count, sizeof(SdItem), sd_compare);
}

static void sd_header(void *ctx) {
    (void)ctx;
    if (g_sd_count == 0) {
        ui_text("VersionForge has nothing on your SD card right now.");
        ui_printf("\n");
        ui_text("Updates are saved to " BACKUP_BASE_PATH "/ when you downgrade a game.");
        ui_text("Files you copy from a PC go in " APP_DATA_PATH "/updates/, dlc/ or games/.");
        return;
    }
    if (g_sd_message[0]) {
        ui_printf("%s\n", g_sd_message);
    } else {
        u64 total = 0;
        for (int i = 0; i < g_sd_count; i++) total += g_sd[i].size;
        char size[32];
        ui_format_size(total, size, sizeof(size));
        ui_printf("%d item%s, %s in all. " COLOR_MUTED "%s" COLOR_RESET "\n", g_sd_count,
            g_sd_count == 1 ? "" : "s", size, g_sd_by_game ? "Sorted by game." : "Biggest first.");
    }
    ui_set_tabs(TABS_SD);
    ui_printf(COLOR_MUTED "Game\tWhat\tSize\tStatus" COLOR_RESET "\n");
    ui_set_tabs(NULL);
}

// Asks first, then deletes one item. True when something was deleted.
static bool sd_delete(SdItem *it) {
    char size[32], path[512];
    ui_format_size(it->size, size, sizeof(size));
    if (it->kind == SD_BACKUP)
        content_backup_path(it->app->application_id, it->backup.key.version, path, sizeof(path));
    else
        snprintf(path, sizeof(path), "%s", it->kind == SD_FILE ? it->src->path : it->skip->path);
    const char *where = !strncmp(path, "sdmc:", 5) ? path + 5 : path;   // as a PC shows it

    ui_screen(SD_TITLE);
    heading("Delete this from your SD card?");
    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("Game\t%s\n", it->game);
    ui_printf("What\t%s\n", it->what);
    ui_printf("Size\t%s\n", size);
    ui_printf("Where\t%s\n", where);
    ui_set_tabs(NULL);
    ui_printf("\n");
    if (it->kind == SD_SKIPPED) {
        ui_printf("%s\n", it->skip->why);
    } else if (it->kind == SD_BACKUP && it->installed) {
        ui_note("This update is installed, so this is a spare copy. Downgrading saves it again.");
    } else if (it->kind == SD_BACKUP) {
        ui_warn("This is the only saved copy of this update.");
        ui_text("Without it, \"Restore saved update\" can't put this version back.");
    } else if (it->installed) {
        ui_note("It's installed on the console, so this copy isn't needed to install it.");
    } else if (it->update_file && it->app && it->app->has_update) {
        ui_printf("The game has update %s installed. If this file is that update or an\n",
            it->app->display_version[0] ? it->app->display_version : "?");
        ui_text("older one, it isn't needed.");
    } else {
        ui_warn("It isn't installed on the console.");
        ui_text("To install it later, you'd have to copy it from your PC again.");
    }
    if (!ui_confirm("Delete", "Cancel")) return false;

    snprintf(g_sd_message, sizeof(g_sd_message), COLOR_GREEN "Deleted: %.80s, %s." COLOR_RESET, it->game, it->what);
    bool ok = it->kind == SD_BACKUP ? R_SUCCEEDED(content_delete_backup(it->app->application_id, it->backup.key.version))
            : it->kind == SD_FILE   ? update_source_delete(it->src)
                                    : update_skipped_delete(it->skip);
    update_files_scan();
    if (it->app) app_entry_refresh(it->app);
    if (!ok) {
        g_sd_message[0] = '\0';
        explain(SD_TITLE, "Not all of it could be deleted",
            "Delete the rest on a PC: put the SD card in your PC (or connect the\n"
            "console over USB) and delete:\n%s\n\n"
            "If it still can't be deleted, restart the console and try again.", where);
    }
    return true;
}

static void show_sd_card(void) {
    static const char *items[MAX_SD_ITEMS];
    static char labels[MAX_SD_ITEMS][256];
    int sel = 0;
    g_sd_message[0] = '\0';

    ui_screen(SD_TITLE);
    ui_note("Reading your SD card...");
    ui_present();
    sd_collect();

    while (appletMainLoop()) {
        for (int i = 0; i < g_sd_count; i++) {
            const SdItem *it = &g_sd[i];
            char size[32];
            ui_format_size(it->size, size, sizeof(size));
            snprintf(labels[i], sizeof(labels[i]), "%.120s\t%s\t%s\t%s%s", it->game, it->what, size,
                it->installed ? COLOR_GREEN : COLOR_MUTED, it->status);
            items[i] = labels[i];
        }
        Menu m = {
            .title = SD_TITLE, .items = items, .count = g_sd_count, .sel = sel,
            .tabs = TABS_SD, .info = sd_header,
            .hints = g_sd_count ? BTN_A " Delete      " BTN_Y " Sort by game / size      " BTN_B " Back" : BTN_B " Back",
            .buttons = HidNpadButton_Y,
        };
        u64 btn = menu_run(&m);
        sel = m.sel;
        g_sd_message[0] = '\0';

        if (btn == HidNpadButton_Y) {
            g_sd_by_game = !g_sd_by_game;
            qsort(g_sd, g_sd_count, sizeof(SdItem), sd_compare);
            sel = 0;
        } else if (btn == HidNpadButton_A) {
            if (g_sd_count > 0 && sd_delete(&g_sd[sel])) {
                ui_screen(SD_TITLE);
                ui_note("Reading your SD card...");
                ui_present();
                sd_collect();
            }
        } else {
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Home screen
// ---------------------------------------------------------------------------

static const char *list_status(const AppEntry *a) {
    if (a->has_update) return COLOR_MUTED "Update installed";
    if (!a->content_found) return COLOR_MUTED "Not installed";
    if (app_needs_launch_fix(a)) return COLOR_YELLOW "Asks for update";
    if (app_blacklisted(a)) return COLOR_YELLOW "Blacklisted";
    if (a->backup_count > 0) return COLOR_GREEN "Downgraded";
    return COLOR_MUTED "Original";
}

// Which games the list shows; L and R switch between them.
typedef enum {
    FILTER_ALL, FILTER_UPDATE, FILTER_DOWNGRADED, FILTER_WONT_START, FILTER_SD, FILTER_GONE, FILTER_COUNT,
} Filter;

static const char *const filter_names[FILTER_COUNT] = {
    "All games", "Update installed", "Downgraded", "Won't start", "Files on SD card", "Not installed",
};
static int g_filter = FILTER_ALL;

static bool filter_match(const AppEntry *a, int filter) {
    switch (filter) {
        case FILTER_UPDATE:     return a->has_update;
        case FILTER_DOWNGRADED: return !a->has_update && a->content_found && a->backup_count > 0;
        case FILTER_WONT_START: return a->content_found && (app_needs_launch_fix(a) || app_blacklisted(a));
        case FILTER_SD:         return a->backup_count > 0 || a->update_file_count > 0 ||
                                       a->dlc_file_count > 0 || a->game_file_count > 0;
        case FILTER_GONE:       return !a->content_found;
        default:                return true;
    }
}

static void list_header(void *ctx) {
    int shown = *(const int *)ctx;
    if (g_apps.count == 0) {
        ui_text("No games are installed.");
        ui_text("To install one, copy its .nsp file or unzipped folder to");
        ui_text(GAME_FILES_PATH "/ on your SD card, open VersionForge again and press X.");
        return;
    }
    if (shown == 0) {
        ui_printf("No games are in \"%s\". Press L or R to show other games.\n", filter_names[g_filter]);
        return;
    }
    ui_set_tabs(UI_TABS_GAMES);
    ui_printf(COLOR_MUTED "Game\tVersion\tStatus" COLOR_RESET "\n");
    ui_set_tabs(NULL);
}

// The game opened last, so VersionForge starts on it next time. 0 if none.
static u64 last_game_load(void) {
    FILE *f = fopen(LAST_GAME_PATH, "r");
    if (!f) return 0;
    u64 id = 0;
    if (fscanf(f, "%lx", &id) != 1) id = 0;
    fclose(f);
    return id;
}

static void last_game_save(u64 id) {
    FILE *f = fopen(LAST_GAME_PATH, "w");
    if (!f) return;
    fprintf(f, "%016lX\n", id);
    fclose(f);
}

// Status text without its colour code.
static const char *plain(const char *s) {
    while (*s == '\033') {
        const char *m = strchr(s, 'm');
        if (!m) break;
        s = m + 1;
    }
    return s;
}

// Every game with its version, title IDs and what's saved, for reading on a PC.
// Written when VersionForge starts and when it closes.
static void write_report(void) {
    FILE *f = fopen(REPORT_PATH, "w");
    if (!f) return;
    fprintf(f, "VersionForge %s: %d games\n", APP_VERSION, g_apps.count);
    for (int i = 0; i < g_apps.count; i++) {
        const AppEntry *a = &g_apps.entries[i];
        u64 id = a->application_id;
        fprintf(f, "\n%s\n", a->name);
        fprintf(f, "  Version:        %s (%s)\n", a->display_version[0] ? a->display_version : "unknown",
            plain(list_status(a)));
        fprintf(f, "  Title IDs:      game %016lX, update %016lX, DLC %013lXxxx\n", id, patch_id_for(id),
            (id + 0x1000) >> 12);
        if (a->dlc_installed) fprintf(f, "  DLC installed:  %d\n", a->dlc_installed);
        if (a->saved_versions[0]) fprintf(f, "  Saved updates:  %s\n", a->saved_versions);
        if (a->update_file_count || a->dlc_file_count || a->game_file_count)
            fprintf(f, "  Files from PC:  %d update, %d DLC, %d game\n",
                a->update_file_count, a->dlc_file_count, a->game_file_count);
    }
    fclose(f);
}

static void show_about(void) {
    ui_screen("About");
    heading("VersionForge v" APP_VERSION);
    ui_text("Downgrade Switch and Switch 2 games to 1.0.0 and restore their updates later.");
    ui_text("Made by Amalox for kaiHEN. Released under the MIT license.");
    ui_printf("\n");
    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("Saved updates\t" COLOR_MUTED BACKUP_BASE_PATH "/" COLOR_RESET "\n");
    ui_printf("Files from a PC\t" COLOR_MUTED APP_DATA_PATH "/updates/, dlc/, games/" COLOR_RESET "\n");
    ui_printf("List of games\t" COLOR_MUTED REPORT_PATH COLOR_RESET "\n");
    ui_set_tabs(NULL);
    ui_printf("\n");
    ui_note("Credits: stb_truetype by Sean Barrett (public domain), launch version reset");
    ui_note("from reset-launch-version by cainan-c (MIT), ounce-devkit and libnx.");
    ui_wait_ok();
}

static void show_home(void) {
    static const char *items[MAX_APPS];
    static char labels[MAX_APPS][640];
    static int row_app[MAX_APPS];   // list row -> g_apps entry
    // The selection follows the game, so it stays put when the list is re-sorted or filtered.
    u64 keep = last_game_load();

    while (appletMainLoop()) {
        int shown = 0, sel = 0;
        for (int i = 0; i < g_apps.count; i++) {
            const AppEntry *a = &g_apps.entries[i];
            if (!filter_match(a, g_filter)) continue;
            if (a->application_id == keep) sel = shown;
            snprintf(labels[shown], sizeof(labels[shown]), "%s\t%s\t%s",
                a->name, a->display_version[0] ? a->display_version : "?", list_status(a));
            items[shown] = labels[shown];
            row_app[shown++] = i;
        }
        char title[64];
        if (g_filter == FILTER_ALL) snprintf(title, sizeof(title), "Your games");
        else snprintf(title, sizeof(title), "Your games: %s (%d)", filter_names[g_filter], shown);

        Menu m = {
            .title = title, .items = items, .count = shown, .sel = sel,
            .tabs = UI_TABS_GAMES, .info = list_header, .ctx = &shown,
            .hints = BTN_A " Open   " BTN_X " Install game   " BTN_MINUS " SD card   " BTN_L BTN_R " Filter   "
                     BTN_Y " About   " BTN_PLUS " Exit",
            .buttons = HidNpadButton_Plus | HidNpadButton_X | HidNpadButton_Y | HidNpadButton_Minus |
                       HidNpadButton_L | HidNpadButton_R,
        };
        u64 btn = menu_run(&m);
        AppEntry *picked = shown > 0 ? &g_apps.entries[row_app[m.sel]] : NULL;
        if (picked) keep = picked->application_id;

        if (btn == HidNpadButton_A) {
            if (picked) {
                last_game_save(keep);
                show_game(picked);
            }
        } else if (btn == HidNpadButton_X) {
            // A new game re-reads and re-sorts the list: show it, selected.
            u64 added = do_install(NULL, UPDATE_KIND_GAME);
            if (added) {
                keep = added;
                g_filter = FILTER_ALL;
            }
        } else if (btn == HidNpadButton_Minus) {
            show_sd_card();
        } else if (btn & (HidNpadButton_L | HidNpadButton_R)) {
            g_filter = (g_filter + ((btn & HidNpadButton_R) ? 1 : FILTER_COUNT - 1)) % FILTER_COUNT;
        } else if (btn == HidNpadButton_Y) {
            show_about();
        } else {
            if (keep) last_game_save(keep);
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Startup
// ---------------------------------------------------------------------------

// Only used when the font or framebuffer can't start, so the error is still readable.
static void fatal_console(Result rc) {
    consoleInit(NULL);
    printf("VersionForge v" APP_VERSION "\n\nThe screen couldn't be set up.\nError code: %04u-%04u\n\n"
        "Press any button to exit.\n", 2000 + R_MODULE(rc), R_DESCRIPTION(rc));
    consoleUpdate(NULL);
    while (appletMainLoop()) {
        padUpdate(&g_pad);
        if (padGetButtonsDown(&g_pad)) break;
        svcSleepThread(16000000);
    }
    consoleExit(NULL);
}

static void startup_error(const char *msg, Result rc) {
    ui_screen(NULL);
    ui_error(msg);
    ui_text("Make sure VersionForge was started through kaiHEN.");
    ui_error_code(rc);
    ui_wait_ok();
}

int main(int argc, char *argv[]) {
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);

    Result rc = ui_init();
    if (R_FAILED(rc)) {
        fatal_console(rc);
        return 1;
    }

    ui_screen(NULL);
    ui_note("Loading your games...");
    ui_present();

    rc = app_list_init();
    if (R_FAILED(rc)) {
        startup_error("VersionForge couldn't read your games.", rc);
        ui_exit();
        return 1;
    }

    rc = content_init();
    if (R_FAILED(rc)) {
        startup_error("VersionForge couldn't access game storage.", rc);
        app_list_exit();
        ui_exit();
        return 1;
    }

    content_migrate_backups();
    update_files_scan();
    rc = app_list_get(&g_apps);
    if (R_FAILED(rc)) {
        ui_screen(NULL);
        ui_error("VersionForge couldn't list your games.");
        ui_error_code(rc);
        ui_wait_ok();
    } else {
        write_report();
        // Shown even with no games, so one can be installed with X.
        show_home();
        write_report();
    }

    content_exit();
    app_list_exit();
    ui_exit();
    return 0;
}
