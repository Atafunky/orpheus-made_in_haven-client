#pragma once

// =============================================================================
// expr.h - human-readable formatting for StateScript ConfigVar / expression
// values in the game_graphs JSON bundle.
//
// The decompiler mirrors rust/crates/statescript/src/script_expr (compiled.rs,
// helpers.rs, spatial_bytecode.rs and type maps from lucy's render.rs).
// =============================================================================

#include <cstdint>
#include <functional>
#include <string>

#include <json.hpp>

namespace stu
{
using Json = nlohmann::json;

struct ExprFormatOptions
{
  // Maximum nesting depth for recursive ConfigVar / expression formatting.
  int max_depth = 16;
  // Maximum step count for a single bytecode expression; prevents runaway
  // expansion on malformed / adversarial branch graphs.
  int max_eval_steps = 8192;
  // Maximum array elements shown before appending "...".
  int max_array_items = 16;

  // Optional resolver for dynamic variables (STUConfigVarDynamic / opcodes
  // 8/9/13). is_entity=false means Instance scope, true means Entity scope.
  // Returning an empty string falls back to "instance[id]" / "entity[id]".
  std::function<std::string(bool is_entity, uint32_t variable_id)> variable_name;
};

// Recursively formats any serialized field value: scalar, array, ConfigVar,
// bytecode expression, plug/object, etc.
std::string FormatValue(const Json &value, const ExprFormatOptions &options = {});
std::string FormatConfigVar(const Json &value, const ExprFormatOptions &options = {});

// Decompiles one STU_919FD47C / STUConfigVarExpression object into an infix
// expression such as "(instance[9737][9546] != null)". Returns false and
// leaves out untouched if the bytecode is malformed or uses an unsupported
// opcode.
bool TryDecompileExpression(const Json &expression, std::string &out,
                            const ExprFormatOptions &options = {},
                            std::string *error = nullptr);

// Convenience wrapper: TryDecompileExpression, or an "expr(...)" fallback.
std::string FormatExpression(const Json &expression,
                             const ExprFormatOptions &options = {});

// True for a serialized socket object: {"$": "...", "links": [...]}.
bool IsSocketValue(const Json &value);

} // namespace stu
