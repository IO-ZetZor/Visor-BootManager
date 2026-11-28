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

static UINTN nvsh_str16_len(const CHAR16 *s) {
    if (!s) return 0;
    UINTN n = 0;
    while (s[n]) n++;
    return n;
}

int nvsh_boot_index(const CHAR16 *name, int len) {
    if (len != 8) return -1;
    if (name[0] != L'B' || name[1] != L'o' || name[2] != L'o' ||
        name[3] != L't') return -1;
    int v = 0;
    for (int i = 0; i < 4; i++) {
        CHAR16 c = name[4 + i];
        int d;
        if (c >= L'0' && c <= L'9') d = (int)(c - L'0');
        else if (c >= L'A' && c <= L'F') d = (int)(c - L'A') + 10;
        else if (c >= L'a' && c <= L'f') d = (int)(c - L'a') + 10;
        else return -1;
        v = (v << 4) | d;
    }
    return v;
}

int nvsh_paths_equal16(const CHAR16 *a, const CHAR16 *b) {
    if (!a || !b) return 0;
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

UINTN nvsh_load_option_size(const CHAR16 *desc, UINTN path_len) {
    UINTN len = nvsh_str16_len(desc);
    if (path_len > 0xFFFF || len > (~(UINTN)0 - 6 - path_len) / sizeof(CHAR16) - 1)
        return 0;
    return 6 + (len + 1) * sizeof(CHAR16) + path_len;
}

int nvsh_build_load_option(UINT8 *out, UINTN cap, UINT32 attributes,
                           const CHAR16 *desc, const UINT8 *path,
                           UINTN path_len, UINTN *out_size) {
    if (!desc || (path_len && !path)) return -1;
    UINTN total = nvsh_load_option_size(desc, path_len);
    if (!total) return -1;
    UINTN dlen = nvsh_str16_len(desc) + 1;
    if (out_size) *out_size = total;
    if (!out) return 0;
    if (cap < total) return -1;
    out[0] = (UINT8)(attributes);
    out[1] = (UINT8)(attributes >> 8);
    out[2] = (UINT8)(attributes >> 16);
    out[3] = (UINT8)(attributes >> 24);
    out[4] = (UINT8)(path_len);
    out[5] = (UINT8)(path_len >> 8);
    NVSH_COPY(out + 6, desc, dlen * sizeof(CHAR16));
    if (path_len) NVSH_COPY(out + 6 + dlen * sizeof(CHAR16), path, path_len);
    return 0;
}

int nvsh_parse_load_option(const UINT8 *buf, UINTN size, UINT32 *attributes,
                           UINT16 *path_len, const CHAR16 **desc,
                           const UINT8 **path) {
    if (!buf || size < 6 || ((UINTN)buf & (sizeof(CHAR16) - 1))) return -1;
    UINT32 attr = (UINT32)buf[0] | ((UINT32)buf[1] << 8) |
                  ((UINT32)buf[2] << 16) | ((UINT32)buf[3] << 24);
    UINTN plen = (UINTN)buf[4] | ((UINTN)buf[5] << 8);
    const CHAR16 *d = (const CHAR16 *)(buf + 6);
    UINTN dmax = (size - 6) / sizeof(CHAR16);
    UINTN dl = 0;
    while (dl < dmax && d[dl]) dl++;
    if (dl >= dmax) return -1;
    if (6 + (dl + 1) * sizeof(CHAR16) + plen > size) return -1;
    if (attributes) *attributes = attr;
    if (path_len) *path_len = (UINT16)plen;
    if (desc) *desc = d;
    if (path) *path = buf + 6 + (dl + 1) * sizeof(CHAR16);
    return 0;
}

int nvsh_parse_bootorder(const UINT8 *buf, UINTN size, UINT16 *list,
                         UINTN cap, UINTN *count) {
    if (!buf || size % 2) return -1;
    UINTN n = size / 2;
    if (count) *count = n;
    if (!list || n > cap) return (n > cap) ? -2 : 0;
    for (UINTN i = 0; i < n; i++)
        list[i] = (UINT16)(buf[2 * i] | (buf[2 * i + 1] << 8));
    return 0;
}

int nvsh_replan_order(UINT16 *list, UINTN n, UINT16 ours, int mode,
                      int normal_boot, UINTN *new_n) {
    if (new_n) *new_n = n;
    if (mode == NVSH_ORDER_OFF) return 0;
    if (mode != NVSH_ORDER_ENSURE && mode != NVSH_ORDER_FIRST) return -1;

    UINTN pos = n;
    for (UINTN i = 0; i < n; i++) {
        if (list[i] == ours) { pos = i; break; }
    }

    if (pos < n) {
        if (mode == NVSH_ORDER_FIRST && normal_boot && pos != 0) {
            UINT16 keep = ours;
            for (UINTN i = pos; i > 0; i--) list[i] = list[i - 1];
            list[0] = keep;
            return 1;
        }
        return 0;
    }

    if (new_n) *new_n = n + 1;
    list[n] = ours;
    if (mode == NVSH_ORDER_FIRST && normal_boot) {
        for (UINTN i = n; i > 0; i--) list[i] = list[i - 1];
        list[0] = ours;
    }
    return 1;
}

/* Borrowed CHAR16 views must be aligned and terminated within their node. */
int nvsh_walk_filepath(const UINT8 *dp, UINTN dp_len, const CHAR16 **path) {
    if (!dp || !path) return 0;
    *path = NULL;
    UINTN off = 0;
    while (off <= dp_len && dp_len - off >= 4) {
        UINTN node_len = (UINTN)dp[off + 2] | ((UINTN)dp[off + 3] << 8);
        if (node_len < 4 || node_len > dp_len - off) return 0;
        if (dp[off] == NVSH_DP_TYPE_MEDIA && dp[off + 1] == NVSH_DP_SUBTYPE_FILEPATH) {
            const UINT8 *text = dp + off + 4;
            UINTN bytes = node_len - 4;
            if (bytes < sizeof(CHAR16) || bytes % sizeof(CHAR16) ||
                ((UINTN)text & (sizeof(CHAR16) - 1))) return 0;
            for (UINTN i = 0; i < bytes; i += sizeof(CHAR16)) {
                if (!text[i] && !text[i + 1]) {
                    *path = (const CHAR16 *)text;
                    return 1;
                }
            }
            return 0;
        }
        if (dp[off] == NVSH_DP_TYPE_END) return 0;
        off += node_len;
    }
    return 0;
}

int nvsh_encode_bootorder(const UINT16 *list, UINTN n, UINT8 *out,
                          UINTN cap, UINTN *size) {
    if (n > ~(UINTN)0 / 2 || (n && (!list || !out)) || cap < n * 2)
        return -1;
    for (UINTN i = 0; i < n; i++) {
        UINT16 value = list[i]; /* list and out may be the same allocation */
        out[2 * i] = (UINT8)value;
        out[2 * i + 1] = (UINT8)(value >> 8);
    }
    if (size) *size = n * 2;
    return 0;
}

/* The device prefix ends before FILEPATH. Short-form HD paths intentionally
 * omit the hardware prefix; full paths on different controllers do not match. */
static int volume_prefix(const UINT8 *dp, UINTN len, UINTN *prefix,
                          UINTN *hd) {
    UINTN off = 0;
    *hd = ~(UINTN)0;
    while (off <= len && len - off >= 4) {
        UINTN n = (UINTN)dp[off + 2] | ((UINTN)dp[off + 3] << 8);
        if (n < 4 || n > len - off) return 0;
        if (dp[off] == NVSH_DP_TYPE_MEDIA && dp[off + 1] == NVSH_DP_SUBTYPE_FILEPATH) {
            *prefix = off;
            return off != 0;
        }
        if (dp[off] == NVSH_DP_TYPE_END) return 0;
        if (dp[off] == NVSH_DP_TYPE_MEDIA && dp[off + 1] == 1 && n == 42)
            *hd = off;
        off += n;
    }
    return 0;
}

int nvsh_device_paths_same_volume(const UINT8 *a, UINTN alen,
                                  const UINT8 *b, UINTN blen) {
    UINTN ap, bp, ah, bh;
    if (!a || !b || !volume_prefix(a, alen, &ap, &ah) ||
        !volume_prefix(b, blen, &bp, &bh)) return 0;
    if (ap == bp) {
        UINTN i = 0;
        while (i < ap && a[i] == b[i]) i++;
        if (i == ap) return 1;
    }
    /* Only a genuinely abbreviated partition path may omit hardware. */
    if (ah == ~(UINTN)0 || bh == ~(UINTN)0 || (ah && bh)) return 0;
    if (ap - ah != bp - bh) return 0;
    /* Do not resolve an unsigned HD node to an arbitrary similar partition. */
    if (!a[ah + 41] || !b[bh + 41]) return 0;
    for (UINTN i = 0; i < ap - ah; i++)
        if (a[ah + i] != b[bh + i]) return 0;
    return 1;
}
