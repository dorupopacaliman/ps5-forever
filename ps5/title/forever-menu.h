#ifndef PS5_TITLE_FOREVER_MENU_H
#define PS5_TITLE_FOREVER_MENU_H

#include <stddef.h>

#define FOREVER_MENU_TEXT_BYTES 8192
#define FOREVER_MENU_STATUS_BYTES 256
#define FOREVER_ADDON_ROWS 4096
#define FOREVER_ADDON_INSTALLED_ROWS 1024
#define FOREVER_ADDON_ZIP_ROWS 512 /* the PS5 folder and the USB drives */
#define FOREVER_ADDON_VIEW_ROWS (FOREVER_ADDON_ROWS + 2)
#define FOREVER_ADDON_KEY_BYTES 320 /* a ZIP's fingerprint and file name */
#define FOREVER_ADDON_NAME_BYTES 96
#define FOREVER_ADDON_DETAIL_BYTES 240
#define FOREVER_ADDON_SOURCE_BYTES 80
#define FOREVER_ADDON_DATE_BYTES 32
#define FOREVER_ADDON_QUERY_BYTES 257

/* Text rows used by the compositor and mouse hit testing. */
/* With a newer version, the main menu begins with its row and a rule, and
 * everything from Addons on is that much lower. */
#define FOREVER_MENU_LINE_UPDATE 2
#define FOREVER_MENU_UPDATE_LINES 2
#define FOREVER_MENU_LINE_ADDONS 2
#define FOREVER_MENU_LINE_FRAME_GENERATION 4
#define FOREVER_MENU_LINE_HDR 5
#define FOREVER_MENU_LINE_HUD 6
#define FOREVER_MENU_LINE_INVERT_SCROLL 7
#define FOREVER_MENU_LINE_TOUCHPAD_MOUSE 8
#define FOREVER_MENU_LINE_VOICE 9
#define FOREVER_MENU_LINE_VOICE_LANGUAGE 10
#define FOREVER_MENU_LINE_AUTOSTART 11
#define FOREVER_MENU_LINE_RESET_SETTINGS 13
#define FOREVER_MENU_LINE_REINSTALL 14
#define FOREVER_MENU_LINE_UNINSTALL 15
#define FOREVER_MENU_LINE_CLOSE 17
#define FOREVER_MENU_LINE_EXIT 18
#define FOREVER_MENU_LINE_CANCEL 7
#define FOREVER_MENU_LINE_CONFIRM 8
#define FOREVER_MENU_LINE_ADDON_TABS 2
#define FOREVER_MENU_LINE_ADDON_FIRST 4
#define FOREVER_MENU_LINE_ADDON_LAST 16
#define FOREVER_MENU_LINE_WAGO 16 /* instead of the last addon, once there is a key */

/* The Addons page is an open book: a line with only this begins the left page
 * (the list), the next one the right page (what is selected), and the third
 * ends both. */
#define FOREVER_MENU_PAGE_MARK "\f"

enum forever_menu_page
{
    FOREVER_MENU_CLOSED,
    FOREVER_MENU_MAIN,
    FOREVER_MENU_CONFIRM_UPDATE,
    FOREVER_MENU_CONFIRM_RESET_SETTINGS,
    FOREVER_MENU_CONFIRM_REINSTALL,
    FOREVER_MENU_CONFIRM_UNINSTALL,
    FOREVER_MENU_CONFIRM_EXIT,
    FOREVER_MENU_PROGRESS,
    FOREVER_MENU_NOTICE,
    FOREVER_MENU_ADDON_PAGE,
    FOREVER_MENU_ADDON_CONFIRM,
    FOREVER_MENU_WAGO_KEY,
};

enum forever_menu_item
{
    FOREVER_MENU_FRAME_GENERATION,
    FOREVER_MENU_HDR,
    FOREVER_MENU_HUD,
    FOREVER_MENU_INVERT_SCROLL,
    FOREVER_MENU_TOUCHPAD_MOUSE,
    FOREVER_MENU_VOICE,
    FOREVER_MENU_VOICE_LANGUAGE,
    FOREVER_MENU_AUTOSTART,
    FOREVER_MENU_ADDONS,
    FOREVER_MENU_UPDATE,
    FOREVER_MENU_RESET_SETTINGS,
    FOREVER_MENU_REINSTALL,
    FOREVER_MENU_UNINSTALL,
    FOREVER_MENU_CLOSE,
    FOREVER_MENU_EXIT,
};

