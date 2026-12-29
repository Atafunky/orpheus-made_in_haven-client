#include "UI/statescript_annotations.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace statescript_annotations;

void Require(bool condition, const char *error)
{
  if(!condition) throw std::runtime_error(error);
}

int main()
{
  const auto token = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto directory = fs::current_path() / ("debugger-annotations-" + std::to_string(token));
  try
  {
    Require(fs::create_directory(directory), "create fixture directory");
    const auto legacy = directory / L"statescript_annotations.txt";
    const auto file = directory / L"statescript_annotations.json";
    const VariableKey entity{0xab, VariableScope::Entity, 0xff};
    const VariableKey instance{0xab, VariableScope::Instance, 0xff};
    const std::string original = "\xe7\x9b\xb8\xe6\x9c\xba \"yaw\"";
    const auto same = [](const std::string *name, const std::string &expected) {
      return name && *name == expected;
    };
    std::ofstream(legacy) << "N ab ee 6e6f6465\nV ab 0 63 ff 6f6c64\n"
                            "V ab 0 0 ff 6e6577\nV ab 1 c ff 6f74686572\n";
    Store store;
    Require(store.Load(file), "load legacy annotations");
    Require(same(store.NodeName(0xab, 0xee), "node"), "decode legacy node");
    Require(same(store.VariableName(entity), "new"), "prefer stable legacy entry");
    Require(same(store.VariableName(instance), "other"), "preserve other scope");
    Require(store.SetVariableName(entity, original), "save UTF-8 JSON");
    Require(store.SetNodeName(0xab, 0xee, original), "replace existing JSON");
    std::ifstream input(file, std::ios::binary);
    const std::string saved{std::istreambuf_iterator<char>(input), {}};
    input.close();
    Require(saved.find(original.substr(0, 6)) != std::string::npos, "persist original Unicode text");
    Require(fs::is_regular_file(legacy), "keep legacy file");
    Store restored;
    Require(restored.Load(file), "restart with JSON");
    Require(same(restored.VariableName(entity), original), "restore UTF-8 variable name");
    Require(same(restored.NodeName(0xab, 0xee), original), "restore UTF-8 node name");
    fs::create_directory(directory / L"statescript_annotations.json.tmp");
    Require(!restored.SetVariableName(entity, "discarded"), "report save failure");
    Require(same(restored.VariableName(entity), original), "rollback variable name");
    Require(!restored.SetNodeName(0xab, 0xee, "discarded"), "report node save failure");
    Require(same(restored.NodeName(0xab, 0xee), original), "rollback node name");
    fs::remove(directory / L"statescript_annotations.json.tmp");
    Require(restored.SetVariableName(entity, ""), "clear variable name");
    Require(store.Load(file) && !store.VariableName(entity), "restart after clearing name");
    std::ofstream(file) << "invalid JSON";
    Require(!store.Load(file), "reject corrupt JSON");
    Require(!store.SetVariableName(entity, "replacement"), "protect corrupt JSON from overwrite");
    std::ifstream corrupt(file);
    std::string contents;
    std::getline(corrupt, contents);
    Require(contents == "invalid JSON", "keep corrupt JSON intact");
    corrupt.close();
    fs::remove_all(directory);
  }
  catch(const std::exception &error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
