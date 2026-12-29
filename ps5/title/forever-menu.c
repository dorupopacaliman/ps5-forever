#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "forever-menu.h"

#define ADDON_VISIBLE_ROWS 6

/* build.sh passes the release number from sce_sys/param.json; host tests don't. */
#ifndef FOREVER_VERSION
#define FOREVER_VERSION "dev"
#endif

static const enum forever_menu_item selectable[] = {
    FOREVER_MENU_ADDONS,
    FOREVER_MENU_FRAME_GENERATION,
    FOREVER_MENU_HDR,
    FOREVER_MENU_HUD,
    FOREVER_MENU_INVERT_SCROLL,
    FOREVER_MENU_TOUCHPAD_MOUSE,
    FOREVER_MENU_VOICE,
    FOREVER_MENU_VOICE_LANGUAGE,
    FOREVER_MENU_RESET_SETTINGS,
    FOREVER_MENU_REINSTALL,
    FOREVER_MENU_UNINSTALL,
    FOREVER_MENU_CLOSE,
    FOREVER_MENU_EXIT,
};

/* The main menu's questions: the row that asks and what its answer does. */
static const struct confirmation
{
    enum forever_menu_page page;
    enum forever_menu_item item;
    enum forever_menu_command command;
} confirmations[] = {
    {FOREVER_MENU_CONFIRM_RESET_SETTINGS, FOREVER_MENU_RESET_SETTINGS, FOREVER_MENU_COMMAND_RESET_SETTINGS},
    {FOREVER_MENU_CONFIRM_REINSTALL, FOREVER_MENU_REINSTALL, FOREVER_MENU_COMMAND_REINSTALL},
    {FOREVER_MENU_CONFIRM_UNINSTALL, FOREVER_MENU_UNINSTALL, FOREVER_MENU_COMMAND_UNINSTALL},
    {FOREVER_MENU_CONFIRM_EXIT, FOREVER_MENU_EXIT, FOREVER_MENU_COMMAND_EXIT},
};

static const struct confirmation *confirmation_page(const struct forever_menu_state *menu)
{
    for (size_t i = 0; i < sizeof(confirmations) / sizeof(confirmations[0]); i++)
        if (confirmations[i].page == menu->page) return &confirmations[i];
    return NULL;
}

static struct forever_menu_result none(void)
{
    return (struct forever_menu_result){.command = FOREVER_MENU_COMMAND_NONE};
}

static struct forever_menu_result addon_result(
    const struct forever_menu_state *menu, enum forever_menu_command command, const char *key)
{
    struct forever_menu_result result = {
        .command = command, .channel = menu->addon_channel, .tab = menu->addon_tab};
    if (key) snprintf(result.key, sizeof(result.key), "%s", key);
    return result;
}

static void copy_status(struct forever_menu_state *menu, const char *text)
{
    snprintf(menu->status, sizeof(menu->status), "%s", text ? text : "");
}

void forever_menu_init(struct forever_menu_state *menu)
{
    memset(menu, 0, sizeof(*menu));
}

void forever_menu_open(struct forever_menu_state *menu, const struct forever_menu_values *values)
{
    menu->page = FOREVER_MENU_MAIN;
    menu->selected = selectable[0];
    menu->confirmation_selected = 0;
    menu->addon_confirmation = FOREVER_MENU_COMMAND_NONE;
    menu->voice_downloading = 0;
    if (values) menu->values = *values;
    menu->status[0] = 0;
}

int forever_menu_is_open(const struct forever_menu_state *menu)
{
    return menu->page != FOREVER_MENU_CLOSED;
}

#define VIEW_SEARCH 0xfffeu
#define VIEW_GITHUB 0xffffu
#define VIEW_SECTION 0xfffcu /* and 0xfffd: the headings of the ZIP files */

static int section_at(const struct forever_menu_state *menu, size_t index)
{
    return index < menu->addon_count && (menu->addon_view[index] & ~1u) == VIEW_SECTION;
}

static int nothing_listed(const struct forever_menu_state *menu)
{
    for (size_t i = 0; i < menu->addon_count; i++)
        if (!section_at(menu, i)) return 0;
    return 1;
}

/* Hardly anyone has a Wago key. Its row, after the installed addons, is for
 * those who do: to change or remove it. An addon that needs one asks for it. */
static int wago_row(const struct forever_menu_state *menu)
{
    return menu->addon_tab == FOREVER_ADDON_INSTALLED && menu->wago_status != FOREVER_WAGO_NOT_SET;
}

static size_t visible_rows(const struct forever_menu_state *menu)
{
    return ADDON_VISIBLE_ROWS - (wago_row(menu) ? 1 : 0);
}

/* A heading cannot be chosen: on to the next row. With nothing to choose the
 * selection is behind the list, which is also where the Wago key is. */
static void skip_section(struct forever_menu_state *menu, int direction)
{
    size_t count = menu->addon_count + (wago_row(menu) ? 1 : 0);
    if (nothing_listed(menu))
    {
        menu->addon_selected = menu->addon_count;
        return;
    }
    while (section_at(menu, menu->addon_selected))
        menu->addon_selected = (menu->addon_selected + (direction > 0 ? 1 : count - 1)) % count;
}

/* After a list has changed. */
static void settle_selection(struct forever_menu_state *menu)
{
    skip_section(menu, 1);
    if (menu->addon_selected < menu->addon_count || nothing_listed(menu)) return;
    menu->addon_selected = menu->addon_count - 1;
    skip_section(menu, -1);
}

static void addon_selection_visible(struct forever_menu_state *menu)
{
    if (menu->addon_selected >= menu->addon_count) return;
    if (menu->addon_selected < menu->addon_scroll) menu->addon_scroll = menu->addon_selected;
    if (menu->addon_selected >= menu->addon_scroll + visible_rows(menu))
        menu->addon_scroll = menu->addon_selected - visible_rows(menu) + 1;
    /* With its heading. */
    if (menu->addon_scroll && menu->addon_scroll == menu->addon_selected &&
        section_at(menu, menu->addon_scroll - 1)) menu->addon_scroll--;
}

void forever_menu_move(struct forever_menu_state *menu, int direction)
{
    if (!direction || menu->page == FOREVER_MENU_CLOSED || menu->page == FOREVER_MENU_PROGRESS ||
        menu->page == FOREVER_MENU_NOTICE) return;
    if (menu->page == FOREVER_MENU_WAGO_KEY)
    {
        menu->wago_choice = (menu->wago_choice + (direction > 0 ? 1 : 2)) % 3;
        return;
    }
    if (confirmation_page(menu) || menu->page == FOREVER_MENU_ADDON_CONFIRM)
    {
        menu->confirmation_selected = !menu->confirmation_selected;
        return;
    }
    if (menu->page == FOREVER_MENU_ADDON_PAGE)
    {
        size_t count = menu->addon_count + (wago_row(menu) ? 1 : 0);
        if (count) menu->addon_selected = (menu->addon_selected + (direction > 0 ? 1 : count - 1)) % count;
        skip_section(menu, direction);
        addon_selection_visible(menu);
        menu->status[0] = 0;
        return;
    }
    for (size_t i = 0; i < sizeof(selectable) / sizeof(selectable[0]); i++)
        if (selectable[i] == menu->selected)
        {
            size_t count = sizeof(selectable) / sizeof(selectable[0]);
            menu->selected = selectable[(i + (direction > 0 ? 1 : count - 1)) % count];
            return;
        }
    menu->selected = selectable[0];
}

int forever_menu_stick_step(struct forever_menu_stick *stick, int y, int active, unsigned long long now_us)
{
    enum { PUSHED = 64, LET_GO = 40, FIRST_REPEAT_US = 350000, REPEAT_US = 110000 };
    int tilt = y - 128, distance = tilt < 0 ? -tilt : tilt;
    int direction = distance < (stick->direction || stick->blocked ? LET_GO : PUSHED) ? 0 :
        tilt < 0 ? -1 : 1;
    if (!active) stick->blocked = 1;
    if (!direction) stick->blocked = 0;
    if (stick->blocked || !direction)
    {
        stick->direction = 0;
        return 0;
    }
    if (direction != stick->direction)
    {
        stick->direction = direction;
        stick->next_us = now_us + FIRST_REPEAT_US;
        return direction;
    }
    if (now_us < stick->next_us) return 0;
    stick->next_us = now_us + REPEAT_US;
    return direction;
}

static struct forever_addon_row *tab_rows(struct forever_menu_state *menu, enum forever_addon_tab tab,
                                          size_t *capacity)
{
    size_t unused;
    if (!capacity) capacity = &unused;
    switch (tab)
    {
    case FOREVER_ADDON_FIND: *capacity = FOREVER_ADDON_ROWS; return menu->addon_catalog_rows;
    case FOREVER_ADDON_ZIPS: *capacity = FOREVER_ADDON_ZIP_ROWS; return menu->addon_zip_rows;
    default: *capacity = FOREVER_ADDON_INSTALLED_ROWS; return menu->addon_installed_rows;
    }
}