enum forever_menu_command
{
    FOREVER_MENU_COMMAND_NONE,
    FOREVER_MENU_COMMAND_SET_FRAME_GENERATION,
    FOREVER_MENU_COMMAND_SET_HDR,
    FOREVER_MENU_COMMAND_SET_HUD,
    FOREVER_MENU_COMMAND_SET_INVERT_SCROLL,
    FOREVER_MENU_COMMAND_SET_VOICE,
    FOREVER_MENU_COMMAND_REINSTALL,
    FOREVER_MENU_COMMAND_UNINSTALL,
    FOREVER_MENU_COMMAND_CLOSE,
    FOREVER_MENU_COMMAND_EXIT,
    FOREVER_MENU_COMMAND_ADDONS_OPEN,
    FOREVER_MENU_COMMAND_ADDONS_CLOSE,
    FOREVER_MENU_COMMAND_ADDONS_REFRESH,
    FOREVER_MENU_COMMAND_ADDONS_INSTALL,
    FOREVER_MENU_COMMAND_ADDONS_UPDATE,
    FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL,
    FOREVER_MENU_COMMAND_ADDONS_REMOVE,
    FOREVER_MENU_COMMAND_ADDONS_INSTALL_GITHUB,
    FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME,
    FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS,
    FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP,
    FOREVER_MENU_COMMAND_ADDONS_INSTALL_ZIP,
    FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP,
    FOREVER_MENU_COMMAND_WAGO_IME,
    FOREVER_MENU_COMMAND_WAGO_SET,
    FOREVER_MENU_COMMAND_WAGO_FILE,
    FOREVER_MENU_COMMAND_WAGO_REMOVE,
    FOREVER_MENU_COMMAND_SET_VOICE_LANGUAGE,
    FOREVER_MENU_COMMAND_SET_TOUCHPAD_MOUSE,
    FOREVER_MENU_COMMAND_SET_AUTOSTART,
    FOREVER_MENU_COMMAND_RESET_SETTINGS,
    FOREVER_MENU_COMMAND_UPDATE,
    FOREVER_MENU_COMMAND_UPDATE_CANCEL,
};

enum forever_frame_generation
{
    FOREVER_FG_OFF,
    FOREVER_FG_ON,
    FOREVER_FG_AUTO,
};

#define FOREVER_ADDON_CHANNELS 64
struct forever_addon_install
{
    char path[1100];
    char label[96];
};

enum forever_addon_tab
{
    FOREVER_ADDON_INSTALLED, /* those with an update first */
    FOREVER_ADDON_FIND,
    FOREVER_ADDON_ZIPS,
    FOREVER_ADDON_TAB_COUNT,
};

enum forever_addon_button
{
    FOREVER_ADDON_LEFT, /* the other tab; also L1 and R1 */
    FOREVER_ADDON_RIGHT,
    FOREVER_ADDON_L2, /* the other WoW */
    FOREVER_ADDON_R2,
    FOREVER_ADDON_SQUARE,
    FOREVER_ADDON_TRIANGLE,
    FOREVER_ADDON_L3, /* the first row, or the last */
    FOREVER_ADDON_R3,
};

struct forever_addon_row
{
    char key[FOREVER_ADDON_KEY_BYTES];
    char name[FOREVER_ADDON_NAME_BYTES];
    char status[48];
    char description[FOREVER_ADDON_DETAIL_BYTES];
    char filter_name[FOREVER_ADDON_NAME_BYTES];
    char filter_description[FOREVER_ADDON_DETAIL_BYTES];
    char source[FOREVER_ADDON_SOURCE_BYTES];
    char updated[FOREVER_ADDON_DATE_BYTES];
    char version[48];
    char new_version[48]; /* with an update */
    unsigned long long downloads;
    int installable;
    int update_available;
    int check_failed;
    char github[144]; /* catalogue: owner/repo, to find the row of a link */
    int curse_only;
    int needs_key; /* only on Wago, and there is no key: Cross asks for it */
    int checking; /* its update check has not answered yet */
    unsigned modules; /* installed parts that are removed with it; in Find all there are */
    int part;         /* Find: a module, shown under the addon that its key begins with */
    int usb;          /* ZIP files: on a USB drive */
    char removal[20]; /* stands for the folders that Remove takes */
};

enum forever_wago_key_status
{
    FOREVER_WAGO_NOT_SET,
    FOREVER_WAGO_SET,
    FOREVER_WAGO_NOT_CHECKED,
    FOREVER_WAGO_REJECTED,
};

