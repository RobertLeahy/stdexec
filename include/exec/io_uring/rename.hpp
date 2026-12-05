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
#include "context.hpp"
#include "has_file_descriptor.hpp"
#include "syscall_or_throw.hpp"

#include <cstdint>
#include <cstring>

#include <fcntl.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // Renames old_path to new_path (each relative to a directory)
  inline ::STDEXEC::sender auto rename(context&            ctx,
                                       int const           old_dirfd,
                                       char const * const  old_path,
                                       int const           new_dirfd,
                                       char const * const  new_path,
                                       std::uint32_t const flags = 0) noexcept
  {
    return syscall_or_throw(ctx,
                            "IORING_OP_RENAMEAT",
                            [old_dirfd, old_path, new_dirfd, new_path, flags](
                              ::io_uring_sqe& sqe) noexcept
                            {
                              std::memset(&sqe, 0, sizeof(sqe));
                              sqe.opcode       = IORING_OP_RENAMEAT;
                              sqe.fd           = old_dirfd;
                              sqe.addr         = reinterpret_cast<std::uintptr_t>(old_path);
                              sqe.len          = static_cast<std::uint32_t>(new_dirfd);
                              sqe.off          = reinterpret_cast<std::uintptr_t>(new_path);
                              sqe.rename_flags = flags;
                            })
         | ::STDEXEC::then([](context::completion_queue_entry_type const &) noexcept {});
  }

  template <has_file_descriptor OldFD, has_file_descriptor NewFD>
  ::STDEXEC::sender auto rename(OldFD&              old_fd,
                                char const * const  old_path,
                                NewFD&              new_fd,
                                char const * const  new_path,
                                std::uint32_t const flags = 0) noexcept
  {
    return ::exec::io_uring::rename(old_fd.context(),
                                    old_fd.native_handle(),
                                    old_path,
                                    new_fd.native_handle(),
                                    new_path,
                                    flags);
  }

  inline ::STDEXEC::sender auto rename(context&            ctx,
                                       char const * const  old_path,
                                       char const * const  new_path,
                                       std::uint32_t const flags = 0) noexcept
  {
    return ::exec::io_uring::rename(ctx, AT_FDCWD, old_path, AT_FDCWD, new_path, flags);
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
