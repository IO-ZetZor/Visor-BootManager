/* efi_file.c - file open/read/rename and whole-file loading */
#include "efi_helpers_internal.h"

typedef struct {
    EFI_HANDLE *volumes;
    UINTN count;
    int boot_missing;
} file_misses_t;

static EFI_STATUS open_on_volume(efi_file_t *file, EFI_HANDLE volume,
                                 CHAR16 *path) {
    UINT64 t_mount = arch_now_us();
    EFI_FILE_PROTOCOL *root = open_root_on_handle(volume);
    efi_log_slow(L"OpenVolume (mounting the volume)", t_mount);
    if (!root) return EFI_DEVICE_ERROR;

    EFI_FILE_PROTOCOL *handle = NULL;
    UINT64 t_open = arch_now_us();
    EFI_STATUS status = root->Open(root, &handle, path, EFI_FILE_MODE_READ, 0);
    efi_log_slow(L"Open (resolving the path on the volume)", t_open);
    if (EFI_ERROR(status) || !handle) {
        root->Close(root);
        return EFI_ERROR(status) ? status : EFI_DEVICE_ERROR;
    }

    file->root = root;
    file->handle = handle;
    file->volume = volume;
    return EFI_SUCCESS;
}

static int volume_missing(const file_misses_t *misses, EFI_HANDLE volume) {
    for (UINTN i = 0; i < misses->count; i++)
        if (misses->volumes[i] == volume) return 1;
    return 0;
}

static int find_file(efi_file_t *file, CHAR16 *path, CHAR16 *uuid,
                     file_misses_t *misses) {
    EFI_HANDLE boot = boot_device_handle();
    if (boot && !misses->boot_missing &&
        efi_handle_matches_partition_uuid(boot, uuid)) {
        EFI_STATUS status = open_on_volume(file, boot, path);
        if (!EFI_ERROR(status)) return 1;
        misses->boot_missing = (status == EFI_NOT_FOUND);
    }

    /* Drivers can publish Simple FS on a child handle. Repeat enumeration,
     * but only reopen volumes that were not conclusively searched yet. */
    UINTN count = 0;
    EFI_HANDLE *handles = efi_locate_handle_buffer(
        &gEfiSimpleFileSystemProtocolGuid, &count);
    UINTN searched = 0;
    for (UINTN i = 0; i < count; i++) {
        EFI_HANDLE h = handles[i];
        if (h == boot && misses->boot_missing) continue;
        if (volume_missing(misses, h)) {
            handles[searched++] = h;
            continue;
        }
        if (!efi_handle_matches_partition_uuid(h, uuid)) continue;
        EFI_STATUS status = open_on_volume(file, h, path);
        if (!EFI_ERROR(status)) {
            efi_free_pool(handles);
            return 1;
        }
        if (status == EFI_NOT_FOUND) {
            if (h == boot) misses->boot_missing = 1;
            else handles[searched++] = h;
        }
    }

    efi_free_pool(misses->volumes);
    misses->volumes = handles;
    misses->count = searched;
    return 0;
}

efi_file_t* efi_fopen_uuid(CHAR16 *path, CHAR16 *uuid) {
    if (!path) return NULL;
    CHAR16 nbuf[NORM_PATH_MAX];
    path = collapse_backslashes(path, nbuf, NORM_PATH_MAX);

    efi_file_t *file = efi_allocate_pool(sizeof(efi_file_t));
    if (!file) return NULL;
    file_misses_t misses = {0};
    if (find_file(file, path, uuid, &misses)) goto found;

    int start_pending = efi_fs_drivers_deferred();
    if (g_deferred_lazy && (start_pending || fs_probe_in_progress())) {
        if (start_pending) {
            efi_start_deferred_images();
            if (find_file(file, path, uuid, &misses)) goto found;
        }

        UINTN probed = 0;
        while (efi_connect_next_block(uuid)) {
            probed++;
            if (!find_file(file, path, uuid, &misses)) continue;
            CHAR16 m[96];
            SPrint(m, sizeof(m),
                   L"drivers: file found after probing %d block device(s)",
                   (int)probed);
            efi_log(m);
            goto found;
        }
    }

    efi_free_pool(misses.volumes);
    efi_free_pool(file);
    return NULL;

found:
    efi_free_pool(misses.volumes);
    return file;
}

