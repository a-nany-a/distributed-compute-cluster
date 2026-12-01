#ifndef OSN_ARTIFACT_HASH_H
#define OSN_ARTIFACT_HASH_H

#include "types.h"
#include <openssl/evp.h>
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

static inline int artifact_hash(const void *data, size_t size, char hex[HASH_HEX_LEN])
{
    static const char digits[] = "0123456789abcdef";
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int count = 0;

    if (EVP_Digest(data, size, digest, &count, EVP_sha256(), NULL) != 1 ||
        count != 32)
        return -1;

    for (unsigned int i = 0; i < count; ++i) {
        hex[2 * i] = digits[digest[i] >> 4];
        hex[2 * i + 1] = digits[digest[i] & 15];
    }
    hex[64] = '\0';
    return 0;
}

#endif