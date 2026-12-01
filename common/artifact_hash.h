#ifndef OSN_ARTIFACT_HASH_H
#define OSN_ARTIFACT_HASH_H

#include "types.h"
#include "sha256.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline bool artifact_hash_valid(const char hash[HASH_HEX_LEN])
{
    for (size_t i = 0; i < 64; ++i) {
        char c = hash[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return hash[64] == '\0';
}

static inline int artifact_hash(
    const void *data,
    size_t size,
    char hex[HASH_HEX_LEN]
) {
    sha256_ctx_t ctx;
    uint8_t digest[32];

    sha256_init(&ctx);
    sha256_update(&ctx, data, size);
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);
    return 0;
}

#endif