#include "expr.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <vector>

namespace stu
{
namespace
{
const Json *Find(const Json &object, const char *key)
{
  if(!object.is_object())
    return nullptr;
  const auto it = object.find(key);
  return it == object.end() ? nullptr : &*it;
}

const Json &Child(const Json &object, const char *key)
{
  static const Json kNull;
  const Json *value = Find(object, key);
  return value ? *value : kNull;
}

bool JsonTruthy(const Json &value)
{
  if(value.is_null())
    return false;
  if(value.is_boolean())
    return value.get<bool>();
  if(value.is_number_unsigned())
    return value.get<unsigned long long>() != 0;
  if(value.is_number_integer())
    return value.get<long long>() != 0;
  if(value.is_number_float())
    return value.get<double>() != 0.0;
  if(value.is_string())
    return !value.get_ref<const std::string &>().empty();
  if(value.is_array() || value.is_object())
    return !value.empty();
  return false;
}

bool JsonToI64(const Json &value, int64_t &out)
{
  if(value.is_number_unsigned())
  {
    const unsigned long long v = value.get<unsigned long long>();
    if(v > static_cast<unsigned long long>(INT64_MAX))
      return false;
    out = static_cast<int64_t>(v);
    return true;
  }
  if(value.is_number_integer())
  {
    out = value.get<long long>();
    return true;
  }
  if(value.is_number_float())
  {
    const double v = value.get<double>();
    if(!std::isfinite(v))
      return false;
    out = static_cast<int64_t>(v);
    return true;
  }
  return false;
}

std::string FormatNumber(const Json &value)
{
  if(value.is_number_unsigned())
    return std::to_string(value.get<unsigned long long>());
  if(value.is_number_integer())
    return std::to_string(value.get<long long>());
  if(value.is_number_float())
  {
    const double number = value.get<double>();
    if(std::isnan(number))
      return "NaN";
    if(std::isinf(number))
      return number > 0 ? "inf" : "-inf";
    if(number == std::floor(number) && std::fabs(number) < 1e15)
    {
      char buffer[64];
      std::snprintf(buffer, sizeof(buffer), "%.0f", number);
      return buffer;
    }
    std::ostringstream stream;
    stream << std::setprecision(10) << number;
    return stream.str();
  }
  return std::string();
}

std::string ScalarText(const Json &value)
{
  if(value.is_string())
    return value.get<std::string>();
  if(value.is_boolean())
    return value.get<bool>() ? "true" : "false";
  if(value.is_number())
    return FormatNumber(value);
  if(value.is_null())
    return "null";
  return std::string();
}

std::string VariableText(bool is_entity, uint32_t id, const ExprFormatOptions &options)
{
  if(options.variable_name)
  {
    std::string resolved = options.variable_name(is_entity, id);
    if(!resolved.empty())
      return resolved;
  }
  std::ostringstream key;
  key << "0x" << std::uppercase << std::hex << id;
  return std::string(is_entity ? "entity[" : "instance[") + key.str() + "]";
}

std::string IdentifierText(uint32_t id)
{
  std::ostringstream text;
  text << "0x" << std::uppercase << std::hex << id;
  return text.str();
}

std::string DynamicKeyText(const std::string &key)
{
  if(key.empty() || key.front() == '(' || key.front() == '-' || key.front() == '+')
    return key;
  char *end = nullptr;
  const int base = key.size() > 2 && key[0] == '0' && (key[1] == 'x' || key[1] == 'X') ? 16 : 10;
  const char *digits = base == 16 ? key.c_str() + 2 : key.c_str();
  const unsigned long long value = std::strtoull(digits, &end, base);
  if(end == digits || *end != '\0' || value > UINT32_MAX)
    return key;
  return IdentifierText(static_cast<uint32_t>(value));
}

uint32_t DynamicId(const Json *dynamics, std::size_t index)
{
  if(!dynamics || !dynamics->is_array() || index >= dynamics->size())
    return 0;
  const Json &entry = (*dynamics)[index];
  const Json *identifier = Find(entry, "m_identifier");
  int64_t value = 0;
  if(identifier && JsonToI64(*identifier, value) && value >= 0 &&
     value <= static_cast<int64_t>(UINT32_MAX))
    return static_cast<uint32_t>(value);
  return 0;
}

bool DynamicIsEntity(const Json *dynamics, std::size_t index)
{
  if(!dynamics || !dynamics->is_array() || index >= dynamics->size())
    return false;
  const Json &entry = (*dynamics)[index];
  const Json *scope = Find(entry, "m_60DB8F99");
  return scope && JsonTruthy(*scope);
}

struct ResourceSpec
{
  const char *field;
  const char *label;
};

const ResourceSpec *ResourceField(const std::string &cls)
{
  static const std::unordered_map<std::string, ResourceSpec> kResources = {
      {"STUConfigVarIdentifier", {"m_identifier", "identifier"}},
      {"STUConfigVarGameMessage", {"m_gameMessage", "message"}},
      {"STUConfigVarAnimAlias", {"m_animAlias", "anim"}},
      {"STUConfigVarDataFlow", {"m_5A6D4FBD", "dataFlow"}},
      {"STUConfigVarUXDisplayText", {"m_displayText", "text"}},
      {"STUConfigVarVoiceStimulus", {"m_voiceStimulus", "voice"}},
      {"STUConfigVarContactSet", {"m_contactSet", "contactSet"}},
      {"STUConfigVarEffect", {"m_effect", "effect"}},
      {"STUConfigVarLoadout", {"m_loadout", "loadout"}},
      {"STUConfigVarHardPoint", {"m_hardPoint", "hardPoint"}},
      {"STUConfigVarGameMode", {"m_gamemode", "gameMode"}},
      {"STU_BCD1C634", {"m_id", "id"}},
      {"STU_8A491388", {"m_priority", "priority"}},
      {"STU_357DABBB", {"m_7D7C86A1", "targetTag"}},
      {"STU_20DB8AB5", {"m_C1903771", "collisionProfile"}},
  };
  const auto it = kResources.find(cls);
  return it == kResources.end() ? nullptr : &it->second;
}

std::string CombineCond(const std::string &cond, const std::string &if_true,
                        const std::string &if_false)
{
  if(if_true == if_false)
    return if_true;
  if(cond == "true")
    return if_true;
  if(cond == "false")
    return if_false;
  if(if_true == cond)
    return "(" + cond + " || " + if_false + ")";
  if(if_false == cond)
    return "(" + cond + " && " + if_true + ")";
  return "(" + cond + " ? " + if_true + " : " + if_false + ")";
}

std::string FormatImpl(const Json &value, const ExprFormatOptions &options, int depth);

std::string ExpressionFallback(const Json &expr, const Json &data,
                               const ExprFormatOptions &options)
{
  (void)options;
  const Json *dynamics = Find(data, "m_dynamicVars");
  if(!dynamics)
    dynamics = Find(expr, "m_dynamicVars");

  if(dynamics && dynamics->is_array() && !dynamics->empty())
  {
    std::string out = "expr(";
    std::size_t shown = 0;
    for(const Json &entry : *dynamics)
    {
      if(!entry.is_object())
        continue;
      if(shown >= 4)
      {
        out += ",...";
        break;
      }
      if(shown)
        out += ", ";
      const Json *identifier = Find(entry, "m_identifier");
      int64_t id = 0;
      if(identifier && JsonToI64(*identifier, id))
      {
        if(JsonTruthy(Child(entry, "m_60DB8F99")))
          out += "E";
        else
          out += "I";
        out += "#" + std::to_string(id);
      }
      else
      {
        out += "?";
      }
      ++shown;
    }
    out += ")";
    return out;
  }

  const Json *code = Find(data, "m_opcodes");
  if(!code)
    code = Find(expr, "m_opcodes");
  if(code && code->is_array())
  {
    std::string out = "expr[";
    std::size_t shown = 0;
    for(const Json &byte : *code)
    {
      if(shown >= 16)
      {
        out += ",...";
        break;
      }
      if(shown)
        out += ",";
      if(byte.is_number_unsigned())
        out += std::to_string(byte.get<unsigned long long>());
      else if(byte.is_number_integer())
        out += std::to_string(byte.get<long long>());
      else
        out += "?";
      ++shown;
    }
    out += "]";
    return out;
  }
  return "expr";
}

struct DecompileError
{
  const char *reason = "decompile failed";
};

struct Decompiler
{
  const Json &outer;
  const Json &data;
  const ExprFormatOptions &options;
  std::vector<uint8_t> code;
  const Json *dynamics = nullptr;
  const Json *floats = nullptr;
  const Json *configs = nullptr;
  int depth = 0;
  int steps_left = 0;

