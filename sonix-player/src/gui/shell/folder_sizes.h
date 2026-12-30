#ifndef SONIX_FOLDER_SIZES_H
#define SONIX_FOLDER_SIZES_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
	char path[640];
	uint64_t bytes;
	bool measured;
} folder_size_row_t;

typedef struct folder_sizes {
	unsigned serial;
	int count;
	void (*done)(const struct folder_sizes *job);
	folder_size_row_t rows[];
} folder_sizes_t;

folder_sizes_t *folder_sizes_create(int count, void (*done)(const folder_sizes_t *));
// Takes ownership; results are valid only during the GUI callback.
unsigned folder_sizes_submit(folder_sizes_t *job);
void folder_sizes_cancel(unsigned serial);
#endif
