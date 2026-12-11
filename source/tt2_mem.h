#ifndef TT2_MEM_H
#define TT2_MEM_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Dedicated large-mmap pool carved from the top of svcSetHeapSize (source/nx_init.c). */
uintptr_t tt2_large_pool_base(void);
size_t tt2_large_pool_size(void);
void tt2_large_pool_stats(size_t *total_out, size_t *used_out, size_t *largest_free_out);

/* Multi-archive (APK + OBB) block cache extensions (source/dcr_apkcache.c). */
int dcr_apkcache_match(const char *real);
ssize_t dcr_apkcache_read_slot(int slot, uint64_t off, void *buf, size_t n);
size_t dcr_apkcache_purge(void);

/* Auto-detect the main *.obb file in <root>/obb/ regardless of filename (source/dcr_main.c). */
int tt2_find_main_obb(char *out, size_t cap);

#endif
