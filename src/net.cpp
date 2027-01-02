#include "net.hpp"
#include "install.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <charconv>
#include <chrono>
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
#include <sys/statvfs.h>
#include <thread>
#include <utility>

namespace capsule {

namespace {

constexpr int kMaxRedirects = 5;
constexpr const char* kUserAgent = "capsule/" CAPSULE_VERSION;

std::atomic<bool> g_net_cancel{false};

int cancel_xferinfo_cb(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  return g_net_cancel.load(std::memory_order_relaxed) ? 1 : 0;
}

bool is_transient_curl_error(CURLcode rc) {
  switch (rc) {
    case CURLE_OPERATION_TIMEDOUT:
    case CURLE_RECV_ERROR:
    case CURLE_SEND_ERROR:
    case CURLE_COULDNT_CONNECT:
    case CURLE_GOT_NOTHING:
    case CURLE_PARTIAL_FILE:
    case CURLE_HTTP2:
    case CURLE_HTTP2_STREAM:
      return true;
    default:
      return false;
  }
}

bool is_transient_http_status(long status) {
  return status == 502 || status == 503 || status == 504 || status == 408;
}

bool sleep_backoff_ms(int ms) {
  int slept = 0;
  while (slept < ms) {
    if (g_net_cancel.load(std::memory_order_relaxed)) return false;
    int step = std::min(50, ms - slept);
    std::this_thread::sleep_for(std::chrono::milliseconds(step));
    slept += step;
  }
  return !g_net_cancel.load(std::memory_order_relaxed);
}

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
  std::optional<std::string> content_range;
  std::optional<uint64_t> content_length;
  std::optional<std::string> ratelimit_remaining;
  std::optional<int64_t> ratelimit_reset;
  std::optional<int64_t> retry_after_sec;
};

bool is_strong_etag(std::string_view etag) {
  std::string t = trim_ascii(etag);
  return !t.empty() && !t.starts_with("W/") && !t.starts_with("w/");
}

struct ParsedContentRange {
  uint64_t start = 0;
  uint64_t end = 0;
  std::optional<uint64_t> total;
};

std::optional<ParsedContentRange> parse_content_range(std::string_view cr) {
  std::string low = to_lower_ascii(trim_ascii(cr));
  if (!low.starts_with("bytes ")) return std::nullopt;
  std::string_view rest = std::string_view(low).substr(6);
  while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.front()))) rest.remove_prefix(1);
  size_t dash = rest.find('-');
  size_t slash = rest.find('/');
  if (dash == std::string_view::npos || slash == std::string_view::npos || dash == 0 || slash <= dash + 1) {
    return std::nullopt;
  }
  std::string_view s_sv = rest.substr(0, dash);
  std::string_view e_sv = rest.substr(dash + 1, slash - (dash + 1));
  std::string_view t_sv = rest.substr(slash + 1);
  if (t_sv.empty()) return std::nullopt;
  ParsedContentRange out;
  auto r1 = std::from_chars(s_sv.data(), s_sv.data() + s_sv.size(), out.start);
  auto r2 = std::from_chars(e_sv.data(), e_sv.data() + e_sv.size(), out.end);
  if (r1.ec != std::errc{} || r1.ptr != s_sv.data() + s_sv.size() ||
      r2.ec != std::errc{} || r2.ptr != e_sv.data() + e_sv.size() ||
      out.end < out.start) {
    return std::nullopt;
  }
  if (t_sv != "*") {
    uint64_t tv = 0;
    auto r3 = std::from_chars(t_sv.data(), t_sv.data() + t_sv.size(), tv);
    if (r3.ec != std::errc{} || r3.ptr != t_sv.data() + t_sv.size() || tv == 0 || out.end >= tv) {
      return std::nullopt;
    }
    out.total = tv;
  }
  return out;
}

bool is_retryable_http_status(long status, const HeaderState& headers) {
  if (is_transient_http_status(status)) return true;
  if (status == 429) {
    if (headers.ratelimit_remaining && *headers.ratelimit_remaining == "0") return false;
    if (headers.retry_after_sec && *headers.retry_after_sec > 10) return false;
    return true;
  }
  return false;
}

