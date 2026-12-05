#include <exec/io_uring/link.hpp>
#include <exec/io_uring/mkdir.hpp>
#include <exec/io_uring/open.hpp>
#include <exec/io_uring/open_object.hpp>
#include <exec/io_uring/random_object.hpp>
#include <exec/io_uring/read.hpp>
#include <exec/io_uring/read_some.hpp>
#include <exec/io_uring/rename.hpp>
#include <exec/io_uring/stat.hpp>
#include <exec/io_uring/sync.hpp>
#include <exec/io_uring/truncate.hpp>
#include <exec/io_uring/unlink.hpp>
#include <exec/io_uring/write.hpp>

#include <cstddef>
#include <exception>
#include <exec/io_uring/context.hpp>
#include <exec/lifetime.hpp>
#include <exec/linux/safe_file_descriptor.hpp>
#include <exec/object.hpp>
#include <span>
#include <stdexec/execution.hpp>
#include <string>
#include <string_view>
#include <system_error>

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_all.hpp>

namespace
{
  namespace io_uring = ::exec::io_uring;

  static_assert(::exec::object<io_uring::open_object>);
  static_assert(::exec::object<io_uring::random_object>);

  std::string mktemp()
  {
    std::string                        path("/tmp/stdexec-XXXXXX");
    ::exec::safe_file_descriptor const fd(::mkstemp(path.data()));
    REQUIRE(fd);
    return path;
  }

