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

#include "../lifetime.hpp"
#include "../sync_object.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  namespace detail
  {
    // statx, relative to the directory that populate puts in the SQE, which sends the struct
    // statx
    template <typename Populate>
    ::STDEXEC::sender auto statx(context&            ctx,
                                 Populate            populate,
                                 char const * const  path,
                                 std::uint32_t const mask,
                                 std::uint32_t const flags) noexcept
    {
      return ::exec::lifetime(
        [&ctx, populate, path, mask, flags](struct ::statx& out) noexcept
        {
          return syscall_or_throw(ctx,
                                  "IORING_OP_STATX",
                                  [populate, path, flags, mask, &out](::io_uring_sqe& sqe) noexcept
                                  {
                                    std::memset(&sqe, 0, sizeof(sqe));
                                    sqe.opcode = IORING_OP_STATX;
                                    populate(sqe);
                                    sqe.addr        = reinterpret_cast<std::uintptr_t>(path);
                                    sqe.statx_flags = flags;
                                    sqe.len         = mask;
                                    sqe.addr2       = reinterpret_cast<std::uintptr_t>(&out);
                                  })
               | ::STDEXEC::then([&out](context::completion_queue_entry_type const &) noexcept
                                 { return out; });
        },
        ::exec::make_sync_object<struct ::statx>());
    }
  }  // namespace detail

  // Stats path, relative to fd
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto stat(FD&                 fd,
                              char const * const  path,
                              std::uint32_t const mask  = STATX_BASIC_STATS,
                              std::uint32_t const flags = 0) noexcept
  {
    return detail::statx(
      fd.context(),
      [&fd](::io_uring_sqe& sqe) noexcept { fd.populate_sqe(sqe); },
      path,
      mask,
      flags);
  }

  // Stats fd itself
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto
  stat(FD& fd, std::uint32_t const mask = STATX_BASIC_STATS, std::uint32_t const flags = 0) noexcept
  {
    return detail::statx(
      fd.context(),
      [&fd](::io_uring_sqe& sqe) noexcept { fd.populate_sqe(sqe); },
      "",
      mask,
      flags | AT_EMPTY_PATH);
  }

  // Stats path, relative to dirfd
  inline ::STDEXEC::sender auto stat(context&            ctx,
                                     int const           dirfd,
                                     char const * const  path,
                                     std::uint32_t const mask  = STATX_BASIC_STATS,
                                     std::uint32_t const flags = 0) noexcept
  {
    return detail::statx(
      ctx,
      [dirfd](::io_uring_sqe& sqe) noexcept { sqe.fd = dirfd; },
      path,
      mask,
      flags);
  }

  // Stats the file descriptor fd itself
  inline ::STDEXEC::sender auto stat(context&            ctx,
                                     int const           fd,
                                     std::uint32_t const mask  = STATX_BASIC_STATS,
                                     std::uint32_t const flags = 0) noexcept
  {
    return detail::statx(
      ctx,
      [fd](::io_uring_sqe& sqe) noexcept { sqe.fd = fd; },
      "",
      mask,
      flags | AT_EMPTY_PATH);
  }

  // Stats path, relative to the working directory
  inline ::STDEXEC::sender auto stat(context&            ctx,
                                     char const * const  path,
                                     std::uint32_t const mask  = STATX_BASIC_STATS,
                                     std::uint32_t const flags = 0) noexcept
  {
    return ::exec::io_uring::stat(ctx, AT_FDCWD, path, mask, flags);
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
