/* gui_menu.c - entry row layout and the main menu paint */
#include "gui_internal.h"

static UINTN menu_page_size(gui_state_t *state) {
    UINTN fit = clamp_uintn(state->screen_width / 52, 1, 32);
    return clamp_uintn(state->per_page ? state->per_page : 3, 1, fit);
}

void change_menu_page(gui_state_t *state, int step) {
    UINTN per_page = menu_page_size(state);
    UINTN first = state->selected / per_page * per_page;
    if (step < 0 && first >= per_page)
        state->selected = first - per_page;
    else if (step > 0 && first + per_page < state->entry_count)
        state->selected = first + per_page;
    state->focus = FOCUS_ENTRIES;
    state->timeout_active = 0;
}

static UINTN menu_max_icon(gui_state_t *state) {
    UINTN size = menu_icon_size(state, NULL, default_icon_size(state));
    for (boot_entry_t *e = state->entries; e; e = e->next) {
        UINTN icon = menu_icon_size(state, e, size);
        if (icon > size) size = icon;
    }
    return size;
}

static UINTN menu_name_size(gui_state_t *state) {
    if (state->name_size) return state->name_size;
    return ui_base(state) <= 540 ? 16 : default_name_px(state);
}

static UINTN row_center_y(gui_state_t *state, UINTN max_ei, UINTN name_px) {
    if (state->icon_y) return state->icon_y;
    INTN center = (INTN)state->screen_height / 2;
    INTN half = (INTN)max_ei / 2;
    INTN above = half + 16;
    INTN below = half + 34 + (INTN)state->underline_thickness + (INTN)name_px;
    if (power_on_top(state) || center + below <= state->pwr_y0 - 8)
        return (UINTN)center;
    INTN adjusted = state->pwr_y0 - 8 - below;
    INTN hx, hy, hw, hh;
    INTN header_end = header_box(state, &hx, &hy, &hw, &hh) ? hy + hh : 0;
    if (adjusted - above < header_end + 12) return (UINTN)center;
    return (UINTN)adjusted;
}

static UINTN row_width(gui_state_t *state, UINTN max_ei, UINTN name_px) {
    INTN w = (INTN)state->screen_width;
    INTN center_y = (INTN)row_center_y(state, max_ei, name_px);
    INTN top = center_y - (INTN)max_ei / 2 - 16;
    INTN bottom = center_y + (INTN)max_ei / 2 + 34 +
                  (INTN)state->underline_thickness + (INTN)name_px;
    INTN edge = (INTN)clamp_uintn(state->screen_width / 40, 8, 32);
    for (UINTN i = 0; i < POWER_ACTION_COUNT; i++) {
        if (state->pwr_w[i] <= 0 || state->pwr_y[i] >= bottom ||
            state->pwr_y[i] + state->pwr_h[i] <= top)
            continue;
        INTN occupied = state->pwr_x[i] < w / 2 ? state->pwr_x[i] + state->pwr_w[i]
                                                : w - state->pwr_x[i];
        if (occupied + 14 > edge) edge = occupied + 14;
    }
    if (edge > w / 3) edge = w / 3;
    return (UINTN)(w - 2 * edge);
}

static UINTN nav_gap(UINTN spacing) {
    return clamp_uintn(spacing / 2, 6, 20);
}

static UINTN row_spacing(gui_state_t *state, UINTN icon_size, UINTN width) {
    UINTN preferred = state->icon_spacing ? state->icon_spacing
                                          : default_icon_spacing(state, icon_size);
    UINTN n = menu_page_size(state);
    if (n > state->entry_count) n = state->entry_count;
    UINTN limit = n > 1 ? width / (2 * n) : width;
    return preferred < limit ? preferred : limit;
}

static UINTN entry_name_cap(gui_state_t *state, UINTN n, UINTN spacing,
                            UINTN max_ei, UINTN name_px) {
    if (!n) return 1;
    UINTN width = row_width(state, max_ei, name_px);
    UINTN reserved = (n - 1) * spacing;
    if (state->entry_count > menu_page_size(state))
        reserved += 2 * (nav_gap(spacing) + 32);
    return width > reserved + n ? (width - reserved) / n : 1;
}

static UINTN row_icon_size(gui_state_t *state, boot_entry_t *e, UINTN base, UINTN cap) {
    UINTN size = menu_icon_size(state, e, base);
    return size < cap ? size : cap;
}

static UINTN entry_slot_width(gui_state_t *state, boot_entry_t *e,
                              UINTN icon_size, UINTN name_px,
                              UINTN name_cap) {
    UINTN w = icon_size;
    if (state->show_names && e && e->name) {
        UINTN nw = text_fit_width_px(e->name, name_px, name_cap, NULL);
        if (nw > w) w = nw;
    }
    return w;
}

static void calc_row_layout(gui_state_t *state, UINTN start, UINTN n,
                            UINTN sel_local, UINTN is, UINTN isp, UINTN name_px, UINTN name_cap,
                            UINTN *total_w, INTN *sel_left, UINTN *sel_ei) {
    UINTN x = 0;
    boot_entry_t *e = entry_at(state, start);
    *total_w = 0;
    *sel_left = 0;
    *sel_ei = is;

    for (UINTN i = 0; i < n && e; i++) {
        if (i) x += isp;
        UINTN ei = row_icon_size(state, e, is, name_cap);
        UINTN slot_w = entry_slot_width(state, e, ei, name_px, name_cap);
        if (i == sel_local) {
            *sel_left = (INTN)x + (INTN)(slot_w - ei) / 2;
            *sel_ei = ei;
        }
        x += slot_w;
        e = e->next;
    }
    *total_w = x;
}

