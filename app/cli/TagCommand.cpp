// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "CliRuntime.h"
#include "CommandError.h"
#include "CommandRegistrations.h"
#include "DryRunFlag.h"
#include "Output.h"
#include "TrackSelection.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/CoreRuntime.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/field/TagText.h>
#include <ao/yaml/Reflect.h>

#include <CLI/App.hpp>

#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <ostream>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::cli
{
  struct TagSelectionDto final
  {
    std::optional<TrackId> optTrackId{};
    std::optional<std::vector<TrackId>> optTrackIds{};
    std::vector<std::string> tags{};
  };

  struct TagFrequencyDto final
  {
    std::string name{};
    std::uint64_t count = 0;
  };

  struct TagFrequencyListDto final
  {
    std::vector<TagFrequencyDto> tags{};
  };

  struct TagMutationReportDto final
  {
    std::string action{};
    std::string tag{};
    bool dryRun = false;
    std::uint64_t updated = 0;
    std::vector<TrackId> trackIds{};
    std::vector<rt::TrackTagsChange> changes{};
  };
} // namespace ao::cli

template<>
struct ao::yaml::ReflectNameOverrides<ao::cli::TagSelectionDto>
{
  static constexpr std::string_view keyFor(std::string_view memberName) noexcept
  {
    if (memberName == "optTrackId")
    {
      return "trackId";
    }

    if (memberName == "optTrackIds")
    {
      return "trackIds";
    }

    return memberName;
  }
};

namespace ao::cli
{
  namespace
  {
    std::vector<TrackId> resolveTargets(CliRuntime& cli,
                                        std::vector<std::uint32_t> const& rawIds,
                                        std::optional<std::string> const& optFilter)
    {
      if (!rawIds.empty() && optFilter)
      {
        throwCommandError(Error::Code::InvalidInput, "tag command accepts either explicit ids or --filter, not both");
      }

      if (!rawIds.empty())
      {
        auto const reader = cli.library().snapshot();
        return requireTrackIds(reader, rawIds);
      }

      if (!optFilter)
      {
        throwCommandError(Error::Code::InvalidInput, "tag command requires track ids or --filter");
      }

      if (optFilter->empty())
      {
        throwCommandError(Error::Code::InvalidInput, "tag command requires a non-empty --filter expression");
      }

      return queryMatchingTrackIds(cli.musicLibrary(), *optFilter);
    }

    void printTags(std::span<TrackId const> trackIds,
                   std::vector<std::string> const& tagNames,
                   OutputFormat format,
                   std::ostream& os)
    {
      if (format != OutputFormat::Plain)
      {
        bool const singleTrack = trackIds.size() == 1;

        emitDocument(os,
                     format,
                     TagSelectionDto{.optTrackId = singleTrack ? std::optional{trackIds[0]} : std::nullopt,
                                     .optTrackIds = singleTrack ? std::nullopt
                                                                : std::optional{std::vector<TrackId>{
                                                                    trackIds.begin(), trackIds.end()}},
                                     .tags = tagNames});
        return;
      }

      if (tagNames.empty())
      {
        std::println(os, "no tags");
        return;
      }

      std::print(os, "tags: ");

      for (auto const& name : tagNames)
      {
        std::print(os, "{} ", uimodel::formatTagName(name));
      }

      std::println(os);
    }

    void printSelectedTags(CliRuntime& cli,
                           std::vector<std::uint32_t> const& rawIds,
                           std::optional<std::string> const& optFilter)
    {
      auto const trackIds = resolveTargets(cli, rawIds, optFilter);
      auto const reader = cli.library().snapshot();
      auto const tags = reader.selectionTags(trackIds);
      printTags(trackIds, tags, cli.options().format, cli.io().out);
    }

    void formatMutation(std::string_view action,
                        std::string const& tagName,
                        rt::EditTrackTagsReply const& reply,
                        bool dryRun,
                        OutputFormat format,
                        std::ostream& os)
    {
      if (format != OutputFormat::Plain)
      {
        auto trackIds = std::vector<TrackId>{};
        trackIds.reserve(reply.changes.size());

        for (auto const& change : reply.changes)
        {
          trackIds.push_back(change.trackId);
        }

        emitDocument(os,
                     format,
                     TagMutationReportDto{.action = std::string{action},
                                          .tag = tagName,
                                          .dryRun = dryRun,
                                          .updated = static_cast<std::uint64_t>(reply.changes.size()),
                                          .trackIds = std::move(trackIds),
                                          .changes = reply.changes});
        return;
      }

      std::println(os,
                   "{} tag: {} {} {} track(s){}",
                   action == "add" ? "added" : "removed",
                   uimodel::formatTagName(tagName),
                   action == "add" ? "to" : "from",
                   reply.changes.size(),
                   dryRun ? " (dry-run)" : "");
    }

