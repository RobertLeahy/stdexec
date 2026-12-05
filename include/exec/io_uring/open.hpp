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
#include <linux/openat2.h>
#include <sys/stat.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  namespace detail
  {
    // openat2, relative to the directory that populate puts in the SQE. (The kernel reads how
    // when the SQE is submitted, so it is kept until then.)
    template <typename Populate>
    ::STDEXEC::sender auto
    openat2(context& ctx, Populate populate, char const * const path, ::open_how const how) noexcept
    {
      return ::exec::lifetime(
        [&ctx, populate, path](::open_how& stored_how) noexcept
        {
          return syscall_or_throw(ctx,
                                  "IORING_OP_OPENAT2",
                                  [populate, path, &stored_how](::io_uring_sqe& sqe) noexcept
                                  {
                                    std::memset(&sqe, 0, sizeof(sqe));
                                    sqe.opcode = IORING_OP_OPENAT2;
                                    populate(sqe);
                                    sqe.addr = reinterpret_cast<std::uintptr_t>(path);
                                    sqe.len  = static_cast<std::uint32_t>(sizeof(stored_how));
                                    sqe.off  = reinterpret_cast<std::uintptr_t>(&stored_how);
                                  })
               | ::STDEXEC::then([](context::completion_queue_entry_type const & cqe) noexcept
                                 { return cqe.res; });
        },
        ::exec::make_sync_object<::open_how>(how));
    }

    constexpr ::open_how make_open_how(int const flags, ::mode_t const mode) noexcept
    {
      return ::open_how{.flags   = static_cast<std::uint64_t>(flags),
                        .mode    = static_cast<std::uint64_t>(mode),
                        .resolve = 0};
    }
  }  // namespace detail

  // Opens path (relative to dirfd, or to fd, or to the working directory), and sends the
  // file descriptor.
  inline ::STDEXEC::sender auto
  open(context& ctx, int const dirfd, char const * const path, ::open_how const how) noexcept
  {
    return detail::openat2(
      ctx,
      [dirfd](::io_uring_sqe& sqe) noexcept { sqe.fd = dirfd; },
      path,
      how);
  }

  inline ::STDEXEC::sender auto open(context&           ctx,
                                     int const          dirfd,
                                     char const * const path,
                                     int const          flags,
                                     ::mode_t const     mode = 0) noexcept
  {
    return ::exec::io_uring::open(ctx, dirfd, path, detail::make_open_how(flags, mode));
  }

  inline ::STDEXEC::sender auto
  open(context& ctx, char const * const path, int const flags, ::mode_t const mode = 0) noexcept
  {
    return ::exec::io_uring::open(ctx, AT_FDCWD, path, flags, mode);
  }

  inline ::STDEXEC::sender auto
  open(context& ctx, char const * const path, ::open_how const how) noexcept
  {
    return ::exec::io_uring::open(ctx, AT_FDCWD, path, how);
  }

  template <can_populate_sqe FD>
  ::STDEXEC::sender auto open(FD& fd, char const * const path, ::open_how const how) noexcept
  {
    return detail::openat2(
      fd.context(),
      [&fd](::io_uring_sqe& sqe) noexcept { fd.populate_sqe(sqe); },
      path,
      how);
  }

  template <can_populate_sqe FD>
  ::STDEXEC::sender auto
  open(FD& fd, char const * const path, int const flags, ::mode_t const mode = 0) noexcept
  {
    return ::exec::io_uring::open(fd, path, detail::make_open_how(flags, mode));
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
