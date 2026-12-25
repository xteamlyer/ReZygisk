#ifndef ZYGISK_H
#define ZYGISK_H

#include <stddef.h>

extern void *start_addr;
extern size_t block_size;

extern dev_t self_dev;
extern ino_t self_ino;

void hook_functions(void);
void cleanup_hooks_on_failure(void);

#endif /* ZYGISK_H */