  struct Instr
  {
    int pc = 0;
    uint8_t op = 0;
    uint8_t a = 0;
    uint8_t b = 0;
    int next = 0;
  };

  static int OperandCount(uint8_t op)
  {
    if(op == 10)
      return 2;
    if((op >= 1 && op <= 9) || (op >= 11 && op <= 14) || (op >= 19 && op <= 21))
      return 1;
    return 0;
  }

  void Decode(int pc, Instr &out) const
  {
    if(pc < 0 || pc >= static_cast<int>(code.size()))
      throw DecompileError{"instruction address out of range"};
    const uint8_t op = code[static_cast<std::size_t>(pc)];
    const int width = OperandCount(op);
    if(pc + 1 + width > static_cast<int>(code.size()))
      throw DecompileError{"truncated instruction"};
    out.pc = pc;
    out.op = op;
    out.a = width >= 1 ? code[static_cast<std::size_t>(pc + 1)] : 0;
    out.b = width >= 2 ? code[static_cast<std::size_t>(pc + 2)] : 0;
    out.next = pc + 1 + width;
  }

  Instr DecodeTarget(int target) const
  {
    if(target == static_cast<int>(code.size()))
    {
      Instr end;
      end.pc = target;
      end.op = 0;
      end.next = target;
      return end;
    }
    Instr out;
    Decode(target, out);
    return out;
  }

