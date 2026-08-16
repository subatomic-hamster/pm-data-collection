#include <boost/json.hpp>
#include <cstdio>

#include "cli/commands.h"
#include "cli/common.h"
#include "replay/replay.h"

namespace pmdata::cli {
namespace {

namespace json = boost::json;

std::string describe(const pmdf::Message& m) {
  switch (m.header.type) {
    case pmdf::MessageType::kTrade: {
      pmdf::TradePayload p;
      if (pmdf::decode(m, &p)) {
        return std::string(pmdf::to_string(p.side)) + " " + p.size + " @ " + p.price;
      }
      break;
    }
    case pmdf::MessageType::kBookUpdate: {
      pmdf::BookUpdatePayload p;
      if (pmdf::decode(m, &p)) {
        return std::string(pmdf::to_string(p.side)) + " " + p.price + " -> " + p.size +
               "  (bid " + p.best_bid + " / ask " + p.best_ask + ")";
      }
      break;
    }
    case pmdf::MessageType::kBbo: {
      pmdf::BboPayload p;
      if (pmdf::decode(m, &p)) return "bid " + p.best_bid + " / ask " + p.best_ask;
      break;
    }
    case pmdf::MessageType::kBookSnapshot: {
      pmdf::BookSnapshotPayload p;
      if (pmdf::decode(m, &p)) {
        return std::to_string(p.bids.size()) + " bids / " + std::to_string(p.asks.size()) + " asks";
      }
      break;
    }
    case pmdf::MessageType::kGap: {
      pmdf::GapPayload p;
      if (pmdf::decode(m, &p)) return "expected " + p.expected + " received " + p.received;
      break;
    }
    default: {
      pmdf::StatusPayload p;
      if (pmdf::decode(m, &p)) return p.status;
      break;
    }
  }
  return {};
}

}  // namespace

int cmd_replay(const Args& args) {
  po::options_description options("replay options");
  options.add_options()
      ("path", po::value<std::string>(), "capture directory or .pmdf file")
      ("speed", po::value<std::string>()->default_value("max"), "1x, 10x, 100x or max")
      ("from", po::value<std::string>(), "start time (HH:MM:SS, ISO-8601 or +duration)")
      ("to", po::value<std::string>(), "end time")
      ("from-sequence", po::value<std::uint64_t>(), "start capture sequence")
      ("to-sequence", po::value<std::uint64_t>(), "end capture sequence")
      ("limit", po::value<std::uint64_t>(), "stop after this many events")
      ("type", po::value<std::vector<std::string>>()->composing(),
       "only emit these message types (TRADE, BOOK_UPDATE, ...)")
      ("json", po::bool_switch(), "emit one JSON object per event")
      ("summary-only", po::bool_switch(), "print only the closing summary");
  options.add(common_options());

  po::positional_options_description positional;
  positional.add("path", 1);

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, positional, "Usage: pmdata replay <capture> [--speed 10x]", &vm,
                  &exit_code)) {
    return exit_code;
  }
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;
  if (vm.count("path") == 0) {
    std::fprintf(stderr, "pmdata: replay needs a capture path\n");
    return 2;
  }

  replay::Options replay_options;
  if (!replay::parse_speed(vm["speed"].as<std::string>(), &replay_options.speed)) {
    std::fprintf(stderr, "pmdata: invalid --speed\n");
    return 2;
  }
  if (vm.count("from-sequence") != 0) {
    replay_options.from_sequence = vm["from-sequence"].as<std::uint64_t>();
  }
  if (vm.count("to-sequence") != 0) {
    replay_options.to_sequence = vm["to-sequence"].as<std::uint64_t>();
  }

  const std::filesystem::path path = vm["path"].as<std::string>();
  std::string error;

  // Relative and time-of-day ranges are resolved against the first event, so
  // the capture has to be opened once before filtering.
  if (vm.count("from") != 0 || vm.count("to") != 0) {
    auto probe = replay::ReplayFeed::open(path, replay::Options{0.0, kNoTimestamp, kNoTimestamp, 0,
                                                                0, false},
                                          &error);
    if (!probe) {
      std::fprintf(stderr, "pmdata: %s\n", error.c_str());
      return 1;
    }
    const std::int64_t reference = probe->stats().first_ns;
    if (vm.count("from") != 0) {
      const auto value = parse_time_spec(vm["from"].as<std::string>(), reference);
      if (!value) {
        std::fprintf(stderr, "pmdata: invalid --from\n");
        return 2;
      }
      replay_options.from_ns = *value;
    }
    if (vm.count("to") != 0) {
      const auto value = parse_time_spec(vm["to"].as<std::string>(), reference);
      if (!value) {
        std::fprintf(stderr, "pmdata: invalid --to\n");
        return 2;
      }
      replay_options.to_ns = *value;
    }
  }

  auto feed = replay::ReplayFeed::open(path, replay_options, &error);
  if (!feed) {
    std::fprintf(stderr, "pmdata: %s\n", error.c_str());
    return 1;
  }

  std::vector<pmdf::MessageType> filter;
  if (vm.count("type") != 0) {
    for (const auto& name : vm["type"].as<std::vector<std::string>>()) {
      const auto type = pmdf::message_type_from_string(name);
      if (!type) {
        std::fprintf(stderr, "pmdata: unknown message type '%s'\n", name.c_str());
        return 2;
      }
      filter.push_back(*type);
    }
  }

  const bool as_json = vm["json"].as<bool>();
  const bool summary_only = vm["summary-only"].as<bool>();
  const std::uint64_t limit = vm.count("limit") != 0 ? vm["limit"].as<std::uint64_t>() : 0;

  std::uint64_t emitted = 0;
  pmdf::Message m;
  while (feed->next(&m)) {
    if (!filter.empty() &&
        std::find(filter.begin(), filter.end(), m.header.type) == filter.end()) {
      continue;
    }
    ++emitted;
    if (!summary_only) {
      if (as_json) {
        json::object o;
        o["capture_sequence"] = m.header.capture_sequence;
        o["market_sequence"] = m.header.market_sequence;
        o["type"] = pmdf::to_string(m.header.type);
        o["source_timestamp"] = format_iso8601(m.header.source_timestamp_ns, m.header.source_precision);
        o["receive_timestamp"] = format_iso8601(m.header.receive_wall_ns, TsPrecision::kNanoseconds);
        o["asset_id"] = pmdf::id256_is_zero(m.header.asset_id)
                            ? std::string()
                            : pmdf::id256_to_decimal(m.header.asset_id);
        o["detail"] = describe(m);
        std::printf("%s\n", json::serialize(o).c_str());
      } else {
        std::printf("%-8llu %-24s %-17s %s\n",
                    static_cast<unsigned long long>(m.header.capture_sequence),
                    format_iso8601(m.header.source_timestamp_ns, m.header.source_precision).c_str(),
                    pmdf::to_string(m.header.type), describe(m).c_str());
      }
    }
    if (limit != 0 && emitted >= limit) break;
  }

  const auto& stats = feed->stats();
  std::fprintf(stderr,
               "\nreplayed %llu message(s) [%s .. %s]\n  trades=%llu book_updates=%llu "
               "snapshots=%llu gaps=%llu\n",
               static_cast<unsigned long long>(stats.messages),
               format_iso8601(stats.first_ns, TsPrecision::kMilliseconds).c_str(),
               format_iso8601(stats.last_ns, TsPrecision::kMilliseconds).c_str(),
               static_cast<unsigned long long>(stats.trades),
               static_cast<unsigned long long>(stats.book_updates),
               static_cast<unsigned long long>(stats.snapshots),
               static_cast<unsigned long long>(stats.gaps));
  return stats.messages == 0 ? 1 : 0;
}

}  // namespace pmdata::cli
