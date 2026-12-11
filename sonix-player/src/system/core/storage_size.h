#ifndef SONIX_STORAGE_SIZE_H
#define SONIX_STORAGE_SIZE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void storage_size_format(uint64_t bytes, char *out, size_t cap);
// Logical file bytes. Never follows symlinks inside the directory tree.
bool storage_folder_size(const char *path, uint64_t *out, bool (*cancel)(void *), void *user);
#endif
