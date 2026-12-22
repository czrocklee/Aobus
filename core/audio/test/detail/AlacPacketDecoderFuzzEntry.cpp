// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/test/detail/AlacPacketDecoderFuzzEntry.h"

#include "audio/detail/AlacPacketDecoder.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer fixes this entry name.
extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const* data, std::size_t size)
{
  using ao::audio::detail::AlacPacketDecoder;
  using ao::audio::detail::kAlacSpecificConfigBytes;

  auto const input = std::as_bytes(std::span<std::uint8_t const>{data, size});

  if (input.size() < kAlacSpecificConfigBytes)
  {
    return 0;
  }

  auto decoderRes = AlacPacketDecoder::create(input.first<kAlacSpecificConfigBytes>());

  if (!decoderRes)
  {
    return 0;
  }

  auto pcm = std::vector<std::byte>(decoderRes->maxPacketPcmBytes());
  std::ignore = decoderRes->decode(input.subspan(kAlacSpecificConfigBytes), pcm);
  return 0;
}
