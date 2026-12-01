/* gui_background.c - wallpaper, logo and animated background painting */
#include "gui_internal.h"

#define DEFAULT_BACKGROUND_PATH L"\\EFI\\visor\\backgrounds\\default.png"

void gui_set_background(gui_state_t *state, CHAR16 *path) {
    if (state->background && state->background->pixels) {
        if (state->background->scaled) efi_free_pool(state->background->scaled);
        efi_free_pool(state->background->pixels);
        efi_free_pool(state->background);
    }
    state->background = NULL;
    if (state->bg_anim) {
        anim_free(state->bg_anim);
        state->bg_anim = NULL;
    }
    blur_free(state);
    state->bg_gen++;
    if (state->background_path) {
        efi_free_pool(state->background_path);
    }

    state->background_path = efi_strdup(path);

    int kind = path_anim_kind(path);
    {
        CHAR16 dbg[80];
        SPrint(dbg, sizeof(dbg), L"  anim kind=%d for ", kind);
        UINTN dl = 0; while (dbg[dl]) dl++;
        UINTN pi = 0;
        while (path[pi] && dl < 78) { dbg[dl++] = path[pi++]; }
        dbg[dl] = 0;
        efi_log(dbg);
    }
    if (kind >= 1 && kind <= 3) {
        icon_t *first = NULL;
        anim_t *a = gui_load_anim(path, &first,
                                  state->screen_width, state->screen_height);
        if (a) {
            if (a->frame_count > 1) {
                state->bg_anim = a;
            } else {
                anim_free(a);
            }
            state->background = first;
        } else {
            efi_log(L"  ERROR: animation decode failed");
        }
    } else {
        state->background = gui_load_image(path);
    }

    if (!state->background && efi_strcmp(path, DEFAULT_BACKGROUND_PATH) != 0) {
        efi_log(L"  WARN: background unusable - falling back to default background");
        state->background = gui_load_image(DEFAULT_BACKGROUND_PATH);
        if (state->background)
            efi_log(L"  background: default fallback loaded");
        else
            efi_log(L"  WARN: default background missing too - using solid colour");
    }
}

#define DEFAULT_LOGO_PATH L"\\EFI\\visor\\logo.png"

void gui_set_logo(gui_state_t *state, CHAR16 *path) {
    if (state->logo && state->logo->pixels) {
        if (state->logo->scaled) efi_free_pool(state->logo->scaled);
        efi_free_pool(state->logo->pixels);
        efi_free_pool(state->logo);
    }
    state->logo = NULL;

    CHAR16 *want = (path && path[0]) ? path : DEFAULT_LOGO_PATH;
    state->logo = gui_load_image(want);

    if (!state->logo && efi_strcmp(want, DEFAULT_LOGO_PATH) != 0) {
        efi_log(L"  WARN: logo unusable - falling back to default logo");
        state->logo = gui_load_image(DEFAULT_LOGO_PATH);
    }
    if (!state->logo)
        efi_log(L"  WARN: no logo image - drawing the title alone");
}

#define ANIM_MAX_SKIP 8


/**
 * Load the optional splash picture.
 *
 * PNG and BMP decode directly; GIF, MP4/MOV/M4V and VBG are decoded through
 * the animation loaders and only their first frame is kept - the splash is a
 * still. A path that cannot be decoded is logged and ignored: the splash then
 * falls back to the composed frame, so a bad splash_image can never cost a
 * boot.
 *
 * @param[in,out] state GUI state that receives the image.
 * @param[in]     path  Path to the picture, or an empty string to clear it.
 */
void gui_set_splash(gui_state_t *state, CHAR16 *path) {
    if (state->splash_img && state->splash_img->pixels) {
        if (state->splash_img->scaled) efi_free_pool(state->splash_img->scaled);
        efi_free_pool(state->splash_img->pixels);
        efi_free_pool(state->splash_img);
    }
    state->splash_img = NULL;
    if (!path || !path[0]) return;

    efi_log(L"  loading splash image");
    state->splash_img = gui_load_image(path);
    if (!state->splash_img) {
        /* GIF, MP4/MOV/M4V and Visor's own VBG are recognised by content, not
         * by extension, so the still frame can come from any of them.  Only
         * the first frame is painted: the splash is the image the kernel
         * paints over, not a clip to play. */
        icon_t *first = NULL;
        anim_t *a = gui_load_anim(path, &first, 0, 0);
        if (a) anim_free(a);
        state->splash_img = first;
    }
    if (!state->splash_img) {
        efi_log(L"  WARN: splash_image failed to load/decode - using the composed frame");
    } else {
        efi_log(L"  splash image loaded");
    }
}