int retry_delay_ms(long status, const HeaderState& headers, int default_ms) {
  if (status == 429 && headers.retry_after_sec) {
    int64_t ms = std::clamp<int64_t>(*headers.retry_after_sec * 1000, 500, 10000);
    return static_cast<int>(ms);
  }
  return default_ms;
}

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
    else if (key == "content-range" && !val.empty()) st->content_range = val;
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
    } else if (key == "retry-after" && !val.empty()) {
      try {
        int64_t ra = std::stoll(val);
        if (ra >= 0) st->retry_after_sec = ra;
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
  uint64_t total_expected = 0;
  bool exceeded = false;
  bool io_err = false;
  bool discard_body = false;
  bool range_mismatch = false;
  const HeaderState* headers = nullptr;
  const ProgressCallback* on_progress = nullptr;
};

size_t file_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  size_t n = size * nmemb;
  auto* st = static_cast<FileWriteState*>(userdata);
  if (st->discard_body) return n;
  if (st->written + n > st->max_bytes) {
    st->exceeded = true;
    return 0;
  }
  st->file->write(ptr, static_cast<std::streamsize>(n));
  if (!(*st->file)) {
    st->io_err = true;
    return 0;
  }
  if (st->sha256) EVP_DigestUpdate(st->sha256, ptr, n);
  if (st->sha1) EVP_DigestUpdate(st->sha1, ptr, n);
  if (st->sha512) EVP_DigestUpdate(st->sha512, ptr, n);
  st->written += n;
  if (st->on_progress && *st->on_progress) {
    std::optional<uint64_t> tot;
    if (st->total_expected > 0) tot = st->total_expected;
    else if (st->headers && st->headers->content_length) tot = st->headers->content_length;
    (*st->on_progress)(st->written, tot);
  }
  return n;
}

struct SlistGuard {
  curl_slist* list = nullptr;
  ~SlistGuard() {
    if (list) curl_slist_free_all(list);
  }
  void append(const std::string& s) { list = curl_slist_append(list, s.c_str()); }
};

struct ValidatedUrl {
  std::string normalized;
  std::string resolve_entry;
};

std::expected<ValidatedUrl, std::string> validate_and_resolve_url(
    std::string_view raw_url,
    bool allow_local_http,
    std::function<std::optional<std::string>(const std::string&)> lookup_cache = nullptr,
    std::function<void(const std::string&, const std::string&)> store_cache = nullptr) {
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

  in_addr ip4{};
  if (inet_pton(AF_INET, h.c_str(), &ip4) == 1) {
    uint32_t host_ip = ntohl(ip4.s_addr);
    if (is_disallowed_ipv4(host_ip) && !(allow_local_http && is_loopback_ipv4(host_ip))) {
      return std::unexpected("refusing connection to non-public IPv4 address " + h);
    }
    return ValidatedUrl{.normalized = normalized.value_or(copy), .resolve_entry = {}};
  }
  in6_addr ip6{};
  if (inet_pton(AF_INET6, h.c_str(), &ip6) == 1) {
    if (is_disallowed_ipv6(ip6) && !(allow_local_http && IN6_IS_ADDR_LOOPBACK(&ip6))) {
      return std::unexpected("refusing connection to non-public IPv6 address " + h);
    }
    return ValidatedUrl{.normalized = normalized.value_or(copy), .resolve_entry = {}};
  }

  std::string hlow = to_lower_ascii(h);
  if (hlow == "localhost" || hlow.ends_with(".local") || hlow.ends_with(".internal")) {
    if (!allow_local_http) return std::unexpected("refusing connection to local hostname '" + h + "'");
    return ValidatedUrl{.normalized = normalized.value_or(copy), .resolve_entry = {}};
  }

  std::string port_str = port.value_or(sch == "https" ? "443" : "80");
  std::string cache_key = hlow + ":" + port_str;
  if (lookup_cache) {
    if (auto hit = lookup_cache(cache_key); hit) {
      return ValidatedUrl{.normalized = normalized.value_or(copy), .resolve_entry = std::move(*hit)};
    }
  }

  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  int gai = ::getaddrinfo(h.c_str(), port_str.c_str(), &hints, &res);
  if (gai != 0 || !res) {
    return std::unexpected("DNS resolution failed for " + h + ": " + gai_strerror(gai));
  }
  std::vector<std::string> ips;
  for (addrinfo* cur = res; cur != nullptr; cur = cur->ai_next) {
    if (!is_allowed_sockaddr(cur->ai_addr, allow_local_http)) {
      ::freeaddrinfo(res);
      return std::unexpected("host '" + h + "' resolved to disallowed private/local IP");
    }
    char ipbuf[INET6_ADDRSTRLEN]{};
    if (cur->ai_addr->sa_family == AF_INET) {
      const auto* sin = reinterpret_cast<const sockaddr_in*>(cur->ai_addr);
      if (inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf))) ips.emplace_back(ipbuf);
    } else if (cur->ai_addr->sa_family == AF_INET6) {
      const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(cur->ai_addr);
      if (inet_ntop(AF_INET6, &sin6->sin6_addr, ipbuf, sizeof(ipbuf))) {
        ips.emplace_back("[" + std::string(ipbuf) + "]");
      }
    }
  }
  ::freeaddrinfo(res);
  if (ips.empty()) return std::unexpected("host '" + h + "' returned no IP addresses");
  std::string entry = h + ":" + port_str + ":";
  for (size_t i = 0; i < ips.size() && i < 8; ++i) {
    if (i > 0) entry.push_back(',');
    entry += ips[i];
  }
  if (store_cache) store_cache(cache_key, entry);
  return ValidatedUrl{.normalized = normalized.value_or(copy), .resolve_entry = std::move(entry)};
}

