#include "net.hpp"
#include "install.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <arpa/inet.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <curl/curl.h>
#include <fstream>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <sys/socket.h>

namespace capsule {

namespace {

constexpr int kMaxRedirects = 5;
constexpr const char* kUserAgent = "capsule/" CAPSULE_VERSION;

void ensure_curl_global_init() {
  static std::once_flag once;
  std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

bool is_disallowed_ipv4(uint32_t host_order_ip) {
  uint8_t o0 = static_cast<uint8_t>((host_order_ip >> 24) & 0xFF);
  uint8_t o1 = static_cast<uint8_t>((host_order_ip >> 16) & 0xFF);
  uint8_t o2 = static_cast<uint8_t>((host_order_ip >> 8) & 0xFF);

  if (o0 == 0 || o0 == 10 || o0 == 127) return true;
  if (o0 == 100 && (o1 & 0xC0) == 64) return true; // CGNAT 100.64.0.0/10
  if (o0 == 169 && o1 == 254) return true;         // Link-local
  if (o0 == 172 && (o1 & 0xF0) == 16) return true; // 172.16.0.0/12
  if (o0 == 192 && o1 == 168) return true;         // 192.168.0.0/16
  if (o0 == 192 && o1 == 0 && (o2 == 0 || o2 == 2)) return true;
  if (o0 == 198 && (o1 == 18 || o1 == 19)) return true;
  if (o0 == 198 && o1 == 51 && o2 == 100) return true;
  if (o0 == 203 && o1 == 0 && o2 == 113) return true;
  if (o0 >= 224) return true; // multicast + reserved + broadcast
  return false;
}

bool is_loopback_ipv4(uint32_t host_order_ip) {
  return ((host_order_ip >> 24) & 0xFF) == 127;
}

bool is_disallowed_ipv6(const in6_addr& a) {
  // Check IPv4-mapped ::ffff:a.b.c.d
  bool v4_mapped = true;
  for (int i = 0; i < 10; ++i) {
    if (a.s6_addr[i] != 0) { v4_mapped = false; break; }
  }
  if (v4_mapped && a.s6_addr[10] == 0xFF && a.s6_addr[11] == 0xFF) {
    uint32_t ip4 = (static_cast<uint32_t>(a.s6_addr[12]) << 24) |
                   (static_cast<uint32_t>(a.s6_addr[13]) << 16) |
                   (static_cast<uint32_t>(a.s6_addr[14]) << 8) |
                   static_cast<uint32_t>(a.s6_addr[15]);
    return is_disallowed_ipv4(ip4);
  }
  // Check deprecated IPv4-compatible ::a.b.c.d
  if (v4_mapped && a.s6_addr[10] == 0 && a.s6_addr[11] == 0) {
    uint32_t ip4 = (static_cast<uint32_t>(a.s6_addr[12]) << 24) |
                   (static_cast<uint32_t>(a.s6_addr[13]) << 16) |
                   (static_cast<uint32_t>(a.s6_addr[14]) << 8) |
                   static_cast<uint32_t>(a.s6_addr[15]);
    if (ip4 != 0 && ip4 != 1) return is_disallowed_ipv4(ip4);
  }

  if (IN6_IS_ADDR_UNSPECIFIED(&a) || IN6_IS_ADDR_LOOPBACK(&a) || IN6_IS_ADDR_MULTICAST(&a)) {
    return true;
  }
  uint16_t s0 = static_cast<uint16_t>((static_cast<uint16_t>(a.s6_addr[0]) << 8) | a.s6_addr[1]);
  uint16_t s1 = static_cast<uint16_t>((static_cast<uint16_t>(a.s6_addr[2]) << 8) | a.s6_addr[3]);
  // NAT64 well-known prefix 64:ff9b::/96 wrapping embedded IPv4
  if (s0 == 0x0064u && s1 == 0xFF9Bu &&
      a.s6_addr[4] == 0 && a.s6_addr[5] == 0 && a.s6_addr[6] == 0 && a.s6_addr[7] == 0 &&
      a.s6_addr[8] == 0 && a.s6_addr[9] == 0 && a.s6_addr[10] == 0 && a.s6_addr[11] == 0) {
    uint32_t ip4 = (static_cast<uint32_t>(a.s6_addr[12]) << 24) |
                   (static_cast<uint32_t>(a.s6_addr[13]) << 16) |
                   (static_cast<uint32_t>(a.s6_addr[14]) << 8) |
                   static_cast<uint32_t>(a.s6_addr[15]);
    return is_disallowed_ipv4(ip4);
  }
  // 6to4 prefix 2002::/16 wrapping embedded IPv4 in bytes 2..5
  if (s0 == 0x2002u) {
    uint32_t ip4 = (static_cast<uint32_t>(a.s6_addr[2]) << 24) |
                   (static_cast<uint32_t>(a.s6_addr[3]) << 16) |
                   (static_cast<uint32_t>(a.s6_addr[4]) << 8) |
                   static_cast<uint32_t>(a.s6_addr[5]);
    if (is_disallowed_ipv4(ip4)) return true;
  }
  if ((s0 & 0xFE00u) == 0xFC00u) return true; // fc00::/7 unique local
  if ((s0 & 0xFFC0u) == 0xFE80u) return true; // fe80::/10 link-local
  if (s0 == 0x2001u && s1 == 0x0DB8u) return true; // documentation
  return false;
}

bool is_allowed_sockaddr(const sockaddr* sa, bool allow_local_http) {
  if (!sa) return false;
  if (sa->sa_family == AF_INET) {
    const auto* sin = reinterpret_cast<const sockaddr_in*>(sa);
    uint32_t ip = ntohl(sin->sin_addr.s_addr);
    if (is_disallowed_ipv4(ip)) {
      return allow_local_http && is_loopback_ipv4(ip);
    }
    return true;
  }
  if (sa->sa_family == AF_INET6) {
    const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(sa);
    if (is_disallowed_ipv6(sin6->sin6_addr)) {
      return allow_local_http && IN6_IS_ADDR_LOOPBACK(&sin6->sin6_addr);
    }
    return true;
  }
  return false;
}

// Socket callback to prevent DNS rebinding by inspecting the actual connect target IP.
curl_socket_t ssrf_opensocket_cb(void* clientp, curlsocktype purpose, struct curl_sockaddr* addr) {
  bool allow_local = *static_cast<const bool*>(clientp);
  if (purpose != CURLSOCKTYPE_IPCXN || !is_allowed_sockaddr(&addr->addr, allow_local)) {
    return CURL_SOCKET_BAD;
  }
  return ::socket(addr->family, addr->socktype, addr->protocol);
}

struct HeaderState {
  std::optional<std::string> etag;
  std::optional<std::string> location;
  std::optional<std::string> last_modified;
  std::optional<uint64_t> content_length;
  std::optional<std::string> ratelimit_remaining;
  std::optional<int64_t> ratelimit_reset;
};

size_t header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
  size_t total = size * nitems;
  auto* st = static_cast<HeaderState*>(userdata);
  std::string_view line(buffer, total);
  size_t colon = line.find(':');
  if (colon != std::string_view::npos) {
    std::string key = to_lower_ascii(trim_ascii(line.substr(0, colon)));
    std::string val = trim_ascii(line.substr(colon + 1));
    if (key == "etag" && !val.empty()) st->etag = val;
    else if (key == "last-modified" && !val.empty()) st->last_modified = val;
    else if (key == "location" && !val.empty()) st->location = val;
    else if (key == "content-length" && !val.empty()) {
      try {
        st->content_length = std::stoull(val);
      } catch (...) {}
    } else if (key == "x-ratelimit-remaining" && !val.empty()) {
      st->ratelimit_remaining = val;
    } else if (key == "x-ratelimit-reset" && !val.empty()) {
      try {
        st->ratelimit_reset = std::stoll(val);
      } catch (...) {}
    }
  }
  return total;
}

struct BufWriteState {
  std::vector<uint8_t>* out = nullptr;
  size_t max_bytes = 0;
  bool exceeded = false;
};

size_t buf_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  size_t n = size * nmemb;
  auto* st = static_cast<BufWriteState*>(userdata);
  if (st->out->size() + n > st->max_bytes) {
    st->exceeded = true;
    return 0;
  }
  const auto* u = reinterpret_cast<const uint8_t*>(ptr);
  st->out->insert(st->out->end(), u, u + n);
  return n;
}

struct FileWriteState {
  std::ofstream* file = nullptr;
  EVP_MD_CTX* sha256 = nullptr;
  EVP_MD_CTX* sha1 = nullptr;
  EVP_MD_CTX* sha512 = nullptr;
  uint64_t written = 0;
  uint64_t max_bytes = 0;
  bool exceeded = false;
  bool io_err = false;
  const HeaderState* headers = nullptr;
  const ProgressCallback* on_progress = nullptr;
};

size_t file_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  size_t n = size * nmemb;
  auto* st = static_cast<FileWriteState*>(userdata);
  if (st->written + n > st->max_bytes) {
    st->exceeded = true;
    return 0;
  }
  st->file->write(ptr, static_cast<std::streamsize>(n));
  if (!(*st->file)) {
    st->io_err = true;
    return 0;
  }
  EVP_DigestUpdate(st->sha256, ptr, n);
  EVP_DigestUpdate(st->sha1, ptr, n);
  EVP_DigestUpdate(st->sha512, ptr, n);
  st->written += n;
  if (st->on_progress && *st->on_progress) {
    (*st->on_progress)(st->written, st->headers ? st->headers->content_length : std::nullopt);
  }
  return n;
}

