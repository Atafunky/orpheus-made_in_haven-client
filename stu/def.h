//
// Created by youyou on 2026/12/22.
//

#ifndef STU_DEF_H
#define STU_DEF_H

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace stu
{
// One field row from types.txt:
//   field <hash> <name> <kind> <reader> <offset> [default]
struct FieldDef
{
  uint32_t hash = 0;
  std::string name;
  std::string kind;   // raw C# type, e.g. "STUConfigVar", "int[]", "Enum_143375DF"
  std::string reader; // "-", "embed", "inline"
  uint32_t offset = 0;
  std::optional<std::string> default_value; // raw default token, e.g. "s:foo", "v:1,0,0", "1"
};

// One class row from types.txt:
//   class <hash> <name> <parent or -> <size>
// own_fields contains only fields declared on this class; use Schema::Fields /
// Schema::FieldNamed to walk the inheritance chain.
struct ClassDef
{
  uint32_t hash = 0;
  std::string name;
  std::string parent_name; // "-" when there is no parent
  bool has_parent = false;
  uint32_t parent_hash = 0;
  uint32_t size = 0;
  std::vector<FieldDef> own_fields;
};

// One enum from types.txt:
//   enum <name> <underlying>
//   member <value> <member_name>
struct EnumDef
{
  std::string name;
  std::string underlying;
  std::vector<std::pair<int64_t, std::string>> members;
  std::unordered_map<std::string, int64_t> values_by_name;
  std::unordered_map<int64_t, std::string> names_by_value; // first declaration wins
};

// How a field's value is stored on disk (mirrors rust/crates/stu/src/types.rs).
enum class FieldKind : uint8_t
{
  Unknown,
  Int,    // bytes + signed
  F32,
  F64,
  String,
  Guid,   // teStructuredDataAssetRef<...>
  Bytes,  // fixed-size raw bytes (count)
  Floats, // fixed-size run of f32 (count)
  Map,    // teStructuredDataHashMap<...>
  Embed,  // index into the asset's instance table
  Inline, // inline object of inline_class_hash
};

struct FieldType
{
  FieldKind kind = FieldKind::Unknown;
  bool is_array = false;
  uint8_t int_bytes = 0;
  bool int_signed = false;
  uint8_t count = 0; // element count for Bytes / Floats
  uint32_t inline_class_hash = 0;
};

struct Schema
{
  std::unordered_map<std::string, ClassDef> by_name;
  std::unordered_map<uint32_t, ClassDef> by_hash;
  std::unordered_map<std::string, EnumDef> enums;

  bool loaded = false;
  std::string error;

  bool ok() const
  {
    return loaded && error.empty();
  }

  // ---------------------------------------------------------------------------
  // Class / inheritance queries
  // ---------------------------------------------------------------------------

  const ClassDef *ClassByName(std::string_view name) const;
  const ClassDef *ClassByHash(uint32_t hash) const;

  // Field lookup walks the parent chain; the most-derived declaration wins.
  const FieldDef *FieldNamed(uint32_t class_hash, std::string_view name) const;
  const FieldDef *Field(uint32_t class_hash, uint32_t field_hash) const;

  // All fields of class and its ancestors. By default the class's own fields
  // come first (same order as Rust Types::fields); parent_first=true gives the
  // root-most ancestor first (TankLib V1 order).
  std::vector<const FieldDef *> Fields(uint32_t class_hash, bool parent_first = false) const;

  // Self followed by each parent, up to the root.
  std::vector<const ClassDef *> ClassChain(uint32_t class_hash) const;

  // true if class_hash is ancestor_hash or derives from it.
  bool IsA(uint32_t class_hash, uint32_t ancestor_hash) const;
  bool IsA(uint32_t class_hash, std::string_view ancestor_name) const;

  // StateScript socket helpers (uses STUStatescriptInputPlug /
  // STUStatescriptOutputPlug from the schema rather than hardcoded hashes).
  bool IsInputPlug(uint32_t class_hash) const;
  bool IsOutputPlug(uint32_t class_hash) const;
  bool IsPlug(uint32_t class_hash) const;

  // ---------------------------------------------------------------------------
  // Enum queries
  // ---------------------------------------------------------------------------

  const EnumDef *EnumByName(std::string_view name) const;
  std::optional<int64_t> EnumValue(std::string_view enum_name, std::string_view member) const;
  // Returns empty string when the enum or value is unknown.
  std::string EnumMemberName(std::string_view enum_name, int64_t value) const;

  // ---------------------------------------------------------------------------
  // Field type resolution
  // ---------------------------------------------------------------------------

  FieldType ResolveFieldType(const FieldDef &field) const;
};

// Parse a types.txt document (the text may also be gzip-compressed; zlib's
// gzopen handles both transparently).
Schema FromText(std::string_view text);
Schema FromFile(const std::filesystem::path &file_path);

} // namespace stu

#endif // STU_DEF_H
