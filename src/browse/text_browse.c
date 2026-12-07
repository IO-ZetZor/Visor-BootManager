/* text_browse.c - file browser in the recovery shell (feature: filebrowse) */
#include "text_menu_internal.h"

void list_dir(UINTN *row, UINTN rows, UINTN cols, CHAR16 *path) {
    CHAR16 *p = (path && path[0]) ? path : L"\\";
    EFI_FILE_PROTOCOL *root = efi_boot_volume_root();
    if (!root) {
        out_line(row, rows, cols, VT_DIM, L"boot volume is not readable");
        return;
    }
    EFI_FILE_PROTOCOL *dir = efi_open_dir(root, p);
    if (!dir) {
        root->Close(root);
        out_line(row, rows, cols, VT_DIM, L"directory not found or unreadable");
        return;
    }
    CHAR16 name[128];
    int is_dir = 0;
    int any = 0;
    while (*row < rows - 1 && efi_read_dirent(dir, name, 128, &is_dir)) {
        CHAR16 buf[180];
        SPrint(buf, sizeof(buf), L"%s%s", name, is_dir ? L"\\" : L"");
        out_line(row, rows, cols, is_dir ? VT_PATH : VT_NORMAL, buf);
        any = 1;
    }
    if (!any) out_line(row, rows, cols, VT_DIM, L"(empty)");
    dir->Close(dir);
    root->Close(root);
}

static void browse_clamp_scroll(fb_t *s, UINTN win) {
    if (s->cursor < s->scroll) s->scroll = s->cursor;
    if (s->cursor - s->scroll >= win)
        s->scroll = s->cursor - win + 1;
    UINTN max_scroll = s->entry_count > win ? s->entry_count - win : 0;
    if (s->scroll > max_scroll) s->scroll = max_scroll;
}

int browse_run(gui_state_t *state, UINTN rows, UINTN cols, CHAR16 *initial) {
    fb_t s;
    if (!fb_init(&s)) return TEXT_BROWSE_UNAVAILABLE;

    CHAR16 *status = NULL;
    if (initial && initial[0] && !fb_set_path(&s, initial))
        status = L"Directory path is too long";
    fb_list(&s);

    int dirty = 1;
    int result = -1;
    UINTN win = 1;
    EFI_INPUT_KEY key;
    ST->ConOut->EnableCursor(ST->ConOut, FALSE);

    for (;;) {
        if (dirty) {
            ST->ConOut->ClearScreen(ST->ConOut);
            UINTN r = 0;
            CHAR16 head[FB_PATH_MAX + 32];
            CHAR16 *label = s.vols[s.vol_cur].label;
            SPrint(head, sizeof(head), L"browse   [%s]   %s", label ? label : L"?", s.path);
            out_line(&r, rows, cols, VT_TITLE, head);
            out_line(&r, rows, cols, VT_DIM,
                     L"Enter open/boot   Backspace/Left up   Tab/Right volume   Esc quit");
            if (s.loading)
                out_line(&r, rows, cols, VT_NORMAL, L"Reading directory...");
            if (s.read_error)
                out_line(&r, rows, cols, VT_NORMAL, s.entry_count
                         ? L"Directory read stopped on an error"
                         : L"Could not read directory");
            if (s.truncated)
                out_line(&r, rows, cols, VT_NORMAL, L"Directory listing incomplete");
            if (status) out_line(&r, rows, cols, VT_NORMAL, status);

            win = (r + 1 < rows) ? rows - r - 1 : 1;
            browse_clamp_scroll(&s, win);
            for (UINTN i = 0; i < win && s.scroll + i < s.entry_count; i++) {
                fb_entry_t *e = &s.entries[s.scroll + i];
                int sel = (s.scroll + i == s.cursor);
                CHAR16 buf[FB_NAME_MAX + 32];
                if (e->is_dir) {
                    SPrint(buf, sizeof(buf), L"%s%s\\", sel ? L"> " : L"  ", e->name);
                } else {
                    CHAR16 sz[24];
                    fb_format_size(e->size, sz, sizeof(sz));
                    SPrint(buf, sizeof(buf), L"%s%s  %s", sel ? L"> " : L"  ", e->name, sz);
                }
                out_line(&r, rows, cols,
                         sel ? VT_SEL : (e->is_dir ? VT_PATH : VT_NORMAL), buf);
            }
            if (!s.loading && !s.entry_count && !s.read_error && !s.truncated)
                out_line(&r, rows, cols, VT_DIM, L"(empty)");
            if (rows > 1)
                left_line(rows - 1, cols, VT_DIM,
                          L"Up/Down move   PgUp/PgDn page   Home/End jump");
            dirty = 0;
        }

        EFI_STATUS ks = ST->ConIn->ReadKeyStroke(ST->ConIn, &key);
        if (EFI_ERROR(ks)) {
            if (s.loading) {
                if (fb_poll(&s)) dirty = 1;
            } else {
                efi_sleep(30);
            }
            continue;
        }

        if (key.UnicodeChar == 0x0D) {
            fb_entry_t *e = fb_cursor(&s);
            if (e && e->is_dir) {
                status = fb_enter(&s) ? NULL : L"Cannot enter directory";
                dirty = 1;
            } else if (e) {
                int r = fb_boot_apply(&s, state);
                if (r == 1) {
                    result = VISOR_ACTION_RETRY;
                    break;
                }
                status = r == 2 ? L"Initrd override set. Exit and type 'boot' to use it"
                                : L"Cannot boot this file";
                dirty = 1;
            }
        } else if (key.UnicodeChar == 0x1B || key.UnicodeChar == 'q' ||
                   key.UnicodeChar == 'Q' ||
                   (key.UnicodeChar == 0 && key.ScanCode == SCAN_ESC)) {
            break;
        } else if (key.UnicodeChar == 0x08 ||
                   (key.UnicodeChar == 0 && key.ScanCode == SCAN_LEFT)) {
            if (fb_up(&s)) { status = NULL; dirty = 1; }
        } else if (key.UnicodeChar == 0x09 ||
                   (key.UnicodeChar == 0 && key.ScanCode == SCAN_RIGHT)) {
            if (s.vol_count > 1) {
                fb_switch_volume(&s, 1);
                status = NULL;
                dirty = 1;
            }
        } else if (key.UnicodeChar == 0) {
            UINTN before = s.cursor;
            int page = (int)(win < s.entry_count ? win : s.entry_count);
            switch (key.ScanCode) {
            case SCAN_UP:        fb_move(&s, -1); break;
            case SCAN_DOWN:      fb_move(&s, 1); break;
            case SCAN_PAGE_UP:   fb_move(&s, -page); break;
            case SCAN_PAGE_DOWN: fb_move(&s, page); break;
            case SCAN_HOME:      s.cursor = 0; break;
            case SCAN_END:       s.cursor = s.entry_count ? s.entry_count - 1 : 0; break;
            }
            if (s.cursor != before) dirty = 1;
        }
    }

    fb_free(&s);
    ST->ConOut->EnableCursor(ST->ConOut, TRUE);
    return result;
}