static enum forever_addon_tab list_of(enum forever_addon_tab tab)
{
    return tab == FOREVER_ADDON_UPDATES ? FOREVER_ADDON_INSTALLED : tab;
}

const struct forever_addon_row *forever_menu_addon_row(const struct forever_menu_state *menu, size_t index)
{
    if (index >= menu->addon_count) return NULL;
    if (menu->addon_view[index] == VIEW_SEARCH) return &menu->addon_search_row;
    if (menu->addon_view[index] == VIEW_GITHUB) return &menu->addon_github_row;
    if (section_at(menu, index)) return &menu->addon_sections[menu->addon_view[index] - VIEW_SECTION];
    return &tab_rows((struct forever_menu_state *)menu, menu->addon_tab, NULL)[menu->addon_view[index]];
}

static const struct forever_addon_row *selected_addon(const struct forever_menu_state *menu)
{
    return forever_menu_addon_row(menu, menu->addon_selected);
}

void forever_addon_snapshot_copy(struct forever_addon_snapshot *to, const struct forever_addon_snapshot *from)
{
    size_t count = from->count < FOREVER_ADDON_ROWS ? from->count : FOREVER_ADDON_ROWS;
    memcpy(to, from, offsetof(struct forever_addon_snapshot, rows) + count * sizeof(from->rows[0]));
    to->count = count;
}

static int ascii_equal(unsigned char left, unsigned char right)
{
    if (left >= 'A' && left <= 'Z') left = (unsigned char)(left + ('a' - 'A'));
    if (right >= 'A' && right <= 'Z') right = (unsigned char)(right + ('a' - 'A'));
    return left == right;
}

static int ascii_contains(const char *text, const char *query)
{
    size_t text_length = strlen(text), query_length = strlen(query);
    if (!query_length) return 1;
    if (query_length > text_length) return 0;
    for (size_t start = 0; start + query_length <= text_length; start++)
    {
        size_t at = 0;
        while (at < query_length &&
               ascii_equal((unsigned char)text[start + at], (unsigned char)query[at])) at++;
        if (at == query_length) return 1;
    }
    return 0;
}

static int ascii_compare(const char *left, const char *right)
{
    for (; *left && ascii_equal((unsigned char)*left, (unsigned char)*right); left++) right++;
    unsigned char a = (unsigned char)*left, b = (unsigned char)*right;
    if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
    if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
    return a - b;
}

static int row_before(const struct forever_addon_row *a, const struct forever_addon_row *b, int downloads)
{
    if (downloads && a->downloads != b->downloads) return a->downloads > b->downloads;
    return ascii_compare(a->name, b->name) < 0;
}

/* Merge sort of positions: the rows themselves are close to a kilobyte. */
static void sort_catalog(struct forever_menu_state *menu)
{
    static unsigned short scratch[FOREVER_ADDON_ROWS];
    size_t count = menu->addon_lists[FOREVER_ADDON_FIND].count;
    const struct forever_addon_row *rows = menu->addon_catalog_rows;
    unsigned short *order = menu->addon_order;
    for (size_t i = 0; i < count; i++) order[i] = (unsigned short)i;
    for (size_t width = 1; width < count; width *= 2)
    {
        for (size_t begin = 0; begin < count; begin += 2 * width)
        {
            size_t middle = begin + width < count ? begin + width : count;
            size_t end = begin + 2 * width < count ? begin + 2 * width : count;
            size_t left = begin, right = middle;
            for (size_t to = begin; to < end; to++)
                scratch[to] = right >= end ||
                    (left < middle && !row_before(&rows[order[right]], &rows[order[left]],
                                                  menu->addon_sort_downloads)) ?
                    order[left++] : order[right++];
        }
        memcpy(order, scratch, count * sizeof(*order));
    }
}

static int find_special(const struct forever_addon_row *row, const char *key)
{
    return row && !strcmp(row->key, key);
}

static int from_repo(const struct forever_addon_row *row, const char *repo)
{
    return row->github[0] && !ascii_compare(row->github, repo);
}

static int part_of(const struct forever_addon_row *row, const char *key)
{
    size_t length = strlen(key);
    return row->part && !strncmp(row->key, key, length) && row->key[length] == ':';
}

/* 0: its repository is the link, 1: in the name, 2: in the description, 3: not. */
static int row_match(const struct forever_menu_state *menu, const struct forever_addon_row *row,
                     const char *repo)
{
    const char *name = row->filter_name[0] ? row->filter_name : row->name;
    const char *description = row->filter_description[0] ? row->filter_description : row->description;
    return repo && from_repo(row, repo) ? 0 :
           ascii_contains(name, menu->addon_query) ? 1 :
           ascii_contains(description, menu->addon_query) ? 2 : 3;
}

/* One addon and its modules, the addon first. 0: it is not in the catalogue any more. */
static int view_suite(struct forever_menu_state *menu)
{
    size_t total = menu->addon_lists[FOREVER_ADDON_FIND].count;
    for (int parts = 0; parts < 2; parts++)
    {
        for (size_t i = 0; i < total; i++)
        {
            const struct forever_addon_row *row = &menu->addon_catalog_rows[menu->addon_order[i]];
            if (parts ? part_of(row, menu->addon_suite) : !strcmp(row->key, menu->addon_suite))
                menu->addon_view[menu->addon_count++] = menu->addon_order[i];
        }
        if (!menu->addon_count) return 0;
    }
    return 1;
}

static void view_find(struct forever_menu_state *menu)
{
    char repo[FOREVER_ADDON_KEY_BYTES], error[FOREVER_MENU_STATUS_BYTES];
    size_t total = menu->addon_lists[FOREVER_ADDON_FIND].count;
    int linked = !forever_menu_github_repo(menu->addon_query, repo, sizeof(repo), error, sizeof(error));
    if (menu->addon_suite[0] && view_suite(menu)) return;
    menu->addon_suite[0] = 0;
    memset(&menu->addon_search_row, 0, sizeof(menu->addon_search_row));
    snprintf(menu->addon_search_row.key, sizeof(menu->addon_search_row.key), "menu:search");
    menu->addon_view[menu->addon_count++] = VIEW_SEARCH;
    menu->addon_match_count = 0;
    /* A link first finds what the catalogue knows of it. Then names, and only
     * then descriptions: "details" is an addon, and a word in many texts. */
    for (int pass = 0; pass < 3; pass++)
    {
        if (pass == 0 && !linked) continue;
        if (pass == 1 && linked && !menu->addon_match_count)
        {
            memset(&menu->addon_github_row, 0, sizeof(menu->addon_github_row));
            snprintf(menu->addon_github_row.key, sizeof(menu->addon_github_row.key), "menu:github");
            snprintf(menu->addon_github_row.name, sizeof(menu->addon_github_row.name), "Install %.86s", repo);
            snprintf(menu->addon_github_row.status, sizeof(menu->addon_github_row.status), "from GitHub");
            snprintf(menu->addon_github_row.description, sizeof(menu->addon_github_row.description),
                     "Not in the catalogue. Installs the latest release of this repository.");
            snprintf(menu->addon_github_row.source, sizeof(menu->addon_github_row.source), "GitHub: %.70s", repo);
            menu->addon_view[menu->addon_count++] = VIEW_GITHUB;
        }
        for (size_t i = 0; i < total; i++)
        {
            const struct forever_addon_row *row = &menu->addon_catalog_rows[menu->addon_order[i]];
            int found;
            if (row->part) continue;
            found = row_match(menu, row, linked ? repo : NULL);
            /* A module is found as the addon that it belongs to. */
            for (size_t j = 0; row->modules && found && j < total; j++)
            {
                const struct forever_addon_row *part = &menu->addon_catalog_rows[j];
                int other = part_of(part, row->key) ? row_match(menu, part, NULL) : 3;
                if (other < found) found = other;
            }
            if (found != pass || menu->addon_count >= FOREVER_ADDON_VIEW_ROWS) continue;
            menu->addon_view[menu->addon_count++] = menu->addon_order[i];
            menu->addon_match_count++;
        }
    }
}

