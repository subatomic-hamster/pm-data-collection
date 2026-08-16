#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace pmdata::exporter {

// Column-oriented result set shared by every export format.
//
// Prices and sizes travel as kString holding the exact decimal text from the
// capture. Nothing in the export path parses them into binary floating point
// unless a format genuinely requires a number (and then only for values the
// collector derived itself).
enum class ColumnType { kString, kInt64, kDouble, kBool };

struct Column {
  std::string name;
  ColumnType type = ColumnType::kString;
  std::vector<std::string> strings;
  std::vector<std::int64_t> ints;
  std::vector<double> doubles;
  std::vector<std::uint8_t> bools;

  std::size_t size() const;
};

class Table {
 public:
  void add_column(std::string name, ColumnType type);
  void push(std::size_t column, std::string value);
  void push(std::size_t column, std::int64_t value);
  void push(std::size_t column, double value);
  void push_bool(std::size_t column, bool value);

  std::size_t row_count() const;
  std::size_t column_count() const { return columns_.size(); }
  const std::vector<Column>& columns() const { return columns_; }
  std::vector<Column>& columns() { return columns_; }
  const std::string& name() const { return name_; }
  void set_name(std::string name) { name_ = std::move(name); }

  // Value at (row, column) rendered as text; used by the text formats.
  std::string text_at(std::size_t row, std::size_t column) const;

 private:
  std::string name_ = "table";
  std::vector<Column> columns_;
};

}  // namespace pmdata::exporter
