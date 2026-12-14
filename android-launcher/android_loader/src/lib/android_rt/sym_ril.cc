/*
 * \brief  Samsung SIT RIL client (libsitril-client.so) without a RIL
 * \date   2026-12-14
 *
 * The real client talks to the vendor RIL over HIDL, which the runtime does
 * not offer. Its users (gpsd's modem aiding via libsitril-gps) get a handle
 * that accepts registrations and fails every request, as a RIL without a
 * modem would: gpsd then runs without control-plane aiding.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <android_rt/runtime.h>

using namespace Android_rt;

namespace {

	enum { RILC_STATUS_SUCCESS = 0, RILC_STATUS_FAIL = -1 };

	char ril_handle;
}


extern "C" {

	void *art_RILC_OpenV2(char const *)               { return &ril_handle; }
	void *art_RILC_Open()                             { return &ril_handle; }
	int   art_RILC_Close(void *)                      { return RILC_STATUS_SUCCESS; }
	int   art_RILC_Reconnect(void *)                  { return RILC_STATUS_SUCCESS; }
	int   art_RILC_RegisterUnsolicitedHandler(void *, void *) { return RILC_STATUS_SUCCESS; }
	int   art_RILC_SetIndicationFilter(void *, int, void *)   { return RILC_STATUS_SUCCESS; }
	int   art_RILC_Send(void *, int, void *, unsigned, void *, unsigned)
	{
		return RILC_STATUS_FAIL;
	}
}


static Export const exports[] = {
	{ "RILC_OpenV2",                     (void *)art_RILC_OpenV2 },
	{ "RILC_Open",                       (void *)art_RILC_Open },
	{ "RILC_Close",                      (void *)art_RILC_Close },
	{ "RILC_Reconnect",                  (void *)art_RILC_Reconnect },
	{ "RILC_RegisterUnsolicitedHandler", (void *)art_RILC_RegisterUnsolicitedHandler },
	{ "RILC_SetIndicationFilter",        (void *)art_RILC_SetIndicationFilter },
	{ "RILC_Send",                       (void *)art_RILC_Send },
};

Export_group Android_rt::ril_exports() { return { exports, sizeof(exports) / sizeof(exports[0]) }; }