struct CurlHandle {
  CURL* h = nullptr;
  CurlHandle() {
    ensure_curl_global_init();
    h = curl_easy_init();
  }
  ~CurlHandle() {
    if (h) curl_easy_cleanup(h);
  }
};

struct SlistGuard {
  curl_slist* list = nullptr;
  ~SlistGuard() {
    if (list) curl_slist_free_all(list);
  }
  void append(const std::string& s) { list = curl_slist_append(list, s.c_str()); }
};

std::string get_url_host(std::string_view raw) {
  CURLU* u = curl_url();
  if (!u) return {};
  std::string copy(raw);
  std::string out;
  if (curl_url_set(u, CURLUPART_URL, copy.c_str(), 0) == CURLUE_OK) {
    char* host = nullptr;
    if (curl_url_get(u, CURLUPART_HOST, &host, 0) == CURLUE_OK && host) {
      out = host;
      curl_free(host);
    }
  }
  curl_url_cleanup(u);
  return out;
}

} // namespace

HttpClient::HttpClient(bool allow_local_http) : allow_local_http_(allow_local_http) {
  ensure_curl_global_init();
}

std::expected<std::string, std::string> validate_url_policy(std::string_view raw_url,
                                                            bool allow_local_http) {
  ensure_curl_global_init();
  CURLU* u = curl_url();
  if (!u) return std::unexpected("curl_url allocation failed");
  std::string copy(raw_url);
  CURLUcode rc = curl_url_set(u, CURLUPART_URL, copy.c_str(), 0);
  if (rc != CURLUE_OK) {
    curl_url_cleanup(u);
    return std::unexpected("invalid URL: " + copy);
  }

  auto get_part = [&](CURLUPart part) -> std::optional<std::string> {
    char* val = nullptr;
    if (curl_url_get(u, part, &val, 0) == CURLUE_OK && val) {
      std::string s(val);
      curl_free(val);
      return s;
    }
    return std::nullopt;
  };

  auto scheme = get_part(CURLUPART_SCHEME);
  auto host = get_part(CURLUPART_HOST);
  auto user = get_part(CURLUPART_USER);
  auto pass = get_part(CURLUPART_PASSWORD);
  auto port = get_part(CURLUPART_PORT);
  auto normalized = get_part(CURLUPART_URL);
  curl_url_cleanup(u);

  if (user || pass) return std::unexpected("URL must not contain embedded credentials");
  if (!scheme) return std::unexpected("URL missing scheme");
  std::string sch = to_lower_ascii(*scheme);
  if (sch != "https" && !(allow_local_http && sch == "http")) {
    return std::unexpected("disallowed URL scheme '" + sch + "' (only https is allowed)");
  }
  if (!host || host->empty()) return std::unexpected("URL missing host");

  std::string h = *host;
  if (h.size() >= 2 && h.front() == '[' && h.back() == ']') {
    h = h.substr(1, h.size() - 2);
  }

  // Literal IPv4 / IPv6 check
  in_addr ip4{};
  if (inet_pton(AF_INET, h.c_str(), &ip4) == 1) {
    uint32_t host_ip = ntohl(ip4.s_addr);
    if (is_disallowed_ipv4(host_ip) && !(allow_local_http && is_loopback_ipv4(host_ip))) {
      return std::unexpected("refusing connection to non-public IPv4 address " + h);
    }
    return normalized.value_or(copy);
  }
  in6_addr ip6{};
  if (inet_pton(AF_INET6, h.c_str(), &ip6) == 1) {
    if (is_disallowed_ipv6(ip6) && !(allow_local_http && IN6_IS_ADDR_LOOPBACK(&ip6))) {
      return std::unexpected("refusing connection to non-public IPv6 address " + h);
    }
    return normalized.value_or(copy);
  }

  std::string hlow = to_lower_ascii(h);
  if (hlow == "localhost" || hlow.ends_with(".local") || hlow.ends_with(".internal")) {
    if (!allow_local_http) return std::unexpected("refusing connection to local hostname '" + h + "'");
    return normalized.value_or(copy);
  }

  // Resolve DNS and ensure every returned address is public
  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  std::string port_str = port.value_or(sch == "https" ? "443" : "80");
  int gai = ::getaddrinfo(h.c_str(), port_str.c_str(), &hints, &res);
  if (gai != 0 || !res) {
    return std::unexpected("DNS resolution failed for " + h + ": " + gai_strerror(gai));
  }
  bool saw_any = false;
  for (addrinfo* cur = res; cur != nullptr; cur = cur->ai_next) {
    saw_any = true;
    if (!is_allowed_sockaddr(cur->ai_addr, allow_local_http)) {
      ::freeaddrinfo(res);
      return std::unexpected("host '" + h + "' resolved to disallowed private/local IP");
    }
  }
  ::freeaddrinfo(res);
  if (!saw_any) return std::unexpected("host '" + h + "' returned no IP addresses");
  return normalized.value_or(copy);
}

