#ifndef NETWORK_READY_H
#define NETWORK_READY_H

#include <stdbool.h>

#ifdef HOST_BUILD
#include <stdlib.h>
#include <unistd.h>
#else
#include "wifi.h"
#endif

// A powered radio can acquire an address after the last Wi-Fi notification.
// A disabled one can sleep until the next toggle. Hosts simulate a late link.
static inline bool network_enabled(void) {
#ifdef HOST_BUILD
	return true;
#else
	return wifi_get_enabled();
#endif
}

// A local readiness check, never a DNS probe or an HTTP request.
static inline bool network_ready(void) {
#ifdef HOST_BUILD
	const char *offline = getenv("SONIX_TEST_OFFLINE_FLAG");
	return !offline || !*offline || access(offline, F_OK) != 0;
#else
	wifi_status_t status;
	if (!network_enabled()) return false;
	wifi_get_status(&status);
	return status.state == WIFI_STATE_CONNECTED && wifi_interface_address(NULL, 0);
#endif
}

#endif
