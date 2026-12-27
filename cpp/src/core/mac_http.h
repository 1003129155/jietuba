#pragma once
#include "core/http_client.h"
#include <condition_variable>
#include <mutex>

namespace jietuba {
// What the event is on Windows: set once by cancel() and never reset.
struct CancelEvent {
    std::mutex mutex;
    std::condition_variable wake;
    bool set = false;
};

namespace mac {
// http_request over NSURLSession; implemented in mac_http.mm. cancel is the event of the thread's
// cancellation, or one of its own that is never set.
HttpResponse http_request(const QString &method, const QString &url, const HttpHeaders &headers, const QByteArray &body, double timeout_seconds,
                          const HttpOptions &options, CancelEvent &cancel);
}
}
