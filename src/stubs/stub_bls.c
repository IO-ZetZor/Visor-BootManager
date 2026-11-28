/* stub_bls.c - stub when the BLS feature is compiled out */

#include "config_internal.h"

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
