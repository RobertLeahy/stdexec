#include <exec/io_uring/tmpfile_object.hpp>

#include <exec/io_uring/context.hpp>
#include <exec/io_uring/unlink.hpp>
#include <exec/lifetime.hpp>
#include <exec/object.hpp>
#include <filesystem>
#include <stdexcept>
#include <stdexec/execution.hpp>
#include <string>

#include <catch2/catch_all.hpp>

namespace
{
  namespace io_uring = ::exec::io_uring;

  static_assert(::exec::object<io_uring::tmpfile_object>);

  TEST_CASE("io_uring::tmpfile_object makes files with unique paths", "[io_uring][tmpfile]")
  {
    std::string first_path;
    std::string second_path;
    bool        both_regular = false;
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        return ::exec::lifetime(
          [&](io_uring::tmpfile_object::type& first,
              io_uring::tmpfile_object::type& second) noexcept
          {
            first_path   = first.path();
            second_path  = second.path();
            both_regular = std::filesystem::is_regular_file(first.path())
                        && std::filesystem::is_regular_file(second.path());
            return ::STDEXEC::when_all(io_uring::unlink(ctx, first.path().c_str()),
                                       io_uring::unlink(ctx, second.path().c_str()));
          },
          io_uring::tmpfile_object(ctx, "/tmp/stdexec-XXXXXX"),
          io_uring::tmpfile_object(ctx, "/tmp/stdexec-XXXXXX"));
      },
      32,
      ::io_uring_params{}));
    CHECK(first_path != second_path);
    CHECK(first_path.starts_with("/tmp/stdexec-"));
    CHECK(first_path.size() == std::string("/tmp/stdexec-XXXXXX").size());
    CHECK(first_path.find('X', 13) == std::string::npos);
    CHECK(both_regular);
    CHECK(!std::filesystem::exists(first_path));
    CHECK(!std::filesystem::exists(second_path));
  }

  TEST_CASE("io_uring::tmpfile_object rejects a template without an X suffix",
            "[io_uring][tmpfile]")
  {
    CHECK_THROWS_AS(::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
                      [&](io_uring::context& ctx)
                      {
                        return ::exec::lifetime([](io_uring::tmpfile_object::type&) noexcept
                                                { return ::STDEXEC::just(); },
                                                io_uring::tmpfile_object(ctx, "/tmp/stdexec-"));
                      },
                      32,
                      ::io_uring_params{})),
                    std::invalid_argument);
  }
}  // namespace
