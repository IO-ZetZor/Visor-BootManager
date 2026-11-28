/* efi_selfheal.c - boot-time NVRAM/fallback self-heal for boot-takeover */
#include "efi_selfheal.h"

#ifdef NVSH_HOST
#include <string.h>
#include <stdlib.h>
#define NVSH_COPY(d, s, n)  memcpy((d), (s), (n))
#define NVSH_ZERO(d, n)     memset((d), 0, (n))
#define NVSH_CMP(a, b, n)   memcmp((a), (b), (n))
#else
#include <efi.h>
#include <efilib.h>
#include "efi_helpers.h"

extern EFI_SYSTEM_TABLE *ST;
extern EFI_BOOT_SERVICES *BS;
extern EFI_RUNTIME_SERVICES *RT;
extern EFI_HANDLE IH;

#define NVSH_COPY(d, s, n)  CopyMem((d), (VOID*)(UINTN)(s), (n))
#define NVSH_ZERO(d, n)     SetMem((d), (n), 0)
#define NVSH_CMP(a, b, n)   CompareMem((a), (b), (n))
#endif

#define NVSH_DP_TYPE_MEDIA        0x04
#define NVSH_DP_SUBTYPE_FILEPATH  0x04
#define NVSH_DP_TYPE_END          0x7f

#define NVSH_SLOTS           0x400
#define NVSH_MAX_OPTION      1024

static UINTN nvsh_str16_len(const CHAR16 *s) {
    if (!s) return 0;
    UINTN n = 0;
    while (s[n]) n++;
    return n;
}

static UINT16 nvsh_bootorder_entry(const UINT8 *buf, UINTN i) {
    return (UINT16)(buf[2 * i] | (buf[2 * i + 1] << 8));
}

#ifndef NVSH_HOST

