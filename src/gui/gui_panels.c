/* gui_panels.c - power, version, snapshot and center-info panels */
#include "gui_internal.h"

static const struct { CHAR16 *label; int action; } POWER_ACTIONS[] = {
    { L"Shutdown", VISOR_ACTION_SHUTDOWN },
    { L"Reboot",   VISOR_ACTION_REBOOT   },
    { L"Firmware", VISOR_ACTION_FIRMWARE },
    [POWER_HELP] = { L"Help", VISOR_ACTION_BOOT },
};

int activate_power_action(gui_state_t *state, UINTN index) {
    if (index == POWER_HELP) {
        state->help_open = 1;
        state->timeout_active = 0;
        return 0;
    }
    state->action = POWER_ACTIONS[index].action;
    return 1;
}

static int power_action_uses_icon(gui_state_t *state, UINTN index, icon_t *icon) {
    return state->power_icons && (icon || index == POWER_HELP);
}

void layout_power(gui_state_t *state) {
    UINTN th      = default_power_px(state);
    UINTN line_h  = th + 18;
    UINTN margin  = clamp_uintn(ui_base(state) / 26, 28, 46);

    icon_t *icon[POWER_ACTION_COUNT] = {
        state->shutdown_icon, state->reboot_icon, state->firmware_icon
    };
    UINTN isz       = state->power_icon_size ? state->power_icon_size
                                             : default_power_icon_size(state);
    UINTN column_count = state->power_icons ? POWER_HELP : POWER_ACTION_COUNT;
    UINTN icon_count = 0;
    for (UINTN i = 0; i < column_count; i++)
        if (power_action_uses_icon(state, i, icon[i])) icon_count++;
    if (icon_count) {
        UINTN reserved = 2 * margin + (column_count - icon_count) * line_h
                       + icon_count * 16;
        if (state->screen_height > reserved) {
            UINTN max_icon = (state->screen_height - reserved) / icon_count;
            if (isz > max_icon) isz = max_icon;
        }
    }
    UINTN icon_line = isz + 16;

    UINTN block_h = icon_count * icon_line + (column_count - icon_count) * line_h;

    int right_side = power_on_right(state);
    int top_side   = power_on_top(state);
    INTN left = menu_side_inset(state) + (INTN)margin;
    INTN right = (INTN)state->screen_width - left;
    INTN bottom = (INTN)state->screen_height - (INTN)margin;

    INTN top = top_side ? (INTN)margin : bottom - (INTN)block_h;
    INTN y = top;

    for (UINTN i = 0; i < column_count; i++) {
        if (power_action_uses_icon(state, i, icon[i])) {
            INTN x = right_side ? right - (INTN)isz : left;
            state->pwr_x[i] = x; state->pwr_y[i] = y;
            state->pwr_w[i] = (INTN)isz; state->pwr_h[i] = (INTN)isz;
            y += icon_line;
        } else {
            UINTN tw = text_width_px(POWER_ACTIONS[i].label, th) + th / 5;
            INTN  x  = right_side ? right - (INTN)tw : left;
            state->pwr_x[i] = x; state->pwr_y[i] = y;
            state->pwr_w[i] = (INTN)tw; state->pwr_h[i] = (INTN)th;
            y += line_h;
        }
    }
    state->pwr_y0 = top;
    state->pwr_y1 = y;

    if (state->power_icons) {
        INTN help_y = top_side ? (INTN)margin : bottom - (INTN)icon_line;
        state->pwr_x[POWER_HELP] = right_side ? left : right - (INTN)isz;
        state->pwr_y[POWER_HELP] = help_y;
        state->pwr_w[POWER_HELP] = state->pwr_h[POWER_HELP] = (INTN)isz;
        if (help_y < state->pwr_y0) state->pwr_y0 = help_y;
        if (help_y + (INTN)icon_line > state->pwr_y1)
            state->pwr_y1 = help_y + (INTN)icon_line;
    }
}

