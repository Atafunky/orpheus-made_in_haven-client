//
// Created by youyou on 2026/12/22.
//

#include "def.h"

#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace stu
{
namespace
{
bool ReadTextFile(const std::filesystem::path &path, std::string &out, std::string &error)
{
  // gzopen transparently reads plain files as well as gzip streams.
  const auto u8path = path.u8string();
  const std::string label(u8path.begin(), u8path.end());
  gzFile file = gzopen_w(path.c_str(), "rb");
  if(!file)
  {
    error = "cannot open " + label;
    return false;
  }

  out.clear();
  char buffer[1 << 16];
  for(;;)
  {
    const int got = gzread(file, buffer, static_cast<unsigned>(sizeof(buffer)));
    if(got > 0)
    {
      out.append(buffer, static_cast<std::size_t>(got));
      continue;
    }
    if(got == 0)
      break;

    int zlib_error = 0;
    const char *message = gzerror(file, &zlib_error);
    error = "failed to read " + label + ": " + (message ? message : "zlib error");
    gzclose(file);
    return false;
  }

  gzclose(file);
  return true;
}

std::string_view NextToken(std::string_view &line)
{
  while(!line.empty() && (line.front() == ' ' || line.front() == '\t'))
    line.remove_prefix(1);
  const std::size_t start = 0;
  std::size_t end = 0;
  while(end < line.size() && line[end] != ' ' && line[end] != '\t')
    ++end;
  std::string_view token = line.substr(start, end);
  line.remove_prefix(end);
  return token;
}

std::string_view TrimView(std::string_view text)
{
  while(!text.empty() && (text.front() == ' ' || text.front() == '\t'))
    text.remove_prefix(1);
  while(!text.empty() && (text.back() == ' ' || text.back() == '\t'))
    text.remove_suffix(1);
  return text;
}

bool ParseHex32(std::string_view text, uint32_t &out)
{
  std::string copy(text);
  char *end = nullptr;
  errno = 0;
  const unsigned long value = std::strtoul(copy.c_str(), &end, 16);
  if(errno != 0 || end == copy.c_str() || *end != '\0' ||
     value > std::numeric_limits<uint32_t>::max())
    return false;
  out = static_cast<uint32_t>(value);
  return true;
}

bool ParseU32(std::string_view text, uint32_t &out)
{
  std::string copy(text);
  char *end = nullptr;
  errno = 0;
  const unsigned long value = std::strtoul(copy.c_str(), &end, 10);
  if(errno != 0 || end == copy.c_str() || *end != '\0' ||
     value > std::numeric_limits<uint32_t>::max())
    return false;
  out = static_cast<uint32_t>(value);
  return true;
}

bool ParseI64(std::string_view text, int64_t &out)
{
  std::string copy(text);
  char *end = nullptr;
  errno = 0;
  const long long value = std::strtoll(copy.c_str(), &end, 10);
  if(errno != 0 || end == copy.c_str() || *end != '\0')
    return false;
  out = static_cast<int64_t>(value);
  return true;
}

bool ResolvePrimitive(std::string_view name, FieldType &type)
{
  if(name == "byte")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 1;
    type.int_signed = false;
    return true;
  }
  if(name == "sbyte")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 1;
    type.int_signed = true;
    return true;
  }
  if(name == "ushort")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 2;
    type.int_signed = false;
    return true;
  }
  if(name == "short")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 2;
    type.int_signed = true;
    return true;
  }
  if(name == "uint")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 4;
    type.int_signed = false;
    return true;
  }
  if(name == "int")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 4;
    type.int_signed = true;
    return true;
  }
  if(name == "ulong")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 8;
    type.int_signed = false;
    return true;
  }
  if(name == "long")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 8;
    type.int_signed = true;
    return true;
  }
  if(name == "float")
  {
    type.kind = FieldKind::F32;
    return true;
  }
  if(name == "double")
  {
    type.kind = FieldKind::F64;
    return true;
  }
  return false;
}
} // namespace

