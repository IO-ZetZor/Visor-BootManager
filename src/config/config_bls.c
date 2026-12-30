/* config_bls.c - Boot Loader Spec / ostree entry discovery (feature: bls) */
#include "config_internal.h"

#define MAX_BLS 48

typedef struct {
    CHAR16 *title, *version, *kernel, *efi, *initrd, *options, *machine, *conf;
    CHAR16 *arch, *sort_key;
    int tries_left, tries_done, ot_idx;
    EFI_HANDLE volume;
} bls_rec_t;

static CHAR16* bls_field(CHAR16 *line, const CHAR16 *key) {
    UINTN i = 0;
    while (key[i] && line[i] == key[i]) i++;
    if (key[i] != '\0' || (line[i] != ' ' && line[i] != '\t')) return NULL;
    while (line[i] == ' ' || line[i] == '\t') i++;
    return &line[i];
}

static CHAR16* bls_path_dup(CHAR16 *p) {
    if (!p || !p[0]) return NULL;
    UINTN n = 0; while (p[n]) n++;
    CHAR16 *o = efi_allocate_pool((n + 1) * sizeof(CHAR16));
    if (!o) return NULL;
    for (UINTN i = 0; i < n; i++) o[i] = (p[i] == '/') ? '\\' : p[i];
    o[n] = 0;
    return o;
}

static int bls_accum(CHAR16 **dst, CHAR16 *val, CHAR16 separator) {
    if (!val || !val[0]) return 1;
    if (!*dst) { *dst = efi_strdup(val); return *dst != NULL; }
    UINTN la = 0; while ((*dst)[la]) la++;
    UINTN lb = 0; while (val[lb]) lb++;
    CHAR16 *buf = efi_allocate_pool((la + 1 + lb + 1) * sizeof(CHAR16));
    if (!buf) return 0;
    for (UINTN i = 0; i < la; i++) buf[i] = (*dst)[i];
    buf[la] = separator;
    for (UINTN i = 0; i <= lb; i++) buf[la + 1 + i] = val[i];
    efi_free_pool(*dst);
    *dst = buf;
    return 1;
}

/* Menu selection borrows all three paths/options from the deployment. */
static int bls_set_cmdline(deployment_t *d, CHAR16 *options, CHAR16 *defaults) {
    if (!options && defaults && !dc_foreign_volume && entry_takes_default_cmdline(d->kernel, 0))
        options = defaults;
    d->cmdline = options ? efi_strdup(options) : NULL;
    return !options || d->cmdline != NULL;
}

static int bls_arch_ok(CHAR16 *arch) {
    if (!arch || !arch[0]) return 1;
#if defined(__x86_64__)
    return (wcs16casecmp(arch, L"x64") == 0 ||
            wcs16casecmp(arch, L"IA32") == 0);
#elif defined(__aarch64__)
    return (wcs16casecmp(arch, L"AA64") == 0);
#elif defined(__riscv) && __riscv_xlen == 64
    return (wcs16casecmp(arch, L"RISCV64") == 0);
#else
    return 1;
#endif
}