/* What is on the PS5 and what is on a USB drive, each below its heading. */
static void view_zips(struct forever_menu_state *menu)
{
    size_t total = menu->addon_lists[FOREVER_ADDON_ZIPS].count;
    if (!menu->addon_lists[FOREVER_ADDON_ZIPS].loaded) return;
    for (int usb = 0; usb < 2; usb++)
    {
        struct forever_addon_row *heading = &menu->addon_sections[usb];
        size_t before = menu->addon_count + 1;
        memset(heading, 0, sizeof(*heading));
        snprintf(heading->key, sizeof(heading->key), "menu:%s", usb ? "usb" : "ps5");
        snprintf(heading->name, sizeof(heading->name), "%s", usb ? "USB drive" : "PS5 folder");
        menu->addon_view[menu->addon_count++] = (unsigned short)(VIEW_SECTION + usb);
        for (size_t i = 0; i < total; i++)
            if (!menu->addon_zip_rows[i].usb != !usb) continue;
            else if (menu->addon_zip_rows[i].check_failed)
                snprintf(heading->status, sizeof(heading->status), "Could not be read");
            else menu->addon_view[menu->addon_count++] = (unsigned short)i;
        if (heading->status[0])
        {
            if (menu->addon_count > before)
                snprintf(heading->status, sizeof(heading->status), "Not all could be read");
            continue;
        }
        if (menu->addon_count == before && !menu->addon_lists[FOREVER_ADDON_ZIPS].notice[0])
            snprintf(heading->status, sizeof(heading->status), "No ZIP files");
    }
}

/* The rows of the open tab. The selection stays on its row, wherever that is
 * now, unless `first` asks for the first result. */
static void rebuild_view(struct forever_menu_state *menu, int first)
{
    char key[FOREVER_ADDON_KEY_BYTES] = {0};
    const struct forever_addon_row *selected = first ? NULL : selected_addon(menu);
    int on_wago = !first && wago_row(menu) && !nothing_listed(menu) &&
        menu->addon_selected == menu->addon_count;
    if (selected) snprintf(key, sizeof(key), "%s", selected->key);
    menu->addon_count = 0;
    if (menu->addon_tab == FOREVER_ADDON_FIND) view_find(menu);
    else if (menu->addon_tab == FOREVER_ADDON_ZIPS) view_zips(menu);
    else
        for (size_t i = 0; i < menu->addon_lists[list_of(menu->addon_tab)].count; i++)
        {
            const struct forever_addon_row *row = &tab_rows(menu, menu->addon_tab, NULL)[i];
            if (menu->addon_tab != FOREVER_ADDON_UPDATES || row->update_available || row->check_failed)
                menu->addon_view[menu->addon_count++] = (unsigned short)i;
        }
    if (on_wago) { menu->addon_selected = menu->addon_count; return; }
    if (menu->addon_selected >= menu->addon_count)
        menu->addon_selected = menu->addon_count ? menu->addon_count - 1 : 0;
    if (first)
        menu->addon_selected = menu->addon_tab == FOREVER_ADDON_FIND && menu->addon_query[0] &&
            menu->addon_count > 1;
    for (size_t i = 0; key[0] && i < menu->addon_count; i++)
        if (!strcmp(forever_menu_addon_row(menu, i)->key, key)) { menu->addon_selected = i; break; }
    if (menu->addon_scroll + visible_rows(menu) > menu->addon_count)
        menu->addon_scroll = menu->addon_count > visible_rows(menu) ?
            menu->addon_count - visible_rows(menu) : 0;
    settle_selection(menu);
    addon_selection_visible(menu);
}

/* Back to the results, on the addon whose modules were shown. */
static void leave_suite(struct forever_menu_state *menu)
{
    char key[FOREVER_ADDON_KEY_BYTES];
    memcpy(key, menu->addon_suite, sizeof(key));
    menu->addon_suite[0] = 0;
    menu->addon_selected = menu->addon_scroll = 0;
    rebuild_view(menu, 1);
    for (size_t i = 0; i < menu->addon_count; i++)
        if (!strcmp(forever_menu_addon_row(menu, i)->key, key)) menu->addon_selected = i;
    addon_selection_visible(menu);
}

static void show_tab(struct forever_menu_state *menu, enum forever_addon_tab tab)
{
    menu->addon_tab = tab;
    menu->addon_suite[0] = 0;
    menu->addon_zip_asked[0] = 0;
    menu->addon_selected = menu->addon_scroll = 0;
    rebuild_view(menu, 1);
}

static void forget_lists(struct forever_menu_state *menu)
{
    memset(menu->addon_lists, 0, sizeof(menu->addon_lists));
    menu->addon_lists_path[0] = 0;
    show_tab(menu, menu->addon_tab);
}

static const char *no_updates(const struct forever_menu_state *menu)
{
    /* The list itself could not be read. */
    if (menu->addon_lists[FOREVER_ADDON_INSTALLED].notice[0])
        return menu->addon_lists[FOREVER_ADDON_INSTALLED].notice;
    for (size_t i = 0; i < menu->addon_lists[FOREVER_ADDON_INSTALLED].count; i++)
        if (menu->addon_installed_rows[i].check_failed)
            return "No updates found, but some addons could not be checked.";
    return "Everything is up to date.";
}

static size_t updates_count(const struct forever_menu_state *menu, int *checking)
{
    size_t updates = 0;
    if (checking) *checking = 0;
    for (size_t i = 0; i < menu->addon_lists[FOREVER_ADDON_INSTALLED].count; i++)
    {
        updates += menu->addon_installed_rows[i].update_available != 0;
        if (checking) *checking |= menu->addon_installed_rows[i].checking;
    }
    return updates;
}

static void ask(struct forever_menu_state *menu, enum forever_menu_command command,
                const struct forever_addon_row *row)
{
    menu->page = FOREVER_MENU_ADDON_CONFIRM;
    menu->confirmation_selected = 0;
    menu->addon_confirmation = command;
    menu->addon_confirm = *row;
}

static void addon_working(struct forever_menu_state *menu, const char *status)
{
    menu->addon_loading = 1;
    copy_status(menu, status);
}

static struct forever_menu_result ask_for_key(struct forever_menu_state *menu)
{
    menu->page = FOREVER_MENU_WAGO_KEY;
    menu->wago_choice = 0;
    menu->status[0] = 0;
    return none();
}

