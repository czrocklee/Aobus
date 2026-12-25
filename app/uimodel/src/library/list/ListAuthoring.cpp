// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/library/list/ListAuthoring.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Task.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/WritableTagList.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/uimodel/library/LibraryEditing.h>

#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  namespace
  {
    Result<rt::DeleteListSubtreeReply> asSingleListSubtree(ListId const listId, Result<rt::DeleteListReply> replyRes)
    {
      if (!replyRes)
      {
        return std::unexpected{std::move(replyRes).error()};
      }

      auto subtree = rt::DeleteListSubtreeReply{.rootListId = listId};
      subtree.deletedLists.push_back(std::move(*replyRes));
      return subtree;
    }
  } // namespace

  ListDeletionLabels::ListDeletionLabels() noexcept
    : title{i18n::SharedMessageId::ListDeleteTitle}, action{i18n::SharedMessageId::ListDeleteAction}
  {
  }

  ListDeletionLabels listDeletionLabels(bool const includeDescendants) noexcept
  {
    auto labels = ListDeletionLabels{};

    if (includeDescendants)
    {
      labels.title = i18n::SharedMessageId::ListDeleteSubtreeTitle;
      labels.action = i18n::SharedMessageId::ListDeleteAllAction;
    }

    return labels;
  }

  std::string formatListDeletionQuestion(i18n::MessageCatalog const& catalog, rt::DeleteListReply const& root)
  {
    return i18n::requiredFormat(catalog, i18n::SharedMessageId::ListDeleteQuestion, {{"name", root.name}});
  }

  std::string formatListSubtreeDeletionQuestion(i18n::MessageCatalog const& catalog,
                                                std::size_t const count,
                                                std::string_view const entries)
  {
    return i18n::requiredFormat(
      catalog, i18n::SharedMessageId::ListDeleteSubtreeQuestion, {{"count", count}, {"entries", entries}});
  }

  ListDeletionCleanupText describeListDeletionCleanup(i18n::MessageCatalog const& catalog,
                                                      rt::DeleteListReply::TagImpact const& impact,
                                                      std::string_view const references)
  {
    auto const tag = rt::serializeTagExpression(impact.tag);
    auto text = ListDeletionCleanupText{};
    text.question = i18n::requiredFormat(
      catalog, i18n::SharedMessageId::ListRemoveTag, {{"tag", tag}, {"count", impact.taggedTrackCount}});

    if (!impact.otherListReferences.empty())
    {
      text.referencesWarning = i18n::requiredFormat(
        catalog, i18n::SharedMessageId::ListTagReferences, {{"tag", tag}, {"references", references}});
    }

    return text;
  }

  ListDeletionDescription describeListDeletion(i18n::MessageCatalog const& catalog,
                                               rt::DeleteListSubtreeReply const& preview,
                                               bool const includeDescendants)
  {
    AO_INVARIANT(!preview.deletedLists.empty() && preview.deletedLists.front().listId == preview.rootListId,
                 "A successful List deletion preview must start with its root List");
    auto const& root = preview.deletedLists.front();
    auto description = ListDeletionDescription{.labels = listDeletionLabels(includeDescendants)};

    if (includeDescendants)
    {
      auto entries = std::string{};

      for (auto const& list : preview.deletedLists)
      {
        entries.append(std::format("• {} ({})\n", list.name, list.listId.raw()));
      }

      description.question = formatListSubtreeDeletionQuestion(catalog, preview.deletedLists.size(), entries);
    }
    else
    {
      description.question = formatListDeletionQuestion(catalog, root);
    }

    if (auto const& optImpact = root.optTagImpact; optImpact)
    {
      auto references = std::string{};

      for (auto const& reference : optImpact->otherListReferences)
      {
        if (!references.empty())
        {
          references.append(", ");
        }

        references.append(reference.name);
      }

      description.optCleanup = describeListDeletionCleanup(catalog, *optImpact, references);
    }

    return description;
  }

  // Only this List workflow can unwrap the grant; its async API stays out of the shared grant header.
  struct ListAuthoringAccess final
  {
    static rt::LibraryCommands& commands(LibraryEditing editing) noexcept { return editing._commands.get(); }
  };

  async::Task<Result<ListId>> saveListAsync(LibraryEditing const editing, rt::ListDraft draft)
  {
    auto& commands = ListAuthoringAccess::commands(editing);

    if (draft.listId == kInvalidListId)
    {
      co_return co_await commands.createListAsync(std::move(draft));
    }

    auto const listId = draft.listId;

    if (auto res = co_await commands.updateListAsync(std::move(draft)); !res)
    {
      co_return std::unexpected{std::move(res).error()};
    }

    co_return listId;
  }

  async::Task<Result<rt::DeleteListSubtreeReply>> previewListDeletionAsync(LibraryEditing const editing,
                                                                           ListId const listId,
                                                                           bool const includeDescendants)
  {
    auto& commands = ListAuthoringAccess::commands(editing);

    if (includeDescendants)
    {
      co_return co_await commands.previewDeleteListAndDescendantsAsync(listId);
    }

    co_return asSingleListSubtree(listId, co_await commands.previewDeleteListAsync(listId));
  }

  async::Task<Result<rt::DeleteListSubtreeReply>> deleteListAsync(LibraryEditing const editing,
                                                                  ListId const listId,
                                                                  bool const includeDescendants,
                                                                  rt::DeleteListOptions const options)
  {
    auto& commands = ListAuthoringAccess::commands(editing);

    if (includeDescendants)
    {
      co_return co_await commands.deleteListAndDescendantsAsync(listId, options);
    }

    co_return asSingleListSubtree(listId, co_await commands.deleteListAsync(listId, options));
  }
} // namespace ao::uimodel
