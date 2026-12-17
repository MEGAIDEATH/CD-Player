// UHD Player - Small HTTPS client (libcurl) for the subtitle services.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace net
{
struct Response
{
    long status = 0; // 0: no response
    std::string body;
    std::string error;
};

using Headers = std::vector<std::pair<std::string, std::string>>;

// HTTPS only, certificate verified, redirects followed, body capped at `limit`.
Response request(const std::string &method, const std::string &url, const Headers &headers = {},
                 const std::string &body = {}, size_t limit = 8u << 20);
// Downloads to a file; returns false with `error` set on failure.
bool download(const std::string &url, const std::string &path, const Headers &headers, std::string &error);
std::string escape(const std::string &value);

// Per platform: one-time network start-up and TLS trust settings.
void platform_init();
void platform_setup(void *curl_handle);
} // namespace net
