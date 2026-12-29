// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "media/file/flac/File.h"

#include "media/file/detail/Content.h"
#include "media/file/detail/Reader.h"
#include "media/file/mp4/File.h"
#include "media/file/mpeg/File.h"
#include "media/file/opus/File.h"
#include "media/file/wav/File.h"
#include <ao/Error.h>
#include <ao/media/file/File.h>
#include <ao/media/file/Visitor.h>
#include <ao/utility/FileAccessPath.h>
#include <ao/utility/MappedFile.h>
#include <ao/utility/Path.h>
#include <ao/utility/String.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace ao::media::file
{
  namespace
  {
    using Creator = std::unique_ptr<detail::Reader> (*)(std::span<std::byte const>);

    constexpr auto kCreatorsByExtension = std::to_array<std::pair<std::string_view, Creator>>({
      {".mp3", [](auto bytes) -> std::unique_ptr<detail::Reader> { return std::make_unique<mpeg::File>(bytes); }},
      {".m4a", [](auto bytes) -> std::unique_ptr<detail::Reader> { return std::make_unique<mp4::File>(bytes); }},
      {".flac", [](auto bytes) -> std::unique_ptr<detail::Reader> { return std::make_unique<flac::File>(bytes); }},
      {".wav", [](auto bytes) -> std::unique_ptr<detail::Reader> { return std::make_unique<wav::File>(bytes); }},
      {".opus", [](auto bytes) -> std::unique_ptr<detail::Reader> { return std::make_unique<opus::File>(bytes); }},
    });

    std::string normalizedExtension(std::filesystem::path const& path)
    {
      auto extension = utility::pathToUtf8(path.extension());
      std::ranges::transform(extension, extension.begin(), utility::toAsciiLower);
      return extension;
    }

    Creator const* findCreator(std::string_view extension)
    {
      // NOLINTNEXTLINE(readability-qualified-auto) -- std::array iterator representations differ across libraries.
      auto const iterator =
        std::ranges::find(kCreatorsByExtension, extension, &std::pair<std::string_view, Creator>::first);
      return iterator != kCreatorsByExtension.end() ? &iterator->second : nullptr;
    }
  } // namespace

  struct File::Impl final
  {
    utility::MappedFile mappedFile;
    std::unique_ptr<detail::Reader> readerPtr;
    mutable std::optional<Result<detail::Content>> optContentResult;
  };

  File::File(std::unique_ptr<Impl> implPtr)
    : _implPtr{std::move(implPtr)}
  {
  }

  File::~File() = default;
  File::File(File&&) noexcept = default;

  bool File::isSupported(std::filesystem::path const& path)
  {
    return findCreator(normalizedExtension(path)) != nullptr;
  }

  Result<File> File::open(std::filesystem::path const& path)
  {
    auto const extension = normalizedExtension(path);
    auto const* const creator = findCreator(extension);

    if (creator == nullptr)
    {
      return makeFailure(Error::Code::NotSupported, "Unsupported media file extension '{}'", extension);
    }

    auto implPtr = std::make_unique<Impl>();

    if (auto const mappedRes = implPtr->mappedFile.map(path); !mappedRes)
    {
      return makeFailure(mappedRes.error(),
                         "Failed to open media file '{}': {}",
                         utility::pathToUtf8(utility::ordinaryFilePath(path)),
                         mappedRes.error().message);
    }

    implPtr->readerPtr = (*creator)(implPtr->mappedFile.bytes());
    return File{std::move(implPtr)};
  }

  Result<PayloadView> File::audioPayload() const
  {
    return _implPtr->readerPtr->audioPayload();
  }

  Result<> File::visit(Visitor& visitor) const
  {
    if (auto const payloadRes = audioPayload(); !payloadRes)
    {
      return makeFailure(payloadRes.error());
    }

    if (!_implPtr->optContentResult)
    {
      _implPtr->optContentResult.emplace(_implPtr->readerPtr->readContent());
    }

    if (!*_implPtr->optContentResult)
    {
      return makeFailure(_implPtr->optContentResult->error());
    }

    _implPtr->optContentResult->value().visit(visitor);
    return {};
  }
} // namespace ao::media::file