std::expected<std::string, std::string> resolve_relative_url(std::string_view base_url,
                                                             std::string_view relative) {
  ensure_curl_global_init();
  CURLU* u = curl_url();
  if (!u) return std::unexpected("curl_url failed");
  std::string b(base_url), r(relative);
  if (curl_url_set(u, CURLUPART_URL, b.c_str(), 0) != CURLUE_OK ||
      curl_url_set(u, CURLUPART_URL, r.c_str(), 0) != CURLUE_OK) {
    curl_url_cleanup(u);
    return std::unexpected("failed to resolve relative URL: " + r);
  }
  char* full = nullptr;
  std::string out;
  if (curl_url_get(u, CURLUPART_URL, &full, 0) == CURLUE_OK && full) {
    out = full;
    curl_free(full);
  }
  curl_url_cleanup(u);
  if (out.empty()) return std::unexpected("empty resolved URL");
  return out;
}

std::expected<std::string, std::string> HttpClient::validate_url(std::string_view raw_url) const {
  return validate_url_policy(raw_url, allow_local_http_);
}

std::expected<FetchResult, std::string> HttpClient::get_bytes(
    std::string_view raw_url,
    std::optional<std::string_view> etag,
    std::optional<std::string_view> github_token,
    std::optional<std::string_view> accept,
    size_t max_bytes,
    bool metadata_only,
    std::optional<std::string_view> gitlab_token) const {
  auto valid = validate_url(raw_url);
  if (!valid) return std::unexpected(valid.error());
  std::string current = *valid;
  std::string initial_host = to_lower_ascii(get_url_host(current));
  bool head = metadata_only;

  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    CurlHandle curl;
    if (!curl.h) return std::unexpected("curl_easy_init failed");

    HeaderState headers;
    std::vector<uint8_t> body;
    BufWriteState wst{&body, metadata_only ? 0 : max_bytes, false};
    if (head) curl_easy_setopt(curl.h, CURLOPT_NOBODY, 1L);
    else if (metadata_only) curl_easy_setopt(curl.h, CURLOPT_RANGE, "0-0");
    SlistGuard slist;
    if (accept && !accept->empty()) slist.append("Accept: " + std::string(*accept));
    if (etag && !etag->empty()) slist.append("If-None-Match: " + std::string(*etag));
    std::string cur_host = to_lower_ascii(get_url_host(current));
    if (github_token && !github_token->empty() && cur_host == "api.github.com") {
      slist.append("Authorization: Bearer " + std::string(*github_token));
    }
    if (gitlab_token && !gitlab_token->empty() && !initial_host.empty() && cur_host == initial_host) {
      slist.append("PRIVATE-TOKEN: " + std::string(*gitlab_token));
    }

    bool allow_local = allow_local_http_;
    curl_easy_setopt(curl.h, CURLOPT_URL, current.c_str());
    curl_easy_setopt(curl.h, CURLOPT_PROTOCOLS_STR, allow_local ? "http,https" : "https");
    curl_easy_setopt(curl.h, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl.h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.h, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl.h, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl.h, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl.h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.h, CURLOPT_OPENSOCKETFUNCTION, ssrf_opensocket_cb);
    curl_easy_setopt(curl.h, CURLOPT_OPENSOCKETDATA, &allow_local);
    curl_easy_setopt(curl.h, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl.h, CURLOPT_HEADERDATA, &headers);
    curl_easy_setopt(curl.h, CURLOPT_WRITEFUNCTION, buf_write_cb);
    curl_easy_setopt(curl.h, CURLOPT_WRITEDATA, &wst);
    if (slist.list) curl_easy_setopt(curl.h, CURLOPT_HTTPHEADER, slist.list);

    CURLcode res = curl_easy_perform(curl.h);
    // For a GET fallback, stop on the first body chunk even if Range was ignored.
    if (metadata_only && wst.exceeded && res == CURLE_WRITE_ERROR) res = CURLE_OK;
    else if (wst.exceeded) return std::unexpected("response exceeded byte limit fetching " + current);
    if (res != CURLE_OK) {
      return std::unexpected("network error fetching " + current + ": " + curl_easy_strerror(res));
    }

    long status = 0;
    curl_easy_getinfo(curl.h, CURLINFO_RESPONSE_CODE, &status);
    if (head && (status == 405 || status == 501 ||
                 (status == 200 && !headers.etag && !headers.last_modified))) {
      head = false;
      --hop;
      continue;
    }
    if (status == 304) {
      return FetchResult{.not_modified = true, .final_url = current};
    }
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      if (!headers.location) return std::unexpected("redirect missing Location header");
      auto next = resolve_relative_url(current, *headers.location);
      if (!next) return std::unexpected(next.error());
      auto next_ok = validate_url(*next);
      if (!next_ok) return std::unexpected(next_ok.error());
      current = *next_ok;
      continue;
    }
    if (status < 200 || status >= 300) {
      if ((status == 403 || status == 429) && headers.ratelimit_remaining && *headers.ratelimit_remaining == "0") {
        bool is_github = (get_url_host(current) == "api.github.com");
        std::string msg = is_github ? "GitHub API rate limit reached" : "API rate limit reached";
        std::string detail;
        if (headers.ratelimit_reset) {
          int64_t now = static_cast<int64_t>(std::time(nullptr));
          int64_t wait_min = (*headers.ratelimit_reset > now) ? ((*headers.ratelimit_reset - now + 59) / 60) : 1;
          detail = "resets in " + std::to_string(wait_min) + "m";
        }
        if (is_github) {
          if (!detail.empty()) detail += "; ";
          detail += "set GITHUB_TOKEN to raise limit";
        }
        if (!detail.empty()) msg += " (" + detail + ")";
        return std::unexpected(std::move(msg));
      }
      return std::unexpected("HTTP " + std::to_string(status) + " fetching " + current);
    }

    return FetchResult{
        .not_modified = false,
        .body = std::move(body),
        .etag = std::move(headers.etag),
        .final_url = current,
        .last_modified = std::move(headers.last_modified),
    };
  }
  return std::unexpected("too many redirects fetching " + std::string(raw_url));
}

