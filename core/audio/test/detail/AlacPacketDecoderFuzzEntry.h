// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstddef>
#include <cstdint>

// libFuzzer entry for AlacPacketDecoder: the first 24 bytes are an
// ALACSpecificConfig and the rest is one packet. For the standalone build,
// see test/data/audio/alac/README.md.
// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer fixes this entry name.
extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const* data, std::size_t size);
