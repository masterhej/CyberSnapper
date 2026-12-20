#include "core/HttpsClient.h"

#include "core/IpPolicy.h"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <limits>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#endif

namespace CyberSnapper {

namespace {

constexpr std::string_view kHttpsPrefix = "https://";

struct ParsedUrl {
  std::string host;
  std::uint16_t port = 443;
  bool ipv6Literal = false;
  std::string path = "/";
  std::string query;
  bool hasQuery = false;

  std::string authority() const {
    std::string result = ipv6Literal ? "[" + host + "]" : host;
    if (port != 443) result += ":" + std::to_string(port);
    return result;
  }

  std::string pathAndQuery() const {
    return (path.empty() ? "/" : path) + (hasQuery ? "?" + query : std::string());
  }

  std::string url() const { return "https://" + authority() + pathAndQuery(); }
};

bool asciiWithoutWhitespaceOrControls(std::string_view text) {
  for (const unsigned char ch : text) {
    if (ch < 0x21 || ch == 0x7f || ch > 0x7e) return false;
  }
  return true;
}

bool validHostCharacters(std::string_view host, bool ipv6Literal) {
  if (host.empty()) return false;
  if (ipv6Literal) {
    for (const unsigned char ch : host) {
      if (!std::isxdigit(ch) && ch != ':' && ch != '.') return false;
    }
    return true;
  }

  if (host.front() == '+' || host.front() == '-') return false;
  std::string_view labels = host;
  if (labels.back() == '.') labels.remove_suffix(1);
  if (labels.empty()) return false;

  std::size_t start = 0;
  while (start <= labels.size()) {
    const std::size_t dot = labels.find('.', start);
    const std::size_t end = dot == std::string_view::npos ? labels.size() : dot;
    const std::string_view label = labels.substr(start, end - start);
    if (label.empty() || label.front() == '-' || label.back() == '-') return false;
    for (const unsigned char ch : label) {
      if (!std::isalnum(ch) && ch != '-') return false;
    }
    if (dot == std::string_view::npos) break;
    start = dot + 1;
  }
  return true;
}

std::string lowerAscii(std::string_view text) {
  std::string result(text);
  std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return result;
}

std::string trimHeaderValue(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return std::string(text);
}

std::string sanitizeHeaderValue(std::string_view text) {
  std::string cleaned;
  cleaned.reserve(text.size());
  for (const unsigned char ch : text) {
    if (ch >= 0x20 && ch <= 0x7e) cleaned.push_back(static_cast<char>(ch));
  }
  return trimHeaderValue(cleaned);
}

bool parsePort(std::string_view text, std::uint16_t *port) {
  if (text.empty() || text.size() > 5) return false;
  unsigned value = 0;
  for (const unsigned char ch : text) {
    if (!std::isdigit(ch)) return false;
    value = value * 10 + static_cast<unsigned>(ch - '0');
  }
  if (value == 0 || value > 65535) return false;
  *port = static_cast<std::uint16_t>(value);
  return true;
}

std::string removeDotSegments(std::string input);

void splitPathQuery(std::string_view rest, ParsedUrl &parsed) {
  const std::size_t fragment = rest.find('#');
  if (fragment != std::string_view::npos) rest = rest.substr(0, fragment);
  const std::size_t question = rest.find('?');
  parsed.path = question == std::string_view::npos ? std::string(rest) : std::string(rest.substr(0, question));
  if (parsed.path.empty()) parsed.path = "/";
  parsed.hasQuery = question != std::string_view::npos;
  parsed.query = parsed.hasQuery ? std::string(rest.substr(question + 1)) : std::string();
}

bool parseHttpsUrl(std::string_view input, ParsedUrl &parsed, std::string *error) {
  const auto fail = [error](const std::string &message) {
    if (error) *error = message;
    return false;
  };
  if (!asciiWithoutWhitespaceOrControls(input)) return fail("URL must be ASCII and contain no whitespace");
  if (lowerAscii(input.substr(0, std::min(input.size(), kHttpsPrefix.size()))) != kHttpsPrefix) {
    return fail("Only explicit https:// URLs are allowed");
  }

  const std::size_t authorityBegin = kHttpsPrefix.size();
  const std::size_t authorityEnd = input.find_first_of("/?#", authorityBegin);
  const std::string_view authority = input.substr(
      authorityBegin, authorityEnd == std::string_view::npos ? std::string_view::npos : authorityEnd - authorityBegin);
  if (authority.empty()) return fail("URL host must not be empty");
  if (authority.find('@') != std::string_view::npos) return fail("URL must not contain credentials");

  std::string_view host;
  std::string_view portText;
  bool hasPort = false;
  bool ipv6Literal = false;
  if (authority.front() == '[') {
    const std::size_t close = authority.find(']');
    if (close == std::string_view::npos) return fail("IPv6 host literal is missing its closing bracket");
    host = authority.substr(1, close - 1);
    ipv6Literal = true;
    const std::string_view remainder = authority.substr(close + 1);
    if (!remainder.empty()) {
      if (remainder.front() != ':') return fail("Unexpected characters after IPv6 host literal");
      portText = remainder.substr(1);
      hasPort = true;
    }
  } else {
    const std::size_t colon = authority.find(':');
    if (colon != std::string_view::npos && authority.find(':', colon + 1) != std::string_view::npos) {
      return fail("IPv6 host literals must be bracketed");
    }
    host = authority.substr(0, colon);
    if (colon != std::string_view::npos) {
      portText = authority.substr(colon + 1);
      hasPort = true;
    }
  }

  if (host.empty()) return fail("URL host must not be empty");
  if (!asciiWithoutWhitespaceOrControls(host)) return fail("URL host must be non-empty ASCII");
  if (host.find('%') != std::string_view::npos) return fail("Scoped or encoded hosts are not allowed");
  if (!ipv6Literal && host.find_first_of("[]") != std::string_view::npos) return fail("Invalid host brackets");
  if (!validHostCharacters(host, ipv6Literal)) return fail("URL host contains invalid characters");

  parsed.host = lowerAscii(host);
  parsed.ipv6Literal = ipv6Literal;
  parsed.port = 443;
  if (hasPort && !parsePort(portText, &parsed.port)) return fail("URL port must be between 1 and 65535");

  parsed.path = "/";
  parsed.query.clear();
  parsed.hasQuery = false;
  if (authorityEnd != std::string_view::npos) splitPathQuery(input.substr(authorityEnd), parsed);
  parsed.path = removeDotSegments(parsed.path);
  if (parsed.path.empty()) parsed.path = "/";
  return true;
}

void removeLastOutputSegment(std::string &output) {
  const std::size_t slash = output.find_last_of('/');
  if (slash == std::string::npos) output.clear();
  else output.erase(slash);
}

std::string removeDotSegments(std::string input) {
  std::string output;
  while (!input.empty()) {
    if (input.rfind("../", 0) == 0) {
      input.erase(0, 3);
    } else if (input.rfind("./", 0) == 0) {
      input.erase(0, 2);
    } else if (input.rfind("/./", 0) == 0) {
      input.replace(0, 3, "/");
    } else if (input == "/.") {
      input = "/";
    } else if (input.rfind("/../", 0) == 0) {
      input.replace(0, 4, "/");
      removeLastOutputSegment(output);
    } else if (input == "/..") {
      input = "/";
      removeLastOutputSegment(output);
    } else if (input == "." || input == "..") {
      input.clear();
    } else {
      const std::size_t segmentStart = input.front() == '/' ? 1 : 0;
      const std::size_t nextSlash = input.find('/', segmentStart);
      const std::size_t end = nextSlash == std::string::npos ? input.size() : nextSlash;
      output += input.substr(0, end);
      input.erase(0, end);
    }
  }
  return output;
}

bool referenceHasScheme(std::string_view reference) {
  if (reference.empty() || !std::isalpha(static_cast<unsigned char>(reference.front()))) return false;
  for (std::size_t index = 1; index < reference.size(); ++index) {
    const unsigned char ch = reference[index];
    if (ch == ':') return true;
    if (ch == '/' || ch == '?' || ch == '#') return false;
    if (!std::isalnum(ch) && ch != '+' && ch != '-' && ch != '.') return false;
  }
  return false;
}

bool resolveRedirectTarget(const ParsedUrl &base, std::string_view reference, ParsedUrl &target, std::string *error) {
  const auto fail = [error](const std::string &message) {
    if (error) *error = message;
    return false;
  };
  if (!asciiWithoutWhitespaceOrControls(reference)) return fail("Redirect target must be ASCII and contain no whitespace");

  if (referenceHasScheme(reference)) {
    const std::size_t colon = reference.find(':');
    if (lowerAscii(reference.substr(0, colon)) != "https") return fail("Redirect target must use HTTPS");
    return parseHttpsUrl(reference, target, error);
  }
  if (reference.rfind("//", 0) == 0) {
    return parseHttpsUrl("https:" + std::string(reference), target, error);
  }

  target = base;
  std::string_view working = reference;
  const std::size_t fragment = working.find('#');
  if (fragment != std::string_view::npos) working = working.substr(0, fragment);
  const std::size_t question = working.find('?');
  const std::string_view referencePath = question == std::string_view::npos ? working : working.substr(0, question);
  const bool hasQuery = question != std::string_view::npos;

  if (referencePath.empty()) {
    if (hasQuery) {
      target.query = std::string(working.substr(question + 1));
      target.hasQuery = true;
    }
    return true;
  }

  std::string merged;
  if (referencePath.front() == '/') {
    merged = std::string(referencePath);
  } else {
    const std::size_t slash = base.path.find_last_of('/');
    merged = (slash == std::string::npos ? "/" : base.path.substr(0, slash + 1)) + std::string(referencePath);
  }
  target.path = removeDotSegments(merged);
  if (target.path.empty()) target.path = "/";
  target.hasQuery = hasQuery;
  target.query = hasQuery ? std::string(working.substr(question + 1)) : std::string();
  return true;
}

void ensureCurlInitialized() {
  static std::once_flag once;
  std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct AddrInfoDeleter {
  void operator()(addrinfo *value) const {
    if (value) freeaddrinfo(value);
  }
};

bool resolveGlobalAddresses(const std::string &host, std::vector<std::string> &addresses, std::string *error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
#ifdef IPPROTO_TCP
  hints.ai_protocol = IPPROTO_TCP;
#endif

  addrinfo *raw = nullptr;
  const int rc = getaddrinfo(host.c_str(), nullptr, &hints, &raw);
  std::unique_ptr<addrinfo, AddrInfoDeleter> result(raw);
  if (rc != 0 || !result) {
    if (error) *error = "Could not resolve " + host;
    return false;
  }

  std::unordered_set<std::string> unique;
  for (const addrinfo *entry = result.get(); entry; entry = entry->ai_next) {
    if (!entry->ai_addr) continue;
    if (!IpPolicy::isGlobalSockaddr(entry->ai_addr)) {
      const std::string ip = IpPolicy::formatSockaddrIp(entry->ai_addr);
      if (error) *error = (ip.empty() ? "Resolved address" : ip) + " is not a public address";
      return false;
    }
    const std::string ip = IpPolicy::formatSockaddrIp(entry->ai_addr);
    if (!ip.empty() && unique.insert(ip).second) addresses.push_back(ip);
  }
  if (addresses.empty()) {
    if (error) *error = "Could not resolve " + host;
    return false;
  }
  return true;
}

struct TransferState {
  const HttpsRequest *request = nullptr;
  const std::atomic_bool *cancelFlag = nullptr;
  std::string body;
  std::string etag;
  std::string lastModified;
  std::string location;
  bool tooLarge = false;
  bool cancelled = false;
};

size_t writeBody(char *ptr, size_t size, size_t nmemb, void *userdata) {
  auto *state = static_cast<TransferState *>(userdata);
  if (size != 0 && nmemb > std::numeric_limits<std::size_t>::max() / size) {
    state->tooLarge = true;
    return 0;
  }
  const std::size_t bytes = size * nmemb;
  if (state->cancelFlag && state->cancelFlag->load(std::memory_order_relaxed)) {
    state->cancelled = true;
    return 0;
  }
  const std::size_t maximum = state->request->maxBytes;
  if (bytes > maximum - std::min(state->body.size(), maximum)) {
    state->tooLarge = true;
    return 0;
  }
  state->body.append(ptr, bytes);
  return bytes;
}

bool parseContentLength(std::string_view text, std::uint64_t &value) {
  if (text.empty()) return false;
  std::uint64_t result = 0;
  for (const unsigned char ch : text) {
    if (!std::isdigit(ch)) return false;
    const unsigned digit = static_cast<unsigned>(ch - '0');
    if (result > (UINT64_MAX - digit) / 10) return false;
    result = result * 10 + digit;
  }
  value = result;
  return true;
}

size_t readHeader(char *ptr, size_t size, size_t nmemb, void *userdata) {
  auto *state = static_cast<TransferState *>(userdata);
  if (size != 0 && nmemb > std::numeric_limits<std::size_t>::max() / size) {
    state->tooLarge = true;
    return 0;
  }
  const std::size_t bytes = size * nmemb;
  if (state->cancelFlag && state->cancelFlag->load(std::memory_order_relaxed)) {
    state->cancelled = true;
    return 0;
  }

  const std::string_view line(ptr, bytes);
  const std::size_t colon = line.find(':');
  if (colon != std::string_view::npos) {
    const std::string name = lowerAscii(trimHeaderValue(line.substr(0, colon)));
    const std::string value = trimHeaderValue(line.substr(colon + 1));
    if (name == "etag") state->etag = sanitizeHeaderValue(value);
    else if (name == "last-modified") state->lastModified = sanitizeHeaderValue(value);
    else if (name == "location") state->location = value;
    else if (name == "content-length") {
      std::uint64_t declared = 0;
      if (parseContentLength(value, declared) && declared > state->request->maxBytes) {
        state->tooLarge = true;
        return 0;
      }
    }
  }
  return bytes;
}

int transferProgress(void *userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  auto *state = static_cast<TransferState *>(userdata);
  if (state->cancelFlag && state->cancelFlag->load(std::memory_order_relaxed)) {
    state->cancelled = true;
    return 1;
  }
  return state->tooLarge ? 1 : 0;
}

struct CurlSlistDeleter {
  void operator()(curl_slist *value) const {
    if (value) curl_slist_free_all(value);
  }
};

struct CurlEasyDeleter {
  void operator()(CURL *value) const {
    if (value) curl_easy_cleanup(value);
  }
};

HttpsResponse performHop(const ParsedUrl &parsed, const std::vector<std::string> &addresses,
                         const HttpsRequest &request, const std::atomic_bool *cancelFlag,
                         std::chrono::steady_clock::time_point deadline, bool includeConditionalHeaders,
                         std::string *redirectLocation) {
  HttpsResponse response;
  response.finalUrl = parsed.url();

  std::unique_ptr<CURL, CurlEasyDeleter> curl(curl_easy_init());
  if (!curl) {
    response.error = "Could not initialize libcurl";
    return response;
  }

  const auto appendToList = [](curl_slist *&list, const std::string &value) {
    curl_slist *updated = curl_slist_append(list, value.c_str());
    if (!updated) return false;
    list = updated;
    return true;
  };

  curl_slist *rawResolve = nullptr;
  const std::string port = std::to_string(parsed.port);
  if (!addresses.empty()) {
    std::string pinnedAddresses;
    for (const std::string &address : addresses) {
      if (!pinnedAddresses.empty()) pinnedAddresses += ',';
      pinnedAddresses += address.find(':') == std::string::npos ? address : "[" + address + "]";
    }
    const std::string resolveEntry = "+" + parsed.host + ":" + port + ":" + pinnedAddresses;
    if (!appendToList(rawResolve, resolveEntry)) {
      if (rawResolve) curl_slist_free_all(rawResolve);
      response.error = "Could not prepare pinned DNS resolution";
      return response;
    }
  }
  std::unique_ptr<curl_slist, CurlSlistDeleter> resolveList(rawResolve);

  curl_slist *rawHeaders = nullptr;
  bool headersReady = true;
  if (includeConditionalHeaders) {
    const std::string ifNoneMatch = sanitizeHeaderValue(request.ifNoneMatch);
    if (!ifNoneMatch.empty()) {
      headersReady = appendToList(rawHeaders, "If-None-Match: " + ifNoneMatch);
    }
    const std::string ifModifiedSince = sanitizeHeaderValue(request.ifModifiedSince);
    if (headersReady && !ifModifiedSince.empty()) {
      headersReady = appendToList(rawHeaders, "If-Modified-Since: " + ifModifiedSince);
    }
  }
  if (!headersReady) {
    if (rawHeaders) curl_slist_free_all(rawHeaders);
    response.error = "Could not prepare request headers";
    return response;
  }
  std::unique_ptr<curl_slist, CurlSlistDeleter> headers(rawHeaders);

  TransferState state;
  state.request = &request;
  state.cancelFlag = cancelFlag;
  state.body.reserve(std::min<std::size_t>(request.maxBytes, 64 * 1024));

  const auto now = std::chrono::steady_clock::now();
  if (now >= deadline) {
    response.error = "Request timed out";
    return response;
  }
  const long remainingMs = std::max<long>(1, static_cast<long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()));
  const std::string url = parsed.url();
  char errorBuffer[CURL_ERROR_SIZE] = {};

  curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
  if (resolveList) curl_easy_setopt(curl.get(), CURLOPT_RESOLVE, resolveList.get());
  curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(curl.get(), CURLOPT_HTTPGET, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl.get(), CURLOPT_NOPROXY, "*");
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
  curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
  curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
  curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
  curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, remainingMs);
  curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS,
                   static_cast<long>(std::max(1, request.connectTimeoutMs)));
  curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, errorBuffer);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeBody);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &state);
  curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, readHeader);
  curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &state);
  curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, transferProgress);
  curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &state);
  if (!request.userAgent.empty()) curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, request.userAgent.c_str());

  const CURLcode rc = curl_easy_perform(curl.get());
  long status = 0;
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
  response.statusCode = static_cast<int>(status);
  response.notModified = status == 304;
  response.body = std::move(state.body);
  response.etag = std::move(state.etag);
  response.lastModified = std::move(state.lastModified);

  if (state.cancelled) {
    response.error = "cancelled";
  } else if (state.tooLarge) {
    response.error = "Response exceeds the maximum size";
  } else if (rc != CURLE_OK) {
    response.error = errorBuffer[0] ? errorBuffer : curl_easy_strerror(rc);
  } else {
    response.ok = true;
  }
  if (!response.error.empty()) {
    response.body.clear();
  }
  if (redirectLocation) *redirectLocation = state.location;
  response.finalUrl = parsed.url();
  return response;
}

