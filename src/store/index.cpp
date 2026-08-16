#include "store/index.h"

#include <sqlite3.h>

#include <boost/json.hpp>
#include <cstdio>
#include <vector>

#include "core/log.h"

namespace pmdata::store {
namespace {

namespace json = boost::json;

constexpr const char* kSchema = R"sql(
CREATE TABLE IF NOT EXISTS captures (
  capture_dir       TEXT PRIMARY KEY,
  market_id         INTEGER NOT NULL,
  condition_id      TEXT,
  slug              TEXT,
  symbol            TEXT,
  question          TEXT,
  start_time        TEXT,
  end_time          TEXT,
  capture_start     TEXT,
  capture_end       TEXT,
  event_count       INTEGER DEFAULT 0,
  trade_count       INTEGER DEFAULT 0,
  book_event_count  INTEGER DEFAULT 0,
  snapshot_count    INTEGER DEFAULT 0,
  first_sequence    INTEGER DEFAULT 0,
  last_sequence     INTEGER DEFAULT 0,
  gap_count         INTEGER DEFAULT 0,
  file_size         INTEGER DEFAULT 0,
  checksum          TEXT,
  schema_version    INTEGER DEFAULT 0,
  collector_version TEXT,
  status            TEXT
);
CREATE INDEX IF NOT EXISTS captures_symbol ON captures(symbol);
CREATE INDEX IF NOT EXISTS captures_market ON captures(market_id);
CREATE INDEX IF NOT EXISTS captures_start ON captures(capture_start);
CREATE INDEX IF NOT EXISTS captures_status ON captures(status);
)sql";

std::string column_text(sqlite3_stmt* stmt, int i) {
  const auto* text = sqlite3_column_text(stmt, i);
  return text == nullptr ? std::string() : reinterpret_cast<const char*>(text);
}

std::uint64_t column_u64(sqlite3_stmt* stmt, int i) {
  return static_cast<std::uint64_t>(sqlite3_column_int64(stmt, i));
}

std::string json_string(const json::object& o, std::string_view key) {
  const auto it = o.find(key);
  if (it == o.end()) return {};
  if (it->value().is_string()) return std::string(it->value().get_string());
  if (it->value().is_int64()) return std::to_string(it->value().get_int64());
  if (it->value().is_uint64()) return std::to_string(it->value().get_uint64());
  return {};
}

std::uint64_t json_u64(const json::object& o, std::string_view key) {
  const auto it = o.find(key);
  if (it == o.end()) return 0;
  if (it->value().is_uint64()) return it->value().get_uint64();
  if (it->value().is_int64() && it->value().get_int64() >= 0) {
    return static_cast<std::uint64_t>(it->value().get_int64());
  }
  if (it->value().is_string()) {
    try {
      return std::stoull(std::string(it->value().get_string()));
    } catch (...) {
      return 0;
    }
  }
  return 0;
}

}  // namespace

Index::~Index() {
  if (db_ != nullptr) sqlite3_close(db_);
}

bool Index::exec(const char* sql) {
  char* err = nullptr;
  if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
    last_error_ = err == nullptr ? "unknown sqlite error" : err;
    sqlite3_free(err);
    return false;
  }
  return true;
}

