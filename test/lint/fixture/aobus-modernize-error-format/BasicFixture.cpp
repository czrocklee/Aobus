// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/Error.h>

#include <format>
#include <locale>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>

namespace ao
{
  using Location = std::source_location;

  namespace audio::detail
  {
    void throwDecoderError(Error::Code, std::string, Location = Location::current());
  }
  namespace library::detail
  {
    void throwLibraryError(Error::Code, std::string, Location = Location::current());
  }
  namespace cli
  {
    void throwCommandError(Error::Code, std::string_view, Location = Location::current());
  }
  namespace query::detail
  {
    void throwQueryError(std::string_view, Location = Location::current());

    template<typename... Args>
      requires(sizeof...(Args) > 0)
    void throwQueryError(ErrorFormat<Args...>, Args&&...);
  }
  namespace media::detail
  {
    void throwMediaError(std::string, Location = Location::current());
  }
} // namespace ao

namespace external
{
  ao::Error makeError(ao::Error::Code, std::string, std::source_location = std::source_location::current());
  std::string format(char const*, int);
}

struct AsChar
{
  operator char() const;
};

#define REPORT_ERROR(code, n) ao::makeError(code, std::format("bad {}", n))

void factories(ao::Error const& error, ao::Error::Code code, std::string text, int n, std::source_location loc)
{
  using ao::makeFailure;
  using std::format;
  ao::makeError(code, format("bad {}", n));      // POSITIVE | format arguments
  ao::makeError(code, "bad " + text, loc);       // POSITIVE | format arguments
  makeFailure(code, text + " failed");           // POSITIVE | format arguments
  makeFailure(code, format("bad {}", n), loc);   // POSITIVE | format arguments
  makeFailure(error, code, format("bad {}", n)); // POSITIVE | format arguments

  ao::makeError(code, std::format<double>("{:.2f}", 7));                                                  // NEGATIVE
  makeFailure(code, std::operator+ <char, std::char_traits<char>, std::allocator<char>>(text, AsChar{})); // NEGATIVE

  ao::makeError(code, text);                                    // NEGATIVE
  ao::makeError(code, "literal {}");                            // NEGATIVE
  makeFailure(code, format("{{escaped}}"));                     // NEGATIVE
  makeFailure(code, format(std::locale::classic(), "{:L}", n)); // NEGATIVE
  makeFailure(code, "{}", n + 1);                               // NEGATIVE
  ao::makeError(code, loc, "{}", n + 1);                        // NEGATIVE
  makeFailure(error, code, "{}", text + " failed");             // NEGATIVE
  makeFailure(error, "{}", text + " failed");                   // NEGATIVE
  makeFailure(error, "{}", format("{}", n));                    // NEGATIVE
  external::makeError(code, format("{}", n));                   // NEGATIVE
  ao::makeError(code, external::format("{}", n));               // NEGATIVE
  REPORT_ERROR(code, n);                                        // NEGATIVE
}

void forwardFormat(std::format_string<int> fmt, ao::ErrorFormat<int> withLocation, ao::Error const& error)
{
  using ao::query::detail::throwQueryError;
  constexpr auto checked = std::format_string<int>{"bad {}"};
  throwQueryError(std::format(fmt, 1));                                  // NEGATIVE
  throwQueryError(withLocation, 1);                                      // NEGATIVE
  ao::makeFailure(error.code, std::format(fmt, 1));                      // NEGATIVE
  throwQueryError(std::format(checked, 1));                              // POSITIVE | checked overload
  ao::makeFailure(error.code, std::format(fmt, 1), error.location);      // POSITIVE | checked overload
  ao::makeFailure(error, ao::Error::Code::IoError, std::format(fmt, 1)); // POSITIVE | checked overload
}

void throwHelpers(ao::Error::Code code, std::string text, std::source_location loc)
{
  using ao::query::detail::throwQueryError;
  ao::audio::detail::throwDecoderError(code, std::format("bad {}", text), loc); // POSITIVE | format arguments
  ao::library::detail::throwLibraryError(code, "bad " + text);                  // POSITIVE | format arguments
  ao::cli::throwCommandError(code, std::format("bad {}", text));                // POSITIVE | format arguments
  throwQueryError("bad " + text);                                               // POSITIVE | format arguments

  ao::library::detail::throwLibraryError(code, "bad " + text, loc);   // NEGATIVE
  ao::cli::throwCommandError(code, std::format("bad {}", text), loc); // NEGATIVE
  throwQueryError("bad " + text, loc);                                // NEGATIVE
  ao::media::detail::throwMediaError(std::format("bad {}", text));    // NEGATIVE
}