void apply_common_curl_opts(CURL* h, bool& allow_local, const std::string& url,
                            const SlistGuard& resolve_list) {
  curl_easy_reset(h);
  curl_easy_setopt(h, CURLOPT_URL, url.c_str());
  curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, allow_local ? "http,https" : "https");
  curl_easy_setopt(h, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
  curl_easy_setopt(h, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
  curl_easy_setopt(h, CURLOPT_USERAGENT, kUserAgent);
  curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(h, CURLOPT_OPENSOCKETFUNCTION, ssrf_opensocket_cb);
  curl_easy_setopt(h, CURLOPT_OPENSOCKETDATA, &allow_local);
  curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, cancel_xferinfo_cb);
  if (resolve_list.list) curl_easy_setopt(h, CURLOPT_RESOLVE, resolve_list.list);
}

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

void request_net_cancel() { g_net_cancel.store(true, std::memory_order_relaxed); }
void clear_net_cancel() { g_net_cancel.store(false, std::memory_order_relaxed); }
bool is_net_cancelled() { return g_net_cancel.load(std::memory_order_relaxed); }

std::expected<void, std::string> check_free_disk_space(const fs::path& dir, uint64_t required_bytes) {
  std::error_code ec;
  fs::path probe = dir;
  while (!probe.empty() && !fs::exists(probe, ec)) {
    fs::path parent = probe.parent_path();
    if (parent == probe) break;
    probe = parent;
  }
  if (probe.empty()) return {};
  struct statvfs sv{};
  if (::statvfs(probe.c_str(), &sv) != 0) return {};
  uint64_t avail = static_cast<uint64_t>(sv.f_bavail) * static_cast<uint64_t>(sv.f_frsize);
  if (avail < required_bytes) {
    return std::unexpected("insufficient disk space on " + probe.string() + " (need " +
                           std::to_string((required_bytes + 1048575ULL) / 1048576ULL) + " MiB, have " +
                           std::to_string(avail / 1048576ULL) + " MiB)");
  }
  return {};
}

HttpClient::HttpClient(bool allow_local_http) : allow_local_http_(allow_local_http) {
  ensure_curl_global_init();
}

HttpClient::~HttpClient() {
  if (curl_handle_) {
    curl_easy_cleanup(static_cast<CURL*>(curl_handle_));
    curl_handle_ = nullptr;
  }
}

HttpClient::HttpClient(HttpClient&& other) noexcept
    : allow_local_http_(other.allow_local_http_),
      curl_handle_(std::exchange(other.curl_handle_, nullptr)),
      dns_cache_(std::move(other.dns_cache_)) {}

HttpClient& HttpClient::operator=(HttpClient&& other) noexcept {
  if (this != &other) {
    if (curl_handle_) curl_easy_cleanup(static_cast<CURL*>(curl_handle_));
    allow_local_http_ = other.allow_local_http_;
    curl_handle_ = std::exchange(other.curl_handle_, nullptr);
    dns_cache_ = std::move(other.dns_cache_);
  }
  return *this;
}

void* HttpClient::acquire_easy_handle() const {
  if (!curl_handle_) {
    ensure_curl_global_init();
    curl_handle_ = curl_easy_init();
  }
  return curl_handle_;
}

