// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <llvm/ADT/StringMap.h>
#include <llvm/ADT/StringRef.h>

#include <string>
#include <vector>

namespace clang
{
  class FileManager;
} // namespace clang

namespace clang::tidy::readability
{
  class IncludeSpellingMap final
  {
  public:
    bool tryLoad(llvm::StringRef filename);
    llvm::StringRef lookup(llvm::StringRef resolvedPath, FileManager const& files) const;

  private:
    llvm::StringMap<std::string> _paths;
    std::vector<std::string> _roots;
  };
} // namespace clang::tidy::readability
