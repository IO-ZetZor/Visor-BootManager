#ifndef VISOR_STATE_H
#define VISOR_STATE_H

#include <efi.h>

typedef enum {
    VISOR_STATE_NVRAM,
    VISOR_STATE_FILE,
} visor_state_storage_t;

typedef enum {
    VISOR_STATE_LAST_ENTRY,
    VISOR_STATE_LAST_DEPLOYMENT,
} visor_state_key_t;

CHAR16 *visor_state_get_string(visor_state_storage_t storage, visor_state_key_t key);
EFI_STATUS visor_state_set_string(visor_state_storage_t storage, visor_state_key_t key,
                                  CHAR16 *value);
UINT32 visor_state_get_theme(visor_state_storage_t storage);
EFI_STATUS visor_state_set_theme(visor_state_storage_t storage, UINT32 index);

#endif
