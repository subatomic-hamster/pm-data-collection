#include <boost/asio/io_context.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/json.hpp>
#include <chrono>
#include <cstdio>
#include <thread>

#include "cli/commands.h"
#include "cli/common.h"
#include "core/hash.h"
#include "market/resolver.h"
#include "net/http.h"
#include "net/polymarket.h"
#include "net/ws.h"
#include "pmdata/version.h"
#include "pmdf/pmdf.h"
#include "store/index.h"
#include "verify/verify.h"

namespace pmdata::cli {
namespace {

namespace json = boost::json;
namespace asio = boost::asio;

struct Check {
  std::string name;
  bool ok = false;
  std::string detail;
};

void print_check(const Check& c) {
  std::printf("  %s %-26s %s\n", c.ok ? "✓" : "✗", c.name.c_str(), c.detail.c_str());
}

std::optional<json::object> read_json_file(const std::filesystem::path& path) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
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

bool write_json_file(const std::filesystem::path& path, const json::object& value) {
  auto tmp = path;
  tmp += ".partial";
  std::FILE* f = std::fopen(tmp.c_str(), "wb");
  if (f == nullptr) return false;
  const std::string text = json::serialize(value);
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  std::fputc('\n', f);
  std::fclose(f);
  if (!ok) return false;
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  return !ec;
}

}  // namespace

int cmd_version(const Args&) {
  std::printf("pmdata %s\n", kCollectorVersion);
  std::printf("PMDF schema version %u\n", pmdf::kSchemaVersion);
  std::printf("venue: polymarket (CLOB market channel + Gamma discovery)\n");
  return 0;
}

int cmd_search(const Args& args) {
  po::options_description options("search options");
  options.add_options()
      ("market,m", po::value<std::string>(), "market family symbol (BTC5M, ...)")
      ("date", po::value<std::string>(), "capture date, YYYY-MM-DD")
      ("market-id", po::value<std::uint64_t>(), "Gamma market id")
      ("slug", po::value<std::string>(), "market slug")
      ("status", po::value<std::string>(), "COMPLETE, INCOMPLETE, ...")
      ("text", po::value<std::string>(), "substring of the question or slug")
      ("data-dir", po::value<std::string>(), "data directory (default ./data)")
      ("reindex", po::bool_switch(), "rebuild the index from capture metadata first")
      ("limit", po::value<int>()->default_value(50), "maximum rows")
      ("json", po::bool_switch(), "machine-readable output");
  options.add(common_options());

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, {}, "Usage: pmdata search [--market BTC5M] [--date 2026-08-15]",
                  &vm, &exit_code)) {
    return exit_code;
  }
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;

  const std::filesystem::path root = default_data_dir(config, vm);
  store::Index index;
  if (!index.open(root / "index.sqlite")) {
    std::fprintf(stderr, "pmdata: cannot open index: %s\n", index.last_error().c_str());
    return 1;
  }

  if (vm["reindex"].as<bool>()) {
    std::uint64_t indexed = 0;
    for (const auto& dir : store::find_captures(root)) {
      auto record = store::record_from_metadata(dir);
      if (record && index.upsert(*record)) ++indexed;
    }
    std::fprintf(stderr, "reindexed %llu capture(s)\n", static_cast<unsigned long long>(indexed));
  }

  store::SearchQuery query;
  if (vm.count("market") != 0) query.symbol = vm["market"].as<std::string>();
  if (vm.count("date") != 0) query.date = vm["date"].as<std::string>();
  if (vm.count("market-id") != 0) query.market_id = vm["market-id"].as<std::uint64_t>();
  if (vm.count("slug") != 0) query.slug = vm["slug"].as<std::string>();
  if (vm.count("status") != 0) query.status = vm["status"].as<std::string>();
  if (vm.count("text") != 0) query.text = vm["text"].as<std::string>();
  query.limit = vm["limit"].as<int>();

  const auto rows = index.search(query);
  if (vm["json"].as<bool>()) {
    json::array out;
    for (const auto& r : rows) {
      json::object o;
      o["capture_dir"] = r.capture_dir;
      o["market_id"] = r.market_id;
      o["symbol"] = r.symbol;
      o["slug"] = r.slug;
      o["question"] = r.question;
      o["capture_start"] = r.capture_start;
      o["capture_end"] = r.capture_end;
      o["event_count"] = r.event_count;
      o["trade_count"] = r.trade_count;
      o["gap_count"] = r.gap_count;
      o["status"] = r.status;
      o["checksum"] = r.checksum;
      out.push_back(o);
    }
    std::printf("%s\n", json::serialize(out).c_str());
    return rows.empty() ? 1 : 0;
  }

  if (rows.empty()) {
    std::printf("No captures matched (index holds %llu).\n",
                static_cast<unsigned long long>(index.count()));
    return 1;
  }
  std::printf("%-20s %-9s %-11s %-10s %8s %7s %5s\n", "CAPTURE START", "SYMBOL", "MARKET",
              "STATUS", "EVENTS", "TRADES", "GAPS");
  for (const auto& r : rows) {
    std::printf("%-20s %-9s %-11llu %-10s %8llu %7llu %5llu\n", r.capture_start.substr(0, 19).c_str(),
                r.symbol.empty() ? "-" : r.symbol.c_str(),
                static_cast<unsigned long long>(r.market_id), r.status.c_str(),
                static_cast<unsigned long long>(r.event_count),
                static_cast<unsigned long long>(r.trade_count),
                static_cast<unsigned long long>(r.gap_count));
    std::printf("    %s\n", r.capture_dir.c_str());
  }
  return 0;
}