Schema FromText(std::string_view text)
{
  Schema schema;

  std::string current_enum;
  std::size_t current_class = static_cast<std::size_t>(-1);
  std::vector<ClassDef> classes;

  std::size_t line_number = 0;
  std::size_t position = 0;
  while(position <= text.size())
  {
    const std::size_t line_end = text.find('\n', position);
    const std::size_t end = line_end == std::string_view::npos ? text.size() : line_end;
    std::string_view line = text.substr(position, end - position);
    if(!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    position = end == text.size() ? text.size() + 1 : end + 1;
    ++line_number;

    line = TrimView(line);
    if(line.empty() || line.front() == '#')
      continue;

    std::string_view rest = line;
    const std::string_view record = NextToken(rest);

    auto fail = [&](const std::string &message) {
      schema.error = "types.txt:" + std::to_string(line_number) + ": " + message;
      return schema;
    };

    if(record == "enum")
    {
      const std::string_view name = NextToken(rest);
      const std::string_view underlying = NextToken(rest);
      if(name.empty() || underlying.empty() || !TrimView(rest).empty())
        return fail("malformed enum line");

      EnumDef def;
      def.name = std::string(name);
      def.underlying = std::string(underlying);
      schema.enums[def.name] = std::move(def);
      current_enum = std::string(name);
      current_class = static_cast<std::size_t>(-1);
    }
    else if(record == "member")
    {
      if(current_enum.empty())
        return fail("member without a preceding enum");
      const std::string_view value_text = NextToken(rest);
      const std::string_view member_name = NextToken(rest);
      int64_t value = 0;
      if(!ParseI64(value_text, value) || member_name.empty() || !TrimView(rest).empty())
        return fail("malformed member line");

      EnumDef &def = schema.enums[current_enum];
      const std::string name(member_name);
      def.members.emplace_back(value, name);
      def.values_by_name.emplace(name, value);
      // Rust's enum_member() returns the first declared member matching value.
      def.names_by_value.emplace(value, name);
    }
    else if(record == "class")
    {
      const std::string_view hash_text = NextToken(rest);
      const std::string_view name = NextToken(rest);
      const std::string_view parent = NextToken(rest);
      const std::string_view size_text = NextToken(rest);
      ClassDef def;
      if(!ParseHex32(hash_text, def.hash) || name.empty() || parent.empty() ||
         !ParseU32(size_text, def.size) || !TrimView(rest).empty())
        return fail("malformed class line");

      def.name = std::string(name);
      def.parent_name = std::string(parent);
      def.has_parent = def.parent_name != "-" && !def.parent_name.empty();
      current_class = classes.size();
      classes.push_back(std::move(def));
      current_enum.clear();
    }
    else if(record == "field")
    {
      if(current_class == static_cast<std::size_t>(-1))
        return fail("field without a preceding class");
      const std::string_view hash_text = NextToken(rest);
      const std::string_view name = NextToken(rest);
      const std::string_view kind = NextToken(rest);
      const std::string_view reader = NextToken(rest);
      const std::string_view offset_text = NextToken(rest);
      const std::string_view default_text = TrimView(rest);

      FieldDef field;
      if(!ParseHex32(hash_text, field.hash) || name.empty() || kind.empty() ||
         reader.empty() || !ParseU32(offset_text, field.offset))
        return fail("malformed field line");

      field.name = std::string(name);
      field.kind = std::string(kind);
      field.reader = std::string(reader);
      if(!default_text.empty())
        field.default_value = std::string(default_text);
      classes[current_class].own_fields.push_back(std::move(field));
    }
    else
    {
      return fail("unknown record '" + std::string(record) + "'");
    }
  }

  // Register classes by name first so parent names can be resolved.
  schema.by_name.reserve(classes.size());
  for(const ClassDef &def : classes)
  {
    if(!schema.by_name.emplace(def.name, def).second)
    {
      schema.error = "duplicate class name " + def.name;
      return schema;
    }
  }

  for(auto &entry : schema.by_name)
  {
    ClassDef &def = entry.second;
    if(!def.has_parent)
    {
      def.parent_hash = 0;
      continue;
    }
    const auto parent = schema.by_name.find(def.parent_name);
    if(parent == schema.by_name.end())
    {
      // Some root bases (notably STUInstance) are not emitted as rows in
      // types.txt. Match Rust's Types::parse: an unknown parent means "no
      // in-table parent".
      def.parent_hash = 0;
      def.has_parent = false;
      continue;
    }
    def.parent_hash = parent->second.hash;
  }

  schema.by_hash.reserve(schema.by_name.size());
  for(const auto &entry : schema.by_name)
  {
    const ClassDef &def = entry.second;
    if(!schema.by_hash.emplace(def.hash, def).second)
    {
      schema.error = "duplicate class hash for " + def.name;
      return schema;
    }
  }

  schema.loaded = true;
  schema.error.clear();
  return schema;
}

Schema FromFile(const std::filesystem::path &file_path)
{
  std::string text;
  std::string error;
  if(!ReadTextFile(file_path, text, error))
  {
    Schema schema;
    schema.error = error;
    return schema;
  }

  Schema schema = FromText(text);
  if(!schema.error.empty())
  {
    const auto path = file_path.u8string();
    schema.error = std::string(path.begin(), path.end()) + ": " + schema.error;
  }
  return schema;
}

const ClassDef *Schema::ClassByName(std::string_view name) const
{
  const auto it = by_name.find(std::string(name));
  return it == by_name.end() ? nullptr : &it->second;
}

const ClassDef *Schema::ClassByHash(uint32_t hash) const
{
  const auto it = by_hash.find(hash);
  return it == by_hash.end() ? nullptr : &it->second;
}

const FieldDef *Schema::FieldNamed(uint32_t class_hash, std::string_view name) const
{
  std::unordered_set<uint32_t> visited;
  const ClassDef *cls = ClassByHash(class_hash);
  while(cls && visited.insert(cls->hash).second)
  {
    for(const FieldDef &field : cls->own_fields)
    {
      if(field.name == name)
        return &field;
    }
    cls = cls->has_parent ? ClassByHash(cls->parent_hash) : nullptr;
  }
  return nullptr;
}

const FieldDef *Schema::Field(uint32_t class_hash, uint32_t field_hash) const
{
  std::unordered_set<uint32_t> visited;
  const ClassDef *cls = ClassByHash(class_hash);
  while(cls && visited.insert(cls->hash).second)
  {
    for(const FieldDef &field : cls->own_fields)
    {
      if(field.hash == field_hash)
        return &field;
    }
    cls = cls->has_parent ? ClassByHash(cls->parent_hash) : nullptr;
  }
  return nullptr;
}

std::vector<const ClassDef *> Schema::ClassChain(uint32_t class_hash) const
{
  std::vector<const ClassDef *> chain;
  std::unordered_set<uint32_t> visited;
  const ClassDef *cls = ClassByHash(class_hash);
  while(cls && visited.insert(cls->hash).second)
  {
    chain.push_back(cls);
    cls = cls->has_parent ? ClassByHash(cls->parent_hash) : nullptr;
  }
  return chain;
}

std::vector<const FieldDef *> Schema::Fields(uint32_t class_hash, bool parent_first) const
{
  std::vector<const ClassDef *> chain = ClassChain(class_hash);
  if(parent_first)
    std::reverse(chain.begin(), chain.end());

  std::vector<const FieldDef *> fields;
  for(const ClassDef *cls : chain)
  {
    for(const FieldDef &field : cls->own_fields)
      fields.push_back(&field);
  }
  return fields;
}

bool Schema::IsA(uint32_t class_hash, uint32_t ancestor_hash) const
{
  std::unordered_set<uint32_t> visited;
  const ClassDef *cls = ClassByHash(class_hash);
  while(cls && visited.insert(cls->hash).second)
  {
    if(cls->hash == ancestor_hash)
      return true;
    cls = cls->has_parent ? ClassByHash(cls->parent_hash) : nullptr;
  }
  return false;
}

bool Schema::IsA(uint32_t class_hash, std::string_view ancestor_name) const
{
  const ClassDef *ancestor = ClassByName(ancestor_name);
  return ancestor && IsA(class_hash, ancestor->hash);
}

bool Schema::IsInputPlug(uint32_t class_hash) const
{
  return IsA(class_hash, "STUStatescriptInputPlug");
}

bool Schema::IsOutputPlug(uint32_t class_hash) const
{
  return IsA(class_hash, "STUStatescriptOutputPlug");
}

bool Schema::IsPlug(uint32_t class_hash) const
{
  return IsInputPlug(class_hash) || IsOutputPlug(class_hash);
}

const EnumDef *Schema::EnumByName(std::string_view name) const
{
  const auto it = enums.find(std::string(name));
  return it == enums.end() ? nullptr : &it->second;
}

std::optional<int64_t> Schema::EnumValue(std::string_view enum_name,
                                         std::string_view member) const
{
  const EnumDef *def = EnumByName(enum_name);
  if(!def)
    return std::nullopt;
  const auto it = def->values_by_name.find(std::string(member));
  if(it == def->values_by_name.end())
    return std::nullopt;
  return it->second;
}

std::string Schema::EnumMemberName(std::string_view enum_name, int64_t value) const
{
  const EnumDef *def = EnumByName(enum_name);
  if(!def)
    return std::string();
  const auto it = def->names_by_value.find(value);
  return it == def->names_by_value.end() ? std::string() : it->second;
}

FieldType Schema::ResolveFieldType(const FieldDef &field) const
{
  FieldType type;
  std::string_view kind(field.kind);
  if(kind.size() >= 2 && kind.substr(kind.size() - 2) == "[]")
  {
    type.is_array = true;
    kind.remove_suffix(2);
  }

  if(ResolvePrimitive(kind, type))
    return type;

  constexpr std::string_view kAssetRefPrefix = "teStructuredDataAssetRef";
  constexpr std::string_view kHashMapPrefix = "teStructuredDataHashMap";
  if(kind.size() > kAssetRefPrefix.size() &&
     kind.compare(0, kAssetRefPrefix.size(), kAssetRefPrefix) == 0 &&
     kind[kAssetRefPrefix.size()] == '<')
  {
    type.kind = FieldKind::Guid;
    return type;
  }
  if(kind.size() > kHashMapPrefix.size() &&
     kind.compare(0, kHashMapPrefix.size(), kHashMapPrefix) == 0 &&
     kind[kHashMapPrefix.size()] == '<')
  {
    type.kind = FieldKind::Map;
    return type;
  }

  // Enum types take their underlying primitive width.
  if(kind.size() >= 5 && kind.substr(0, 5) == "Enum_")
  {
    const EnumDef *def = EnumByName(kind);
    if(def)
    {
      FieldType underlying;
      if(ResolvePrimitive(def->underlying, underlying))
      {
        type.kind = underlying.kind;
        type.int_bytes = underlying.int_bytes;
        type.int_signed = underlying.int_signed;
        return type;
      }
    }
    return type;
  }

  if(kind == "teString")
  {
    type.kind = FieldKind::String;
    return type;
  }
  if(kind == "teVec2")
  {
    type.kind = FieldKind::Floats;
    type.count = 2;
    return type;
  }
  if(kind == "teVec3" || kind == "teColorRGB")
  {
    type.kind = FieldKind::Floats;
    type.count = 3;
    return type;
  }
  if(kind == "teVec3A" || kind == "teVec4" || kind == "teQuat" ||
     kind == "teColorRGBA")
  {
    type.kind = FieldKind::Floats;
    type.count = 4;
    return type;
  }
  if(kind == "teMtx43A")
  {
    type.kind = FieldKind::Floats;
    type.count = 16;
    return type;
  }
  if(kind == "teUUID" || kind == "DBID")
  {
    type.kind = FieldKind::Bytes;
    type.count = 16;
    return type;
  }
  if(kind == "teStructuredDataDateAndTime")
  {
    type.kind = FieldKind::Bytes;
    type.count = 8;
    return type;
  }
  if(kind == "teEntityID")
  {
    type.kind = FieldKind::Int;
    type.int_bytes = 4;
    type.int_signed = false;
    return type;
  }

  if(field.reader == "embed")
  {
    type.kind = FieldKind::Embed;
    return type;
  }

  if(const ClassDef *inline_class = ClassByName(kind))
  {
    type.kind = FieldKind::Inline;
    type.inline_class_hash = inline_class->hash;
    return type;
  }

  return type;
}

} // namespace stu
