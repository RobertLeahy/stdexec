#include <exec/io_uring/accept_object.hpp>
#include <exec/io_uring/socket_object.hpp>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <exec/exit_scope_sender.hpp>
#include <exec/io_uring/bind.hpp>
#include <exec/io_uring/close.hpp>
#include <exec/io_uring/connect.hpp>
#include <exec/io_uring/context.hpp>
#include <exec/io_uring/file_descriptor.hpp>
#include <exec/io_uring/listen.hpp>
#include <exec/io_uring/read.hpp>
#include <exec/io_uring/shutdown.hpp>
#include <exec/io_uring/socket.hpp>
#include <exec/io_uring/write.hpp>
#include <exec/lifetime.hpp>
#include <exec/object.hpp>
#include <exec/sync_object.hpp>
#include <functional>
#include <span>
#include <stdexec/execution.hpp>
#include <string_view>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <catch2/catch_all.hpp>

namespace
{
  namespace io_uring = ::exec::io_uring;

  static_assert(
    ::exec::exit_scope_sender<decltype(std::declval<io_uring::file_descriptor&>().close())>);
  static_assert(::exec::object<io_uring::accept_object>);
  static_assert(::exec::object<io_uring::socket_object>);

  TEST_CASE("io_uring sockets can be connected to one another", "[io_uring][io_uring_socket]")
  {
    std::string_view const sv("Hello world!");
    std::vector<std::byte> buffer(sv.size());
    bool                   accepted_from_loopback = false;
    ::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
      [&](io_uring::context& ctx)
      {
        io_uring::socket_object const object(ctx, AF_INET, SOCK_STREAM, IPPROTO_TCP);
        return ::exec::lifetime(
          [&](io_uring::file_descriptor& server,
              io_uring::file_descriptor& client,
              ::sockaddr_in&             addr) noexcept
          {
            addr.sin_family      = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            return io_uring::bind(server, addr)
                 | ::STDEXEC::let_value([&]() noexcept
                                        { return io_uring::listen(server, SOMAXCONN); })
                 | ::STDEXEC::then(
                     [&]
                     {
                       ::socklen_t len = sizeof(addr);
                       if (::getsockname(server.native_handle(),
                                         reinterpret_cast<::sockaddr*>(&addr),
                                         &len)
                           == -1)
                       {
                         throw std::system_error(errno, std::system_category(), "getsockname");
                       }
                     })
                 | ::STDEXEC::let_value(
                     [&]() noexcept
                     {
                       return ::STDEXEC::when_all(
                         io_uring::connect(client, addr)
                           | ::STDEXEC::let_value(
                             [&]() noexcept
                             {
                               return io_uring::write(client,
                                                      std::as_bytes(
                                                        std::span(sv.data(), sv.size())));
                             }),
                         ::exec::lifetime(
                           [&](io_uring::accept_object::type& accepted) noexcept
                           {
                             auto const & peer = reinterpret_cast<::sockaddr_in const &>(
                               accepted.remote_address());
                             accepted_from_loopback = peer.sin_family == AF_INET
                                                   && peer.sin_addr.s_addr
                                                        == htonl(INADDR_LOOPBACK);
                             return io_uring::read(accepted, std::span(buffer))
                                  | ::STDEXEC::let_value(
                                      [&]() noexcept
                                      { return io_uring::shutdown(accepted, SHUT_RDWR); });
                           },
                           io_uring::accept_object(server)));
                     });
          },
          //  Constructs two sockets
          object,
          object,
          ::exec::make_sync_object<::sockaddr_in>());
      },
      32,
      ::io_uring_params{}));
    CHECK(accepted_from_loopback);
    auto const ptr = reinterpret_cast<char const *>(buffer.data());
    CHECK(std::equal(sv.begin(), sv.end(), ptr, ptr + buffer.size()));
  }

  TEST_CASE("io_uring sockets fail to construct when the arguments thereto make no sense",
            "[io_uring][io_uring_socket]")
  {
    bool ran = false;
    CHECK_THROWS_AS(::STDEXEC::sync_wait(::exec::io_uring::run_blocking(
                      [&](io_uring::context& ctx)
                      {
                        return ::exec::lifetime(
                          [&](io_uring::file_descriptor&) noexcept
                          {
                            ran = true;
                            return ::STDEXEC::just();
                          },
                          io_uring::socket_object(ctx, -1, -1, -1));
                      },
                      32,
                      ::io_uring_params{})),
                    std::system_error);
    CHECK(!ran);
  }

  TEST_CASE("io_uring::socket sends a file descriptor that io_uring::close closes",
            "[io_uring][io_uring_socket]")
  {
    auto [fd] =
      ::STDEXEC::sync_wait(
        ::exec::io_uring::run_blocking(
          [&](io_uring::context& ctx)
          {
            return io_uring::socket(ctx, AF_INET, SOCK_STREAM, IPPROTO_TCP)
                 | ::STDEXEC::let_value(
                     [&ctx](int& fd) noexcept
                     {
                       CHECK(fd >= 0);
                       return ::exec::lifetime(
                         [&fd](io_uring::file_descriptor& descriptor) noexcept
                         {
                           return io_uring::close(descriptor)
                                | ::STDEXEC::then([&fd]() noexcept { return fd; });
                         },
                         ::exec::make_sync_object<io_uring::file_descriptor>(std::ref(ctx), fd));
                     });
          },
          32,
          ::io_uring_params{}))
        .value();
    // It was closed: nothing has it.
    CHECK(::fcntl(fd, F_GETFD) == -1);
  }
}  // namespace
