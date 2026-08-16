#include <cstdio>

#include "cli/commands.h"
#include "cli/common.h"
#include "collect/collector.h"
#include "core/clock.h"
#include "pmdata/version.h"

namespace pmdata::cli {
namespace {

bool apply_duration(const std::string& text, std::int64_t* out) {
  return parse_duration(text, out);
}

// Config file entries are overridden by anything given on the command line.
void apply_config(const std::optional<ConfigFile>& config, collect::CollectorConfig* c) {
  if (!config) return;
  if (auto v = config->get_string("collector.output_directory")) c->output_root = *v;
  if (auto v = config->get_duration_ns("collector.prewarm")) c->prewarm_ns = *v;
  if (auto v = config->get_duration_ns("collector.snapshot_interval")) c->snapshot_interval_ns = *v;
  if (auto v = config->get_duration_ns("collector.duration")) c->duration_ns = *v;
  if (auto v = config->get_duration_ns("collector.linger_after_end")) c->linger_after_end_ns = *v;
  if (auto v = config->get_bool("collector.store_raw")) c->store_raw = *v;
  if (auto v = config->get_int("collector.queue_capacity")) {
    c->queue_capacity = static_cast<std::size_t>(*v);
  }
  if (auto v = config->get_int("collector.io_threads")) c->io_threads = static_cast<int>(*v);
  if (auto v = config->get_int("collector.worker_threads")) c->worker_threads = static_cast<int>(*v);
  if (auto v = config->get_string("storage.index")) {
    if (*v != "sqlite") {
      log_warn("unsupported_index_backend", {{"requested", *v}, {"using", "sqlite"}});
    }
  }
  for (const auto& symbol : config->get_list("markets")) c->symbols.push_back(symbol);

  // Custom families: market_families.<SYMBOL>: <series-slug>
  for (const auto& symbol : config->child_keys("market_families")) {
    const auto slug = config->get_string("market_families." + symbol);
    if (!slug) continue;
    market::FamilySpec spec;
    spec.symbol = symbol;
    spec.series_slug = *slug;
    spec.description = "configured in " + config->path();
    c->families.add(spec);
  }
}

}  // namespace

int cmd_collect(const Args& args) {
  po::options_description options("collect options");
  options.add_options()
      ("market,m", po::value<std::vector<std::string>>()->composing(),
       "rolling market family symbol (BTC5M, ETH15M, ...); repeatable")
      ("market-id", po::value<std::vector<std::uint64_t>>()->composing(),
       "explicit Gamma market id; repeatable")
      ("slug", po::value<std::vector<std::string>>()->composing(),
       "explicit market slug; repeatable")
      ("output,o", po::value<std::string>(), "output data directory (default ./data)")
      ("duration", po::value<std::string>(), "stop after this long (e.g. 1h, 30m); default indefinite")
      ("duration-mode", po::value<std::string>()->default_value("graceful"),
       "graceful (finish active markets) or immediate")
      ("prewarm", po::value<std::string>(), "start the next market this early (default 15s)")
      ("snapshot-interval", po::value<std::string>(), "periodic book snapshot interval (default 30s)")
      ("linger", po::value<std::string>(), "keep collecting this long past market end (default 30s)")
      ("raw", po::bool_switch(), "store raw upstream frames (default on)")
      ("no-raw", po::bool_switch(), "do not store raw upstream frames")
      ("force", po::bool_switch(), "shut down immediately on the first signal")
      ("json-status", po::bool_switch(), "emit status as JSON log lines instead of a live display")
      ("io-threads", po::value<int>(), "WebSocket I/O threads (default 2)")
      ("worker-threads", po::value<int>(), "decode/write worker threads (default 2)")
      ("queue-capacity", po::value<std::size_t>(), "per-market ingest queue depth (default 65536)");
  options.add(common_options());

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, {}, "Usage: pmdata collect [--market SYMBOL] [--market-id ID] ...",
                  &vm, &exit_code)) {
    return exit_code;
  }

  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;

  collect::CollectorConfig c;
  apply_config(config, &c);

  if (vm.count("market") != 0) {
    for (const auto& s : vm["market"].as<std::vector<std::string>>()) c.symbols.push_back(s);
  }
  if (vm.count("market-id") != 0) c.market_ids = vm["market-id"].as<std::vector<std::uint64_t>>();
  if (vm.count("slug") != 0) c.slugs = vm["slug"].as<std::vector<std::string>>();
  if (vm.count("output") != 0) c.output_root = vm["output"].as<std::string>();

  if (vm.count("duration") != 0 && !apply_duration(vm["duration"].as<std::string>(), &c.duration_ns)) {
    std::fprintf(stderr, "pmdata: invalid --duration\n");
    return 2;
  }
  if (vm.count("prewarm") != 0 && !apply_duration(vm["prewarm"].as<std::string>(), &c.prewarm_ns)) {
    std::fprintf(stderr, "pmdata: invalid --prewarm\n");
    return 2;
  }
  if (vm.count("snapshot-interval") != 0 &&
      !apply_duration(vm["snapshot-interval"].as<std::string>(), &c.snapshot_interval_ns)) {
    std::fprintf(stderr, "pmdata: invalid --snapshot-interval\n");
    return 2;
  }
  if (vm.count("linger") != 0 &&
      !apply_duration(vm["linger"].as<std::string>(), &c.linger_after_end_ns)) {
    std::fprintf(stderr, "pmdata: invalid --linger\n");
    return 2;
  }

  const std::string mode = vm["duration-mode"].as<std::string>();
  if (mode == "immediate") {
    c.duration_mode = collect::DurationMode::kImmediate;
  } else if (mode != "graceful") {
    std::fprintf(stderr, "pmdata: --duration-mode must be graceful or immediate\n");
    return 2;
  }

  if (vm["no-raw"].as<bool>()) c.store_raw = false;
  if (vm["raw"].as<bool>()) c.store_raw = true;
  c.force = vm["force"].as<bool>();
  c.json_status = vm["json-status"].as<bool>();
  c.status_display = !c.json_status && !vm["quiet"].as<bool>();
  if (vm.count("io-threads") != 0) c.io_threads = vm["io-threads"].as<int>();
  if (vm.count("worker-threads") != 0) c.worker_threads = vm["worker-threads"].as<int>();
  if (vm.count("queue-capacity") != 0) c.queue_capacity = vm["queue-capacity"].as<std::size_t>();

  if (c.symbols.empty() && c.market_ids.empty() && c.slugs.empty()) {
    std::fprintf(stderr,
                 "pmdata: nothing to collect. Pass --market SYMBOL, --market-id ID or --slug SLUG.\n");
    return 2;
  }

  std::printf("Polymarket Data Collector v%s\n\n", kCollectorVersion);
  for (const auto& s : c.symbols) std::printf("Resolving market family: %s\n", s.c_str());

  collect::Collector collector(std::move(c));
  return collector.run();
}

}  // namespace pmdata::cli
