#include "exporter/table.h"

#include <array>
#include <cstdio>

namespace pmdata::exporter {

std::size_t Column::size() const {
  switch (type) {
    case ColumnType::kString: return strings.size();
    case ColumnType::kInt64: return ints.size();
    case ColumnType::kDouble: return doubles.size();
    case ColumnType::kBool: return bools.size();
  }
  return 0;
}

void Table::add_column(std::string name, ColumnType type) {
  Column c;
  c.name = std::move(name);
  c.type = type;
  columns_.push_back(std::move(c));
}

void Table::push(std::size_t column, std::string value) {
  columns_[column].strings.push_back(std::move(value));
}

void Table::push(std::size_t column, std::int64_t value) { columns_[column].ints.push_back(value); }

void Table::push(std::size_t column, double value) { columns_[column].doubles.push_back(value); }

void Table::push_bool(std::size_t column, bool value) {
  columns_[column].bools.push_back(value ? 1 : 0);
}

std::size_t Table::row_count() const { return columns_.empty() ? 0 : columns_.front().size(); }

std::string Table::text_at(std::size_t row, std::size_t column) const {
  const Column& c = columns_[column];
  switch (c.type) {
    case ColumnType::kString: return row < c.strings.size() ? c.strings[row] : std::string();
    case ColumnType::kInt64:
      return row < c.ints.size() ? std::to_string(c.ints[row]) : std::string();
    case ColumnType::kDouble: {
      if (row >= c.doubles.size()) return {};
      std::array<char, 40> buf{};
      std::snprintf(buf.data(), buf.size(), "%.10g", c.doubles[row]);
      return std::string(buf.data());
    }
    case ColumnType::kBool:
      return row < c.bools.size() ? (c.bools[row] != 0 ? "true" : "false") : std::string();
  }
  return {};
}

}  // namespace pmdata::exporter
