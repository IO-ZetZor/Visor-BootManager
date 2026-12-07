/* gui_browse.c - file browser panel (feature: filebrowse) */
#include "gui_internal.h"

enum { BROWSER_CLOSE, BROWSER_PARENT, BROWSER_VOLUME, BROWSER_OPEN, BROWSER_BUTTONS };

typedef struct {
    INTN w, h, list_y, row_h, buttons_y;
    UINTN rows, px;
} browser_layout_t;

static browser_layout_t browser_layout(gui_state_t *state) {
    card_t card;
    card_metrics(state, &card);
    browser_layout_t b;
    b.w = (INTN)state->screen_width - 48;
    if (b.w > 760) b.w = 760;
    b.px = card.body_px;
    b.row_h = (INTN)b.px + 11;
    /* Title and rule, path, status, and the control row. */
    INTN header = card.pad + (INTN)card.title_px + 24 + (INTN)b.px + 10;
    INTN footer = (INTN)b.px * 3 + 38 + card.pad / 2;
    INTN fit = ((INTN)state->screen_height - 48 - header - footer) / b.row_h;
    b.rows = state->browse ? clamp_uintn(fit > 0 ? (UINTN)fit : 1, 1, 12) : 0;
    b.h = header + (INTN)b.rows * b.row_h + footer;
    b.list_y = ((INTN)state->screen_height - b.h) / 2 + header;
    b.buttons_y = b.list_y + (INTN)b.rows * b.row_h + (INTN)b.px * 2 + 14;
    return b;
}

UINTN browse_rows(gui_state_t *state) {
    return browser_layout(state).rows;
}

int browse_band_set(gui_state_t *state) {
    if (!state->scene_cache || !state->scene_valid) return 0;
    browser_layout_t b = browser_layout(state);
    state->band_n = 1;
    state->band_y[0] = ((INTN)state->screen_height - b.h) / 2 - 2;
    state->band_h[0] = b.h + 14;
    return 1;
}

void open_browser(gui_state_t *state) {
    state->timeout_active = 0;
    fb_t *s = efi_allocate_pool(sizeof(*s));
    if (!s) {
        state->browse_status = L"Could not allocate the file browser";
        return;
    }
    if (!fb_init(s)) {
        efi_free_pool(s);
        state->browse_status = L"No readable EFI filesystems";
        return;
    }
    state->browse = s;
    state->browse_status = NULL;
    fb_list(s);
}

void close_browser(gui_state_t *state) {
    if (state->browse) {
        fb_free(state->browse);
        efi_free_pool(state->browse);
        state->browse = NULL;
    }
    state->browse_status = NULL;
}

void browser_up(gui_state_t *state) {
    if (fb_up(state->browse)) state->browse_status = NULL;
}

void browser_next_volume(gui_state_t *state) {
    if (!state->browse || state->browse->vol_count < 2) return;
    fb_switch_volume(state->browse, 1);
    state->browse_status = NULL;
}

int browser_activate(gui_state_t *state) {
    fb_t *s = state->browse;
    fb_entry_t *e = fb_cursor(s);
    if (!e) return 0;
    if (e->is_dir) {
        state->browse_status = fb_enter(s) ? NULL : L"Cannot enter directory";
        return 0;
    }

    int result = fb_boot_apply(s, state);
    if (result == 1) {
        close_browser(state);
        state->action = VISOR_ACTION_BOOT;
        return 1;
    }
    state->browse_status = result == 2 ? L"Initrd set for the next boot"
                                       : L"Cannot boot this file";
    return 0;
}

static void browser_buttons(gui_state_t *state, const browser_layout_t *b,
                            const card_t *c, gui_rect_t buttons[BROWSER_BUTTONS],
                            int paint) {
    fb_t *s = state->browse;
    fb_entry_t *e = fb_cursor(s);
    const CHAR16 *labels[] = {
        L"Close (Esc)",
        s && s->path[1] ? L"Parent" : NULL,
        s && s->vol_count > 1 ? L"Volume (Tab)" : NULL,
        !e ? NULL : e->is_dir ? L"Open (Enter)" :
                    fb_is_initrd(e->name) ? L"Set initrd" : L"Boot (Enter)"
    };
    panel_buttons(state, buttons, labels, BROWSER_BUTTONS,
                  c->x + c->pad, b->buttons_y, c->w - 2 * c->pad,
                  (INTN)b->px + 14, c->small_px, paint);
}

