/* Visor preferences stored on the boot volume or in private EFI variables. */
#include "visor_state.h"
#include "config.h"
#include "efi_helpers_internal.h"

#define STATE_MAGIC 0x53534956U
#define STATE_VERSION 1U
#define STATE_RECORD_SIZE 2048U
#define STATE_TEXT_CAP 384U
#define STATE_HAS_THEME 1U

/* Both supported targets use little-endian integers and UTF-16. The two
 * independent records in state.dat alternate so a partial write leaves
 * the previously committed record available on the next boot. */
typedef struct {
    UINT32 magic, version, generation, checksum, flags, theme;
    CHAR16 last_entry[STATE_TEXT_CAP];
    CHAR16 last_deployment[STATE_TEXT_CAP];
    UINT8 reserved[STATE_RECORD_SIZE - 6 * sizeof(UINT32)
                   - 2 * STATE_TEXT_CAP * sizeof(CHAR16)];
} state_record_t;

_Static_assert(sizeof(state_record_t) == STATE_RECORD_SIZE, "Unexpected state record size");

static CHAR16 state_path[] = CONFIG_DIR L"\\state.dat";
static state_record_t current;
static int active_slot = -1;
static int loaded;
static EFI_STATUS load_status;

static EFI_STATUS state_checksum(state_record_t *record, UINT32 *out) {
    UINT32 saved = record->checksum;
    record->checksum = 0;
    EFI_STATUS status = BS->CalculateCrc32(record, sizeof(*record), out);
    record->checksum = saved;
    return status;
}

static EFI_STATUS state_validate(state_record_t *record) {
    if (record->magic != STATE_MAGIC) return EFI_COMPROMISED_DATA;
    UINT32 checksum;
    EFI_STATUS status = state_checksum(record, &checksum);
    if (EFI_ERROR(status)) return status;
    if (checksum != record->checksum) return EFI_COMPROMISED_DATA;
    if (record->version != STATE_VERSION) return EFI_INCOMPATIBLE_VERSION;
    if (record->last_entry[STATE_TEXT_CAP - 1] ||
        record->last_deployment[STATE_TEXT_CAP - 1])
        return EFI_COMPROMISED_DATA;
    return EFI_SUCCESS;
}

static void state_load(void) {
    if (loaded) return;
    loaded = 1;

    EFI_FILE_PROTOCOL *root = efi_boot_volume_root();
    if (!root) {
        load_status = EFI_NOT_FOUND;
        return;
    }
    EFI_FILE_PROTOCOL *file = NULL;
    EFI_STATUS status = root->Open(root, &file, state_path, EFI_FILE_MODE_READ, 0);
    if (status == EFI_NOT_FOUND) goto done;
    if (EFI_ERROR(status) || !file) {
        load_status = EFI_ERROR(status) ? status : EFI_DEVICE_ERROR;
        goto done;
    }
    for (int slot = 0; slot < 2; slot++) {
        state_record_t record;
        UINTN size = sizeof(record);
        status = file->Read(file, &size, &record);
        if (EFI_ERROR(status)) {
            load_status = status;
            break;
        }
        if (size != sizeof(record)) break;
        status = state_validate(&record);
        if (status == EFI_COMPROMISED_DATA) continue;
        if (EFI_ERROR(status)) {
            load_status = status;
            continue;
        }
        /* A valid pair normally differs by exactly one, including wrap. */
        UINT32 delta = record.generation - current.generation;
        if (active_slot < 0 || (delta != 0 && delta < 0x80000000U)) {
            CopyMem(&current, &record, sizeof(current));
            active_slot = slot;
        }
    }
done:
    if (file) file->Close(file);
    root->Close(root);
}

