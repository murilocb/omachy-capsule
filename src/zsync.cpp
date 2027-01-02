#include "zsync.hpp"
#include "paths.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>
#include <openssl/evp.h>
#include <unordered_map>

namespace capsule {

namespace {

constexpr size_t kMaxZsyncBlocksize = 1024 * 1024;
constexpr uint64_t kMaxRangeBatch = 4ULL * 1024ULL * 1024ULL;

std::optional<std::pair<size_t, size_t>> find_header_end(std::span<const uint8_t> raw) {
  for (size_t i = 0; i + 1 < raw.size(); ++i) {
    if (raw[i] == '\n' && raw[i + 1] == '\n') return std::pair{i, i + 2};
    if (i + 3 < raw.size() && raw[i] == '\r' && raw[i + 1] == '\n' &&
        raw[i + 2] == '\r' && raw[i + 3] == '\n') {
      return std::pair{i, i + 4};
    }
  }
  return std::nullopt;
}

uint32_t read_be_rsum(std::span<const uint8_t> bytes) {
  uint32_t val = 0;
  for (uint8_t b : bytes) val = (val << 8) | b;
  return val;
}

std::optional<ZsyncDownloadReport> try_delta_download(
    const HttpClient& client,
    const ZsyncControl& control,
    const fs::path& seed_path,
    const fs::path& dest_path,
    const ProgressCallback& on_progress) {
  const size_t bs = control.blocksize;
  const size_t num_blocks = control.blocks.size();
  if (num_blocks == 0 || bs == 0) return std::nullopt;

  std::unordered_map<uint32_t, std::vector<size_t>> rsum_map;
  std::array<uint8_t, 8192> bloom{};
  const uint32_t rsum_mask =
      (control.rsum_len >= 4) ? UINT32_MAX : ((1u << (control.rsum_len * 8)) - 1u);
  for (size_t i = 0; i < num_blocks; ++i) {
    uint32_t rv = control.blocks[i].rsum;
    rsum_map[rv].push_back(i);
    uint16_t bidx = static_cast<uint16_t>(rv & 0xFFFFu);
    bloom[bidx >> 3] |= static_cast<uint8_t>(1u << (bidx & 7u));
  }

  std::ifstream seed(seed_path, std::ios::binary);
  if (!seed) return std::nullopt;

  std::vector<std::optional<uint64_t>> matched_seed_off(num_blocks);
  size_t matched_count = 0;
  const size_t chunk_cap = std::max<size_t>(4 * 1024 * 1024, bs * 4);
  std::vector<uint8_t> win(chunk_cap);
  uint64_t buf_file_off = 0;
  size_t carry = 0;
  const uint16_t bs16 = static_cast<uint16_t>(bs);

  auto try_match_window = [&](std::span<const uint8_t> blk_span, uint32_t masked_rsum, uint64_t file_off,
                              std::optional<size_t> tail_avail = std::nullopt) -> bool {
    auto it = rsum_map.find(masked_rsum);
    if (it == rsum_map.end()) return false;
    auto block_allowed = [&](size_t blk_idx) {
      if (matched_seed_off[blk_idx]) return false;
      if (tail_avail) {
        if (blk_idx + 1 != num_blocks) return false;
        uint64_t blk_len = control.length - static_cast<uint64_t>(blk_idx) * bs;
        if (blk_len > *tail_avail) return false;
      }
      return true;
    };
    bool any_unmatched = false;
    for (size_t blk_idx : it->second) {
      if (block_allowed(blk_idx)) { any_unmatched = true; break; }
    }
    if (!any_unmatched) return false;
    auto digest = md4(blk_span);
    bool hit = false;
    for (size_t blk_idx : it->second) {
      if (block_allowed(blk_idx) &&
          std::memcmp(digest.data(), control.blocks[blk_idx].md4_prefix.data(),
                      control.checksum_len) == 0) {
        matched_seed_off[blk_idx] = file_off;
        ++matched_count;
        hit = true;
      }
    }
    return hit;
  };

  while (matched_count < num_blocks) {
    if (is_net_cancelled()) return std::nullopt;
    seed.read(reinterpret_cast<char*>(win.data() + carry),
              static_cast<std::streamsize>(chunk_cap - carry));
    size_t got = static_cast<size_t>(seed.gcount());
    size_t avail = carry + got;
    if (avail == 0) break;

    if (avail >= bs) {
      size_t limit = avail - bs;
      size_t pos = 0;
      uint16_t a = 0;
      uint16_t b = 0;
      bool need_init = true;

      while (pos <= limit && matched_count < num_blocks) {
        if ((pos & 0xFFFFu) == 0 && is_net_cancelled()) return std::nullopt;
        if (need_init) {
          a = 0;
          b = 0;
          const uint8_t* p = win.data() + pos;
          for (size_t i = 0; i < bs; ++i) {
            uint32_t v = p[i];
            a = static_cast<uint16_t>(a + v);
            b = static_cast<uint16_t>(b + static_cast<uint16_t>(bs - i) * v);
          }
          need_init = false;
        }
        uint32_t rv = ((static_cast<uint32_t>(a) << 16) | b) & rsum_mask;
        uint16_t bidx = static_cast<uint16_t>(rv & 0xFFFFu);
        if ((bloom[bidx >> 3] & static_cast<uint8_t>(1u << (bidx & 7u))) != 0) {
          if (try_match_window(std::span<const uint8_t>(win.data() + pos, bs), rv, buf_file_off + pos)) {
            pos += bs;
            need_init = true;
            continue;
          }
        }
        if (pos == limit) {
          ++pos;
          break;
        }
        uint8_t out_b = win[pos];
        uint8_t in_b = win[pos + bs];
        a = static_cast<uint16_t>(a - out_b + in_b);
        b = static_cast<uint16_t>(b - static_cast<uint16_t>(bs16 * out_b) + a);
        ++pos;
      }

      if (got == 0) break;
      size_t consumed = std::min(pos, avail);
      size_t rem = avail - consumed;
      if (rem > 0) std::memmove(win.data(), win.data() + consumed, rem);
      buf_file_off += consumed;
      carry = rem;
    } else {
      std::vector<uint8_t> pad(bs, 0);
      std::memcpy(pad.data(), win.data(), avail);
      uint32_t rv = zsync_rsum(pad, control.rsum_len);
      try_match_window(pad, rv, buf_file_off, avail);
      break;
    }
  }

  if (matched_count * 10 < num_blocks) return std::nullopt;

  std::string range_url = control.target_url;
  uint64_t downloaded_bytes = 0;
  uint64_t reused_bytes = 0;
  std::ofstream dest(dest_path, std::ios::binary | std::ios::trunc);
  if (!dest) return std::nullopt;

  seed.clear();
  EVP_MD_CTX* sha1_ctx = EVP_MD_CTX_new();
  EVP_MD_CTX* sha256_ctx = EVP_MD_CTX_new();
  if (!sha1_ctx || !sha256_ctx) {
    if (sha1_ctx) EVP_MD_CTX_free(sha1_ctx);
    if (sha256_ctx) EVP_MD_CTX_free(sha256_ctx);
    return std::nullopt;
  }
  EVP_DigestInit_ex(sha1_ctx, EVP_sha1(), nullptr);
  EVP_DigestInit_ex(sha256_ctx, EVP_sha256(), nullptr);

  const size_t seed_batch_max = std::max<size_t>(bs, 256 * 1024);
  std::vector<uint8_t> buf(seed_batch_max);
  uint64_t written = 0;
  uint64_t last_reported = 0;
  size_t blk = 0;
  bool ok = true;
  uint64_t seed_pos = UINT64_MAX;

  while (blk < num_blocks) {
    if (is_net_cancelled()) { ok = false; break; }
    if (!matched_seed_off[blk]) {
      size_t end = blk + 1;
      while (end < num_blocks && !matched_seed_off[end] && (end - blk + 1) * bs <= kMaxRangeBatch) ++end;
      uint64_t last = std::min<uint64_t>(end * bs, control.length) - 1;
      auto range = client.get_range(range_url, written, last, &range_url);
      if ((!range || !*range) && range_url != control.target_url && !is_net_cancelled()) {
        range_url = control.target_url;
        range = client.get_range(range_url, written, last, &range_url);
      }
      if (!range || !*range) { ok = false; break; }
      const auto& chunk = **range;
      dest.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
      EVP_DigestUpdate(sha1_ctx, chunk.data(), chunk.size());
      EVP_DigestUpdate(sha256_ctx, chunk.data(), chunk.size());
      downloaded_bytes += chunk.size();
      written += chunk.size();
      blk = end;
    } else {
      uint64_t target_off = *matched_seed_off[blk];
      size_t run_end = blk + 1;
      size_t run_bytes = static_cast<size_t>(std::min<uint64_t>(bs, control.length - written));
      while (run_end < num_blocks && matched_seed_off[run_end] &&
             *matched_seed_off[run_end] == target_off + run_bytes) {
        size_t next_len = static_cast<size_t>(std::min<uint64_t>(bs, control.length - (written + run_bytes)));
        if (run_bytes + next_len > seed_batch_max) break;
        run_bytes += next_len;
        ++run_end;
      }
      if (seed_pos != target_off) {
        seed.seekg(static_cast<std::streamoff>(target_off));
        seed_pos = target_off;
      }
      if (!seed.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(run_bytes))) {
        ok = false;
        break;
      }
      seed_pos += run_bytes;
      dest.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(run_bytes));
      EVP_DigestUpdate(sha1_ctx, buf.data(), run_bytes);
      EVP_DigestUpdate(sha256_ctx, buf.data(), run_bytes);
      written += run_bytes;
      reused_bytes += run_bytes;
      blk = run_end;
    }
    if (!dest) { ok = false; break; }
    if (on_progress && (written == control.length || written - last_reported >= 256 * 1024)) {
      last_reported = written;
      on_progress(written, control.length);
    }
  }
  dest.flush();
  dest.close();

