#ifndef TT2_MEM_H
#define TT2_MEM_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

/* Dedicated large-mmap pool carved from the top of svcSetHeapSize (source/nx_init.c). */
uintptr_t tt2_large_pool_base(void);
size_t tt2_large_pool_size(void);
void tt2_large_pool_stats(size_t *total_out, size_t *used_out, size_t *largest_free_out);

/* Multi-archive (APK + OBB) block cache extensions (source/dcr_apkcache.c). */
int dcr_apkcache_match(const char *real);
int dcr_apkcache_open_slot(const char *real);
uint64_t dcr_apkcache_slot_size(int slot);
time_t dcr_apkcache_slot_mtime(int slot);
const char *dcr_apkcache_slot_path(int slot);
ssize_t dcr_apkcache_read_slot(int slot, uint64_t off, void *buf, size_t n);
size_t dcr_apkcache_purge(void);

/* Virtual cache FDs (0x5000..0x50FF) handled in source/bionic_io.c + source/bionic_stdio.c. */
int b_is_cache_fd(int fd);

/* Auto-detect the main *.obb file in <root>/obb/ regardless of filename (source/dcr_main.c). */
int tt2_find_main_obb(char *out, size_t cap);

#endif