int browser_click(gui_state_t *state, INTN x, INTN y) {
    browser_layout_t b = browser_layout(state);
    card_t card;
    card_metrics(state, &card);
    card.x = ((INTN)state->screen_width - b.w) / 2;
    card.w = b.w;
    gui_rect_t buttons[BROWSER_BUTTONS];
    browser_buttons(state, &b, &card, buttons, 0);
    if (rect_contains(&buttons[BROWSER_CLOSE], x, y)) close_browser(state);
    else if (rect_contains(&buttons[BROWSER_PARENT], x, y)) browser_up(state);
    else if (rect_contains(&buttons[BROWSER_VOLUME], x, y)) browser_next_volume(state);
    else if (rect_contains(&buttons[BROWSER_OPEN], x, y)) return browser_activate(state);
    else if (state->browse &&
             point_in(x, y, card.x + card.pad, b.list_y, card.w - 2 * card.pad,
                      (INTN)b.rows * b.row_h)) {
        fb_t *s = state->browse;
        UINTN row = s->scroll + (UINTN)((y - b.list_y) / b.row_h);
        if (row < s->entry_count) s->cursor = row;
    }
    return 0;
}

void draw_browse_panel(gui_state_t *state, int partial) {
    browser_layout_t b = browser_layout(state);
    INTN y = partial ? state->band_y[0] : 0;
    INTN h = partial ? state->band_h[0] : (INTN)state->screen_height;
    fill_rect_alpha(state, 0, y, state->screen_width, h, COLOR_BLACK, 175);

    card_t card;
    card_open(state, &card, b.w, b.h);
    card_title(state, &card, L"Browse filesystems", state->underline_color, COLOR_WHITE);
    card_rule(state, &card);
    INTN x = card.x + card.pad;
    UINTN width = (UINTN)(card.w - 2 * card.pad);
    const CHAR16 *status = state->browse_status;
    const CHAR16 *listing = NULL;
    fb_t *s = state->browse;
    if (s) {
        CHAR16 path[FB_PATH_MAX + 32];
        CHAR16 *label = s->vols[s->vol_cur].label;
        SPrint(path, sizeof(path), L"[%s]   %s", label ? label : L"?", s->path);
        draw_text_fit_px_a(state, path, x, card.cy, COLOR_WHITE, b.px, 255, width);

        if (s->cursor < s->scroll) s->scroll = s->cursor;
        if (s->cursor >= s->scroll + b.rows) s->scroll = s->cursor - b.rows + 1;
        if (s->entry_count > b.rows && s->scroll + b.rows > s->entry_count)
            s->scroll = s->entry_count - b.rows;

        for (UINTN i = 0; i < b.rows && s->scroll + i < s->entry_count; i++) {
            UINTN index = s->scroll + i;
            fb_entry_t *e = &s->entries[index];
            INTN row_y = b.list_y + (INTN)i * b.row_h;
            int selected = index == s->cursor;
            if (selected)
                fill_round_rect(state, x, row_y, width, b.row_h - 2, 4,
                                state->underline_color, 60);
            CHAR16 line[FB_NAME_MAX + 8];
            SPrint(line, sizeof(line), L"%s%s%s", selected ? L"> " : L"  ",
                   e->name, e->is_dir ? L"\\" : L"");
            UINTN reserved = 0;
            if (!e->is_dir) {
                CHAR16 size[24];
                fb_format_size(e->size, size, sizeof(size));
                UINTN sw = text_width_px(size, b.px);
                if (sw + 20 < width) {
                    draw_text_px_a(state, size, x + (INTN)(width - sw - 10), row_y + 4,
                                   COLOR_WHITE, b.px, 225);
                    reserved = sw + 20;
                }
            }
            draw_text_fit_px_a(state, line, x + 3, row_y + 4, COLOR_WHITE,
                               b.px, 255, width - reserved - 4);
        }
        if (s->entry_count > b.rows) {
            INTN track = (INTN)b.rows * b.row_h;
            INTN thumb = track * (INTN)b.rows / (INTN)s->entry_count;
            if (thumb < 5) thumb = 5;
            INTN offset = (track - thumb) * (INTN)s->scroll /
                          (INTN)(s->entry_count - b.rows);
            fill_rect_alpha(state, x + (INTN)width + 4, b.list_y, 3, track,
                            COLOR_WHITE, 45);
            fill_rect_alpha(state, x + (INTN)width + 4, b.list_y + offset, 3, thumb,
                            state->underline_color, 255);
        }
        if (s->loading) listing = L"Reading directory...";
        else if (s->read_error)
            listing = s->entry_count ? L"Directory read failed. Showing partial results."
                                     : L"Could not read directory";
        else if (s->truncated) listing = L"Showing partial results. Directory limit reached.";
        else if (!s->entry_count) listing = L"(empty)";
    }
    if (listing)
        draw_text_fit_px_a(state, (CHAR16 *)listing, x,
                           b.list_y + (INTN)b.rows * b.row_h + 5,
                           COLOR_WHITE, b.px, 255, width);
    if (status)
        draw_text_fit_px_a(state, (CHAR16 *)status, x, b.buttons_y - (INTN)b.px - 5,
                           COLOR_WHITE, b.px, 255, width);
    gui_rect_t buttons[BROWSER_BUTTONS];
    browser_buttons(state, &b, &card, buttons, 1);
}