/* Dimensions after uniformly scaling the image to cover the framebuffer. */
static void cover_dimensions(UINTN sw, UINTN sh, UINTN iw, UINTN ih,
                             UINTN *w, UINTN *h) {
    if ((UINT64)sh * iw >= (UINT64)sw * ih) {
        *w = (UINT64)iw * sh / ih;
        *h = sh;
    } else {
        *w = sw;
        *h = (UINT64)ih * sw / iw;
    }
}

static int anim_build_maps(anim_t *a, UINTN dw, UINTN dh) {
    if (a->xmap && a->ymap && a->map_w == dw && a->map_h == dh) return 1;

    if (a->xmap) { efi_free_pool(a->xmap); a->xmap = NULL; }
    if (a->ymap) { efi_free_pool(a->ymap); a->ymap = NULL; }
    a->map_w = a->map_h = 0;

    if (!dw || !dh) return 0;

    UINTN *xm = efi_allocate_pool(dw * sizeof(UINTN));
    UINTN *ym = efi_allocate_pool(dh * sizeof(UINTN));
    if (!xm || !ym) {
        if (xm) efi_free_pool(xm);
        if (ym) efi_free_pool(ym);
        return 0;
    }

    UINTN w, h;
    cover_dimensions(dw, dh, a->width, a->height, &w, &h);
    UINTN x0 = (w - dw) / 2, y0 = (h - dh) / 2;
    for (UINTN x = 0; x < dw; x++)
        xm[x] = ((x0 + x) * a->width) / w;
    for (UINTN y = 0; y < dh; y++)
        ym[y] = ((y0 + y) * a->height) / h * a->width;

    a->xmap = xm;
    a->ymap = ym;
    a->map_w = dw;
    a->map_h = dh;
    return 1;
}

static UINT8 g_dim195[256];
static int g_dim195_ready = 0;

static void build_dim195(void) {
    for (int i = 0; i < 256; i++) g_dim195[i] = (UINT8)((i * 195) / 255);
    g_dim195_ready = 1;
}

static UINT32 dim_pixel(UINT32 c) {
    return 0xFF000000u |
           ((UINT32)g_dim195[(c >> 16) & 0xFF] << 16) |
           ((UINT32)g_dim195[(c >> 8) & 0xFF] << 8) |
           (UINT32)g_dim195[c & 0xFF];
}

static UINT32 mix_rgb(UINT32 a, UINT32 b, UINT32 weight) {
    UINT32 inv = 256 - weight;
    const UINT32 rb = 0x00FF00FFu, g = 0x0000FF00u;
    return ((((a & rb) * inv + (b & rb) * weight) >> 8) & rb) |
           ((((a & g) * inv + (b & g) * weight) >> 8) & g);
}

static void draw_still_background(gui_state_t *state, const icon_t *bg) {
    UINTN sw = state->screen_width, sh = state->screen_height;
    UINTN iw = bg->width, ih = bg->height;
    UINTN w, h;
    cover_dimensions(sw, sh, iw, ih, &w, &h);
    UINTN x0 = (w - sw) / 2, y0 = (h - sh) / 2;

    /* 16.16 source coordinates, mapping pixel centers. At either end the
     * edge pixel extends over the part of the filter outside the image. */
    UINT64 dx = ((UINT64)iw << 16) / w, dy = ((UINT64)ih << 16) / h;
    INT64 xstart = (INT64)(x0 * dx + dx / 2) - 32768;
    INT64 fy = (INT64)(y0 * dy + dy / 2) - 32768;
    for (UINTN y = 0; y < sh; y++, fy += (INT64)dy) {
        UINT32 *dst = state->backbuffer + y * sw;
        UINT64 sy = fy < 0 ? 0 : (UINT64)fy;
        UINTN row = sy >> 16;
        const UINT32 *top = bg->pixels + row * iw;
        if (w == iw && h == ih) {
            for (UINTN x = 0; x < sw; x++)
                dst[x] = top[x0 + x] | 0xFF000000u;
            continue;
        }
        const UINT32 *bottom = row + 1 < ih ? top + iw : top;
        UINT32 wy = (sy >> 8) & 255;
        INT64 fx = xstart;
        for (UINTN x = 0; x < sw; x++, fx += (INT64)dx) {
            UINT64 sx = fx < 0 ? 0 : (UINT64)fx;
            UINTN col = sx >> 16, next = col + (col + 1 < iw);
            UINT32 wx = (sx >> 8) & 255;
            dst[x] = 0xFF000000u | mix_rgb(mix_rgb(top[col], top[next], wx),
                                         mix_rgb(bottom[col], bottom[next], wx), wy);
        }
    }
}

