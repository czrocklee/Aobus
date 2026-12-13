// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/windows/MemoryStreamStorage.h>

#include <combaseapi.h>
#include <windows.h>

#include <cstddef>
#include <cstring>
#include <span>
#include <tuple>
#include <utility>

namespace ao::windows
{
  namespace
  {
    HRESULT lastWin32Hresult() noexcept
    {
      return ::HRESULT_FROM_WIN32(::GetLastError());
    }
  } // namespace

  PreparedMemoryStream::~PreparedMemoryStream()
  {
    reset();
  }

  PreparedMemoryStream::PreparedMemoryStream(PreparedMemoryStream&& other) noexcept
    : _handle{std::exchange(other._handle, nullptr)}, _size{std::exchange(other._size, 0)}
  {
  }

  PreparedMemoryStream& PreparedMemoryStream::operator=(PreparedMemoryStream&& other) noexcept
  {
    if (this != &other)
    {
      reset();
      _handle = std::exchange(other._handle, nullptr);
      _size = std::exchange(other._size, 0);
    }

    return *this;
  }

  void* PreparedMemoryStream::release() noexcept
  {
    _size = 0;
    return std::exchange(_handle, nullptr);
  }

  void PreparedMemoryStream::reset() noexcept
  {
    if (_handle != nullptr)
    {
      std::ignore = ::GlobalFree(_handle);
      _handle = nullptr;
    }

    _size = 0;
  }

  HRESULT prepareMemoryStream(std::span<std::byte const> const bytes, PreparedMemoryStream& prepared) noexcept
  {
    if (bytes.empty())
    {
      prepared.reset();
      return S_OK;
    }

    auto* const handle = ::GlobalAlloc(GMEM_MOVEABLE, bytes.size());

    if (handle == nullptr)
    {
      return lastWin32Hresult();
    }

    auto allocation = PreparedMemoryStream{handle, bytes.size()};
    auto* const target = ::GlobalLock(handle);

    if (target == nullptr)
    {
      return lastWin32Hresult();
    }

    std::memcpy(target, bytes.data(), bytes.size());
    std::ignore = ::GlobalUnlock(handle);
    prepared = std::move(allocation);
    return S_OK;
  }

  HRESULT makeMemoryStream(PreparedMemoryStream prepared, IStream** const stream) noexcept
  {
    auto const size = prepared._size;
    auto status = ::CreateStreamOnHGlobal(prepared._handle, TRUE, stream);

    if (FAILED(status))
    {
      return status;
    }

    // The stream owns the storage now. It starts as long as GlobalSize()
    // reports, so trim it to the prepared bytes.
    std::ignore = prepared.release();
    auto streamSize = ULARGE_INTEGER{};
    streamSize.QuadPart = size;
    status = (*stream)->SetSize(streamSize);

    if (FAILED(status))
    {
      (*stream)->Release();
      *stream = nullptr;
    }

    return status;
  }
} // namespace ao::windows
