// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/DecoderFactory.h"

#include "audio/AacDecoderSession.h"
#include "audio/AlacDecoderSession.h"
#include "audio/FlacDecoderSession.h"
#include "audio/Mp3DecoderSession.h"
#include "audio/OpusDecoderSession.h"
#include "audio/WavDecoderSession.h"
#include <ao/Error.h>
#include <ao/audio/DecoderSession.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/media/mp4/SampleDescription.h>
#include <ao/utility/MappedFile.h>
#include <ao/utility/Path.h>
#include <ao/utility/String.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace ao::audio
{
  namespace
  {
    template<typename Session>
    Result<std::unique_ptr<DecoderSession>> openConcreteSession(std::filesystem::path const& filePath,
                                                                std::optional<SampleEncoding> optOutputEncoding)
    {
      auto sessionRes = Session::open(filePath, optOutputEncoding);

      if (!sessionRes)
      {
        return makeFailure(sessionRes.error());
      }

      return std::unique_ptr<DecoderSession>{std::move(*sessionRes)};
    }
  } // namespace

  Result<std::unique_ptr<DecoderSession>> openDecoderSession(std::filesystem::path const& filePath,
                                                             std::optional<SampleEncoding> optOutputEncoding)
  {
    auto ext = utility::pathToUtf8(filePath.extension());
    std::ranges::transform(ext, ext.begin(), utility::toAsciiLower);

    if (ext == ".flac")
    {
      return openConcreteSession<FlacDecoderSession>(filePath, optOutputEncoding);
    }

    if (ext == ".m4a")
    {
      auto mappedFile = utility::MappedFile{};

      if (auto const mapRes = mappedFile.map(filePath); !mapRes)
      {
        return makeFailure(mapRes.error(),
                           Error::Code::IoError,
                           "Failed to map '{}': {}",
                           utility::pathToUtf8(filePath),
                           mapRes.error().message);
      }

      auto const sampleEntryTypeRes = media::mp4::audioSampleEntryType(mappedFile.bytes());

      if (!sampleEntryTypeRes)
      {
        if (sampleEntryTypeRes.error().code == Error::Code::NotFound)
        {
          return makeFailure(sampleEntryTypeRes.error(),
                             Error::Code::NotSupported,
                             "MP4 container in '{}' has no supported audio track",
                             utility::pathToUtf8(filePath));
        }

        return makeFailure(sampleEntryTypeRes.error());
      }

      auto const& sampleEntryType = *sampleEntryTypeRes;

      if (sampleEntryType == "alac")
      {
        return openConcreteSession<AlacDecoderSession>(filePath, optOutputEncoding);
      }

      if (sampleEntryType == "mp4a")
      {
        return openConcreteSession<AacDecoderSession>(filePath, optOutputEncoding);
      }

      return makeFailure(Error::Code::NotSupported,
                         "Unsupported MP4 audio codec '{}' in '{}'",
                         sampleEntryType,
                         utility::pathToUtf8(filePath));
    }

    if (ext == ".mp3")
    {
      return openConcreteSession<Mp3DecoderSession>(filePath, optOutputEncoding);
    }

    if (ext == ".wav")
    {
      return openConcreteSession<WavDecoderSession>(filePath, optOutputEncoding);
    }

    if (ext == ".opus")
    {
      return openConcreteSession<OpusDecoderSession>(filePath, optOutputEncoding);
    }

    return makeFailure(Error::Code::NotSupported, "Unsupported audio file extension '{}'", ext);
  }
} // namespace ao::audio