/* One list. */
struct forever_addon_snapshot
{
    enum forever_addon_tab tab;
    int failed;  /* there is no list; `message` and `notice` say why */
    int partial; /* what the user asked for has not finished with this list */
    int saved;   /* of the last run: to look at until there is a real one */
    unsigned epoch; /* the service's, to recognise an answer that came too late */
    unsigned channel;
    enum forever_wago_key_status wago_status;
    struct forever_addon_install channels[FOREVER_ADDON_CHANNELS];
    size_t channel_count;
    char message[FOREVER_MENU_STATUS_BYTES];
    char notice[FOREVER_MENU_STATUS_BYTES]; /* why the list is empty, not a failure */
    size_t count;
    struct forever_addon_row rows[FOREVER_ADDON_ROWS]; /* last: only `count` are copied */
};

/* What installing one ZIP file would do, shown before it is done. */
struct forever_addon_zip
{
    unsigned epoch;
    int supported;
    char key[FOREVER_ADDON_KEY_BYTES];
    char title[FOREVER_ADDON_NAME_BYTES];
    char version[48];
    char note[FOREVER_MENU_STATUS_BYTES];
};

#define FOREVER_VERSION_BYTES 24

struct forever_menu_values
{
    enum forever_frame_generation frame_generation;
    int hdr;
    int hud;
    int invert_scroll;
    int voice;
    int voice_english; /* 0: Auto (detect per hold), 1: English */
    int touchpad_mouse; /* 1: the touchpad moves and clicks the mouse in WoW */
    int autostart; /* the WoW that starts by itself after the sign-in: wow_autostarts from 1, or 0 */
    char latest[FOREVER_VERSION_BYTES]; /* the newest release on GitHub, as last seen */
    unsigned autostart_installed; /* 1 << each of them that is installed */
};

struct forever_menu_result
{
    enum forever_menu_command command;
    int enabled;
    unsigned channel;
    enum forever_addon_tab tab;
    char key[FOREVER_ADDON_KEY_BYTES];
};

enum forever_addon_loading
{
    FOREVER_ADDON_IDLE,
    FOREVER_ADDON_READS,
    FOREVER_ADDON_CHANGES, /* goes on when the page is closed */
};

struct forever_menu_state
{
    enum forever_menu_page page;
    enum forever_menu_item selected;
    int confirmation_selected; /* zero is Cancel, deliberately the default */
    int offered; /* the update question came by itself: Cancel closes the menu */
    struct forever_menu_values values;
    int voice_downloading;
    int updating; /* the progress page is that of an update, which Back cancels */
    unsigned addon_channel;
    struct forever_addon_install addon_channels[FOREVER_ADDON_CHANNELS];
    size_t addon_channel_count;
    enum forever_addon_tab addon_tab;
    int addon_sort_downloads;
    char addon_suite[FOREVER_ADDON_KEY_BYTES]; /* Find shows this addon and its modules only */
    size_t addon_selected;
    size_t addon_scroll;
    char addon_updating[FOREVER_ADDON_KEY_BYTES]; /* once it is done, on to the next update */
    size_t addon_updated_at; /* where it was in the list */
    enum forever_addon_loading addon_loading; /* the service is at work: look, but do not act */
    int addon_typing; /* the query is being typed: with a caret */
    enum forever_menu_command addon_confirmation;
    struct forever_addon_row addon_confirm; /* a copy: the lists change underneath */
    struct forever_addon_zip addon_zip;
    char addon_zip_asked[FOREVER_ADDON_KEY_BYTES]; /* forgotten when the tab is left */
    /* Every list stays, also while the page is closed, so that changing tabs
     * and opening the page again show it at once. They belong to one WoW. */
    char addon_lists_path[sizeof(((struct forever_addon_install *)0)->path)];
    struct
    {
        size_t count;
        int loaded;
        int saved;
        char notice[FOREVER_MENU_STATUS_BYTES];
        char place[FOREVER_ADDON_KEY_BYTES]; /* what was selected when the tab was left */
        size_t selected, scroll;
    } addon_lists[FOREVER_ADDON_TAB_COUNT];
    struct forever_addon_row addon_installed_rows[FOREVER_ADDON_INSTALLED_ROWS];
    struct forever_addon_row addon_catalog_rows[FOREVER_ADDON_ROWS];
    struct forever_addon_row addon_zip_rows[FOREVER_ADDON_ZIP_ROWS];
    struct forever_addon_row addon_sections[2]; /* the headings of the ZIP files */
    struct forever_addon_row addon_search_row, addon_github_row;
    unsigned short addon_order[FOREVER_ADDON_ROWS]; /* the catalogue as sorted */
    unsigned short addon_view[FOREVER_ADDON_VIEW_ROWS]; /* the rows of this tab */
    size_t addon_count;
    size_t addon_match_count;
    char addon_query[FOREVER_ADDON_QUERY_BYTES];
    enum forever_wago_key_status wago_status;
    int wago_choice;
    char status[FOREVER_MENU_STATUS_BYTES];
};

