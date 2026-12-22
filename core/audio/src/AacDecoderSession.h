// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "audio/detail/DecoderSessionBase.h"
#include <ao/Error.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/PcmBlock.h>
#include <ao/audio/SampleEncoding.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>

namespace ao::audio
{
  class [[nodiscard]] AacDecoderSession final : public detail::DecoderSessionBase<AacDecoderSession>
  {
  public:
    ~AacDecoderSession() override;

    AacDecoderSession(AacDecoderSession const&) = delete;
    AacDecoderSession& operator=(AacDecoderSession const&) = delete;
    AacDecoderSession(AacDecoderSession&&) = delete;
    AacDecoderSession& operator=(AacDecoderSession&&) = delete;

    Result<> seek(std::chrono::milliseconds offset) noexcept override;
    bool needsSeekWorker(std::chrono::milliseconds offset) const noexcept override;
    Result<> seekInterruptibly(std::chrono::milliseconds offset, std::stop_token stopToken) noexcept override;
    Result<> seekAfterDiscard(std::chrono::milliseconds offset, std::stop_token stopToken) noexcept override;
    void flush() noexcept override;

    Result<PcmBlock> readNextBlock() noexcept override;
    DecodedStreamInfo streamInfo() const noexcept override;

  private:
    friend class detail::DecoderSessionBase<AacDecoderSession>;

    explicit AacDecoderSession(std::optional<SampleEncoding> optOutputEncoding);
    Result<> initialize(std::filesystem::path const& filePath) noexcept;

    struct Impl;
    std::unique_ptr<Impl> _implPtr;
  };
} // namespace ao::audio