std::expected<std::optional<std::vector<uint8_t>>, std::string>
HttpClient::get_range(std::string_view raw_url, uint64_t start, uint64_t end_inclusive) const {
  if (end_inclusive < start) return std::unexpected("invalid byte range");
  uint64_t expected_len = end_inclusive - start + 1;
  if (expected_len > 64ULL * 1024ULL * 1024ULL) return std::unexpected("range request too large");

  auto valid = validate_url(raw_url);
  if (!valid) return std::unexpected(valid.error());
  std::string current = *valid;
  std::string range_hdr = "Range: bytes=" + std::to_string(start) + "-" + std::to_string(end_inclusive);

  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    CurlHandle curl;
    if (!curl.h) return std::unexpected("curl_easy_init failed");

    HeaderState headers;
    std::vector<uint8_t> body;
    body.reserve(static_cast<size_t>(expected_len));
    BufWriteState wst{&body, static_cast<size_t>(expected_len), false};
    SlistGuard slist;
    slist.append(range_hdr);

    bool allow_local = allow_local_http_;
    curl_easy_setopt(curl.h, CURLOPT_URL, current.c_str());
    curl_easy_setopt(curl.h, CURLOPT_PROTOCOLS_STR, allow_local ? "http,https" : "https");
    curl_easy_setopt(curl.h, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl.h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.h, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl.h, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(curl.h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.h, CURLOPT_OPENSOCKETFUNCTION, ssrf_opensocket_cb);
    curl_easy_setopt(curl.h, CURLOPT_OPENSOCKETDATA, &allow_local);
    curl_easy_setopt(curl.h, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl.h, CURLOPT_HEADERDATA, &headers);
    curl_easy_setopt(curl.h, CURLOPT_WRITEFUNCTION, buf_write_cb);
    curl_easy_setopt(curl.h, CURLOPT_WRITEDATA, &wst);
    curl_easy_setopt(curl.h, CURLOPT_HTTPHEADER, slist.list);

    CURLcode res = curl_easy_perform(curl.h);
    long status = 0;
    curl_easy_getinfo(curl.h, CURLINFO_RESPONSE_CODE, &status);
    if (status == 200) return std::optional<std::vector<uint8_t>>{std::nullopt};
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      if (!headers.location) return std::unexpected("redirect missing Location header");
      auto next = resolve_relative_url(current, *headers.location);
      if (!next) return std::unexpected(next.error());
      auto next_ok = validate_url(*next);
      if (!next_ok) return std::unexpected(next_ok.error());
      current = *next_ok;
      continue;
    }
    if (res != CURLE_OK) {
      return std::unexpected("network error for range request: " + std::string(curl_easy_strerror(res)));
    }
    if (status != 206 || body.size() != expected_len) {
      return std::unexpected("unexpected HTTP " + std::to_string(status) + " or length for range request");
    }
    return std::optional<std::vector<uint8_t>>{std::move(body)};
  }
  return std::unexpected("too many redirects on range request");
}

