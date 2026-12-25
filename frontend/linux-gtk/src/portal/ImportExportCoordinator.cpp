// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/portal/ImportExportCoordinator.h"

#include "linux-gtk/app/AppDialog.h"
#include "linux-gtk/app/ThemeCoordinator.h"
#include "linux-gtk/common/AccessibleLabel.h"
#include "linux-gtk/i18n/GtkText.h"
#include "linux-gtk/layout/LayoutConstants.h"
#include "linux-gtk/portal/ImportExportCallbacks.h"
#include "linux-gtk/portal/LibraryImportExportWorkflow.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/uimodel/library/presentation/LibraryTransferPresentation.h>
#include <ao/utility/Path.h>

#include <giomm/asyncresult.h>
#include <giomm/liststore.h>
#include <glibmm/error.h>
#include <glibmm/refptr.h>
#include <gtkmm/box.h>
#include <gtkmm/dialog.h>
#include <gtkmm/dropdown.h>
#include <gtkmm/enums.h>
#include <gtkmm/error.h>
#include <gtkmm/filedialog.h>
#include <gtkmm/filefilter.h>
#include <gtkmm/label.h>
#include <gtkmm/listitem.h>
#include <gtkmm/object.h>
#include <gtkmm/signallistitemfactory.h>
#include <gtkmm/stringlist.h>
#include <gtkmm/stringobject.h>
#include <gtkmm/window.h>
#include <pangomm/layout.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace ao::gtk::portal
{
  namespace
  {
    constexpr int kExportModeWidthChars = 48;

    class ExportModeLabel final : public Gtk::Label
    {
    protected:
      void measure_vfunc(Gtk::Orientation orientation,
                         int forSize,
                         int& minimum,
                         int& natural,
                         int& minimumBaseline,
                         int& naturalBaseline) const override
      {
        Gtk::Label::measure_vfunc(orientation, forSize, minimum, natural, minimumBaseline, naturalBaseline);

        // DropDown omits the width when requesting height; Label otherwise assumes an infinite-width minimum.
        if (orientation == Gtk::Orientation::VERTICAL && forSize < 0)
        {
          minimum = natural;
          minimumBaseline = naturalBaseline;
        }
      }
    };

    Glib::RefPtr<Gtk::SignalListItemFactory> exportModeFactory()
    {
      auto factoryPtr = Gtk::SignalListItemFactory::create();
      factoryPtr->signal_setup().connect(
        [](Glib::RefPtr<Gtk::ListItem> const& listItemPtr)
        {
          auto* const label = Gtk::make_managed<ExportModeLabel>();
          label->set_halign(Gtk::Align::START);
          label->set_xalign(0.0F);
          label->set_hexpand(true);
          label->set_wrap(true);
          label->set_wrap_mode(Pango::WrapMode::WORD_CHAR);
          // DropDown rows cannot grow vertically when narrowed; keep every mode at the same wrapped width.
          label->set_width_chars(kExportModeWidthChars);
          label->set_max_width_chars(kExportModeWidthChars);
          listItemPtr->set_child(*label);
        });
      factoryPtr->signal_bind().connect(
        [](Glib::RefPtr<Gtk::ListItem> const& listItemPtr)
        {
          auto const itemPtr = std::dynamic_pointer_cast<Gtk::StringObject>(listItemPtr->get_item());
          auto* const label = dynamic_cast<Gtk::Label*>(listItemPtr->get_child());

          if (itemPtr && label != nullptr)
          {
            label->set_text(itemPtr->get_string());
          }
        });
      return factoryPtr;
    }
  } // namespace

  namespace detail
  {
    bool isExpectedNativeChooserCancellation(Gtk::DialogError::Code const code) noexcept
    {
      return code == Gtk::DialogError::CANCELLED || code == Gtk::DialogError::DISMISSED;
    }

    rt::ExportMode exportModeForSelection(std::uint32_t const selectedIndex) noexcept
    {
      if (selectedIndex < uimodel::kLibraryExportOptions.size())
      {
        return uimodel::kLibraryExportOptions[selectedIndex].mode;
      }

      return rt::ExportMode::Metadata;
    }
  } // namespace detail

  ImportExportCoordinator::ImportExportCoordinator(Gtk::Window& parent,
                                                   async::Runtime& asyncRuntime,
                                                   rt::LibraryJobs& libraryJobs,
                                                   rt::NotificationService& notifications,
                                                   i18n::MessageCatalog textCatalog,
                                                   ImportExportCallbacks callbacks,
                                                   ThemeCoordinator& themeCoordinator)
    : _parent{parent}
    , _callbacks{std::move(callbacks)}
    , _themeCoordinator{themeCoordinator}
    , _textCatalog{textCatalog}
    , _workflow{asyncRuntime, libraryJobs, notifications, _callbacks, textCatalog}
    , _fileDialogCancellablePtr{Gio::Cancellable::create()}
    , _callbackScope{[cancellablePtr = _fileDialogCancellablePtr] { cancellablePtr->cancel(); }}
  {
    _callbacks.requestLibraryRestoreConfirmation =
      [this](rt::ImportReport const& report, std::function<void(bool)> completion)
    { presentLibraryRestoreConfirmation(report, std::move(completion)); };
  }

  void ImportExportCoordinator::openLibrary()
  {
    auto const dialogPtr = Gtk::FileDialog::create();
    dialogPtr->set_title(gtkText(_textCatalog, i18n::SharedMessageId::LibraryOpenMusicLibrary));

    dialogPtr->select_folder(
      _parent,
      _callbackScope.guard(
        [this, dialogPtr](Glib::RefPtr<Gio::AsyncResult>& resultPtr)
        {
          try
          {
            if (auto const folderPtr = dialogPtr->select_folder_finish(resultPtr); folderPtr)
            {
              auto const path = utility::pathFromNative(folderPtr->get_path());
              auto const libraryPaths = rt::LibraryPaths{path};

              openMusicLibrary(path, !libraryPaths.hasExistingDatabase());
            }
          }
          catch (Gtk::DialogError const& e)
          {
            if (!detail::isExpectedNativeChooserCancellation(e.code()))
            {
              APP_LOG_ERROR("Error selecting folder: {}", e.what());
              presentFileDialogError(
                gtkText(_textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectMusicFolder), e.what());
            }
          }
          catch (Glib::Error const& e)
          {
            APP_LOG_ERROR("Error selecting folder: {}", e.what());
            presentFileDialogError(
              gtkText(_textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectMusicFolder), e.what());
          }
        }),
      _fileDialogCancellablePtr);
  }

  void ImportExportCoordinator::scanLibrary()
  {
    scanLibrary(ScanRequestMode::Eager);
  }

  void ImportExportCoordinator::scanLibrary(ScanRequestMode mode)
  {
    _workflow.scan(mode);
  }

  void ImportExportCoordinator::openMusicLibrary(std::filesystem::path const& path, bool const scanAfterOpen) const
  {
    if (_callbacks.onOpenNewLibrary)
    {
      _callbacks.onOpenNewLibrary(path, scanAfterOpen);
    }
  }

  void ImportExportCoordinator::exportLibrary()
  {
    auto* const dialog = Gtk::make_managed<AppDialog>();
    dialog->set_title(gtkText(_textCatalog, i18n::SharedMessageId::LibrarySelectExportMode));
    dialog->configureForParent(_parent);

    auto* const box = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::VERTICAL, layout::kSpacingMedium);

    auto* const label =
      Gtk::make_managed<Gtk::Label>(gtkText(_textCatalog, i18n::SharedMessageId::LibraryChooseBackupContents));
    label->set_halign(Gtk::Align::START);
    box->append(*label);

    auto* modeCombo = Gtk::make_managed<Gtk::DropDown>();
    auto const modeStringsPtr = Gtk::StringList::create();

    for (auto const& option : uimodel::kLibraryExportOptions)
    {
      modeStringsPtr->append(gtkText(_textCatalog, option.messageId));
    }

    modeCombo->set_model(modeStringsPtr);
    modeCombo->set_factory(exportModeFactory());
    modeCombo->set_selected(static_cast<std::uint32_t>(uimodel::kLibraryExportDefaultIndex));
    modeCombo->set_hexpand(true);
    modeCombo->set_halign(Gtk::Align::FILL);
    setAccessibleLabel(*modeCombo, gtkText(_textCatalog, i18n::SharedMessageId::LibraryInclude));
    box->append(*modeCombo);

    dialog->setContentWidget(*box);
    dialog->addCancelAction(gtkText(_textCatalog, i18n::SharedMessageId::CommonCancel), Gtk::ResponseType::CANCEL);
    dialog->addPrimaryAction(gtkText(_textCatalog, i18n::SharedMessageId::LibraryNext), Gtk::ResponseType::OK);
    dialog->setDefaultResponse(Gtk::ResponseType::OK);
    dialog->setCloseResponse(Gtk::ResponseType::CANCEL);

    auto const tokenPtr = std::make_shared<ThemeRegistrationToken>(_themeCoordinator.registerToplevel(*dialog));

    dialog->signal_response().connect(
      _callbackScope.guard([this, modeCombo, dialog, tokenPtr](std::int32_t responseId)
                           { handleExportModeConfirmed(responseId, modeCombo, dialog); }));
    dialog->signal_hide().connect([tokenPtr] { (*tokenPtr).reset(); });
    dialog->present();
  }

  void ImportExportCoordinator::handleExportModeConfirmed(std::int32_t responseId,
                                                          Gtk::DropDown* modeCombo,
                                                          AppDialog* dialog)
  {
    if (responseId != Gtk::ResponseType::OK)
    {
      dialog->close();
      return;
    }

    auto const mode = detail::exportModeForSelection(modeCombo->get_selected());

    dialog->close();

    auto const fileDialogPtr = Gtk::FileDialog::create();
    fileDialogPtr->set_title(gtkText(_textCatalog, i18n::SharedMessageId::LibraryExportYaml));
    fileDialogPtr->set_initial_name("library_backup.yaml");

    auto const filterPtr = Gtk::FileFilter::create();
    filterPtr->set_name(gtkText(_textCatalog, i18n::SharedMessageId::LibraryYamlFiles));
    filterPtr->add_pattern("*.yaml");
    filterPtr->add_pattern("*.yml");
    auto const filtersPtr = Gio::ListStore<Gtk::FileFilter>::create();
    filtersPtr->append(filterPtr);
    fileDialogPtr->set_filters(filtersPtr);

    fileDialogPtr->save(_parent,
                        _callbackScope.guard([this, mode, fileDialogPtr](Glib::RefPtr<Gio::AsyncResult>& resultPtr)
                                             { handleExportFileSelected(resultPtr, mode, fileDialogPtr); }),
                        _fileDialogCancellablePtr);
  }

  void ImportExportCoordinator::handleExportFileSelected(Glib::RefPtr<Gio::AsyncResult>& resultPtr,
                                                         rt::ExportMode mode,
                                                         Glib::RefPtr<Gtk::FileDialog> const& fileDialogPtr)
  {
    try
    {
      if (auto const filePtr = fileDialogPtr->save_finish(resultPtr); filePtr)
      {
        exportLibraryTo(utility::pathFromNative(filePtr->get_path()), mode);
      }
    }
    catch (Gtk::DialogError const& e)
    {
      if (!detail::isExpectedNativeChooserCancellation(e.code()))
      {
        APP_LOG_ERROR("Error selecting export file: {}", e.what());
        presentFileDialogError(gtkText(_textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectExportFile), e.what());
      }
    }
    catch (Glib::Error const& e)
    {
      APP_LOG_ERROR("Error selecting export file: {}", e.what());
      presentFileDialogError(gtkText(_textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectExportFile), e.what());
    }
  }

  void ImportExportCoordinator::exportLibraryTo(std::filesystem::path path, rt::ExportMode mode)
  {
    _workflow.exportTo(std::move(path), mode);
  }

  void ImportExportCoordinator::importLibrary()
  {
    auto const fileDialogPtr = Gtk::FileDialog::create();
    fileDialogPtr->set_title(gtkText(_textCatalog, i18n::SharedMessageId::LibraryImportYaml));

    auto const filterPtr = Gtk::FileFilter::create();
    filterPtr->set_name(gtkText(_textCatalog, i18n::SharedMessageId::LibraryYamlFiles));
    filterPtr->add_pattern("*.yaml");
    filterPtr->add_pattern("*.yml");
    auto const filtersPtr = Gio::ListStore<Gtk::FileFilter>::create();
    filtersPtr->append(filterPtr);
    fileDialogPtr->set_filters(filtersPtr);

    fileDialogPtr->open(_parent,
                        _callbackScope.guard([this, fileDialogPtr](Glib::RefPtr<Gio::AsyncResult>& resultPtr)
                                             { handleLibraryImportSelected(resultPtr, fileDialogPtr); }),
                        _fileDialogCancellablePtr);
  }

  void ImportExportCoordinator::importLibraryFrom(std::filesystem::path path)
  {
    _workflow.importFrom(std::move(path));
  }

  void ImportExportCoordinator::presentLibraryRestoreConfirmation(rt::ImportReport const& report,
                                                                  std::function<void(bool)> completion)
  {
    auto const presentation = uimodel::libraryRestorePresentation(_textCatalog, report);

    auto* const dialog =
      AppDialog::presentMessage(_parent,
                                presentation.title,
                                presentation.message,
                                {
                                  AppDialogAction{
                                    .label = gtkText(_textCatalog, i18n::SharedMessageId::CommonCancel),
                                    .responseId = Gtk::ResponseType::CANCEL,
                                    .role = AppDialogActionRole::Cancel,
                                  },
                                  AppDialogAction{
                                    .label = presentation.action,
                                    .responseId = Gtk::ResponseType::OK,
                                    .role = AppDialogActionRole::Primary,
                                  },
                                },
                                Gtk::ResponseType::CANCEL,
                                _callbackScope.guard([completion = std::move(completion)](std::int32_t const responseId)
                                                     { completion(responseId == Gtk::ResponseType::OK); }));
    auto const tokenPtr = std::make_shared<ThemeRegistrationToken>(_themeCoordinator.registerToplevel(*dialog));
    dialog->signal_hide().connect([tokenPtr] { (*tokenPtr).reset(); });
  }

  void ImportExportCoordinator::handleLibraryImportSelected(Glib::RefPtr<Gio::AsyncResult>& resultPtr,
                                                            Glib::RefPtr<Gtk::FileDialog> const& dialogPtr)
  {
    try
    {
      if (auto const filePtr = dialogPtr->open_finish(resultPtr); filePtr)
      {
        importLibraryFrom(utility::pathFromNative(filePtr->get_path()));
      }
    }
    catch (Gtk::DialogError const& e)
    {
      if (!detail::isExpectedNativeChooserCancellation(e.code()))
      {
        APP_LOG_ERROR("Error selecting import file: {}", e.what());
        presentFileDialogError(gtkText(_textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectBackup), e.what());
      }
    }
    catch (Glib::Error const& e)
    {
      APP_LOG_ERROR("Error selecting import file: {}", e.what());
      presentFileDialogError(gtkText(_textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectBackup), e.what());
    }
  }

  void ImportExportCoordinator::presentFileDialogError(std::string_view operation, std::string_view message)
  {
    auto* const dialog =
      AppDialog::presentMessage(_parent,
                                gtkText(_textCatalog, i18n::SharedMessageId::LibraryFileSelectionFailed),
                                fileSelectionError(_textCatalog, operation, message),
                                {
                                  AppDialogAction{
                                    .label = gtkText(_textCatalog, i18n::SharedMessageId::CommonClose),
                                    .responseId = Gtk::ResponseType::CLOSE,
                                    .role = AppDialogActionRole::Cancel,
                                  },
                                },
                                Gtk::ResponseType::CLOSE);
    auto const tokenPtr = std::make_shared<ThemeRegistrationToken>(_themeCoordinator.registerToplevel(*dialog));
    dialog->signal_hide().connect([tokenPtr] { (*tokenPtr).reset(); });
  }
} // namespace ao::gtk::portal
