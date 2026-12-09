#include "HttpClient.h"
#include "StockModels.h"

#include <cstdio>
#include <windows.h>
#include <winhttp.h>

namespace tmstock {

namespace {

class WinHttpHandle {
public:
    explicit WinHttpHandle(HINTERNET h = nullptr) : h_(h) {}
    ~WinHttpHandle() {
        if (h_) WinHttpCloseHandle(h_);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h_; }
    bool valid() const { return h_ != nullptr; }

private:
    HINTERNET h_;
};

} // namespace

std::string HttpClient::UrlEncode(const std::string& value) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0x0F]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

HttpResponse HttpClient::Get(
    const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers,
    int timeout_ms) {
    HttpResponse res;
    std::wstring wurl = Utf8ToWide(url);

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = _countof(path);

    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        res.error = "Invalid URL";
        return res;
    }

    WinHttpHandle session(WinHttpOpen(
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session.valid()) {
        res.error = "WinHttpOpen failed";
        return res;
    }

    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    WinHttpHandle connect(WinHttpConnect(session, uc.lpszHostName, uc.nPort, 0));
    if (!connect.valid()) {
        res.error = "WinHttpConnect failed";
        return res;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle request(WinHttpOpenRequest(
        connect, L"GET", uc.lpszUrlPath, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!request.valid()) {
        res.error = "WinHttpOpenRequest failed";
        return res;
    }

    // 开启自动解压
    DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(request, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));

    std::wstring header_block = L"Accept: */*\r\nConnection: close\r\n";
    for (const auto& kv : headers) {
        header_block += Utf8ToWide(kv.first + ": " + kv.second + "\r\n");
    }

    BOOL sent = WinHttpSendRequest(
        request,
        header_block.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : header_block.c_str(),
        static_cast<DWORD>(header_block.size()),
        WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        res.error = "WinHttp send/receive failed";
        return res;
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    WinHttpQueryHeaders(
        request,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &status_code, &status_size, WINHTTP_NO_HEADER_INDEX);
    res.status_code = static_cast<int>(status_code);

    std::string body;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(request, &avail) && avail > 0) {
        size_t old_size = body.size();
        body.resize(old_size + avail);
        DWORD read = 0;
        if (!WinHttpReadData(request, body.data() + old_size, avail, &read)) {
            res.error = "WinHttpReadData failed";
            return res;
        }
        body.resize(old_size + read);
        if (read == 0) break;
    }

    res.body = std::move(body);
    res.ok = (res.status_code >= 200 && res.status_code < 300);
    if (!res.ok) {
        res.error = "HTTP status " + std::to_string(res.status_code);
    }
    return res;
}

} // namespace tmstock
