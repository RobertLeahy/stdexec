#include <exec/io_uring/process_object.hpp>

#include <cstddef>
#include <exec/io_uring/context.hpp>
#include <exec/io_uring/read.hpp>
#include <exec/io_uring/write.hpp>
#include <exec/lifetime.hpp>
#include <exec/object.hpp>
#include <span>
#include <stdexec/execution.hpp>
#include <string>

#include <signal.h>
#include <unistd.h>

#include <catch2/catch_all.hpp>

namespace
{
  namespace io_uring = ::exec::io_uring;

  static_assert(::exec::object<io_uring::process_object>);

  TEST_CASE("io_uring::process_object wires stdin, stdout, and stderr",
            "[io_uring][process_object]")
  {
    char                          arg0[] = "sh";
    char                          arg1[] = "-c";
    char                          arg2[] = "cat; printf err >&2";
    char* const                   argv[] = {arg0, arg1, arg2, nullptr};
    std::string const             in     = "hello process";
    std::string                   out(in.size(), '\0');
    std::string                   err(3, '\0');
    io_uring::process_exit_status status{};
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        return ::exec::lifetime(
          [&](io_uring::process_object::type& proc) noexcept
          {
            return io_uring::write(proc.stdin_write(), std::as_bytes(std::span(in)))
                 | ::STDEXEC::then(
                     [&]
                     {
                       // EOF for cat
                       REQUIRE(::close(proc.stdin_write().release()) == 0);
                     })
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     {
                       return ::STDEXEC::when_all(
                         io_uring::read(proc.stdout_read(), std::as_writable_bytes(std::span(out))),
                         io_uring::read(proc.stderr_read(),
                                        std::as_writable_bytes(std::span(err))));
                     })
                 | ::STDEXEC::let_value([&]() noexcept { return proc.wait(); })
                 | ::STDEXEC::then([&](io_uring::process_exit_status const & s) noexcept
                                   { status = s; });
          },
          io_uring::process_object(ctx, "/bin/sh", argv));
      },
      32,
      ::io_uring_params{}));
    CHECK(status.exited());
    CHECK(status.exit_code() == 0);
    CHECK(out == in);
    CHECK(err == "err");
  }

  TEST_CASE("io_uring::process can be signaled", "[io_uring][process_object]")
  {
    char                          arg0[] = "sleep";
    char                          arg1[] = "60";
    char* const                   argv[] = {arg0, arg1, nullptr};
    io_uring::process_exit_status status{};
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        return ::exec::lifetime(
          [&](io_uring::process_object::type& proc) noexcept
          {
            return proc.signal(SIGKILL)
                 | ::STDEXEC::let_value([&]() noexcept { return proc.wait(); })
                 | ::STDEXEC::then([&](io_uring::process_exit_status const & s) noexcept
                                   { status = s; });
          },
          io_uring::process_object(ctx, "/bin/sleep", argv));
      },
      32,
      ::io_uring_params{}));
    CHECK(status.signaled());
    CHECK(status.term_signal() == SIGKILL);
  }
}  // namespace