int gui_draw_background(gui_state_t *state) {
    UINTN dst_width  = state->screen_width;
    UINTN dst_height = state->screen_height;

    if (!state->backbuffer || !dst_width || !dst_height) return 0;

    anim_t *a = state->bg_anim;
    if (a && a->canvas && a->width && a->height &&
        anim_build_maps(a, dst_width, dst_height)) {
        if (!g_dim195_ready) build_dim195();
        UINT32 *src = a->canvas;
        UINT32 *dst = state->backbuffer;
        UINT32 fill = dim_pixel(color_to_u32(state->bg_color));

        for (UINTN y = 0; y < dst_height; y++) {
            UINTN rowbase = a->ymap[y];
            UINT32 *drow = dst + y * dst_width;
            const UINT32 *srow = src + rowbase;
            for (UINTN x = 0; x < dst_width; x++) {
                UINT32 pixel = srow[a->xmap[x]];
                drow[x] = (pixel & 0xFF000000u) ? dim_pixel(pixel) : fill;
            }
        }
        return 1;
    }

    icon_t *bg = state->background;
    if (!bg || !bg->pixels || !bg->width || !bg->height) {

        gui_fill_rect(state, 0, 0, state->screen_width, state->screen_height, state->bg_color);
        return 0;
    }

    draw_still_background(state, bg);
    return 0;
}


/**
 * Cover-scale an icon onto the whole screen.
 *
 * Keeps the aspect ratio, scales by the larger factor, centres the overflow
 * and lets it fall off the edges: a square draw would stretch a 16:9 picture,
 * and the icon scaler only takes one dimension, so this samples the source
 * per destination pixel instead. Source alpha is blended over the pixels that
 * are already there.
 *
 * @param[in,out] state GUI state whose backbuffer is drawn into.
 * @param[in]     icon  Image to draw; NULL or empty is a no-op.
 */
static void draw_image_cover(gui_state_t *state, icon_t *icon) {
    if (!icon || !icon->pixels || !icon->width || !icon->height) return;
    UINTN sw = state->screen_width, sh = state->screen_height;
    UINTN iw = icon->width, ih = icon->height;
    if (!sw || !sh) return;

    UINTN dw, dh;
    cover_dimensions(sw, sh, iw, ih, &dw, &dh);
    /* Cover fit overflows on at least one axis; the overflow is centred, so the
     * offsets go negative and the loops below skip the off-screen rows. */
    INTN x0 = ((INTN)sw - (INTN)dw) / 2;
    INTN y0 = ((INTN)sh - (INTN)dh) / 2;

    for (UINTN y = 0; y < dh && (y0 + (INTN)y) < (INTN)sh; y++) {
        INTN py = y0 + (INTN)y;
        if (py < 0) continue;
        UINTN sy = y * ih / dh;
        if (sy >= ih) sy = ih - 1;
        for (UINTN x = 0; x < dw && (x0 + (INTN)x) < (INTN)sw; x++) {
            INTN px = x0 + (INTN)x;
            if (px < 0) continue;
            UINTN sx = x * iw / dw;
            if (sx >= iw) sx = iw - 1;

            UINT32 p = icon->pixels[sy * iw + sx];
            UINTN cov = (p >> 24) & 0xFF;
            if (cov == 0) continue;
            UINT8 sr = (p >> 16) & 0xFF, sg = (p >> 8) & 0xFF, sb = p & 0xFF;

            UINT32 *dest = get_pixel(state, (UINTN)px, (UINTN)py);
            if (!dest) continue;
            UINT8 br = (*dest >> 16) & 0xFF, bg = (*dest >> 8) & 0xFF, bb = *dest & 0xFF;
            UINT8 nr = (UINT8)((sr * cov + br * (255 - cov)) / 255);
            UINT8 ng = (UINT8)((sg * cov + bg * (255 - cov)) / 255);
            UINT8 nb = (UINT8)((sb * cov + bb * (255 - cov)) / 255);
            *dest = (0xFFu << 24) | (nr << 16) | (ng << 8) | nb;
        }
    }
}