std::expected<DownloadSummary, std::string> HttpClient::download_to_file(
    std::string_view raw_url,
    const fs::path& dest_path,
    uint64_t max_bytes,
    const ProgressCallback& on_progress) const {
  auto valid = validate_url(raw_url);
  if (!valid) return std::unexpected(valid.error());
  std::string current = *valid;

  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    CurlHandle curl;
    if (!curl.h) return std::unexpected("curl_easy_init failed");

    std::ofstream out(dest_path, std::ios::binary | std::ios::trunc);
    if (!out) return std::unexpected("failed to open temp download file " + dest_path.string());

    EVP_MD_CTX* sha256_ctx = EVP_MD_CTX_new();
    EVP_MD_CTX* sha1_ctx = EVP_MD_CTX_new();
    EVP_MD_CTX* sha512_ctx = EVP_MD_CTX_new();
    if (!sha256_ctx || !sha1_ctx || !sha512_ctx) {
      if (sha256_ctx) EVP_MD_CTX_free(sha256_ctx);
      if (sha1_ctx) EVP_MD_CTX_free(sha1_ctx);
      if (sha512_ctx) EVP_MD_CTX_free(sha512_ctx);
      return std::unexpected("failed to initialize digest context");
    }
    EVP_DigestInit_ex(sha256_ctx, EVP_sha256(), nullptr);
    EVP_DigestInit_ex(sha1_ctx, EVP_sha1(), nullptr);
    EVP_DigestInit_ex(sha512_ctx, EVP_sha512(), nullptr);

    HeaderState headers;
    FileWriteState wst{&out, sha256_ctx, sha1_ctx, sha512_ctx, 0, max_bytes, false, false, &headers, &on_progress};

    bool allow_local = allow_local_http_;
    curl_easy_setopt(curl.h, CURLOPT_URL, current.c_str());
    curl_easy_setopt(curl.h, CURLOPT_PROTOCOLS_STR, allow_local ? "http,https" : "https");
    curl_easy_setopt(curl.h, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(curl.h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.h, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl.h, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl.h, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(curl.h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.h, CURLOPT_OPENSOCKETFUNCTION, ssrf_opensocket_cb);
    curl_easy_setopt(curl.h, CURLOPT_OPENSOCKETDATA, &allow_local);
    curl_easy_setopt(curl.h, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl.h, CURLOPT_HEADERDATA, &headers);
    curl_easy_setopt(curl.h, CURLOPT_WRITEFUNCTION, file_write_cb);
    curl_easy_setopt(curl.h, CURLOPT_WRITEDATA, &wst);

    CURLcode res = curl_easy_perform(curl.h);
    out.flush();
    out.close();

    long status = 0;
    curl_easy_getinfo(curl.h, CURLINFO_RESPONSE_CODE, &status);

    uint8_t d256[EVP_MAX_MD_SIZE], d1[EVP_MAX_MD_SIZE], d512[EVP_MAX_MD_SIZE];
    unsigned int l256 = 0, l1 = 0, l512 = 0;
    EVP_DigestFinal_ex(sha256_ctx, d256, &l256);
    EVP_DigestFinal_ex(sha1_ctx, d1, &l1);
    EVP_DigestFinal_ex(sha512_ctx, d512, &l512);
    EVP_MD_CTX_free(sha256_ctx);
    EVP_MD_CTX_free(sha1_ctx);
    EVP_MD_CTX_free(sha512_ctx);

    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      if (!headers.location) return std::unexpected("redirect missing Location header");
      auto next = resolve_relative_url(current, *headers.location);
      if (!next) return std::unexpected(next.error());
      auto next_ok = validate_url(*next);
      if (!next_ok) return std::unexpected(next_ok.error());
      current = *next_ok;
      continue;
    }

    if (wst.exceeded) return std::unexpected("download exceeded maximum byte limit");
    if (wst.io_err || !out) return std::unexpected("disk write error during download");
    if (res != CURLE_OK) {
      return std::unexpected("download failed for " + current + ": " + curl_easy_strerror(res));
    }
    if (status != 200) {
      return std::unexpected("HTTP " + std::to_string(status) + " downloading " + current);
    }

    return DownloadSummary{
        .bytes = wst.written,
        .sha256 = hex_encode(std::span<const uint8_t>(d256, l256)),
        .sha1 = hex_encode(std::span<const uint8_t>(d1, l1)),
        .sha512 = hex_encode(std::span<const uint8_t>(d512, l512)),
        .final_url = current,
        .etag = std::move(headers.etag),
    };
  }
  return std::unexpected("too many redirects downloading " + std::string(raw_url));
}

