#pragma once

#include <switch.h>

// Inline style codes understood by ui_printf.
#define COLOR_RESET  "\033[0m"
#define COLOR_RED    "\033[31m"
#define COLOR_GREEN  "\033[32m"
#define COLOR_YELLOW "\033[33m"
#define COLOR_ACCENT "\033[36m"
#define COLOR_WHITE  "\033[37m"
#define COLOR_MUTED  "\033[90m"

// Marks the current line as the selected row (drawn with a highlight bar).
#define UI_SELECTED  "\x01"

// Button badges, e.g. ui_footer(BTN_A " Open   " BTN_B " Back", NULL).
#define BTN_A     "\x02" "A"
#define BTN_B     "\x02" "B"
#define BTN_X     "\x02" "X"
#define BTN_Y     "\x02" "Y"
#define BTN_PLUS  "\x02" "+"
#define BTN_MINUS "\x02" "-"
#define BTN_L     "\x02" "L"
#define BTN_R     "\x02" "R"

// Tab stops in pixels from the left margin, terminated by 0. Applies to lines written after the call.
extern const int UI_TABS_GAMES[];
extern const int UI_TABS_LABEL[];
void ui_set_tabs(const int *stops);

Result ui_init(void);
void ui_exit(void);

// Starts a new screen: clears the content area, sets the header title and clears the footer.
void ui_screen(const char *title);
// Button hints shown in the footer bar; right is optional text on the right side (e.g. "3 / 40").
void ui_footer(const char *hints, const char *right);

void ui_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ui_present(void);
// Content rows still free below what has been printed on this screen.
int ui_rows_left(void);

void ui_text(const char *msg);
void ui_note(const char *msg);
void ui_warn(const char *msg);
void ui_error(const char *msg);
void ui_success(const char *msg);
// "Error code: 2002-1234" in the format Nintendo uses, for support requests.
void ui_error_code(Result rc);

// Steps of a longer task, one line each: start (shows "Working..."), optional progress bar,
// then done/failed. All three rewrite the current line.
void ui_step_start(const char *label);
void ui_progress(const char *label, u64 current, u64 total);
void ui_step_done(const char *label, bool ok);

// Waits for A (returns 1) or B (returns 0), with the given labels in the footer.
int ui_confirm(const char *yes_label, const char *no_label);
// Waits for A or B with "OK" in the footer.
void ui_wait_ok(void);

void ui_format_size(u64 bytes, char *out, size_t out_size);

extern PadState g_pad;