std::expected<std::string, std::string> validate_url_policy(std::string_view raw_url,
                                                            bool allow_local_http) {
  auto v = validate_and_resolve_url(raw_url, allow_local_http);
  if (!v) return std::unexpected(v.error());
  return std::move(v->normalized);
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
    std::optional<std::string_view> gitlab_token,
    std::optional<std::string_view> gitlab_token_host) const {
  auto lookup_dns = [&](const std::string& key) -> std::optional<std::string> {
    auto it = dns_cache_.find(key);
    if (it != dns_cache_.end() && std::chrono::steady_clock::now() < it->second.expires_at) {
      return it->second.resolve_entry;
    }
    return std::nullopt;
  };
  auto store_dns = [&](const std::string& key, const std::string& val) {
    if (dns_cache_.size() >= 64) dns_cache_.clear();
    dns_cache_[key] = DnsCacheEntry{val, std::chrono::steady_clock::now() + std::chrono::seconds(60)};
  };
  auto valid = validate_and_resolve_url(raw_url, allow_local_http_, lookup_dns, store_dns);
  if (!valid) return std::unexpected(valid.error());
  ValidatedUrl current = std::move(*valid);
  std::string allowed_gl_host = to_lower_ascii(gitlab_token_host.value_or("gitlab.com"));
  bool head = metadata_only;

  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    if (is_net_cancelled()) return std::unexpected("cancelled by user");
    CURL* h = static_cast<CURL*>(acquire_easy_handle());
    if (!h) return std::unexpected("curl_easy_init failed");

    HeaderState headers;
    std::vector<uint8_t> body;
    BufWriteState wst{&body, metadata_only ? 0 : max_bytes, false};
    SlistGuard slist;
    if (accept && !accept->empty()) slist.append("Accept: " + std::string(*accept));
    if (etag && !etag->empty()) slist.append("If-None-Match: " + std::string(*etag));
    std::string cur_host = to_lower_ascii(get_url_host(current.normalized));
    if (github_token && !github_token->empty() && cur_host == "api.github.com") {
      slist.append("Authorization: Bearer " + std::string(*github_token));
    }
    if (gitlab_token && !gitlab_token->empty() && !allowed_gl_host.empty() && cur_host == allowed_gl_host) {
      slist.append("PRIVATE-TOKEN: " + std::string(*gitlab_token));
    }

    SlistGuard resolve_list;
    if (!current.resolve_entry.empty()) resolve_list.append(current.resolve_entry);

    CURLcode res = CURLE_OK;
    long status = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
      headers = HeaderState{};
      body.clear();
      wst = BufWriteState{&body, metadata_only ? 0 : max_bytes, false};
      bool allow_local = allow_local_http_;
      apply_common_curl_opts(h, allow_local, current.normalized, resolve_list);
      if (head) curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
      else if (metadata_only) curl_easy_setopt(h, CURLOPT_RANGE, "0-0");
      curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
      curl_easy_setopt(h, CURLOPT_TIMEOUT, 60L);
      curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, header_cb);
      curl_easy_setopt(h, CURLOPT_HEADERDATA, &headers);
      curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, buf_write_cb);
      curl_easy_setopt(h, CURLOPT_WRITEDATA, &wst);
      if (slist.list) curl_easy_setopt(h, CURLOPT_HTTPHEADER, slist.list);

      res = curl_easy_perform(h);
      if (res == CURLE_ABORTED_BY_CALLBACK || is_net_cancelled()) {
        return std::unexpected("cancelled by user");
      }
      if (metadata_only && wst.exceeded && res == CURLE_WRITE_ERROR) res = CURLE_OK;
      curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
      if (attempt < 2 && ((res != CURLE_OK && is_transient_curl_error(res)) ||
                          (res == CURLE_OK && is_retryable_http_status(status, headers)))) {
        if (!sleep_backoff_ms(retry_delay_ms(status, headers, attempt == 0 ? 400 : 1200))) {
          return std::unexpected("cancelled by user");
        }
        continue;
      }
      break;
    }

    if (wst.exceeded && !metadata_only) return std::unexpected("response exceeded byte limit fetching " + current.normalized);
    if (res != CURLE_OK) {
      return std::unexpected("network error fetching " + current.normalized + ": " + curl_easy_strerror(res));
    }

    if (head && (status == 400 || status == 403 || status == 405 || status == 501 ||
                 (status == 200 && !headers.etag && !headers.last_modified))) {
      head = false;
      --hop;
      continue;
    }
    if (status == 304) {
      return FetchResult{.not_modified = true, .final_url = current.normalized};
    }
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      if (!headers.location) return std::unexpected("redirect missing Location header");
      auto next = resolve_relative_url(current.normalized, *headers.location);
      if (!next) return std::unexpected(next.error());
      auto next_ok = validate_and_resolve_url(*next, allow_local_http_, lookup_dns, store_dns);
      if (!next_ok) return std::unexpected(next_ok.error());
      current = std::move(*next_ok);
      continue;
    }
    if (status < 200 || status >= 300) {
      if ((status == 403 || status == 429) && headers.ratelimit_remaining && *headers.ratelimit_remaining == "0") {
        bool is_github = (to_lower_ascii(get_url_host(current.normalized)) == "api.github.com");
        std::string msg = is_github ? "GitHub API rate limit reached" : "API rate limit reached";
        std::string detail;
        if (headers.ratelimit_reset) {
          int64_t now = static_cast<int64_t>(std::time(nullptr));
          int64_t wait_min = (*headers.ratelimit_reset > now) ? ((*headers.ratelimit_reset - now + 59) / 60) : 1;
          detail = "resets in " + std::to_string(wait_min) + "m";
        }
        if (is_github) {
          if (!detail.empty()) detail += "; ";
          detail += "configure GitHub token in Settings or GITHUB_TOKEN";
        }
        if (!detail.empty()) msg += " (" + detail + ")";
        return std::unexpected(std::move(msg));
      }
      return std::unexpected("HTTP " + std::to_string(status) + " fetching " + current.normalized);
    }

    return FetchResult{
        .not_modified = false,
        .body = std::move(body),
        .etag = std::move(headers.etag),
        .final_url = current.normalized,
        .last_modified = std::move(headers.last_modified),
    };
  }
  return std::unexpected("too many redirects fetching " + std::string(raw_url));
}