bool Index::open(const std::filesystem::path& db_path) {
  std::error_code ec;
  std::filesystem::create_directories(db_path.parent_path(), ec);

  if (sqlite3_open_v2(db_path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
      SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    return false;
  }
  sqlite3_busy_timeout(db_, 5000);
  if (!exec("PRAGMA journal_mode=WAL;")) return false;
  if (!exec("PRAGMA synchronous=NORMAL;")) return false;
  return exec(kSchema);
}

bool Index::upsert(const IndexRecord& r) {
  static constexpr const char* kSql = R"sql(
INSERT INTO captures (capture_dir, market_id, condition_id, slug, symbol, question, start_time,
                      end_time, capture_start, capture_end, event_count, trade_count,
                      book_event_count, snapshot_count, first_sequence, last_sequence, gap_count,
                      file_size, checksum, schema_version, collector_version, status)
VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21,?22)
ON CONFLICT(capture_dir) DO UPDATE SET
  market_id=excluded.market_id, condition_id=excluded.condition_id, slug=excluded.slug,
  symbol=excluded.symbol, question=excluded.question, start_time=excluded.start_time,
  end_time=excluded.end_time, capture_start=excluded.capture_start,
  capture_end=excluded.capture_end, event_count=excluded.event_count,
  trade_count=excluded.trade_count, book_event_count=excluded.book_event_count,
  snapshot_count=excluded.snapshot_count, first_sequence=excluded.first_sequence,
  last_sequence=excluded.last_sequence, gap_count=excluded.gap_count,
  file_size=excluded.file_size, checksum=excluded.checksum,
  schema_version=excluded.schema_version, collector_version=excluded.collector_version,
  status=excluded.status;
)sql";

  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_, kSql, -1, &stmt, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    return false;
  }

  int i = 1;
  sqlite3_bind_text(stmt, i++, r.capture_dir.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.market_id));
  sqlite3_bind_text(stmt, i++, r.condition_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.slug.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.symbol.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.question.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.start_time.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.end_time.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.capture_start.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.capture_end.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.event_count));
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.trade_count));
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.book_event_count));
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.snapshot_count));
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.first_sequence));
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.last_sequence));
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.gap_count));
  sqlite3_bind_int64(stmt, i++, static_cast<sqlite3_int64>(r.file_size));
  sqlite3_bind_text(stmt, i++, r.checksum.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, i++, r.schema_version);
  sqlite3_bind_text(stmt, i++, r.collector_version.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, i++, r.status.c_str(), -1, SQLITE_TRANSIENT);

  const int rc = sqlite3_step(stmt);
  if (rc != SQLITE_DONE) last_error_ = sqlite3_errmsg(db_);
  sqlite3_finalize(stmt);
  return rc == SQLITE_DONE;
}

std::vector<IndexRecord> Index::search(const SearchQuery& query) {
  std::string sql =
      "SELECT capture_dir, market_id, condition_id, slug, symbol, question, start_time, end_time, "
      "capture_start, capture_end, event_count, trade_count, book_event_count, snapshot_count, "
      "first_sequence, last_sequence, gap_count, file_size, checksum, schema_version, "
      "collector_version, status FROM captures WHERE 1=1";

  std::vector<std::string> binds;
  if (query.symbol) {
    sql += " AND upper(symbol) = upper(?)";
    binds.push_back(*query.symbol);
  }
  if (query.date) {
    sql += " AND capture_start LIKE ?";
    binds.push_back(*query.date + "%");
  }
  if (query.slug) {
    sql += " AND slug = ?";
    binds.push_back(*query.slug);
  }
  if (query.market_id) {
    sql += " AND market_id = ?";
    binds.push_back(std::to_string(*query.market_id));
  }
  if (query.status) {
    sql += " AND upper(status) = upper(?)";
    binds.push_back(*query.status);
  }
  if (query.text) {
    sql += " AND (question LIKE ? OR slug LIKE ?)";
    binds.push_back("%" + *query.text + "%");
    binds.push_back("%" + *query.text + "%");
  }
  sql += " ORDER BY capture_start DESC LIMIT " + std::to_string(query.limit > 0 ? query.limit : 50);

  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    return {};
  }
  for (std::size_t i = 0; i < binds.size(); ++i) {
    sqlite3_bind_text(stmt, static_cast<int>(i + 1), binds[i].c_str(), -1, SQLITE_TRANSIENT);
  }

  std::vector<IndexRecord> out;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    IndexRecord r;
    int i = 0;
    r.capture_dir = column_text(stmt, i++);
    r.market_id = column_u64(stmt, i++);
    r.condition_id = column_text(stmt, i++);
    r.slug = column_text(stmt, i++);
    r.symbol = column_text(stmt, i++);
    r.question = column_text(stmt, i++);
    r.start_time = column_text(stmt, i++);
    r.end_time = column_text(stmt, i++);
    r.capture_start = column_text(stmt, i++);
    r.capture_end = column_text(stmt, i++);
    r.event_count = column_u64(stmt, i++);
    r.trade_count = column_u64(stmt, i++);
    r.book_event_count = column_u64(stmt, i++);
    r.snapshot_count = column_u64(stmt, i++);
    r.first_sequence = column_u64(stmt, i++);
    r.last_sequence = column_u64(stmt, i++);
    r.gap_count = column_u64(stmt, i++);
    r.file_size = column_u64(stmt, i++);
    r.checksum = column_text(stmt, i++);
    r.schema_version = sqlite3_column_int(stmt, i++);
    r.collector_version = column_text(stmt, i++);
    r.status = column_text(stmt, i++);
    out.push_back(std::move(r));
  }
  sqlite3_finalize(stmt);
  return out;
}

