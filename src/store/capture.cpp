#include "store/capture.h"

#include <algorithm>
#include <cstdio>

#include "core/hash.h"
#include "core/log.h"
#include "pmdata/version.h"

namespace pmdata::store {
namespace {

namespace json = boost::json;

std::string sanitise(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
    if (std::isalnum(c)) return static_cast<char>(std::tolower(c));
    return '-';
  });
  while (!s.empty() && s.back() == '-') s.pop_back();
  return s.empty() ? std::string("market") : s;
}

std::string two(int v) { return (v < 10 ? "0" : "") + std::to_string(v); }

}  // namespace

const char* to_string(CaptureStatus s) {
  switch (s) {
    case CaptureStatus::kCollecting: return "COLLECTING";
    case CaptureStatus::kFinalizing: return "FINALIZING";
    case CaptureStatus::kComplete: return "COMPLETE";
    case CaptureStatus::kIncomplete: return "INCOMPLETE";
    case CaptureStatus::kInvalid: return "INVALID";
  }
  return "INVALID";
}

std::optional<CaptureStatus> capture_status_from_string(std::string_view s) {
  for (auto status : {CaptureStatus::kCollecting, CaptureStatus::kFinalizing,
                      CaptureStatus::kComplete, CaptureStatus::kIncomplete,
                      CaptureStatus::kInvalid}) {
    if (s == to_string(status)) return status;
  }
  return std::nullopt;
}

Capture::~Capture() {
  if (events_.is_open()) {
    // Destroyed without finalize: the capture is incomplete and must say so.
    finalize(CaptureStatus::kIncomplete, nullptr);
  }
}

