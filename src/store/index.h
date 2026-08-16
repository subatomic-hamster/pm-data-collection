#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace pmdata::store {

// One row per capture. Mirrors what metadata.json records, so the index can
// always be rebuilt from the captures themselves -- the files are the source of
// truth, this is only an access path.
struct IndexRecord {
  std::string capture_dir;
  std::uint64_t market_id = 0;
  std::string condition_id;
  std::string slug;
  std::string symbol;
  std::string question;
  std::string start_time;
  std::string end_time;
  std::string capture_start;
  std::string capture_end;
  std::uint64_t event_count = 0;
  std::uint64_t trade_count = 0;
  std::uint64_t book_event_count = 0;
  std::uint64_t snapshot_count = 0;
  std::uint64_t first_sequence = 0;
  std::uint64_t last_sequence = 0;
  std::uint64_t gap_count = 0;
  std::uint64_t file_size = 0;
  std::string checksum;  // events.pmdf sha256
  int schema_version = 0;
  std::string collector_version;
  std::string status;
};

struct SearchQuery {
  std::optional<std::string> symbol;
  std::optional<std::string> date;  // YYYY-MM-DD, matched against capture_start
  std::optional<std::string> slug;
  std::optional<std::uint64_t> market_id;
  std::optional<std::string> status;
  std::optional<std::string> text;  // substring of question/slug
  int limit = 50;
};

class Index {
 public:
  Index() = default;
  ~Index();
  Index(const Index&) = delete;
  Index& operator=(const Index&) = delete;

  bool open(const std::filesystem::path& db_path);
  bool upsert(const IndexRecord& record);
  std::vector<IndexRecord> search(const SearchQuery& query);
  std::optional<IndexRecord> get(const std::string& capture_dir);
  bool remove(const std::string& capture_dir);
  std::uint64_t count();

  const std::string& last_error() const { return last_error_; }

 private:
  bool exec(const char* sql);

  sqlite3* db_ = nullptr;
  std::string last_error_;
};

// Reads a capture's metadata.json into an index row.
std::optional<IndexRecord> record_from_metadata(const std::filesystem::path& capture_dir);

// Walks a data root and returns every directory containing a metadata.json.
std::vector<std::filesystem::path> find_captures(const std::filesystem::path& root);

}  // namespace pmdata::store
