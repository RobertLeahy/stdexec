/*
 * SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 *                         Copyright (c) 2025 Robert Leahy. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * Licensed under the Apache License, Version 2.0 with LLVM Exceptions (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * https://llvm.org/LICENSE.txt
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once

#include "../../stdexec/execution.hpp"
#include "can_populate_sqe.hpp"
#include "context.hpp"
#include "syscall_or_throw.hpp"

#include <cstdint>
#include <cstring>

#include <fcntl.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  namespace detail
  {
    template <typename Populate>
    ::STDEXEC::sender auto unlinkat(context&            ctx,
                                    Populate            populate,
                                    char const * const  path,
                                    std::uint32_t const flags) noexcept
    {
      return syscall_or_throw(ctx,
                              "IORING_OP_UNLINKAT",
                              [populate, path, flags](::io_uring_sqe& sqe) noexcept
                              {
                                std::memset(&sqe, 0, sizeof(sqe));
                                sqe.opcode = IORING_OP_UNLINKAT;
                                populate(sqe);
                                sqe.addr         = reinterpret_cast<std::uintptr_t>(path);
                                sqe.unlink_flags = flags;
                              })
           | ::STDEXEC::then([](context::completion_queue_entry_type const &) noexcept {});
    }
  }  // namespace detail

  // Removes path (relative to dirfd, or to fd, or to the working directory), which is a
  // directory if flags has AT_REMOVEDIR
  inline ::STDEXEC::sender auto unlink(context&            ctx,
                                       int const           dirfd,
                                       char const * const  path,
                                       std::uint32_t const flags = 0) noexcept
  {
    return detail::unlinkat(
      ctx,
      [dirfd](::io_uring_sqe& sqe) noexcept { sqe.fd = dirfd; },
      path,
      flags);
  }

  template <can_populate_sqe FD>
  ::STDEXEC::sender auto
  unlink(FD& fd, char const * const path, std::uint32_t const flags = 0) noexcept
  {
    return detail::unlinkat(
      fd.context(),
      [&fd](::io_uring_sqe& sqe) noexcept { fd.populate_sqe(sqe); },
      path,
      flags);
  }

  inline ::STDEXEC::sender auto
  unlink(context& ctx, char const * const path, std::uint32_t const flags = 0) noexcept
  {
    return ::exec::io_uring::unlink(ctx, AT_FDCWD, path, flags);
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
