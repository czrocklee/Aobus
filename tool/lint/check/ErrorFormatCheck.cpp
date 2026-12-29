// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "check/ErrorFormatCheck.h"

#include "check/AstHelpers.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/ASTTypeTraits.h>
#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/Expr.h>
#include <clang/AST/Type.h>
#include <clang/ASTMatchers/ASTMatchFinder.h>
#include <clang/ASTMatchers/ASTMatchers.h>
#include <clang/Basic/LLVM.h>
#include <clang/Basic/OperatorKinds.h>
#include <llvm/ADT/StringRef.h>

using namespace clang::ast_matchers;

namespace clang::tidy::modernize
{
  namespace
  {
    bool isStdType(QualType candidateType, StringRef name)
    {
      auto const* record = candidateType.getNonReferenceType()->getAsCXXRecordDecl();
      return record != nullptr && record->isInStdNamespace() && record->getName() == name;
    }

    Expr const* plainMessage(CallExpr const& call, FunctionDecl const& function)
    {
      if (function.getTemplatedKind() != FunctionDecl::TK_NonTemplate)
      {
        return nullptr;
      }

      for (auto const* param : function.parameters())
      {
        if (isStdType(param->getType(), "basic_string") || isStdType(param->getType(), "basic_string_view"))
        {
          return call.getArg(param->getFunctionScopeIndex())->IgnoreUnlessSpelledInSource()->IgnoreParens();
        }
      }

      return nullptr;
    }

    bool isComposedMessage(CallExpr const& expression, bool capturesLocation, ASTContext const& context)
    {
      auto const* callee = expression.getDirectCallee();
      auto const* reference = dyn_cast<DeclRefExpr>(expression.getCallee()->IgnoreParenImpCasts());

      if (callee == nullptr || !callee->isInStdNamespace() || reference == nullptr ||
          reference->hasExplicitTemplateArgs())
      {
        return false;
      }

      if (callee->getOverloadedOperator() == OO_Plus)
      {
        return isStdType(expression.getType(), "basic_string");
      }

      if (callee->getIdentifier() == nullptr || callee->getName() != "format" || expression.getNumArgs() <= 1 ||
          isStdType(callee->getParamDecl(0)->getType(), "locale"))
      {
        return false;
      }

      // Only the implicit-location overload must construct ErrorFormat in a constant expression.
      auto const* format = expression.getArg(0);
      return !capturesLocation || (!format->isValueDependent() && format->isCXX11ConstantExpr(context));
    }
  } // namespace

  void ErrorFormatCheck::registerMatchers(MatchFinder* finder)
  {
    auto const factories = functionDecl(hasAnyName("::ao::makeError", "::ao::makeFailure"));
    auto const implicitOnly = functionDecl(hasAnyName("::ao::library::detail::throwLibraryError",
                                                      "::ao::cli::throwCommandError",
                                                      "::ao::query::detail::throwQueryError"))
                                .bind("implicitLocationOnly");
    auto const target = functionDecl(anyOf(factories, hasName("::ao::audio::detail::throwDecoderError"), implicitOnly));
    finder->addMatcher(
      traverse(TK_IgnoreUnlessSpelledInSource, callExpr(callee(target), unless(hasAncestor(factories))).bind("call")),
      this);
  }

  void ErrorFormatCheck::check(MatchFinder::MatchResult const& result)
  {
    auto const* call = result.Nodes.getNodeAs<CallExpr>("call");
    auto const* function = call->getDirectCallee();

    if (function == nullptr || call->getNumArgs() == 0 || aobus::isInMacro(call->getSourceRange()))
    {
      return;
    }

    bool const capturesLocation = call->getArg(call->getNumArgs() - 1)->isDefaultArgument();

    if (!capturesLocation && result.Nodes.getNodeAs<FunctionDecl>("implicitLocationOnly") != nullptr)
    {
      return;
    }

    auto const* message = dyn_cast_or_null<CallExpr>(plainMessage(*call, *function));

    if (message != nullptr && !aobus::isInMacro(message->getSourceRange()) &&
        isComposedMessage(*message, capturesLocation, *result.Context))
    {
      diag(message->getBeginLoc(),
           "use the checked overload of %0 to pass format arguments instead of composing the message first")
        << function;
    }
  }
} // namespace clang::tidy::modernize