static int bls_digit(CHAR16 c) { return c >= '0' && c <= '9'; }
static int bls_alpha(CHAR16 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static int bls_version_char(CHAR16 c) {
    return bls_digit(c) || bls_alpha(c) || c == '-' || c == '.' ||
           c == '~' || c == '^';
}

/* UAPI.10 Version Format Specification: compare numeric components without
 * converting them to bounded integers; '~' precedes end, then '-', '^', '.'. */
static int bls_version_cmp(const CHAR16 *a, const CHAR16 *b) {
    if (!a) a = L"";
    if (!b) b = L"";
    for (;;) {
        while (*a && !bls_version_char(*a)) a++;
        while (*b && !bls_version_char(*b)) b++;
        if (*a == '~' || *b == '~') {
            if (*a != '~') return 1;
            if (*b != '~') return -1;
            a++; b++; continue;
        }
        if (!*a || !*b) return !!*a - !!*b;
        const CHAR16 special[] = { '-', '^', '.', 0 };
        int skipped = 0;
        for (UINTN i = 0; special[i]; i++) {
            if (*a == special[i] || *b == special[i]) {
                if (*a != special[i]) return 1;
                if (*b != special[i]) return -1;
                a++; b++; skipped = 1; break;
            }
        }
        if (skipped) continue;
        int a_digit = bls_digit(*a), b_digit = bls_digit(*b);
        if (a_digit != b_digit) return a_digit ? 1 : -1;
        if (a_digit) {
            while (*a == '0') a++;
            while (*b == '0') b++;
            const CHAR16 *ae = a, *be = b;
            while (bls_digit(*ae)) ae++;
            while (bls_digit(*be)) be++;
            UINTN na = (UINTN)(ae - a), nb = (UINTN)(be - b);
            if (na != nb) return na > nb ? 1 : -1;
            for (UINTN i = 0; i < na; i++)
                if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
            a = ae; b = be; continue;
        }
        while (bls_alpha(*a) && bls_alpha(*b)) {
            if (*a != *b) return *a > *b ? 1 : -1;
            a++; b++;
        }
        if (bls_alpha(*a) != bls_alpha(*b)) return bls_alpha(*a) ? 1 : -1;
    }
}

/* Return the start of a valid counter suffix, or the full path length. */
static UINTN bls_tries(CHAR16 *name, int *left, int *done) {
    *left = -1; *done = 0;
    UINTN n = efi_strlen16(name);
    INTN plus = -1;
    for (UINTN i = 0; i < n; i++) {
        if (name[i] == '\\' || name[i] == '/') plus = -1;
        else if (name[i] == '+') plus = (INTN)i;
    }
    if (plus < 0) return n;
    UINTN i = (UINTN)plus + 1;
    int l = 0, d = 0;
    if (!bls_digit(name[i])) return n;
    while (bls_digit(name[i])) {
        int digit = name[i] - '0';
        if (l > (0x7fffffff - digit) / 10) return n;
        l = l * 10 + digit; i++;
    }
    if (name[i] == '-') {
        i++;
        if (!bls_digit(name[i])) return n;
        while (bls_digit(name[i])) {
            int digit = name[i] - '0';
            if (d > (0x7fffffff - digit) / 10) return n;
            d = d * 10 + digit; i++;
        }
    }
    if (!equals_ci(name + i, L".conf")) return n;
    *left = l; *done = d;
    return (UINTN)plus;
}

static UINTN bls_entry_stem_length(CHAR16 *name) {
    UINTN len = efi_strlen16(name);
    if (!ends_with_ci(name, L".conf")) return len;
    int left, done;
    UINTN stem = bls_tries(name, &left, &done);
    return stem < len ? stem : len - 5;
}

void bls_filename_id(CHAR16 *path, CHAR16 out[MAX_PATH]) {
    CHAR16 *name = path ? path : L"";
    for (CHAR16 *p = name; *p; p++)
        if (*p == '/' || *p == '\\') name = p + 1;
    UINTN len = bls_entry_stem_length(name);
    if (len >= MAX_PATH) len = MAX_PATH - 1;
    CopyMem(out, name, len * sizeof(CHAR16));
    out[len] = 0;
}

static int bls_deploy_precedes(const bls_rec_t *a, const bls_rec_t *b,
                               bls_sort_key_order_t key_order) {
    int oa = a->ot_idx, ob = b->ot_idx;
    if (oa >= 0 || ob >= 0) {
        /* OSTree uses index zero for its default deployment. */
        if (oa < 0) return 0;
        if (ob < 0) return 1;
        if (oa != ob) return oa < ob;
    }

    int a_key = a->sort_key && *a->sort_key;
    int b_key = b->sort_key && *b->sort_key;
    if (a_key != b_key) return a_key;
    if (a_key) {
        int c = key_order == BLS_SORT_KEY_VERSION_DESCENDING
              ? bls_version_cmp(b->sort_key, a->sort_key)
              : efi_strcmp(a->sort_key, b->sort_key);
        if (c != 0) return c < 0;
        c = efi_strcmp(a->machine ? a->machine : L"",
                       b->machine ? b->machine : L"");
        if (c != 0) return c < 0;
    }

    int a_version = a->version && *a->version;
    int b_version = b->version && *b->version;
    if (a_version != b_version) return a_version;
    if (a_version) {
        int c = bls_version_cmp(a->version, b->version);
        if (c != 0) return c > 0;
    }

    CHAR16 an[MAX_PATH], bn[MAX_PATH];
    bls_filename_id(a->conf, an);
    bls_filename_id(b->conf, bn);
    int c = bls_version_cmp(an, bn);
    if (c != 0) return c > 0;
    return efi_strcmp(a->conf ? a->conf : L"", b->conf ? b->conf : L"") < 0;
}

#define BLS_DEPLOYMENT_KEY_MAX (MAX_PATH + 96)

/* Use the filesystem identity and the full BLS path. A file renamed by boot
 * counting still describes the same deployment. */
static int bls_deployment_key(boot_entry_t *entry, deployment_t *d,
                              CHAR16 key[BLS_DEPLOYMENT_KEY_MAX]) {
    if (!d->bls_path || !ends_with_ci(d->bls_path, L".conf")) return 0;
    CHAR16 *device_path = NULL;
    CHAR16 *volume = entry->uuid;
    if (!volume && entry->hp_volume) {
        EFI_DEVICE_PATH *dp = DevicePathFromHandle(entry->hp_volume);
        if (dp) device_path = DevicePathToStr(dp);
        volume = device_path;
    }
    int valid = 0;
    if (volume && *volume && !efi_strchr(volume, L'|')) {
        UINTN stem = bls_entry_stem_length(d->bls_path);
        UINTN volume_len = efi_strlen16(volume);
        if (volume_len < BLS_DEPLOYMENT_KEY_MAX - 3 &&
            stem < BLS_DEPLOYMENT_KEY_MAX - volume_len - 3) {
            key[0] = device_path ? L'd' : L'g';
            key[1] = L'|';
            CopyMem(key + 2, volume, volume_len * sizeof(CHAR16));
            key[volume_len + 2] = L'|';
            CopyMem(key + volume_len + 3, d->bls_path, stem * sizeof(CHAR16));
            key[volume_len + 3 + stem] = 0;
            valid = 1;
        }
    }
    if (device_path) FreePool(device_path);
    return valid;
}

void bls_restore_deployment(config_t *config, UINTN loader_pick) {
    CHAR16 *saved = visor_state_get_string(config->state_storage, VISOR_STATE_LAST_DEPLOYMENT);
    if (!saved) return;

    boot_entry_t *match = NULL;
    UINTN match_entry = 0, match_dep = 0, idx = 0;
    CHAR16 key[BLS_DEPLOYMENT_KEY_MAX];
    for (boot_entry_t *e = config->entries; e; e = e->next, idx++) {
        for (UINTN i = 0; i < e->deploy_count; i++) {
            deployment_t *d = &e->deployments[i];
            if (!bls_deployment_key(e, d, key) || efi_strcmp(saved, key) != 0)
                continue;
            if (match) {
                /* Cloned volumes or duplicate counter records are ambiguous. */
                efi_free_pool(saved);
                return;
            }
            match = e;
            match_entry = idx;
            match_dep = i;
        }
    }
    efi_free_pool(saved);
    if (!match || match_entry == loader_pick || match_dep == match->deploy_default)
        return;

    deployment_t *d = &match->deployments[match_dep];
    if (d->tries_left == 0) return;
    if (!d->cmdline && config->def_cmdline && entry_takes_default_cmdline(d->kernel, match->type)) {
        d->cmdline = efi_strdup(config->def_cmdline);
        if (!d->cmdline) return;
    }
    /* The original default may own a copy of the global cmdline. Keep it
     * with that deployment when switching the entry's borrowed pointers. */
    deployment_t *old = &match->deployments[match->deploy_default];
    if (!old->cmdline) old->cmdline = match->cmdline;
    match->deploy_default = match->deploy_sel = match_dep;
    match->kernel_path = d->kernel;
    match->initrd_path = d->initrd;
    match->cmdline = d->cmdline;
    efi_log(L"bls: restored remembered deployment");
}

void bls_remember_deployment(boot_entry_t *entry, visor_state_storage_t storage) {
    if (!entry || entry->deploy_sel >= entry->deploy_count ||
        entry->deploy_sel == entry->deploy_default)
        return;
    deployment_t *d = &entry->deployments[entry->deploy_sel];
    CHAR16 key[BLS_DEPLOYMENT_KEY_MAX];
    if (d->tries_left == 0 || !bls_deployment_key(entry, d, key)) return;

    if (EFI_ERROR(visor_state_set_string(storage, VISOR_STATE_LAST_DEPLOYMENT, key)))
        efi_log(L"WARN: could not save BLS deployment");
}

static CHAR16* base_title_dup(CHAR16 *t) {
    UINTN n = 0; while (t[n]) n++;
    UINTN cut = n;
    for (UINTN i = 0; i + 8 <= n; i++)
        if (t[i]=='(' && t[i+1]=='o' && t[i+2]=='s' && t[i+3]=='t' &&
            t[i+4]=='r' && t[i+5]=='e' && t[i+6]=='e' && t[i+7]==':') { cut = i; break; }
    while (cut > 0 && (t[cut-1]==' ' || t[cut-1]=='\t')) cut--;
    CHAR16 *o = efi_allocate_pool((cut + 1) * sizeof(CHAR16));
    if (!o) return NULL;
    for (UINTN i = 0; i < cut; i++) o[i] = t[i];
    o[cut] = 0;
    return o;
}

static int bls_ostree_idx(CHAR16 *t) {
    UINTN n = 0; while (t[n]) n++;
    for (UINTN i = 0; i + 8 <= n; i++)
        if (t[i]=='(' && t[i+1]=='o' && t[i+2]=='s' && t[i+3]=='t' &&
            t[i+4]=='r' && t[i+5]=='e' && t[i+6]=='e' && t[i+7]==':') {
            UINTN j = i + 8; int v = 0, g = 0;
            while (t[j] >= '0' && t[j] <= '9') { v = v * 10 + (t[j] - '0'); j++; g = 1; }
            return g ? v : -1;
        }
    return -1;
}

static int bls_same_group(bls_rec_t *a, bls_rec_t *b) {
    if (a->volume != b->volume) return 0;
    if (a->machine && b->machine) return efi_strcmp(a->machine, b->machine) == 0;
    CHAR16 *ba = base_title_dup(a->title), *bb = base_title_dup(b->title);
    int eq = (ba && bb && efi_strcmp(ba, bb) == 0);
    if (ba) efi_free_pool(ba);
    if (bb) efi_free_pool(bb);
    return eq;
}

static void bls_scan(EFI_FILE_PROTOCOL *root, EFI_HANDLE volume, CHAR16 *dir,
                     bls_rec_t *recs, int *nrec) {
    EFI_FILE_PROTOCOL *d = efi_open_dir(root, dir);
    if (!d) return;
    CHAR16 name[MAX_PATH];
    int is_dir;
    while (*nrec < MAX_BLS && efi_read_dirent(d, name, MAX_PATH, &is_dir)) {
        if (is_dir || !ends_with_ci(name, L".conf")) continue;
        if (efi_strlen16(dir) + 1 + efi_strlen16(name) >= MAX_PATH) continue;
        CHAR16 path[MAX_PATH];
        SPrint(path, sizeof(path), L"%s\\%s", dir, name);
        CHAR16 *buf = read_text_from_root(root, path);
        if (!buf) continue;

        bls_rec_t r = {
            NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, -1, 0, -1, volume
        };
        int complete = 1;
        CHAR16 *start = buf;
        while (*start) {
            CHAR16 *end = start;
            while (*end && *end != '\n') end++;
            int had_nl = (*end == '\n');
            if (had_nl) *end = '\0';
            CHAR16 *cr = efi_strchr(start, '\r');
            if (cr) *cr = '\0';
            CHAR16 *line = trim(start);
            CHAR16 *v;
            if (line[0] && line[0] != '#') {
                if      ((v = bls_field(line, L"title")))         { if (!r.title)   r.title   = efi_strdup(v); }
                else if ((v = bls_field(line, L"version")))       { if (!r.version) r.version = efi_strdup(v); }
                else if ((v = bls_field(line, L"linux")))         { if (!r.kernel)  r.kernel  = efi_strdup(v); }
                else if ((v = bls_field(line, L"efi")))           { if (!r.efi)     r.efi     = efi_strdup(v); }
                else if ((v = bls_field(line, L"uki")))            { if (!r.efi)     r.efi     = efi_strdup(v); }
                else if ((v = bls_field(line, L"initrd")))        { complete = bls_accum(&r.initrd, v, '\n'); }
                else if ((v = bls_field(line, L"options")))       { complete = bls_accum(&r.options, v, ' '); }
                else if ((v = bls_field(line, L"machine-id")))    { if (!r.machine) r.machine = efi_strdup(v); }
                else if ((v = bls_field(line, L"architecture")))  { if (!r.arch)    r.arch    = efi_strdup(v); }
                else if ((v = bls_field(line, L"sort-key")))      { if (!r.sort_key) r.sort_key = efi_strdup(v); }
            }

            /* Without a trailing newline the line ends on the buffer's own
             * terminator - stepping past it reads off the allocation. */
            if (!complete || !had_nl) break;
            start = end + 1;
        }
        efi_free_pool(buf);

        if (!r.kernel && r.efi) { r.kernel = r.efi; r.efi = NULL; }
        if (complete && r.title && r.kernel && bls_arch_ok(r.arch)) {
            r.conf = efi_strdup(path);
            bls_tries(name, &r.tries_left, &r.tries_done);
            r.ot_idx = bls_ostree_idx(r.title);
            recs[(*nrec)++] = r;
        } else {
            if (r.title) efi_free_pool(r.title);
            if (r.version) efi_free_pool(r.version);
            if (r.kernel) efi_free_pool(r.kernel);
            if (r.efi) efi_free_pool(r.efi);
            if (r.initrd) efi_free_pool(r.initrd);
            if (r.options) efi_free_pool(r.options);
            if (r.machine) efi_free_pool(r.machine);
            if (r.arch) efi_free_pool(r.arch);
            if (r.sort_key) efi_free_pool(r.sort_key);
        }
    }
    d->Close(d);
}

int bls_detect(config_t *config, int quick) {
    bls_rec_t recs[MAX_BLS];
    int nrec = 0;

    UINTN nvol = 0;
    EFI_HANDLE *vols = efi_locate_handle_buffer(&gEfiSimpleFileSystemProtocolGuid, &nvol);
    if (vols) {
        for (UINTN v = 0; v < nvol && nrec < MAX_BLS; v++) {
            if (!scope_wants_volume(quick, vols[v])) continue;
            EFI_FILE_PROTOCOL *root = root_from_handle(vols[v]);
            if (!root) continue;
            bls_scan(root, vols[v], L"\\loader\\entries", recs, &nrec);
            bls_scan(root, vols[v], L"\\boot\\loader\\entries", recs, &nrec);
            root->Close(root);
        }
        efi_free_pool(vols);
    }
    if (nrec == 0) return 0;

    int used[MAX_BLS];
    for (int i = 0; i < nrec; i++) used[i] = 0;
    int groups = 0;

    for (int i = 0; i < nrec; i++) {
        if (used[i]) continue;
        int idx[MAX_BLS]; int n = 0;
        idx[n++] = i; used[i] = 1;
        for (int j = i + 1; j < nrec; j++)
            if (!used[j] && bls_same_group(&recs[i], &recs[j])) { idx[n++] = j; used[j] = 1; }

        for (int a = 1; a < n; a++) {
            int key = idx[a];
            int b = a - 1;
            while (b >= 0 && bls_deploy_precedes(&recs[key], &recs[idx[b]],
                                                  config->bls_sort_key_order)) {
                idx[b + 1] = idx[b]; b--;
            }
            idx[b + 1] = key;
        }

        deployment_t *deps = efi_allocate_pool((UINTN)n * sizeof(deployment_t));
        if (!deps) continue;
        int deps_ok = 1;
        for (int k = 0; k < n; k++) {
            bls_rec_t *r = &recs[idx[k]];
            deps[k].version    = r->version ? efi_strdup(r->version) : efi_strdup(L"unknown");
            deps[k].kernel     = bls_path_dup(r->kernel);
            deps[k].initrd     = bls_path_dup(r->initrd);
            if (!bls_set_cmdline(&deps[k], r->options, config->def_cmdline)) deps_ok = 0;
            deps[k].bls_path   = r->conf ? efi_strdup(r->conf) : NULL;
            deps[k].role       = (k == 0) ? DEPLOY_CURRENT : (k == 1 ? DEPLOY_ROLLBACK : DEPLOY_OLDER);
            deps[k].tries_left = r->tries_left;
            deps[k].tries_done = r->tries_done;
            deps[k].counted_this_boot = 0;
            if (!deps[k].version || !deps[k].kernel ||
                (r->initrd && !deps[k].initrd) ||
                (r->conf && !deps[k].bls_path))
                deps_ok = 0;
        }
        if (!deps_ok) {
            free_deployments(deps, (UINTN)n);
            continue;
        }

        UINTN def = bls_default_deployment(deps, (UINTN)n);

        CHAR16 *dispname = base_title_dup(recs[idx[0]].title);
        CHAR16 *dispicon = distro_icon(dispname);
        boot_entry_t *e = config_add_entry(config, dispname, dispicon,
                                           deps[def].kernel, deps[def].initrd,
                                           deps[def].cmdline, NULL, 0, 0, 0);
        if (e) {
            e->deployments    = deps;
            e->deploy_count   = (UINTN)n;
            e->deploy_default = def;
            e->deploy_sel     = def;
            e->hp_volume      = recs[idx[0]].volume;
            e->uuid           = efi_handle_partition_uuid(recs[idx[0]].volume);
            CHAR16 m[128];
            SPrint(m, sizeof(m), L"bls: attached %d deployment(s) to %s",
                   n, e->name);
            efi_log(m);
            groups++;
        } else {
            free_char16(&dispname);
            free_char16(&dispicon);
            free_deployments(deps, (UINTN)n);
        }
    }

    for (int i = 0; i < nrec; i++) {
        if (recs[i].title) efi_free_pool(recs[i].title);
        if (recs[i].version) efi_free_pool(recs[i].version);
        if (recs[i].kernel) efi_free_pool(recs[i].kernel);
        if (recs[i].initrd) efi_free_pool(recs[i].initrd);
        if (recs[i].options) efi_free_pool(recs[i].options);
        if (recs[i].machine) efi_free_pool(recs[i].machine);
        if (recs[i].conf) efi_free_pool(recs[i].conf);
        if (recs[i].arch) efi_free_pool(recs[i].arch);
        if (recs[i].sort_key) efi_free_pool(recs[i].sort_key);
    }

    if (groups) {
        CHAR16 m[64];
        SPrint(m, sizeof(m), L"bls: detected %d OSTree/BLS OS group(s)", groups);
        efi_log(m);
    }
    return groups;
}
