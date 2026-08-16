#include "exporter/parquet.h"

#include <cstdio>
#include <cstring>
#include <vector>

#include "pmdata/version.h"

namespace pmdata::exporter {
namespace {

// ---- Thrift compact protocol -------------------------------------------
namespace thrift {

enum Type : std::uint8_t {
  kBoolTrue = 1,
  kBoolFalse = 2,
  kByte = 3,
  kI16 = 4,
  kI32 = 5,
  kI64 = 6,
  kDouble = 7,
  kBinary = 8,
  kList = 9,
  kSet = 10,
  kMap = 11,
  kStruct = 12,
};

class Writer {
 public:
  void struct_begin() {
    stack_.push_back(last_field_id_);
    last_field_id_ = 0;
  }
  void struct_end() {
    out_.push_back('\0');
    last_field_id_ = stack_.back();
    stack_.pop_back();
  }

  void field(int id, Type type) {
    const int delta = id - last_field_id_;
    if (delta > 0 && delta <= 15) {
      out_.push_back(static_cast<char>((delta << 4) | type));
    } else {
      out_.push_back(static_cast<char>(type));
      write_varint(zigzag(id));
    }
    last_field_id_ = id;
  }

  void i32_field(int id, std::int32_t value) {
    field(id, kI32);
    write_varint(zigzag(value));
  }
  void i64_field(int id, std::int64_t value) {
    field(id, kI64);
    write_varint(zigzag64(value));
  }
  void string_field(int id, std::string_view value) {
    field(id, kBinary);
    write_varint(value.size());
    out_.append(value);
  }
  void list_field(int id, std::size_t size, Type element_type) {
    field(id, kList);
    if (size <= 14) {
      out_.push_back(static_cast<char>((size << 4) | element_type));
    } else {
      out_.push_back(static_cast<char>(0xF0 | element_type));
      write_varint(size);
    }
  }
  void struct_field(int id) { field(id, kStruct); }

  // List elements are written without field headers.
  void list_i32(std::int32_t value) { write_varint(zigzag(value)); }
  void list_string(std::string_view value) {
    write_varint(value.size());
    out_.append(value);
  }

  const std::string& data() const { return out_; }
  std::string take() { return std::move(out_); }

 private:
  static std::uint32_t zigzag(std::int32_t v) {
    return (static_cast<std::uint32_t>(v) << 1) ^ static_cast<std::uint32_t>(v >> 31);
  }
  static std::uint64_t zigzag64(std::int64_t v) {
    return (static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63);
  }
  void write_varint(std::uint64_t v) {
    while (true) {
      if ((v & ~0x7FULL) == 0) {
        out_.push_back(static_cast<char>(v));
        return;
      }
      out_.push_back(static_cast<char>((v & 0x7F) | 0x80));
      v >>= 7;
    }
  }

