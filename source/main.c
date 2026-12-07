#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static AppList g_apps;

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

static void explain_blacklist(const BlacklistEntry *bl);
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
    ui_text("You can put the update back any time with \"Restore update\".");
    ui_printf("\n");
    ui_warn("Save data from a newer version may not work on 1.0.0.");
    ui_warn("Back up your saves first, for example with JKSV.");
    if (blacklisted)
        ui_warn("Clear its blacklist entry with a blacklist tool, or 1.0.0 won't start.");

    if (size_known && free_known && free_space < size + 16 * 1024 * 1024) {
        ui_printf("\n");
        ui_error("There isn't enough free space on your SD card.");
        ui_printf("It needs %s, but only %s is free.\n", size_text, free_text);
        ui_wait_ok();
        return;
    }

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
    ui_wait_ok();

    // Asked on its own screen: the result above already fills most of the console's 11 rows.
    // Not for blacklisted games, which won't start until the blacklist entry is cleared anyway.
    if (app_update_offered(app) && !app_blacklisted(app))
        do_hide_notice(app, true);
}

static void do_restore(AppEntry *app) {
    if (refuse_host_game(app)) return;

    static UpdateList backups;
    content_list_backups(app->application_id, &backups);
    if (backups.count == 0) {
        ui_screen(app->name);
        ui_error("There are no saved updates for this game on your SD card.");
        ui_wait_ok();
        return;
    }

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
    }
    ui_wait_ok();
}

static void do_install(AppEntry *app) {
    if (refuse_host_game(app)) return;

    const UpdateSource *sources[MAX_UPDATE_SOURCES];
    int count = update_files_for(app->application_id, sources, MAX_UPDATE_SOURCES);
    if (count == 0) return;

    int idx = 0;
    if (count > 1) {
        const char *items[MAX_UPDATE_SOURCES];
        for (int i = 0; i < count; i++) items[i] = sources[i]->label;
        Menu m = {
            .title = app->name, .items = items, .count = count,
            .info = text_info, .ctx = (void *)"Which update should be installed?",
            .hints = BTN_A " Select      " BTN_B " Cancel",
        };
        if (menu_run(&m) != HidNpadButton_A) return;
        idx = m.sel;
    }
    const UpdateSource *src = sources[idx];

    ui_screen(app->name);
    heading("Install this update?");
    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("%s\t%s\n", src->is_nsp ? "File" : "Folder", src->label);
    ui_set_tabs(NULL);
    ui_printf("\n");
    ui_text("The update is installed from your SD card, like a normal update.");
    ui_text("The copy on your SD card is kept. You can delete it afterwards.");
    if (!ui_confirm("Install", "Cancel")) return;

    ui_screen(app->name);
    heading("Installing the update");
    ui_footer(COLOR_MUTED "Please don't close VersionForge or turn off the console.", NULL);

    static InstallResult res;
    ui_step_start(INSTALL_STEP_LABEL);
    Result rc = content_install_update(app->application_id, src, &res);
    ui_step_done(INSTALL_STEP_LABEL, R_SUCCEEDED(rc));
    app_entry_refresh(app);

    ui_printf("\n");
    if (rc == CONTENT_RC_NO_SPACE) {
        ui_error("There isn't enough free space to install the update.");
        ui_printf("Free up space in %s and try again.\n", storage_name(res.entry.storage));
    } else if (rc == CONTENT_RC_WRONG_GAME) {
        ui_error("This isn't an update for this game, so nothing was installed.");
    } else if (rc == CONTENT_RC_MISSING_FILE) {
        ui_error("A file of the update is missing:");
        ui_printf("%s\n", res.missing);
        ui_text("Copy the update's whole folder or .nsp file again. .nsz files don't work.");
    } else if (res.ticket_failed) {
        ui_error("The console didn't accept the update's ticket (.tik file).");
        ui_text("Nothing was installed.");
        ui_error_code(rc);
    } else if (R_FAILED(rc)) {
        ui_error("The update couldn't be installed.");
        ui_error_code(rc);
    } else {
        char ver[32];
        format_version(&res.entry, ver, sizeof(ver));
        ui_printf(COLOR_GREEN "Done! The game is on version %s now." COLOR_RESET "\n", ver);
        if (res.ticket_unchecked) {
            ui_warn("VersionForge couldn't check the update's ticket.");
            ui_text("If the game shows an error when it starts, downgrade it here again.");
        }
    }
    ui_wait_ok();
}