std::expected<std::optional<std::vector<uint8_t>>, std::string>
HttpClient::get_range(std::string_view raw_url,
                      uint64_t start,
                      uint64_t end_inclusive,
                      std::string* out_final_url) const {
  if (end_inclusive < start) return std::unexpected("invalid byte range");
  uint64_t expected_len = end_inclusive - start + 1;
  if (expected_len > 64ULL * 1024ULL * 1024ULL) return std::unexpected("range request too large");

  auto lookup_dns = [&](const std::string& key) -> std::optional<std::string> {
    auto it = dns_cache_.find(key);
    if (it != dns_cache_.end() && std::chrono::steady_clock::now() < it->second.expires_at) {
      return it->second.resolve_entry;
    }
    return std::nullopt;
  };
  auto store_dns = [&](const std::string& key, const std::string& val) {
    if (dns_cache_.size() >= 64) dns_cache_.clear();
    dns_cache_[key] = DnsCacheEntry{val, std::chrono::steady_clock::now() + std::chrono::seconds(60)};
  };
  auto valid = validate_and_resolve_url(raw_url, allow_local_http_, lookup_dns, store_dns);
  if (!valid) return std::unexpected(valid.error());
  ValidatedUrl current = std::move(*valid);
  std::string range_hdr = "Range: bytes=" + std::to_string(start) + "-" + std::to_string(end_inclusive);

  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    if (is_net_cancelled()) return std::unexpected("cancelled by user");
    CURL* h = static_cast<CURL*>(acquire_easy_handle());
    if (!h) return std::unexpected("curl_easy_init failed");

    HeaderState headers;
    std::vector<uint8_t> body;
    SlistGuard slist;
    slist.append(range_hdr);
    SlistGuard resolve_list;
    if (!current.resolve_entry.empty()) resolve_list.append(current.resolve_entry);

    CURLcode res = CURLE_OK;
    long status = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
      headers = HeaderState{};
      body.clear();
      body.reserve(static_cast<size_t>(expected_len));
      BufWriteState wst{&body, static_cast<size_t>(expected_len), false};
      bool allow_local = allow_local_http_;
      apply_common_curl_opts(h, allow_local, current.normalized, resolve_list);
      curl_easy_setopt(h, CURLOPT_TIMEOUT, 120L);
      curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, header_cb);
      curl_easy_setopt(h, CURLOPT_HEADERDATA, &headers);
      curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, buf_write_cb);
      curl_easy_setopt(h, CURLOPT_WRITEDATA, &wst);
      curl_easy_setopt(h, CURLOPT_HTTPHEADER, slist.list);

      res = curl_easy_perform(h);
      if (res == CURLE_ABORTED_BY_CALLBACK || is_net_cancelled()) {
        return std::unexpected("cancelled by user");
      }
      curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
      if (attempt < 2 && ((res != CURLE_OK && is_transient_curl_error(res)) ||
                          (res == CURLE_OK && is_retryable_http_status(status, headers)))) {
        if (!sleep_backoff_ms(retry_delay_ms(status, headers, attempt == 0 ? 400 : 1200))) {
          return std::unexpected("cancelled by user");
        }
        continue;
      }
      break;
    }

    if (status == 200) return std::optional<std::vector<uint8_t>>{std::nullopt};
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      if (!headers.location) return std::unexpected("redirect missing Location header");
      auto next = resolve_relative_url(current.normalized, *headers.location);
      if (!next) return std::unexpected(next.error());
      auto next_ok = validate_and_resolve_url(*next, allow_local_http_, lookup_dns, store_dns);
      if (!next_ok) return std::unexpected(next_ok.error());
      current = std::move(*next_ok);
      continue;
    }
    if (res != CURLE_OK) {
      return std::unexpected("network error for range request: " + std::string(curl_easy_strerror(res)));
    }
    if (status != 206 || body.size() != expected_len) {
      return std::unexpected("unexpected HTTP " + std::to_string(status) + " or length for range request");
    }
    if (out_final_url) *out_final_url = current.normalized;
    return std::optional<std::vector<uint8_t>>{std::move(body)};
  }
  return std::unexpected("too many redirects on range request");
}

