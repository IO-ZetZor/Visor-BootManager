/* efi_load_option.c - bounded EFI load-option and device-path helpers */
#include "efi_selfheal.h"
#ifdef NVSH_HOST
#include <string.h>
#define NVSH_COPY(d, s, n) memcpy((d), (s), (n))
#else
#include <efilib.h>
#define NVSH_COPY(d, s, n) CopyMem((d), (VOID *)(UINTN)(s), (n))
#endif

#define NVSH_DP_TYPE_MEDIA 0x04
#define NVSH_DP_SUBTYPE_FILEPATH 0x04
#define NVSH_DP_TYPE_END 0x7f

int nvsh_walk_filepath(const UINT8 *dp, UINTN dp_len, const CHAR16 **path) {
    if (!dp || !path || dp_len < 4) return 0;
    UINTN off = 0;
    while (off + 4 <= dp_len) {
        UINT8 type = dp[off];
        UINT16 node_len = (UINT16)(dp[off + 2] | (dp[off + 3] << 8));
        if (node_len < 4 || off + node_len > dp_len) return 0;
        if (type == NVSH_DP_TYPE_MEDIA && dp[off + 1] == NVSH_DP_SUBTYPE_FILEPATH) {
            *path = (const CHAR16 *)(dp + off + 4);
            return 1;
        }
        if (type == NVSH_DP_TYPE_END && node_len == 4) return 0;
        off += node_len;
    }
    return 0;
}
