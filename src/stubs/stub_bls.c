/* stub_bls.c - stub when the BLS feature is compiled out */

#include "config_internal.h"

void bls_filename_id(CHAR16 *path, CHAR16 out[MAX_PATH]) {
    (void)path;
    out[0] = 0;
}

int bls_detect(config_t *config, int quick) {
    (void)config; (void)quick;
    return 0;
}

void bls_restore_deployment(config_t *config, UINTN loader_pick) {
    (void)config; (void)loader_pick;
}

void bls_remember_deployment(boot_entry_t *entry, visor_state_storage_t storage) {
    (void)entry; (void)storage;
}
