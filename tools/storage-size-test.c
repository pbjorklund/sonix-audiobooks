#include "src/system/core/storage_size.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool cancel(void *unused) { (void)unused; return true; }

int main(void) {
	char text[24], root[] = "/tmp/sonix-storage-test.XXXXXX";
	assert(mkdtemp(root));
	int dir = open(root, O_RDONLY | O_DIRECTORY);
	assert(dir >= 0 && mkdirat(dir, "book", 0700) == 0);
	int file = openat(dir, "book/part", O_CREAT | O_WRONLY, 0600);
	uint64_t size = UINT64_C(3) << 30;
	assert(file >= 0 && ftruncate(file, (off_t)size) == 0 && close(file) == 0);
	file = openat(dir, "cover", O_CREAT | O_WRONLY, 0600);
	assert(file >= 0 && ftruncate(file, 512) == 0 && close(file) == 0);
	assert(symlinkat("book/part", dir, "link") == 0);
	uint64_t measured;
	assert(storage_folder_size(root, &measured, NULL, NULL) && measured == size + 512);
	assert(!storage_folder_size(root, &measured, cancel, NULL));
	storage_size_format(measured, text, sizeof(text));
	assert(!strcmp(text, "3.0 GiB"));
	storage_size_format(512, text, sizeof(text));
	assert(!strcmp(text, "512 B"));
	assert(unlinkat(dir, "book/part", 0) == 0 && unlinkat(dir, "book", AT_REMOVEDIR) == 0);
	assert(unlinkat(dir, "cover", 0) == 0 && unlinkat(dir, "link", 0) == 0 && close(dir) == 0 && rmdir(root) == 0);
	puts("Storage sizes: nested folders, 64-bit totals, symlink exclusion and cancellation passed.");
}
