// SPDX-License-Identifier: MIT

#include <clang-tidy/tool/ClangTidyMain.h>

int main(int argc, char const** argv)
{
  return clang::tidy::clangTidyMain(argc, argv);
}