TokenStore load_stored_tokens(const Paths& paths) {
  TokenStore out;
  std::error_code ec;
  fs::path p = paths.tokens_path();
  auto st = fs::symlink_status(p, ec);
  if (ec || !fs::is_regular_file(st)) return out;
  uint64_t sz = fs::file_size(p, ec);
  if (ec || sz == 0 || sz > 64 * 1024) return out;
  std::ifstream in(p);
  if (!in) return out;
  std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  auto parsed = Json::parse(raw);
  if (!parsed || !parsed->is_object()) return out;
  if (auto gh = parsed->get_string("github"); gh) {
    std::string t = trim_ascii(*gh);
    if (!t.empty() && t.find_first_of("\r\n\0") == std::string::npos) out.github = std::move(t);
  }
  if (auto gl = parsed->get_string("gitlab"); gl) {
    std::string t = trim_ascii(*gl);
    if (!t.empty() && t.find_first_of("\r\n\0") == std::string::npos) out.gitlab = std::move(t);
  }
  return out;
}

std::expected<void, std::string> save_stored_tokens(const Paths& paths, const TokenStore& tokens) {
  auto clean = [](const std::optional<std::string>& raw) -> std::expected<std::optional<std::string>, std::string> {
    if (!raw) return std::optional<std::string>{std::nullopt};
    std::string t = trim_ascii(*raw);
    if (t.empty()) return std::optional<std::string>{std::nullopt};
    if (t.find_first_of("\r\n\0") != std::string::npos) {
      return std::unexpected("token contains invalid control characters");
    }
    return std::optional<std::string>{std::move(t)};
  };
  auto gh = clean(tokens.github);
  if (!gh) return std::unexpected(gh.error());
  auto gl = clean(tokens.gitlab);
  if (!gl) return std::unexpected(gl.error());

  fs::path p = paths.tokens_path();
  std::error_code ec;
  if (!*gh && !*gl) {
    if (fs::is_regular_file(fs::symlink_status(p, ec))) fs::remove(p, ec);
    return {};
  }
  fs::create_directories(paths.config_dir, ec);
  if (ec) return std::unexpected("failed to create config directory: " + ec.message());
  (void)set_file_mode(paths.config_dir, 0700);
  Json obj = Json::object();
  if (*gh) obj["github"] = **gh;
  if (*gl) obj["gitlab"] = **gl;
  std::string dumped = obj.dump() + "\n";
  return atomic_write_bytes(
      p,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(dumped.data()), dumped.size()),
      0600, true);
}

std::optional<std::string> discover_github_token(const Paths* paths) {
  for (const char* key : {"GITHUB_TOKEN", "GH_TOKEN"}) {
    if (const char* v = std::getenv(key); v && *v != '\0') {
      std::string t = trim_ascii(v);
      if (!t.empty()) return t;
    }
  }
  if (paths) {
    if (auto stored = load_stored_tokens(*paths).github; stored) return stored;
  }
  return std::nullopt;
}

std::optional<std::string> discover_gitlab_token(const Paths* paths) {
  for (const char* key : {"GITLAB_TOKEN", "GL_TOKEN"}) {
    if (const char* v = std::getenv(key); v && *v != '\0') {
      std::string t = trim_ascii(v);
      if (!t.empty()) return t;
    }
  }
  if (paths) {
    if (auto stored = load_stored_tokens(*paths).gitlab; stored) return stored;
  }
  return std::nullopt;
}

} // namespace capsule
