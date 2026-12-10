// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstddef>
#include <cstdint>

// libFuzzer entry for AlacPacketDecoder: the first 24 bytes are an
// ALACSpecificConfig and the rest is one packet. It builds outside Bazel with
// lib/audio/detail/AlacPacketDecoder.cpp and the repository root as include path.
// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer fixes this entry name.
extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const* data, std::size_t size);
