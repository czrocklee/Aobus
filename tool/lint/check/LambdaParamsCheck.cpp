// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "check/LambdaParamsCheck.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/ExprCXX.h>
#include <clang/ASTMatchers/ASTMatchFinder.h>
#include <clang/ASTMatchers/ASTMatchers.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/TokenKinds.h>
#include <clang/Lex/Lexer.h>
#include <clang/Lex/Token.h>

using namespace clang::ast_matchers;

namespace clang::tidy::readability
{
  void LambdaParamsCheck::registerMatchers(MatchFinder* finder)
  {
    finder->addMatcher(lambdaExpr(unless(isInTemplateInstantiation())).bind("lambda"), this);
  }

  void LambdaParamsCheck::check(MatchFinder::MatchResult const& result)
  {
    auto const* lambda = result.Nodes.getNodeAs<LambdaExpr>("lambda");

    if (lambda == nullptr)
    {
      return;
    }

    auto const& sm = *result.SourceManager;

    if (sm.isInSystemHeader(lambda->getBeginLoc()) || lambda->getBeginLoc().isMacroID())
    {
      return;
    }

    if (lambda->hasExplicitParameters() && lambda->getCallOperator()->getNumParams() == 0)
    {
      // C++26 allows omitting the empty list even with mutable, noexcept, etc.

      SourceLocation const introducerEnd = lambda->getIntroducerRange().getEnd();
      SourceLocation const bodyStart = lambda->getBody()->getBeginLoc();

      if (introducerEnd.isInvalid() || bodyStart.isInvalid())
      {
        return;
      }

      auto searchLoc = introducerEnd.getLocWithOffset(1);

      auto tok = Token{};
      bool foundLParen = false;
      auto lParenLoc = SourceLocation{};
      auto rParenLoc = SourceLocation{};

      while (searchLoc < bodyStart)
      {
        if (Lexer::getRawToken(searchLoc, tok, sm, result.Context->getLangOpts(), true))
        {
          break;
        }

        if (tok.is(tok::l_paren))
        {
          foundLParen = true;
          lParenLoc = tok.getLocation();
        }
        else if (tok.is(tok::r_paren))
        {
          if (foundLParen)
          {
            rParenLoc = tok.getLocation();
            break;
          }
        }

        searchLoc = tok.getEndLoc();
      }

      if (foundLParen && rParenLoc.isValid())
      {
        diag(lParenLoc, "omit empty parameter list '()' in lambda");
      }
    }
  }
} // namespace clang::tidy::readability