int cmd_doctor(const Args& args) {
  po::options_description options("doctor options");
  options.add_options()
      ("data-dir", po::value<std::string>(), "data directory to test (default ./data)")
      ("symbol", po::value<std::string>()->default_value("BTC5M"), "family to test discovery with")
      ("no-websocket", po::bool_switch(), "skip the live WebSocket test")
      ("json", po::bool_switch(), "machine-readable output");
  options.add(common_options());

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, {}, "Usage: pmdata doctor", &vm, &exit_code)) return exit_code;
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;

  std::vector<Check> checks;
  net::HttpClient http("pmdata/" + std::string(kCollectorVersion));
  net::PolymarketApi api(http);

  // REST connectivity
  {
    Check c{"REST (Gamma)", false, ""};
    const auto response = http.get(std::string(net::kGammaBase) + "/markets", {{"limit", "1"}}, 1);
    if (response && response->status == 200) {
      c.ok = true;
      c.detail = "200 in " + std::to_string(response->elapsed_ns / 1'000'000) + " ms";
    } else {
      c.detail = http.last_error();
    }
    checks.push_back(c);
  }
  {
    Check c{"REST (CLOB)", false, ""};
    std::string detail;
    c.ok = api.reachable(&detail);
    c.detail = detail;
    checks.push_back(c);
  }

  // Market discovery
  std::vector<std::string> tokens;
  {
    Check c{"Market discovery", false, ""};
    market::Resolver resolver(api, market::FamilyRegistry::with_defaults());
    auto schedule = resolver.resolve_family(vm["symbol"].as<std::string>(), wall_now_ns());
    if (schedule && schedule->current) {
      c.ok = true;
      c.detail = schedule->current->slug + " ends " + schedule->current->end_iso;
      tokens = schedule->current->token_ids;
    } else {
      c.detail = "could not resolve " + vm["symbol"].as<std::string>();
    }
    checks.push_back(c);
  }

  // WebSocket connectivity
  if (!vm["no-websocket"].as<bool>()) {
    Check c{"WebSocket", false, "no market to subscribe to"};
    if (!tokens.empty()) {
      asio::io_context io;
      asio::ssl::context ssl(asio::ssl::context::tlsv12_client);
      ssl.set_default_verify_paths();
      ssl.set_verify_mode(asio::ssl::verify_peer);

      std::atomic<int> frames{0};
      std::atomic<bool> connected{false};
      net::WsConfig ws_config;
      ws_config.url = net::kMarketWsUrl;
      ws_config.asset_ids = tokens;
      ws_config.label = "doctor";

      net::WsCallbacks callbacks;
      callbacks.on_connected = [&](std::uint32_t, std::uint32_t) { connected.store(true); };
      callbacks.on_message = [&](std::string&&, std::int64_t, std::int64_t, std::uint32_t) {
        frames.fetch_add(1);
      };

      auto session = net::WsSession::create(io, ssl, ws_config, callbacks);
      session->start();
      std::thread runner([&io] { io.run(); });
      for (int i = 0; i < 150 && frames.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      session->stop();
      io.stop();
      runner.join();

      c.ok = frames.load() > 0;
      c.detail = c.ok ? std::to_string(frames.load()) + " frame(s) received"
                      : (connected.load() ? "connected but no data" : "could not connect");
    }
    checks.push_back(c);
  }

  // Clocks
  {
    const auto diagnostics = probe_clocks();
    Check c{"High-resolution clocks", true, ""};
    c.detail = "realtime res " + std::to_string(diagnostics.realtime_resolution_ns) + " ns, " +
               (diagnostics.monotonic_raw_available ? "CLOCK_MONOTONIC_RAW available"
                                                    : "CLOCK_MONOTONIC only") +
               ", read cost " + std::to_string(diagnostics.wall_call_cost_ns) + " ns";
    c.ok = diagnostics.realtime_resolution_ns <= 1000;
    checks.push_back(c);

    Check sync{"System clock sync", diagnostics.ntp_synchronised, ""};
    sync.detail = diagnostics.ntp_status + ", max error " +
                  std::to_string(diagnostics.ntp_max_error_us) + " us" +
                  (diagnostics.ntp_synchronised
                       ? ""
                       : " (source-to-receive latency will not be meaningful)");
    checks.push_back(sync);
  }

  // Storage
  const std::filesystem::path root = default_data_dir(config, vm);
  {
    Check c{"Write permissions", false, root.string()};
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    const auto probe = root / ".pmdata-write-test";
    std::FILE* f = std::fopen(probe.c_str(), "wb");
    if (f != nullptr) {
      std::fputs("ok", f);
      std::fclose(f);
      std::filesystem::remove(probe, ec);
      c.ok = true;
      c.detail = root.string() + " writable";
    } else {
      c.detail = "cannot write to " + root.string();
    }
    checks.push_back(c);
  }
  {
    Check c{"Disk space", false, ""};
    std::error_code ec;
    const auto space = std::filesystem::space(root, ec);
    if (!ec) {
      const double gb = static_cast<double>(space.available) / (1024.0 * 1024.0 * 1024.0);
      char buf[64];
      std::snprintf(buf, sizeof(buf), "%.1f GB available", gb);
      c.detail = buf;
      c.ok = space.available > 512ull * 1024 * 1024;
    } else {
      c.detail = ec.message();
    }
    checks.push_back(c);
  }
  {
    Check c{"Index database", false, ""};
    store::Index index;
    if (index.open(root / "index.sqlite")) {
      c.ok = true;
      c.detail = std::to_string(index.count()) + " capture(s) indexed";
    } else {
      c.detail = index.last_error();
    }
    checks.push_back(c);
  }
  {
    Check c{"PMDF schema", true, "writing v" + std::to_string(pmdf::kSchemaVersion) +
                                     ", reads v1.." + std::to_string(pmdf::kSchemaVersion)};
    checks.push_back(c);
  }

  const bool all_ok = std::all_of(checks.begin(), checks.end(), [](const Check& c) { return c.ok; });

  if (vm["json"].as<bool>()) {
    json::array out;
    for (const auto& c : checks) {
      json::object o;
      o["check"] = c.name;
      o["ok"] = c.ok;
      o["detail"] = c.detail;
      out.push_back(o);
    }
    json::object root_object;
    root_object["ok"] = all_ok;
    root_object["checks"] = out;
    std::printf("%s\n", json::serialize(root_object).c_str());
    return all_ok ? 0 : 1;
  }

  std::printf("pmdata doctor\n-------------\n");
  for (const auto& c : checks) print_check(c);
  std::printf("\n%s\n", all_ok ? "All checks passed." : "Some checks failed.");
  return all_ok ? 0 : 1;
}