struct forever_menu_result forever_menu_select(struct forever_menu_state *menu)
{
    const struct confirmation *question = confirmation_page(menu);
    if (menu->page == FOREVER_MENU_WAGO_KEY)
    {
        static const enum forever_menu_command commands[] = {
            FOREVER_MENU_COMMAND_WAGO_IME, FOREVER_MENU_COMMAND_WAGO_FILE,
            FOREVER_MENU_COMMAND_WAGO_REMOVE};
        menu->page = FOREVER_MENU_ADDON_PAGE;
        return addon_result(menu, commands[menu->wago_choice], NULL);
    }
    if (menu->page == FOREVER_MENU_ADDON_CONFIRM)
    {
        enum forever_menu_command command = menu->addon_confirmation;
        menu->page = FOREVER_MENU_ADDON_PAGE;
        menu->addon_confirmation = FOREVER_MENU_COMMAND_NONE;
        if (!menu->confirmation_selected) return none();
        if (menu->addon_loading)
        {
            copy_status(menu, "Another addon change is still running.");
            return none();
        }
        addon_working(menu, command == FOREVER_MENU_COMMAND_ADDONS_REMOVE ? "Removing addon..." :
                      command == FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP ? "Deleting ZIP file..." :
                      "Installing from ZIP...");
        return addon_result(menu, command, menu->addon_confirm.key);
    }
    if (question)
    {
        /* The other three leave for a progress page, or a notice on failure. */
        if (!menu->confirmation_selected || menu->page == FOREVER_MENU_CONFIRM_RESET_SETTINGS)
        {
            menu->page = FOREVER_MENU_MAIN;
            menu->selected = question->item;
        }
        if (!menu->confirmation_selected) return none();
        return (struct forever_menu_result){.command = question->command};
    }
    if (menu->page == FOREVER_MENU_ADDON_PAGE)
    {
        if (wago_row(menu) && menu->addon_selected == menu->addon_count && !menu->addon_loading)
            return ask_for_key(menu);
        const struct forever_addon_row *row = selected_addon(menu);
        if (find_special(row, "menu:search"))
            return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_SEARCH_IME, NULL);
        if (row && menu->addon_tab == FOREVER_ADDON_FIND && row->modules && !menu->addon_suite[0])
        {
            snprintf(menu->addon_suite, sizeof(menu->addon_suite), "%s", row->key);
            menu->addon_selected = menu->addon_scroll = 0;
            rebuild_view(menu, 1);
            menu->addon_selected = menu->addon_scroll = 0;
            if (!menu->addon_loading) copy_status(menu, "Choose what to install. Back returns to the list.");
            return none();
        }
        if (!row || menu->addon_loading) return none();
        if (row->needs_key) return ask_for_key(menu);
        if (menu->addon_tab == FOREVER_ADDON_FIND)
        {
            if (find_special(row, "menu:github"))
            {
                char repo[FOREVER_ADDON_KEY_BYTES], error[FOREVER_MENU_STATUS_BYTES];
                if (forever_menu_github_repo(menu->addon_query, repo, sizeof(repo), error, sizeof(error)))
                {
                    copy_status(menu, error);
                    return none();
                }
                addon_working(menu, "Installing from GitHub...");
                return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_INSTALL_GITHUB, repo);
            }
            if (row->curse_only)
            {
                copy_status(menu, "Available on CurseForge only. There is no install action.");
                return none();
            }
            if (row->installable)
            {
                addon_working(menu, "Installing addon...");
                return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_INSTALL, row->key);
            }
            copy_status(menu, row->status[0] ? row->status :
                        "This catalogue entry cannot be installed here.");
            return none();
        }
        else if (menu->addon_tab == FOREVER_ADDON_ZIPS)
        {
            addon_working(menu, "Reading the ZIP file...");
            snprintf(menu->addon_zip_asked, sizeof(menu->addon_zip_asked), "%s", row->key);
            return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_INSPECT_ZIP, row->key);
        }
        else
            copy_status(menu, "Details for the selected addon are shown below.");
        return none();
    }
    if (menu->page != FOREVER_MENU_MAIN) return none();
    if (menu->voice_downloading && menu->selected != FOREVER_MENU_CLOSE &&
        menu->selected != FOREVER_MENU_EXIT) return none();
    switch (menu->selected)
    {
    case FOREVER_MENU_FRAME_GENERATION:
        return (struct forever_menu_result){
            .command = FOREVER_MENU_COMMAND_SET_FRAME_GENERATION,
            .enabled = menu->values.frame_generation == FOREVER_FG_OFF ? FOREVER_FG_ON :
                                                                          FOREVER_FG_OFF};
    case FOREVER_MENU_HDR:
        return (struct forever_menu_result){
            .command = FOREVER_MENU_COMMAND_SET_HDR, .enabled = !menu->values.hdr};
    case FOREVER_MENU_HUD:
        return (struct forever_menu_result){
            .command = FOREVER_MENU_COMMAND_SET_HUD, .enabled = !menu->values.hud};
    case FOREVER_MENU_INVERT_SCROLL:
        return (struct forever_menu_result){
            .command = FOREVER_MENU_COMMAND_SET_INVERT_SCROLL, .enabled = !menu->values.invert_scroll};
    case FOREVER_MENU_TOUCHPAD_MOUSE:
        return (struct forever_menu_result){
            .command = FOREVER_MENU_COMMAND_SET_TOUCHPAD_MOUSE, .enabled = !menu->values.touchpad_mouse};
    case FOREVER_MENU_VOICE:
        if (menu->voice_downloading) return none();
        return (struct forever_menu_result){
            .command = FOREVER_MENU_COMMAND_SET_VOICE, .enabled = !menu->values.voice};
    case FOREVER_MENU_VOICE_LANGUAGE:
        return (struct forever_menu_result){
            .command = FOREVER_MENU_COMMAND_SET_VOICE_LANGUAGE, .enabled = !menu->values.voice_english};
    case FOREVER_MENU_ADDONS:
        menu->page = FOREVER_MENU_ADDON_PAGE;
        menu->addon_query[0] = 0;
        menu->addon_typing = 0;
        show_tab(menu, FOREVER_ADDON_INSTALLED);
        addon_working(menu, "Starting the addon service...");
        return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_OPEN, NULL);
    case FOREVER_MENU_CLOSE:
        return (struct forever_menu_result){.command = FOREVER_MENU_COMMAND_CLOSE};
    case FOREVER_MENU_RESET_SETTINGS:
    case FOREVER_MENU_REINSTALL:
    case FOREVER_MENU_UNINSTALL:
    case FOREVER_MENU_EXIT:
        for (size_t i = 0; i < sizeof(confirmations) / sizeof(confirmations[0]); i++)
            if (confirmations[i].item == menu->selected) menu->page = confirmations[i].page;
        menu->confirmation_selected = 0;
        return none();
    }
    return none();
}

struct forever_menu_result forever_menu_addon_button(
    struct forever_menu_state *menu, enum forever_addon_button button)
{
    const struct forever_addon_row *row;
    if (menu->page != FOREVER_MENU_ADDON_PAGE) return none();
    row = selected_addon(menu);
    if (button == FOREVER_ADDON_LEFT || button == FOREVER_ADDON_RIGHT)
    {
        show_tab(menu, (enum forever_addon_tab)(
            (menu->addon_tab + (button == FOREVER_ADDON_RIGHT ? 1 : FOREVER_ADDON_TAB_COUNT - 1)) %
            FOREVER_ADDON_TAB_COUNT));
        if (!menu->addon_loading) menu->status[0] = 0;
        /* Files are copied while the console runs. */
        return menu->addon_tab == FOREVER_ADDON_ZIPS ?
            addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS, NULL) : none();
    }
    if (button == FOREVER_ADDON_SQUARE && menu->addon_tab == FOREVER_ADDON_FIND)
    {
        menu->addon_sort_downloads = !menu->addon_sort_downloads;
        sort_catalog(menu);
        rebuild_view(menu, 0);
        if (!menu->addon_loading)
            copy_status(menu, menu->addon_sort_downloads ?
                        "Sorted by downloads." : "Sorted by name.");
        return none();
    }
    if (menu->addon_loading) return none();
    switch (button)
    {
    case FOREVER_ADDON_L2:
    case FOREVER_ADDON_R2:
    {
        size_t count = menu->addon_channel_count;
        if (count < 2) return none();
        menu->addon_channel = (menu->addon_channel +
            (button == FOREVER_ADDON_R2 ? 1 : count - 1)) % count;
        forget_lists(menu);
        addon_working(menu, "Switching WoW version...");
        return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_REFRESH, NULL);
    }
    case FOREVER_ADDON_SQUARE:
        if (menu->addon_tab == FOREVER_ADDON_ZIPS)
            return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_LIST_ZIPS, NULL);
        if (row && (menu->addon_tab == FOREVER_ADDON_INSTALLED ||
                    menu->addon_tab == FOREVER_ADDON_UPDATES) &&
            row->update_available)
        {
            addon_working(menu, "Updating addon...");
            return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_UPDATE, row->key);
        }
        copy_status(menu, "No update is available for the selected addon.");
        return none();
    case FOREVER_ADDON_TRIANGLE:
        if (menu->addon_tab == FOREVER_ADDON_INSTALLED ||
            menu->addon_tab == FOREVER_ADDON_UPDATES)
        {
            int checking;
            if (!updates_count(menu, &checking) && !checking)
            {
                copy_status(menu, no_updates(menu));
                return none();
            }
            addon_working(menu, "Updating all addons...");
            return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_UPDATE_ALL, NULL);
        }
        return none();
    case FOREVER_ADDON_R3:
        if (row && row->usb)
            copy_status(menu, "The launcher does not delete files on a USB drive.");
        else if (row && menu->addon_tab != FOREVER_ADDON_FIND)
        {
            ask(menu, menu->addon_tab == FOREVER_ADDON_ZIPS ? FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP :
                      FOREVER_MENU_COMMAND_ADDONS_REMOVE, row);
            /* As for a ZIP: what was agreed to, then what it is about. */
            snprintf(menu->addon_confirm.key, sizeof(menu->addon_confirm.key), "%s|%.*s", row->removal,
                     (int)(sizeof(row->key) - sizeof(row->removal) - 1), row->key);
        }
        return none();
    default:
        return none();
    }
}

static int on_addon_page(const struct forever_menu_state *menu)
{
    return menu->page == FOREVER_MENU_ADDON_PAGE || menu->page == FOREVER_MENU_ADDON_CONFIRM ||
           menu->page == FOREVER_MENU_WAGO_KEY;
}

