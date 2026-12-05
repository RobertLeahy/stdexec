/*
 * Copyright (c) 2023 Maikel Nadolski
 * Copyright (c) 2023 NVIDIA Corporation
 *
 * Licensed under the Apache License Version 2.0 with LLVM Exceptions
 * (the "License"); you may not use this file except in compliance with
 * the License. You may obtain a copy of the License at
 *
 *   https://llvm.org/LICENSE.txt
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "exec/io_uring/context.hpp"

#include "exec/when_any.hpp"

#include "stdexec/execution.hpp"

#include <linux/time_types.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>

auto main() -> int
{
  // A timeout that is cancelled long before it expires: a NOP completes first, and when_any
  // then requests stop of the timeout, which submits an IORING_OP_ASYNC_CANCEL for it. (The
  // kernel reads the timespec when the timeout is submitted.)
  ::__kernel_timespec const ten_seconds{.tv_sec = 10, .tv_nsec = 0};

  auto [res] = stdexec::sync_wait(
                 exec::io_uring::run_blocking(
                   [&](exec::io_uring::context& ctx)
                   {
                     auto timeout = ctx.syscall(
                                      [&](::io_uring_sqe& sqe) noexcept
                                      {
                                        std::memset(&sqe, 0, sizeof(sqe));
                                        sqe.opcode = IORING_OP_TIMEOUT;
                                        sqe.addr   = reinterpret_cast<std::uint64_t>(&ten_seconds);
                                        sqe.len    = 1;
                                      })
                                  | stdexec::then([](auto const & cqe) noexcept { return cqe.res; })
                                  | stdexec::upon_stopped(
                                      []() noexcept
                                      {
                                        std::cout << "The timeout was cancelled.\n";
                                        return -ECANCELED;
                                      });
                     auto nop = ctx.syscall(
                                  [](::io_uring_sqe& sqe) noexcept
                                  {
                                    std::memset(&sqe, 0, sizeof(sqe));
                                    sqe.opcode = IORING_OP_NOP;
                                  })
                              | stdexec::then([](auto const & cqe) noexcept { return cqe.res; });
                     return stdexec::starts_on(ctx.get_scheduler(),
                                               exec::when_any(std::move(timeout), std::move(nop)));
                   },
                   32,
                   ::io_uring_params{}))
                 .value();
  std::cout << "The NOP completed with " << res << ".\n";
}