void draw_power_actions(gui_state_t *state, int focus_idx, int live) {
    UINTN th = default_power_px(state);
    icon_t *icon[POWER_ACTION_COUNT] = {
        state->shutdown_icon, state->reboot_icon, state->firmware_icon
    };
    color_t key_color[POWER_ACTION_COUNT] = {
        state->shutdown_color, state->reboot_color, state->firmware_color,
        state->underline_color
    };
    color_t dim = { 0xC0, 0xC0, 0xC8 };
    if (state->accent_valid)
        dim = state->accent_roles[ROLE_ON_SURFACE_VARIANT];

    for (UINTN i = 0; i < POWER_ACTION_COUNT; i++) {
        int focused = ((int)i == focus_idx);
        if (power_action_uses_icon(state, i, icon[i])) {
            if (live && !(focused && state->blur)) continue;
            if (i == POWER_HELP) {
                UINTN size = (UINTN)state->pwr_w[i];
                draw_text_centered_px(state, L"?", state->pwr_x[i], size,
                                      state->pwr_y[i], key_color[i], size - size / 4);
            } else if (state->pwr_tint_on[i])
                draw_image_tinted_a(state, icon[i], state->pwr_x[i], state->pwr_y[i],
                                    (UINTN)state->pwr_w[i], key_color[i], 255);
            else
                draw_image_sized(state, icon[i], state->pwr_x[i], state->pwr_y[i],
                                 (UINTN)state->pwr_w[i]);
        } else {
            if (live && !focused) continue;
            CHAR16 *label = POWER_ACTIONS[i].label;
            INTN x = state->pwr_x[i], y = state->pwr_y[i];

            CHAR16 first[2] = { label[0], 0 };
            draw_text_px(state, first, x, y, key_color[i], th);
            draw_text_px(state, label + 1,
                         x + (INTN)text_width_px(first, th) + (INTN)(th / 5),
                         y, focused ? key_color[i] : dim, th);
        }
    }
}