  TEST_CASE("io_uring filesystem operations work", "[io_uring][io_uring_filesystem]")
  {
    std::string_view const sv("foobarbaz");
    auto const             bytes      = std::as_bytes(std::span(sv.data(), sv.size()));
    auto const             path       = mktemp();
    auto const             other_path = mktemp();
    std::string            str(sv.size(), '\0');
    std::string            tail(3, '\0');
    struct ::statx         before{};
    struct ::statx         other{};
    struct ::statx         after{};
    bool                   gone = false;
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        return ::exec::lifetime(
          [&](io_uring::file_descriptor& fd) noexcept
          {
            return ::STDEXEC::when_all(io_uring::stat(fd), io_uring::stat(ctx, other_path.c_str()))
                 | ::STDEXEC::then(
                     [&](struct ::statx const & a, struct ::statx const & b) noexcept
                     {
                       before = a;
                       other  = b;
                     })
                 | ::STDEXEC::let_value([&]() noexcept { return io_uring::write(fd, bytes); })
                 | ::STDEXEC::let_value([&]() noexcept
                                        { return io_uring::write(fd, bytes.first(3), 3); })
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     { return io_uring::read(fd, std::as_writable_bytes(std::span(str)), 0); })
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     { return io_uring::read(fd, std::as_writable_bytes(std::span(tail)), 6); })
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     { return io_uring::rename(ctx, path.c_str(), other_path.c_str()); })
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     {
                       return io_uring::stat(ctx, path.c_str())
                            | ::STDEXEC::then([](auto&&...) noexcept {})
                            | ::STDEXEC::upon_error(
                                [&](std::exception_ptr const & ex) noexcept
                                {
                                  try
                                  {
                                    std::rethrow_exception(ex);
                                  }
                                  catch (std::system_error const & e)
                                  {
                                    gone = e.code() == std::errc::no_such_file_or_directory;
                                  }
                                  catch (...)
                                  {}
                                });
                     })
                 | ::STDEXEC::let_value([&]() noexcept { return io_uring::datasync(fd); })
                 | ::STDEXEC::let_value([&]() noexcept { return io_uring::sync(fd); })
                 | ::STDEXEC::let_value([&]() noexcept
                                        { return io_uring::stat(ctx, other_path.c_str()); })
                 | ::STDEXEC::then([&](struct ::statx const & c) noexcept { after = c; });
          },
          io_uring::open_object(ctx, path.c_str(), O_RDWR));
      },
      32,
      ::io_uring_params{}));
    CHECK(before.stx_size == 0);
    CHECK(before.stx_ino != other.stx_ino);
    CHECK(str == "foofoobaz");
    CHECK(tail == "baz");
    CHECK(gone);
    CHECK(before.stx_ino == after.stx_ino);
    CHECK(after.stx_size == sv.size());
    CHECK(::unlink(other_path.c_str()) == 0);
  }

  TEST_CASE("io_uring::truncate, link, mkdir, and unlink work", "[io_uring][io_uring_filesystem]")
  {
    auto const        path = mktemp();
    std::string const link_path(path + ".link");
    std::string const dir_path(path + ".dir");
    struct ::statx    linked{};
    struct ::statx    dir{};
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        return ::exec::lifetime(
          [&](io_uring::file_descriptor& fd) noexcept
          {
            return io_uring::truncate(fd, 42)
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     { return io_uring::link(ctx, path.c_str(), link_path.c_str()); })
                 | ::STDEXEC::let_value([&]() noexcept
                                        { return io_uring::stat(ctx, link_path.c_str()); })
                 | ::STDEXEC::then([&](struct ::statx const & s) noexcept { linked = s; })
                 | ::STDEXEC::let_value([&]() noexcept
                                        { return io_uring::mkdir(ctx, dir_path.c_str(), 0700); })
                 | ::STDEXEC::let_value([&]() noexcept
                                        { return io_uring::stat(ctx, dir_path.c_str()); })
                 | ::STDEXEC::then([&](struct ::statx const & s) noexcept { dir = s; })
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     {
                       return ::STDEXEC::when_all(io_uring::unlink(ctx, link_path.c_str()),
                                                  io_uring::unlink(ctx, path.c_str()),
                                                  io_uring::unlink(ctx,
                                                                   dir_path.c_str(),
                                                                   AT_REMOVEDIR));
                     });
          },
          io_uring::open_object(ctx, path.c_str(), O_RDWR));
      },
      32,
      ::io_uring_params{}));
    CHECK(linked.stx_size == 42);
    CHECK(linked.stx_nlink == 2);
    CHECK(S_ISDIR(dir.stx_mode));
    CHECK((dir.stx_mode & 0777) == 0700);
    CHECK(::access(path.c_str(), F_OK) == -1);
    CHECK(::access(link_path.c_str(), F_OK) == -1);
    CHECK(::access(dir_path.c_str(), F_OK) == -1);
  }

  TEST_CASE("io_uring::open fails with a std::system_error that names the operation",
            "[io_uring][io_uring_filesystem]")
  {
    try
    {
      ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
        [&](io_uring::context& ctx)
        { return io_uring::open(ctx, "/nonexistent/stdexec", O_RDONLY); },
        32,
        ::io_uring_params{}));
      FAIL("Expected a std::system_error");
    }
    catch (std::system_error const & e)
    {
      CHECK(e.code() == std::errc::no_such_file_or_directory);
      CHECK(std::string_view(e.what()).starts_with("IORING_OP_OPENAT2"));
    }
  }

  TEST_CASE("io_uring::open_object does not close a file descriptor that was released",
            "[io_uring][io_uring_filesystem]")
  {
    auto const path     = mktemp();
    int        released = -1;
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        return ::exec::lifetime(
          [&](io_uring::file_descriptor& fd) noexcept
          {
            released = fd.release();
            return ::STDEXEC::just();
          },
          io_uring::open_object(ctx, path.c_str(), O_RDONLY));
      },
      32,
      ::io_uring_params{}));
    REQUIRE(released >= 0);
    // It is still open: exiting the object did not close it.
    CHECK(::fcntl(released, F_GETFD) != -1);
    CHECK(::close(released) == 0);
    CHECK(::unlink(path.c_str()) == 0);
  }

  TEST_CASE("io_uring::random_object reads random bytes", "[io_uring][io_uring_filesystem]")
  {
    std::byte   buffer[64]{};
    std::size_t read = 0;
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        return ::exec::lifetime(
          [&](io_uring::file_descriptor& random) noexcept
          {
            return io_uring::read_some(random, std::span(buffer))
                 | ::STDEXEC::then([&](std::size_t const bytes) noexcept { read = bytes; });
          },
          io_uring::random_object(ctx));
      },
      32,
      ::io_uring_params{}));
    CHECK(read == sizeof(buffer));
  }
}  // namespace