std::optional<IndexRecord> Index::get(const std::string& capture_dir) {
  SearchQuery q;
  q.limit = 1;
  auto all = search(q);
  for (auto& r : all) {
    if (r.capture_dir == capture_dir) return r;
  }
  // Fall back to a direct lookup, since search() has no dir filter.
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT status FROM captures WHERE capture_dir = ?", -1, &stmt,
                         nullptr) != SQLITE_OK) {
    return std::nullopt;
  }
  sqlite3_bind_text(stmt, 1, capture_dir.c_str(), -1, SQLITE_TRANSIENT);
  std::optional<IndexRecord> found;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    IndexRecord r;
    r.capture_dir = capture_dir;
    r.status = column_text(stmt, 0);
    found = r;
  }
  sqlite3_finalize(stmt);
  return found;
}

bool Index::remove(const std::string& capture_dir) {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_, "DELETE FROM captures WHERE capture_dir = ?", -1, &stmt, nullptr) !=
      SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    return false;
  }
  sqlite3_bind_text(stmt, 1, capture_dir.c_str(), -1, SQLITE_TRANSIENT);
  const int rc = sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  return rc == SQLITE_DONE;
}

std::uint64_t Index::count() {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM captures", -1, &stmt, nullptr) != SQLITE_OK) {
    return 0;
  }
  std::uint64_t n = 0;
  if (sqlite3_step(stmt) == SQLITE_ROW) n = column_u64(stmt, 0);
  sqlite3_finalize(stmt);
  return n;
}

std::optional<IndexRecord> record_from_metadata(const std::filesystem::path& capture_dir) {
  const auto path = capture_dir / "metadata.json";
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
  const auto value = json::parse(text, ec);
  if (ec || !value.is_object()) return std::nullopt;
  const auto& root = value.get_object();

  IndexRecord r;
  r.capture_dir = std::filesystem::absolute(capture_dir).string();
  r.status = json_string(root, "status");
  r.collector_version = json_string(root, "collector_version");
  r.schema_version = static_cast<int>(json_u64(root, "schema_version"));

  const auto market_it = root.find("market");
  if (market_it != root.end() && market_it->value().is_object()) {
    const auto& m = market_it->value().get_object();
    r.market_id = json_u64(m, "market_id");
    r.condition_id = json_string(m, "condition_id");
    r.slug = json_string(m, "slug");
    r.symbol = json_string(m, "symbol");
    r.question = json_string(m, "question");
    r.start_time = json_string(m, "start_time");
    r.end_time = json_string(m, "end_time");
  }

  const auto capture_it = root.find("capture");
  if (capture_it != root.end() && capture_it->value().is_object()) {
    const auto& c = capture_it->value().get_object();
    r.capture_start = json_string(c, "capture_start");
    r.capture_end = json_string(c, "capture_end");
    r.event_count = json_u64(c, "event_count");
    r.trade_count = json_u64(c, "trade_count");
    r.book_event_count = json_u64(c, "book_event_count");
    r.snapshot_count = json_u64(c, "snapshot_count");
    r.first_sequence = json_u64(c, "first_sequence");
    r.last_sequence = json_u64(c, "last_sequence");
    r.gap_count = json_u64(c, "gap_count");
  }

  const auto files_it = root.find("files");
  if (files_it != root.end() && files_it->value().is_array()) {
    for (const auto& file : files_it->value().get_array()) {
      if (!file.is_object()) continue;
      const auto& o = file.get_object();
      r.file_size += json_u64(o, "bytes");
      if (json_string(o, "name") == "events.pmdf") r.checksum = json_string(o, "sha256");
    }
  }
  return r;
}

std::vector<std::filesystem::path> find_captures(const std::filesystem::path& root) {
  std::vector<std::filesystem::path> out;
  std::error_code ec;
  if (!std::filesystem::exists(root, ec)) return out;
  for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
       it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (it->is_regular_file(ec) && it->path().filename() == "metadata.json") {
      out.push_back(it->path().parent_path());
    }
  }
  return out;
}

}  // namespace pmdata::store