efi_file_t* efi_fopen(CHAR16 *path) {
    return efi_fopen_uuid(path, NULL);
}

void efi_fclose(efi_file_t *file) {
    if (!file) return;
    if (file->handle) {
        file->handle->Close(file->handle);
    }
    if (file->root) {
        file->root->Close(file->root);
    }
    efi_free_pool(file);
}

UINTN efi_fread(efi_file_t *file, void *buf, UINTN size) {
    if (!file || !file->handle || !buf) return 0;
    EFI_STATUS status = file->handle->Read(file->handle, &size, buf);
    if (EFI_ERROR(status)) return 0;
    return size;
}

int efi_file_exists_root(EFI_FILE_PROTOCOL *root, CHAR16 *path) {
    if (!root) return 0;
    CHAR16 nbuf[NORM_PATH_MAX];
    path = collapse_backslashes(path, nbuf, NORM_PATH_MAX);
    EFI_FILE_PROTOCOL *f = NULL;
    UINT64 t0 = arch_now_us();
    EFI_STATUS s = root->Open(root, &f, path, EFI_FILE_MODE_READ, 0);
    efi_log_slow(L"Open (existence check while searching for the file)", t0);
    if (EFI_ERROR(s) || !f)
        return 0;
    f->Close(f);
    return 1;
}

EFI_FILE_PROTOCOL* efi_open_dir(EFI_FILE_PROTOCOL *root, CHAR16 *path) {
    if (!root) return NULL;
    EFI_FILE_PROTOCOL *d = NULL;
    UINT64 t0 = arch_now_us();
    EFI_STATUS s = root->Open(root, &d, path, EFI_FILE_MODE_READ, 0);
    efi_log_slow(L"Open (resolving the directory itself)", t0);
    if (EFI_ERROR(s))
        return NULL;
    return d;
}

static int read_dirent_core(EFI_FILE_PROTOCOL *dir, CHAR16 *name_out,
                            UINTN name_cap, int *is_dir) {
    UINT8 sbuf[1024] __attribute__((aligned(8)));
    for (;;) {
        UINT8 *buf = sbuf;
        UINT8 *heap = NULL;
        UINTN size = sizeof(sbuf);
        EFI_STATUS s = dir->Read(dir, &size, buf);
        if (s == EFI_BUFFER_TOO_SMALL && size > sizeof(sbuf)) {
            heap = efi_allocate_pool(size);
            if (!heap) return 0;
            buf = heap;
            s = dir->Read(dir, &size, buf);
        }
        if (EFI_ERROR(s) || size == 0) {
            if (heap) efi_free_pool(heap);
            return 0;
        }

        if (size < SIZE_OF_EFI_FILE_INFO + sizeof(CHAR16)) {
            if (heap) efi_free_pool(heap);
            continue;
        }
        EFI_FILE_INFO *info = (EFI_FILE_INFO *)buf;
        CHAR16 *fn = info->FileName;
        UINTN fn_max = (size - SIZE_OF_EFI_FILE_INFO) / sizeof(CHAR16);

        if (fn_max >= 2 && fn[0] == '.' &&
            (fn[1] == '\0' || (fn_max >= 3 && fn[1] == '.' && fn[2] == '\0'))) {
            if (heap) efi_free_pool(heap);
            continue;
        }
        UINTN i = 0;
        while (i < fn_max && fn[i] && i < name_cap - 1) {
            name_out[i] = fn[i];
            i++;
        }
        name_out[i] = '\0';
        if (is_dir) *is_dir = (info->Attribute & EFI_FILE_DIRECTORY) != 0;
        if (heap) efi_free_pool(heap);
        return 1;
    }
}

int efi_read_dirent(EFI_FILE_PROTOCOL *dir, CHAR16 *name_out, UINTN name_cap, int *is_dir) {
    if (!dir || !name_out || name_cap == 0) return 0;
    return read_dirent_core(dir, name_out, name_cap, is_dir);
}