void draw_help_overlay(gui_state_t *state) {
    boot_entry_t *entry = entry_at(state, state->selected);
    int panel_open = state->version_mode || state->snap_mode;
    int has_panels = entry && (entry->deploy_count > 1 || entry->snap_count > 0);
    int help_navigation = state->power_icons && !panel_open;
    const key_hint_t rows[] = {
        { L"V", has_panels ? L"Cycle available panels" : L"No alternate panels" },
        { entry || help_navigation ? L"Left / Right" : NULL,
          state->snap_mode ? L"Select a snapshot" : state->version_mode
          ? L"Select a deployment" : !help_navigation ? L"Select a boot entry"
          : entry && state->focus == FOCUS_ENTRIES ? L"Select entry / switch power and Help"
          : L"Switch between power and Help" },
        { entry && !panel_open ? L"1-9" : NULL, L"Boot entry by number" },
        { L"Enter", L"Boot / activate selection" },
        { entry && !panel_open && state->editor_enabled ? L"E" : NULL, L"Edit selected entry" },
#if VISOR_HAS_FILEBROWSE
        { !panel_open ? L"B" : NULL, L"Browse filesystems" },
#endif
        { L"S", L"Shut down" },
        { L"R", L"Reboot" },
        { L"F", L"Open firmware setup" },
        { L"Esc", panel_open ? L"Return to entry" : L"Open options / rescue" },
    };

    card_t c;
    card_metrics(state, &c);
    UINTN body_px = c.body_px > 18 ? 18 : c.body_px;
    UINTN count = 0, key_width = 0;
    for (UINTN i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        if (!rows[i].key) continue;
        UINTN width = text_width_px((CHAR16 *)rows[i].key, body_px);
        if (width > key_width) key_width = width;
        count++;
    }
    INTN buttons_h = (INTN)c.small_px + 14;
    INTN height = c.pad + (INTN)c.title_px + 24
                + (INTN)count * card_row_h(body_px) + 12 + buttons_h + c.pad / 2;
    fill_rect_alpha(state, 0, 0, state->screen_width, state->screen_height, COLOR_BLACK, 175);
    card_open(state, &c, 560, height);
    c.body_px = body_px;
    c.label_w = (INTN)(key_width + body_px);
    card_title(state, &c, L"Keyboard shortcuts", state->underline_color, COLOR_WHITE);
    card_rule(state, &c);
    for (UINTN i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
        if (rows[i].key) card_row(state, &c, rows[i].key, rows[i].label);
    const CHAR16 *buttons[] = {
        VISOR_HAS_FILEBROWSE && !panel_open ? L"Browse files" : NULL,
        has_panels ? L"Cycle panels" : NULL,
        L"Close (Esc)"
    };
    panel_buttons(state, state->help_hit, buttons, 3, c.x + c.pad,
                  c.y + c.h - c.pad / 2 - buttons_h, c.w - 2 * c.pad,
                  buttons_h, c.small_px, 1);
}

static UINTN center_info_width(gui_state_t *state, UINTN tenths) {
    INTN inset = menu_side_inset(state);
    UINTN width = state->screen_width * tenths / 10;
    if (!inset || power_on_top(state)) return width;

    /* Leave room for the bottom corners and the selection highlight. */
    INTN center = (INTN)state->screen_width / 2;
    INTN half = (center - inset) * 3 / 4;
    for (UINTN i = 0; i < POWER_ACTION_COUNT; i++) {
        INTN x = state->pwr_x[i], w = state->pwr_w[i];
        INTN room = (x > center ? x - center : center - x - w) - 32;
        if (w > 0 && room > 0 && room < half) half = room;
    }
    UINTN inner_width = (UINTN)(2 * half);
    return inner_width < width ? inner_width : width;
}

UINTN center_info_block_h(gui_state_t *state, UINTN name_px) {
    UINTN path_px = (name_px * 4) / 5; if (path_px < 10) path_px = 10;
    return state->show_names ? path_px : (name_px + 6 + path_px);
}

void draw_center_info(gui_state_t *state, boot_entry_t *e,
                             UINTN top_y, UINTN name_px, INTN master) {
    if (!e) return;
    if (master <= 0) return;
    if (master > 255) master = 255;

    int   want_name = !state->show_names;
    UINTN path_px = (name_px * 4) / 5; if (path_px < 10) path_px = 10;
    UINTN name_y  = top_y;
    UINTN path_y  = want_name ? top_y + name_px + 6 : top_y;

    color_t name_col;
    if (!entry_own_color(state, e, &name_col)) name_col = state->name_color;
    color_t dim = { state->name_color.r * 7 / 10,
                    state->name_color.g * 7 / 10,
                    state->name_color.b * 7 / 10 };

    CHAR16 *path = e->kernel_path ? e->kernel_path : L"";
    UINTN plen = 0; while (path[plen]) plen++;
    UINTN maxw = center_info_width(state, 9);

    CHAR16 tbuf[208];
    tbuf[0] = 0;
    UINTN off = 0;
    if (bls_rollback_active(e) || bls_exhausted(e)) {
        bls_status(e, tbuf, sizeof(tbuf));
        chop_to_width(tbuf, path_px, maxw);
        dim = (color_t){ 0xE0, 0xAF, 0x68 };
    } else while (1) {
        UINTN k = 0;
        if (off > 0) { tbuf[k++] = '.'; tbuf[k++] = '.'; tbuf[k++] = '.'; }
        for (UINTN i = off; i < plen && k < 207; i++) tbuf[k++] = path[i];
        tbuf[k] = 0;
        if (off >= plen || text_width_px(tbuf, path_px) <= maxw) break;
        off += 4;
    }

    UINTN nw = want_name ? text_fit_width_px(e->name, name_px, maxw, NULL) : 0;
    UINTN pw = text_width_px(tbuf, path_px);
    UINTN block_w = nw > pw ? nw : pw;
    UINTN block_h = (want_name ? name_px + 6 : 0) + path_px;
    INTN  cx = (INTN)state->screen_width / 2;

    if (state->blur) {
        INTN fpad = 16;
        draw_frost(state, cx - (INTN)block_w / 2 - fpad, (INTN)top_y - fpad,
                   (INTN)block_w + 2 * fpad, (INTN)block_h + 2 * fpad, master);
    }
    if (want_name)
        draw_text_fit_px_a(state, e->name, cx - (INTN)nw / 2, (INTN)name_y,
                           name_col, name_px, master, maxw);
    if (tbuf[0])
        draw_text_px_a(state, tbuf, cx - (INTN)pw / 2, (INTN)path_y, dim, path_px, master);
}

int v_cycle_next(gui_state_t *state) {
    boot_entry_t *se = entry_at(state, state->selected);
    if (!se) return 0;
    int cur = state->version_mode ? 1 : (state->snap_mode ? 2 : 0);
    int has_dep  = se->deploy_count > 1;
    int has_snap = se->snap_count > 0;
    for (int next = cur + 1; next <= 3; next++) {
        int n = next % 3;
        if (n == 1 && !has_dep) continue;
        if (n == 2 && !has_snap) continue;
        return n;
    }
    return 0;
}

static const CHAR16* v_panel_name(int panel) {
    if (panel == 1) return L"deployments";
    if (panel == 2) return L"snapshots";
    return L"entry";
}

void v_log_press(gui_state_t *state, boot_entry_t *entry) {
    int panel = state->version_mode ? 1 : (state->snap_mode ? 2 : 0);
    CHAR16 line[192];
    SPrint(line, sizeof(line),
           L"input: V pressed focus=%s selected=%d panel=%s deployments=%d snapshots=%d",
           state->focus == FOCUS_ENTRIES ? L"entries" : L"power",
           (int)state->selected, v_panel_name(panel),
           entry ? (int)entry->deploy_count : 0,
           entry ? (int)entry->snap_count : 0);
    efi_log(line);
    if (entry && entry->name) efi_log(entry->name);
}

void v_cycle_engage(gui_state_t *state, int what) {
    boot_entry_t *se = entry_at(state, state->selected);
    int cur = state->version_mode ? 1 : (state->snap_mode ? 2 : 0);
    CHAR16 line[96];
    SPrint(line, sizeof(line), L"input: V panel %s -> %s",
           v_panel_name(cur), v_panel_name(what));
    efi_log(line);
    if (what == cur) return;
    int anim = gui_animation_on(state);

    if (what == 1 && se) { se->deploy_sel = se->deploy_default; bls_apply_deployment(se); }
    if (what == 2 && se) { se->snap_sel = 0; state->snap_scroll = 0; }

    if (!anim) {
        state->version_mode = (what == 1);
        state->snap_mode    = (what == 2);
        state->ver_fading = 0; state->ver_next = 0;
        return;
    }
    if (cur == 0) {
        state->version_mode = (what == 1);
        state->snap_mode    = (what == 2);
        state->ver_what = what;
        state->ver_dir = 1; state->ver_frame = 0; state->ver_fading = 1;
        state->ver_next = 0;
    } else {
        state->ver_what = cur;
        state->ver_dir = -1; state->ver_frame = 0; state->ver_fading = 1;
        state->ver_next = what;
    }
}

void open_alternate(gui_state_t *state) {
    boot_entry_t *e = entry_at(state, state->selected);
    v_log_press(state, e);
    if (state->focus == FOCUS_ENTRIES && e && (e->deploy_count > 1 || e->snap_count)) {
        state->timeout_active = 0;
        v_cycle_engage(state, v_cycle_next(state));
    }
}

void move_alternate(gui_state_t *state, int step) {
    boot_entry_t *e = entry_at(state, state->selected);
    if (!e) return;
    int snap = state->snap_mode;
    UINTN *selection = snap ? &e->snap_sel : &e->deploy_sel;
    UINTN count = snap ? e->snap_count : e->deploy_count;
    if (step < 0 && *selection > 0) (*selection)--;
    else if (step > 0 && *selection + 1 < count) (*selection)++;
    else return;
    if (!snap) bls_apply_deployment(e);
}

void close_alternate(gui_state_t *state) {
    boot_entry_t *e = entry_at(state, state->selected);
    if (state->version_mode && e) {
        e->deploy_sel = e->deploy_default;
        bls_apply_deployment(e);
    }
    if (state->center_info || !gui_animation_on(state)) {
        state->version_mode = state->snap_mode = 0;
        state->ver_fading = state->ver_next = 0;
    } else {
        state->ver_what = state->snap_mode ? 2 : 1;
        state->ver_dir = -1;
        state->ver_frame = 0;
        state->ver_fading = 1;
        state->ver_next = 0;
    }
}

int boot_alternate(gui_state_t *state) {
    boot_entry_t *e = entry_at(state, state->selected);
    if (!e) return 0;
    if (state->snap_mode) {
        if (e->snap_sel >= e->snap_count) return 0;
        snapshot_t *s = &e->snapshots[e->snap_sel];
        CHAR16 *cmdline = s->cmdline ? efi_strdup(s->cmdline) : NULL;
        CHAR16 *kernel = s->kernel ? efi_strdup(s->kernel) : NULL;
        CHAR16 *initrd = s->initrd ? efi_strdup(s->initrd) : NULL;
        if ((s->cmdline && !cmdline) || (s->kernel && !kernel) || (s->initrd && !initrd)) {
            if (cmdline) efi_free_pool(cmdline);
            if (kernel) efi_free_pool(kernel);
            if (initrd) efi_free_pool(initrd);
            efi_log(L"Cannot allocate snapshot boot options");
            return 0;
        }
        if (state->override_cmdline) efi_free_pool(state->override_cmdline);
        if (state->override_kernel_path) efi_free_pool(state->override_kernel_path);
        if (state->override_initrd_path) efi_free_pool(state->override_initrd_path);
        state->override_cmdline = cmdline;
        state->override_kernel_path = kernel;
        state->override_initrd_path = initrd;
        state->override_initrd_set = initrd != NULL;
    }
    state->action = VISOR_ACTION_BOOT;
    return 1;
}

void draw_alternate_buttons(gui_state_t *state, boot_entry_t *e) {
    UINTN selected = state->snap_mode ? e->snap_sel : e->deploy_sel;
    UINTN count = state->snap_mode ? e->snap_count : e->deploy_count;
    const CHAR16 *buttons[] = {
        L"Close", selected ? L"Previous" : NULL,
        selected + 1 < count ? L"Next" : NULL, L"Boot"
    };
    INTN width = (INTN)center_info_width(state, 7);
    if (width > 440) width = 440;
    panel_buttons(state, state->alternate_hit, buttons, 4,
                  ((INTN)state->screen_width - width) / 2,
                  (INTN)state->screen_height - 41, width, 28, 14, 1);
}

static const CHAR16* deploy_role_str(int role) {
    if (role == DEPLOY_CURRENT)  return L"current";
    if (role == DEPLOY_ROLLBACK) return L"rollback";
    if (role == DEPLOY_PINNED)   return L"pinned";
    return L"older";
}

void draw_version_info(gui_state_t *state, boot_entry_t *e,
                              UINTN top_y, UINTN name_px, INTN master) {
    if (!e || e->deploy_count == 0 || master <= 0) return;
    if (master > 255) master = 255;
    UINTN sel = e->deploy_sel; if (sel >= e->deploy_count) sel = 0;
    deployment_t *d = &e->deployments[sel];

    UINTN path_px = (name_px * 4) / 5; if (path_px < 10) path_px = 10;
    color_t name_col;
    if (!entry_own_color(state, e, &name_col)) name_col = state->name_color;
    color_t line_col = { state->name_color.r * 7 / 10,
                         state->name_color.g * 7 / 10,
                         state->name_color.b * 7 / 10 };
    if (d->role == DEPLOY_ROLLBACK) line_col = (color_t){ 0xE0, 0xAF, 0x68 };
    else if (d->role == DEPLOY_PINNED) line_col = (color_t){ 0x7A, 0xA2, 0xF7 };

    CHAR16 line[176];
    if (d->tries_left >= 0) {
        bls_status(e, line, sizeof(line));
    } else {
        SPrint(line, sizeof(line), L"<  %s   %s   %d/%d  >",
               d->version ? d->version : L"?", deploy_role_str(d->role),
               (int)(sel + 1), (int)e->deploy_count);
    }

    UINTN name_y = top_y;
    UINTN line_y = top_y + name_px + 6;
    UINTN maxw = center_info_width(state, 9);
    chop_to_width(line, path_px, maxw);
    UINTN nw = text_fit_width_px(e->name, name_px, maxw, NULL);
    UINTN lw = text_width_px(line, path_px);
    UINTN block_w = nw > lw ? nw : lw;
    UINTN block_h = name_px + 6 + path_px;
    INTN  cx = (INTN)state->screen_width / 2;

    if (state->blur) {
        INTN fpad = 16;
        draw_frost(state, cx - (INTN)block_w / 2 - fpad, (INTN)top_y - fpad,
                   (INTN)block_w + 2 * fpad, (INTN)block_h + 2 * fpad, master);
    }
    draw_text_fit_px_a(state, e->name, cx - (INTN)nw / 2, (INTN)name_y,
                       name_col, name_px, master, maxw);
    draw_text_px_a(state, line, cx - (INTN)lw / 2, (INTN)line_y, line_col,
                   path_px, master);
}

void snap_metrics(gui_state_t *state, boot_entry_t *e, UINTN name_px,
                         INTN avail_top, UINTN *head_h, UINTN *row_h,
                         UINTN *rows, INTN *bottom) {
    UINTN path_px = (name_px * 4) / 5; if (path_px < 10) path_px = 10;
    *row_h  = path_px + 12;
    *head_h = name_px + 14;
    *bottom = (INTN)state->screen_height - 48;
    INTN avail = *bottom - avail_top - (INTN)*head_h;
    INTN fit = avail > (INTN)*row_h ? avail / (INTN)*row_h : 1;
    UINTN r = (UINTN)fit;
    if (e->snap_count < r) r = e->snap_count;
    if (r > 8) r = 8;
    if (r < 1) r = 1;
    *rows = r;
}

static void snap_head_text(CHAR16 *dst, UINTN cap, boot_entry_t *e,
                           UINTN name_px, UINTN maxw) {
    CHAR16 suffix[48];
    SPrint(suffix, sizeof(suffix), L"   snapshot %d/%d",
           (int)(e->snap_sel + 1), (int)e->snap_count);
    UINTN sw = text_width_px(suffix, name_px);
    UINTN name_maxw = maxw > sw + 2 ? maxw - sw - 2 : 0;
    UINTN chars = 0;
    UINTN nw = e->name ? text_fit_width_px(e->name, name_px, name_maxw, &chars) : 0;
    UINTN full = e->name ? text_width_px(e->name, name_px) : 0;

    UINTN k = 0;
    if (e->name) {
        for (UINTN i = 0; i < chars && k + 1 < cap; i++)
            dst[k++] = e->name[i];
    }
    if (nw < full && name_maxw > 0) {
        for (UINTN i = 0; i < 3 && k + 1 < cap; i++)
            dst[k++] = L'.';
    }
    for (UINTN i = 0; suffix[i] && k + 1 < cap; i++)
        dst[k++] = suffix[i];
    dst[k] = 0;
    chop_to_width(dst, name_px, maxw);
}

void draw_snap_info(gui_state_t *state, boot_entry_t *e,
                           UINTN name_px, INTN master, INTN expand_pm,
                           INTN avail_top) {
    if (!e || e->snap_count == 0 || master <= 0) return;
    if (master > 255) master = 255;
    if (expand_pm < 0) expand_pm = 0;
    if (expand_pm > 1000) expand_pm = 1000;

    UINTN path_px = (name_px * 4) / 5; if (path_px < 10) path_px = 10;
    UINTN head_h, row_h, rows; INTN bottom;
    snap_metrics(state, e, name_px, avail_top, &head_h, &row_h, &rows, &bottom);

    if (e->snap_sel >= e->snap_count) e->snap_sel = e->snap_count - 1;
    if (e->snap_sel < state->snap_scroll) state->snap_scroll = e->snap_sel;
    if (e->snap_sel >= state->snap_scroll + rows)
        state->snap_scroll = e->snap_sel - rows + 1;
    if (state->snap_scroll + rows > e->snap_count)
        state->snap_scroll = e->snap_count - rows;

    UINTN list_h     = rows * row_h;
    UINTN list_shown = (UINTN)((INT64)list_h * expand_pm / 1000);
    UINTN block_h    = head_h + list_shown;
    INTN  top        = bottom - (INTN)block_h;

    UINTN maxw = center_info_width(state, 8);
    CHAR16 head[144], line[192];
    snap_head_text(head, 144, e, name_px, maxw);
    UINTN block_w = text_width_px(head, name_px);
    for (UINTN i = 0; i < rows && state->snap_scroll + i < e->snap_count; i++) {
        snapshot_t *s = &e->snapshots[state->snap_scroll + i];
        SPrint(line, sizeof(line), L"  #%s   %s   %s", s->id,
               s->date ? s->date : L"", s->desc ? s->desc : L"");
        chop_to_width(line, path_px, maxw);
        UINTN w = text_width_px(line, path_px);
        if (w > block_w) block_w = w;
    }

    INTN cx = (INTN)state->screen_width / 2;
    if (state->blur) {
        INTN fpad = 16;
        draw_frost(state, cx - (INTN)block_w / 2 - fpad, top - fpad,
                   (INTN)block_w + 2 * fpad, (INTN)block_h + 2 * fpad, master);
    }

    color_t name_col;
    if (!entry_own_color(state, e, &name_col)) name_col = state->name_color;
    color_t dim = { state->name_color.r * 6 / 10,
                    state->name_color.g * 6 / 10,
                    state->name_color.b * 6 / 10 };
    color_t sel_col = state->underline_color;

    UINTN hw = text_width_px(head, name_px);
    draw_text_px_a(state, head, cx - (INTN)hw / 2, top, name_col, name_px, master);

    INTN lx = cx - (INTN)block_w / 2;
    INTN y  = top + (INTN)head_h;
    for (UINTN i = 0; i < rows && state->snap_scroll + i < e->snap_count; i++) {
        if (y + (INTN)row_h > top + (INTN)block_h + 1) break;
        UINTN gi = state->snap_scroll + i;
        snapshot_t *s = &e->snapshots[gi];
        int selr = (gi == e->snap_sel);
        SPrint(line, sizeof(line), L"%s#%s   %s   %s",
               selr ? L"> " : L"  ", s->id,
               s->date ? s->date : L"", s->desc ? s->desc : L"");
        chop_to_width(line, path_px, maxw);
        draw_text_px_a(state, line, lx, y, selr ? sel_col : dim, path_px, master);
        y += (INTN)row_h;
    }
}
