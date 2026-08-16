#include <boost/json.hpp>
#include <cstdio>
#include <map>

#include "cli/commands.h"
#include "cli/common.h"
#include "store/index.h"
#include "verify/verify.h"

namespace pmdata::cli {
namespace {

namespace json = boost::json;

std::string ms(std::int64_t ns) {
  if (ns == kNoTimestamp) return "-";
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%.3f ms", static_cast<double>(ns) / 1e6);
  return buf;
}

}  // namespace

int cmd_inspect(const Args& args) {
  po::options_description options("inspect options");
  options.add_options()
      ("path", po::value<std::string>(), "capture directory or .pmdf file")
      ("json", po::bool_switch(), "machine-readable output")
      ("no-book", po::bool_switch(), "skip order-book reconstruction");
  options.add(common_options());

  po::positional_options_description positional;
  positional.add("path", 1);

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, positional, "Usage: pmdata inspect <capture|events.pmdf>", &vm,
                  &exit_code)) {
    return exit_code;
  }
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;
  if (vm.count("path") == 0) {
    std::fprintf(stderr, "pmdata: inspect needs a capture path\n");
    return 2;
  }

  const std::filesystem::path path = vm["path"].as<std::string>();
  verify::Options verify_options;
  verify_options.check_book = !vm["no-book"].as<bool>();
  verify_options.check_checksums = false;  // inspect is a summary, not a validator
  const auto report = verify::verify_capture(path, verify_options);

  auto record = std::filesystem::is_directory(path) ? store::record_from_metadata(path)
                                                    : std::nullopt;

  if (vm["json"].as<bool>()) {
    json::object o;
    if (record) {
      o["market_id"] = record->market_id;
      o["condition_id"] = record->condition_id;
      o["slug"] = record->slug;
      o["symbol"] = record->symbol;
      o["question"] = record->question;
      o["market_start"] = record->start_time;
      o["market_end"] = record->end_time;
      o["capture_start"] = record->capture_start;
      o["capture_end"] = record->capture_end;
    }
    o["events"] = report.message_count;
    o["trades"] = report.trade_count;
    o["book_updates"] = report.book_update_count;
    o["book_snapshots"] = report.book_snapshot_count;
    o["periodic_snapshots"] = report.snapshot_message_count;
    o["unknown_events"] = report.unknown_count;
    o["raw_records"] = report.raw_record_count;
    o["gaps"] = report.gap_count;
    o["first_sequence"] = report.first_sequence;
    o["last_sequence"] = report.last_sequence;
    o["first_event"] = format_iso8601(report.first_event_ns);
    o["last_event"] = format_iso8601(report.last_event_ns);
    o["mean_receive_latency_ns"] = report.mean_latency_ns();
    o["max_receive_latency_ns"] = report.latency_max_ns;
    o["min_receive_latency_ns"] = report.latency_min_ns;
    o["checksum"] = report.events_checksum;
    o["schema_version"] = report.schema_version;
    o["collector_version"] = report.collector_version;
    o["status"] = report.status;
    std::printf("%s\n", json::serialize(o).c_str());
    return report.message_count == 0 ? 1 : 0;
  }

  std::printf("Capture: %s\n\n", report.events_path.c_str());
  if (record) {
    std::printf("Market\n");
    std::printf("  Symbol:     %s\n", record->symbol.empty() ? "-" : record->symbol.c_str());
    std::printf("  Question:   %s\n", record->question.c_str());
    std::printf("  Slug:       %s\n", record->slug.c_str());
    std::printf("  Market ID:  %llu\n", static_cast<unsigned long long>(record->market_id));
    std::printf("  Condition:  %s\n", record->condition_id.c_str());
    std::printf("  Start:      %s\n", record->start_time.c_str());
    std::printf("  End:        %s\n", record->end_time.c_str());
    std::printf("\n");
  }

  std::printf("Counts\n");
  std::printf("  Events:         %llu\n", static_cast<unsigned long long>(report.message_count));
  std::printf("  Trades:         %llu\n", static_cast<unsigned long long>(report.trade_count));
  std::printf("  Book updates:   %llu\n", static_cast<unsigned long long>(report.book_update_count));
  std::printf("  Book snapshots: %llu\n",
              static_cast<unsigned long long>(report.book_snapshot_count));
  std::printf("  Periodic snaps: %llu\n",
              static_cast<unsigned long long>(report.snapshot_message_count));
  std::printf("  Unknown events: %llu\n", static_cast<unsigned long long>(report.unknown_count));
  std::printf("  Raw records:    %llu\n", static_cast<unsigned long long>(report.raw_record_count));
  std::printf("\n");

  std::printf("Sequence\n");
  std::printf("  First:          %llu\n", static_cast<unsigned long long>(report.first_sequence));
  std::printf("  Last:           %llu\n", static_cast<unsigned long long>(report.last_sequence));
  std::printf("  Gaps:           %llu\n", static_cast<unsigned long long>(report.gap_count));
  std::printf("  Source seq:     not provided by Polymarket's market channel\n");
  std::printf("\n");

  std::printf("Timing\n");
  std::printf("  First event:    %s\n", format_iso8601(report.first_event_ns).c_str());
  std::printf("  Last event:     %s\n", format_iso8601(report.last_event_ns).c_str());
  std::printf("  Mean latency:   %s   (source -> receive)\n", ms(report.mean_latency_ns()).c_str());
  std::printf("  Max latency:    %s\n", ms(report.latency_max_ns).c_str());
  std::printf("  Min latency:    %s\n", ms(report.latency_min_ns).c_str());
  std::printf(
      "  Note:           source timestamps are milliseconds as published by Polymarket;\n"
      "                  receive timestamps are local nanosecond observations.\n");
  std::printf("\n");

  std::printf("Integrity\n");
  std::printf("  Checksum:       %s\n", report.events_checksum.c_str());
  std::printf("  Schema version: %d\n", report.schema_version);
  std::printf("  Collector:      %s\n", report.collector_version.c_str());
  std::printf("  Status:         %s\n", report.status.empty() ? "-" : report.status.c_str());
  return report.message_count == 0 ? 1 : 0;
}

