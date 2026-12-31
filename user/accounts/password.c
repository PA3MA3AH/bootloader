#include "password.h"
#include "../vendor/monocypher/monocypher.h"
#include <stdlib.h>
#include <string.h>

/* CFOS shadow encoding uses lowercase hex, not the PHC base64 format.
 * The fixed parameters bound the work even for a malformed shadow file. */
static const char prefix[] = "argon2id-v19-m19456-t2-p1$";
static const char hex[] = "0123456789abcdef";

void forget(void *buf, unsigned size) { crypto_wipe(buf,size); }

static int salt_bytes(uint8_t salt[16]) {
    uint32_t a,b,c,d;
    __asm__ volatile ("cpuid" : "=a"(a),"=b"(b),"=c"(c),"=d"(d) : "a"(1));
    if (!(c & (1U<<30))) return 0;
    for (unsigned i = 0; i < 16; i += 8) {
        unsigned char ok;
        uint64_t value;
        for (unsigned tries = 0; tries < 10; ++tries) {
            __asm__ volatile ("rdrand %0; setc %1" : "=r"(value),"=qm"(ok) :: "cc");
            if (ok) break;
        }
        if (!ok) return 0;
        memcpy(salt+i,&value,8);
    }
    return 1;
}

static int derive(const char *password, const uint8_t salt[16], uint8_t out[32]) {
    size_t len = strlen(password);
    if (!len || len > PASS_MAX) return 0;
    crypto_argon2_config cfg = {CRYPTO_ARGON2_ID,19456,2,1};
    crypto_argon2_inputs in = {(const uint8_t *)password,salt,len,16};
    void *work = malloc(1024U*cfg.nb_blocks);
    if (!work) return 0;
    crypto_argon2(out,32,work,cfg,in,crypto_argon2_no_extras);
    free(work);
    return 1;
}

int hash_password(const char *password, char hash[HASH_SIZE]) {
    uint8_t data[48];
    if (!salt_bytes(data) || !derive(password,data,data+16)) return 0;
    strcpy(hash,prefix);
    char *p = hash+sizeof(prefix)-1;
    for (unsigned i = 0; i < sizeof(data); ++i) {
        if (i == 16) *p++ = '$';
        *p++ = hex[data[i]>>4];
        *p++ = hex[data[i]&15];
    }
    *p = 0;
    forget(data,sizeof(data));
    return 1;
}

int verify_password(const char *password, const char *hash) {
    uint8_t data[48], actual[32];
    if (strlen(hash) != sizeof(prefix)-1+97 || strncmp(hash,prefix,sizeof(prefix)-1)) return 0;
    const char *p = hash+sizeof(prefix)-1;
    for (unsigned i = 0; i < sizeof(data); ++i) {
        if (i == 16 && *p++ != '$') return 0;
        const char *a = strchr(hex,*p++), *b = strchr(hex,*p++);
        if (!a || !b) return 0;
        data[i] = (a-hex)*16+(b-hex);
    }
    int ok = derive(password,data,actual) && !crypto_verify32(actual,data+16);
    forget(actual,sizeof(actual));
    forget(data,sizeof(data));
    return ok;
}