int cmd_recover(const Args& args) {
  po::options_description options("recover options");
  options.add_options()
      ("data-dir", po::value<std::string>(), "data directory (default ./data)")
      ("dry-run", po::bool_switch(), "report without modifying anything")
      ("json", po::bool_switch(), "machine-readable output");
  options.add(common_options());

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, {}, "Usage: pmdata recover [--data-dir ./data]", &vm,
                  &exit_code)) {
    return exit_code;
  }
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;

  const std::filesystem::path root = default_data_dir(config, vm);
  const bool dry_run = vm["dry-run"].as<bool>();

  store::Index index;
  const bool index_ok = index.open(root / "index.sqlite");

  json::array results;
  std::uint64_t recovered = 0;
  std::uint64_t inspected = 0;

  for (const auto& dir : store::find_captures(root)) {
    ++inspected;
    auto metadata = read_json_file(dir / "metadata.json");
    if (!metadata) continue;

    const auto status_it = metadata->find("status");
    const std::string status =
        (status_it != metadata->end() && status_it->value().is_string())
            ? std::string(status_it->value().get_string())
            : std::string("INVALID");
    if (status == "COMPLETE") continue;

    // Promote any *.partial files that were never renamed.
    std::vector<std::string> promoted;
    for (const char* name : {"events.pmdf", "snapshots.pmdf"}) {
      const auto final_path = dir / name;
      auto partial = final_path;
      partial += ".partial";
      if (std::filesystem::exists(partial) && !std::filesystem::exists(final_path)) {
        if (!dry_run) {
          std::error_code ec;
          std::filesystem::rename(partial, final_path, ec);
          if (ec) continue;
        }
        promoted.push_back(name);
      }
    }
    {
      const auto final_path = dir / "raw" / "raw.rawlog";
      auto partial = final_path;
      partial += ".partial";
      if (std::filesystem::exists(partial) && !std::filesystem::exists(final_path)) {
        if (!dry_run) {
          std::error_code ec;
          std::filesystem::rename(partial, final_path, ec);
        }
        promoted.push_back("raw/raw.rawlog");
      }
    }

    // Re-derive counts and checksums from what actually survived. In dry-run
    // nothing was promoted, so read the .partial file directly.
    verify::Options verify_options;
    verify_options.check_checksums = false;
    std::filesystem::path scan_target = dir;
    if (dry_run && !std::filesystem::exists(dir / "events.pmdf")) {
      auto partial = dir / "events.pmdf";
      partial += ".partial";
      if (std::filesystem::exists(partial)) scan_target = partial;
    }
    const auto report = verify::verify_capture(scan_target, verify_options);

    json::object entry;
    entry["capture_dir"] = dir.string();
    entry["previous_status"] = status;
    entry["status"] = "INCOMPLETE";
    entry["events"] = report.message_count;
    entry["trades"] = report.trade_count;
    entry["gaps"] = report.gap_count;
    json::array promoted_json;
    for (const auto& p : promoted) promoted_json.push_back(json::string(p));
    entry["promoted"] = promoted_json;

    if (!dry_run) {
      json::array files;
      for (const char* name : {"events.pmdf", "snapshots.pmdf", "raw/raw.rawlog"}) {
        const auto path = dir / name;
        if (!std::filesystem::exists(path)) continue;
        std::error_code ec;
        json::object file;
        file["name"] = name;
        file["bytes"] = static_cast<std::uint64_t>(std::filesystem::file_size(path, ec));
        file["sha256"] = sha256_file(path);
        files.push_back(file);
      }
      (*metadata)["files"] = files;
      (*metadata)["status"] = "INCOMPLETE";
      if (auto capture_it = metadata->find("capture");
          capture_it != metadata->end() && capture_it->value().is_object()) {
        auto& capture = capture_it->value().get_object();
        capture["status"] = "INCOMPLETE";
        capture["event_count"] = report.message_count;
        capture["trade_count"] = report.trade_count;
        capture["gap_count"] = report.gap_count;
        capture["recovered"] = true;
      }
      (*metadata)["recovered_at"] = format_iso8601(wall_now_ns());

      if (write_json_file(dir / "metadata.json", *metadata)) {
        ++recovered;
        if (index_ok) {
          auto record = store::record_from_metadata(dir);
          if (record) index.upsert(*record);
        }
      }
    } else {
      ++recovered;
    }
    results.push_back(entry);
  }

  if (vm["json"].as<bool>()) {
    json::object root_object;
    root_object["inspected"] = inspected;
    root_object["recovered"] = recovered;
    root_object["dry_run"] = dry_run;
    root_object["captures"] = results;
    std::printf("%s\n", json::serialize(root_object).c_str());
    return 0;
  }

  std::printf("Scanned %llu capture(s) under %s\n", static_cast<unsigned long long>(inspected),
              root.c_str());
  for (const auto& entry : results) {
    const auto& o = entry.get_object();
    std::printf("  %s\n    %s -> INCOMPLETE, events=%llu trades=%llu gaps=%llu\n",
                std::string(o.at("capture_dir").get_string()).c_str(),
                std::string(o.at("previous_status").get_string()).c_str(),
                static_cast<unsigned long long>(o.at("events").to_number<std::uint64_t>()),
                static_cast<unsigned long long>(o.at("trades").to_number<std::uint64_t>()),
                static_cast<unsigned long long>(o.at("gaps").to_number<std::uint64_t>()));
  }
  if (results.empty()) {
    std::printf("No incomplete captures found.\n");
  } else {
    std::printf("\n%s %llu capture(s).\n", dry_run ? "Would recover" : "Recovered",
                static_cast<unsigned long long>(recovered));
  }
  return 0;
}

}  // namespace pmdata::cli
