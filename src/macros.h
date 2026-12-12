#ifndef OC_MACROS_H
#define OC_MACROS_H
#include "json.h"
#include <stddef.h>

/* All functions return NULL / -1 and fill err (Python ValueError text) on failure. */
Json *macros_scan_existing(const char *config_dir, char *err, size_t errsz);
Json *macros_read_custom(const char *config_dir, char *err, size_t errsz);
Json *macros_save_custom(const char *config_dir, const Json *macros, char *err, size_t errsz);
int macros_delete_custom(const char *config_dir, const char *name, char *err, size_t errsz);

#endif
