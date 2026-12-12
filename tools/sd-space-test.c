#include <assert.h>
#include <stdint.h>

#include "src/system/device/sysinfo.h"

int main(void) {
	sysinfo_storage_t card = {.total = 1000000, .free = 50000};
	assert(!sysinfo_sd_space_low(&card));
	card.present = true;
	assert(sysinfo_sd_space_low(&card));
	card.free++;
	assert(!sysinfo_sd_space_low(&card));
	card.free = 0;
	assert(sysinfo_sd_space_low(&card));
	card.total = 0;
	assert(!sysinfo_sd_space_low(&card));
	card.total = UINT64_MAX;
	card.free = UINT64_MAX / 20;
	assert(sysinfo_sd_space_low(&card));
	card.free++;
	assert(!sysinfo_sd_space_low(&card));
	return 0;
}
