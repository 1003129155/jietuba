#include "core/mac_http.h"
#include "app_version.h"
#import <Foundation/Foundation.h>

@interface JietubaHttpDelegate : NSObject <NSURLSessionTaskDelegate>
@property(nonatomic) BOOL followRedirects;
@end

@implementation JietubaHttpDelegate
- (void)URLSession:(NSURLSession *)session
                          task:(NSURLSessionTask *)task
    willPerformHTTPRedirection:(NSHTTPURLResponse *)response
                    newRequest:(NSURLRequest *)request
             completionHandler:(void (^)(NSURLRequest *))completionHandler {
    // A secure request is never carried on in the clear.
    const BOOL downgrade = [response.URL.scheme caseInsensitiveCompare:@"https"] == NSOrderedSame &&
                           [request.URL.scheme caseInsensitiveCompare:@"http"] == NSOrderedSame;
    completionHandler(self.followRedirects && !downgrade ? request : nil);
}
@end

namespace jietuba::mac {
namespace {
HttpResponse network_error(const QString &reason) {
    HttpResponse response;
    response.kind = HttpResponse::NetworkError;
    response.reason = reason;
    return response;
}

struct Outcome {
    bool finished = false;
    HttpResponse response;
};

void run(NSURLSession *session, NSURLRequest *request, Outcome &outcome, CancelEvent &cancel) {
    // The completion handler has run by the time this function returns, so it may refer to the caller's frame.
    Outcome *result = &outcome;
    CancelEvent *event = &cancel;
    NSURLSessionDataTask *task = [session dataTaskWithRequest:request completionHandler:^(NSData *data, NSURLResponse *answer, NSError *error) {
        HttpResponse response;
        if (error) {
            response.kind = error.code == NSURLErrorTimedOut ? HttpResponse::Timeout : HttpResponse::NetworkError;
            response.reason = QString("[NSURLError %1] %2").arg(error.code).arg(QString::fromNSString(error.localizedDescription));
        } else if ([answer isKindOfClass:NSHTTPURLResponse.class]) {
            response.status = static_cast<int>(static_cast<NSHTTPURLResponse *>(answer).statusCode);
            response.reason = http_reason(response.status);
            response.body = QByteArray(static_cast<const char *>(data.bytes), static_cast<qsizetype>(data.length));
            response.kind = response.status >= 400 ? HttpResponse::HttpError : HttpResponse::Ok;
        } else {
            response.reason = "Not an HTTP response";
        }
        const std::lock_guard lock(event->mutex);
        result->response = std::move(response);
        result->finished = true;
        event->wake.notify_all();
    }];
    [task resume];
    std::unique_lock lock(cancel.mutex);
    cancel.wake.wait(lock, [&] { return outcome.finished || cancel.set; });
    if (outcome.finished) return;
    lock.unlock();
    [task cancel];
    lock.lock();
    cancel.wake.wait(lock, [&] { return outcome.finished; });
    outcome.response = network_error("[WinError 12017] The operation was cancelled");
}
}

HttpResponse http_request(const QString &method, const QString &url, const HttpHeaders &headers, const QByteArray &body, double timeout_seconds,
                          const HttpOptions &options, CancelEvent &cancel) {
    @autoreleasepool {
        @try {
            NSURL *address = [NSURL URLWithString:url.toNSString()];
            NSString *scheme = address.scheme.lowercaseString;
            if (!([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"]) || address.host.length == 0)
                return network_error("Invalid URL: " + url);
            // An idle limit, as each step has on Windows; none for 0.
            const NSTimeInterval timeout = timeout_seconds > 0 ? timeout_seconds : 1e9;
            NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:address cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:timeout];
            request.HTTPMethod = method.toNSString();
            request.HTTPShouldHandleCookies = NO;
            [request setValue:@"jietuba/" JIETUBA_APP_VERSION forHTTPHeaderField:@"User-Agent"];
            // Windows asks for no compression.
            [request setValue:@"identity" forHTTPHeaderField:@"Accept-Encoding"];
            for (const auto &[name, value] : headers) [request setValue:value.toNSString() forHTTPHeaderField:name.toNSString()];
            // An empty body of a writing method still has to declare its length.
            if (!body.isEmpty() || [@[ @"POST", @"PUT", @"PATCH" ] containsObject:request.HTTPMethod]) request.HTTPBody = body.toNSData();

            // Ephemeral and without cache or cookies: nothing of an exchange outlives it. The system's proxy
            // settings apply.
            NSURLSessionConfiguration *configuration = NSURLSessionConfiguration.ephemeralSessionConfiguration;
            configuration.URLCache = nil;
            configuration.HTTPCookieStorage = nil;
            configuration.HTTPShouldSetCookies = NO;
            configuration.timeoutIntervalForRequest = timeout;
            JietubaHttpDelegate *delegate = [JietubaHttpDelegate new];
            delegate.followRedirects = options.follow_redirects;
            NSURLSession *session = [NSURLSession sessionWithConfiguration:configuration delegate:delegate delegateQueue:nil];
            Outcome outcome;
            run(session, request, outcome, cancel);
            [session finishTasksAndInvalidate];
            return outcome.response;
        } @catch (NSException *exception) {
            return network_error(QString::fromNSString(exception.reason ?: exception.name));
        }
    }
}
}