  uint8_t d1[EVP_MAX_MD_SIZE], d256[EVP_MAX_MD_SIZE];
  unsigned int l1 = 0, l256 = 0;
  EVP_DigestFinal_ex(sha1_ctx, d1, &l1);
  EVP_DigestFinal_ex(sha256_ctx, d256, &l256);
  EVP_MD_CTX_free(sha1_ctx);
  EVP_MD_CTX_free(sha256_ctx);

  if (!ok || !dest || written != control.length) return std::nullopt;
  std::string actual_sha1 = hex_encode(std::span<const uint8_t>(d1, l1));
  if (actual_sha1 != control.sha1_hex) return std::nullopt;

  return ZsyncDownloadReport{
      .summary =
          DownloadSummary{
              .bytes = written,
              .sha256 = hex_encode(std::span<const uint8_t>(d256, l256)),
              .sha1 = actual_sha1,
              .final_url = control.target_url,
              .etag = std::nullopt,
          },
      .reused_bytes = reused_bytes,
      .downloaded_bytes = downloaded_bytes,
      .used_delta = true,
  };
}

std::string url_origin(std::string_view url) {
  auto scheme_end = url.find("://");
  if (scheme_end == std::string_view::npos) return {};
  auto host_start = scheme_end + 3;
  auto path_start = url.find_first_of("/?#", host_start);
  std::string_view origin = (path_start == std::string_view::npos) ? url : url.substr(0, path_start);
  return to_lower_ascii(origin);
}

} // namespace