void forever_menu_addon_snapshot(
    struct forever_menu_state *menu, const struct forever_addon_snapshot *snapshot)
{
    struct forever_addon_row *rows;
    enum forever_addon_tab tab;
    size_t capacity;
    if (!snapshot || !on_addon_page(menu)) return;
    menu->wago_status = snapshot->wago_status;
    if (snapshot->channel_count)
    {
        menu->addon_channel_count = snapshot->channel_count < FOREVER_ADDON_CHANNELS ?
            snapshot->channel_count : FOREVER_ADDON_CHANNELS;
        memcpy(menu->addon_channels, snapshot->channels,
               menu->addon_channel_count * sizeof(menu->addon_channels[0]));
        menu->addon_channel = snapshot->channel < menu->addon_channel_count ? snapshot->channel : 0;
        /* Another WoW, or one that moved, was shown before. */
        if (strcmp(menu->addon_lists_path, menu->addon_channels[menu->addon_channel].path))
        {
            forget_lists(menu);
            snprintf(menu->addon_lists_path, sizeof(menu->addon_lists_path), "%s",
                     menu->addon_channels[menu->addon_channel].path);
        }
    }
    tab = list_of(snapshot->tab);
    rows = tab_rows(menu, tab, &capacity);
    menu->addon_lists[tab].loaded = 1;
    /* Nothing may be done on the word of an earlier run. */
    if (snapshot->failed && menu->addon_lists[tab].saved) menu->addon_lists[tab].count = 0;
    menu->addon_lists[tab].saved = snapshot->saved;
    if (snapshot->failed)
    {
        /* What is shown is still the best known. */
        if (!menu->addon_lists[tab].count || tab == FOREVER_ADDON_INSTALLED)
            snprintf(menu->addon_lists[tab].notice, sizeof(menu->addon_lists[tab].notice),
                     "%s", snapshot->notice);
        for (size_t i = 0; tab == FOREVER_ADDON_INSTALLED && i < menu->addon_lists[tab].count; i++)
            if (rows[i].checking)
            {
                rows[i].checking = 0;
                rows[i].check_failed = 1;
                snprintf(rows[i].status, sizeof(rows[i].status), "check failed");
            }
        rebuild_view(menu, 0);
        goto finish;
    }
    menu->addon_lists[tab].count = snapshot->count < capacity ? snapshot->count : capacity;
    snprintf(menu->addon_lists[tab].notice, sizeof(menu->addon_lists[tab].notice), "%s", snapshot->notice);
    if (tab == list_of(menu->addon_tab))
    {
        /* The selection is found again by its key: read it before the copy. */
        static struct forever_addon_row kept;
        const struct forever_addon_row *selected = selected_addon(menu);
        size_t position = nothing_listed(menu) ? 0 : menu->addon_selected;
        int on_wago = wago_row(menu) && !nothing_listed(menu) && position == menu->addon_count;
        if (selected) kept = *selected;
        memcpy(rows, snapshot->rows, menu->addon_lists[tab].count * sizeof(rows[0]));
        if (tab == FOREVER_ADDON_FIND) sort_catalog(menu);
        rebuild_view(menu, 1);
        menu->addon_selected = on_wago ? menu->addon_count :
            position < menu->addon_count ? position : menu->addon_count ? menu->addon_count - 1 : 0;
        for (size_t i = 0; selected && i < menu->addon_count; i++)
            if (!strcmp(forever_menu_addon_row(menu, i)->key, kept.key)) { menu->addon_selected = i; break; }
        if (!on_wago)
        {
            settle_selection(menu);
            addon_selection_visible(menu);
        }
    }
    else
    {
        memcpy(rows, snapshot->rows, menu->addon_lists[tab].count * sizeof(rows[0]));
        if (tab == FOREVER_ADDON_FIND) sort_catalog(menu);
    }
finish:
    /* The row of the key may have come or gone, whichever list this is. */
    if (!wago_row(menu)) settle_selection(menu);
    addon_selection_visible(menu);
    if (!snapshot->partial && menu->addon_loading)
    {
        menu->addon_loading = 0;
        menu->status[0] = 0;
    }
    /* A list that loads by itself does not speak over what the user waits for. */
    if (snapshot->message[0] && !menu->addon_loading) copy_status(menu, snapshot->message);
}

void forever_menu_addon_zip(struct forever_menu_state *menu, const struct forever_addon_zip *zip)
{
    struct forever_addon_row row = {0};
    const char *file = strchr(zip->key, '|');
    if (!on_addon_page(menu)) return;
    menu->addon_loading = 0;
    menu->status[0] = 0;
    if (menu->page != FOREVER_MENU_ADDON_PAGE || menu->addon_tab != FOREVER_ADDON_ZIPS ||
        !file || strcmp(file + 1, menu->addon_zip_asked)) return;
    menu->addon_zip_asked[0] = 0;
    if (!zip->supported)
    {
        copy_status(menu, zip->note);
        return;
    }
    menu->addon_zip = *zip;
    snprintf(row.key, sizeof(row.key), "%s", zip->key);
    snprintf(row.name, sizeof(row.name), "%s", zip->title);
    ask(menu, FOREVER_MENU_COMMAND_ADDONS_INSTALL_ZIP, &row);
}

void forever_menu_addon_error(struct forever_menu_state *menu, const char *text)
{
    if (!on_addon_page(menu)) return;
    menu->addon_loading = 0;
    if (text && !strcmp(text, "Wago rejected this key."))
    {
        menu->wago_status = FOREVER_WAGO_REJECTED;
        addon_selection_visible(menu);
    }
    copy_status(menu, text && *text ? text : "The addon operation failed.");
}

void forever_menu_addon_progress(struct forever_menu_state *menu, const char *text)
{
    if (!menu->addon_loading || !on_addon_page(menu)) return;
    copy_status(menu, text);
}

int forever_menu_addon_pause(struct forever_menu_state *menu, const char *text)
{
    if (!on_addon_page(menu)) return 0;
    menu->addon_loading = menu->addon_typing = 0;
    forever_menu_notice(menu, text);
    return 1;
}

static size_t utf8_size(const unsigned char *text, size_t available)
{
    if (!available) return 0;
    if (text[0] < 0x80) return 1;
    if ((text[0] & 0xe0) == 0xc0 && available >= 2 &&
        (text[1] & 0xc0) == 0x80) return 2;
    if ((text[0] & 0xf0) == 0xe0 && available >= 3 &&
        (text[1] & 0xc0) == 0x80 && (text[2] & 0xc0) == 0x80) return 3;
    if ((text[0] & 0xf8) == 0xf0 && available >= 4 &&
        (text[1] & 0xc0) == 0x80 && (text[2] & 0xc0) == 0x80 &&
        (text[3] & 0xc0) == 0x80) return 4;
    return 0;
}

static void normalize_query(const char *input, char output[FOREVER_ADDON_QUERY_BYTES])
{
    const unsigned char *text = (const unsigned char *)(input ? input : "");
    size_t input_length = strlen((const char *)text), source = 0, used = 0;
    while (source < input_length && used < FOREVER_ADDON_QUERY_BYTES - 1)
    {
        size_t bytes = utf8_size(text + source, input_length - source);
        if (!bytes) { source++; continue; }
        if (text[source] < 0x20 || text[source] == 0x7f) { source += bytes; continue; }
        if (used + bytes > FOREVER_ADDON_QUERY_BYTES - 1) break;
        memcpy(output + used, text + source, bytes);
        used += bytes;
        source += bytes;
    }
    output[used] = 0;
}

int forever_menu_find_set_query(struct forever_menu_state *menu, const char *query)
{
    char normalized[FOREVER_ADDON_QUERY_BYTES];
    if (!menu || menu->page != FOREVER_MENU_ADDON_PAGE ||
        menu->addon_tab != FOREVER_ADDON_FIND) return 0;
    normalize_query(query, normalized);
    if (!strcmp(menu->addon_query, normalized)) return 0;
    menu->addon_suite[0] = 0;
    memcpy(menu->addon_query, normalized, sizeof(menu->addon_query));
    rebuild_view(menu, 1);
    menu->addon_scroll = 0; /* the text being typed stays visible */
    if (!menu->addon_loading) menu->status[0] = 0;
    return 1;
}

int forever_menu_find_append(struct forever_menu_state *menu, const char *text)
{
    char combined[FOREVER_ADDON_QUERY_BYTES * 2];
    if (!menu || !text) return 0;
    snprintf(combined, sizeof(combined), "%s%s", menu->addon_query, text);
    return forever_menu_find_set_query(menu, combined);
}

int forever_menu_find_backspace(struct forever_menu_state *menu)
{
    char query[FOREVER_ADDON_QUERY_BYTES];
    size_t length;
    if (!menu || !menu->addon_query[0]) return 0;
    memcpy(query, menu->addon_query, sizeof(query));
    length = strlen(query);
    do length--; while (length && ((unsigned char)query[length] & 0xc0) == 0x80);
    query[length] = 0;
    return forever_menu_find_set_query(menu, query);
}

/* The keyboard already filtered live as it typed (main.c); a cancel keeps that
 * query, and a confirm applies the final text. */
void forever_menu_find_ime(struct forever_menu_state *menu, const char *text, int accepted)
{
    if (accepted) forever_menu_find_set_query(menu, text);
}

static int ascii_prefix(const char *text, const char *prefix)
{
    while (*prefix)
    {
        if (!*text || !ascii_equal((unsigned char)*text, (unsigned char)*prefix)) return 0;
        text++;
        prefix++;
    }
    return 1;
}

static int repo_character(unsigned char character)
{
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') ||
           character == '.' || character == '_' || character == '-';
}

static int github_owner_character(unsigned char character)
{
    return repo_character(character) && character != '.' && character != '_';
}

static int github_input_error(char *error, size_t error_size)
{
    if (error && error_size)
        snprintf(error, error_size,
                 "Enter owner/repo or a github.com/owner/repo link.");
    return -1;
}