UINTN visible_row_width(gui_state_t *state) {
    UINTN per_page = menu_page_size(state);
    UINTN page_start = (state->selected / per_page) * per_page;
    UINTN n = state->entry_count > page_start ? state->entry_count - page_start : 0;
    if (n > per_page) n = per_page;
    if (!n) return 0;
    UINTN is  = menu_icon_size(state, NULL, default_icon_size(state));
    UINTN name_px = menu_name_size(state);
    UINTN max_ei = menu_max_icon(state);
    UINTN isp = row_spacing(state, is, row_width(state, max_ei, name_px));
    UINTN cap = entry_name_cap(state, n, isp, max_ei, name_px);
    UINTN w = 0, sei = is;
    INTN  sl = 0;
    calc_row_layout(state, page_start, n, 0, is, isp, name_px, cap, &w, &sl, &sei);
    return w;
}

void gui_entries_added(gui_state_t *state, boot_entry_t *head,
                              UINTN count, UINTN first) {
    UINTN old_count = state->entry_count;
    state->entries = head;
    state->entry_count = count;
    state->hp_anim = 0;
    state->hp_removal = 0;
    if (state->selected >= count) state->selected = 0;

    UINTN per_page = menu_page_size(state);
    UINTN page_start = (state->selected / per_page) * per_page;
    UINTN old_n = (old_count > page_start) ? old_count - page_start : 0;
    if (old_n > per_page) old_n = per_page;
    UINTN new_n = count - page_start;
    if (new_n > per_page) new_n = per_page;

    if (!gui_animation_on(state) || new_n <= old_n || first < page_start)
        return;

    UINTN is  = menu_icon_size(state, NULL, default_icon_size(state));
    UINTN name_px = menu_name_size(state);
    UINTN max_ei = menu_max_icon(state);
    UINTN isp = row_spacing(state, is, row_width(state, max_ei, name_px));
    UINTN old_w = 0, new_w = 0, sei = is;
    INTN  sl = 0;
    if (old_n)
        calc_row_layout(state, page_start, old_n, 0, is, isp, name_px,
                        entry_name_cap(state, old_n, isp, max_ei, name_px),
                        &old_w, &sl, &sei);
    calc_row_layout(state, page_start, new_n, 0, is, isp, name_px,
                    entry_name_cap(state, new_n, isp, max_ei, name_px),
                    &new_w, &sl, &sei);

    state->hp_first = first;
    state->hp_frame = 0;
    state->hp_anim  = 1;
    state->hp_shift = old_n ? (INTN)(new_w - old_w) / 2 : 0;
}

void gui_entries_removed(gui_state_t *state, boot_entry_t *head,
                                UINTN count, UINTN gap, UINTN old_w) {
    state->entries = head;
    state->entry_count = count;
    state->hp_anim = 0;
    state->hp_removal = 0;
    if (state->selected >= count && count) state->selected = count - 1;

    if (!gui_animation_on(state) || !count) return;

    UINTN per_page = menu_page_size(state);
    UINTN page_start = (state->selected / per_page) * per_page;

    if (gap < page_start || gap >= page_start + per_page) return;

    UINTN new_w = visible_row_width(state);
    if (!new_w || new_w >= old_w) return;

    state->hp_first   = gap;
    state->hp_frame   = 0;
    state->hp_anim    = 1;
    state->hp_removal = 1;
    state->hp_shift   = (INTN)(old_w - new_w) / 2;
}

