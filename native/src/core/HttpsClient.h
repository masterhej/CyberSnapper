#pragma once

#include <atomic>
#include <cstddef>
#include <string>
#include <vector>

namespace CyberSnapper {

struct HttpsRequest {
  std::string url;
  std::string userAgent;
  std::string ifNoneMatch;
  std::string ifModifiedSince;
  std::size_t maxBytes = 10 * 1024 * 1024;
  int connectTimeoutMs = 10000;
  int totalTimeoutMs = 30000;
  int maxRedirects = 5;
  bool allowConditionalHeadersOnInitialUrlOnly = true;
};

struct HttpsResponse {
  bool ok = false;
  int statusCode = 0;
  bool notModified = false;
  std::string body;
  std::string etag;
  std::string lastModified;
  std::string finalUrl;
  std::string error;
};

// Performs an SSRF-hardened HTTPS GET:
// - Requires explicit https:// scheme, non-empty ASCII host, no userinfo.
// - Resolves DNS per hop and requires ALL returned addresses to pass IpPolicy::isGlobalSockaddr.
// - Pins resolved IP(s) via CURLOPT_RESOLVE (preserving SNI & X.509 SAN validation).
// - Follows redirects manually up to maxRedirects, revalidating every hop.
// - Enforces streaming maxBytes cap and totalTimeoutMs deadline, aborting on cancelFlag.
HttpsResponse fetchPinnedHttps(const HttpsRequest &request,
                               const std::atomic_bool *cancelFlag = nullptr);

} // namespace CyberSnapper