std::expected<DownloadSummary, std::string> HttpClient::download_to_file(
    std::string_view raw_url,
    const fs::path& dest_path,
    uint64_t max_bytes,
    const ProgressCallback& on_progress,
    uint32_t hash_flags) const {
  auto lookup_dns = [&](const std::string& key) -> std::optional<std::string> {
    auto it = dns_cache_.find(key);
    if (it != dns_cache_.end() && std::chrono::steady_clock::now() < it->second.expires_at) {
      return it->second.resolve_entry;
    }
    return std::nullopt;
  };
  auto store_dns = [&](const std::string& key, const std::string& val) {
    if (dns_cache_.size() >= 64) dns_cache_.clear();
    dns_cache_[key] = DnsCacheEntry{val, std::chrono::steady_clock::now() + std::chrono::seconds(60)};
  };
  auto valid = validate_and_resolve_url(raw_url, allow_local_http_, lookup_dns, store_dns);
  if (!valid) return std::unexpected(valid.error());
  ValidatedUrl current = std::move(*valid);

  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    if (is_net_cancelled()) return std::unexpected("cancelled by user");
    CURL* h = static_cast<CURL*>(acquire_easy_handle());
    if (!h) return std::unexpected("curl_easy_init failed");

    bool need_256 = (hash_flags & kHashSha256) != 0;
    bool need_1 = (hash_flags & kHashSha1) != 0;
    bool need_512 = (hash_flags & kHashSha512) != 0;

    struct HashCtxGuard {
      EVP_MD_CTX* s256 = nullptr;
      EVP_MD_CTX* s1 = nullptr;
      EVP_MD_CTX* s512 = nullptr;
      ~HashCtxGuard() {
        if (s256) EVP_MD_CTX_free(s256);
        if (s1) EVP_MD_CTX_free(s1);
        if (s512) EVP_MD_CTX_free(s512);
      }
      bool reset(bool n256, bool n1, bool n512) {
        if (n256) {
          if (!s256) s256 = EVP_MD_CTX_new();
          if (!s256 || EVP_DigestInit_ex(s256, EVP_sha256(), nullptr) != 1) return false;
        }
        if (n1) {
          if (!s1) s1 = EVP_MD_CTX_new();
          if (!s1 || EVP_DigestInit_ex(s1, EVP_sha1(), nullptr) != 1) return false;
        }
        if (n512) {
          if (!s512) s512 = EVP_MD_CTX_new();
          if (!s512 || EVP_DigestInit_ex(s512, EVP_sha512(), nullptr) != 1) return false;
        }
        return true;
      }
    } ctx;

    if (!ctx.reset(need_256, need_1, need_512)) {
      return std::unexpected("failed to initialize digest context");
    }

    SlistGuard resolve_list;
    if (!current.resolve_entry.empty()) resolve_list.append(current.resolve_entry);

    uint64_t written_total = 0;
    uint64_t total_expected = 0;
    std::optional<std::string> resume_validator;
    bool resume_validator_is_etag = false;
    std::optional<std::string> final_etag;
    std::optional<std::string> final_last_modified;
    bool redirected = false;
    bool restarted_from_416 = false;
    std::optional<std::string> redirect_loc;

    for (int attempt = 0; attempt < 4; ++attempt) {
      if (is_net_cancelled()) return std::unexpected("cancelled by user");
      bool resuming = (attempt > 0 && written_total > 0 && resume_validator.has_value());
      if (!resuming && written_total > 0) {
        written_total = 0;
        total_expected = 0;
        if (!ctx.reset(need_256, need_1, need_512)) {
          return std::unexpected("failed to reset download digest state");
        }
      }
      std::ofstream out;
      if (resuming) {
        out.open(dest_path, std::ios::binary | std::ios::in | std::ios::out);
        if (out) out.seekp(static_cast<std::streamoff>(written_total));
      } else {
        out.open(dest_path, std::ios::binary | std::ios::trunc);
      }
      if (!out) return std::unexpected("failed to open temp download file " + dest_path.string());

      HeaderState headers;
      SlistGuard req_headers;
      if (resuming) {
        req_headers.append("Range: bytes=" + std::to_string(written_total) + "-");
        if (resume_validator) req_headers.append("If-Range: " + *resume_validator);
      }

      FileWriteState wst{&out, ctx.s256, ctx.s1, ctx.s512, written_total, max_bytes,
                         total_expected, false, false, false, false, &headers, &on_progress};
      struct ResumeCheckState {
        FileWriteState* wst = nullptr;
        HeaderState* headers = nullptr;
        HashCtxGuard* ctx = nullptr;
        std::ofstream* out = nullptr;
        const fs::path* dest_path = nullptr;
        bool resuming = false;
        bool checked = false;
        bool need_256 = false;
        bool need_1 = false;
        bool need_512 = false;
        const std::optional<std::string>* resume_validator = nullptr;
        bool validator_is_etag = false;
        CURL* h = nullptr;
      } rchk{&wst, &headers, &ctx, &out, &dest_path, resuming, false, need_256, need_1, need_512,
             &resume_validator, resume_validator_is_etag, h};

      auto smart_write_cb = +[](char* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
        auto* rc = static_cast<ResumeCheckState*>(userdata);
        if (!rc->checked) {
          rc->checked = true;
          long code = 0;
          curl_easy_getinfo(rc->h, CURLINFO_RESPONSE_CODE, &code);
          if (code != 200 && !(rc->resuming && code == 206)) {
            rc->wst->discard_body = true;
            return size * nmemb;
          }
          if (rc->resuming && code == 200) {
            rc->out->close();
            rc->out->open(*rc->dest_path, std::ios::binary | std::ios::trunc);
            if (!(*rc->out)) { rc->wst->io_err = true; return 0; }
            if (!rc->ctx->reset(rc->need_256, rc->need_1, rc->need_512)) { rc->wst->io_err = true; return 0; }
            rc->wst->written = 0;
            rc->wst->total_expected = rc->headers->content_length.value_or(0);
          } else if (rc->resuming && code == 206) {
            if (rc->headers->etag) {
              if (!is_strong_etag(*rc->headers->etag) ||
                  (rc->validator_is_etag && rc->resume_validator && *rc->resume_validator &&
                   *rc->headers->etag != **rc->resume_validator)) {
                rc->wst->range_mismatch = true;
                return 0;
              }
            }
            if (!rc->validator_is_etag && rc->headers->last_modified &&
                rc->resume_validator && *rc->resume_validator &&
                *rc->headers->last_modified != **rc->resume_validator) {
              rc->wst->range_mismatch = true;
              return 0;
            }
            auto cr = rc->headers->content_range ? parse_content_range(*rc->headers->content_range) : std::nullopt;
            if (!cr || !cr->total || cr->start != rc->wst->written ||
                (rc->wst->total_expected > 0 && *cr->total != rc->wst->total_expected) ||
                cr->end + 1 != *cr->total) {
              rc->wst->range_mismatch = true;
              return 0;
            }
            rc->wst->total_expected = *cr->total;
          } else if (!rc->resuming && code == 200 && rc->headers->content_length) {
            rc->wst->total_expected = *rc->headers->content_length;
          }
        }
        return file_write_cb(ptr, size, nmemb, rc->wst);
      };

      bool allow_local = allow_local_http_;
      apply_common_curl_opts(h, allow_local, current.normalized, resolve_list);
      curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1024L);
      curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 60L);
      curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, header_cb);
      curl_easy_setopt(h, CURLOPT_HEADERDATA, &headers);
      curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, smart_write_cb);
      curl_easy_setopt(h, CURLOPT_WRITEDATA, &rchk);
      if (req_headers.list) curl_easy_setopt(h, CURLOPT_HTTPHEADER, req_headers.list);

      CURLcode res = curl_easy_perform(h);
      out.flush();
      out.close();

      if (res == CURLE_ABORTED_BY_CALLBACK || is_net_cancelled()) {
        return std::unexpected("cancelled by user");
      }

      long status = 0;
      curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);

      if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        redirected = true;
        redirect_loc = headers.location;
        break;
      }

      if (resuming && status == 200 && !rchk.checked) {
        std::ofstream trunc_out(dest_path, std::ios::binary | std::ios::trunc);
        if (!trunc_out) return std::unexpected("disk write error truncating download");
        if (!ctx.reset(need_256, need_1, need_512)) {
          return std::unexpected("failed to reset download digest state");
        }
        wst.written = 0;
        wst.total_expected = headers.content_length.value_or(0);
      } else if (resuming && status == 206) {
        if (res == CURLE_OK &&
            (!rchk.checked || (wst.total_expected > 0 && wst.written != wst.total_expected))) {
          wst.range_mismatch = true;
        }
      }

      written_total = wst.written;
      if (!resuming || status == 200) {
        total_expected = wst.total_expected;
        final_etag.reset();
        final_last_modified.reset();
        resume_validator.reset();
        resume_validator_is_etag = false;
        if (headers.etag) {
          final_etag = headers.etag;
          if (is_strong_etag(*headers.etag)) {
            resume_validator = headers.etag;
            resume_validator_is_etag = true;
          }
        }
        if (headers.last_modified) {
          final_last_modified = headers.last_modified;
          if (!headers.etag && !resume_validator) {
            resume_validator = headers.last_modified;
            resume_validator_is_etag = false;
          }
        }
      } else if (wst.total_expected > 0) {
        total_expected = wst.total_expected;
      }

      if (wst.exceeded) return std::unexpected("download exceeded maximum byte limit");
      if (wst.io_err || !out) return std::unexpected("disk write error during download");

      if (((res == CURLE_OK && resuming && status == 416) || (resuming && wst.range_mismatch)) &&
          !restarted_from_416 && attempt < 3) {
        restarted_from_416 = true;
        written_total = 0;
        total_expected = 0;
        resume_validator.reset();
        resume_validator_is_etag = false;
        final_etag.reset();
        final_last_modified.reset();
        if (!ctx.reset(need_256, need_1, need_512)) {
          return std::unexpected("failed to reset download digest state");
        }
        continue;
      }

      if (attempt < 3 && ((res != CURLE_OK && is_transient_curl_error(res)) ||
                          (res == CURLE_OK && is_retryable_http_status(status, headers)))) {
        int base_ms = attempt == 0 ? 500 : (attempt == 1 ? 1500 : 3000);
        if (!sleep_backoff_ms(retry_delay_ms(status, headers, base_ms))) {
          return std::unexpected("cancelled by user");
        }
        continue;
      }

      if (wst.range_mismatch) {
        return std::unexpected("server returned inconsistent partial content (HTTP 206) for " + current.normalized);
      }
      if (res != CURLE_OK) {
        return std::unexpected("download failed for " + current.normalized + ": " + curl_easy_strerror(res));
      }
      if (status != 200 && !(resuming && status == 206)) {
        return std::unexpected("HTTP " + std::to_string(status) + " downloading " + current.normalized);
      }

      DownloadSummary out_sum;
      out_sum.bytes = written_total;
      out_sum.final_url = current.normalized;
      out_sum.etag = std::move(final_etag);
      out_sum.last_modified = std::move(final_last_modified);
      if (ctx.s256) {
        uint8_t d[EVP_MAX_MD_SIZE];
        unsigned int l = 0;
        EVP_DigestFinal_ex(ctx.s256, d, &l);
        out_sum.sha256 = hex_encode(std::span<const uint8_t>(d, l));
      }
      if (ctx.s1) {
        uint8_t d[EVP_MAX_MD_SIZE];
        unsigned int l = 0;
        EVP_DigestFinal_ex(ctx.s1, d, &l);
        out_sum.sha1 = hex_encode(std::span<const uint8_t>(d, l));
      }
      if (ctx.s512) {
        uint8_t d[EVP_MAX_MD_SIZE];
        unsigned int l = 0;
        EVP_DigestFinal_ex(ctx.s512, d, &l);
        out_sum.sha512 = hex_encode(std::span<const uint8_t>(d, l));
      }
      return out_sum;
    }

    if (redirected) {
      if (!redirect_loc) return std::unexpected("redirect missing Location header");
      auto next = resolve_relative_url(current.normalized, *redirect_loc);
      if (!next) return std::unexpected(next.error());
      auto next_ok = validate_and_resolve_url(*next, allow_local_http_, lookup_dns, store_dns);
      if (!next_ok) return std::unexpected(next_ok.error());
      current = std::move(*next_ok);
      continue;
    }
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
  constexpr std::string_view kBadTokenChars("\r\n\0", 3);
  if (auto gh = parsed->get_string("github"); gh) {
    std::string t = trim_ascii(*gh);
    if (!t.empty() && t.find_first_of(kBadTokenChars) == std::string::npos) out.github = std::move(t);
  }
  if (auto gl = parsed->get_string("gitlab"); gl) {
    std::string t = trim_ascii(*gl);
    if (!t.empty() && t.find_first_of(kBadTokenChars) == std::string::npos) out.gitlab = std::move(t);
  }
  return out;
}

std::expected<void, std::string> save_stored_tokens(const Paths& paths, const TokenStore& tokens) {
  auto clean = [](const std::optional<std::string>& raw) -> std::expected<std::optional<std::string>, std::string> {
    if (!raw) return std::optional<std::string>{std::nullopt};
    std::string t = trim_ascii(*raw);
    if (t.empty()) return std::optional<std::string>{std::nullopt};
    if (t.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos) {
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
