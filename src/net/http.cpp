// UHD Player - Small HTTPS client (libcurl) for the subtitle services.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "net/http.hpp"
#include <cstdio>
#include <curl/curl.h>
#include <mutex>

namespace net
{
namespace
{
struct Sink
{
    std::string *text = nullptr;
    FILE *file = nullptr;
    size_t limit = 0, written = 0;
};

size_t receive(char *data, size_t size, size_t count, void *opaque)
{
    auto &sink = *static_cast<Sink *>(opaque);
    const size_t bytes = size * count;
    if (sink.written + bytes > sink.limit)
        return 0;
    sink.written += bytes;
    if (sink.text)
        sink.text->append(data, bytes);
    if (sink.file && std::fwrite(data, 1, bytes, sink.file) != bytes)
        return 0;
    return bytes;
}

void ensure_init()
{
    static std::once_flag once;
    std::call_once(once, [] {
        platform_init();
        curl_global_init(CURL_GLOBAL_DEFAULT);
    });
}

long perform(const std::string &method, const std::string &url, const Headers &headers,
             const std::string &body, Sink &sink, std::string &error)
{
    if (url.rfind("https://", 0) != 0)
    {
        error = "Only HTTPS addresses are used";
        return 0;
    }
    ensure_init();
    CURL *curl = curl_easy_init();
    if (!curl)
    {
        error = "Network unavailable";
        return 0;
    }
    platform_setup(curl);
    curl_slist *list = nullptr;
    for (const auto &[name, value] : headers)
        list = curl_slist_append(list, (name + ": " + value).c_str());
    char message[CURL_ERROR_SIZE]{};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "UHDPlayer v1.0");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 30000L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, message);
    if (method == "POST")
    {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, long(body.size()));
    }
    else if (method != "GET")
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    const CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (result != CURLE_OK)
        error = message[0] ? message : curl_easy_strerror(result);
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    return result == CURLE_OK ? status : 0;
}
} // namespace

Response request(const std::string &method, const std::string &url, const Headers &headers,
                 const std::string &body, size_t limit)
{
    Response response;
    Sink sink;
    sink.text = &response.body;
    sink.limit = limit;
    response.status = perform(method, url, headers, body, sink, response.error);
    return response;
}

bool download(const std::string &url, const std::string &path, const Headers &headers, std::string &error)
{
    FILE *file = std::fopen(path.c_str(), "wb");
    if (!file)
    {
        error = "Cannot write " + path;
        return false;
    }
    Sink sink;
    sink.file = file;
    sink.limit = 32u << 20;
    const long status = perform("GET", url, headers, {}, sink, error);
    std::fclose(file);
    if (status < 200 || status >= 300)
    {
        if (error.empty())
            error = "The server answered " + std::to_string(status);
        std::remove(path.c_str());
        return false;
    }
    return true;
}

std::string escape(const std::string &value)
{
    std::string out;
    for (unsigned char c : value)
    {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += char(c);
        else
        {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            out += hex;
        }
    }
    return out;
}
} // namespace net