std::string_view zsync_base_url(std::string_view request_url, std::string_view final_url) {
  if (!final_url.empty() &&
      final_url.find('?') == std::string_view::npos &&
      !url_origin(request_url).empty() &&
      url_origin(request_url) == url_origin(final_url)) {
    return final_url;
  }
  return request_url;
}

uint32_t zsync_rsum(std::span<const uint8_t> block, size_t rsum_len) {
  uint16_t a = 0;
  uint16_t b = 0;
  size_t len = block.size();
  for (size_t i = 0; i < len; ++i) {
    uint32_t val = block[i];
    a = static_cast<uint16_t>(a + val);
    b = static_cast<uint16_t>(b + static_cast<uint16_t>(len - i) * val);
  }
  uint32_t full = (static_cast<uint32_t>(a) << 16) | b;
  size_t shift = (4 - std::min<size_t>(rsum_len, 4)) * 8;
  return shift == 32 ? 0 : full & (UINT32_MAX >> shift);
}

std::array<uint8_t, 16> md4(std::span<const uint8_t> input) {
  uint32_t a = 0x67452301u;
  uint32_t b = 0xEFCDAB89u;
  uint32_t c = 0x98BADCFEu;
  uint32_t d = 0x10325476u;

  auto f = [](uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (~x & z); };
  auto g = [](uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (x & z) | (y & z); };
  auto h = [](uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; };

  auto process_block = [&](const uint8_t* blk) {
    uint32_t x[16];
    for (size_t i = 0; i < 16; ++i) {
      const uint8_t* p = blk + i * 4;
      x[i] = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
             (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    }
    uint32_t aa = a, bb = b, cc = c, dd = d;

    for (size_t i : {0u, 4u, 8u, 12u}) {
      a = std::rotl(a + f(b, c, d) + x[i], 3);
      d = std::rotl(d + f(a, b, c) + x[i + 1], 7);
      c = std::rotl(c + f(d, a, b) + x[i + 2], 11);
      b = std::rotl(b + f(c, d, a) + x[i + 3], 19);
    }
    constexpr uint32_t k2 = 0x5A827999u;
    for (size_t i = 0; i < 4; ++i) {
      a = std::rotl(a + g(b, c, d) + x[i] + k2, 3);
      d = std::rotl(d + g(a, b, c) + x[i + 4] + k2, 5);
      c = std::rotl(c + g(d, a, b) + x[i + 8] + k2, 9);
      b = std::rotl(b + g(c, d, a) + x[i + 12] + k2, 13);
    }
    constexpr uint32_t k3 = 0x6ED9EBA1u;
    for (size_t i : {0u, 2u, 1u, 3u}) {
      a = std::rotl(a + h(b, c, d) + x[i] + k3, 3);
      d = std::rotl(d + h(a, b, c) + x[i + 8] + k3, 9);
      c = std::rotl(c + h(d, a, b) + x[i + 4] + k3, 11);
      b = std::rotl(b + h(c, d, a) + x[i + 12] + k3, 15);
    }
    a += aa;
    b += bb;
    c += cc;
    d += dd;
  };

  size_t full_end = input.size() & ~size_t{63};
  for (size_t off = 0; off < full_end; off += 64) {
    process_block(input.data() + off);
  }

  uint8_t tail[128]{};
  size_t rem = input.size() - full_end;
  if (rem > 0) std::memcpy(tail, input.data() + full_end, rem);
  tail[rem] = 0x80u;
  size_t pad_len = (rem < 56) ? 64 : 128;
  uint64_t bit_len = static_cast<uint64_t>(input.size()) * 8ULL;
  for (size_t i = 0; i < 8; ++i) {
    tail[pad_len - 8 + i] = static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu);
  }
  process_block(tail);
  if (pad_len == 128) process_block(tail + 64);

  std::array<uint8_t, 16> out{};
  uint32_t words[4] = {a, b, c, d};
  for (size_t i = 0; i < 4; ++i) {
    out[i * 4 + 0] = static_cast<uint8_t>(words[i] & 0xFFu);
    out[i * 4 + 1] = static_cast<uint8_t>((words[i] >> 8) & 0xFFu);
    out[i * 4 + 2] = static_cast<uint8_t>((words[i] >> 16) & 0xFFu);
    out[i * 4 + 3] = static_cast<uint8_t>((words[i] >> 24) & 0xFFu);
  }
  return out;
}

