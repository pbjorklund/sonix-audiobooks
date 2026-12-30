#include "storage_size.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void storage_size_format(uint64_t bytes, char *out, size_t cap) {
	static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
	uint64_t divisor = 1;
	unsigned unit = 0;
	while (unit < sizeof(units) / sizeof(*units) - 1 && bytes / divisor >= 1024) {
		divisor *= 1024;
		unit++;
	}
	if (unit && bytes / divisor < 100) {
		uint64_t tenths = bytes / divisor * 10 + (bytes % divisor * 10 + divisor / 2) / divisor;
		snprintf(out, cap, "%" PRIu64 ".%" PRIu64 " %s", tenths / 10, tenths % 10, units[unit]);
	} else snprintf(out, cap, "%" PRIu64 " %s", bytes / divisor, units[unit]);
}

static bool size_at(int parent, const char *name, uint64_t *total, int depth, bool (*cancel)(void *), void *user) {
	if (depth > 32 || (cancel && cancel(user))) return false;
	int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (fd < 0) return false;
	DIR *dir = fdopendir(fd);
	if (!dir) { close(fd); return false; }
	bool ok = true;
	while (ok) {
		if (cancel && cancel(user)) { ok = false; break; }
		errno = 0;
		struct dirent *entry = readdir(dir);
		if (!entry) { ok = errno == 0; break; }
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
		struct stat st;
		if (fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) ok = errno == ENOENT;
		else if (S_ISDIR(st.st_mode)) ok = size_at(fd, entry->d_name, total, depth + 1, cancel, user);
		else if (S_ISREG(st.st_mode) && st.st_size > 0) *total += (uint64_t)st.st_size;
	}
	closedir(dir);
	return ok;
}

bool storage_folder_size(const char *path, uint64_t *out, bool (*cancel)(void *), void *user) {
	uint64_t bytes = 0;
	if (!path || !out || !size_at(AT_FDCWD, path, &bytes, 0, cancel, user)) return false;
	*out = bytes;
	return true;
}
