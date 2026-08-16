#include "verify/verify.h"

#include <boost/json.hpp>
#include <cstdio>
#include <map>
#include <vector>

#include "book/book.h"
#include "core/hash.h"
#include "feed/normalizer.h"
#include "pmdf/pmdf.h"
#include "store/raw_archive.h"

namespace pmdata::verify {
namespace {

namespace json = boost::json;

void add(Report* r, Severity severity, std::string check, std::string detail) {
  r->issues.push_back({severity, std::move(check), std::move(detail)});
}

std::optional<json::object> read_metadata(const std::filesystem::path& dir) {
  std::FILE* f = std::fopen((dir / "metadata.json").c_str(), "rb");
  if (f == nullptr) return std::nullopt;
  std::string text;
  std::vector<char> buf(1 << 16);
  while (true) {
    const std::size_t n = std::fread(buf.data(), 1, buf.size(), f);
    if (n == 0) break;
    text.append(buf.data(), n);
  }
  std::fclose(f);

  boost::system::error_code ec;
  auto value = json::parse(text, ec);
  if (ec || !value.is_object()) return std::nullopt;
  return value.get_object();
}

std::uint64_t json_u64(const json::object& o, std::string_view key) {
  const auto it = o.find(key);
  if (it == o.end()) return 0;
  if (it->value().is_uint64()) return it->value().get_uint64();
  if (it->value().is_int64() && it->value().get_int64() >= 0) {
    return static_cast<std::uint64_t>(it->value().get_int64());
  }
  return 0;
}

std::string json_str(const json::object& o, std::string_view key) {
  const auto it = o.find(key);
  if (it == o.end() || !it->value().is_string()) return {};
  return std::string(it->value().get_string());
}

// Messages that must carry a market and asset identity.
bool is_market_data(pmdf::MessageType t) {
  switch (t) {
    case pmdf::MessageType::kBookSnapshot:
    case pmdf::MessageType::kBookUpdate:
    case pmdf::MessageType::kAdd:
    case pmdf::MessageType::kModify:
    case pmdf::MessageType::kDelete:
    case pmdf::MessageType::kTrade:
    case pmdf::MessageType::kBbo:
    case pmdf::MessageType::kTickSizeChange: return true;
    default: return false;
  }
}

std::uint64_t scan_snapshots(const std::filesystem::path& path, Report* report,
                             std::vector<std::uint64_t>* sequences) {
  auto reader = pmdf::Reader::open(path);
  if (!reader) return 0;

  std::uint64_t count = 0;
  std::uint64_t previous = 0;
  pmdf::Message m;
  while (reader->next(&m)) {
    ++count;
    sequences->push_back(m.header.capture_sequence);
    if (m.header.capture_sequence <= previous && previous != 0) {
      add(report, Severity::kError, "sequence_monotonicity",
          "snapshots.pmdf capture_sequence went backwards at " +
              std::to_string(m.header.capture_sequence));
    }
    previous = m.header.capture_sequence;
  }
  if (reader->truncated()) {
    add(report, Severity::kError, "file_integrity", "snapshots.pmdf is truncated");
  }
  return count;
}

}  // namespace

const char* to_string(Severity s) {
  switch (s) {
    case Severity::kInfo: return "INFO";
    case Severity::kWarning: return "WARNING";
    case Severity::kError: return "ERROR";
  }
  return "INFO";
}

std::uint64_t Report::error_count() const {
  std::uint64_t n = 0;
  for (const auto& i : issues) {
    if (i.severity == Severity::kError) ++n;
  }
  return n;
}

std::uint64_t Report::warning_count() const {
  std::uint64_t n = 0;
  for (const auto& i : issues) {
    if (i.severity == Severity::kWarning) ++n;
  }
  return n;
}

Report verify_capture(const std::filesystem::path& input, const Options& options) {
  Report report;
  const bool is_dir = std::filesystem::is_directory(input);
  const std::filesystem::path dir = is_dir ? input : input.parent_path();
  const std::filesystem::path events_path = is_dir ? input / "events.pmdf" : input;
  report.capture_dir = dir.string();
  report.events_path = events_path.string();

  // ---- metadata ---------------------------------------------------------
  std::optional<json::object> metadata;
  if (is_dir) {
    metadata = read_metadata(dir);
    if (!metadata) {
      add(&report, Severity::kError, "metadata", "metadata.json missing or unparseable");
    } else {
      report.status = json_str(*metadata, "status");
      report.collector_version = json_str(*metadata, "collector_version");
      report.schema_version = static_cast<int>(json_u64(*metadata, "schema_version"));
      if (report.status != "COMPLETE") {
        add(&report, Severity::kWarning, "capture_status",
            "capture status is " + report.status + ", not COMPLETE");
      }
    }
  }

  // ---- events file ------------------------------------------------------
  auto reader = pmdf::Reader::open(events_path);
  if (!reader) {
    add(&report, Severity::kError, "file_integrity",
        "cannot open or parse " + events_path.string());
    report.ok = false;
    return report;
  }

  const auto& header = reader->file_header();
  if (report.schema_version == 0) report.schema_version = header.schema_version;
  if (header.schema_version > pmdf::kSchemaVersion) {
    add(&report, Severity::kError, "schema_version",
        "file schema v" + std::to_string(header.schema_version) + " is newer than this build (v" +
            std::to_string(pmdf::kSchemaVersion) + ")");
  }
  if (report.collector_version.empty()) report.collector_version = header.collector_version;

  book::MarketBook books;
  std::vector<std::uint64_t> sequences;
  std::uint64_t previous_capture_seq = 0;
  std::uint64_t previous_market_seq = 0;
  std::map<std::uint32_t, std::int64_t> last_receive_by_connection;
  std::int64_t last_source_ns = kNoTimestamp;

  pmdf::Message m;
  while (reader->next(&m)) {
    ++report.message_count;
    sequences.push_back(m.header.capture_sequence);

    // message length / payload integrity
    if (m.header.message_length != pmdf::kMessageHeaderSize + m.payload.size()) {
      add(&report, Severity::kError, "message_length",
          "declared length disagrees with payload at sequence " +
              std::to_string(m.header.capture_sequence));
    }
    const std::uint32_t crc =
        m.payload.empty() ? 0u : crc32_bytes(m.payload.data(), m.payload.size());
    if (crc != m.header.payload_crc32) {
      add(&report, Severity::kError, "payload_checksum",
          "payload CRC mismatch at sequence " + std::to_string(m.header.capture_sequence));
    }

    // sequencing
    if (previous_capture_seq != 0 && m.header.capture_sequence <= previous_capture_seq) {
      add(&report, Severity::kError, "sequence_monotonicity",
          "capture_sequence did not increase at " + std::to_string(m.header.capture_sequence));
    }
    if (previous_market_seq != 0 && m.header.market_sequence <= previous_market_seq) {
      add(&report, Severity::kError, "sequence_monotonicity",
          "market_sequence did not increase at " + std::to_string(m.header.market_sequence));
    }
    previous_capture_seq = m.header.capture_sequence;
    previous_market_seq = m.header.market_sequence;
    if (report.first_sequence == 0) report.first_sequence = m.header.capture_sequence;
    report.last_sequence = m.header.capture_sequence;

    // timestamps
    const bool synthetic = (m.header.flags & pmdf::flags::kSynthetic) != 0;
    if (m.header.receive_wall_ns != kNoTimestamp) {
      // Synthetic messages are stamped when the collector generates them, so
      // they legitimately interleave with queued upstream frames. Only the
      // upstream stream is expected to be monotonic per connection.
      if (!synthetic) {
        auto& last = last_receive_by_connection[m.header.connection_id];
        if (last != 0 && m.header.receive_wall_ns < last) {
          add(&report, Severity::kWarning, "timestamp_monotonicity",
              "receive timestamp went backwards on connection " +
                  std::to_string(m.header.connection_id));
        }
        last = m.header.receive_wall_ns;
      }
      if (report.first_event_ns == kNoTimestamp) report.first_event_ns = m.header.receive_wall_ns;
      report.last_event_ns = m.header.receive_wall_ns;
    }
    if (m.header.source_timestamp_ns != kNoTimestamp) {
      // Polymarket batches events per second, so small backwards steps are
      // normal jitter; only a large regression suggests reordering or loss.
      constexpr std::int64_t kSourceRegressionToleranceNs = 2'000'000'000LL;
      if (last_source_ns != kNoTimestamp &&
          m.header.source_timestamp_ns < last_source_ns - kSourceRegressionToleranceNs) {
        add(&report, Severity::kWarning, "timestamp_monotonicity",
            "source timestamp regressed by more than 2s at sequence " +
                std::to_string(m.header.capture_sequence));
      }
      last_source_ns = std::max(last_source_ns, m.header.source_timestamp_ns);

      if (m.header.receive_wall_ns != kNoTimestamp) {
        const std::int64_t latency = m.header.receive_wall_ns - m.header.source_timestamp_ns;
        if (report.latency_samples == 0) {
          report.latency_min_ns = latency;
          report.latency_max_ns = latency;
        } else {
          report.latency_min_ns = std::min(report.latency_min_ns, latency);
          report.latency_max_ns = std::max(report.latency_max_ns, latency);
        }
        report.latency_sum_ns += latency;
        ++report.latency_samples;
      }
    }
    if (m.header.write_wall_ns != kNoTimestamp && m.header.receive_wall_ns != kNoTimestamp &&
        m.header.write_wall_ns < m.header.receive_wall_ns) {
      add(&report, Severity::kWarning, "timestamp_ordering",
          "write timestamp precedes receive timestamp at sequence " +
              std::to_string(m.header.capture_sequence));
    }

    // identities
    if (is_market_data(m.header.type)) {
      if (m.header.market_id == 0) {
        add(&report, Severity::kWarning, "market_id",
            "market data message without market id at sequence " +
                std::to_string(m.header.capture_sequence));
      }
      if (pmdf::id256_is_zero(m.header.asset_id)) {
        add(&report, Severity::kWarning, "asset_id",
            "market data message without asset id at sequence " +
                std::to_string(m.header.capture_sequence));
      }
    }

    // per-type accounting and book reconstruction
    switch (m.header.type) {
      case pmdf::MessageType::kTrade: ++report.trade_count; break;
      case pmdf::MessageType::kGap: ++report.gap_count; break;
      case pmdf::MessageType::kUnknownRawEvent: ++report.unknown_count; break;
      case pmdf::MessageType::kBookUpdate: {
        ++report.book_update_count;
        if (!options.check_book) break;
        pmdf::BookUpdatePayload p;
        if (!pmdf::decode(m, &p)) {
          add(&report, Severity::kError, "payload_decode",
              "undecodable BOOK_UPDATE at sequence " + std::to_string(m.header.capture_sequence));
          break;
        }
        if (!books.book_for(m.header.asset_id).apply_level(p.side, p.price, p.size)) {
          ++report.book_apply_failures;
        }
        break;
      }
      case pmdf::MessageType::kBookSnapshot: {
        ++report.book_snapshot_count;
        if (!options.check_book) break;
        pmdf::BookSnapshotPayload p;
        if (!pmdf::decode(m, &p)) {
          add(&report, Severity::kError, "payload_decode",
              "undecodable BOOK_SNAPSHOT at sequence " + std::to_string(m.header.capture_sequence));
          break;
        }
        // Compare the reconstruction against the snapshot before overwriting.
        // Only upstream snapshots are comparable: synthetic ones (REST
        // reconciliation, periodic dumps) are taken at a different instant.
        auto& b = books.book_for(m.header.asset_id);
        if (!b.empty() && !synthetic) {
          book::OrderBook expected;
          expected.apply_snapshot(p.bids, p.asks);
          if (expected.state_digest() != b.state_digest()) ++report.snapshot_divergences;
        }
        b.apply_snapshot(p.bids, p.asks);
        break;
      }
      default: break;
    }
  }

  if (reader->truncated()) {
    add(&report, Severity::kError, "file_integrity",
        "events.pmdf ends with a partial message (capture was interrupted)");
  }

  // ---- snapshots file ---------------------------------------------------
  if (is_dir && std::filesystem::exists(dir / "snapshots.pmdf")) {
    report.snapshot_message_count = scan_snapshots(dir / "snapshots.pmdf", &report, &sequences);
  }

  // The capture sequence space is shared by events.pmdf and snapshots.pmdf, so
  // contiguity is only meaningful across their union.
  if (!sequences.empty()) {
    std::sort(sequences.begin(), sequences.end());
    if (sequences.front() != 1) {
      add(&report, Severity::kWarning, "sequence_start",
          "capture sequence starts at " + std::to_string(sequences.front()) + ", expected 1");
    }
    for (std::size_t i = 1; i < sequences.size(); ++i) {
      if (sequences[i] == sequences[i - 1]) {
        add(&report, Severity::kError, "sequence_duplicate",
            "duplicate capture sequence " + std::to_string(sequences[i]));
      } else if (sequences[i] != sequences[i - 1] + 1) {
        add(&report, Severity::kError, "sequence_contiguity",
            "capture sequence jumps from " + std::to_string(sequences[i - 1]) + " to " +
                std::to_string(sequences[i]));
      }
    }
  }

  if (report.snapshot_divergences > 0) {
    add(&report, Severity::kWarning, "snapshot_consistency",
        std::to_string(report.snapshot_divergences) +
            " snapshot(s) disagreed with the incremental reconstruction");
  }
  if (report.book_apply_failures > 0) {
    add(&report, Severity::kError, "order_book_reconstruction",
        std::to_string(report.book_apply_failures) + " book update(s) could not be applied");
  }
  if (report.gap_count > 0) {
    add(&report, Severity::kWarning, "gaps",
        std::to_string(report.gap_count) + " gap event(s) recorded in this capture");
  }

  // ---- raw archive ------------------------------------------------------
  if (is_dir && options.check_raw && std::filesystem::exists(dir / "raw" / "raw.rawlog")) {
    auto raw = store::RawReader::open(dir / "raw" / "raw.rawlog");
    if (!raw) {
      add(&report, Severity::kError, "raw_archive", "raw archive present but unreadable");
    } else {
      store::RawRecord record;
      while (raw->next(&record)) ++report.raw_record_count;
      if (raw->truncated()) {
        add(&report, Severity::kError, "raw_archive", "raw archive ends with a partial record");
      }
    }
  }

  // ---- checksums --------------------------------------------------------
  if (is_dir && options.check_checksums && metadata) {
    const auto files_it = metadata->find("files");
    if (files_it == metadata->end() || !files_it->value().is_array() ||
        files_it->value().get_array().empty()) {
      add(&report, Severity::kWarning, "checksums", "metadata lists no file checksums");
    } else {
      for (const auto& file : files_it->value().get_array()) {
        if (!file.is_object()) continue;
        const auto& o = file.get_object();
        const std::string name = json_str(o, "name");
        const std::string expected = json_str(o, "sha256");
        if (name.empty() || expected.empty()) continue;
        const auto path = dir / name;
        if (!std::filesystem::exists(path)) {
          add(&report, Severity::kError, "checksums", name + " listed in metadata but missing");
          continue;
        }
        const std::string actual = sha256_file(path);
        if (actual != expected) {
          add(&report, Severity::kError, "checksums", name + " checksum mismatch");
        } else if (name == "events.pmdf") {
          report.events_checksum = actual;
        }
      }
    }
  }
  if (report.events_checksum.empty()) report.events_checksum = sha256_file(events_path);

  // ---- metadata cross-check --------------------------------------------
  if (metadata) {
    const auto capture_it = metadata->find("capture");
    if (capture_it != metadata->end() && capture_it->value().is_object()) {
      const auto& c = capture_it->value().get_object();
      const std::uint64_t declared_events = json_u64(c, "event_count");
      if (declared_events != report.message_count) {
        add(&report, Severity::kError, "metadata_consistency",
            "metadata declares " + std::to_string(declared_events) + " events, file holds " +
                std::to_string(report.message_count));
      }
      const std::uint64_t declared_trades = json_u64(c, "trade_count");
      if (declared_trades != report.trade_count) {
        add(&report, Severity::kWarning, "metadata_consistency",
            "metadata declares " + std::to_string(declared_trades) + " trades, file holds " +
                std::to_string(report.trade_count));
      }
      const std::uint64_t declared_gaps = json_u64(c, "gap_count");
      if (declared_gaps != report.gap_count) {
        add(&report, Severity::kWarning, "metadata_consistency",
            "metadata declares " + std::to_string(declared_gaps) + " gaps, file holds " +
                std::to_string(report.gap_count));
      }
    }
  }

  report.ok = report.error_count() == 0;
  return report;
}

}  // namespace pmdata::verify