std::expected<ZsyncControl, std::string> parse_zsync(std::span<const uint8_t> raw,
                                                     std::string_view zsync_url) {
  auto sep = find_header_end(raw);
  if (!sep) return std::unexpected("invalid .zsync control file: missing header terminator");

  std::string_view hdr(reinterpret_cast<const char*>(raw.data()), sep->first);
  ZsyncControl ctrl;
  std::optional<std::string> url_rel;

  size_t pos = 0;
  while (pos <= hdr.size()) {
    size_t nl = hdr.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos) ? hdr.substr(pos) : hdr.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
      std::string key = trim_ascii(line.substr(0, colon));
      std::string val = trim_ascii(line.substr(colon + 1));
      try {
        if (key == "Filename") ctrl.filename = val;
        else if (key == "URL") url_rel = val;
        else if (key == "Length") ctrl.length = std::stoull(val);
        else if (key == "Blocksize") ctrl.blocksize = std::stoull(val);
        else if (key == "SHA-1") ctrl.sha1_hex = to_lower_ascii(val);
        else if (key == "Hash-Lengths") {
          size_t c1 = val.find(',');
          size_t c2 = (c1 == std::string::npos) ? std::string::npos : val.find(',', c1 + 1);
          if (c1 != std::string::npos && c2 != std::string::npos) {
            ctrl.seq_matches = std::stoull(val.substr(0, c1));
            ctrl.rsum_len = std::stoull(val.substr(c1 + 1, c2 - c1 - 1));
            ctrl.checksum_len = std::stoull(val.substr(c2 + 1));
          }
        }
      } catch (...) {
        return std::unexpected("invalid numeric value in .zsync header");
      }
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }

  if (ctrl.length == 0 || ctrl.length > kMaxDownloadBytes) {
    return std::unexpected("zsync Length out of bounds");
  }
  if (ctrl.blocksize < 512 || ctrl.blocksize > kMaxZsyncBlocksize ||
      (ctrl.blocksize & (ctrl.blocksize - 1)) != 0) {
    return std::unexpected("invalid zsync Blocksize");
  }
  if (ctrl.sha1_hex.size() != 40 ||
      !std::all_of(ctrl.sha1_hex.begin(), ctrl.sha1_hex.end(),
                   [](unsigned char c) { return std::isxdigit(c) != 0; })) {
    return std::unexpected("invalid or missing zsync SHA-1");
  }
  if (ctrl.rsum_len == 0 || ctrl.rsum_len > 4 || ctrl.checksum_len == 0 || ctrl.checksum_len > 16) {
    return std::unexpected("invalid zsync Hash-Lengths");
  }

  std::string rel = (url_rel && !url_rel->empty()) ? *url_rel : ctrl.filename.value_or("");
  if (rel.empty()) return std::unexpected("zsync missing URL and Filename");
  auto resolved = resolve_relative_url(zsync_url, rel);
  if (!resolved) return std::unexpected(resolved.error());
  ctrl.target_url = *resolved;

  size_t num_blocks = static_cast<size_t>((ctrl.length + ctrl.blocksize - 1) / ctrl.blocksize);
  size_t entry_size = ctrl.rsum_len + ctrl.checksum_len;
  std::span<const uint8_t> table = raw.subspan(sep->second);
  if (table.size() >= num_blocks * entry_size) {
    ctrl.blocks.reserve(num_blocks);
    for (size_t i = 0; i < num_blocks; ++i) {
      auto entry = table.subspan(i * entry_size, entry_size);
      ZsyncBlockHash bh;
      bh.rsum = read_be_rsum(entry.subspan(0, ctrl.rsum_len));
      bh.md4_prefix.assign(entry.begin() + static_cast<ptrdiff_t>(ctrl.rsum_len), entry.end());
      ctrl.blocks.push_back(std::move(bh));
    }
  }
  return ctrl;
}