int cmd_verify(const Args& args) {
  po::options_description options("verify options");
  options.add_options()
      ("path", po::value<std::string>(), "capture directory or .pmdf file")
      ("json", po::bool_switch(), "machine-readable output")
      ("no-checksums", po::bool_switch(), "skip checksum verification")
      ("no-book", po::bool_switch(), "skip order-book reconstruction")
      ("no-raw", po::bool_switch(), "skip raw archive verification");
  options.add(common_options());

  po::positional_options_description positional;
  positional.add("path", 1);

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, positional, "Usage: pmdata verify <capture|events.pmdf>", &vm,
                  &exit_code)) {
    return exit_code;
  }
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;
  if (vm.count("path") == 0) {
    std::fprintf(stderr, "pmdata: verify needs a capture path\n");
    return 2;
  }

  verify::Options verify_options;
  verify_options.check_checksums = !vm["no-checksums"].as<bool>();
  verify_options.check_book = !vm["no-book"].as<bool>();
  verify_options.check_raw = !vm["no-raw"].as<bool>();

  const auto report = verify::verify_capture(vm["path"].as<std::string>(), verify_options);

  if (vm["json"].as<bool>()) {
    json::array issues;
    for (const auto& i : report.issues) {
      json::object o;
      o["severity"] = verify::to_string(i.severity);
      o["check"] = i.check;
      o["detail"] = i.detail;
      issues.push_back(o);
    }
    json::object o;
    o["ok"] = report.ok;
    o["capture"] = report.events_path;
    o["messages"] = report.message_count;
    o["errors"] = report.error_count();
    o["warnings"] = report.warning_count();
    o["checksum"] = report.events_checksum;
    o["schema_version"] = report.schema_version;
    o["status"] = report.status;
    o["issues"] = issues;
    std::printf("%s\n", json::serialize(o).c_str());
    return report.ok ? 0 : 1;
  }

  std::printf("Verifying %s\n\n", report.events_path.c_str());
  // Repeated findings of the same kind are collapsed; a thousand identical
  // warnings buried the two that mattered.
  {
    std::map<std::string, std::vector<const verify::Issue*>> grouped;
    std::vector<std::string> order;
    for (const auto& i : report.issues) {
      if (grouped.find(i.check) == grouped.end()) order.push_back(i.check);
      grouped[i.check].push_back(&i);
    }
    for (const auto& check : order) {
      const auto& issues = grouped[check];
      constexpr std::size_t kExamples = 3;
      for (std::size_t n = 0; n < issues.size() && n < kExamples; ++n) {
        std::printf("  [%-7s] %-26s %s\n", verify::to_string(issues[n]->severity), check.c_str(),
                    issues[n]->detail.c_str());
      }
      if (issues.size() > kExamples) {
        std::printf("  %-9s %-26s ... and %zu more\n", "", check.c_str(),
                    issues.size() - kExamples);
      }
    }
  }
  if (report.issues.empty()) std::printf("  no issues found\n");

  std::printf("\n  messages:   %llu\n", static_cast<unsigned long long>(report.message_count));
  std::printf("  sequence:   %llu -> %llu\n", static_cast<unsigned long long>(report.first_sequence),
              static_cast<unsigned long long>(report.last_sequence));
  std::printf("  gaps:       %llu\n", static_cast<unsigned long long>(report.gap_count));
  std::printf("  checksum:   %s\n", report.events_checksum.c_str());
  std::printf("  errors:     %llu\n", static_cast<unsigned long long>(report.error_count()));
  std::printf("  warnings:   %llu\n", static_cast<unsigned long long>(report.warning_count()));
  std::printf("\n%s\n", report.ok ? "Capture valid." : "Capture FAILED verification.");
  return report.ok ? 0 : 1;
}

}  // namespace pmdata::cli
