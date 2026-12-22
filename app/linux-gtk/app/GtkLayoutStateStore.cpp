// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/GtkLayoutStateStore.h"

#include <ao/rt/ConfigStore.h>
#include <ao/rt/Log.h>
#include <ao/uimodel/library/presentation/ListPresentationPreferenceYamlSchema.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayoutYamlSchema.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/utility/Uuid.h>

#include <filesystem>
#include <memory>

namespace ao::gtk
{
  GtkLayoutStateStore::GtkLayoutStateStore(std::filesystem::path const& libraryPath,
                                           utility::UuidBytes const& libraryId)
    : _libraryId{libraryId}
  {
    auto const configPath = libraryPath / "gtk_layout.yaml";
    _storePtr = std::make_unique<rt::ConfigStore>(configPath);
  }

  GtkLayoutStateStore::~GtkLayoutStateStore() = default;

  GtkLayoutStateStore::GtkLayoutStateStore(GtkLayoutStateStore&&) noexcept = default;
  GtkLayoutStateStore& GtkLayoutStateStore::operator=(GtkLayoutStateStore&&) noexcept = default;

  void GtkLayoutStateStore::load(uimodel::TrackColumnLayouts::Snapshot& layoutState,
                                 uimodel::ListPresentations::Snapshot& prefState) const
  {
    auto const loadedLayoutsRes = _storePtr->load(
      uimodel::kTrackColumnLayoutsConfigGroup, layoutState, uimodel::TrackColumnLayoutYamlSchema{_libraryId});

    if (!loadedLayoutsRes)
    {
      APP_LOG_DEBUG("GtkLayoutStateStore: Failed to load column layouts: {}", loadedLayoutsRes.error().message);
    }

    auto const loadedPreferencesRes = _storePtr->load(
      uimodel::kListPresentationsConfigGroup, prefState, uimodel::ListPresentationPreferenceYamlSchema{_libraryId});

    if (!loadedPreferencesRes)
    {
      APP_LOG_DEBUG(
        "GtkLayoutStateStore: Failed to load presentation preferences: {}", loadedPreferencesRes.error().message);
    }
  }

  void GtkLayoutStateStore::save(uimodel::TrackColumnLayouts::Snapshot const& layoutState,
                                 uimodel::ListPresentations::Snapshot const& prefState)
  {
    if (auto const res = _storePtr->saveTogether(
          rt::configWrite(
            uimodel::kTrackColumnLayoutsConfigGroup, layoutState, uimodel::TrackColumnLayoutYamlSchema{_libraryId}),
          rt::configWrite(uimodel::kListPresentationsConfigGroup,
                          prefState,
                          uimodel::ListPresentationPreferenceYamlSchema{_libraryId}));
        !res)
    {
      APP_LOG_ERROR("GtkLayoutStateStore: Failed to save: {}", res.error().message);
    }
  }
} // namespace ao::gtk
