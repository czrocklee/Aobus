// SPDX-License-Identifier: MIT

#include <string_view>

namespace include_convention_fixture
{
  using Handler = void (*)(std::string_view);

  void handleGenerated(std::string_view /*value*/)
  {
  }

// NEGATIVE
#include "media/file/detail/VorbisCommentDispatch.h"
}

int main()
{
  return 0;
}
