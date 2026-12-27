#include "secure_rand.h"

#ifdef _WIN32
# include <windows.h>
# include <bcrypt.h>
#else
# include <stdio.h>
#endif

#include "util/log.h"

bool
sc_secure_rand(void *buf, size_t len) {
#ifdef _WIN32
    // A negative NTSTATUS is an error
    bool ok = BCryptGenRandom(NULL, buf, len,
                              BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
#else
    bool ok = false;
    FILE *file = fopen("/dev/urandom", "rb");
    if (file) {
        ok = fread(buf, 1, len, file) == len;
        fclose(file);
    }
#endif
    if (!ok) {
        LOGE("Could not generate secure random data");
    }
    return ok;
}