int efi_readdir(efi_file_t *dir, CHAR16 *name_out, UINTN name_cap, int *is_dir) {
    if (!dir || !dir->handle || !name_out || name_cap == 0) return 0;
    return read_dirent_core(dir->handle, name_out, name_cap, is_dir);
}

UINT64 efi_file_size(EFI_FILE_PROTOCOL *fh) {
    if (!fh) return 0;

    UINT64 t0 = arch_now_us();
    UINTN info_size = 0;
    EFI_STATUS s = fh->GetInfo(fh, &gEfiFileInfoGuid, &info_size, NULL);
    if (s == EFI_BUFFER_TOO_SMALL && info_size > 0) {
        EFI_FILE_INFO *info = efi_allocate_pool(info_size);
        if (info) {
            s = fh->GetInfo(fh, &gEfiFileInfoGuid, &info_size, info);

            if (!EFI_ERROR(s) && info->FileSize > 0) {
                UINT64 size = info->FileSize;
                efi_free_pool(info);
                efi_log_slow(L"GetInfo (asking the driver for the file size)", t0);
                return size;
            }
            efi_free_pool(info);
        }
    }

    efi_log(L"size: GetInfo gave no file size - falling back to a seek to the end");
    UINT64 size = 0;
    fh->SetPosition(fh, ~0ULL);
    if (EFI_ERROR(fh->GetPosition(fh, &size))) size = 0;
    fh->SetPosition(fh, 0);
    efi_log_slow(L"SetPosition/GetPosition (file size by seeking to the end)", t0);
    return size;
}

#define BIG_READ_MIN   (16ULL * 1024 * 1024)
#define BIG_READ_CHUNK (8ULL  * 1024 * 1024)

static int big_read_console(void) {
    return visor_log_to_console && !visor_quiet && ST && ST->ConOut;
}

static void big_read_progress(UINTN done, UINT64 size) {
    if (!big_read_console()) return;
    CHAR16 line[64];
    SPrint(line, sizeof(line), L"\r  reading %d of %d MB ",
           (int)(done / (1024 * 1024)), (int)(size / (1024 * 1024)));
    ST->ConOut->OutputString(ST->ConOut, line);
}

static efi_file_buffer_t* efi_read_open_file(efi_file_t *file) {
    if (!file) return NULL;

    UINT64 size = efi_file_size(file->handle);

    if (size == 0 || size > 512ULL * 1024 * 1024) {
        CHAR16 d[96];
        SPrint(d, sizeof(d), L"WARN: file size %ld is zero or implausibly large - skipping", size);
        efi_log(d);
        efi_fclose(file);
        return NULL;
    }

    efi_file_buffer_t *buf = efi_allocate_pool(sizeof(efi_file_buffer_t));
    if (!buf) {
        efi_fclose(file);
        return NULL;
    }

    UINT64 t_alloc = arch_now_us();
    buf->data = efi_allocate_pool((UINTN)size);
    if (!buf->data) {
        efi_free_pool(buf);
        efi_fclose(file);
        return NULL;
    }
    efi_log_slow(L"AllocatePool for the whole-file buffer", t_alloc);

    int big = size >= BIG_READ_MIN;
    if (big) {
        CHAR16 d[112];
        SPrint(d, sizeof(d),
               L"read: %d MB to load - a non-FAT filesystem driver makes this slow",
               (int)(size / (1024 * 1024)));
        efi_log(d);
    }

    UINT64 t0 = arch_now_us();
    UINTN total = 0;
    int chunk = 0;
    while (total < (UINTN)size) {
        UINTN want = (UINTN)size - total;
        if (big && want > (UINTN)BIG_READ_CHUNK) want = (UINTN)BIG_READ_CHUNK;
        UINT64 t_chunk = arch_now_us();
        UINTN n = efi_fread(file, (UINT8*)buf->data + total, want);
        if (n == 0) break;
        total += n;
        if (big) {
            UINT64 cms = (arch_now_us() - t_chunk) / 1000;
            if (cms == 0) cms = 1;
            CHAR16 d[96];
            SPrint(d, sizeof(d), L"read: chunk %d - %d MB in %d ms (%d MB/s)",
                   chunk, (int)(n / (1024 * 1024)), (int)cms,
                   (int)((n / 1024) * 1000 / cms / 1024));
            efi_log_deferred(d);
            big_read_progress(total, size);
        }
        chunk++;
    }
    efi_fclose(file);

    if (big) {
        if (big_read_console()) ST->ConOut->OutputString(ST->ConOut, L"\r\n");
        UINT64 ms = (arch_now_us() - t0) / 1000;
        if (ms == 0) ms = 1;
        CHAR16 d[96];
        SPrint(d, sizeof(d), L"read: %d MB in %d ms (%d MB/s)",
               (int)(total / (1024 * 1024)), (int)ms,
               (int)((total / 1024) * 1000 / ms / 1024));
        efi_log(d);
    }

    if (total != (UINTN)size) {
        efi_log(L"WARN: short file read - skipping incomplete data");
        efi_free_pool(buf->data);
        efi_free_pool(buf);
        return NULL;
    }

    buf->size = total;
    return buf;
}