std::expected<ZsyncControl, std::string> fetch_zsync_control(const HttpClient& client,
                                                             std::string_view zsync_url) {
  auto res = client.get_bytes(zsync_url, std::nullopt, std::nullopt, std::nullopt, kMaxMetadataBytes);
  if (!res) return std::unexpected(res.error());
  if (res->not_modified) return std::unexpected("unexpected 304 fetching zsync");
  return parse_zsync(res->body, zsync_base_url(zsync_url, res->final_url));
}

std::expected<ZsyncDownloadReport, std::string> download_with_zsync(
    const HttpClient& client,
    const ZsyncControl& control,
    const std::optional<fs::path>& seed_path,
    const fs::path& dest_path,
    const ProgressCallback& on_progress) {
  std::error_code ec;
  if (seed_path && !control.blocks.empty() && fs::is_regular_file(*seed_path, ec)) {
    if (auto delta = try_delta_download(client, control, *seed_path, dest_path, on_progress); delta) {
      return *delta;
    }
    if (is_net_cancelled()) return std::unexpected("cancelled by user");
  }

  auto summary = client.download_to_file(control.target_url, dest_path, kMaxDownloadBytes, on_progress,
                                         kHashSha256 | kHashSha1);
  if (!summary) return std::unexpected(summary.error());
  if (summary->sha1 != control.sha1_hex) {
    return std::unexpected("zsync SHA-1 mismatch: expected " + control.sha1_hex + ", got " + summary->sha1);
  }
  return ZsyncDownloadReport{
      .summary = *summary,
      .reused_bytes = 0,
      .downloaded_bytes = summary->bytes,
      .used_delta = false,
  };
}

} // namespace capsule
