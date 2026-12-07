#include "filebrowse.h"
#include "gui.h"

#define FB_READ_BATCH 32
#define FB_READ_BUDGET_MS 4
#define FB_MAX_READ_BUFFER 65536
#define FB_CACHE_MAX_ENTRIES 1024

typedef struct {
    EFI_BLOCK_IO *io;
    UINT32 id;
    UINT32 block_size;
    EFI_LBA last_block;
    BOOLEAN read_only;
    BOOLEAN removable;
} fb_media_t;

struct fb_work {
    /* Only dereference the directory while its filesystem protocol remains installed. */
    EFI_HANDLE handle;
    EFI_FILE_IO_INTERFACE *fs;
    EFI_FILE_PROTOCOL *dir;
    fb_media_t media;
    fb_entry_t *pending;
    UINTN count, capacity, reads;
    UINT8 *buffer;
    UINTN buffer_size;

    EFI_HANDLE parent_handle;
    EFI_FILE_IO_INTERFACE *parent_fs;
    fb_media_t parent_media;
    CHAR16 parent_path[FB_PATH_MAX];
    fb_entry_t *parent;
    UINTN parent_count, parent_cursor, parent_scroll;
};

static void fb_strcpy(CHAR16 *dst, const CHAR16 *src) {
    UINTN i = 0;
    while (src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static int name_casefold(CHAR16 c) {
    if (c >= 'A' && c <= 'Z') return (int)(c + 32);
    return (int)c;
}

static int name_ci_cmp(const CHAR16 *a, const CHAR16 *b) {
    while (*a && *b) {
        int ca = name_casefold(*a), cb = name_casefold(*b);
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return (int)*a - (int)*b;
}

static int fb_compare(const void *pa, const void *pb) {
    const fb_entry_t *a = (const fb_entry_t*)pa;
    const fb_entry_t *b = (const fb_entry_t*)pb;
    if (a->is_dir != b->is_dir) return b->is_dir - a->is_dir;
    return name_ci_cmp(a->name, b->name);
}

int fb_is_efi(const CHAR16 *name) {
    UINTN n = 0;
    while (name && name[n]) n++;
    if (n < 4) return 0;
    CHAR16 a = name[n-4], b = name[n-3], c = name[n-2], d = name[n-1];
    if (b >= 'A' && b <= 'Z') b += 32;
    if (c >= 'A' && c <= 'Z') c += 32;
    if (d >= 'A' && d <= 'Z') d += 32;
    return a == '.' && b == 'e' && c == 'f' && d == 'i';
}

int fb_is_initrd(const CHAR16 *name) {
    if (!name || !name[0]) return 0;
    static const CHAR16 *pfx[] = { L"initrd", L"initramfs", L"initram" };
    for (UINTN i = 0; i < 3; i++) {
        UINTN k = 0;
        while (pfx[i][k] && name[k]) {
            if (name_casefold(name[k]) != name_casefold(pfx[i][k])) break;
            k++;
        }
        if (!pfx[i][k]) return 1;
    }
    return 0;
}

int fb_is_kernel(const CHAR16 *name) {
    if (fb_is_efi(name)) return 1;
    if (!name || !name[0]) return 0;
    static const CHAR16 *pfx[] = { L"vmlinuz", L"bzImage", L"zImage",
                                   L"uImage", L"kernel", L"Image" };
    for (UINTN i = 0; i < 6; i++) {
        UINTN k = 0;
        while (pfx[i][k] && name[k]) {
            if (name_casefold(name[k]) != name_casefold(pfx[i][k])) break;
            k++;
        }
        if (!pfx[i][k]) return 1;
    }
    return 0;
}

void fb_format_size(UINT64 size, CHAR16 *buf, UINTN cap) {
    if (!buf || cap < 4) return;
    UINT64 u = size;
    int i = 0;
    static const CHAR16 unit[] = { 'B', 'K', 'M', 'G', 'T' };
    while (u >= 1024 && i < 4) { u /= 1024; i++; }
    if (i == 0) {
        SPrint(buf, cap, L"%ld B", (long)size);
    } else {
        UINTN whole = u;
        UINT64 rem = size - (whole << (10 * i));
        UINTN frac = (UINTN)(rem * 10 / (UINT64)(1ULL << (10 * i)));
        if (frac >= 10) { frac = 0; whole++; }
        if (frac) SPrint(buf, cap, L"%d.%d %cB", (int)whole, (int)frac, unit[i]);
        else      SPrint(buf, cap, L"%d %cB", (int)whole, unit[i]);
    }
}

static EFI_FILE_IO_INTERFACE *filesystem(EFI_HANDLE h) {
    if (!h) return NULL;
    EFI_FILE_IO_INTERFACE *io = NULL;
    if (EFI_ERROR(BS->HandleProtocol(h, &gEfiSimpleFileSystemProtocolGuid, (void **)&io)))
        return NULL;
    return io;
}

static EFI_FILE_PROTOCOL *open_root(EFI_FILE_IO_INTERFACE *io) {
    EFI_FILE_PROTOCOL *root = NULL;
    if (!io || EFI_ERROR(io->OpenVolume(io, &root))) return NULL;
    return root;
}

static int get_media(EFI_HANDLE h, fb_media_t *id) {
    EFI_BLOCK_IO *io = NULL;
    *id = (fb_media_t){0};
    if (EFI_ERROR(BS->HandleProtocol(h, &gEfiBlockIoProtocolGuid, (void **)&io)))
        return 1; /* Some firmware filesystems have no Block I/O device. */
    if (!io || !io->Media || !io->Media->MediaPresent) return 0;
    EFI_BLOCK_IO_MEDIA *m = io->Media;
    *id = (fb_media_t){ io, m->MediaId, m->BlockSize, m->LastBlock,
                       m->ReadOnly, m->RemovableMedia };
    return 1;
}

static int same_media(EFI_HANDLE h, const fb_media_t *expected) {
    fb_media_t current;
    return get_media(h, &current) && current.io == expected->io &&
           current.id == expected->id && current.block_size == expected->block_size &&
           current.last_block == expected->last_block &&
           current.read_only == expected->read_only && current.removable == expected->removable;
}

static int volume_has_path(EFI_HANDLE h, CHAR16 *path) {
    EFI_FILE_PROTOCOL *root = open_root(filesystem(h));
    if (!root) return 0;
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS st = root->Open(root, &f, path, EFI_FILE_MODE_READ, 0);
    if (f) f->Close(f);
    root->Close(root);
    return !EFI_ERROR(st);
}

static void free_entries(fb_entry_t *entries, UINTN count) {
    for (UINTN i = 0; i < count; i++) efi_free_pool(entries[i].name);
    efi_free_pool(entries);
}

static void clear_listing(fb_t *s) {
    free_entries(s->entries, s->entry_count);
    s->entries = NULL;
    s->entry_count = 0;
    s->cursor = 0;
    s->scroll = 0;
    s->truncated = 0;
    s->read_error = 0;
}

static void close_directory(struct fb_work *w) {
    /* A driver that removed its SFS interface owns the lifetime of its handles. */
    if (w->dir && filesystem(w->handle) == w->fs) w->dir->Close(w->dir);
    w->dir = NULL;
}

static void cancel_listing(fb_t *s) {
    struct fb_work *w = s->work;
    if (!w) return;
    close_directory(w);
    free_entries(w->pending, w->count);
    w->pending = NULL;
    w->count = w->capacity = w->reads = 0;
    w->handle = NULL;
    w->fs = NULL;
    s->loading = 0;
}

static void clear_parent(struct fb_work *w) {
    free_entries(w->parent, w->parent_count);
    w->parent = NULL;
    w->parent_count = 0;
    w->parent_handle = NULL;
}

static void fb_free_volumes(fb_t *s) {
    if (!s) return;
    for (UINTN i = 0; i < s->vol_count; i++) {
        if (s->vols[i].uuid) efi_free_pool(s->vols[i].uuid);
        if (s->vols[i].label) efi_free_pool(s->vols[i].label);
    }
    if (s->vols) { efi_free_pool(s->vols); s->vols = NULL; }
    s->vol_count = 0;
    s->vol_cur = 0;
}

void fb_free(fb_t *s) {
    if (!s) return;
    cancel_listing(s);
    clear_listing(s);
    if (s->work) {
        clear_parent(s->work);
        efi_free_pool(s->work->buffer);
        efi_free_pool(s->work);
        s->work = NULL;
    }
    fb_free_volumes(s);
    s->path[0] = 0;
}

int fb_init(fb_t *s) {
    if (!s) return 0;
    ZeroMem(s, sizeof(*s));

    UINTN n = 0;
    EFI_HANDLE *hs = efi_locate_handle_buffer(&gEfiSimpleFileSystemProtocolGuid, &n);
    if (!hs || n == 0) { efi_free_pool(hs); return 0; }

    EFI_HANDLE boot_h = efi_boot_volume_handle();
    UINTN boot_idx = n;
    for (UINTN i = 0; i < n; i++) {
        if (hs[i] == boot_h) { boot_idx = i; break; }
    }
    if (boot_idx >= n)
        for (UINTN i = 0; i < n; i++) {
            if (volume_has_path(hs[i], L"\\EFI\\visor\\boot.conf")) { boot_idx = i; break; }
        }
    if (boot_idx >= n)
        for (UINTN i = 0; i < n; i++) {
            if (volume_has_path(hs[i], L"\\EFI")) { boot_idx = i; break; }
        }

    fb_volume_t *vols = efi_allocate_pool(n * sizeof(fb_volume_t));
    if (!vols) { efi_free_pool(hs); return 0; }

    UINTN out = 0;
    for (UINTN pass = 0; pass < 2 && out < n; pass++) {
        for (UINTN i = 0; i < n; i++) {
            if (pass == 0 && i != boot_idx) continue;
            if (pass == 1 && i == boot_idx) continue;
            if (!efi_handle_has_filesystem(hs[i])) continue;

            fb_volume_t *v = &vols[out++];
            v->handle = hs[i];
            v->uuid = efi_handle_partition_uuid(hs[i]);
            if (i == boot_idx) {
                v->label = efi_strdup(L"boot");
            } else if (v->uuid) {
                CHAR16 *lb = efi_allocate_pool(13 * sizeof(CHAR16));
                if (lb) {
                    UINTN k = 0;
                    while (v->uuid[k] && k < 8) { lb[k] = v->uuid[k]; k++; }
                    lb[k++] = '.'; lb[k++] = '.'; lb[k++] = '.';
                    lb[k] = 0;
                    v->label = lb;
                } else {
                    v->label = efi_strdup(L"vol");
                }
            } else {
                CHAR16 lb[16];
                SPrint(lb, sizeof(lb), L"vol %d", (int)out);
                v->label = efi_strdup(lb);
            }
        }
    }
    efi_free_pool(hs);

    if (!out) { efi_free_pool(vols); return 0; }
    s->vols = vols;
    s->vol_count = out;
    if (s->vol_cur >= s->vol_count) s->vol_cur = 0;

    fb_strcpy(s->path, L"\\");
    return 1;
}

int fb_set_path(fb_t *s, CHAR16 *path) {
    if (!s || !path) return 0;
    UINTN n = 0;
    while (path[n]) n++;
    if (n == 0 || n >= FB_PATH_MAX) return 0;
    UINTN i = 0;
    while (i <= n) { s->path[i] = path[i]; i++; }
    while (n > 1 && s->path[n-1] == '\\') { s->path[n-1] = 0; n--; }
    if (s->path[0] != '\\') {
        CHAR16 tmp[FB_PATH_MAX];
        UINTN t = 0;
        tmp[t++] = '\\';
        for (i = 0; s->path[i] && t < FB_PATH_MAX - 1; i++) tmp[t++] = s->path[i];
        tmp[t] = 0;
        fb_strcpy(s->path, tmp);
    }
    return 1;
}

static int fb_grow(fb_entry_t **arr, UINTN *cap, UINTN need) {
    UINTN ncap = (*cap) ? *cap : 64;
    while (ncap < need) ncap *= 2;
    fb_entry_t *na = efi_allocate_pool(ncap * sizeof(fb_entry_t));
    if (!na) return 0;
    for (UINTN i = 0; i < *cap; i++) na[i] = (*arr)[i];
    if (*arr) efi_free_pool(*arr);
    *arr = na;
    *cap = ncap;
    return 1;
}

static void sort_entries(fb_entry_t *entries, UINTN count) {
    if (count < 2) return;
    fb_entry_t *scratch = efi_allocate_pool(count * sizeof(*scratch));
    if (!scratch) return;

    fb_entry_t *src = entries, *dst = scratch;
    for (UINTN width = 1; width < count; width *= 2) {
        for (UINTN lo = 0; lo < count; lo += 2 * width) {
            UINTN mid = lo + width < count ? lo + width : count;
            UINTN hi = mid + width < count ? mid + width : count;
            UINTN i = lo, j = mid, k = lo;
            while (i < mid && j < hi)
                dst[k++] = fb_compare(&src[i], &src[j]) <= 0 ? src[i++] : src[j++];
            while (i < mid) dst[k++] = src[i++];
            while (j < hi) dst[k++] = src[j++];
        }
        fb_entry_t *swap = src;
        src = dst;
        dst = swap;
    }

    if (src != entries) CopyMem(entries, src, count * sizeof(*entries));
    efi_free_pool(scratch);
}

static int finish_listing(fb_t *s) {
    struct fb_work *w = s->work;
    close_directory(w);
    sort_entries(w->pending, w->count);
    s->entries = w->pending;
    s->entry_count = w->count;
    s->cursor = s->scroll = 0;
    w->pending = NULL;
    w->count = w->capacity = w->reads = 0;
    s->loading = 0;
    return 1;
}

static int abandon_media(fb_t *s) {
    cancel_listing(s);
    clear_listing(s);
    clear_parent(s->work);
    s->read_error = 1;
    return 1;
}

int fb_list(fb_t *s) {
    if (!s || s->vol_cur >= s->vol_count) return 0;
    cancel_listing(s);
    clear_listing(s);
    if (!s->work) {
        s->work = efi_allocate_pool(sizeof(*s->work));
        if (!s->work) {
            s->truncated = 1;
            return 0;
        }
        ZeroMem(s->work, sizeof(*s->work));
    }
    s->loading = 1;
    return 1;
}

static EFI_STATUS open_directory(fb_t *s) {
    struct fb_work *w = s->work;
    w->handle = s->vols[s->vol_cur].handle;
    w->fs = filesystem(w->handle);
    if (!w->fs) return EFI_UNSUPPORTED;
    if (!get_media(w->handle, &w->media)) return EFI_NO_MEDIA;

    EFI_FILE_PROTOCOL *root = NULL;
    EFI_STATUS st = w->fs->OpenVolume(w->fs, &root);
    if (EFI_ERROR(st) || !root) return EFI_ERROR(st) ? st : EFI_DEVICE_ERROR;

    EFI_FILE_PROTOCOL *dir = NULL;
    st = root->Open(root, &dir, s->path, EFI_FILE_MODE_READ, 0);
    if (st != EFI_MEDIA_CHANGED && st != EFI_NO_MEDIA &&
        (EFI_ERROR(st) || !dir) && s->path[0] == '\\' && !s->path[1]) {
        dir = NULL;
        st = root->Open(root, &dir, L"", EFI_FILE_MODE_READ, 0);
    }
    root->Close(root);
    if (EFI_ERROR(st) || !dir) return EFI_ERROR(st) ? st : EFI_DEVICE_ERROR;
    w->dir = dir;
    return EFI_SUCCESS;
}

/* A few firmware drivers return several records in one directory read. */
static int append_records(fb_t *s, UINT8 *buf, UINTN size) {
    struct fb_work *w = s->work;
    UINTN min_record = SIZE_OF_EFI_FILE_INFO + sizeof(CHAR16);
    while (size) {
        if (size < min_record) {
            s->read_error = 1;
            return 0;
        }
        EFI_FILE_INFO info;
        CopyMem(&info, buf, SIZE_OF_EFI_FILE_INFO);
        if (info.Size < min_record || info.Size > size || info.Size % sizeof(CHAR16)) {
            s->read_error = 1;
            return 0;
        }

        UINTN space = ((UINTN)info.Size - SIZE_OF_EFI_FILE_INFO) / sizeof(CHAR16);
        const CHAR16 *name = (const CHAR16 *)(buf + SIZE_OF_EFI_FILE_INFO);
        UINTN nlen = 0;
        while (nlen < space && name[nlen]) nlen++;
        if (nlen == space) {
            s->read_error = 1;
            return 0;
        }

        if (nlen >= FB_NAME_MAX) {
            s->truncated = 1;
        } else if (nlen && !(name[0] == '.' &&
                    (nlen == 1 || (nlen == 2 && name[1] == '.')))) {
            if (w->count == FB_MAX_ENTRIES ||
                (w->count == w->capacity &&
                 !fb_grow(&w->pending, &w->capacity, w->count + 1))) {
                s->truncated = 1;
                return 0;
            }
            CHAR16 *copy = efi_allocate_pool((nlen + 1) * sizeof(CHAR16));
            if (!copy) {
                s->truncated = 1;
                return 0;
            }
            CopyMem(copy, (void *)name, (nlen + 1) * sizeof(CHAR16));
            w->pending[w->count++] = (fb_entry_t){
                copy, info.FileSize, (info.Attribute & EFI_FILE_DIRECTORY) != 0
            };
        }
        buf += (UINTN)info.Size;
        size -= (UINTN)info.Size;
    }
    return 1;
}

int fb_poll(fb_t *s) {
    if (!s || !s->loading) return 0;
    struct fb_work *w = s->work;
    UINT64 started = efi_get_tick();
    if (!w->dir) {
        EFI_STATUS st = open_directory(s);
        if (st == EFI_MEDIA_CHANGED || st == EFI_NO_MEDIA) return abandon_media(s);
        if (EFI_ERROR(st)) {
            s->read_error = 1;
            return finish_listing(s);
        }
    } else if (filesystem(w->handle) != w->fs || !same_media(w->handle, &w->media)) {
        return abandon_media(s);
    }

    UINT8 stackbuf[1024] __attribute__((aligned(8)));
    for (UINTN i = 0; i < FB_READ_BATCH; i++) {
        if (w->reads >= FB_MAX_READS) {
            s->truncated = 1;
            return finish_listing(s);
        }

        UINT8 *buf = w->buffer ? w->buffer : stackbuf;
        UINTN capacity = w->buffer ? w->buffer_size : sizeof(stackbuf);
        UINTN size = capacity;
        EFI_STATUS st = w->dir->Read(w->dir, &size, buf);
        w->reads++;
        if (st == EFI_MEDIA_CHANGED || st == EFI_NO_MEDIA) return abandon_media(s);
        if (st == EFI_BUFFER_TOO_SMALL && size > capacity) {
            UINT8 *larger = size <= FB_MAX_READ_BUFFER ? efi_allocate_pool(size) : NULL;
            if (!larger) {
                s->truncated = 1;
                return finish_listing(s);
            }
            efi_free_pool(w->buffer);
            w->buffer = larger;
            w->buffer_size = size;
        } else {
            if (EFI_ERROR(st) || size > capacity) {
                s->read_error = 1;
                return finish_listing(s);
            }
            if (!size || !append_records(s, buf, size)) return finish_listing(s);
        }
        if (efi_get_tick() - started >= FB_READ_BUDGET_MS) break;
    }
    return 0;
}

static int same_directory_path(CHAR16 *a, CHAR16 *b) {
    UINTN an = StrLen(a), bn = StrLen(b);
    while (an > 1 && a[an - 1] == '\\') an--;
    while (bn > 1 && b[bn - 1] == '\\') bn--;
    if (an != bn) return 0;
    for (UINTN i = 0; i < an; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void remember_parent(fb_t *s) {
    struct fb_work *w = s->work;
    if (!w) return;
    clear_parent(w);
    /* fb_enter validated this listing's identity. Cache only read-only, fixed media. */
    if (s->loading || s->read_error || s->truncated || !s->entry_count ||
        s->entry_count > FB_CACHE_MAX_ENTRIES || !w->media.io ||
        w->media.removable || !w->media.read_only)
        return;

    w->parent_handle = w->handle;
    w->parent_fs = w->fs;
    w->parent_media = w->media;
    fb_strcpy(w->parent_path, s->path);
    w->parent = s->entries;
    w->parent_count = s->entry_count;
    w->parent_cursor = s->cursor;
    w->parent_scroll = s->scroll;
    s->entries = NULL;
    s->entry_count = 0;
}

static int restore_parent(fb_t *s) {
    struct fb_work *w = s->work;
    if (!w || !w->parent) return 0;
    EFI_HANDLE h = s->vols[s->vol_cur].handle;
    if (h != w->parent_handle || !same_directory_path(s->path, w->parent_path) ||
        filesystem(h) != w->parent_fs || !same_media(h, &w->parent_media)) {
        clear_parent(w);
        return 0;
    }

    cancel_listing(s);
    clear_listing(s);
    w->handle = w->parent_handle;
    w->fs = w->parent_fs;
    w->media = w->parent_media;
    s->entries = w->parent;
    s->entry_count = w->parent_count;
    s->cursor = w->parent_cursor;
    s->scroll = w->parent_scroll;
    w->parent = NULL;
    w->parent_count = 0;
    w->parent_handle = NULL;
    return 1;
}

static int validate_listing(fb_t *s) {
    struct fb_work *w = s->work;
    if (w && w->fs && filesystem(w->handle) == w->fs && same_media(w->handle, &w->media))
        return 1;
    if (w) abandon_media(s);
    return 0;
}

int fb_enter(fb_t *s) {
    if (!s || s->cursor >= s->entry_count || !validate_listing(s)) return 0;
    fb_entry_t *e = &s->entries[s->cursor];
    if (!e->is_dir) return 0;

    UINTN plen = 0;
    while (s->path[plen]) plen++;
    UINTN nlen = 0;
    while (e->name[nlen]) nlen++;
    if (plen + nlen + 2 >= FB_PATH_MAX) return 0;

    if (plen == 1 && s->path[0] == '\\') {
        plen = 0;
    }
    CHAR16 tmp[FB_PATH_MAX];
    UINTN t = 0;
    for (UINTN i = 0; i < plen; i++) tmp[t++] = s->path[i];
    if (t == 0 || tmp[t-1] != '\\') tmp[t++] = '\\';
    for (UINTN i = 0; i < nlen; i++) tmp[t++] = e->name[i];
    tmp[t++] = '\\';
    tmp[t] = 0;
    remember_parent(s);
    for (UINTN i = 0; i <= t; i++) s->path[i] = tmp[i];

    fb_list(s);
    return 1;
}

int fb_up(fb_t *s) {
    if (!s) return 0;
    UINTN plen = 0;
    while (s->path[plen]) plen++;
    if (plen <= 1) return 0;
    UINTN cut = plen - 1;
    while (cut > 0 && s->path[cut-1] != '\\') cut--;
    if (cut == 0) {
        s->path[0] = '\\';
        s->path[1] = 0;
    } else {
        s->path[cut] = 0;
    }
    if (!restore_parent(s)) fb_list(s);
    return 1;
}

void fb_switch_volume(fb_t *s, int dir) {
    if (!s || s->vol_count < 2) return;
    INTN nv = (INTN)s->vol_cur + dir;
    if (nv < 0) nv = (INTN)s->vol_count - 1;
    if (nv >= (INTN)s->vol_count) nv = 0;
    if (s->work) clear_parent(s->work);
    s->vol_cur = (UINTN)nv;
    fb_strcpy(s->path, L"\\");
    fb_list(s);
}

void fb_move(fb_t *s, int delta) {
    if (!s || s->entry_count == 0) return;
    INTN nc = (INTN)s->cursor + delta;
    if (nc < 0) nc = 0;
    if (nc >= (INTN)s->entry_count) nc = (INTN)s->entry_count - 1;
    s->cursor = (UINTN)nc;
}

fb_entry_t* fb_cursor(fb_t *s) {
    if (!s || s->cursor >= s->entry_count) return NULL;
    return &s->entries[s->cursor];
}

int fb_boot_apply(fb_t *s, struct gui_state *gui) {
    if (!s || !gui) return 0;
    fb_entry_t *e = fb_cursor(s);
    if (!e || e->is_dir || !validate_listing(s)) return 0;

    UINTN plen = 0;
    while (s->path[plen]) plen++;
    UINTN nlen = 0;
    while (e->name[nlen]) nlen++;
    CHAR16 full[FB_PATH_MAX + FB_NAME_MAX];
    if (plen + nlen + 2 >= FB_PATH_MAX + FB_NAME_MAX) return 0;
    UINTN t = 0;
    for (UINTN i = 0; i < plen; i++) full[t++] = s->path[i];
    if (t == 0 || full[t-1] != '\\') full[t++] = '\\';
    for (UINTN i = 0; i < nlen; i++) full[t++] = e->name[i];
    full[t] = 0;

    if (fb_is_initrd(e->name)) {
        CHAR16 *path = efi_strdup(full);
        if (!path) return 0;
        if (gui->override_initrd_path) efi_free_pool(gui->override_initrd_path);
        gui->override_initrd_path = path;
        gui->override_initrd_set = 1;
        return 2;
    }

    CHAR16 *path = efi_strdup(full);
    if (!path) return 0;

    CHAR16 *uuid = s->vols[s->vol_cur].uuid;
    CHAR16 *uuid_copy = uuid && uuid[0] ? efi_strdup(uuid) : NULL;
    if (uuid && uuid[0] && !uuid_copy) {
        efi_free_pool(path);
        return 0;
    }
    CHAR16 *initrd = NULL;

    if (fb_is_kernel(e->name) && !fb_is_efi(e->name)) {
        for (UINTN i = 0; i < s->entry_count; i++) {
            fb_entry_t *cand = &s->entries[i];
            if (cand == e || cand->is_dir || !fb_is_initrd(cand->name)) continue;
            UINTN cn = 0;
            while (cand->name[cn]) cn++;
            if (plen + cn + 2 >= FB_PATH_MAX + FB_NAME_MAX) break;
            CHAR16 ip[FB_PATH_MAX + FB_NAME_MAX];
            UINTN k = 0;
            for (UINTN j = 0; j < plen; j++) ip[k++] = s->path[j];
            if (k == 0 || ip[k-1] != '\\') ip[k++] = '\\';
            for (UINTN j = 0; j < cn; j++) ip[k++] = cand->name[j];
            ip[k] = 0;
            initrd = efi_strdup(ip);
            if (!initrd) {
                efi_free_pool(uuid_copy);
                efi_free_pool(path);
                return 0;
            }
            break;
        }
    }
    efi_free_pool(gui->override_kernel_path);
    efi_free_pool(gui->override_uuid);
    gui->override_kernel_path = path;
    gui->override_uuid = uuid_copy;
    gui->override_volume = s->vols[s->vol_cur].handle;
    if (initrd) {
        efi_free_pool(gui->override_initrd_path);
        gui->override_initrd_path = initrd;
        gui->override_initrd_set = 1;
    }
    return 1;
}
