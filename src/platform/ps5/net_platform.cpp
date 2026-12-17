// UHD Player - PS5 network start-up and TLS trust for libcurl.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "net/http.hpp"
#include "platform/ps5/console_curl.h"

extern "C" int sceNetInit(void);

namespace net
{
void platform_init()
{
    sceNetInit();
}

void platform_setup(void *curl)
{
    console_curl_setup(static_cast<CURL *>(curl));
}
} // namespace net
