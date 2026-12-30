#pragma once

#include <stdlib.h>
#include <string.h>
#include <strings.h>

static inline int linked_disc_folder(const char *name) {
	if (strlen(name) > 12) return 0;
	const char *number;
	if (!strncasecmp(name, "CD", 2)) number = name + 2;
	else if (!strncasecmp(name, "Disc", 4)) number = name + 4;
	else return 0;
	while (*number == ' ' || *number == '-') number++;
	if (*number < '0' || *number > '9') return 0;
	char *end;
	long disc = strtol(number, &end, 10);
	return !*end && disc >= 1 && disc <= 99 ? (int)disc : 0;
}