static void nsh_log(const CHAR16 *fmt, ...) {
    CHAR16 buf[220];
    va_list ap;
    va_start(ap, fmt);
    VSPrint(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    efi_log(buf);
}

static EFI_STATUS nvsh_var_get(const CHAR16 *name, EFI_GUID *guid,
                               UINT32 *attrs, UINT8 **data, UINTN *size) {
    UINTN sz = 0;
    UINT32 a = 0;
    EFI_STATUS s = RT->GetVariable((CHAR16 *)name, guid, &a, &sz, NULL);
    if (s == EFI_NOT_FOUND || s == EFI_UNSUPPORTED) return s;
    if (s != EFI_BUFFER_TOO_SMALL) return EFI_DEVICE_ERROR;
    if (sz == 0) return EFI_NOT_FOUND;
    UINT8 *buf = efi_allocate_pool(sz);
    if (!buf) return EFI_OUT_OF_RESOURCES;
    s = RT->GetVariable((CHAR16 *)name, guid, &a, &sz, buf);
    if (EFI_ERROR(s)) { efi_free_pool(buf); return s; }
    *attrs = a;
    *data = buf;
    *size = sz;
    return EFI_SUCCESS;
}

static int nvsh_boot_volume_removable(void) {
    EFI_LOADED_IMAGE *li = NULL;
    if (EFI_ERROR(BS->HandleProtocol(IH, &gEfiLoadedImageProtocolGuid,
                                     (void **)&li)) || !li || !li->DeviceHandle)
        return 0;
    EFI_BLOCK_IO *bio = NULL;
    if (!EFI_ERROR(BS->HandleProtocol(li->DeviceHandle,
                                      &gEfiBlockIoProtocolGuid, (void **)&bio))
        && bio && bio->Media)
        return bio->Media->RemovableMedia ? 1 : 0;
    return 0;
}

static CHAR16* nvsh_running_path(void) {
    EFI_LOADED_IMAGE *li = NULL;
    if (EFI_ERROR(BS->HandleProtocol(IH, &gEfiLoadedImageProtocolGuid,
                                     (void **)&li)) || !li || !li->FilePath)
        return NULL;
    UINTN dplen = DevicePathSize(li->FilePath);
    if (dplen < 4) return NULL;
    const CHAR16 *rel = NULL;
    if (!nvsh_walk_filepath((const UINT8 *)li->FilePath, dplen, &rel))
        return NULL;
    UINTN len = nvsh_str16_len(rel);
    if (!len) return NULL;
    CHAR16 *s = efi_allocate_pool((len + 1) * sizeof(CHAR16));
    if (!s) return NULL;
    NVSH_COPY(s, rel, (len + 1) * sizeof(CHAR16));
    return s;
}

static void nvsh_strcpy_safe(CHAR16 *dst, UINTN cap, const CHAR16 *src) {
    UINTN i = 0;
    if (!dst || !cap) return;
    while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static void nvsh_stamp_path(const CHAR16 *run, CHAR16 *out, UINTN cap) {
    if (!run || !out || cap < 16) return;
    UINTN i = 0, slash = 0;
    while (run[i]) {
        if (run[i] == L'\\') slash = i;
        i++;
    }
    UINTN plen = (slash || !i) ? slash + 1 : i;
    UINTN n = 0;
    for (UINTN k = 0; k < plen && n + 1 < cap; k++) out[n++] = run[k];
    static const CHAR16 name[] = L".selfheal";
    for (UINTN k = 0; name[k] && n + 1 < cap; k++) out[n++] = name[k];
    out[n] = 0;
}

static int nvsh_stamp_read(const CHAR16 *path) {
    EFI_FILE_PROTOCOL *root = efi_boot_volume_root();
    if (!root) return 0;
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS s = root->Open(root, &f, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(s) || !f) {
        if (f) f->Close(f);
        root->Close(root);
        return 0;
    }
    UINT8 buf[16];
    UINTN got = sizeof(buf);
    EFI_STATUS rs = f->Read(f, &got, buf);
    f->Close(f);
    root->Close(root);
    if (EFI_ERROR(rs)) return 0;
    int v = 0;
    for (UINTN i = 0; i < got; i++) {
        if (buf[i] < L'0' || buf[i] > L'9') break;
        v = v * 10 + (buf[i] - L'0');
    }
    return v;
}

static void nvsh_stamp_write(const CHAR16 *path, int val) {
    EFI_FILE_PROTOCOL *root = efi_boot_volume_root();
    if (!root) return;
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS s = root->Open(root, &f, (CHAR16 *)path,
                              EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ |
                                  EFI_FILE_MODE_WRITE,
                              0);
    if (EFI_ERROR(s) || !f) {
        if (f) f->Close(f);
        root->Close(root);
        return;
    }
    CHAR16 txt[8];
    UINTN n = SPrint(txt, sizeof(txt), L"%d", val);
    UINTN sz = n * sizeof(CHAR16);
    EFI_STATUS ws = f->Write(f, &sz, txt);
    if (!EFI_ERROR(ws)) ws = f->Flush(f);
    f->Close(f);
    root->Close(root);
}

static void nvsh_report_entry_status(nvsh_report_t *rep, const UINT8 *order,
                                     UINTN n, UINT16 slot, int have_bc,
                                     UINT16 bootcurrent) {
    rep->normal_boot = have_bc && bootcurrent == slot;
    rep->entry_in_order = 0;
    for (UINTN i = 0; i < n; i++) {
        if (nvsh_bootorder_entry(order, i) == slot) {
            rep->entry_in_order = 1;
            break;
        }
    }
}

static void nvsh_nvram_pass(const CHAR16 *run, int mode, int dry_run,
                            nvsh_report_t *rep) {
    UINT8 *bc = NULL;
    UINTN bc_sz = 0;
    UINT32 bc_at = 0;
    EFI_STATUS bcs = nvsh_var_get(L"BootCurrent", &gEfiGlobalVariableGuid,
                                  &bc_at, &bc, &bc_sz);
    UINT16 bootcurrent = 0xFFFF;
    int have_bc = !EFI_ERROR(bcs) && bc && bc_sz >= 2;
    if (have_bc) bootcurrent = (UINT16)(bc[0] | (bc[1] << 8));
    rep->bootcurrent = bootcurrent;
    if (bc) efi_free_pool(bc);
    if (!have_bc)
        nsh_log(L"selfheal: BootCurrent unavailable - treating as fallback/one-time boot");
    else {
        CHAR16 bn[9]; efi_boot_var_name(bn, (UINT16)bootcurrent);
        nsh_log(L"selfheal: BootCurrent=%s", bn);
    }

    UINT8 used[NVSH_SLOTS];
    NVSH_ZERO(used, sizeof(used));
    CHAR16 vn[512];
    vn[0] = 0;
    UINTN vnsz = sizeof(vn);
    EFI_GUID vg = {0};
    UINT16 slot = 0xFFFF;
    int present = 0;
    int scan_failed = 0;
    UINTN boot_vars = 0;
    EFI_DEVICE_PATH *running_dp = efi_make_file_path(
        efi_boot_volume_handle(), (CHAR16 *)run);
    UINTN running_len = running_dp ? DevicePathSize(running_dp) : 0;
    if (!running_dp || running_len < 4) {
        efi_free_pool(running_dp);
        rep->error = NVSH_ERR_BOOTMGR;
        nsh_log(L"selfheal: cannot identify our boot volume - leaving NVRAM untouched");
        return;
    }
    EFI_STATUS es = RT->GetNextVariableName(&vnsz, vn, &vg);
    while (!EFI_ERROR(es)) {
        int idx = nvsh_boot_index(vn, (int)nvsh_str16_len(vn));
        if (idx >= 0 && (UINT16)idx < NVSH_SLOTS &&
            !CompareMem(&vg, &gEfiGlobalVariableGuid, sizeof(vg))) {
            boot_vars++;
            /* Enumeration proves the slot exists even if reading it fails. */
            used[idx] = 1;
            UINT32 at = 0;
            UINT8 *data = NULL;
            UINTN sz = 0;
            EFI_STATUS s = nvsh_var_get(vn, &vg, &at, &data, &sz);
            if (s == EFI_SUCCESS) {
                UINT16 num = (UINT16)idx;
                UINT16 plen = 0;
                const UINT8 *p = NULL;
                const CHAR16 *desc = NULL;
                int valid = !nvsh_parse_load_option(data, sz, NULL, &plen,
                                                    &desc, &p) &&
                            plen > 0;
                int ours = 0;
                if (valid) {
                    const CHAR16 *ep = NULL;
                    ours = nvsh_walk_filepath(p, plen, &ep) &&
                           nvsh_paths_equal16(ep, run) &&
                           nvsh_device_paths_same_volume(p, plen,
                               (const UINT8 *)running_dp, running_len);
                }
                if (ours) { present = 1; slot = num; }
                efi_free_pool(data);
            } else if (s != EFI_NOT_FOUND) {
                scan_failed = 1;
            }
        }
        vnsz = sizeof(vn);
        es = RT->GetNextVariableName(&vnsz, vn, &vg);
    }
    efi_free_pool(running_dp);
    if (es != EFI_NOT_FOUND || scan_failed) {
        rep->error = NVSH_ERR_BOOTMGR;
        nsh_log(L"selfheal: incomplete boot-variable scan - leaving NVRAM untouched");
        return;
    }
    {
        UINTN used_n = 0, first_free = NVSH_SLOTS, first_present = NVSH_SLOTS;
        for (UINTN i = 0; i < NVSH_SLOTS; i++) {
            if (used[i]) { used_n++; if (i < first_present) first_present = i; }
            else if (i < first_free) first_free = i;
        }
        nsh_log(L"selfheal: slot scan used=%d boot_vars=%d first_free=%d",
                (int)used_n, (int)boot_vars, (int)first_free);
    }
    rep->entry_present = present;
    rep->our_entry = present ? slot : 0xFFFF;

    /* Read and validate BootOrder before creating anything: the entry
     * creation below only makes sense when the order that must reference
     * the new entry is usable. */
    UINT8 *od = NULL;
    UINTN ord_sz = 0;
    UINT32 oat = 0;
    EFI_STATUS os = nvsh_var_get(L"BootOrder", &gEfiGlobalVariableGuid,
                                 &oat, &od, &ord_sz);
    if (os == EFI_NOT_FOUND) {
        rep->order_missing = 1;
        nsh_log(L"selfheal: BootOrder absent - not inventing one; fallback copy"
                L" guards reachability");
        efi_free_pool(od);
        return;
    }
    if (EFI_ERROR(os)) {
        nsh_log(L"selfheal: cannot read BootOrder");
        efi_free_pool(od);
        return;
    }

    UINTN n = 0;
    int parsed = nvsh_parse_bootorder(od, ord_sz, NULL, NVSH_SLOTS, &n);
    if (present && parsed != -1)
        nvsh_report_entry_status(rep, od, n, slot, have_bc, bootcurrent);
    if (parsed) {
        if (parsed == -2)
            nsh_log(L"selfheal: BootOrder too large - leaving it untouched");
        else
            nsh_log(L"selfheal: cannot parse BootOrder (%d) - leaving it untouched",
                    parsed);
        efi_free_pool(od);
        return;
    }

    /* At the limit only an existing, listed entry can be kept or promoted.
     * Reject growth before creating Boot#### so the next pass can still
     * accept every order we write. */
    if (n == NVSH_SLOTS && !rep->entry_in_order) {
        nsh_log(L"selfheal: BootOrder is full - leaving NVRAM untouched");
        efi_free_pool(od);
        return;
    }

    UINTN list_bytes = (n + 1) * sizeof(UINT16);
    UINT16 *list = efi_allocate_pool(list_bytes);
    if (!list) {
        nsh_log(L"selfheal: out of memory parsing BootOrder");
        efi_free_pool(od);
        return;
    }
    /* The count-only call already validated the same buffer and capacity. */
    nvsh_parse_bootorder(od, ord_sz, list, n, NULL);

    if (!present) {
        UINT16 could = 0xFFFF;
        for (UINT16 i = 0; i < NVSH_SLOTS; i++)
            if (!used[i]) { could = i; break; }
        if (could == 0xFFFF) {
            rep->error = NVSH_ERR_NOSLOT;
            nsh_log(L"selfheal: no free Boot#### slot - cannot create our entry");
            efi_free_pool(list);
            efi_free_pool(od);
            return;
        }
        if (dry_run) {
            CHAR16 bn[9]; efi_boot_var_name(bn, (UINT16)could);
            nsh_log(L"selfheal: dry run - would create %s -> %s", bn, run);
            slot = could;
        } else {
            EFI_DEVICE_PATH *full = efi_make_file_path(
                efi_boot_volume_handle(), (CHAR16 *)run);
            if (!full) {
                rep->error = NVSH_ERR_BOOTMGR;
                nsh_log(L"selfheal: cannot build a device path for our own entry");
                efi_free_pool(list);
                efi_free_pool(od);
                return;
            }
            UINTN full_len = DevicePathSize(full);
            UINT8 opt[NVSH_MAX_OPTION];
            UINTN osz = 0;
            int ob = (full_len + 32 > sizeof(opt) ||
                      nvsh_build_load_option(opt, sizeof(opt), LOAD_OPTION_ACTIVE,
                                             L"Visor", (const UINT8 *)full,
                                             full_len, &osz));
            if (ob) {
                rep->error = NVSH_ERR_BOOTMGR;
                nsh_log(L"selfheal: load-option for our entry exceeds the working buffer");
            } else {
                efi_boot_var_name(vn, (UINT16)could);
                EFI_STATUS as = RT->SetVariable(
                    vn, &gEfiGlobalVariableGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                        EFI_VARIABLE_RUNTIME_ACCESS,
                    osz, opt);
                if (EFI_ERROR(as)) {
                    rep->error = (as == EFI_ACCESS_DENIED) ? NVSH_ERR_ENTRY_LOCKED
                                                           : NVSH_ERR_BOOTMGR;
                    if (as == EFI_INVALID_PARAMETER)
                        nsh_log(L"selfheal: firmware refuses to create a new "
                                L"%s (variable-policy/reserved namespace); "
                                L"the fallback copy still boots us", vn);
                    else
                        nsh_log(L"selfheal: SetVariable %s failed (%d)", vn,
                                (int)as);
                } else {
                    rep->entry_created = 1;
                    slot = could;
                    rep->our_entry = slot;
                    present = 1;
                    nsh_log(L"selfheal: created %s -> %s", vn, run);
                }
            }
            efi_free_pool(full);
            if (!present) {
                efi_free_pool(list);
                efi_free_pool(od);
                return;
            }
        }
        nvsh_report_entry_status(rep, od, n, slot, have_bc, bootcurrent);
    } else {
        CHAR16 bn[9]; efi_boot_var_name(bn, (UINT16)slot);
        nsh_log(L"selfheal: found existing entry %s for %s", bn, run);
    }

    if (rep->normal_boot)
        nsh_log(L"selfheal: normal boot-manager boot of our entry");
    else
        nsh_log(L"selfheal: not a BootCurrent match - conservative append-only");

    UINTN nn = 0;
    int changed = nvsh_replan_order(list, n, slot, mode, rep->normal_boot, &nn);
    if (changed < 0) {
        nsh_log(L"selfheal: invalid boot-order mode (%d)", mode);
    } else if (changed) {
        int suppress = 0;
        if (!dry_run) {
            CHAR16 sp[180];
            nvsh_stamp_path(run, sp, 180);
            int rem = nvsh_stamp_read(sp);
            if (rem > 0) {
                suppress = 1;
                nsh_log(L"selfheal: BootOrder rewrite deferred by %d-boot cooldown",
                        rem);
                nvsh_stamp_write(sp, rem - 1);
            }
        }
        if (suppress) {
            rep->order_suppressed = 1;
        } else {
            rep->order_updated = 1;
            CHAR16 bn[9]; efi_boot_var_name(bn, (UINT16)slot);
            nsh_log(L"selfheal: BootOrder needs %s (entry %s)",
                    rep->normal_boot ? L"promotion to head" : L"re-add", bn);
            if (!dry_run) {
                /* Reuse the checked dynamic list allocation for the wire
                 * representation, rather than a fixed stack-sized buffer. */
                UINT8 *ob = (UINT8 *)list;
                UINTN k = 0;
                if (nvsh_encode_bootorder(list, nn, ob, list_bytes, &k)) {
                    rep->error = NVSH_ERR_BOOTMGR;
                    rep->order_updated = 0;
                    efi_free_pool(list);
                    efi_free_pool(od);
                    return;
                }
                EFI_STATUS ws = RT->SetVariable(
                    L"BootOrder", &gEfiGlobalVariableGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                        EFI_VARIABLE_RUNTIME_ACCESS,
                    k, ob);
                if (EFI_ERROR(ws)) {
                    rep->error = (ws == EFI_ACCESS_DENIED) ? NVSH_ERR_ORDER_LOCKED
                                                           : NVSH_ERR_BOOTMGR;
                    rep->order_updated = 0;
                    nsh_log(L"selfheal: SetVariable BootOrder failed (%d)", (int)ws);
                } else {
                    CHAR16 sp[180];
                    nvsh_stamp_path(run, sp, 180);
                    nvsh_stamp_write(sp, NVSH_COOLDOWN_BOOTS);
                    nsh_log(L"selfheal: BootOrder rewritten (%d entries), "
                            L"%d-boot cooldown armed",
                            (int)nn, NVSH_COOLDOWN_BOOTS);
                }
            } else {
                nsh_log(L"selfheal: dry run - BootOrder not written");
            }
        }
    } else {
        nsh_log(n ? L"selfheal: BootOrder fine, no change" : L"selfheal: BootOrder empty");
    }
    efi_free_pool(list);
    efi_free_pool(od);
}

static void nvsh_fallback_restore(const CHAR16 *run, int dry_run,
                                  nvsh_report_t *rep) {
#if defined(__aarch64__)
    static const CHAR16 fbpath[] = L"\\EFI\\BOOT\\BOOTAA64.EFI";
#else
    static const CHAR16 fbpath[] = L"\\EFI\\BOOT\\BOOTX64.EFI";
#endif
    if (nvsh_paths_equal16(run, fbpath)) {
        rep->fallback_unneeded = 1;
        nsh_log(L"selfheal: already running from the fallback path");
        return;
    }

    EFI_FILE_PROTOCOL *root = efi_boot_volume_root();
    if (!root) {
        nsh_log(L"selfheal: no boot volume - fallback restore skipped");
        return;
    }
    EFI_FILE_PROTOCOL *src = NULL;
    EFI_STATUS s = root->Open(root, &src, (CHAR16 *)run, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(s) || !src) {
        if (src) src->Close(src);
        root->Close(root);
        nsh_log(L"selfheal: cannot open our own binary (%d) for copy", (int)s);
        return;
    }
    UINTN sz = (UINTN)efi_file_size(src);

    int need = 1;
    EFI_FILE_PROTOCOL *dst = NULL;
    EFI_STATUS ds = root->Open(root, &dst, (CHAR16 *)fbpath, EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR(ds) && dst) {
        UINTN dsz = (UINTN)efi_file_size(dst);
        if (dsz == sz && sz > 0 && sz <= 0x400000) {
            UINT8 *a = efi_allocate_pool(sz);
            UINT8 *b = efi_allocate_pool(sz);
            if (a && b) {
                src->SetPosition(src, 0);
                dst->SetPosition(dst, 0);
                UINTN n1 = sz, n2 = sz;
                EFI_STATUS r1 = src->Read(src, &n1, a);
                EFI_STATUS r2 = dst->Read(dst, &n2, b);
                if (!EFI_ERROR(r1) && !EFI_ERROR(r2) && n1 == sz && n2 == sz &&
                    NVSH_CMP(a, b, sz) == 0)
                    need = 0;
            }
            if (a) efi_free_pool(a);
            if (b) efi_free_pool(b);
        }
        dst->Close(dst);
    }

    if (!need) {
        rep->fallback_unneeded = 1;
        nsh_log(L"selfheal: fallback %s is already our binary", fbpath);
    } else if (dry_run) {
        rep->fallback_restored = 1;
        nsh_log(L"selfheal: dry run - would restore %s", fbpath);
    } else if (sz == 0) {
        nsh_log(L"selfheal: our binary is empty - fallback copy skipped");
    } else if (sz > 0x400000) {
        nsh_log(L"selfheal: binary too large to buffer for fallback copy");
    } else {
        UINT8 *data = efi_allocate_pool(sz);
        if (!data) {
            nsh_log(L"selfheal: out of memory buffering our binary");
        } else {
            src->SetPosition(src, 0);
            UINTN rd = sz;
            EFI_STATUS rs = src->Read(src, &rd, data);
            if (EFI_ERROR(rs) || rd != sz) {
                nsh_log(L"selfheal: read of our binary failed (%d)", (int)rs);
            } else {
                EFI_FILE_PROTOCOL *d = NULL;
                EFI_STATUS es = root->Open(root, &d, L"\\EFI\\BOOT",
                                           EFI_FILE_MODE_READ, 0);
                if (EFI_ERROR(es) || !d) {
                    es = root->Open(root, &d, L"\\EFI\\BOOT",
                                    EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ |
                                        EFI_FILE_MODE_WRITE,
                                    EFI_FILE_DIRECTORY);
                }
                if (d) d->Close(d);
                if (EFI_ERROR(es)) {
                    nsh_log(L"selfheal: cannot create \\EFI\\BOOT directory");
                } else if (!efi_write_file(root, (CHAR16 *)fbpath, data, sz)) {
                    nsh_log(L"selfheal: writing fallback file failed");
                } else {
                    rep->fallback_restored = 1;
                    nsh_log(L"selfheal: restored %s", fbpath);
                }
            }
            efi_free_pool(data);
        }
    }
    src->Close(src);
    root->Close(root);
}

nvsh_report_t nvram_self_heal(nvsh_policy_t *policy) {
    nvsh_report_t rep;
    NVSH_ZERO(&rep, sizeof(rep));
    rep.our_entry = 0xFFFF;
    rep.bootcurrent = 0xFFFF;

    nvsh_policy_t defp;
    nvsh_policy_defaults(&defp);
    if (!policy) policy = &defp;

    int order_on = policy->order_mode == NVSH_ORDER_ENSURE ||
                   policy->order_mode == NVSH_ORDER_FIRST;
    if (!order_on && !policy->restore_fallback) {
        rep.error = NVSH_ERR_DISABLED;
        return rep;
    }

    CHAR16 *run = nvsh_running_path();
    if (!run) {
        rep.error = NVSH_ERR_NO_IMAGE;
        nsh_log(L"selfheal: cannot resolve the image path we were loaded from");
        return rep;
    }
    nvsh_strcpy_safe(rep.our_path, sizeof(rep.our_path) / sizeof(CHAR16), run);
    nsh_log(L"selfheal: running image = %s (mode %s, fallback %s)",
            run, nvsh_order_name(policy->order_mode),
            policy->restore_fallback ? L"on" : L"off");

    if (!policy->dry_run && nvsh_boot_volume_removable()) {
        rep.removable = 1;
        rep.error = NVSH_ERR_REMOVABLE;
        nsh_log(L"selfheal: removable media - skipping NVRAM and fallback writes");
        efi_free_pool(run);
        return rep;
    }

    if (order_on)
        nvsh_nvram_pass(run, policy->order_mode, policy->dry_run, &rep);
    else
        nsh_log(L"selfheal: boot-order policy off");

    if (policy->restore_fallback)
        nvsh_fallback_restore(run, policy->dry_run, &rep);

    efi_free_pool(run);
    return rep;
}

void nvsh_policy_defaults(nvsh_policy_t *policy) {
    if (!policy) return;
    policy->order_mode = NVSH_ORDER_ENSURE;
    policy->restore_fallback = 1;
    policy->dry_run = 0;
}

const CHAR16* nvsh_order_name(int mode) {
    return mode == NVSH_ORDER_OFF   ? L"off"
         : mode == NVSH_ORDER_ENSURE ? L"ensure"
         : mode == NVSH_ORDER_FIRST  ? L"first"
         : L"?";
}

const CHAR16* nvsh_err_text(int err) {
    switch (err) {
    case NVSH_ERR_OK:           return L"ok";
    case NVSH_ERR_DISABLED:     return L"disabled";
    case NVSH_ERR_REMOVABLE:    return L"removable-media";
    case NVSH_ERR_NO_IMAGE:     return L"no-image-path";
    case NVSH_ERR_BOOTMGR:      return L"bootmgr-failure";
    case NVSH_ERR_ORDER_LOCKED: return L"order-locked";
    case NVSH_ERR_ENTRY_LOCKED: return L"entry-locked";
    case NVSH_ERR_NOSLOT:       return L"no-free-slot";
    default:                    return L"?";
    }
}

#endif