int forever_menu_github_repo(const char *input, char *repo, size_t repo_size,
                             char *error, size_t error_size)
{
    static const char github[] = "https://github.com/";
    static const char github_www[] = "https://www.github.com/";
    static const char github_bare[] = "github.com/";
    const char *path, *owner, *repository, *after;
    size_t owner_length, repository_length;
    int url = 0;
    if (!input || !repo || !repo_size || !*input)
        return github_input_error(error, error_size);
    if (ascii_prefix(input, github_www))
    {
        path = input + sizeof(github_www) - 1;
        url = 1;
    }
    else if (ascii_prefix(input, github))
    {
        path = input + sizeof(github) - 1;
        url = 1;
    }
    else if (ascii_prefix(input, github_bare))
    {
        path = input + sizeof(github_bare) - 1;
        url = 1;
    }
    else
    {
        if (strstr(input, "://")) return github_input_error(error, error_size);
        path = input;
    }
    owner = path;
    after = strchr(owner, '/');
    if (!after) return github_input_error(error, error_size);
    owner_length = (size_t)(after - owner);
    repository = after + 1;
    after = strchr(repository, '/');
    repository_length = url ? strcspn(repository, "/?#") :
        after ? (size_t)(after - repository) : strlen(repository);
    if (repository_length >= 4 &&
        repository[repository_length - 4] == '.' &&
        ascii_equal((unsigned char)repository[repository_length - 3], 'g') &&
        ascii_equal((unsigned char)repository[repository_length - 2], 'i') &&
        ascii_equal((unsigned char)repository[repository_length - 1], 't'))
        repository_length -= 4;
    if (!owner_length || owner_length > 100 ||
        !repository_length || repository_length > 100)
        return github_input_error(error, error_size);
    for (size_t i = 0; i < owner_length; i++)
        if (!github_owner_character((unsigned char)owner[i]))
            return github_input_error(error, error_size);
    for (size_t i = 0; i < repository_length; i++)
        if (!repo_character((unsigned char)repository[i]))
            return github_input_error(error, error_size);
    if (after && !url && after[1]) return github_input_error(error, error_size);
    if (owner_length + 1 + repository_length >= repo_size)
        return github_input_error(error, error_size);
    memcpy(repo, owner, owner_length);
    repo[owner_length] = '/';
    memcpy(repo + owner_length + 1, repository, repository_length);
    repo[owner_length + 1 + repository_length] = 0;
    if (error && error_size) error[0] = 0;
    return 0;
}

struct forever_menu_result forever_menu_back(struct forever_menu_state *menu)
{
    const struct confirmation *question = confirmation_page(menu);
    if (menu->page == FOREVER_MENU_WAGO_KEY)
    {
        menu->page = FOREVER_MENU_ADDON_PAGE;
        return none();
    }
    if (menu->page == FOREVER_MENU_ADDON_CONFIRM)
    {
        menu->page = FOREVER_MENU_ADDON_PAGE;
        menu->addon_confirmation = FOREVER_MENU_COMMAND_NONE;
        menu->confirmation_selected = 0;
        return none();
    }
    if (menu->page == FOREVER_MENU_ADDON_PAGE)
    {
        if (menu->addon_suite[0])
        {
            leave_suite(menu);
            if (!menu->addon_loading) menu->status[0] = 0;
            return none();
        }
        if (menu->addon_tab == FOREVER_ADDON_FIND && menu->addon_query[0] &&
            forever_menu_find_set_query(menu, ""))
            return none();
        menu->page = FOREVER_MENU_MAIN;
        menu->selected = FOREVER_MENU_ADDONS;
        copy_status(menu, menu->addon_loading ? "Finishing addon changes..." : "");
        menu->addon_loading = menu->addon_typing = 0;
        return addon_result(menu, FOREVER_MENU_COMMAND_ADDONS_CLOSE, NULL);
    }
    if (question)
    {
        menu->page = FOREVER_MENU_MAIN;
        menu->selected = question->item;
        return none();
    }
    if (menu->page == FOREVER_MENU_MAIN || menu->page == FOREVER_MENU_NOTICE)
        return (struct forever_menu_result){.command = FOREVER_MENU_COMMAND_CLOSE};
    return none();
}

struct forever_menu_result forever_menu_click_line(struct forever_menu_state *menu, int line)
{
    if (menu->page == FOREVER_MENU_WAGO_KEY)
    {
        if (line < 4 || line > 6) return none();
        menu->wago_choice = line - 4;
        return forever_menu_select(menu);
    }
    if (menu->page == FOREVER_MENU_MAIN)
    {
        switch (line)
        {
        case FOREVER_MENU_LINE_FRAME_GENERATION: menu->selected = FOREVER_MENU_FRAME_GENERATION; break;
        case FOREVER_MENU_LINE_HDR: menu->selected = FOREVER_MENU_HDR; break;
        case FOREVER_MENU_LINE_HUD: menu->selected = FOREVER_MENU_HUD; break;
        case FOREVER_MENU_LINE_INVERT_SCROLL: menu->selected = FOREVER_MENU_INVERT_SCROLL; break;
        case FOREVER_MENU_LINE_TOUCHPAD_MOUSE: menu->selected = FOREVER_MENU_TOUCHPAD_MOUSE; break;
        case FOREVER_MENU_LINE_VOICE: menu->selected = FOREVER_MENU_VOICE; break;
        case FOREVER_MENU_LINE_VOICE_LANGUAGE: menu->selected = FOREVER_MENU_VOICE_LANGUAGE; break;
        case FOREVER_MENU_LINE_ADDONS: menu->selected = FOREVER_MENU_ADDONS; break;
        case FOREVER_MENU_LINE_RESET_SETTINGS: menu->selected = FOREVER_MENU_RESET_SETTINGS; break;
        case FOREVER_MENU_LINE_REINSTALL: menu->selected = FOREVER_MENU_REINSTALL; break;
        case FOREVER_MENU_LINE_UNINSTALL: menu->selected = FOREVER_MENU_UNINSTALL; break;
        case FOREVER_MENU_LINE_CLOSE: menu->selected = FOREVER_MENU_CLOSE; break;
        case FOREVER_MENU_LINE_EXIT: menu->selected = FOREVER_MENU_EXIT; break;
        default: return none();
        }
        return forever_menu_select(menu);
    }
    if (menu->page == FOREVER_MENU_ADDON_PAGE)
    {
        if (line == FOREVER_MENU_LINE_WAGO && wago_row(menu))
        {
            menu->addon_selected = menu->addon_count;
            return forever_menu_select(menu);
        }
        if (line == FOREVER_MENU_LINE_ADDON_TABS)
            return forever_menu_addon_button(menu, FOREVER_ADDON_RIGHT);
        if (line >= FOREVER_MENU_LINE_ADDON_FIRST &&
            line <= FOREVER_MENU_LINE_ADDON_LAST)
        {
            size_t selected = menu->addon_scroll +
                (size_t)(line - FOREVER_MENU_LINE_ADDON_FIRST);
            if (selected >= menu->addon_count || section_at(menu, selected)) return none();
            menu->addon_selected = selected;
            menu->status[0] = 0;
            return forever_menu_select(menu);
        }
        return none();
    }
    if (confirmation_page(menu) || menu->page == FOREVER_MENU_ADDON_CONFIRM)
    {
        if (line == FOREVER_MENU_LINE_CANCEL) menu->confirmation_selected = 0;
        else if (line == FOREVER_MENU_LINE_CONFIRM) menu->confirmation_selected = 1;
        else return none();
        return forever_menu_select(menu);
    }
    return none();
}

int forever_menu_click_guarded(const struct forever_menu_state *menu, unsigned long long shown_us)
{
    return (confirmation_page(menu) || menu->page == FOREVER_MENU_ADDON_CONFIRM ||
            (menu->page == FOREVER_MENU_ADDON_PAGE && menu->addon_suite[0])) &&
           shown_us < FOREVER_MENU_CLICK_GUARD_US;
}

void forever_menu_commit(struct forever_menu_state *menu, enum forever_menu_command command, int enabled)
{
    switch (command)
    {
    case FOREVER_MENU_COMMAND_SET_FRAME_GENERATION:
        menu->values.frame_generation = enabled ? FOREVER_FG_ON : FOREVER_FG_OFF;
        break;
    case FOREVER_MENU_COMMAND_SET_HDR: menu->values.hdr = !!enabled; break;
    case FOREVER_MENU_COMMAND_SET_HUD: menu->values.hud = !!enabled; break;
    case FOREVER_MENU_COMMAND_SET_INVERT_SCROLL: menu->values.invert_scroll = !!enabled; break;
    case FOREVER_MENU_COMMAND_SET_TOUCHPAD_MOUSE: menu->values.touchpad_mouse = !!enabled; break;
    case FOREVER_MENU_COMMAND_SET_VOICE: menu->values.voice = !!enabled; break;
    case FOREVER_MENU_COMMAND_SET_VOICE_LANGUAGE: menu->values.voice_english = !!enabled; break;
    default: return;
    }
    menu->status[0] = 0;
}

