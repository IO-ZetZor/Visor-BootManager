/* loader_iface.c - boot entry loading, timeouts and chainloading */
#include <efi.h>
#include <efilib.h>
#include "loader_iface.h"
#include "efi_helpers.h"
#include "tcg2.h"
#include "arch.h"

extern EFI_SYSTEM_TABLE  *ST;
extern EFI_BOOT_SERVICES *BS;
extern EFI_HANDLE IH;

static UINT64 g_init_usec = 0;
static int g_clock_valid;
static int g_init_marked;

static UINT64 loader_now_usec(void) {
    return g_clock_valid ? arch_now_us() : 0;
}

void loader_mark_init(void) {
    if (g_init_marked) return;
    g_init_marked = 1;
    /* BLI timestamps start at power-on, not the wall clock or our entry.
     * Omit them where the architecture cannot establish that origin. */
    g_clock_valid = arch_clock_since_power_on();
    g_init_usec = loader_now_usec();
}

void loader_mark_menu(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    if (g_clock_valid)
        efi_set_loader_var_usec(L"LoaderTimeMenuUSec", loader_now_usec());
}

static CHAR16* id_from_name(CHAR16 *name) {
    if (!name || !name[0]) return NULL;
    UINTN n = efi_strlen16(name);
    CHAR16 *out = efi_allocate_pool((n + 1) * sizeof(CHAR16));
    if (!out) return NULL;

    UINTN k = 0;
    for (UINTN i = 0; i < n; i++) {
        CHAR16 c = name[i];
        if (c >= L'A' && c <= L'Z') c = (CHAR16)(c - L'A' + L'a');
        int alnum = (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9');
        if (alnum) {
            out[k++] = c;
        } else if (k > 0 && out[k - 1] != L'-') {
            out[k++] = L'-';
        }
    }
    while (k > 0 && out[k - 1] == L'-') k--;
    out[k] = 0;

    if (!k) { efi_free_pool(out); return NULL; }
    return out;
}

CHAR16* loader_entry_id(boot_entry_t *entry) {
    if (!entry) return NULL;

    if (entry->deployments && entry->deploy_count) {
        UINTN sel = entry->deploy_sel < entry->deploy_count ? entry->deploy_sel : 0;
        CHAR16 id[MAX_PATH];
        bls_filename_id(entry->deployments[sel].bls_path, id);
        if (id[0]) return efi_strdup(id);
    }

    CHAR16 *id = id_from_name(entry->name);
    if (id) return id;

    CHAR16 buf[32];
    SPrint(buf, sizeof(buf), L"visor-entry-%d", (int)entry->index);
    return efi_strdup(buf);
}

static boot_entry_t* entry_by_id(boot_entry_t *entries, CHAR16 *want, UINTN *idx_out) {
    UINTN i = 0;
    /* Older Visor IDs included the counter but omitted .conf. A saved ID
     * for a failed trial still selects its group, never the exhausted kernel. */
    CHAR16 legacy[MAX_PATH] = {0};
    if (efi_strlen16(want) < MAX_PATH - 5 && efi_strchr(want, '+') &&
        !efi_strchr(want, '/') && !efi_strchr(want, '\\')) {
        CHAR16 name[MAX_PATH];
        SPrint(name, sizeof(name), L"%s.conf", want);
        bls_filename_id(name, legacy);
    }
    boot_entry_t *group = NULL;
    UINTN group_idx = 0;
    for (boot_entry_t *e = entries; e; e = e->next, i++) {
        CHAR16 *id = loader_entry_id(e);
        if (!id) continue;
        int hit = (efi_strcmp(id, want) == 0);
        efi_free_pool(id);
        if (hit) {
            if (idx_out) *idx_out = i;
            return e;
        }
        for (UINTN k = 0; !group && k < e->deploy_count; k++) {
            deployment_t *d = &e->deployments[k];
            if (k != e->deploy_sel && d->tries_left != 0) continue;
            CHAR16 stem[MAX_PATH];
            bls_filename_id(d->bls_path, stem);
            if (stem[0] && (!efi_strcmp(stem, want) || !efi_strcmp(stem, legacy))) {
                group = e;
                group_idx = i;
            }
        }
    }
    if (group && idx_out) *idx_out = group_idx;
    return group;
}

static UINT64 loader_feature_bits(config_t *config) {
    UINT64 f = LOADER_FEATURE_CONFIG_TIMEOUT
             | LOADER_FEATURE_CONFIG_TIMEOUT_ONESHOT
             | LOADER_FEATURE_ENTRY_DEFAULT
             | LOADER_FEATURE_ENTRY_ONESHOT
             | LOADER_FEATURE_XBOOTLDR
             | LOADER_FEATURE_LOAD_DRIVER
             | LOADER_FEATURE_MENU_DISABLED;

    (void)config;
    if (VISOR_HAS_BLS) f |= LOADER_FEATURE_BOOT_COUNTING;
    if (tpm_present()) f |= LOADER_FEATURE_TPM2_ACTIVE_PCR_BANKS;
    return f;
}

void loader_export_common(config_t *config) {
    efi_set_loader_var(L"LoaderInfo", VISOR_LOADER_INFO, 0);

    if (g_clock_valid)
        efi_set_loader_var_usec(L"LoaderTimeInitUSec", g_init_usec);
    else {
        efi_unset_loader_var(L"LoaderTimeInitUSec", 0);
        efi_unset_loader_var(L"LoaderTimeMenuUSec", 0);
        efi_unset_loader_var(L"LoaderTimeExecUSec", 0);
    }

    if (!efi_loader_var_exists(L"LoaderFirmwareInfo")) {
        CHAR16 buf[128];
        SPrint(buf, sizeof(buf), L"%s %d.%02d",
               ST->FirmwareVendor ? ST->FirmwareVendor : L"unknown",
               (int)(ST->FirmwareRevision >> 16),
               (int)(ST->FirmwareRevision & 0xFFFF));
        efi_set_loader_var(L"LoaderFirmwareInfo", buf, 0);
    }
    if (!efi_loader_var_exists(L"LoaderFirmwareType")) {
        CHAR16 buf[64];
        SPrint(buf, sizeof(buf), L"UEFI %d.%02d",
               (int)(ST->Hdr.Revision >> 16),
               (int)(ST->Hdr.Revision & 0xFFFF));
        efi_set_loader_var(L"LoaderFirmwareType", buf, 0);
    }

    EFI_LOADED_IMAGE *li = NULL;
    if (!EFI_ERROR(BS->HandleProtocol(IH, &gEfiLoadedImageProtocolGuid, (void**)&li)) && li) {
        if (li->DeviceHandle && !efi_loader_var_exists(L"LoaderDevicePartUUID")) {
            CHAR16 *uuid = efi_handle_partition_uuid(li->DeviceHandle);
            if (uuid) {
                efi_set_loader_var(L"LoaderDevicePartUUID", uuid, 0);
                efi_free_pool(uuid);
            }
        }
        if (li->FilePath && !efi_loader_var_exists(L"LoaderImageIdentifier")) {
            CHAR16 *s = DevicePathToStr(li->FilePath);
            if (s) {
                efi_set_loader_var(L"LoaderImageIdentifier", s, 0);
                FreePool(s);
            }
        }
    }

    tpm_publish_banks();

    UINT64 features = loader_feature_bits(config);
    efi_set_loader_var_u64(L"LoaderFeatures", features);

    efi_log(L"loader: Boot Loader Interface variables exported");
}

void loader_export_entries(boot_entry_t *entries) {
    UINTN total = 0;
    for (boot_entry_t *e = entries; e; e = e->next) {
        CHAR16 *id = loader_entry_id(e);
        if (!id) continue;
        total += (efi_strlen16(id) + 1) * sizeof(CHAR16);
        efi_free_pool(id);
    }
    if (!total) {
        efi_unset_loader_var(L"LoaderEntries", 0);
        return;
    }

    UINT8 *buf = efi_allocate_pool(total);
    if (!buf) return;

    UINTN off = 0;
    for (boot_entry_t *e = entries; e; e = e->next) {
        CHAR16 *id = loader_entry_id(e);
        if (!id) continue;
        UINTN bytes = (efi_strlen16(id) + 1) * sizeof(CHAR16);
        if (off + bytes <= total) {
            CopyMem(buf + off, id, bytes);
            off += bytes;
        }
        efi_free_pool(id);
    }

    efi_set_loader_var_raw(L"LoaderEntries", buf, off, 0);
    efi_free_pool(buf);
}

UINTN loader_apply_overrides(config_t *config, boot_entry_t *entries,
                             UINTN entry_count, INTN *timeout_io) {
    UINTN pick = (UINTN)-1;
    (void)entry_count;

    CHAR16 *t1 = efi_get_loader_var(L"LoaderConfigTimeoutOneShot");
    if (t1) {
        INTN v;
        if (timeout_io && efi_parse_loader_timeout(t1, &v)) {
            *timeout_io = v;
            efi_log(L"loader: LoaderConfigTimeoutOneShot applied");
        } else {
            efi_log(L"WARN: LoaderConfigTimeoutOneShot is not a valid timeout - ignored");
        }
        efi_free_pool(t1);
        efi_unset_loader_var(L"LoaderConfigTimeoutOneShot", 1);
    } else {
        CHAR16 *t0 = efi_get_loader_var(L"LoaderConfigTimeout");
        if (t0) {
            INTN v;
            if (!timeout_io || !efi_parse_loader_timeout(t0, &v)) {
                efi_log(L"WARN: LoaderConfigTimeout is not a valid timeout - ignored");
            } else if (config && config->timeout_set) {
                CHAR16 m[112];
                SPrint(m, sizeof(m),
                       L"loader: LoaderConfigTimeout=%d in NVRAM ignored - "
                       L"boot.conf sets timeout=%d",
                       (int)v, (int)config->timeout);
                efi_log(m);
            } else {
                *timeout_io = v;
                efi_log(L"loader: LoaderConfigTimeout applied");
            }
            efi_free_pool(t0);
        }
    }

    CHAR16 *def = efi_get_loader_var(L"LoaderEntryDefault");
    if (def) {
        UINTN idx;
        if (entry_by_id(entries, def, &idx)) {
            pick = idx;
            efi_log(L"loader: LoaderEntryDefault preselected an entry");
        } else {
            efi_log(L"WARN: LoaderEntryDefault names an unknown entry - ignored");
        }
        efi_free_pool(def);
    }

    CHAR16 *one = efi_get_loader_var(L"LoaderEntryOneShot");
    if (one) {
        UINTN idx;
        if (entry_by_id(entries, one, &idx)) {
            pick = idx;

            if (config) config->autoboot = 1;
            efi_log(L"loader: LoaderEntryOneShot selected an entry for this boot");
        } else {
            efi_log(L"WARN: LoaderEntryOneShot names an unknown entry - ignored");
        }
        efi_free_pool(one);

        efi_unset_loader_var(L"LoaderEntryOneShot", 1);
    }

    return pick;
}

void loader_mark_selected(boot_entry_t *entry, int original_deployment) {
    if (!entry) return;
    /* A previous StartImage may have returned to recovery, or another
     * loader may have chainloaded Visor with its own counter still set. */
    if (efi_loader_var_exists(L"LoaderBootCountPath"))
        efi_unset_loader_var(L"LoaderBootCountPath", 0);
    CHAR16 *path = original_deployment ? bls_prepare_boot(entry) : NULL;
    if (path && EFI_ERROR(efi_set_loader_var(L"LoaderBootCountPath", path, 0)))
        efi_log(L"WARN: cannot publish LoaderBootCountPath for boot success reporting");
    CHAR16 *id = loader_entry_id(entry);
    if (id) {
        efi_set_loader_var(L"LoaderEntrySelected", id, 0);
        efi_free_pool(id);
    }
    if (g_clock_valid)
        efi_set_loader_var_usec(L"LoaderTimeExecUSec", loader_now_usec());
}
