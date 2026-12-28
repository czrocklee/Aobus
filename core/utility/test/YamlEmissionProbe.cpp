// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/yaml/Reflect.h>
#include <ao/yaml/RymlAdapter.h>
#include <ao/yaml/Serialization.h>

#include <ryml.hpp>
#include <ryml_std.hpp>

#include <cstddef>
#include <iostream>
#include <map>
#include <span>
#include <string>
#include <string_view>

int main(int argc, char* argv[])
{
  auto const args = std::span{argv, static_cast<std::size_t>(argc)};

  if (args.size() != 2)
  {
    return 1;
  }

  if (auto const format = std::string_view{args[1]}; format == "json")
  {
    auto tree = ryml::parse_in_arena("{nul: old, literal: old}");
    ao::yaml::writeScalar(tree.rootref()["nul"], "a\0b");
    ao::yaml::writeScalar(tree.rootref()["literal"], R"(a\0b)");
    std::cout << ryml::emitrs_json<std::string>(tree);
  }
  else if (format == "json-controls" || format == "yaml-controls")
  {
    auto tree = ao::yaml::buildTree(std::map<std::string, std::string>{
      {"nan", "first"},
      {".nan", "second"},
      {"true", "yes"},
      {"007", "42"},
      {std::string(512, '\\'), "long"},
    });
    auto root = tree.rootref();
    auto const add = [&](std::string_view text)
    {
      auto const entry = root.append_child();
      ao::yaml::setKey(entry, text);
      ao::yaml::setValue(entry, text);
    };

    for (char code = 1; code < 32; ++code)
    {
      add(std::string{'a', code, 'b'});
    }

    add(std::string(512, '\x01'));
    add("a\x7Fz");
    add("\u0080\u0085\u009F\u00A0\uFFFE\uFFFF");
    add("a \u2028  b \u2029  c");
    add(R"(\u0001 \x1B "quoted" café)");
    std::cout << (format == "json-controls" ? ryml::emitrs_json<std::string>(tree)
                                            : ryml::emitrs_yaml<std::string>(tree));
  }
  else if (format == "yaml")
  {
    auto tree = ryml::parse_in_arena("block:\n  &bk !custom seed: payload\n  alias: *bk\n"
                                     "flow: {&fk !custom seed: payload, alias: *fk}\n");
    auto const key = std::string(512, '\0');
    ao::yaml::setKey(tree.rootref()["block"]["seed"], key);
    ao::yaml::setKey(tree.rootref()["flow"]["seed"], key);
    std::cout << ryml::emitrs_yaml<std::string>(tree);
  }
  else
  {
    return 1;
  }

  return 0;
}