void forever_menu_status(struct forever_menu_state *menu, const char *text)
{
    copy_status(menu, text);
}

void forever_menu_progress(struct forever_menu_state *menu, const char *text)
{
    menu->page = FOREVER_MENU_PROGRESS;
    copy_status(menu, text);
}

void forever_menu_notice(struct forever_menu_state *menu, const char *text)
{
    menu->page = FOREVER_MENU_NOTICE;
    copy_status(menu, text);
}

void forever_menu_close(struct forever_menu_state *menu)
{
    menu->page = FOREVER_MENU_CLOSED;
    menu->status[0] = 0;
}

static const char *mark(int selected)
{
    return selected ? ">" : " ";
}

static const char *frame_generation_name(enum forever_frame_generation value)
{
    if (value == FOREVER_FG_AUTO) return "Auto";
    return value == FOREVER_FG_ON ? "On" : "Off";
}

struct text_writer
{
    char *text;
    size_t size, used;
};

static void append(struct text_writer *writer, const char *format, ...)
{
    int length;
    va_list arguments;
    if (writer->used >= writer->size) return;
    va_start(arguments, format);
    length = vsnprintf(writer->text + writer->used, writer->size - writer->used,
                       format, arguments);
    va_end(arguments);
    if (length < 0) return;
    if ((size_t)length >= writer->size - writer->used)
        writer->used = writer->size - 1;
    else
        writer->used += (size_t)length;
}

static const char *addon_tab_name(enum forever_addon_tab tab)
{
    static const char *const names[] = {"Installed", "Updates", "Find", "ZIP files"};
    return (unsigned)tab < FOREVER_ADDON_TAB_COUNT ? names[tab] : "Installed";
}

/* The end of the text, where the typing happens. */
static const char *query_tail(const char *text, size_t characters)
{
    const char *at = text + strlen(text);
    while (at > text && characters)
    {
        at--;
        if (((unsigned char)*at & 0xc0) != 0x80) characters--;
    }
    return at;
}

/* The keyboard covers the right half of the page: what is typed stays left. */
static void render_search(const struct forever_menu_state *menu, struct text_writer *writer, int selected)
{
    char found[32];
    const char *tail = query_tail(menu->addon_query, menu->addon_typing ? 24 : 44);
    snprintf(found, sizeof(found), "%zu found", menu->addon_match_count);
    if (!menu->addon_match_count && menu->addon_count > 1) snprintf(found, sizeof(found), "GitHub link");
    if (!menu->addon_query[0] && !menu->addon_typing)
        append(writer, "%s Search or add from GitHub\tName or link\n", mark(selected));
    else
        append(writer, "%s Search: %s%s%s\t%s\n", mark(selected),
               tail == menu->addon_query ? "" : "\xe2\x80\xa6", tail,
               menu->addon_typing ? "|" : "", found);
}

static void render_empty(const struct forever_menu_state *menu, struct text_writer *writer)
{
    const char *notice = menu->addon_lists[list_of(menu->addon_tab)].notice;
    if (!menu->addon_lists[list_of(menu->addon_tab)].loaded)
        append(writer, "Loading...");
    else if (menu->addon_tab == FOREVER_ADDON_FIND)
    {
        if (menu->addon_suite[0]) return;
        if (notice[0]) append(writer, "%s", notice);
        else if (menu->addon_query[0] && menu->addon_count == 1)
            append(writer, "No addons match \"%s\"", query_tail(menu->addon_query, 48));
    }
    else if (menu->addon_tab == FOREVER_ADDON_ZIPS)
    {
        if (notice[0]) append(writer, "%s", notice);
        else if (nothing_listed(menu)) append(writer, "Press Square after copying or connecting the drive.");
    }
    else if (menu->addon_count) return;
    else if (menu->addon_tab == FOREVER_ADDON_UPDATES)
    {
        int checking;
        updates_count(menu, &checking);
        append(writer, "%s", notice[0] ? notice :
               checking ? "Checking for updates..." : no_updates(menu));
    }
    else
        append(writer, "%s", notice[0] ? notice : menu->addon_tab == FOREVER_ADDON_INSTALLED ?
               "No addons are installed." : "There is nothing here.");
}

static void render_addons(const struct forever_menu_state *menu, char *text, size_t size)
{
    struct text_writer writer = {text, size, 0};
    const struct forever_addon_row *selected = selected_addon(menu);
    const char *channel = menu->addon_channel < menu->addon_channel_count ?
        menu->addon_channels[menu->addon_channel].label : "Detecting installed WoW channels";
    size_t updates = updates_count(menu, NULL);
    append(&writer, " Addons \xe2\x80\x94 %s\n", channel);
    append(&writer, " ---------------------------------------------\n ");
    for (int tab = 0; tab < FOREVER_ADDON_TAB_COUNT; tab++)
    {
        int open = (unsigned)menu->addon_tab == (unsigned)tab;
        append(&writer, "%s%s%s", tab ? "   " : "", open ? "[" : "",
               addon_tab_name((enum forever_addon_tab)tab));
        if (tab == FOREVER_ADDON_UPDATES && updates) append(&writer, " (%zu)", updates);
        append(&writer, "%s", open ? "]" : "");
    }
    append(&writer, "\tL1/R1\n ---------------------------------------------\n");
    for (size_t visible = 0; visible < visible_rows(menu); visible++)
    {
        size_t index = menu->addon_scroll + visible;
        const struct forever_addon_row *row = forever_menu_addon_row(menu, index);
        if (find_special(row, "menu:search"))
            render_search(menu, &writer, index == menu->addon_selected);
        else if (section_at(menu, index))
            append(&writer, "= %s\t%s\n", row->name, row->status);
        else if (row)
        {
            char downloads[48];
            const char *status = row->curse_only ? "CurseForge only" : row->status;
            if (menu->addon_tab == FOREVER_ADDON_FIND && row->installable &&
                !row->curse_only && row->downloads)
            {
                snprintf(downloads, sizeof(downloads), "%llu downloads", row->downloads);
                status = downloads;
            }
            if (menu->addon_tab == FOREVER_ADDON_FIND && row->modules && !menu->addon_suite[0])
            {
                snprintf(downloads, sizeof(downloads), "%u modules", row->modules);
                status = downloads;
            }
            append(&writer, "%s %s\t%s\n", mark(index == menu->addon_selected),
                   row->name, status);
        }
        else
            append(&writer, "  \n");
    }
    if (wago_row(menu))
    {
        static const char *const states[] = {"not set", "set", "set (not checked)", "rejected"};
        unsigned state = (unsigned)menu->wago_status;
        append(&writer, "%s Wago key\t%s\n", mark(menu->addon_selected == menu->addon_count),
               state < sizeof(states) / sizeof(states[0]) ? states[state] : states[0]);
    }
    if (selected && !find_special(selected, "menu:search"))
    {
        append(&writer, " ---------------------------------------------\n");
        append(&writer, " %s\n", selected->description[0] ?
               selected->description : "No description is available.");
        if (menu->addon_tab != FOREVER_ADDON_ZIPS)
        {
            append(&writer, " Version\t%s\n", selected->version[0] ? selected->version : "Unknown");
            append(&writer, " Source\t%s\n", selected->source[0] ? selected->source : "Unknown");
            append(&writer, " Last update\t%s\n",
                   selected->updated[0] ? selected->updated : "Unknown");
        }
    }
    if (menu->addon_tab == FOREVER_ADDON_ZIPS)
    {
        if (!selected) append(&writer, " ---------------------------------------------\n");
        append(&writer, " Copy ZIPs by FTP to\t/data/forever/prefix/drive_c/Forever/Addons/ZIP\n"
                        " Or to a USB drive\tMain folder, not a subfolder\n");
    }
    append(&writer, " \n ");
    if (menu->status[0]) append(&writer, "%s", menu->status);
    else render_empty(menu, &writer);
}

/* A file name in which nothing looks like something else: the font has little
 * more than ASCII, and spaces in front are not drawn, also not where a long
 * name goes on in the next row. */