static EFI_STATUS state_commit(state_record_t *record) {
    if (EFI_ERROR(load_status)) return load_status;
    record->magic = STATE_MAGIC;
    record->version = STATE_VERSION;
    record->generation = active_slot < 0 ? 1 : current.generation + 1;
    UINT32 checksum;
    EFI_STATUS status = state_checksum(record, &checksum);
    if (EFI_ERROR(status)) return status;
    record->checksum = checksum;

    EFI_FILE_PROTOCOL *root = efi_boot_volume_root();
    if (!root) return EFI_NOT_FOUND;
    EFI_FILE_PROTOCOL *file = NULL;
    status = root->Open(root, &file, state_path,
                        EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
    if (!EFI_ERROR(status) && !file) status = EFI_DEVICE_ERROR;
    int slot = active_slot == 0 ? 1 : 0;
    UINTN size = sizeof(*record);
    if (!EFI_ERROR(status))
        status = file->SetPosition(file, (UINT64)slot * sizeof(*record));
    if (!EFI_ERROR(status)) {
        status = file->Write(file, &size, record);
        if (!EFI_ERROR(status) && size != sizeof(*record)) status = EFI_DEVICE_ERROR;
    }
    if (!EFI_ERROR(status)) status = file->Flush(file);
    if (file) {
        EFI_STATUS closed = file->Close(file);
        if (!EFI_ERROR(status)) status = closed;
    }
    root->Close(root);
    if (!EFI_ERROR(status)) {
        CopyMem(&current, record, sizeof(current));
        active_slot = slot;
    }
    return status;
}

static CHAR16 *string_field(state_record_t *record, visor_state_key_t key) {
    return key == VISOR_STATE_LAST_ENTRY ? record->last_entry : record->last_deployment;
}

static CHAR16 *string_var(visor_state_key_t key) {
    return key == VISOR_STATE_LAST_ENTRY ? L"VisorLastEntry" : L"VisorLastDeployment";
}

CHAR16 *visor_state_get_string(visor_state_storage_t storage, visor_state_key_t key) {
    if (storage == VISOR_STATE_NVRAM) return efi_get_var_str(string_var(key));
    state_load();
    CHAR16 *value = string_field(&current, key);
    return *value ? efi_strdup(value) : NULL;
}

EFI_STATUS visor_state_set_string(visor_state_storage_t storage, visor_state_key_t key,
                                  CHAR16 *value) {
    if (!value) return EFI_INVALID_PARAMETER;
    if (storage == VISOR_STATE_NVRAM) {
        CHAR16 *saved = efi_get_var_str(string_var(key));
        int same = saved && efi_strcmp(saved, value) == 0;
        efi_free_pool(saved);
        return same ? EFI_SUCCESS : efi_set_var_str(string_var(key), value);
    }

    state_load();
    if (efi_strcmp(string_field(&current, key), value) == 0) return EFI_SUCCESS;
    UINTN len = efi_strlen16(value);
    if (len >= STATE_TEXT_CAP) return EFI_BAD_BUFFER_SIZE;
    state_record_t record;
    CopyMem(&record, &current, sizeof(record));
    CHAR16 *dest = string_field(&record, key);
    ZeroMem(dest, STATE_TEXT_CAP * sizeof(*dest));
    CopyMem(dest, value, len * sizeof(*dest));
    return state_commit(&record);
}

UINT32 visor_state_get_theme(visor_state_storage_t storage) {
    if (storage == VISOR_STATE_NVRAM) {
        UINT32 index = 0;
        efi_get_var_u32(L"VisorThemeIndex", &index);
        return index;
    }
    state_load();
    return current.flags & STATE_HAS_THEME ? current.theme : 0;
}

EFI_STATUS visor_state_set_theme(visor_state_storage_t storage, UINT32 index) {
    if (storage == VISOR_STATE_NVRAM) {
        UINT32 saved;
        if (efi_get_var_u32(L"VisorThemeIndex", &saved) && saved == index)
            return EFI_SUCCESS;
        return efi_set_var_u32(L"VisorThemeIndex", index);
    }
    state_load();
    if ((current.flags & STATE_HAS_THEME) && current.theme == index) return EFI_SUCCESS;
    state_record_t record;
    CopyMem(&record, &current, sizeof(record));
    record.flags |= STATE_HAS_THEME;
    record.theme = index;
    return state_commit(&record);
}
