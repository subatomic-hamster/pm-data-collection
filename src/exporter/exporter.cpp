#include "exporter/exporter.h"

#include <boost/json.hpp>
#include <cstdio>

#include "exporter/parquet.h"
#include "exporter/xlsx.h"

namespace pmdata::exporter {
namespace {

namespace json = boost::json;

bool write_all(const std::filesystem::path& path, const std::string& text, std::string* error) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    if (error != nullptr) *error = "cannot open " + path.string();
    return false;
  }
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  std::fclose(f);
  if (!ok && error != nullptr) *error = "short write to " + path.string();
  return ok;
}

json::value cell_value(const Table& table, std::size_t row, std::size_t column) {
  const auto& c = table.columns()[column];
  switch (c.type) {
    case ColumnType::kString: return json::string(c.strings[row]);
    case ColumnType::kInt64: return json::value(c.ints[row]);
    case ColumnType::kDouble: return json::value(c.doubles[row]);
    case ColumnType::kBool: return json::value(c.bools[row] != 0);
  }
  return json::value();
}

std::string csv_escape(const std::string& value) {
  const bool needs_quotes = value.find_first_of(",\"\n\r") != std::string::npos;
  if (!needs_quotes) return value;
  std::string out = "\"";
  for (char c : value) {
    if (c == '"') out += "\"\"";
    else out.push_back(c);
  }
  out += "\"";
  return out;
}

}  // namespace

std::optional<Format> format_from_string(std::string_view name) {
  if (name == "json") return Format::kJson;
  if (name == "jsonl" || name == "jsonlines" || name == "ndjson") return Format::kJsonLines;
  if (name == "csv") return Format::kCsv;
  if (name == "parquet") return Format::kParquet;
  if (name == "xlsx") return Format::kXlsx;
  return std::nullopt;
}

const char* to_string(Format f) {
  switch (f) {
    case Format::kJson: return "json";
    case Format::kJsonLines: return "jsonl";
    case Format::kCsv: return "csv";
    case Format::kParquet: return "parquet";
    case Format::kXlsx: return "xlsx";
  }
  return "json";
}

const char* extension_for(Format f) {
  switch (f) {
    case Format::kJson: return ".json";
    case Format::kJsonLines: return ".jsonl";
    case Format::kCsv: return ".csv";
    case Format::kParquet: return ".parquet";
    case Format::kXlsx: return ".xlsx";
  }
  return ".json";
}

bool write_json(const Table& table, const std::filesystem::path& path, bool lines,
                std::string* error) {
  const std::size_t rows = table.row_count();
  std::string out;
  if (!lines) out += "[";
  for (std::size_t r = 0; r < rows; ++r) {
    json::object row;
    for (std::size_t c = 0; c < table.column_count(); ++c) {
      row[table.columns()[c].name] = cell_value(table, r, c);
    }
    if (!lines && r > 0) out += ",";
    out += json::serialize(row);
    if (lines) out += "\n";
  }
  if (!lines) out += "]\n";
  return write_all(path, out, error);
}

bool write_csv(const Table& table, const std::filesystem::path& path, std::string* error) {
  std::string out;
  for (std::size_t c = 0; c < table.column_count(); ++c) {
    if (c > 0) out += ",";
    out += csv_escape(table.columns()[c].name);
  }
  out += "\n";

  const std::size_t rows = table.row_count();
  for (std::size_t r = 0; r < rows; ++r) {
    for (std::size_t c = 0; c < table.column_count(); ++c) {
      if (c > 0) out += ",";
      out += csv_escape(table.text_at(r, c));
    }
    out += "\n";
  }
  return write_all(path, out, error);
}

bool run_export(const ExportRequest& request, std::vector<std::filesystem::path>* written,
                std::string* error) {
  if (request.views.empty()) {
    if (error != nullptr) *error = "no views requested";
    return false;
  }

  std::vector<Table> tables;
  tables.reserve(request.views.size());
  for (View view : request.views) {
    auto table = build_view(view, request.input, request.options, error);
    if (!table) return false;
    tables.push_back(std::move(*table));
  }

  const std::filesystem::path stem =
      request.output.empty()
          ? (std::filesystem::is_directory(request.input)
                 ? request.input / "export"
                 : request.input.parent_path() / request.input.stem())
          : request.output;

  if (request.format == Format::kXlsx) {
    std::filesystem::path path = stem;
    if (path.extension() != ".xlsx") path += ".xlsx";
    if (!request.overwrite && std::filesystem::exists(path)) {
      if (error != nullptr) *error = path.string() + " exists (use --overwrite)";
      return false;
    }
    if (!write_xlsx(tables, path, error)) return false;
    if (written != nullptr) written->push_back(path);
    return true;
  }

  for (std::size_t i = 0; i < tables.size(); ++i) {
    std::filesystem::path path = stem;
    if (tables.size() > 1 || path.extension().empty()) {
      path = stem.string() + "-" + to_string(request.views[i]) + extension_for(request.format);
    }
    if (!request.overwrite && std::filesystem::exists(path)) {
      if (error != nullptr) *error = path.string() + " exists (use --overwrite)";
      return false;
    }

    bool ok = false;
    switch (request.format) {
      case Format::kJson: ok = write_json(tables[i], path, false, error); break;
      case Format::kJsonLines: ok = write_json(tables[i], path, true, error); break;
      case Format::kCsv: ok = write_csv(tables[i], path, error); break;
      case Format::kParquet: ok = write_parquet(tables[i], path, error); break;
      case Format::kXlsx: break;
    }
    if (!ok) return false;
    if (written != nullptr) written->push_back(path);
  }
  return true;
}

}  // namespace pmdata::exporter
