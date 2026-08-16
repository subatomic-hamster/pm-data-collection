#pragma once

#include <boost/json.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "feed/normalizer.h"
#include "market/types.h"
#include "pmdf/pmdf.h"
#include "store/raw_archive.h"

namespace pmdata::store {

// Lifecycle of a capture directory. Anything that is not COMPLETE is not a
// trustworthy dataset, and says so in its own metadata.
enum class CaptureStatus {
  kCollecting,
  kFinalizing,
  kComplete,
  kIncomplete,
  kInvalid,
};
const char* to_string(CaptureStatus s);
std::optional<CaptureStatus> capture_status_from_string(std::string_view s);

struct CaptureStats {
  std::uint64_t event_count = 0;
  std::uint64_t trade_count = 0;
  std::uint64_t book_event_count = 0;
  std::uint64_t snapshot_count = 0;
  std::uint64_t gap_count = 0;
  std::uint64_t unknown_count = 0;
  std::uint64_t raw_record_count = 0;
  std::uint64_t reconnect_count = 0;

  std::uint64_t first_sequence = 0;
  std::uint64_t last_sequence = 0;

  std::int64_t capture_start_ns = kNoTimestamp;
  std::int64_t capture_end_ns = kNoTimestamp;
  std::int64_t first_event_ns = kNoTimestamp;
  std::int64_t last_event_ns = kNoTimestamp;

  std::uint64_t latency_samples = 0;
  std::int64_t latency_sum_ns = 0;
  std::int64_t latency_max_ns = 0;
  std::int64_t latency_min_ns = 0;
};

struct CaptureFileInfo {
  std::string name;
  std::uint64_t bytes = 0;
  std::string sha256;
  std::uint64_t records = 0;
};

// One market's capture on disk:
//
//   <root>/<symbol>/YYYY/MM/DD/HH-MM-SS-<market_id>/
//       metadata.json      market + capture metadata, status, checksums
//       events.pmdf        canonical event stream
//       snapshots.pmdf     periodic reconstructed book snapshots
//       raw/raw-<n>.rawlog verbatim upstream frames (optional)
//       checksums.sha256   manifest
//
// Files are written to *.partial and renamed on finalize, so an interrupted
// capture is never mistaken for a valid one.
class Capture {
 public:
  Capture() = default;
  ~Capture();
  Capture(const Capture&) = delete;
  Capture& operator=(const Capture&) = delete;

  bool open(const std::filesystem::path& root, const market::MarketInfo& market,
            const std::string& symbol, bool store_raw);

  // Assigns capture_sequence and writes to events.pmdf. Returns the sequence.
  std::uint64_t write(pmdf::Message& message);
  // Writes to snapshots.pmdf (also counted in the capture's sequence space).
  std::uint64_t write_snapshot(pmdf::Message& message);
  bool write_raw(const RawRecord& record);

  void note_reconnect() { stats_.reconnect_count++; }
  void note_gap(const boost::json::object& gap);

  bool flush();
  // Rewrites metadata.json with the given status; used for COLLECTING ->
  // FINALIZING transitions during long captures.
  bool update_status(CaptureStatus status);

  // Flushes, finalises every file, writes checksums and final metadata.
  bool finalize(CaptureStatus status, const feed::NormalizerStats* normalizer_stats);

  // Sequence the next write() will assign. Lets the raw archive record be
  // linked to the PMDF messages decoded from the same frame.
  std::uint64_t next_sequence() const { return capture_sequence_ + 1; }

  const std::filesystem::path& directory() const { return dir_; }
  const CaptureStats& stats() const { return stats_; }
  const market::MarketInfo& market() const { return market_; }
  const std::string& symbol() const { return symbol_; }
  CaptureStatus status() const { return status_; }
  const std::vector<CaptureFileInfo>& files() const { return files_; }
  bool is_open() const { return events_.is_open(); }

  // Directory naming, exposed for tests and for `recover`.
  static std::filesystem::path capture_directory(const std::filesystem::path& root,
                                                 const std::string& symbol,
                                                 const market::MarketInfo& market,
                                                 std::int64_t now_ns);

 private:
  boost::json::object build_metadata(CaptureStatus status,
                                     const feed::NormalizerStats* normalizer_stats) const;
  bool write_metadata(const boost::json::object& metadata);
  void account(const pmdf::Message& message);

  std::filesystem::path dir_;
  market::MarketInfo market_;
  std::string symbol_;
  bool store_raw_ = true;

  pmdf::Writer events_;
  pmdf::Writer snapshots_;
  RawWriter raw_;

  CaptureStats stats_;
  CaptureStatus status_ = CaptureStatus::kInvalid;
  std::uint64_t capture_sequence_ = 0;
  std::vector<CaptureFileInfo> files_;
  boost::json::array gaps_;
};

}  // namespace pmdata::store
