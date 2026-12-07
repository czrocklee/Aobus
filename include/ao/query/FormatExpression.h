// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/library/TrackView.h>
#include <ao/query/Expression.h>
#include <ao/query/FormatPlan.h>

#include <memory>
#include <string>

namespace ao::library
{
  class DictionaryReadContext;
}

namespace ao::query
{
  /**
   * Resolves one immutable format plan against an optional dictionary context.
   *
   * The binding borrows the plan and, when supplied, the dictionary context; each
   * borrowed object must outlive the binding. Reuse one binding for a batch.
   */
  class FormatBinding final
  {
  public:
    /// @pre @p plan outlives the binding and is context-free (`requiresDictionary == false`).
    explicit FormatBinding(FormatPlan const& plan);

    /// @pre @p plan and @p dictionary both outlive the binding.
    FormatBinding(FormatPlan const& plan, library::DictionaryReadContext const& dictionary);
    /// The binding keeps the context's address, so a temporary context would dangle.
    FormatBinding(FormatPlan const& plan, library::DictionaryReadContext const&& dictionary) = delete;
    ~FormatBinding();

    FormatBinding(FormatBinding const&) = delete;
    FormatBinding& operator=(FormatBinding const&) = delete;
    FormatBinding(FormatBinding&&) noexcept;
    FormatBinding& operator=(FormatBinding&&) noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> _implPtr;

    friend class FormatEvaluator;
  };

  class FormatEvaluator final
  {
  public:
    /**
     * Evaluate into caller-owned storage.
     *
     * Clears @p output before evaluation. Retained string capacity may be reused
     * by later calls.
     *
     * @pre @p track provides every storage tier required by the bound plan's access profile.
     */
    void evaluate(FormatBinding const& binding, library::TrackView const& track, std::string& output) const;
  };

  /**
   * Compile a format expression AST into a FormatPlan (non-throwing entry point).
   *
   * @param expr The expression AST to compile.
   * @return The compiled FormatPlan, or an Error{Code::FormatRejected, ...} if @p expr is not a
   *         valid format expression. Never throws on invalid input.
   */
  Result<FormatPlan> compileFormat(Expression const& expr);
} // namespace ao::query
