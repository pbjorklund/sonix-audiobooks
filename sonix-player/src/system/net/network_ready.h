#ifndef NETWORK_READY_H
#define NETWORK_READY_H

#include <stdbool.h>

#ifdef HOST_BUILD
#include <stdlib.h>
#include <unistd.h>
#else
#include "wifi.h"
#endif

// A local readiness check, never a DNS probe or an HTTP request.
static inline bool network_ready(void) {
#ifdef HOST_BUILD
	const char *offline = getenv("SONIX_TEST_OFFLINE_FLAG");
	return !offline || !*offline || access(offline, F_OK) != 0;
#else
	wifi_status_t status;
	if (!wifi_get_enabled()) return false;
	wifi_get_status(&status);
	return status.state == WIFI_STATE_CONNECTED && wifi_interface_address(NULL, 0);
#endif
}

#endif
