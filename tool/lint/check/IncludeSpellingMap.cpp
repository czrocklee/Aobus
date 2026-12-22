// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "check/IncludeSpellingMap.h"

#include <clang/Basic/FileManager.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/FileSystem.h>
#ifdef _MSC_VER
// LLVM's JSON numeric accessors instantiate narrowing conversions under MSVC /W4.
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
#include <llvm/Support/JSON.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <tuple>
#include <utility>

namespace clang::tidy::readability
{
  namespace
  {
    constexpr std::size_t kInlineCapacity = 256;

    std::string pathKey(llvm::StringRef name)
    {
      auto path = llvm::SmallString<kInlineCapacity>{name};
#ifdef _WIN32
      std::ranges::replace(path, '\\', '/');
#endif
      std::ignore = llvm::sys::path::remove_dots(path, true, llvm::sys::path::Style::posix);
#ifdef _WIN32
      return path.str().lower();
#else
      return path.str().str();
#endif
    }
  } // namespace

  bool IncludeSpellingMap::tryLoad(llvm::StringRef filename)
  {
    auto input = llvm::MemoryBuffer::getFile(filename);

    if (!input)
    {
      return false;
    }

    auto parsed = llvm::json::parse((*input)->getBuffer());

    if (!parsed)
    {
      llvm::consumeError(parsed.takeError());
      return false;
    }

    auto const* doc = parsed->getAsObject();
    auto const* roots = doc != nullptr ? doc->getArray("roots") : nullptr;
    auto const* paths = doc != nullptr ? doc->getObject("paths") : nullptr;

    if (roots == nullptr || roots->empty() || paths == nullptr)
    {
      return false;
    }

    auto map = IncludeSpellingMap{};
    auto mapPath = llvm::SmallString<kInlineCapacity>{filename};

    if (llvm::sys::fs::make_absolute(mapPath))
    {
      return false;
    }

    for (auto const& root : *roots)
    {
      auto const optRoot = root.getAsString();

      if (!optRoot || optRoot->contains('\0'))
      {
        return false;
      }

      auto const directory = *optRoot == "." ? llvm::sys::path::parent_path(mapPath) : *optRoot;

      if (!llvm::sys::path::is_absolute(directory))
      {
        return false;
      }

      if (auto& prefix = map._roots.emplace_back(pathKey(directory)); !prefix.ends_with('/'))
      {
        prefix.push_back('/');
      }
    }

    std::ranges::sort(map._roots, [](auto const& lhs, auto const& rhs) { return lhs.size() > rhs.size(); });

    for (auto const& [source, spelling] : *paths)
    {
      auto const optExpected = spelling.getAsString();
      auto const key = pathKey(source.str());

      if (!optExpected || optExpected->trim().empty() || optExpected->contains('\0') || key.empty() ||
          source.str().contains('\0') || llvm::sys::path::has_root_path(key) || key == ".." || key.starts_with("../"))
      {
        return false;
      }

      auto const [it, inserted] = map._paths.try_emplace(key, optExpected->str());

      if (!inserted && it->second != *optExpected)
      {
        return false;
      }
    }

    *this = std::move(map);
    return true;
  }

  llvm::StringRef IncludeSpellingMap::lookup(llvm::StringRef resolvedPath, FileManager const& files) const
  {
    if (_paths.empty() || resolvedPath.empty())
    {
      return {};
    }

    auto absolute = llvm::SmallString<kInlineCapacity>{resolvedPath};
    std::ignore = files.makeAbsolutePath(absolute);
    auto const path = pathKey(absolute);
    auto relative = llvm::StringRef{path};

    for (auto const& root : _roots)
    {
      if (relative.consume_front(root))
      {
        auto const entry = _paths.find(relative);
        return entry == _paths.end() ? llvm::StringRef{} : llvm::StringRef{entry->second};
      }
    }

    return {};
  }
} // namespace clang::tidy::readability