efi_file_buffer_t* efi_load_file_uuid(CHAR16 *path, CHAR16 *uuid) {
    return efi_read_open_file(efi_fopen_uuid(path, uuid));
}

efi_file_buffer_t* efi_load_file(CHAR16 *path) {
    return efi_load_file_uuid(path, NULL);
}

EFI_FILE_PROTOCOL* efi_open_volume_root(EFI_HANDLE volume) {
    return open_root_on_handle(volume);
}

efi_file_buffer_t* efi_load_file_keep_volume(CHAR16 *path, CHAR16 *uuid,
                                             EFI_HANDLE *volume_out,
                                             EFI_FILE_PROTOCOL **root_out,
                                             int *opened_out) {
    if (volume_out) *volume_out = NULL;
    if (root_out) *root_out = NULL;
    if (opened_out) *opened_out = 0;

    efi_file_t *file = efi_fopen_uuid(path, uuid);
    if (!file) return NULL;
    if (opened_out) *opened_out = 1;

    EFI_HANDLE volume = file->volume;
    EFI_FILE_PROTOCOL *root = file->root;
    file->root = NULL;

    efi_file_buffer_t *buf = efi_read_open_file(file);
    if (!buf) {
        if (root) root->Close(root);
        return NULL;
    }
    if (volume_out) *volume_out = volume;
    if (root_out) *root_out = root;
    else if (root) root->Close(root);
    return buf;
}

efi_file_buffer_t* efi_load_file_from_root(EFI_FILE_PROTOCOL *root, CHAR16 *path,
                                           int *opened_out) {
    if (opened_out) *opened_out = 0;
    if (!root || !path) return NULL;
    CHAR16 nbuf[NORM_PATH_MAX];
    path = collapse_backslashes(path, nbuf, NORM_PATH_MAX);

    efi_file_t *file = efi_allocate_pool(sizeof(efi_file_t));
    if (!file) return NULL;
    file->root = NULL;
    file->handle = NULL;
    file->volume = NULL;
    UINT64 t_open = arch_now_us();
    EFI_STATUS os = root->Open(root, &file->handle, path, EFI_FILE_MODE_READ, 0);
    efi_log_slow(L"Open (path resolve on the already-mounted volume)", t_open);
    if (EFI_ERROR(os) || !file->handle) {
        efi_free_pool(file);
        return NULL;
    }
    if (opened_out) *opened_out = 1;
    return efi_read_open_file(file);
}

efi_file_buffer_t* efi_load_file_on_handle(EFI_HANDLE volume, CHAR16 *path) {
    if (!volume) return NULL;
    CHAR16 nbuf[NORM_PATH_MAX];
    path = collapse_backslashes(path, nbuf, NORM_PATH_MAX);

    EFI_FILE_PROTOCOL *root = open_root_on_handle(volume);
    if (!root) return NULL;

    efi_file_t *file = efi_allocate_pool(sizeof(efi_file_t));
    if (!file) { root->Close(root); return NULL; }
    file->root = root;
    file->handle = NULL;
    file->volume = volume;
    if (EFI_ERROR(root->Open(root, &file->handle, path, EFI_FILE_MODE_READ, 0))) {
        root->Close(root);
        efi_free_pool(file);
        return NULL;
    }
    return efi_read_open_file(file);
}