static void exact_name(const char *name, char *text, size_t size)
{
    struct text_writer writer = {text, size, 0};
    const unsigned char *at = (const unsigned char *)name;
    /* A row holds more than 32 characters, but not of those that are spelled out. */
    int plain = strlen(name) <= 32 && *name != ' ' && *name != '>' && !strstr(name, "  ");
    for (const unsigned char *c = at; *c; c++) if (*c < ' ' || *c >= 0x7f || *c == '<') plain = 0;
    if (size) text[0] = 0;
    while (*at)
    {
        size_t bytes = utf8_size(at, strlen((const char *)at));
        unsigned codepoint = bytes == 2 ? (at[0] & 0x1fu) : bytes == 3 ? (at[0] & 0x0fu) : at[0] & 0x07u;
        if (bytes == 1 && *at > ' ' && *at < 0x7f && *at != '<' &&
            (*at != '>' || at != (const unsigned char *)name)) append(&writer, "%c", *at);
        else if (bytes == 1 && *at == ' ' && plain) append(&writer, " ");
        else if (bytes <= 1) append(&writer, "<%02X>", *at);
        else
        {
            for (size_t i = 1; i < bytes; i++) codepoint = codepoint << 6 | (at[i] & 0x3fu);
            append(&writer, "<%04X>", codepoint);
        }
        at += bytes ? bytes : 1;
    }
}

void forever_menu_render(const struct forever_menu_state *menu, char *text, size_t size)
{
    if (!size) return;
    text[0] = 0;
    if (menu->page == FOREVER_MENU_CLOSED) return;
    if (menu->page == FOREVER_MENU_MAIN)
    {
        snprintf(text, size,
                 " Forever Launcher " FOREVER_VERSION "\n"
                 " ---------------------------------------------\n"
                 "%s Addons\tManage\n"
                 " ---------------------------------------------\n"
                 "%s Frame generation\t%s\n"
                 "%s HDR\t%s\n"
                 "%s Performance overlay\t%s\n"
                 "%s Invert mouse scroll\t%s\n"
                 "%s Touchpad mouse in WoW\t%s\n"
                 "%s Voice-to-Text\t%s\n"
                 "%s Voice language\t%s\n"
                 " ---------------------------------------------\n"
                 "%s Reset all settings\n"
                 "%s Reinstall Battle.net\n"
                 "%s Uninstall Battle.net\n"
                 " ---------------------------------------------\n"
                 "%s Close\n"
                 "%s Exit Battle.net\n"
                 "\n%s",
                 mark(menu->selected == FOREVER_MENU_ADDONS),
                 mark(menu->selected == FOREVER_MENU_FRAME_GENERATION),
                 frame_generation_name(menu->values.frame_generation),
                 mark(menu->selected == FOREVER_MENU_HDR), menu->values.hdr ? "On" : "Off",
                 mark(menu->selected == FOREVER_MENU_HUD), menu->values.hud ? "On" : "Off",
                 mark(menu->selected == FOREVER_MENU_INVERT_SCROLL),
                 menu->values.invert_scroll ? "On" : "Off",
                 mark(menu->selected == FOREVER_MENU_TOUCHPAD_MOUSE),
                 menu->values.touchpad_mouse ? "On" : "Off",
                 mark(menu->selected == FOREVER_MENU_VOICE), menu->values.voice ? "On" : "Off",
                 mark(menu->selected == FOREVER_MENU_VOICE_LANGUAGE),
                 menu->values.voice_english ? "English" : "Auto",
                 mark(menu->selected == FOREVER_MENU_RESET_SETTINGS),
                 mark(menu->selected == FOREVER_MENU_REINSTALL),
                 mark(menu->selected == FOREVER_MENU_UNINSTALL),
                 mark(menu->selected == FOREVER_MENU_CLOSE),
                 mark(menu->selected == FOREVER_MENU_EXIT), menu->status);
        return;
    }
    if (menu->page == FOREVER_MENU_ADDON_PAGE)
    {
        render_addons(menu, text, size);
        return;
    }
    if (menu->page == FOREVER_MENU_WAGO_KEY)
    {
        snprintf(text, size,
                 " Wago key\n"
                 " ---------------------------------------------\n"
                 " Wago Patreon supporters get a key: addons.wago.io/patreon\n"
                 "\n"
                 "%s Type key\n"
                 "%s Read from file\n"
                 "%s Remove key\n"
                 "\n"
                 " File: C:\\Forever\\Addons\\wago-key.txt\n",
                 mark(menu->wago_choice == 0), mark(menu->wago_choice == 1),
                 mark(menu->wago_choice == 2));
        return;
    }
    if (menu->page == FOREVER_MENU_ADDON_CONFIRM)
    {
        int removing = menu->addon_confirmation == FOREVER_MENU_COMMAND_ADDONS_REMOVE;
        int zip = menu->addon_confirmation == FOREVER_MENU_COMMAND_ADDONS_INSTALL_ZIP;
        int file = menu->addon_confirmation == FOREVER_MENU_COMMAND_ADDONS_DELETE_ZIP;
        /* The whole name, which may be longer than a row. "usb0:" cannot begin
         * the name of a file in the PS5 folder. */
        const char *key = zip || file ? strchr(menu->addon_confirm.key, '|') + 1 : "";
        int usb = zip && !strncmp(key, "usb", 3) && key[3] && key[4] == ':';
        char name[8 * FOREVER_ADDON_KEY_BYTES];
        char stays[96] = "Your settings for it stay.";
        exact_name(key, name, sizeof(name));
        if (menu->addon_confirm.modules == 1)
            snprintf(stays, sizeof(stays), "Its module is removed too. Your settings stay.");
        else if (menu->addon_confirm.modules)
            snprintf(stays, sizeof(stays), "Its %u modules are removed too. Your settings stay.",
                     menu->addon_confirm.modules);
        snprintf(text, size,
                 " %s?\n"
                 " ---------------------------------------------\n"
                 " %s%s%s\n"
                 " %s\n"
                 " %s%s\n"
                 " %s\n"
                 "\n"
                 "%s Cancel\n"
                 "%s %s\n",
                 removing ? "Remove addon" : file ? "Delete ZIP file" : "Install from ZIP",
                 file ? name : menu->addon_confirm.name, zip && menu->addon_zip.version[0] ? " " : "",
                 zip ? menu->addon_zip.version : "",
                 zip ? menu->addon_zip.note : file ? "Only the ZIP file is deleted. An installed addon stays." : stays,
                 /* Always as many lines, which are clicked by their number. */
                 usb ? "File on " : zip ? "File: " : file ? "This cannot be undone." : "Changes load the next time WoW starts, or type",
                 zip ? name : "",
                 zip ? "Loads the next time WoW starts, or after /reload." : file ? "" : "/reload in WoW.",
                 mark(!menu->confirmation_selected),
                 mark(menu->confirmation_selected),
                 removing ? "Remove" : file ? "Delete" : "Install");
        return;
    }
    if (menu->page == FOREVER_MENU_CONFIRM_RESET_SETTINGS)
    {
        snprintf(text, size,
                 " Reset all settings?\n"
                 " ---------------------------------------------\n"
                 " Undoes all your changes to this menu and to WoW's graphics,\n"
                 " sound, controller and accessibility settings.\n"
                 " Voice-to-Text turns off. Key bindings, macros and addons stay.\n"
                 " This cannot be undone.\n"
                 "\n%s Cancel\n%s Reset all settings\n",
                 mark(!menu->confirmation_selected), mark(menu->confirmation_selected));
        return;
    }
    if (menu->page == FOREVER_MENU_CONFIRM_REINSTALL)
    {
        snprintf(text, size,
                 " Reinstall Battle.net?\n"
                 " ---------------------------------------------\n"
                 " Stops Battle.net and its update agent, removes\n"
                 " their files, and downloads a fresh installer.\n"
                 " Installed games and their settings stay.\n"
                 "\n"
                 "\n%s Cancel\n%s Reinstall Battle.net\n",
                 mark(!menu->confirmation_selected), mark(menu->confirmation_selected));
        return;
    }
    if (menu->page == FOREVER_MENU_CONFIRM_UNINSTALL)
    {
        snprintf(text, size,
                 " Uninstall Battle.net?\n"
                 " ---------------------------------------------\n"
                 " Removes Battle.net and its update agent.\n"
                 " Installed games and their settings stay.\n"
                 "\n"
                 "\n"
                 "\n%s Cancel\n%s Uninstall Battle.net\n",
                 mark(!menu->confirmation_selected), mark(menu->confirmation_selected));
        return;
    }
    if (menu->page == FOREVER_MENU_CONFIRM_EXIT)
    {
        snprintf(text, size,
                 " Exit Battle.net and Forever Launcher?\n"
                 " ---------------------------------------------\n"
                 " Stops Battle.net and its update agent, then\n"
                 " returns to the PS5 home screen.\n"
                 " Installed games and their settings stay.\n"
                 "\n"
                 "\n%s Cancel\n%s Exit\n",
                 mark(!menu->confirmation_selected), mark(menu->confirmation_selected));
        return;
    }
    snprintf(text, size, " Forever Launcher\n ---------------------------------------------\n\n %s",
             menu->status);
}