static void do_launch_fix(AppEntry *app) {
    ui_screen(app->name);
    heading("Let this version start");
    ui_text("This game was played with a newer update on this console, so the");
    ui_text("console now asks for that update before the game can start.");
    ui_printf("\n");
    ui_text("VersionForge can clear that, so the installed version starts normally.");
    ui_note("Playing with the newer update again brings the prompt back.");
    if (!ui_confirm("Allow it", "Cancel")) return;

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

// Two lines: the console shows only 11 rows of text, so the game screen has little room.
static void explain_blacklist(const BlacklistEntry *bl) {
    if (bl->required_version > 0)
        ui_printf("Nintendo's blacklist blocks this game below update %ld, and VersionForge\n",
            bl->required_version >> 16);
    else
        ui_text("Nintendo's blacklist blocks this game, and VersionForge");
    ui_text("can't change that. Clear the entry with a blacklist tool so 1.0.0 starts.");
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

    // No heading: the console shows 11 rows, and these 11 lines fill them.
    ui_screen(app->name);
    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("Title ID\t%016lX\n", app->application_id);
    ui_printf("Version\t%s\n", app->display_version[0] ? app->display_version : "unknown");

    if (updates.count == 0) {
        ui_printf("Installed update\tnone\n");
    } else {
        for (int i = 0; i < updates.count; i++) {
            char ver[32];
            format_version(&updates.entries[i], ver, sizeof(ver));
            ui_printf("%s\t%s " COLOR_MUTED "(v%u, %s)" COLOR_RESET "\n", i ? "" : "Installed update",
                ver, updates.entries[i].key.version, storage_name(updates.entries[i].storage));
        }
    }

    if (backups.count == 0) {
        ui_printf("Saved updates\tnone\n");
    } else {
        for (int i = 0; i < backups.count; i++) {
            char ver[32];
            format_version(&backups.entries[i], ver, sizeof(ver));
            ui_printf("%s\t%s " COLOR_MUTED "(v%u)" COLOR_RESET "\n", i ? "" : "Saved updates",
                ver, backups.entries[i].key.version);
        }
    }

    ui_printf("\n");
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

    if (!app->name_found) {
        Result rc = app->lookup_rc[LOOKUP_NS_STORAGE];
        ui_printf("Name lookup\t" COLOR_MUTED "failed (%04u-%04u)" COLOR_RESET "\n",
            2000 + R_MODULE(rc), R_DESCRIPTION(rc));
    }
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

// NS's own launch check isn't used here: it keeps failing on downgraded games that start fine
// once the launch version is reset. The real blockers each have their own status below.
static void game_info(void *ctx) {
    AppEntry *a = ctx;

    // Blacklisted at 1.0.0 matters before a downgrade too, not only once it's done.
    bool blacklisted_original = blacklist_blocks(&a->blacklist, 0);

    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("Version\t%s\n", a->display_version[0] ? a->display_version : "unknown");

    if (a->has_update)
        ui_printf("Status\tUpdate installed\n");
    else if (!a->content_found)
        ui_printf("Status\t" COLOR_YELLOW "Game files not found" COLOR_RESET "\n");
    else if (app_needs_launch_fix(a))
        ui_printf("Status\t" COLOR_YELLOW "Asks for an update before it starts" COLOR_RESET "\n");
    else if (app_blacklisted(a))
        ui_printf("Status\t" COLOR_YELLOW "Blocked by Nintendo's blacklist" COLOR_RESET "\n");
    else if (a->backup_count > 0)
        ui_printf("Status\t" COLOR_GREEN "Downgraded, ready to play" COLOR_RESET "\n");
    else
        ui_printf("Status\tOriginal version\n");

    if (a->blacklist.listed) {
        char text[80];
        blacklist_text(&a->blacklist, text, sizeof(text));
        ui_printf("Nintendo blacklist\t" COLOR_YELLOW "%s" COLOR_RESET "\n", text);
    }
    if (a->backup_count > 0)
        ui_printf("Saved updates\t%d on your SD card\n", a->backup_count);
    if (a->update_file_count > 0 && !a->has_update)
        ui_printf("Update files\t%d from your PC\n", a->update_file_count);
    ui_set_tabs(NULL);
    ui_printf("\n");

    if (!a->content_found) {
        ui_text("VersionForge can't find this game in system memory, on the SD card or");
        ui_text("on a game card, so there's nothing it can change.");
        ui_note("Game card? Insert it and open VersionForge again.");
        ui_note("Archived? Download the game again first.");
        ui_printf("\n");
    } else if (blacklisted_original) {
        explain_blacklist(&a->blacklist);
        ui_printf("\n");
    } else if (!a->has_update && a->backup_count == 0 && a->update_file_count == 0) {
        ui_note("No update is installed, so there's nothing to downgrade.");
        ui_note("To install an update from your PC, copy its .nsp file or unzipped");
        ui_note("folder to " UPDATE_FILES_PATH "/ and open VersionForge again.");
        ui_printf("\n");
    }
}

enum { ACT_DOWNGRADE, ACT_RESTORE, ACT_INSTALL, ACT_FIX, ACT_HIDE_NOTICE, ACT_DETAILS };

static void show_game(AppEntry *app) {
    int sel = 0;

    while (appletMainLoop()) {
        const char *items[6];
        int actions[6];
        int count = 0;
        static char restore_label[64];

        if (app->has_update) {
            items[count] = "Downgrade to 1.0.0";
            actions[count++] = ACT_DOWNGRADE;
        } else if (app->backup_count > 0) {
            static UpdateList backups;
            content_list_backups(app->application_id, &backups);
            char ver[32] = "";
            if (backups.count == 1) format_version(&backups.entries[0], ver, sizeof(ver));
            if (ver[0]) snprintf(restore_label, sizeof(restore_label), "Restore update %s", ver);
            else snprintf(restore_label, sizeof(restore_label), "Restore an update");
            items[count] = restore_label;
            actions[count++] = ACT_RESTORE;
        }
        if (!app->has_update && app->update_file_count > 0) {
            items[count] = "Install update from SD card";
            actions[count++] = ACT_INSTALL;
        }
        if (app_needs_launch_fix(app)) {
            items[count] = "Let this version start";
            actions[count++] = ACT_FIX;
        }
        if (app_update_offered(app) && !app->has_update) {
            items[count] = "Hide the update notice";
            actions[count++] = ACT_HIDE_NOTICE;
        }
        items[count] = "Details";
        actions[count++] = ACT_DETAILS;

        Menu m = {
            .title = app->name, .items = items, .count = count, .sel = sel,
            .info = game_info, .ctx = app,
            .hints = BTN_A " Select      " BTN_B " Back",
        };
        if (menu_run(&m) != HidNpadButton_A) return;
        sel = m.sel;

        switch (actions[m.sel]) {
            case ACT_DOWNGRADE: do_downgrade(app); sel = 0; break;
            case ACT_RESTORE: do_restore(app); sel = 0; break;
            case ACT_INSTALL: do_install(app); sel = 0; break;
            case ACT_FIX: do_launch_fix(app); sel = 0; break;
            case ACT_HIDE_NOTICE: do_hide_notice(app, false); sel = 0; break;
            case ACT_DETAILS: do_details(app); break;
        }
    }
}

// ---------------------------------------------------------------------------
// Home screen
// ---------------------------------------------------------------------------

static const char *list_status(const AppEntry *a) {
    if (a->has_update) return COLOR_MUTED "Update installed";
    if (!a->content_found) return COLOR_YELLOW "Files not found";
    if (app_needs_launch_fix(a)) return COLOR_YELLOW "Asks for update";
    if (app_blacklisted(a)) return COLOR_YELLOW "Blacklisted";
    if (a->backup_count > 0) return COLOR_GREEN "Downgraded";
    return COLOR_MUTED "Original";
}

static void list_header(void *ctx) {
    (void)ctx;
    ui_set_tabs(UI_TABS_GAMES);
    ui_printf(COLOR_MUTED "Game\tVersion\tStatus" COLOR_RESET "\n");
    ui_set_tabs(NULL);
}

static void show_about(void) {
    ui_screen("About");
    heading("VersionForge v" APP_VERSION);
    ui_text("Downgrade Switch and Switch 2 games to 1.0.0 and restore their updates later.");
    ui_text("Made by Amalox for kaiHEN. Released under the MIT license.");
    ui_printf("\n");
    ui_set_tabs(UI_TABS_LABEL);
    ui_printf("Saved updates\t" COLOR_MUTED BACKUP_BASE_PATH "/" COLOR_RESET "\n");
    ui_printf("Updates from a PC\t" COLOR_MUTED UPDATE_FILES_PATH "/" COLOR_RESET "\n");
    ui_set_tabs(NULL);
    ui_printf("\n");
    ui_text("Credits");
    ui_note("   stb_truetype by Sean Barrett (public domain)");
    ui_note("   Launch version reset based on reset-launch-version by cainan-c (MIT)");
    ui_note("   Built with ounce-devkit and libnx");
    ui_wait_ok();
}

static void show_home(void) {
    static const char *items[MAX_APPS];
    static char labels[MAX_APPS][640];
    int sel = 0;

    while (appletMainLoop()) {
        for (int i = 0; i < g_apps.count; i++) {
            const AppEntry *a = &g_apps.entries[i];
            snprintf(labels[i], sizeof(labels[i]), "%s\t%s\t%s",
                a->name, a->display_version[0] ? a->display_version : "?", list_status(a));
            items[i] = labels[i];
        }

        Menu m = {
            .title = "Your games", .items = items, .count = g_apps.count, .sel = sel,
            .tabs = UI_TABS_GAMES, .info = list_header,
            .hints = BTN_A " Open      " BTN_Y " About      " BTN_PLUS " Exit",
            .buttons = HidNpadButton_Plus | HidNpadButton_Y,
        };
        u64 btn = menu_run(&m);
        sel = m.sel;

        if (btn == HidNpadButton_A) show_game(&g_apps.entries[sel]);
        else if (btn == HidNpadButton_Y) show_about();
        else return;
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
    if (R_FAILED(rc) || g_apps.count == 0) {
        ui_screen(NULL);
        if (R_FAILED(rc)) {
            ui_error("VersionForge couldn't list your games.");
            ui_error_code(rc);
        } else {
            ui_text("No games are installed.");
        }
        ui_wait_ok();
    } else {
        show_home();
    }

    content_exit();
    app_list_exit();
    ui_exit();
    return 0;
}