static void draw_page(gui_state_t *state, UINTN start, UINTN n, UINTN sel_local,
                      UINTN is, UINTN isp, UINTN max_ei, UINTN icon_cy,
                      UINTN name_px, UINTN ul_th, UINTN ul_len_cfg, INTN pad,
                      INTN master) {
    if (master <= 0 || n == 0) return;
    if (master > 255) master = 255;

    UINTN row_top = (icon_cy > max_ei / 2) ? icon_cy - max_ei / 2 : 0;
    UINTN ul_y    = row_top + max_ei + 10;
    UINTN name_y  = ul_y + ul_th + 8;

    UINTN total_w = 0, sel_ei = is;
    INTN  sel_left = 0;
    UINTN name_cap = entry_name_cap(state, n, isp, max_ei, name_px);
    calc_row_layout(state, start, n, sel_local, is, isp, name_px, name_cap,
                    &total_w, &sel_left, &sel_ei);
    UINTN start_x = (state->screen_width > total_w) ? (state->screen_width - total_w) / 2 : 0;
    sel_left += (INTN)start_x;

    INTN  ecard_top = (INTN)icon_cy - (INTN)sel_ei / 2 - pad;
    INTN  ecard_bot = (INTN)name_y + (INTN)name_px + pad / 2;
    UINTN ul_len = ul_len_cfg ? ul_len_cfg : (sel_ei + 2 * pad - 20);
    INTN  ulx = sel_left + (INTN)sel_ei / 2 - (INTN)ul_len / 2;
    UINTN ul_rad = ul_th / 2; if (ul_rad > 2) ul_rad = 2;

    if (sel_local < n) {
        if (state->blur) {
            draw_frost(state, sel_left - pad, ecard_top,
                       (INTN)sel_ei + 2 * pad, ecard_bot - ecard_top, master);
        } else {
            fill_round_rect(state, sel_left - pad, ecard_top,
                            (INTN)sel_ei + 2 * pad, ecard_bot - ecard_top,
                            state->box_radius ? (INTN)state->box_radius : 14,
                            COLOR_WHITE, (UINT8)(38 * master / 255));
        }
        fill_round_rect(state, ulx, (INTN)ul_y, (INTN)ul_len, (INTN)ul_th,
                        (INTN)ul_rad, state->underline_color,
                        (UINT8)(230 * master / 255));
    }

    boot_entry_t *e = entry_at(state, start);
    UINTN x = start_x;
    for (UINTN i = 0; i < n && e; i++) {
        if (i) x += isp;
        UINTN ei = row_icon_size(state, e, is, name_cap);
        UINTN slot_w = entry_slot_width(state, e, ei, name_px, name_cap);
        UINTN icon_x = x + (slot_w - ei) / 2;
        UINTN iy = (icon_cy > ei / 2) ? icon_cy - ei / 2 : 0;
        if (e->icon) {
            if (state->os_icon_tint_on)
                draw_image_tinted_a(state, e->icon, icon_x, iy, ei, state->os_icon_tint, master);
            else
                draw_image_sized_a(state, e->icon, icon_x, iy, ei, master);
        } else {
            color_t ph = e->type == 0 ? COLOR_GREEN : COLOR_RED;
            fill_round_rect(state, (INTN)icon_x, (INTN)iy, (INTN)ei, (INTN)ei,
                            12, ph, (UINT8)master);
        }
        if (state->show_names) {
            color_t name_col;
            if (!entry_own_color(state, e, &name_col)) {
                if (i == sel_local) name_col = state->name_color;
                else name_col = (color_t){ state->name_color.r * 7 / 10,
                                           state->name_color.g * 7 / 10,
                                           state->name_color.b * 7 / 10 };
            }
            UINTN nw = text_fit_width_px(e->name, name_px, slot_w, NULL);
            INTN  nx = (INTN)x + (INTN)slot_w / 2 - (INTN)nw / 2;
            draw_text_fit_px_a(state, e->name, nx, (INTN)name_y, name_col,
                               name_px, master, slot_w);
        }
        x += slot_w;
        e = e->next;
    }
}

static void draw_chevrons(gui_state_t *state, UINTN page, UINTN per_page,
                          UINTN start_x, UINTN total_w, UINTN spacing,
                          UINTN max_ei, UINTN icon_cy, INTN master) {
    UINTN px = clamp_uintn(max_ei / 2, 18, 32);
    INTN gap = (INTN)nav_gap(spacing);
    const UINTN width = 32;
    INTN y = (INTN)icon_cy - (INTN)width / 2;
    INTN left = (INTN)start_x - gap - (INTN)width;
    INTN right = (INTN)(start_x + total_w) + gap;
    const CHAR16 *labels[] = { L"<", L">" };
    const int shown[] = { page > 0, (page + 1) * per_page < state->entry_count };
    const INTN x[] = { left > 0 ? left : 0, right };
    for (UINTN i = 0; i < 2; i++) {
        if (!shown[i]) continue;
        if (!state->page_anim) state->page_hit[i] = (gui_rect_t){ x[i], y, width, width };
        UINTN tw = text_width_px((CHAR16 *)labels[i], px);
        draw_text_px_a(state, (CHAR16 *)labels[i], x[i] + ((INTN)width - (INTN)tw) / 2,
                       y + ((INTN)width - (INTN)px) / 2, state->name_color, px, master);
    }
}

typedef struct {
    int   with_logo;
    int   with_text;
    UINTN title_px;
    UINTN logo_px;
    UINTN gap;
    UINTN title_w;
    UINTN title_maxw;
    UINTN bw;
    UINTN bh;
} header_layout_t;

static void header_metrics(gui_state_t *state, header_layout_t *h) {
    int mode = state->logo ? state->logo_mode : LOGO_MODE_OFF;
    h->with_logo = (mode != LOGO_MODE_OFF);
    h->with_text = state->show_title && mode != LOGO_MODE_ONLY;
    h->title_px = state->title_size ? state->title_size : default_title_px(state);
    h->logo_px = 0;
    h->gap = 0;

    CHAR16 *title = (state->title && state->title[0]) ? state->title : L"Visor";
    UINTN tw = h->with_text ? text_width_px(title, h->title_px) : 0;

    if (h->with_logo) {
        if (state->logo_size) {
            h->logo_px = state->logo_size;
        } else if (mode == LOGO_MODE_TITLE && h->with_text) {
            h->logo_px = h->title_px * 3 / 2;
        } else {
            h->logo_px = h->title_px * 2;
        }
        h->gap = state->logo_gap ? state->logo_gap : h->title_px / 2;

        UINTN room = state->screen_height / 3;
        UINTN over = (mode == LOGO_MODE_ABOVE && h->with_text)
                   ? h->gap + h->title_px : 0;
        if (h->logo_px + over > room)
            h->logo_px = (room > over) ? room - over : h->title_px;
        if (h->logo_px > state->screen_width / 3)
            h->logo_px = state->screen_width / 3;
        if (h->logo_px < 8) h->logo_px = 8;
    }

    UINTN margin = clamp_uintn(state->screen_width / 32, 12, 32);
    UINTN line_w = state->screen_width > 2 * margin
                 ? state->screen_width - 2 * margin : state->screen_width;
    h->title_maxw = 0;
    if (h->with_text) {
        h->title_maxw = line_w;
        if (h->with_logo && mode != LOGO_MODE_ABOVE && h->logo_px + h->gap < line_w)
            h->title_maxw = line_w - h->logo_px - h->gap;
        else if (h->with_logo && mode != LOGO_MODE_ABOVE)
            h->title_maxw = 0;
        if (tw > h->title_maxw) tw = h->title_maxw;
    }
    h->title_w = tw;

    if (h->with_logo && h->with_text && mode == LOGO_MODE_ABOVE) {
        h->bw = (h->logo_px > tw) ? h->logo_px : tw;
        h->bh = h->logo_px + h->gap + h->title_px;
    } else if (h->with_logo && h->with_text) {
        h->bw = h->logo_px + h->gap + tw;
        h->bh = (h->logo_px > h->title_px) ? h->logo_px : h->title_px;
    } else if (h->with_logo) {
        h->bw = h->logo_px;
        h->bh = h->logo_px;
    } else {
        h->bw = tw;
        h->bh = h->title_px;
    }
}

