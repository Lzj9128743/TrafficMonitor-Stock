#pragma once

#include <string>
#include <utility>
#include <vector>

namespace tmstock {

struct HttpResponse {
    bool ok = false;
    int status_code = 0;
    std::string body;
    std::string error;
};

class HttpClient {
public:
    static HttpResponse Get(
        const std::string& url,
        const std::vector<std::pair<std::string, std::string>>& headers = {},
        int timeout_ms = 5000);

    static std::string UrlEncode(const std::string& value);
};

} // namespace tmstock
