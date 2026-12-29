// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/yaml/RymlAdapter.h>

#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/utility/Path.h>

#include <c4/substr.hpp>
#include <c4/yml/reference_resolver.hpp>
#include <gsl-lite/gsl-lite.hpp>
#include <ryml.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::yaml
{
  namespace
  {
    class YamlParseFailure final : public std::exception
    {
    public:
      explicit YamlParseFailure(std::string message)
        : _message{std::move(message)}
      {
      }

      char const* what() const noexcept override { return _message.c_str(); }

    private:
      std::string _message;
    };

    // ryml fixes the error callbacks' void* user data; taking void const* here
    // would only move this finding onto the three callbacks below.
    // NOLINTNEXTLINE(misc-const-correctness)
    std::string callbackFilename(void* const userData)
    {
      auto const* const state = static_cast<ErrorCallbackState const*>(userData);
      return state != nullptr ? state->filename() : std::string{"<buffer>"};
    }

    [[noreturn]] void throwBasicParseFailure(c4::basic_substring<char const> const msg,
                                             c4::yml::ErrorDataBasic const& /*dat*/,
                                             void* const userData)
    {
      AO_EXCEPTION_CARRIER(ForeignCallbackAdapter);
      throw YamlParseFailure{
        std::format("YAML error in {}: {}", callbackFilename(userData), std::string_view{msg.data(), msg.size()})};
    }

    [[noreturn]] void throwDetailedParseFailure(c4::basic_substring<char const> const msg,
                                                c4::yml::ErrorDataParse const& dat,
                                                void* const userData)
    {
      AO_EXCEPTION_CARRIER(ForeignCallbackAdapter);
      throw YamlParseFailure{std::format("YAML parse error at {}:{}:{}: {}",
                                         callbackFilename(userData),
                                         dat.ymlloc.line,
                                         dat.ymlloc.col,
                                         std::string_view{msg.data(), msg.size()})};
    }

    [[noreturn]] void throwVisitFailure(c4::basic_substring<char const> const msg,
                                        c4::yml::ErrorDataVisit const& /*dat*/,
                                        void* const userData)
    {
      AO_EXCEPTION_CARRIER(ForeignCallbackAdapter);
      throw YamlParseFailure{std::format(
        "YAML visit error in {}: {}", callbackFilename(userData), std::string_view{msg.data(), msg.size()})};
    }

    [[noreturn]] void abortBasicFailure(c4::basic_substring<char const> const msg,
                                        c4::yml::ErrorDataBasic const& dat,
                                        void* /*userData*/)
    {
      AO_FATAL("RapidYAML tree error at {}:{}: {}",
               dat.location.line,
               dat.location.col,
               std::string_view{msg.data(), msg.size()});
    }

    [[noreturn]] void abortParseFailure(c4::basic_substring<char const> const msg,
                                        c4::yml::ErrorDataParse const& dat,
                                        void* /*userData*/)
    {
      AO_FATAL("RapidYAML parse escaped its Result boundary at {}:{}: {}",
               dat.ymlloc.line,
               dat.ymlloc.col,
               std::string_view{msg.data(), msg.size()});
    }

    [[noreturn]] void abortVisitFailure(c4::basic_substring<char const> const msg,
                                        c4::yml::ErrorDataVisit const& dat,
                                        void* /*userData*/)
    {
      AO_FATAL("RapidYAML visit error at {}:{}: {}",
               dat.cpploc.line,
               dat.cpploc.col,
               std::string_view{msg.data(), msg.size()});
    }

    ryml::Callbacks parseCallbacks(ErrorCallbackState& state)
    {
      auto result = ryml::Callbacks{};
      result.set_error_basic(throwBasicParseFailure);
      result.set_error_parse(throwDetailedParseFailure);
      result.set_error_visit(throwVisitFailure);
      result.set_user_data(&state);
      return result;
    }

    template<typename Parse>
    Result<> parseWithResult(ryml::Tree& tree, ErrorCallbackState& state, Parse parse)
    {
      tree.callbacks(parseCallbacks(state));
      auto const restoreCallbacks = gsl_lite::finally([&tree] { tree.callbacks(callbacks()); });

      try
      {
        parse();
        return {};
      }
      catch (YamlParseFailure const& failure)
      {
        return makeFailure(Error::Code::FormatRejected, failure.what());
      }
    }
  } // namespace

  ErrorCallbackState::ErrorCallbackState(std::string filename)
    : _filename{std::move(filename)}
  {
  }

  std::string const& ErrorCallbackState::filename() const noexcept
  {
    return _filename;
  }

  ryml::Callbacks callbacks()
  {
    auto result = ryml::Callbacks{};
    result.set_error_basic(abortBasicFailure);
    result.set_error_parse(abortParseFailure);
    result.set_error_visit(abortVisitFailure);
    return result;
  }

  ryml::csubstr toCsubstr(std::string_view value) noexcept
  {
    return {value.data(), value.size()};
  }

  Result<> parseInPlace(ryml::Tree& tree, std::vector<char>& buffer, ErrorCallbackState& state)
  {
    return parseWithResult(
      tree,
      state,
      [&tree, &buffer, &state]
      { ryml::parse_in_place(toCsubstr(state.filename()), {buffer.data(), buffer.size()}, &tree); });
  }

  Result<> parseInArena(ryml::Tree& tree, std::string_view source, ErrorCallbackState& state)
  {
    return parseWithResult(tree,
                           state,
                           [&tree, source, &state]
                           { ryml::parse_in_arena(toCsubstr(state.filename()), toCsubstr(source), &tree); });
  }

  Result<> resolve(ryml::Tree& tree, ErrorCallbackState& state)
  {
    return parseWithResult(tree, state, [&tree] { tree.resolve(); });
  }

  Result<> resolve(ryml::Tree& tree, ErrorCallbackState& state, AliasExpansionBudget budget)
  {
    auto const limits = ryml::AliasExpansionBudget{.nodes = budget.nodes, .scalar_bytes = budget.scalarBytes};
    return parseWithResult(
      tree, state, [&tree, limits] { ryml::ReferenceResolver{}.resolve_with_budget(&tree, limits); });
  }

  ryml::ConstNodeRef findChild(ryml::ConstNodeRef node, std::string_view key) noexcept
  {
    return node.find_child(toCsubstr(key));
  }

  ryml::NodeRef findChild(ryml::NodeRef node, std::string_view key) noexcept
  {
    return node.find_child(toCsubstr(key));
  }

  void setKey(ryml::NodeRef node, std::string_view key)
  {
    node.set_key(node.tree()->to_arena(toCsubstr(key)));
  }

  void setQuotedKey(ryml::NodeRef node, std::string_view key)
  {
    setKey(node, key);
    node.set_key_style(ryml::KEY_DQUO);
  }

  void setValue(ryml::NodeRef node, std::string_view value)
  {
    node.set_val(node.tree()->to_arena(toCsubstr(value)));
  }

  std::string boundedErrorContext(std::string_view context)
  {
    if (context.size() <= kMaximumErrorContextBytes)
    {
      return std::string{context};
    }

    constexpr auto kSuffix = std::string_view{"..."};
    constexpr std::uint8_t kUtf8ContinuationMask = 0xC0;
    constexpr std::uint8_t kUtf8ContinuationTag = 0x80;
    auto length = kMaximumErrorContextBytes - kSuffix.size();

    // Back off to the start of a UTF-8 sequence, so the bounded text never ends
    // inside a character.
    while (length > 0 && (static_cast<unsigned char>(context[length]) & kUtf8ContinuationMask) == kUtf8ContinuationTag)
    {
      --length;
    }

    auto result = std::string{};
    result.reserve(kMaximumErrorContextBytes);
    result.append(context.substr(0, length));
    result.append(kSuffix);
    return result;
  }

  Result<std::vector<char>> readFileResult(std::filesystem::path const& path, std::optional<std::size_t> optMaxBytes)
  {
    auto statusEc = std::error_code{};

    if (auto const status = std::filesystem::status(path, statusEc);
        !statusEc && std::filesystem::exists(status) && !std::filesystem::is_regular_file(status))
    {
      return makeFailure(Error::Code::IoError, "Path is not a regular file: {}", utility::pathToUtf8(path));
    }

    auto ifs = std::ifstream{path, std::ios::binary | std::ios::ate};

    if (!ifs)
    {
      return makeFailure(Error::Code::IoError, "Failed to open file: {}", utility::pathToUtf8(path));
    }

    auto const endOffset = static_cast<std::streamoff>(ifs.tellg());

    if (endOffset < 0)
    {
      return makeFailure(Error::Code::IoError, "Failed to inspect file size: {}", utility::pathToUtf8(path));
    }

    auto const unsignedSize = static_cast<std::uintmax_t>(endOffset);

    if (!std::in_range<std::size_t>(unsignedSize) || !std::in_range<std::streamsize>(unsignedSize))
    {
      return makeFailure(Error::Code::ValueTooLarge, "File is too large to read: {}", utility::pathToUtf8(path));
    }

    auto const size = static_cast<std::size_t>(unsignedSize);
    ifs.seekg(0, std::ios::beg);

    if (!ifs)
    {
      return makeFailure(Error::Code::IoError, "Failed to seek file: {}", utility::pathToUtf8(path));
    }

    if (optMaxBytes && size > *optMaxBytes)
    {
      return makeFailure(Error::Code::ValueTooLarge,
                         "File '{}' is {} bytes; maximum allowed is {}",
                         utility::pathToUtf8(path),
                         size,
                         *optMaxBytes);
    }

    auto buffer = std::vector<char>(size);

    if (!ifs.read(buffer.data(), static_cast<std::streamsize>(size)))
    {
      return makeFailure(Error::Code::IoError, "Failed to read file: {}", utility::pathToUtf8(path));
    }

    return buffer;
  }

  std::string_view scalarView(ryml::ConstNodeRef const& node)
  {
    if (!node.has_val())
    {
      return {};
    }

    auto const val = node.val();
    return {val.data(), val.size()};
  }

  std::string_view keyView(ryml::ConstNodeRef const& node)
  {
    if (!node.has_key())
    {
      return {};
    }

    auto const key = node.key();
    return {key.data(), key.size()};
  }

  bool tryParseScalar(std::string_view text, bool& value) noexcept
  {
    if (text == "true")
    {
      value = true;
      return true;
    }

    if (text == "false")
    {
      value = false;
      return true;
    }

    return false;
  }

  bool tryReadScalar(ryml::ConstNodeRef const& node, std::string_view& value) noexcept
  {
    if (!node.has_val() || node.val_is_null())
    {
      return false;
    }

    value = scalarView(node);
    return true;
  }

  bool tryReadScalar(ryml::ConstNodeRef const& node, std::string& value)
  {
    auto view = std::string_view{};

    if (!tryReadScalar(node, view))
    {
      return false;
    }

    value = view;
    return true;
  }

  bool readBoolOr(ryml::ConstNodeRef const& node, bool defaultValue)
  {
    bool value = false;
    return tryReadScalar(node, value) ? value : defaultValue;
  }
} // namespace ao::yaml
