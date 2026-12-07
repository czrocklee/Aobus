// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <string_view>

namespace
{
  std::string utf8(std::wstring_view const value)
  {
    if (value.empty())
    {
      return {};
    }

    auto const size = ::WideCharToMultiByte(CP_UTF8,
                                            WC_ERR_INVALID_CHARS,
                                            value.data(),
                                            static_cast<std::int32_t>(value.size()),
                                            nullptr,
                                            0,
                                            nullptr,
                                            nullptr);
    auto result = std::string(static_cast<std::size_t>(size), '\0');
    ::WideCharToMultiByte(CP_UTF8,
                          WC_ERR_INVALID_CHARS,
                          value.data(),
                          static_cast<std::int32_t>(value.size()),
                          result.data(),
                          size,
                          nullptr,
                          nullptr);
    return result;
  }
} // namespace

// The MSVC CRT requires this exact external entry-point signature.
// NOLINTNEXTLINE(aobus-modernize-use-sized-integer-types,misc-use-internal-linkage)
int wmain(int argumentCount, wchar_t** argumentValues)
{
  auto const arguments = std::span<wchar_t const* const>{argumentValues, static_cast<std::size_t>(argumentCount)};
  auto* const eventHandle = arguments.size() >= 3 ? ::OpenEventW(EVENT_MODIFY_STATE, FALSE, arguments[2]) : nullptr;
  auto const outputPath = arguments.size() >= 2 ? std::filesystem::path{arguments[1]} : std::filesystem::path{};
  auto const probeValue = arguments.size() >= 4 ? std::wcstoull(arguments[3], nullptr, 10) : 0;
  // The probe intentionally reconstructs a foreign-process handle value to test whether it is unusable.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  auto* const probeHandle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(probeValue));
  // Handle values are process-local and may name an unrelated object in this child. The parent
  // verifies object identity by checking whether this probe byte reaches its pipe.
  if (DWORD flags = 0; arguments.size() >= 4 && ::GetHandleInformation(probeHandle, &flags) != FALSE)
  {
    DWORD written = 0;
    constexpr char kProbe = 'x';
    ::WriteFile(probeHandle, &kProbe, 1, &written, nullptr);
  }

  {
    auto output = std::ofstream{outputPath, std::ios::binary};

    if (!output)
    {
      if (eventHandle != nullptr)
      {
        ::SetEvent(eventHandle);
        ::CloseHandle(eventHandle);
      }

      return 3;
    }

    output << "argc=" << arguments.size() << '\n';

    for (std::size_t index = 1; index < arguments.size(); ++index)
    {
      output << index << '=' << utf8(arguments[index]) << '\n';
    }
  }

  if (eventHandle != nullptr)
  {
    ::SetEvent(eventHandle);
    ::CloseHandle(eventHandle);
  }

  return 0;
}
