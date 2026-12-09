#pragma once

#include <stop_token>

struct HttpRequestOptions;
struct HttpResponse;

// Shares transport for one caller's related requests. Concurrent Send calls
// use independent request handles. Destroy only after those calls return.
class HttpRequestSession
{
public:
    explicit HttpRequestSession(int timeoutMs);
    ~HttpRequestSession();
    HttpRequestSession(const HttpRequestSession&) = delete;
    HttpRequestSession& operator=(const HttpRequestSession&) = delete;

    HttpResponse Send(const HttpRequestOptions& options, std::stop_token token) const;

private:
    void* handle_;
    int timeoutMs_;
};
