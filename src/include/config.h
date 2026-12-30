#ifndef CONFIG_H
#define CONFIG_H

#include <efi.h>
#include "gui.h"
#include "visor_state.h"

#define MAX_CMDLINE 512
#define MAX_PATH    256
#define CONFIG_DIR  L"\\EFI\\visor"
#define CONFIG_FILE L"\\EFI\\visor\\boot.conf"

#define SCAN_MODE_DEEP  0
#define SCAN_MODE_QUICK 1

typedef enum {
    BLS_SORT_KEY_LEXICAL_ASCENDING,
    BLS_SORT_KEY_VERSION_DESCENDING,
} bls_sort_key_order_t;

typedef struct {
    INTN  timeout;
    int   timeout_set;      /* boot.conf stated timeout= */
    UINTN default_entry;
    int   quiet;
    int   text_menu;
    UINTN res_w;
    UINTN res_h;
    int   res_max;
    CHAR16 *def_cmdline;
    int   show_names;
    int   center_info;
    UINTN box_radius;
    int   remember_last;
    int   remember_last_deployment;
    visor_state_storage_t state_storage;
    bls_sort_key_order_t bls_sort_key_order;
    int   selfheal;          /* master switch for the self-heal pass */
    int   selfheal_order;    /* NVSH_ORDER_OFF / ENSURE / FIRST */
    int   restore_fallback;  /* re-copy our binary to \EFI\BOOT\BOOTx64.EFI */
    int   recovery_entries;
    int   snapshots_mode;
    int   mouse;
    UINTN pointer_speed;
    CHAR16 *cursor;
    UINTN  cursor_size;
    INTN   cursor_hot_x, cursor_hot_y;
    int   file_log;
    int   editor;
    int   autoboot;
    UINT16 autoboot_key_unicode;
    UINT16 autoboot_key_scancode;
    CHAR16 *theme;
    CHAR16 *title;
    int   no_title;
    CHAR16 *logo;
    int    no_logo;
    int    logo_mode;
    UINTN  logo_size;
    UINTN  logo_gap;
    int    accent_logo;
    int    has_accent_logo;

    accent_spec_t sp_logo, sp_underline, sp_highlight;
    accent_spec_t sp_title, sp_name, sp_info;
    accent_spec_t sp_shutdown, sp_reboot, sp_firmware;
    accent_spec_t sp_os_icons, sp_blur, sp_bg;
    accent_spec_t sp_g_text, sp_g_icons, sp_g_underline, sp_all;
    CHAR16 *font;
    CHAR16 *background;
    /* Boot intro: media path, automatic deadline in ms, and what to do when
     * it finishes.  All inert unless intro_media is set. */
    CHAR16 *intro_media;
    /* Boot splash: one still frame painted as soon as the GUI exists, then
     * left on the framebuffer through the handover.  With autoboot enabled it
     * is the frame the kernel paints over, so the machine goes splash to
     * splash with no text screen and no black flash in between. */
    int     splash;
    /* Optional full-screen splash picture.  Set, it replaces the composed
     * wallpaper/logo/title frame and is scaled to the screen; unset, the
     * splash is built from the same pieces the menu draws. */
    CHAR16 *splash_image;
    /* Whether the fast path is allowed to bring the GUI up just to paint the
     * splash.  0 keeps the video firmware's own screen until the kernel takes
     * over - the fastest boot, at the cost of no still frame. */
    int     splash_gui;
    /* Print the startup checkpoints on the console.  1 (default) prints them, 0 keeps the
     * firmware's own screen free of Visor text; set 1 when a machine freezes
     * and the last line on screen is the only clue.  Checkpoints always print
     * when boot.conf itself cannot be read. */
    int     checkpoints;
    UINTN   intro_duration;
    int     intro_loop;
    int     intro_auto_continue;
    int     intro_boot;
    color_t bg_color;
    color_t fg_color;
    color_t highlight_color;
    color_t title_color;
    color_t name_color;
    UINTN  title_size;
    UINTN  name_size;
    UINTN  icon_size;
    UINTN  icon_spacing;
    UINTN  icon_y;
    color_t underline_color;
    int    has_underline_color;
    UINTN  underline_thickness;
    UINTN  underline_length;
    int    power_position;
    color_t shutdown_color;
    color_t reboot_color;
    color_t firmware_color;
    int    has_shutdown_color;
    int    has_reboot_color;
    int    has_firmware_color;
    int     power_icons;
    UINTN   power_icon_size;
    CHAR16 *shutdown_icon;
    CHAR16 *reboot_icon;
    CHAR16 *firmware_icon;
    int     blur;
    int     blur_title;
    color_t blur_color;
    int     has_blur_color;
    int     accent_enabled;
    int     accent_icons;
    int     accent_underline;
    int     accent_text;
    int     accent_os_icons;
    int     accent_variant;
    int     show_clock;
    int     accent_clock;
    color_t clock_color;
    int     has_clock_color;
    UINTN   clock_size;
    accent_spec_t sp_clock;
    int     clock_24h;
    int     clock_seconds;
    int     clock_position;
    int     clock_date;
    int     clock_date_format;
    int     clock_blur;
    int     clock_shadow;
    int     clock_sync;
    int     screensaver;
    UINTN   screensaver_delay;
    UINTN   screensaver_blank;
    int     screensaver_clock;
    UINTN   record_seconds;
    int     menu_sound_on;
    CHAR16 *menu_sound;
    UINTN   menu_sound_volume;
    int     tpm;
    UINTN   tpm_pcr_config;
    UINTN   tpm_pcr_cmdline;
    int     loader_vars;
    int     animation;
    int     anim_speed;
    int     fade_speed;
    UINTN   entries_per_page;
    int     hotplug;
    int     scan_existing;
    int     scan_mode;
    int     exclude_self;
    int     entries_from_config;
    boot_entry_t *entries;
    boot_entry_t *tail;
    UINTN entry_count;
} config_t;

EFI_STATUS config_parse(config_t *config);

void config_early_flags(int *file_log, int *checkpoints);

void config_hotplug_arm(config_t *config);

int config_hotplug_poll(config_t *config, UINTN *first_new);

void config_free(config_t *config);

CHAR16 *bls_prepare_boot(boot_entry_t *e);
void bls_filename_id(CHAR16 *path, CHAR16 out[MAX_PATH]);
void bls_apply_deployment(boot_entry_t *e);
int bls_rollback_active(const boot_entry_t *e);
int bls_exhausted(const boot_entry_t *e);
void bls_status(const boot_entry_t *e, CHAR16 *out, UINTN bytes);
void bls_restore_deployment(config_t *config, UINTN loader_pick);
void bls_remember_deployment(boot_entry_t *entry, visor_state_storage_t storage);

#endif
