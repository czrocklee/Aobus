// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/backend/detail/AlsaMixerSession.h"
#include "test/audio/backend/AlsaMixerTestSupport.h"
#include "test/audio/backend/detail/AlsaDiscoveryScanTestSupport.h"

#include <catch2/catch_test_macros.hpp>

extern "C"
{
#include <alsa/asoundlib.h>
}

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ao::audio::backend::detail::test
{
  namespace
  {
    constexpr std::int32_t kPcmCard = 4;
    constexpr std::int32_t kOtherCard = 7;
    constexpr std::string_view kMixerName = "hw:4";

    enum class MixerFault : std::uint8_t
    {
      None,
      DifferentControlCard,
      NonHardwareControl,
      DisconnectOnLoad,
    };

    class MixerScript;

    MixerScript*& activeMixerScript()
    {
      static thread_local MixerScript* script = nullptr;
      return script;
    }

    class MixerScript final
    {
    public:
      explicit MixerScript(MixerFault fault = MixerFault::None)
        : _fault{fault}
      {
        activeMixerScript() = this;
      }

      ~MixerScript() { activeMixerScript() = nullptr; }

      MixerScript(MixerScript const&) = delete;
      MixerScript& operator=(MixerScript const&) = delete;
      MixerScript(MixerScript&&) = delete;
      MixerScript& operator=(MixerScript&&) = delete;

      // These aligned addresses are opaque tokens. The wrappers compare them
      // but never dereference them or pass them to libasound.
      ::snd_pcm_t* pcm() { return reinterpret_cast<::snd_pcm_t*>(&_pcm); }
      ::snd_mixer_t* mixer() { return reinterpret_cast<::snd_mixer_t*>(&_mixer); }
      ::snd_hctl_t* hctl() { return reinterpret_cast<::snd_hctl_t*>(&_hctl); }
      ::snd_ctl_t* ctl() { return reinterpret_cast<::snd_ctl_t*>(&_ctl); }

      std::int32_t ctlCard() const { return _fault == MixerFault::DifferentControlCard ? kOtherCard : kPcmCard; }
      ::snd_ctl_type_t ctlType() const
      {
        return _fault == MixerFault::NonHardwareControl ? SND_CTL_TYPE_EXT : SND_CTL_TYPE_HW;
      }
      bool isPcmDisconnected() const { return _fault == MixerFault::DisconnectOnLoad && _loaded; }
      bool isAttached() const { return _attached; }
      bool isLoaded() const { return _loaded; }
      std::uint32_t closeCount() const { return _closes; }

      bool tryAttach(::snd_mixer_t* handle, char const* name)
      {
        _attached = handle == mixer() && name != nullptr && name == kMixerName;
        return _attached;
      }

      bool tryReadCardInfo(::snd_ctl_t* handle, ::snd_ctl_card_info_t* info)
      {
        if (handle != ctl() || info == nullptr)
        {
          return false;
        }

        _cardInfo = info;
        return true;
      }

      std::int32_t cardNumber(::snd_ctl_card_info_t const* info) const
      {
        return info != nullptr && info == _cardInfo ? ctlCard() : -1;
      }

      bool tryRegister(::snd_mixer_t* handle)
      {
        _registered = handle == mixer();
        return _registered;
      }

      bool tryLoad(::snd_mixer_t* handle)
      {
        _loaded = handle == mixer() && _registered;
        return _loaded;
      }

      void recordClose() { ++_closes; }

    private:
      MixerFault _fault;
      bool _attached = false;
      bool _registered = false;
      bool _loaded = false;
      ::snd_ctl_card_info_t const* _cardInfo = nullptr;
      std::uint32_t _closes = 0;
      std::max_align_t _pcm{};
      std::max_align_t _mixer{};
      std::max_align_t _hctl{};
      std::max_align_t _ctl{};
    };
  } // namespace

  // ELF --wrap applies only to this test executable. With no active script,
  // the backend's other native cases still reach the original ALSA functions.
  extern "C"
  {
    decltype(::snd_pcm_info) nativePcmInfo asm("__real_snd_pcm_info");
    decltype(::snd_pcm_info) scriptedPcmInfo asm("__wrap_snd_pcm_info");
    decltype(::snd_pcm_info_get_card) nativePcmInfoCard asm("__real_snd_pcm_info_get_card");
    decltype(::snd_pcm_info_get_card) scriptedPcmInfoCard asm("__wrap_snd_pcm_info_get_card");
    decltype(::snd_mixer_open) nativeMixerOpen asm("__real_snd_mixer_open");
    decltype(::snd_mixer_open) scriptedMixerOpen asm("__wrap_snd_mixer_open");
    decltype(::snd_mixer_close) nativeMixerClose asm("__real_snd_mixer_close");
    decltype(::snd_mixer_close) scriptedMixerClose asm("__wrap_snd_mixer_close");
    decltype(::snd_mixer_attach) nativeMixerAttach asm("__real_snd_mixer_attach");
    decltype(::snd_mixer_attach) scriptedMixerAttach asm("__wrap_snd_mixer_attach");
    decltype(::snd_mixer_get_hctl) nativeMixerGetHctl asm("__real_snd_mixer_get_hctl");
    decltype(::snd_mixer_get_hctl) scriptedMixerGetHctl asm("__wrap_snd_mixer_get_hctl");
    decltype(::snd_hctl_ctl) nativeHctlCtl asm("__real_snd_hctl_ctl");
    decltype(::snd_hctl_ctl) scriptedHctlCtl asm("__wrap_snd_hctl_ctl");
    decltype(::snd_ctl_type) nativeCtlType asm("__real_snd_ctl_type");
    decltype(::snd_ctl_type) scriptedCtlType asm("__wrap_snd_ctl_type");
    decltype(::snd_ctl_card_info) nativeCtlCardInfo asm("__real_snd_ctl_card_info");
    decltype(::snd_ctl_card_info) scriptedCtlCardInfo asm("__wrap_snd_ctl_card_info");
    decltype(::snd_ctl_card_info_get_card) nativeCtlInfoCard asm("__real_snd_ctl_card_info_get_card");
    decltype(::snd_ctl_card_info_get_card) scriptedCtlInfoCard asm("__wrap_snd_ctl_card_info_get_card");
    decltype(::snd_mixer_selem_register) nativeMixerRegister asm("__real_snd_mixer_selem_register");
    decltype(::snd_mixer_selem_register) scriptedMixerRegister asm("__wrap_snd_mixer_selem_register");
    decltype(::snd_mixer_load) nativeMixerLoad asm("__real_snd_mixer_load");
    decltype(::snd_mixer_load) scriptedMixerLoad asm("__wrap_snd_mixer_load");

    int scriptedPcmInfo(::snd_pcm_t* pcm, ::snd_pcm_info_t* info)
    {
      if (auto const optStatus = readScriptedPcmInfo(pcm, info); optStatus)
      {
        return *optStatus;
      }

      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        CHECK(pcm == script->pcm());
        return script->isPcmDisconnected() ? -ENODEV : 0;
      }

      return nativePcmInfo(pcm, info);
    }

    int scriptedPcmInfoCard(::snd_pcm_info_t const* info)
    {
      if (auto const optCard = readScriptedPcmInfoCard(info); optCard)
      {
        return *optCard;
      }

      return activeMixerScript() != nullptr ? kPcmCard : nativePcmInfoCard(info);
    }

    int scriptedMixerOpen(::snd_mixer_t** mixer, int mode)
    {
      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        *mixer = script->mixer();
        return 0;
      }

      return nativeMixerOpen(mixer, mode);
    }

    int scriptedMixerClose(::snd_mixer_t* mixer)
    {
      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        CHECK(mixer == script->mixer());
        script->recordClose();
        return 0;
      }

      return nativeMixerClose(mixer);
    }

    int scriptedMixerAttach(::snd_mixer_t* mixer, char const* name)
    {
      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        return script->tryAttach(mixer, name) ? 0 : -ENOENT;
      }

      return nativeMixerAttach(mixer, name);
    }

    int scriptedMixerGetHctl(::snd_mixer_t* mixer, char const* name, ::snd_hctl_t** hctl)
    {
      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        if (!script->isAttached() || mixer != script->mixer() || name == nullptr || name != kMixerName)
        {
          return -ENOENT;
        }

        *hctl = script->hctl();
        return 0;
      }

      return nativeMixerGetHctl(mixer, name, hctl);
    }

    ::snd_ctl_t* scriptedHctlCtl(::snd_hctl_t* hctl)
    {
      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        return hctl == script->hctl() ? script->ctl() : nullptr;
      }

      return nativeHctlCtl(hctl);
    }

    ::snd_ctl_type_t scriptedCtlType(::snd_ctl_t* ctl)
    {
      if (auto const optType = readScriptedScanControlType(ctl); optType)
      {
        return *optType;
      }

      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        CHECK(ctl == script->ctl());
        return script->ctlType();
      }

      return nativeCtlType(ctl);
    }

    int scriptedCtlCardInfo(::snd_ctl_t* ctl, ::snd_ctl_card_info_t* info)
    {
      if (tryReadScriptedScanCardInfo(ctl, info))
      {
        return 0;
      }

      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        return script->tryReadCardInfo(ctl, info) ? 0 : -ENODEV;
      }

      return nativeCtlCardInfo(ctl, info);
    }

    int scriptedCtlInfoCard(::snd_ctl_card_info_t const* info)
    {
      if (auto const optCard = readScriptedScanCardNumber(info); optCard)
      {
        return *optCard;
      }

      auto const* const script = activeMixerScript();
      return script != nullptr ? script->cardNumber(info) : nativeCtlInfoCard(info);
    }

    int scriptedMixerRegister(::snd_mixer_t* mixer, ::snd_mixer_selem_regopt* options, ::snd_mixer_class_t** mixerClass)
    {
      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        return script->tryRegister(mixer) ? 0 : -ENODEV;
      }

      return nativeMixerRegister(mixer, options, mixerClass);
    }

    int scriptedMixerLoad(::snd_mixer_t* mixer)
    {
      if (auto* const script = activeMixerScript(); script != nullptr)
      {
        return script->tryLoad(mixer) ? 0 : -ENODEV;
      }

      return nativeMixerLoad(mixer);
    }
  }

  TEST_CASE("NativeAlsaMixer - the requested attachment name does not admit substituted controls")
  {
    auto fault = MixerFault::None;

    SECTION("hardware controls are on a different card")
    {
      fault = MixerFault::DifferentControlCard;
    }

    SECTION("plugin controls report the matching card number")
    {
      fault = MixerFault::NonHardwareControl;
    }

    auto script = MixerScript{fault};
    auto const ioPtr = nativeAlsaMixerOpenFactory().open(script.pcm());

    CHECK(script.isAttached());
    CHECK_FALSE(script.isLoaded());
    REQUIRE_FALSE(ioPtr);
    CHECK(script.closeCount() == 1U);
  }

  TEST_CASE("NativeAlsaMixer - matching hardware controls are retained while the PCM stays connected")
  {
    auto script = MixerScript{};
    auto ioPtr = nativeAlsaMixerOpenFactory().open(script.pcm());

    REQUIRE(ioPtr);
    CHECK(script.closeCount() == 0U);
    ioPtr.reset();
    CHECK(script.closeCount() == 1U);
  }

  TEST_CASE("NativeAlsaMixer - matching hardware controls are discarded if the PCM disconnects during load")
  {
    // A recycled card slot can still report the requested card number while
    // the original PCM handle can no longer answer a query.
    auto script = MixerScript{MixerFault::DisconnectOnLoad};
    auto const ioPtr = nativeAlsaMixerOpenFactory().open(script.pcm());

    CHECK(script.isLoaded());
    REQUIRE_FALSE(ioPtr);
    CHECK(script.closeCount() == 1U);
  }
} // namespace ao::audio::backend::detail::test