/**
 * gui_draw_splash - paint the boot splash frame.
 *
 * Draws the wallpaper, then the logo and the title centred as one block, and
 * presents it.  This is a still frame, not an animation: it exists so the
 * handover to the kernel never shows a text screen, and so the kernel (or the
 * distro's own splash) paints over an image that already looks like a splash
 * instead of over a black screen.
 *
 * @param  state  GUI state, already wired from the configuration.
 *
 * @retval 1  the splash was painted and presented
 * @retval 0  no usable framebuffer, nothing was drawn
 */
int gui_draw_splash(gui_state_t *state) {
    if (!state || !state->backbuffer || !state->screen_width ||
        !state->screen_height)
        return 0;

    UINTN sw = state->screen_width;
    UINTN sh = state->screen_height;

    /* A user-supplied splash picture wins outright: it is theirs to design,
     * so nothing is composed on top of it.  Scaled to cover, centred. */
    if (state->splash_img && state->splash_img->pixels &&
        state->splash_img->width && state->splash_img->height) {
        gui_fill_rect(state, 0, 0, (INTN)sw, (INTN)sh, state->bg_color);
        draw_image_cover(state, state->splash_img);
        gui_present(state);
        return 1;
    }

    gui_draw_background(state);

    UINTN base     = ui_base(state);
    UINTN title_px = state->title_size ? state->title_size : default_title_px(state);
    UINTN logo_px  = state->logo_size ? state->logo_size : base / 6;
    if (logo_px < 24) logo_px = 24;
    if (logo_px > sw / 3) logo_px = sw / 3;

    int have_logo  = state->logo && state->logo->pixels &&
                     state->logo_mode != LOGO_MODE_OFF;
    /* Same rule as the menu: a logo set to "only" replaces the title. */
    int have_title = state->show_title && !(have_logo && state->logo_mode == LOGO_MODE_ONLY);
    CHAR16 *title  = (state->title && state->title[0]) ? state->title : L"Visor";
    UINTN title_maxw = sw * 3 / 4;
    UINTN title_w  = have_title ? text_fit_width_px(title, title_px, title_maxw, NULL) : 0;

    UINTN gap   = title_px / 3;
    UINTN block = (have_logo ? logo_px : 0) +
                  ((have_logo && have_title) ? gap : 0) +
                  (have_title ? title_px : 0);
    INTN  y = (INTN)((sh > block ? sh - block : 0) / 2);

    if (have_logo) {
        draw_image_sized(state, state->logo, (sw - logo_px) / 2, (UINTN)y, logo_px);
        y += (INTN)(logo_px + gap);
    }
    if (have_title)
        draw_text_fit_px_a(state, title, (INTN)((sw - title_w) / 2), y,
                           state->title_color, title_px, 255, title_maxw);

    gui_present(state);
    return 1;
}

int anim_tick(gui_state_t *state) {
    anim_t *a = state->bg_anim;
    if (!a || a->frame_count < 2) return 0;

    UINT64 now = efi_get_tick();

    if (!a->next_ms) {
        a->next_ms = now + a->cur_delay;
        return 0;
    }
    if (now < a->next_ms) return 0;

    UINTN step = a->cur_delay ? a->cur_delay : 10;
    UINTN late = (UINTN)(now - a->next_ms);
    UINTN skip = 1 + late / step;
    int   clamped = skip > ANIM_MAX_SKIP;
    if (clamped) skip = ANIM_MAX_SKIP;

    if (!anim_advance_n(a, skip)) {
        a->next_ms = 0;
        a->frame_count = 1;
        return 0;
    }

    UINTN hold = a->cur_delay;
    if (hold < 10) hold = 10;

    if (clamped)
        a->next_ms = now + hold;
    else
        a->next_ms += (UINT64)(skip - 1) * step + hold;

    state->bg_gen++;
    state->scene_valid = 0;
    return 1;
}
