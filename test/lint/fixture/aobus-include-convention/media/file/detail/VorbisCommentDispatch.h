// SPDX-License-Identifier: MIT

struct VorbisCommentDispatchEntry
{
  char const* name;
  Handler handler;
};

inline constexpr VorbisCommentDispatchEntry kGeneratedDispatchEntries[] = {
  {.name = "TITLE", .handler = &handleGenerated},
};
