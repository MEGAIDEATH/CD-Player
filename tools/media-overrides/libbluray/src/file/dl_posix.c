/*
 * UHD Player - static replacement for libbluray's dlopen() loader.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * The PS5 app links libaacs and libbdplus statically. libbluray still asks for
 * them by name, so this file returns a fixed handle per library and resolves
 * symbols from a table. Anything else (the Java VM for BD-J) is reported as
 * missing, which makes libbluray mark BD-J titles as unsupported.
 */

#if HAVE_CONFIG_H
#include "config.h"
#endif

#include "dl.h"
#include "util/logging.h"

#include <string.h>

#define DECL(name) extern void name(void);
#define AACS_SYMBOLS(X) \
    X(aacs_close) X(aacs_decrypt_bus) X(aacs_decrypt_unit) X(aacs_get_bdj_root_cert_hash) \
    X(aacs_get_bus_encryption) X(aacs_get_content_cert_id) X(aacs_get_device_binding_id) \
    X(aacs_get_device_nonce) X(aacs_get_disc_id) X(aacs_get_mk) X(aacs_get_mkb_version) \
    X(aacs_get_pmsn) X(aacs_get_vid) X(aacs_init) X(aacs_open) X(aacs_open2) \
    X(aacs_open_device) X(aacs_select_title) X(aacs_set_fopen)
#define BDPLUS_SYMBOLS(X) \
    X(bdplus_event) X(bdplus_fixup) X(bdplus_get_code_date) X(bdplus_get_code_gen) \
    X(bdplus_init) X(bdplus_is_cached) X(bdplus_m2ts) X(bdplus_m2ts_close) X(bdplus_seek) \
    X(bdplus_set_fopen) X(bdplus_free) \
    X(bdplus_mmap) X(bdplus_psr) X(bdplus_set_mk) X(bdplus_start)

AACS_SYMBOLS(DECL)
BDPLUS_SYMBOLS(DECL)

typedef struct {
    const char *name;
    void (*fn)(void);
} SYMBOL;

#define ENTRY(name) {#name, name},
static const SYMBOL aacs_table[] = {AACS_SYMBOLS(ENTRY){NULL, NULL}};
static const SYMBOL bdplus_table[] = {BDPLUS_SYMBOLS(ENTRY){NULL, NULL}};

void *dl_dlopen(const char *path, const char *version)
{
    (void)version;
    if (path && strstr(path, "libaacs"))
        return (void *)aacs_table;
    if (path && strstr(path, "libbdplus"))
        return (void *)bdplus_table;
    BD_DEBUG(DBG_FILE, "static build: %s is not available\n", path ? path : "(null)");
    return NULL;
}

void *dl_dlsym(void *handle, const char *symbol)
{
    const SYMBOL *table = handle;
    for (; table && table->name; table++) {
        if (!strcmp(table->name, symbol))
            return (void *)table->fn;
    }
    return NULL;
}

int dl_dlclose(void *handle)
{
    (void)handle;
    return 0;
}

const char *dl_get_path(void)
{
    return NULL;
}