int header_box(gui_state_t *state, INTN *out_x, INTN *out_y,
                      INTN *out_w, INTN *out_h) {
    header_layout_t h;
    header_metrics(state, &h);
    if (!h.with_logo && !h.with_text) return 0;

    *out_x = (h.bw < state->screen_width)
           ? (INTN)(state->screen_width - h.bw) / 2 : 0;
    *out_y = (INTN)(state->screen_height / 14);
    *out_w = (INTN)h.bw;
    *out_h = (INTN)h.bh;
    return 1;
}

static void draw_header(gui_state_t *state) {
    header_layout_t h;
    header_metrics(state, &h);
    if (!h.with_logo && !h.with_text) return;

    int mode = state->logo ? state->logo_mode : LOGO_MODE_OFF;
    INTN bx = (h.bw < state->screen_width)
            ? (INTN)(state->screen_width - h.bw) / 2 : 0;
    INTN by = (INTN)(state->screen_height / 14);
    UINTN bw = h.bw, bh = h.bh;

    CHAR16 *title = (state->title && state->title[0]) ? state->title : L"Visor";
    UINTN tw = h.with_text
             ? text_fit_width_px(title, h.title_px, h.title_maxw, NULL) : 0;

    if (state->blur_title) {
        INTN pad = 18;
        draw_frost(state, bx - pad, by - pad,
                   (INTN)bw + 2 * pad, (INTN)bh + 2 * pad, 255);
    }

    if (h.with_logo) {
        INTN lx, ly;
        if (h.with_text && mode == LOGO_MODE_ABOVE) {
            lx = bx + (INTN)(bw - h.logo_px) / 2;
            ly = by;
        } else {
            lx = bx;
            ly = by + (INTN)(bh - h.logo_px) / 2;
        }
        if (state->logo_tint_on)
            draw_image_tinted_a(state, state->logo, (UINTN)lx, (UINTN)ly,
                                h.logo_px, state->logo_tint, 255);
        else
            draw_image_sized(state, state->logo, (UINTN)lx, (UINTN)ly,
                             h.logo_px);
    }

    if (h.with_text) {
        INTN tx, ty;
        if (h.with_logo && mode == LOGO_MODE_ABOVE) {
            tx = bx + (INTN)(bw - tw) / 2;
            ty = by + (INTN)(h.logo_px + h.gap);
        } else if (h.with_logo) {
            tx = bx + (INTN)(h.logo_px + h.gap);
            ty = by + (INTN)(bh - h.title_px) / 2;
        } else {
            tx = bx;
            ty = by;
        }
        draw_text_fit_px_a(state, title, tx, ty, state->title_color,
                           h.title_px, 255, h.title_maxw);
    }
}

static void draw_hp_scan_overlay(gui_state_t *state) {
    UINTN W = state->screen_width, H = state->screen_height;
    fill_rect_alpha(state, 0, 0, (INTN)W, (INTN)H, COLOR_BLACK, 150);

    INTN bw = (INTN)(W * 7 / 10), bx = (INTN)((W - (UINTN)bw) / 2);
    INTN bh = (INTN)(state->name_size ? state->name_size : 26) * 3 + 30;
    INTN by = (INTN)((H - (UINTN)bh) / 2);
    fill_round_rect(state, bx, by, bw, bh,
                    state->box_radius ? (INTN)state->box_radius : 14,
                    COLOR_BLACK, 215);

    CHAR16 msg[] = L"Scanning USB drive...";
    UINTN th = state->name_size ? state->name_size : 26;
    if (th < 22) th = 22;
    draw_text_centered_px(state, msg, bx, (UINTN)bw, by + 14, COLOR_WHITE, th);
}

typedef struct { INTN lo, hi; } menu_band_t;

static void add_selection_band(gui_state_t *state, const INTN *pose, INTN ul_th) {
    if (pose[A_ULW] <= 0) return;

    INTN lo = pose[A_ULY], hi = lo + ul_th;
    if (state->blur) {
        if (pose[A_BOXY] < lo) lo = pose[A_BOXY];
        INTN box_end = pose[A_BOXY] + pose[A_BOXH];
        if (box_end > hi) hi = box_end;
    }

    int i = state->selection_band_n++;
    state->selection_y0[i] = lo - 6;
    state->selection_y1[i] = hi + 6;
}