std::filesystem::path Capture::capture_directory(const std::filesystem::path& root,
                                                 const std::string& symbol,
                                                 const market::MarketInfo& market,
                                                 std::int64_t now_ns) {
  const std::time_t t = static_cast<std::time_t>(now_ns / 1'000'000'000LL);
  std::tm tm{};
  ::gmtime_r(&t, &tm);

  const std::string leaf = two(tm.tm_hour) + "-" + two(tm.tm_min) + "-" + two(tm.tm_sec) + "-" +
                           std::to_string(market.market_id);
  return root / sanitise(symbol.empty() ? market.slug : symbol) /
         std::to_string(tm.tm_year + 1900) / two(tm.tm_mon + 1) / two(tm.tm_mday) / leaf;
}

bool Capture::open(const std::filesystem::path& root, const market::MarketInfo& market,
                   const std::string& symbol, bool store_raw) {
  market_ = market;
  symbol_ = symbol;
  store_raw_ = store_raw;
  stats_ = CaptureStats{};
  stats_.capture_start_ns = wall_now_ns();
  capture_sequence_ = 0;
  files_.clear();
  gaps_ = json::array();

  dir_ = capture_directory(root, symbol, market, stats_.capture_start_ns);
  std::error_code ec;
  std::filesystem::create_directories(dir_, ec);
  if (ec) {
    log_error("capture_open_failed", {{"dir", dir_.string()}, {"error", ec.message()}});
    return false;
  }

  if (!events_.open(dir_ / "events.pmdf", pmdf::FileKind::kEvents, kCollectorVersion,
                    "polymarket")) {
    log_error("capture_events_open_failed", {{"dir", dir_.string()}});
    return false;
  }
  if (!snapshots_.open(dir_ / "snapshots.pmdf", pmdf::FileKind::kSnapshots, kCollectorVersion,
                       "polymarket")) {
    log_error("capture_snapshots_open_failed", {{"dir", dir_.string()}});
    return false;
  }
  if (store_raw_ && !raw_.open(dir_ / "raw" / "raw.rawlog")) {
    log_error("capture_raw_open_failed", {{"dir", dir_.string()}});
    return false;
  }

  status_ = CaptureStatus::kCollecting;
  if (!write_metadata(build_metadata(status_, nullptr))) return false;

  log_info("capture_opened", {{"dir", dir_.string()},
                              {"market_id", market_.market_id},
                              {"symbol", symbol_},
                              {"slug", market_.slug},
                              {"raw", store_raw_}});
  return true;
}

void Capture::account(const pmdf::Message& message) {
  ++stats_.event_count;
  if (stats_.first_sequence == 0) stats_.first_sequence = message.header.capture_sequence;
  stats_.last_sequence = message.header.capture_sequence;

  switch (message.header.type) {
    case pmdf::MessageType::kTrade: ++stats_.trade_count; break;
    case pmdf::MessageType::kBookUpdate:
    case pmdf::MessageType::kAdd:
    case pmdf::MessageType::kModify:
    case pmdf::MessageType::kDelete: ++stats_.book_event_count; break;
    case pmdf::MessageType::kBookSnapshot: ++stats_.snapshot_count; break;
    case pmdf::MessageType::kGap: ++stats_.gap_count; break;
    case pmdf::MessageType::kUnknownRawEvent: ++stats_.unknown_count; break;
    default: break;
  }

  const auto& h = message.header;
  if (h.receive_wall_ns != kNoTimestamp) {
    if (stats_.first_event_ns == kNoTimestamp) stats_.first_event_ns = h.receive_wall_ns;
    stats_.last_event_ns = h.receive_wall_ns;
  }
  if (h.source_timestamp_ns != kNoTimestamp && h.receive_wall_ns != kNoTimestamp) {
    const std::int64_t latency = h.receive_wall_ns - h.source_timestamp_ns;
    if (stats_.latency_samples == 0) {
      stats_.latency_min_ns = latency;
      stats_.latency_max_ns = latency;
    } else {
      stats_.latency_min_ns = std::min(stats_.latency_min_ns, latency);
      stats_.latency_max_ns = std::max(stats_.latency_max_ns, latency);
    }
    stats_.latency_sum_ns += latency;
    ++stats_.latency_samples;
  }
}

std::uint64_t Capture::write(pmdf::Message& message) {
  message.header.capture_sequence = ++capture_sequence_;
  if (!events_.write(message)) {
    log_error("capture_write_failed", {{"dir", dir_.string()}});
    return 0;
  }
  account(message);
  return message.header.capture_sequence;
}

std::uint64_t Capture::write_snapshot(pmdf::Message& message) {
  message.header.capture_sequence = ++capture_sequence_;
  if (!snapshots_.write(message)) return 0;
  ++stats_.snapshot_count;
  return message.header.capture_sequence;
}

bool Capture::write_raw(const RawRecord& record) {
  if (!store_raw_) return true;
  if (!raw_.write(record)) return false;
  ++stats_.raw_record_count;
  return true;
}

void Capture::note_gap(const json::object& gap) { gaps_.push_back(gap); }

bool Capture::flush() {
  bool ok = events_.flush() && snapshots_.flush();
  if (store_raw_) ok = raw_.flush() && ok;
  return ok;
}

json::object Capture::build_metadata(CaptureStatus status,
                                     const feed::NormalizerStats* normalizer_stats) const {
  json::object market;
  market["market_id"] = market_.market_id;
  market["condition_id"] = market_.condition_id;
  market["question_id"] = market_.question_id;
  market["slug"] = market_.slug;
  market["question"] = market_.question;
  market["event_slug"] = market_.event_slug;
  market["series_slug"] = market_.series_slug;
  market["symbol"] = symbol_;
  market["start_time"] = market_.start_iso;
  market["end_time"] = market_.end_iso;
  market["tick_size"] = market_.tick_size;
  market["min_order_size"] = market_.min_order_size;
  market["active"] = market_.active;
  market["closed"] = market_.closed;
  market["accepting_orders"] = market_.accepting_orders;
  {
    json::array tokens;
    for (const auto& t : market_.token_ids) tokens.push_back(json::string(t));
    market["token_ids"] = tokens;
    json::array outcomes;
    for (const auto& o : market_.outcomes) outcomes.push_back(json::string(o));
    market["outcomes"] = outcomes;
  }
  if (!market_.raw_json.empty()) {
    boost::system::error_code ec;
    auto parsed = json::parse(market_.raw_json, ec);
    if (!ec) market["gamma_raw"] = parsed;
  }

  json::object capture;
  capture["status"] = to_string(status);
  capture["capture_start"] = format_iso8601(stats_.capture_start_ns);
  capture["capture_end"] = format_iso8601(stats_.capture_end_ns);
  capture["event_count"] = stats_.event_count;
  capture["trade_count"] = stats_.trade_count;
  capture["book_event_count"] = stats_.book_event_count;
  capture["snapshot_count"] = stats_.snapshot_count;
  capture["gap_count"] = stats_.gap_count;
  capture["unknown_event_count"] = stats_.unknown_count;
  capture["raw_record_count"] = stats_.raw_record_count;
  capture["reconnect_count"] = stats_.reconnect_count;
  capture["first_sequence"] = stats_.first_sequence;
  capture["last_sequence"] = stats_.last_sequence;
  capture["first_event"] = format_iso8601(stats_.first_event_ns);
  capture["last_event"] = format_iso8601(stats_.last_event_ns);
  capture["has_gaps"] = stats_.gap_count > 0;

  json::object latency;
  latency["samples"] = stats_.latency_samples;
  latency["mean_ns"] =
      stats_.latency_samples == 0
          ? 0
          : stats_.latency_sum_ns / static_cast<std::int64_t>(stats_.latency_samples);
  latency["max_ns"] = stats_.latency_max_ns;
  latency["min_ns"] = stats_.latency_min_ns;
  latency["definition"] =
      "receive_wall_timestamp minus source_timestamp; meaningful only while the host clock is "
      "synchronised, and bounded below by the source timestamp's own precision";
  capture["source_to_receive_latency"] = latency;

  json::object timestamps;
  timestamps["source_precision"] = "milliseconds";
  timestamps["source_precision_note"] =
      "Polymarket's market channel publishes millisecond epoch timestamps. PMDF stores source "
      "timestamps in nanosecond-wide fields and records the precision actually supplied; it never "
      "manufactures precision the venue did not provide.";
  timestamps["receive_wall_clock"] = "CLOCK_REALTIME, nanosecond resolution";
  timestamps["receive_monotonic_clock"] = "CLOCK_MONOTONIC_RAW where available";
  timestamps["receive_precision"] = "nanoseconds (local observation only, not exchange time)";

  const auto clocks = probe_clocks();
  json::object clock_diagnostics;
  clock_diagnostics["monotonic_raw_available"] = clocks.monotonic_raw_available;
  clock_diagnostics["realtime_resolution_ns"] = clocks.realtime_resolution_ns;
  clock_diagnostics["monotonic_resolution_ns"] = clocks.monotonic_resolution_ns;
  clock_diagnostics["wall_call_cost_ns"] = clocks.wall_call_cost_ns;
  clock_diagnostics["ntp_synchronised"] = clocks.ntp_synchronised;
  clock_diagnostics["ntp_max_error_us"] = clocks.ntp_max_error_us;
  clock_diagnostics["ntp_status"] = clocks.ntp_status;

  json::object sequencing;
  sequencing["capture_sequence"] = "monotonic per capture file, assigned on write";
  sequencing["market_sequence"] = "monotonic per market, assigned during normalisation";
  sequencing["source_sequence"] =
      "not provided by Polymarket's market channel; the field exists in PMDF and stays zero with "
      "the SOURCE_SEQUENCE_PRESENT flag clear";

  json::object root;
  root["schema_version"] = pmdf::kSchemaVersion;
  root["collector"] = kCollectorName;
  root["collector_version"] = kCollectorVersion;
  root["venue"] = "polymarket";
  root["status"] = to_string(status);
  root["market"] = market;
  root["capture"] = capture;
  root["timestamps"] = timestamps;
  root["sequencing"] = sequencing;
  root["clock_diagnostics"] = clock_diagnostics;
  root["gaps"] = gaps_;

  if (normalizer_stats != nullptr) {
    json::object n;
    n["frames"] = normalizer_stats->frames;
    n["messages"] = normalizer_stats->messages;
    n["undecodable_frames"] = normalizer_stats->undecodable_frames;
    n["timestamp_regressions"] = normalizer_stats->timestamp_regressions;
    json::object unknown;
    for (const auto& [type, count] : normalizer_stats->unknown_event_types) {
      unknown[type] = count;
    }
    n["unknown_event_types"] = unknown;
    root["normalizer"] = n;
  }

  json::array files;
  for (const auto& f : files_) {
    json::object o;
    o["name"] = f.name;
    o["bytes"] = f.bytes;
    o["sha256"] = f.sha256;
    o["records"] = f.records;
    files.push_back(o);
  }
  root["files"] = files;
  return root;
}

bool Capture::write_metadata(const json::object& metadata) {
  const auto path = dir_ / "metadata.json";
  auto tmp = path;
  tmp += ".partial";

  std::FILE* f = std::fopen(tmp.c_str(), "wb");
  if (f == nullptr) return false;
  const std::string text = json::serialize(metadata);
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  std::fputc('\n', f);
  std::fflush(f);
  ::fdatasync(::fileno(f));
  std::fclose(f);
  if (!ok) return false;

  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  return !ec;
}

bool Capture::update_status(CaptureStatus status) {
  status_ = status;
  return write_metadata(build_metadata(status, nullptr));
}

bool Capture::finalize(CaptureStatus status, const feed::NormalizerStats* normalizer_stats) {
  if (!events_.is_open()) return false;

  status_ = CaptureStatus::kFinalizing;
  stats_.capture_end_ns = wall_now_ns();
  write_metadata(build_metadata(status_, normalizer_stats));

  bool ok = true;
  const auto events_info = events_.finalize();
  if (events_info) {
    files_.push_back({"events.pmdf", events_info->byte_count, events_info->sha256,
                      events_info->message_count});
  } else {
    ok = false;
  }

  const auto snapshots_info = snapshots_.finalize();
  if (snapshots_info) {
    files_.push_back({"snapshots.pmdf", snapshots_info->byte_count, snapshots_info->sha256,
                      snapshots_info->message_count});
  } else {
    ok = false;
  }

  if (store_raw_ && raw_.is_open()) {
    const std::uint64_t raw_bytes = raw_.byte_count();
    const std::uint64_t raw_records = raw_.record_count();
    const auto raw_hash = raw_.finalize();
    if (raw_hash) {
      files_.push_back({"raw/raw.rawlog", raw_bytes, *raw_hash, raw_records});
    } else {
      ok = false;
    }
  }

  // Checksum manifest, sha256sum-compatible.
  {
    std::FILE* f = std::fopen((dir_ / "checksums.sha256").c_str(), "wb");
    if (f != nullptr) {
      for (const auto& file : files_) {
        std::fprintf(f, "%s  %s\n", file.sha256.c_str(), file.name.c_str());
      }
      std::fflush(f);
      std::fclose(f);
    } else {
      ok = false;
    }
  }

  status_ = ok ? status : CaptureStatus::kIncomplete;
  write_metadata(build_metadata(status_, normalizer_stats));

  log_info("capture_finalized", {{"dir", dir_.string()},
                                 {"status", to_string(status_)},
                                 {"events", stats_.event_count},
                                 {"trades", stats_.trade_count},
                                 {"gaps", stats_.gap_count}});
  return ok;
}

}  // namespace pmdata::store