int efi_file_set_size(EFI_FILE_PROTOCOL *fh, UINT64 size) {
    if (!fh) return 0;
    UINTN info_size = SIZE_OF_EFI_FILE_INFO + sizeof(CHAR16);
    EFI_FILE_INFO *info = efi_allocate_pool(info_size);
    if (!info) return 0;
    ZeroMem(info, info_size);
    info->Size = info_size;
    info->FileSize = size;
    info->FileName[0] = 0;
    EFI_STATUS s = fh->SetInfo(fh, &gEfiFileInfoGuid, info_size, info);
    efi_free_pool(info);
    return !EFI_ERROR(s);
}

int efi_write_file(EFI_FILE_PROTOCOL *root, CHAR16 *path,
                   const void *data, UINTN size) {
    if (!root || !path || (!data && size)) return 0;
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS s = root->Open(root, &f, path,
                              EFI_FILE_MODE_CREATE | EFI_FILE_MODE_READ |
                                  EFI_FILE_MODE_WRITE, 0);
    if (EFI_ERROR(s) || !f) return 0;

    int ok = 0;
    if (efi_file_set_size(f, 0)) {
        UINTN written = size;
        s = f->Write(f, &written, (void *)data);
        if (!EFI_ERROR(s) && written == size && !EFI_ERROR(f->Flush(f)))
            ok = 1;
    }
    f->Close(f);
    return ok;
}

int efi_rename_file_root(EFI_FILE_PROTOCOL *root, CHAR16 *oldp, CHAR16 *newp) {
    if (!root || !oldp || !newp) return 0;
    if (efi_strcmp(oldp, newp) == 0) return 1;
    /* A counter update must not truncate a different deployment or leave a
     * half-written second entry. Only use the filesystem's own rename. */
    EFI_FILE_PROTOCOL *fh = NULL;
    EFI_STATUS s = root->Open(root, &fh, newp, EFI_FILE_MODE_READ, 0);
    if (s != EFI_NOT_FOUND) {
        if (!EFI_ERROR(s) && fh) fh->Close(fh);
        return 0;
    }
    fh = NULL;
    s = root->Open(root, &fh, oldp, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
    if (EFI_ERROR(s) || !fh) return 0;
    int ok = 0;
    UINTN name_bytes = (efi_strlen16(newp) + 1) * sizeof(CHAR16);
    UINTN size = SIZE_OF_EFI_FILE_INFO + name_bytes;
    UINTN capacity = SIZE_OF_EFI_FILE_INFO + (efi_strlen16(oldp) + 1) * sizeof(CHAR16);
    if (capacity < size) capacity = size;
    EFI_FILE_INFO *info = efi_allocate_pool(capacity);
    if (info) {
        s = fh->GetInfo(fh, &gEfiFileInfoGuid, &capacity, info);
        if (s == EFI_SUCCESS && capacity >= SIZE_OF_EFI_FILE_INFO &&
            !(info->Attribute & EFI_FILE_DIRECTORY)) {
            info->Size = size;
            CopyMem(info->FileName, newp, name_bytes);
            ok = fh->SetInfo(fh, &gEfiFileInfoGuid, size, info) == EFI_SUCCESS;
            if (ok && EFI_ERROR(fh->Flush(fh))) {
                efi_log(L"WARN: renamed file but could not flush it");
            }
        }
        efi_free_pool(info);
    }
    fh->Close(fh);
    return ok;
}

int efi_rename_file_on_handle(EFI_HANDLE volume, CHAR16 *oldp, CHAR16 *newp) {
    EFI_FILE_PROTOCOL *root = efi_open_volume_root(volume);
    if (!root) return 0;
    int ok = efi_rename_file_root(root, oldp, newp);
    root->Close(root);
    return ok;
}

int efi_rename_file(CHAR16 *oldp, CHAR16 *newp) {
    UINTN n = 0;
    EFI_HANDLE *h = efi_locate_handle_buffer(&gEfiSimpleFileSystemProtocolGuid, &n);
    if (!h) return 0;
    int ok = 0;
    for (UINTN i = 0; i < n && !ok; i++)
        ok = efi_rename_file_on_handle(h[i], oldp, newp);
    efi_free_pool(h);
    return ok;
}