  std::string out_;
  int last_field_id_ = 0;
  std::vector<int> stack_;
};

}  // namespace thrift

// ---- Parquet enums ------------------------------------------------------
enum ParquetType : std::int32_t {
  kBoolean = 0,
  kInt32 = 1,
  kInt64 = 2,
  kFloat = 4,
  kDouble = 5,
  kByteArray = 6,
};
constexpr std::int32_t kRepetitionRequired = 0;
constexpr std::int32_t kConvertedUtf8 = 0;
constexpr std::int32_t kEncodingPlain = 0;
constexpr std::int32_t kEncodingRle = 3;
constexpr std::int32_t kCodecUncompressed = 0;
constexpr std::int32_t kPageTypeData = 0;

ParquetType parquet_type_of(ColumnType t) {
  switch (t) {
    case ColumnType::kString: return kByteArray;
    case ColumnType::kInt64: return kInt64;
    case ColumnType::kDouble: return kDouble;
    case ColumnType::kBool: return kBoolean;
  }
  return kByteArray;
}

template <typename T>
void append_le(std::string* out, T value) {
  char buf[sizeof(T)];
  std::memcpy(buf, &value, sizeof(T));
  out->append(buf, sizeof(T));
}

std::string plain_encode(const Column& column, std::size_t rows) {
  std::string out;
  switch (column.type) {
    case ColumnType::kString:
      for (std::size_t i = 0; i < rows; ++i) {
        const std::string& s = column.strings[i];
        append_le<std::uint32_t>(&out, static_cast<std::uint32_t>(s.size()));
        out += s;
      }
      break;
    case ColumnType::kInt64:
      for (std::size_t i = 0; i < rows; ++i) append_le<std::int64_t>(&out, column.ints[i]);
      break;
    case ColumnType::kDouble:
      for (std::size_t i = 0; i < rows; ++i) append_le<double>(&out, column.doubles[i]);
      break;
    case ColumnType::kBool: {
      std::uint8_t byte = 0;
      int bit = 0;
      for (std::size_t i = 0; i < rows; ++i) {
        if (column.bools[i] != 0) byte |= static_cast<std::uint8_t>(1u << bit);
        if (++bit == 8) {
          out.push_back(static_cast<char>(byte));
          byte = 0;
          bit = 0;
        }
      }
      if (bit != 0) out.push_back(static_cast<char>(byte));
      break;
    }
  }
  return out;
}

std::string page_header(std::size_t num_values, std::size_t byte_size) {
  thrift::Writer w;
  w.struct_begin();
  w.i32_field(1, kPageTypeData);
  w.i32_field(2, static_cast<std::int32_t>(byte_size));
  w.i32_field(3, static_cast<std::int32_t>(byte_size));
  w.struct_field(5);
  {
    w.struct_begin();
    w.i32_field(1, static_cast<std::int32_t>(num_values));
    w.i32_field(2, kEncodingPlain);
    w.i32_field(3, kEncodingRle);
    w.i32_field(4, kEncodingRle);
    w.struct_end();
  }
  w.struct_end();
  return w.take();
}

struct ChunkLocation {
  std::int64_t offset = 0;
  std::int64_t total_size = 0;
  std::int64_t num_values = 0;
};

std::string file_metadata(const Table& table, const std::vector<ChunkLocation>& chunks,
                          std::size_t rows) {
  thrift::Writer w;
  w.struct_begin();
  w.i32_field(1, 1);  // version

  // schema: root element followed by one element per column
  w.list_field(2, table.column_count() + 1, thrift::kStruct);
  {
    w.struct_begin();
    w.string_field(4, "pmdata");
    w.i32_field(5, static_cast<std::int32_t>(table.column_count()));
    w.struct_end();
  }
  for (const auto& column : table.columns()) {
    w.struct_begin();
    w.i32_field(1, parquet_type_of(column.type));
    w.i32_field(3, kRepetitionRequired);
    w.string_field(4, column.name);
    if (column.type == ColumnType::kString) w.i32_field(6, kConvertedUtf8);
    w.struct_end();
  }

  w.i64_field(3, static_cast<std::int64_t>(rows));

  w.list_field(4, 1, thrift::kStruct);  // row_groups
  {
    w.struct_begin();
    w.list_field(1, table.column_count(), thrift::kStruct);  // columns
    std::int64_t total_bytes = 0;
    for (std::size_t i = 0; i < table.column_count(); ++i) {
      const auto& column = table.columns()[i];
      const auto& chunk = chunks[i];
      total_bytes += chunk.total_size;

      w.struct_begin();
      w.i64_field(2, chunk.offset);  // file_offset
      w.struct_field(3);             // meta_data
      {
        w.struct_begin();
        w.i32_field(1, parquet_type_of(column.type));
        w.list_field(2, 1, thrift::kI32);  // encodings
        w.list_i32(kEncodingPlain);
        w.list_field(3, 1, thrift::kBinary);  // path_in_schema
        w.list_string(column.name);
        w.i32_field(4, kCodecUncompressed);
        w.i64_field(5, chunk.num_values);
        w.i64_field(6, chunk.total_size);
        w.i64_field(7, chunk.total_size);
        w.i64_field(9, chunk.offset);  // data_page_offset
        w.struct_end();
      }
      w.struct_end();
    }
    w.i64_field(2, total_bytes);
    w.i64_field(3, static_cast<std::int64_t>(rows));
    w.struct_end();
  }

  w.string_field(6, std::string("pmdata ") + kCollectorVersion);
  w.struct_end();
  return w.take();
}

}  // namespace

bool write_parquet(const Table& table, const std::filesystem::path& path, std::string* error) {
  if (table.column_count() == 0) {
    if (error != nullptr) *error = "table has no columns";
    return false;
  }

  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);

  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    if (error != nullptr) *error = "cannot open " + path.string();
    return false;
  }

  const std::size_t rows = table.row_count();
  std::string body = "PAR1";
  std::vector<ChunkLocation> chunks;
  chunks.reserve(table.column_count());

  for (const auto& column : table.columns()) {
    const std::string data = plain_encode(column, rows);
    const std::string header = page_header(rows, data.size());

    ChunkLocation loc;
    loc.offset = static_cast<std::int64_t>(body.size());
    loc.num_values = static_cast<std::int64_t>(rows);
    loc.total_size = static_cast<std::int64_t>(header.size() + data.size());
    chunks.push_back(loc);

    body += header;
    body += data;
  }

  const std::string metadata = file_metadata(table, chunks, rows);
  body += metadata;
  const std::uint32_t metadata_size = static_cast<std::uint32_t>(metadata.size());
  append_le<std::uint32_t>(&body, metadata_size);
  body += "PAR1";

  const bool ok = std::fwrite(body.data(), 1, body.size(), f) == body.size();
  std::fclose(f);
  if (!ok && error != nullptr) *error = "short write";
  return ok;
}

}  // namespace pmdata::exporter