  void RequireDyn(uint8_t index) const
  {
    if(!dynamics || !dynamics->is_array() || index >= dynamics->size())
      throw DecompileError{"dynamic variable index out of range"};
  }

  std::string VarTextAt(uint8_t index) const
  {
    RequireDyn(index);
    return VariableText(DynamicIsEntity(dynamics, index), DynamicId(dynamics, index), options);
  }

  static std::string Pop(std::vector<std::string> &stack)
  {
    if(stack.empty())
      throw DecompileError{"expression stack underflow"};
    std::string value = std::move(stack.back());
    stack.pop_back();
    return value;
  }

  std::string Run(int pc, std::vector<std::string> stack, int call_depth)
  {
    if(--steps_left < 0)
      throw DecompileError{"expression step budget exceeded"};
    if(call_depth > 512)
      throw DecompileError{"expression nesting exceeded"};
    if(pc == static_cast<int>(code.size()))
      return stack.empty() ? "null" : stack.back();

    Instr ins;
    Decode(pc, ins);

    auto continue_with = [&](std::vector<std::string> next_stack) -> std::string {
      return Run(ins.next, std::move(next_stack), call_depth + 1);
    };

    switch(ins.op)
    {
    case 0: // Halt
      return stack.empty() ? "null" : stack.back();

    case 1: // Jump
    {
      if(ins.a == 0)
        throw DecompileError{"non-progressing jump"};
      return Run(pc + ins.a, std::move(stack), call_depth + 1);
    }

    case 2: // Short-circuit &&: jump if falsy (keeping lhs)
    case 3: // Short-circuit ||: jump if truthy (keeping lhs)
    {
      if(ins.a == 0 || stack.empty())
        throw DecompileError{"malformed short-circuit jump"};
      const int target = pc + ins.a;
      const Instr target_ins = DecodeTarget(target);
      const std::string lhs = stack.back();

      std::vector<std::string> fall_stack = stack;
      fall_stack.pop_back();
      const std::string rhs = Run(ins.next, std::move(fall_stack), call_depth + 1);

      std::string other;
      if(target_ins.op == 0)
        other = lhs;
      else
        other = Run(target, std::move(stack), call_depth + 1);

      if(ins.op == 2)
        return CombineCond(lhs, rhs, other);
      return CombineCond(lhs, other, rhs);
    }

    case 4: // BranchPopIfFalsy
    case 5: // BranchPopIfTruthy
    {
      if(ins.a == 0 || stack.empty())
        throw DecompileError{"malformed branch jump"};
      const int target = pc + ins.a;
      DecodeTarget(target);
      const std::string cond = Pop(stack);

      std::string fall = Run(ins.next, stack, call_depth + 1);
      std::string jump = Run(target, std::move(stack), call_depth + 1);
      if(ins.op == 4)
        return CombineCond(cond, fall, jump);
      return CombineCond(cond, jump, fall);
    }

    case 6: // PushFloat
    {
      if(!floats || !floats->is_array() || ins.a >= floats->size())
        throw DecompileError{"float constant index out of range"};
      stack.push_back(FormatNumber((*floats)[ins.a]));
      return continue_with(std::move(stack));
    }

    case 7: // PushId
    {
      RequireDyn(ins.a);
      stack.push_back(IdentifierText(DynamicId(dynamics, ins.a)));
      return continue_with(std::move(stack));
    }

    case 8: // LoadVar
    case 9:
    {
      stack.push_back(VarTextAt(ins.a));
      return continue_with(std::move(stack));
    }

    case 10: // LoadParentVar(depth, dynIndex)
    {
      RequireDyn(ins.b);
      const std::string var =
          VariableText(DynamicIsEntity(dynamics, ins.b), DynamicId(dynamics, ins.b), options);
      stack.push_back("parent(" + std::to_string(ins.a) + ")." + var);
      return continue_with(std::move(stack));
    }

    case 11: // LoadDynamicParentVar(Instance)
    case 12: // LoadDynamicParentVar(Entity)
    {
      const std::string key = Pop(stack);
      const char *scope = ins.op == 11 ? "instance" : "entity";
      stack.push_back("parent(" + std::to_string(ins.a) + ")." + scope + "[" +
                      DynamicKeyText(key) + "]");
      return continue_with(std::move(stack));
    }

    case 13: // LoadParam
    {
      RequireDyn(ins.a);
      stack.push_back("param[" + IdentifierText(DynamicId(dynamics, ins.a)) + "]");
      return continue_with(std::move(stack));
    }

    case 14: // EvalConfig
    {
      if(!configs || !configs->is_array() || ins.a >= configs->size())
        throw DecompileError{"config table index out of range"};
      stack.push_back(FormatImpl((*configs)[ins.a], options, depth + 1));
      return continue_with(std::move(stack));
    }

    case 15: // EntityMember
    case 16:
    case 17: // Index
    {
      const std::string key = Pop(stack);
      const std::string object = Pop(stack);
      stack.push_back(object + "[" + key + "]");
      return continue_with(std::move(stack));
    }

    case 18: // Length
    {
      const std::string value = Pop(stack);
      stack.push_back("len(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 19: // MakeMap(count)
    {
      const std::size_t count = ins.a;
      if(stack.size() < count * 2)
        throw DecompileError{"expression stack underflow"};
      const std::size_t start = stack.size() - count * 2;
      std::string text = "{";
      for(std::size_t i = 0; i < count; ++i)
      {
        if(i)
          text += ", ";
        text += stack[start + i * 2];
        text += ": ";
        text += stack[start + i * 2 + 1];
      }
      text += "}";
      stack.resize(start);
      stack.push_back(std::move(text));
      return continue_with(std::move(stack));
    }

    case 20: // MakeArray(count)
    {
      const std::size_t count = ins.a;
      if(stack.size() < count)
        throw DecompileError{"expression stack underflow"};
      const std::size_t start = stack.size() - count;
      std::string text = "[";
      for(std::size_t i = 0; i < count; ++i)
      {
        if(i)
          text += ", ";
        text += stack[start + i];
      }
      text += "]";
      stack.resize(start);
      stack.push_back(std::move(text));
      return continue_with(std::move(stack));
    }

    case 21: // ParentEntity(depth)
    {
      stack.push_back("parent_entity(" + std::to_string(ins.a) + ")");
      return continue_with(std::move(stack));
    }

    case 22: // ConcatArray
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("concat(" + a + ", " + b + ")");
      return continue_with(std::move(stack));
    }

    case 23:
    case 24:
    case 25:
    case 26:
    case 27:
    case 28: // Arithmetic
    {
      static const char *const kOps[] = {"+", "-", "*", "/", "%", "^"};
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("(" + a + " " + kOps[ins.op - 23] + " " + b + ")");
      return continue_with(std::move(stack));
    }

    case 29: // Negate
    {
      const std::string value = Pop(stack);
      stack.push_back("-(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 30: // Not
    {
      const std::string value = Pop(stack);
      stack.push_back("!(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 31: // LoadDynamicVar(Instance)
    case 32: // LoadDynamicVar(Entity)
    {
      const std::string key = Pop(stack);
      const char *scope = ins.op == 31 ? "instance" : "entity";
      stack.push_back(std::string(scope) + "[" + DynamicKeyText(key) + "]");
      return continue_with(std::move(stack));
    }

    case 33:
    case 34:
    case 35:
    case 36: // Compare
    {
      static const char *const kOps[] = {"<=", "<", ">=", ">"};
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("(" + a + " " + kOps[ins.op - 33] + " " + b + ")");
      return continue_with(std::move(stack));
    }

    case 37:
    case 38: // Equality
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("(" + a + (ins.op == 37 ? " == " : " != ") + b + ")");
      return continue_with(std::move(stack));
    }

    case 39: // Sqrt
    {
      const std::string value = Pop(stack);
      stack.push_back("sqrt(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 46:
    case 47:
    case 48: // Trig (degrees)
    {
      static const char *const kOps[] = {"sin", "cos", "tan"};
      const std::string value = Pop(stack);
      stack.push_back(std::string(kOps[ins.op - 46]) + "(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 49: // Atan2 (degrees)
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("atan2(" + a + ", " + b + ")");
      return continue_with(std::move(stack));
    }

    case 50:
    case 51: // MagnitudeOrAbs
    {
      const std::string value = Pop(stack);
      stack.push_back("abs(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 52: // HorizontalMagnitude
    {
      const std::string value = Pop(stack);
      stack.push_back("horizontal_len(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 53:
    case 54: // Distance
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      const char *fn = ins.op == 53 ? "dist" : "horizontal_dist";
      stack.push_back(std::string(fn) + "(" + a + ", " + b + ")");
      return continue_with(std::move(stack));
    }

    case 55: // Dot
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("dot(" + a + ", " + b + ")");
      return continue_with(std::move(stack));
    }

    case 56: // Cross
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("cross(" + a + ", " + b + ")");
      return continue_with(std::move(stack));
    }

    case 57: // Normalize
    {
      const std::string value = Pop(stack);
      stack.push_back("normalize(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 58: // MakeVector (x, y, z)
    {
      const std::string z = Pop(stack);
      const std::string y = Pop(stack);
      const std::string x = Pop(stack);
      stack.push_back("vec3(" + x + ", " + y + ", " + z + ")");
      return continue_with(std::move(stack));
    }

    case 60:
    case 61:
    case 62: // VectorComponent X/Y/Z
    {
      static const char *const kComponents[] = {"X", "Y", "Z"};
      const std::string value = Pop(stack);
      stack.push_back(value + "." + kComponents[ins.op - 60]);
      return continue_with(std::move(stack));
    }

    case 63:
    case 64: // Min / Max
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back(std::string(ins.op == 63 ? "min" : "max") + "(" + a + ", " + b + ")");
      return continue_with(std::move(stack));
    }

    case 65: // Clamp
    {
      const std::string hi = Pop(stack);
      const std::string lo = Pop(stack);
      const std::string value = Pop(stack);
      stack.push_back("clamp(" + value + ", " + lo + ", " + hi + ")");
      return continue_with(std::move(stack));
    }

    case 66:
    case 67:
    case 68: // Floor / Ceil / Round
    {
      static const char *const kOps[] = {"floor", "ceil", "round"};
      const std::string value = Pop(stack);
      stack.push_back(std::string(kOps[ins.op - 66]) + "(" + value + ")");
      return continue_with(std::move(stack));
    }

    case 69:
    case 70: // Random
    {
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back(std::string(ins.op == 69 ? "rand" : "rand_int") + "(" + a + ", " + b + ")");
      return continue_with(std::move(stack));
    }

    case 71: // Lerp
    {
      const std::string t = Pop(stack);
      const std::string b = Pop(stack);
      const std::string a = Pop(stack);
      stack.push_back("lerp(" + a + ", " + b + ", " + t + ")");
      return continue_with(std::move(stack));
    }

    default:
      throw DecompileError{"unsupported opcode"};
    }
  }
};

bool TryDecompileInternal(const Json &expr, const ExprFormatOptions &options, int depth,
                          std::string &out, std::string *error)
{
  if(!expr.is_object())
  {
    if(error)
      *error = "value is not an object";
    return false;
  }

  const Json *data = Find(expr, "m_expression");
  if(!data || !data->is_object())
  {
    if(Find(expr, "m_opcodes"))
      data = &expr;
    else if(const Json *target = Find(expr, "m_target");
            target && target->is_object() && Find(*target, "m_expression"))
      return TryDecompileInternal(*target, options, depth, out, error);
    else
    {
      if(error)
        *error = "missing m_expression";
      return false;
    }
  }

  const Json *opcodes = Find(*data, "m_opcodes");
  if(!opcodes || !opcodes->is_array() || opcodes->empty())
  {
    if(error)
      *error = "missing m_opcodes";
    return false;
  }

  try
  {
    Decompiler decompiler{expr, *data, options};
    decompiler.depth = depth;
    decompiler.steps_left = std::max(1, options.max_eval_steps);
    decompiler.dynamics = Find(*data, "m_dynamicVars");
    decompiler.floats = Find(*data, "m_D99EF254");
    decompiler.configs = Find(expr, "m_configVars");
    if(!decompiler.configs)
      decompiler.configs = Find(*data, "m_configVars");

    decompiler.code.reserve(opcodes->size());
    for(const Json &token : *opcodes)
    {
      int64_t byte = 0;
      if(!JsonToI64(token, byte) || byte < 0 || byte > 255)
        throw DecompileError{"invalid opcode byte"};
      decompiler.code.push_back(static_cast<uint8_t>(byte));
    }

    std::vector<std::string> stack;
    out = decompiler.Run(0, std::move(stack), 0);
    return true;
  }
  catch(const DecompileError &failure)
  {
    if(error)
      *error = failure.reason ? failure.reason : "decompile failed";
    return false;
  }
}

std::string FormatImpl(const Json &value, const ExprFormatOptions &options, int depth)
{
  if(depth > options.max_depth)
    return "...";

  if(value.is_null())
    return "null";
  if(value.is_boolean())
    return value.get<bool>() ? "true" : "false";
  if(value.is_number())
    return FormatNumber(value);
  if(value.is_string())
    return value.get<std::string>();

  if(value.is_array())
  {
    std::ostringstream stream;
    stream << "[";
    const int limit_value = std::max(0, options.max_array_items);
    const std::size_t limit =
        std::min<std::size_t>(value.size(), static_cast<std::size_t>(limit_value));
    for(std::size_t i = 0; i < limit; ++i)
    {
      if(i)
        stream << ", ";
      stream << FormatImpl(value[i], options, depth + 1);
    }
    if(value.size() > limit)
    {
      if(limit)
        stream << ", ";
      stream << "...";
    }
    stream << "]";
    return stream.str();
  }

  if(!value.is_object())
    return "?";

  const Json *class_value = Find(value, "$");
  const std::string cls =
      class_value && class_value->is_string() ? class_value->get<std::string>() : std::string();

  if(cls == "map")
    return "map{}";
  if(cls == "teUUID")
  {
    if(const Json *uuid = Find(value, "Value"); uuid && uuid->is_string())
      return uuid->get<std::string>();
  }

  // Graph bundle reference objects.
  if(cls.empty())
  {
    if(const Json *node = Find(value, "node"); node && value.size() == 1)
      return "node(" + FormatImpl(*node, options, depth + 1) + ")";
    if(const Json *item = Find(value, "item"); item && value.size() == 1)
      return "item(" + FormatImpl(*item, options, depth + 1) + ")";
  }

  // Bytecode expression objects.
  const bool expression_class = cls == "STU_919FD47C" || cls == "STUConfigVarExpression" ||
                                cls == "STUConfigVarExpressionData";
  const bool has_expression_data = Find(value, "m_expression") != nullptr ||
                                   Find(value, "m_opcodes") != nullptr;
  if(expression_class || has_expression_data)
  {
    std::string decompiled;
    if(TryDecompileInternal(value, options, depth, decompiled, nullptr))
      return decompiled;

    const Json *data = Find(value, "m_expression");
    if(!data || !data->is_object())
      data = &value;
    return ExpressionFallback(value, *data, options);
  }

  // Literal / variable ConfigVars.
  if(cls == "STUConfigVarBool")
  {
    const Json *inner = Find(value, "m_value");
    return inner && JsonTruthy(*inner) ? "true" : "false";
  }
  if(cls == "STUConfigVarInt" || cls == "STUConfigVarFloat")
  {
    if(const Json *inner = Find(value, "m_value"); inner && !inner->is_null())
      return FormatImpl(*inner, options, depth + 1);
  }
  if(cls == "STUConfigVarDynamic")
  {
    const Json *identifier = Find(value, "m_identifier");
    int64_t id = 0;
    if(identifier)
      JsonToI64(*identifier, id);
    const Json *scope = Find(value, "m_60DB8F99");
    const bool is_entity = scope && JsonTruthy(*scope);
    return VariableText(is_entity, id >= 0 ? static_cast<uint32_t>(id) : 0, options);
  }

  // Common boolean / helper ConfigVars.
  if(cls == "STU_B5A0CAF0")
    return "owner()";
  if(cls == "STU_3832D36C")
    return "ruleset(" + FormatImpl(Child(value, "m_value"), options, depth + 1) + ")";
  if(cls == "STU_3ACE35FB")
    return "stackAllows(" + FormatImpl(Child(value, "m_E50CF556"), options, depth + 1) + ")";
  if(cls == "STU_58AA0A3B")
  {
    const std::string inner = FormatImpl(Child(value, "m_value"), options, depth + 1);
    return "(" + inner + " != null)";
  }
  if(cls == "STU_06610EBC")
  {
    const Json &children = Child(value, "m_configVars");
    if(children.is_array())
      return FormatImpl(children, options, depth + 1);
  }

  // Resource-reference ConfigVars (identifier, message, effect, ...).
  if(const ResourceSpec *spec = ResourceField(cls))
  {
    if(const Json *field_value = Find(value, spec->field);
       field_value && !field_value->is_null())
      return std::string(spec->label) + "(" +
             FormatImpl(*field_value, options, depth + 1) + ")";
  }

  // Vector value objects.
  if(cls == "teVec2" || cls == "teVec3" || cls == "teVec3A" || cls == "teVec4" ||
     cls == "teQuat" || cls == "teColorRGB" || cls == "teColorRGBA")
  {
    const bool color = cls == "teColorRGB" || cls == "teColorRGBA";
    const char *names[4] = {color ? "R" : "X", color ? "G" : "Y", color ? "B" : "Z",
                            color ? "A" : "W"};
    std::string text = "(";
    bool first = true;
    for(const char *name : names)
    {
      const Json *component = Find(value, name);
      if(!component)
        continue;
      if(!first)
        text += ", ";
      first = false;
      text += FormatImpl(*component, options, depth + 1);
    }
    text += ")";
    return text;
  }

  // Generic ConfigVar wrappers that carry a single m_value payload.
  if(cls.size() >= 11 && cls.compare(0, 11, "STUConfigVar") == 0)
  {
    if(const Json *inner = Find(value, "m_value"); inner && !inner->is_null())
      return FormatImpl(*inner, options, depth + 1);
  }

  // Generic object formatting: ClassName(field=value, ...)
  std::string text;
  if(!cls.empty())
    text = cls;
  text += "(";
  bool first = true;
  int shown = 0;
  for(auto it = value.begin(); it != value.end(); ++it)
  {
    const std::string &key = it.key();
    if(key == "$" || key == "m_EE729DCB")
      continue;
    if(key == "m_resourceKey" && it.value().is_null())
      continue;
    if(shown >= 6)
    {
      text += ", ...";
      break;
    }
    if(!first)
      text += ", ";
    first = false;
    text += key;
    text += "=";
    text += FormatImpl(it.value(), options, depth + 1);
    ++shown;
  }
  text += ")";
  return text;
}

} // namespace

std::string FormatValue(const Json &value, const ExprFormatOptions &options)
{
  return FormatImpl(value, options, 0);
}

std::string FormatConfigVar(const Json &value, const ExprFormatOptions &options)
{
  return FormatImpl(value, options, 0);
}

bool TryDecompileExpression(const Json &expression, std::string &out,
                            const ExprFormatOptions &options, std::string *error)
{
  return TryDecompileInternal(expression, options, 0, out, error);
}

std::string FormatExpression(const Json &expression, const ExprFormatOptions &options)
{
  std::string out;
  if(TryDecompileInternal(expression, options, 0, out, nullptr))
    return out;

  const Json *data = Find(expression, "m_expression");
  if(!data || !data->is_object())
    data = &expression;
  return ExpressionFallback(expression, *data, options);
}

bool IsSocketValue(const Json &value)
{
  if(!value.is_object())
    return false;
  const Json *cls = Find(value, "$");
  const Json *links = Find(value, "links");
  return cls && cls->is_string() && links && links->is_array();
}

} // namespace stu