bool isRedirectStatus(int status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

} // namespace

HttpsResponse fetchPinnedHttps(const HttpsRequest &request, const std::atomic_bool *cancelFlag) {
  ensureCurlInitialized();

  HttpsResponse failure;
  if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
    failure.error = "cancelled";
    return failure;
  }

  ParsedUrl current;
  std::string parseError;
  if (!parseHttpsUrl(request.url, current, &parseError)) {
    failure.error = parseError;
    return failure;
  }

  const auto deadline = std::chrono::steady_clock::now()
      + std::chrono::milliseconds(std::max(1, request.totalTimeoutMs));
  const int maximumRedirects = std::max(0, request.maxRedirects);
  int redirectsUsed = 0;

  for (;;) {
    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
      failure.error = "cancelled";
      failure.finalUrl = current.url();
      return failure;
    }

    std::vector<std::string> addresses;
    std::string resolveError;
    if (!resolveGlobalAddresses(current.host, addresses, &resolveError)) {
      failure.error = resolveError;
      failure.finalUrl = current.url();
      return failure;
    }
    if (IpPolicy::isGlobalIpLiteral(current.host)) addresses.clear();

    const bool conditional = !request.allowConditionalHeadersOnInitialUrlOnly || redirectsUsed == 0;
    std::string location;
    HttpsResponse response = performHop(current, addresses, request, cancelFlag, deadline,
                                        conditional, &location);
    if (!response.ok) return response;

    if (!isRedirectStatus(response.statusCode) || location.empty()) {
      response.finalUrl = current.url();
      return response;
    }
    if (redirectsUsed >= maximumRedirects) {
      response.ok = false;
      response.error = "Too many redirects";
      response.body.clear();
      response.finalUrl = current.url();
      return response;
    }

    ParsedUrl target;
    std::string redirectError;
    if (!resolveRedirectTarget(current, location, target, &redirectError)) {
      response.ok = false;
      response.error = redirectError;
      response.body.clear();
      response.finalUrl = current.url();
      return response;
    }
    current = std::move(target);
    ++redirectsUsed;
  }
}

} // namespace CyberSnapper