static void update_menu_bands(gui_state_t *state, menu_band_t bands[7], int n,
                              INTN ul_th, int page_fade) {
    /* Row, center info and power bands, plus up to two endpoints per frame. */
    if (state->focus != FOCUS_ENTRIES || state->prev_focus != FOCUS_ENTRIES)
        bands[n++] = (menu_band_t){ state->pwr_y0 - 6, state->pwr_y1 + 6 };

    for (int i = 0; i < state->selection_band_n; i++)
        bands[n++] = (menu_band_t){ state->selection_y0[i], state->selection_y1[i] };

    state->selection_band_n = 0;
    if (!page_fade) {
        add_selection_band(state, state->anim_cur, ul_th);
        if (state->anim_cross) add_selection_band(state, state->anim_to, ul_th);
    }
    for (int i = 0; i < state->selection_band_n; i++)
        bands[n++] = (menu_band_t){ state->selection_y0[i], state->selection_y1[i] };

    for (int i = 1; i < n; i++) {
        menu_band_t band = bands[i];
        int j = i;
        while (j > 0 && bands[j - 1].lo > band.lo) {
            bands[j] = bands[j - 1];
            j--;
        }
        bands[j] = band;
    }

    int merged = 0;
    for (int i = 0; i < n; i++) {
        if (merged && bands[i].lo <= bands[merged - 1].hi + 2) {
            if (bands[i].hi > bands[merged - 1].hi)
                bands[merged - 1].hi = bands[i].hi;
        } else {
            bands[merged++] = bands[i];
        }
    }
    if (merged > 4) {
        bands[0].hi = bands[merged - 1].hi;
        merged = 1;
    }
    state->band_n = merged;
    for (int i = 0; i < merged; i++) {
        state->band_y[i] = bands[i].lo;
        state->band_h[i] = bands[i].hi - bands[i].lo;
    }
}

static void draw_selection(gui_state_t *state, const INTN *pose, INTN ul_th, INTN alpha) {
    if (pose[A_ULW] <= 0 || alpha <= 0) return;
    if (state->blur)
        draw_frost(state, pose[A_BOXX], pose[A_BOXY], pose[A_BOXW], pose[A_BOXH], alpha);

    INTN radius = ul_th / 2;
    if (radius > 2) radius = 2;
    fill_round_rect(state, pose[A_ULX], pose[A_ULY], pose[A_ULW], ul_th, radius,
                    state->underline_color, (UINT8)(230 * alpha / 255));
}