/* title_desktop_menu_status: progress that can no longer be canceled. */
#define FOREVER_MENU_STATUS_COMMITTED 2

/* forever_title_menu_load: negative errno, 0, or this when Voice-to-Text is
 * on but the pinned speech model has not been downloaded yet. */
#define FOREVER_MENU_LOAD_VOICE_UPDATE 1
#define FOREVER_MENU_VOICE_UPDATE_TEXT \
    "New voice model (574 MB): turn Voice-to-Text Off, then On, to get it."

/* A release with this number is newer than this launcher. */
int forever_menu_newer(const char *version);
void forever_menu_init(struct forever_menu_state *menu);
void forever_menu_open(struct forever_menu_state *menu, const struct forever_menu_values *values);
int forever_menu_is_open(const struct forever_menu_state *menu);
/* Right after it was opened: asks about the newer version. Zero without one. */
int forever_menu_offer_update(struct forever_menu_state *menu);
void forever_menu_move(struct forever_menu_state *menu, int direction);
struct forever_menu_result forever_menu_select(struct forever_menu_state *menu);
struct forever_menu_result forever_menu_addon_button(
    struct forever_menu_state *menu, enum forever_addon_button button);
void forever_menu_addon_snapshot(
    struct forever_menu_state *menu, const struct forever_addon_snapshot *snapshot);
void forever_menu_addon_zip(struct forever_menu_state *menu, const struct forever_addon_zip *zip);
const struct forever_addon_row *forever_menu_addon_row(const struct forever_menu_state *menu, size_t index);
void forever_addon_snapshot_copy(struct forever_addon_snapshot *to, const struct forever_addon_snapshot *from);
void forever_menu_addon_error(struct forever_menu_state *menu, const char *text);
int forever_menu_addon_pause(struct forever_menu_state *menu, const char *text);
struct forever_menu_result forever_menu_back(struct forever_menu_state *menu);
/* The right stick as up and down: -1, 1, or 0 for no step now. `y` is 0-255.
 * Without `active` nothing moves, and the stick has to be let go first; also on
 * another page, so that a held stick cannot move a new question off Cancel. */
struct forever_menu_stick
{
    enum forever_menu_page page;
    int direction;
    int blocked;
    unsigned long long next_us;
};
int forever_menu_stick_step(struct forever_menu_stick *stick, enum forever_menu_page page, int y, int active,
                            unsigned long long now_us);
/* `offset`: the byte of the line under the pointer, or -1. */
struct forever_menu_result forever_menu_click_line(struct forever_menu_state *menu, int line, int offset);
/* Longer than a double click, whose second half must not answer the question
 * that the first one opened: Confirm can appear right under the pointer. */
#define FOREVER_MENU_CLICK_GUARD_US 700000
int forever_menu_click_guarded(const struct forever_menu_state *menu, unsigned long long shown_us);
void forever_menu_commit(struct forever_menu_state *menu, enum forever_menu_command command, int enabled);
void forever_menu_status(struct forever_menu_state *menu, const char *text);
int forever_menu_find_set_query(struct forever_menu_state *menu, const char *query);
int forever_menu_find_append(struct forever_menu_state *menu, const char *text);
int forever_menu_find_backspace(struct forever_menu_state *menu);
void forever_menu_find_ime(struct forever_menu_state *menu, const char *text, int accepted);
int forever_menu_github_repo(const char *input, char *repo, size_t repo_size,
                             char *error, size_t error_size);
void forever_menu_progress(struct forever_menu_state *menu, const char *text);
void forever_menu_addon_progress(struct forever_menu_state *menu, const char *text);
void forever_menu_notice(struct forever_menu_state *menu, const char *text);
void forever_menu_close(struct forever_menu_state *menu);
void forever_menu_render(const struct forever_menu_state *menu, char *text, size_t size);
/* What the buttons do on this page. */
const char *forever_menu_footer(const struct forever_menu_state *menu);

#endif