    void editTags(CliRuntime& cli,
                  bool add,
                  std::string const& tagName,
                  std::vector<std::uint32_t> const& rawIds,
                  std::optional<std::string> const& optFilter,
                  bool dryRun)
    {
      auto const trackIds = resolveTargets(cli, rawIds, optFilter);

      // A filter that matches nothing is a successful no-op, not an authoring
      // error: the runtime refuses to bind an empty target set, so report zero
      // counts without submitting a mutation.
      if (trackIds.empty())
      {
        formatMutation(
          add ? "add" : "remove", tagName, rt::EditTrackTagsReply{}, dryRun, cli.options().format, cli.io().out);
        return;
      }

      auto const tags = std::vector{tagName};

      if (dryRun)
      {
        auto const replyRes = cli.runTask(add ? cli.core().libraryCommands().previewEditTagsAsync(trackIds, tags, {})
                                              : cli.core().libraryCommands().previewEditTagsAsync(trackIds, {}, tags));

        if (!replyRes)
        {
          throwCommandError(replyRes.error());
        }

        formatMutation(add ? "add" : "remove", tagName, *replyRes, true, cli.options().format, cli.io().out);
        return;
      }

      auto const bindingRes = cli.library().bindTrackTargets(trackIds);

      if (!bindingRes)
      {
        throwCommandError(bindingRes.error());
      }

      auto const replyRes = cli.runTask(add ? cli.core().libraryCommands().editTagsAsync(*bindingRes, tags, {})
                                            : cli.core().libraryCommands().editTagsAsync(*bindingRes, {}, tags));

      if (!replyRes)
      {
        throwCommandError(replyRes.error());
      }

      switch (replyRes->status)
      {
        case rt::AuthoringStatus::Applied:
        case rt::AuthoringStatus::NoOp: break;
        case rt::AuthoringStatus::Stale:
          throwCommandError(Error::Code::Conflict, "library changed while preparing the tag edit");
        case rt::AuthoringStatus::Busy:
        case rt::AuthoringStatus::Unavailable:
          throwCommandError(Error::Code::Conflict, "library authoring is unavailable");
      }

      formatMutation(add ? "add" : "remove", tagName, replyRes->reply, false, cli.options().format, cli.io().out);
    }

    void listTags(CliRuntime& cli)
    {
      auto const tags = cli.library().snapshot().allTagsByFrequency();

      if (cli.options().format != OutputFormat::Plain)
      {
        auto report = TagFrequencyListDto{};
        report.tags.reserve(tags.size());

        for (auto const& [name, count] : tags)
        {
          report.tags.push_back(TagFrequencyDto{.name = name, .count = static_cast<std::uint64_t>(count)});
        }

        emitDocument(cli.io().out, cli.options().format, report);
        return;
      }

      for (auto const& [name, count] : tags)
      {
        std::println(cli.io().out, "{}  {}", uimodel::formatTagName(name), count);
      }
    }
  } // namespace

  void configureTagCommand(CLI::App& app, CliRuntime& cli)
  {
    auto* tag = app.add_subcommand("tag", "Tag management commands");
    tag->require_subcommand(1);

    tag->add_subcommand("list", "List tags by frequency")->callback([&cli] { listTags(cli); });

    auto* add = tag->add_subcommand("add", "Add a tag to tracks");
    auto const* addTagName = add->add_option("tag", "tag name")->required();
    auto const addIdsPtr = std::make_shared<std::vector<std::uint32_t>>();
    add->add_option("id", *addIdsPtr, "track id");
    auto const* addFilter = add->add_option("-f,--filter", "track filter expression");
    auto const* addDryRun = addDryRunFlag(*add);
    add->callback(
      [&cli, addTagName, addIdsPtr, addFilter, addDryRun]
      {
        auto const tagName = addTagName->as<std::string>();
        auto const optFilter = addFilter->count() > 0 ? std::optional{addFilter->as<std::string>()} : std::nullopt;
        editTags(cli, true, tagName, *addIdsPtr, optFilter, isDryRun(addDryRun));
      });

    auto* remove = tag->add_subcommand("remove", "Remove a tag from tracks");
    auto const* remTagName = remove->add_option("tag", "tag name")->required();
    auto const remIdsPtr = std::make_shared<std::vector<std::uint32_t>>();
    remove->add_option("id", *remIdsPtr, "track id");
    auto const* remFilter = remove->add_option("-f,--filter", "track filter expression");
    auto const* remDryRun = addDryRunFlag(*remove);
    remove->callback(
      [&cli, remTagName, remIdsPtr, remFilter, remDryRun]
      {
        auto const tagName = remTagName->as<std::string>();
        auto const optFilter = remFilter->count() > 0 ? std::optional{remFilter->as<std::string>()} : std::nullopt;
        editTags(cli, false, tagName, *remIdsPtr, optFilter, isDryRun(remDryRun));
      });

    auto* show = tag->add_subcommand("show", "Show tags shared by selected tracks");
    auto const showIdsPtr = std::make_shared<std::vector<std::uint32_t>>();
    show->add_option("id", *showIdsPtr, "track id");
    auto const* showFilter = show->add_option("-f,--filter", "track filter expression");
    show->callback(
      [&cli, showIdsPtr, showFilter]
      {
        auto const optFilter = showFilter->count() > 0 ? std::optional{showFilter->as<std::string>()} : std::nullopt;
        printSelectedTags(cli, *showIdsPtr, optFilter);
      });
  }
} // namespace ao::cli