void gui_draw_menu(gui_state_t *state, int partial) {

    layout_power(state);
    state->page_hit[0] = state->page_hit[1] = (gui_rect_t){0};
    for (UINTN i = 0; i < 4; i++) state->alternate_hit[i] = (gui_rect_t){0};

    UINTN px = state->screen_width * state->screen_height;
    int building = (!state->scene_cache) || (!state->scene_valid);
    if (building) {
        if (!gui_draw_background(state))
            fill_rect_alpha(state, 0, 0, state->screen_width, state->screen_height,
                            COLOR_BLACK, 60);

        if (state->blur || state->blur_title ||
            (state->show_clock && state->clock_blur))
            build_blur_cache(state);

        draw_header(state);

        draw_power_actions(state, -1, 0);

        if (state->hp_scanning)
            draw_hp_scan_overlay(state);

        if (state->scene_cache) {
            CopyMem(state->scene_cache, state->backbuffer, px * sizeof(UINT32));
            state->scene_valid = 1;
        }
    } else if (partial) {
        for (int b = 0; b < state->band_n; b++)
            scene_restore_band(state, state->band_y[b], state->band_h[b]);

        if (state->clock_drawn && !browse_active(state))
            scene_restore_band(state, state->clock_y, state->clock_h);
    } else {
        CopyMem(state->backbuffer, state->scene_cache, px * sizeof(UINT32));
    }

    if (browse_active(state)) {
        state->page_anim = state->hp_anim = state->anim_active = 0;
        state->clock_drawn = state->clock_dirty = 0;
        state->hit_n = 0;
        draw_browse_panel(state, partial);
        return;
    }

    if (draw_clock(state)) {
        state->clock_dirty = 1;
    } else {

        state->clock_dirty = state->clock_drawn;
        state->clock_drawn = 0;
    }

    UINTN is = menu_icon_size(state, NULL, default_icon_size(state));
    UINTN name_px = menu_name_size(state);
    UINTN max_ei = menu_max_icon(state);
    UINTN isp = row_spacing(state, is, row_width(state, max_ei, name_px));

    UINTN per_page = menu_page_size(state);
    UINTN page = state->entry_count ? state->selected / per_page : 0;
    UINTN page_start = page * per_page;
    UINTN page_n = state->entry_count - page_start;
    if (page_n > per_page) page_n = per_page;
    UINTN sel_local = state->selected - page_start;

    UINTN name_cap = entry_name_cap(state, page_n, isp, max_ei, name_px);
    UINTN icon_cy = row_center_y(state, max_ei, name_px);
    UINTN row_top = (icon_cy > max_ei / 2) ? icon_cy - max_ei / 2 : 0;

    UINTN ul_th   = state->underline_thickness ? state->underline_thickness : 4;
    INTN  pad     = 16;

    UINTN total_w = 0, sel_ei = is;
    INTN  sel_left = 0;
    calc_row_layout(state, page_start, page_n, sel_local, is, isp, name_px, name_cap,
                    &total_w, &sel_left, &sel_ei);
    UINTN start_x = (state->screen_width > total_w) ? (state->screen_width - total_w) / 2 : 0;
    sel_left += (INTN)start_x;

    UINTN ul_y    = row_top + max_ei + 10;
    UINTN name_y  = ul_y + ul_th + 8;
    UINTN ul_len  = state->underline_length ? state->underline_length
                                            : (sel_ei + 2 * pad - 20);

    int ci_version = state->version_mode ||
                     (state->ver_fading && state->ver_what == 1);
    int ci_snap    = state->snap_mode ||
                     (state->ver_fading && state->ver_what == 2);
    boot_entry_t *ci_e = entry_at(state, state->selected);
    INTN snap_avail_top = (INTN)(name_y + name_px) + pad;
    UINTN ci_block_h;
    if (ci_snap && ci_e && ci_e->snap_count > 0) {
        UINTN sh_h, sr_h, sr; INTN sbot;
        snap_metrics(state, ci_e, name_px, snap_avail_top, &sh_h, &sr_h, &sr, &sbot);
        ci_block_h = sh_h + sr * sr_h;
    } else if (ci_version) {
        ci_block_h = name_px + 6 + ((name_px * 4) / 5);
    } else {
        ci_block_h = center_info_block_h(state, name_px);
    }
    UINTN ci_margin  = 48;
    UINTN ci_top = (state->screen_height > ci_block_h + ci_margin)
                   ? state->screen_height - ci_margin - ci_block_h : name_y;
    INTN  ci_band_lo = (INTN)ci_top - pad - 2;
    INTN  ci_band_hi = (INTN)(ci_top + ci_block_h) + pad + 2;
    int ci_active = state->center_info || ci_version || ci_snap;

    INTN sel_top  = (INTN)icon_cy - (INTN)sel_ei / 2;
    INTN ecard_top = sel_top - pad;
    INTN ecard_bot = (INTN)name_y + (INTN)name_px + pad / 2;

    menu_band_t bands[7] = {
        { (INTN)row_top - pad - 2, (INTN)(name_y + name_px + pad) + 2 },
    };
    int band_count = 1;
    if (!state->entry_count) {
        INTN mid = (INTN)state->screen_height / 2;
        INTN msg_px = (INTN)default_aux_text_px(state);
        if (mid < bands[0].lo) bands[0].lo = mid;
        if (mid + msg_px + 4 > bands[0].hi) bands[0].hi = mid + msg_px + 4;
    }
    if (ci_active && state->entry_count)
        bands[band_count++] = (menu_band_t){ ci_band_lo, ci_band_hi };

    int pfocus = focused_power_action(state);
    INTN tgt[9] = {0};
    tgt[A_CARDX] = sel_left;
    if (pfocus >= 0 && (state->entry_count || state->power_icons)) {
        UINTN ps = (UINTN)pfocus;
        tgt[A_ULX] = state->pwr_x[ps];
        tgt[A_ULY] = state->pwr_y[ps] + state->pwr_h[ps] + 4;
        tgt[A_ULW] = state->pwr_w[ps];
        INTN bpad = 10;
        tgt[A_BOXX] = state->pwr_x[ps] - bpad;
        tgt[A_BOXY] = state->pwr_y[ps] - bpad;
        tgt[A_BOXW] = state->pwr_w[ps] + 2 * bpad;
        tgt[A_BOXH] = state->pwr_h[ps] + 2 * bpad;
    } else if (state->entry_count) {
        tgt[A_CARDA] = 38;
        tgt[A_ULX] = sel_left + (INTN)sel_ei / 2 - (INTN)ul_len / 2;
        tgt[A_ULY] = (INTN)ul_y;
        tgt[A_ULW] = (INTN)ul_len;
        tgt[A_BOXX] = sel_left - pad;
        tgt[A_BOXY] = ecard_top;
        tgt[A_BOXW] = (INTN)sel_ei + 2 * pad;
        tgt[A_BOXH] = ecard_bot - ecard_top;
    }

    int animate = gui_animation_on(state);
    int N = state->anim_frames; if (N < 2) N = 2;

    int first = !state->anim_init;
    if (!animate) {
        state->page_anim = 0;
        state->anim_active = 0;
        state->anim_cross = 0;
    }

    if (!state->entry_count || pfocus >= 0) state->page_anim = 0;
    if (animate && !first && pfocus < 0 && state->entry_count &&
        state->prev_page * per_page < state->entry_count &&
        page != state->prev_page && !state->page_anim) {
        state->page_anim = 1;
        state->page_frame = 0;
        state->page_old = state->prev_page;
        state->page_old_sel = state->prev_selected;
        state->hp_anim = 0;
        state->hp_removal = 0;
    }

    /* Draw the settled page through the normal renderer on the last frame,
       so entries and arrows get hit rectangles from that same frame. */
    if (state->page_anim && ++state->page_frame >= N) {
        state->page_anim = state->anim_active = state->anim_cross = 0;
        for (int k = 0; k < 9; k++)
            state->anim_cur[k] = state->anim_from[k] = state->anim_to[k] = tgt[k];
    }
    if (state->page_anim) {
        state->hit_n = 0;
        INTN fin = ease_alpha(state->page_frame, N); if (fin > 255) fin = 255;
        INTN fout = 255 - fin;

        update_menu_bands(state, bands, band_count, (INTN)ul_th, 1);

        UINTN old_start = state->page_old * per_page;
        UINTN old_n = state->entry_count - old_start;
        if (old_n > per_page) old_n = per_page;
        UINTN old_sel_local = (state->page_old_sel >= old_start)
                              ? state->page_old_sel - old_start : old_n;

        draw_page(state, old_start, old_n, old_sel_local, is, isp, max_ei, icon_cy,
                  name_px, ul_th, state->underline_length, pad, fout);
        draw_page(state, page_start, page_n, sel_local, is, isp, max_ei, icon_cy,
                  name_px, ul_th, state->underline_length, pad, fin);

        draw_chevrons(state, page, per_page, start_x, total_w, isp, max_ei, icon_cy, fin);

        if (state->center_info && state->entry_count > 0)
            draw_center_info(state, entry_at(state, state->selected),
                             ci_top, name_px, 255);

        state->prev_focus = state->focus;
        return;
    }

    if (!state->anim_init) {
        for (int k = 0; k < 9; k++) state->anim_cur[k] = state->anim_to[k] = tgt[k];
        state->anim_init = 1;
        state->anim_active = 0;
        state->anim_cross = 0;
    } else {
        int changed = 0;
        int reverse = state->anim_cross;
        for (int k = 0; k < 9; k++) {
            if (tgt[k] != state->anim_to[k]) changed = 1;
            if (tgt[k] != state->anim_from[k]) reverse = 0;
        }
        if (changed) {
            if (animate) {
                /* Keep both endpoints in place when reversing a fade. */
                int from_target = reverse || (state->anim_cross && state->anim_frame * 2 >= N);
                int cross_help = state->focus != state->prev_focus &&
                                 (state->focus == FOCUS_HELP || state->prev_focus == FOCUS_HELP);
                int cross_power = (state->focus == FOCUS_ENTRIES) !=
                                  (state->prev_focus == FOCUS_ENTRIES);
                int cross_empty = (tgt[A_ULW] == 0) != (state->anim_to[A_ULW] == 0);
                state->anim_cross = state->anim_cross || cross_help || cross_empty ||
                                    (state->blur && cross_power);
                for (int k = 0; k < 9; k++) {
                    if (from_target) state->anim_cur[k] = state->anim_to[k];
                    state->anim_from[k] = state->anim_cur[k];
                    state->anim_to[k]   = tgt[k];
                }
                state->anim_frame = reverse ? N - state->anim_frame : 0;
                state->anim_active = 1;
            } else {
                for (int k = 0; k < 9; k++)
                    state->anim_cur[k] = state->anim_from[k] = state->anim_to[k] = tgt[k];
                state->anim_frame = 0;
                state->anim_active = 0;
                state->anim_cross = 0;
            }
        }
    }
    if (state->anim_active) {
        state->anim_frame++;
        if (state->anim_frame >= N) {
            for (int k = 0; k < 9; k++) state->anim_cur[k] = state->anim_to[k];
            state->anim_active = 0;
            state->anim_cross = 0;
        } else if (!state->anim_cross) {
            INTN e = ease_permille(state->anim_frame, N);
            for (int k = 0; k < 9; k++)
                state->anim_cur[k] = state->anim_from[k]
                                   + (state->anim_to[k] - state->anim_from[k]) * e / 1000;
        }
    }

    int cross = state->anim_active && state->anim_cross;
    INTN fin = cross ? ease_alpha(state->anim_frame, N) : 255;
    INTN fout = 255 - fin;

    update_menu_bands(state, bands, band_count, (INTN)ul_th, 0);

    if (!state->blur && state->entry_count) {
        INTN carda = state->anim_cur[A_CARDA];
        if (cross) carda = (carda * fout + state->anim_to[A_CARDA] * fin) / 255;
        if (carda > 0)
            fill_round_rect(state, state->anim_cur[A_CARDX] - pad, ecard_top,
                            sel_ei + 2 * pad, ecard_bot - ecard_top,
                            state->box_radius ? (INTN)state->box_radius : 14,
                            COLOR_WHITE, (UINT8)carda);
    }
    draw_selection(state, state->anim_cur, (INTN)ul_th, cross ? fout : 255);
    if (cross) draw_selection(state, state->anim_to, (INTN)ul_th, fin);

    INTN hp_off = 0, hp_a = 255, hp_pm = 1000;
    if (state->hp_anim) {
        hp_pm  = ease_permille(state->hp_frame, N);
        hp_off = state->hp_shift * (1000 - hp_pm) / 1000;
        hp_a   = (INTN)ease_alpha(state->hp_frame, N);
    }

    boot_entry_t *entry = entry_at(state, page_start);
    UINTN x = start_x;
    state->hit_n = 0;
    for (UINTN i = 0; i < page_n && entry; i++) {
        if (i) x += isp;
        UINTN ei = row_icon_size(state, entry, is, name_cap);
        UINTN slot_w = entry_slot_width(state, entry, ei, name_px, name_cap);
        UINTN icon_x = x + (slot_w - ei) / 2;
        UINTN iy = (icon_cy > ei / 2) ? icon_cy - ei / 2 : 0;

        int  hp_new = state->hp_anim && !state->hp_removal &&
                      page_start + i >= state->hp_first;
        INTN dx = 0;
        if (state->hp_anim) {
            if (state->hp_removal)
                dx = (page_start + i < state->hp_first) ? -hp_off : hp_off;
            else if (!hp_new)
                dx = hp_off;
        }
        UINTN ei_d = ei;
        INTN  ix = (INTN)icon_x + dx, iyy = (INTN)iy;
        if (hp_new) {
            ei_d = ei * (UINTN)(700 + 300 * hp_pm / 1000) / 1000;
            ix  += (INTN)(ei - ei_d) / 2;
            iyy += (INTN)(ei - ei_d) / 2;
        }

        if (state->hit_n < 32) {
            int h = state->hit_n++;
            state->hit_x[h] = (INTN)x + dx;
            state->hit_y[h] = (INTN)iy;
            state->hit_w[h] = (INTN)slot_w;
            state->hit_h[h] = (INTN)((name_y + name_px > iy) ? (name_y + name_px - iy) : ei);
            state->hit_idx[h] = page_start + i;
        }

        if (entry->icon) {
            if (state->os_icon_tint_on)
                draw_image_tinted_a(state, entry->icon, ix, iyy, ei_d,
                                    state->os_icon_tint, hp_new ? hp_a : 255);
            else if (hp_new || dx)
                draw_image_sized_a(state, entry->icon, ix, iyy, ei_d,
                                   hp_new ? hp_a : 255);
            else
                draw_image_sized(state, entry->icon, icon_x, iy, ei);
        } else {
            color_t placeholder = entry->type == 0 ? COLOR_GREEN : COLOR_RED;
            fill_round_rect(state, ix, iyy, ei_d, ei_d,
                            12, placeholder, (UINT8)(hp_new ? hp_a : 255));
        }

        if (state->show_names) {
            color_t name_col;
            if (entry_own_color(state, entry, &name_col)) {
            } else if (page_start + i == state->selected && state->focus == FOCUS_ENTRIES) {
                name_col = state->name_color;
            } else {
                name_col = (color_t){ state->name_color.r * 7 / 10,
                                      state->name_color.g * 7 / 10,
                                      state->name_color.b * 7 / 10 };
            }
            UINTN nw = text_fit_width_px(entry->name, name_px, slot_w, NULL);
            INTN  nx = (INTN)x + dx + (INTN)slot_w / 2 - (INTN)nw / 2;
            if (hp_new)
                draw_text_fit_px_a(state, entry->name, nx, (INTN)name_y, name_col,
                                   name_px, hp_a, slot_w);
            else
                draw_text_fit_px_a(state, entry->name, nx, (INTN)name_y, name_col,
                                   name_px, 255, slot_w);
        }

        x += slot_w;
        entry = entry->next;
    }

    draw_chevrons(state, page, per_page, start_x, total_w, isp, max_ei, icon_cy, 255);

    draw_power_actions(state, pfocus, 1);

    if (!state->entry_count)
        draw_text_centered_px(state, L"No boot entries found", 0, state->screen_width,
                              (INTN)state->screen_height / 2, state->fg_color,
                              default_aux_text_px(state));

    if (ci_active && state->entry_count > 0) {
        boot_entry_t *se = ci_e;
        INTN vm = 255, xp = 1000;
        if (state->ver_fading) {
            int N = state->anim_frames; if (N < 2) N = 2;
            INTN f = ease_alpha(state->ver_frame, N); if (f > 255) f = 255;
            vm = state->ver_dir > 0 ? f : 255 - f;
            xp = vm * 1000 / 255;
        }
        if (ci_snap && se && se->snap_count > 0) {
            draw_snap_info(state, se, name_px, vm, xp, snap_avail_top);
        } else if (ci_version && se && se->deploy_count > 0) {
            draw_version_info(state, se, ci_top, name_px, vm);
        } else if (state->center_info) {
            draw_center_info(state, se, ci_top, name_px, 255);
        }
    }

    if (ci_e && (state->version_mode || state->snap_mode) && !state->ver_fading)
        draw_alternate_buttons(state, ci_e);

    state->prev_focus = state->focus;
    state->prev_page = page;
    state->prev_selected = state->selected;

    if (partial) return;

    if (state->entry_count && state->timeout_active && state->timeout > 0) {
        UINT64 elapsed = efi_get_tick() - state->timeout_start;
        INTN remaining = state->timeout - (INTN)(elapsed / 1000);
        if (remaining > 0) {
            CHAR16 buf[40];
            SPrint(buf, sizeof(buf), L"Booting in %ds", (int)remaining);
            UINTN countdown_px = default_aux_text_px(state);
            INTN cw = (INTN)text_width_px(buf, countdown_px);
            int right = state->power_position == POWER_POS_BOTTOMLEFT;
            INTN margin = menu_side_inset(state) + 30;
            INTN cx = right ? (INTN)state->screen_width - margin - cw : margin;
            INTN cy = (INTN)state->screen_height - 30 - (INTN)countdown_px;
            if (state->power_icons && !power_on_top(state)) {
                INTN help_x = state->pwr_x[POWER_HELP];
                cx = right ? help_x - 14 - cw : help_x + state->pwr_w[POWER_HELP] + 14;
                if (state->clock_drawn && cx < state->clock_x + state->clock_w &&
                    cx + cw > state->clock_x && cy < state->clock_y + state->clock_h &&
                    cy + (INTN)countdown_px > state->clock_y)
                    cy = state->clock_y - (INTN)countdown_px - 8;
            }
            draw_text_px(state, buf, cx, cy, state->fg_color, countdown_px);
        }
    }
}
