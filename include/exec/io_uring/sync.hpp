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

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  namespace detail
  {
    template <can_populate_sqe FD>
    ::STDEXEC::sender auto fsync(FD&                 fd,
                                 std::uint64_t const offset,
                                 std::uint32_t const length,
                                 std::uint32_t const flags) noexcept
    {
      return syscall_or_throw(fd.context(),
                              "IORING_OP_FSYNC",
                              [&fd, offset, length, flags](::io_uring_sqe& sqe) noexcept
                              {
                                std::memset(&sqe, 0, sizeof(sqe));
                                sqe.opcode = IORING_OP_FSYNC;
                                fd.populate_sqe(sqe);
                                sqe.off         = offset;
                                sqe.len         = length;
                                sqe.fsync_flags = flags;
                              })
           | ::STDEXEC::then([](context::completion_queue_entry_type const &) noexcept {});
    }
  }  // namespace detail

  // Flushes fd's data and metadata (fsync)
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto sync(FD& fd) noexcept
  {
    return detail::fsync(fd, 0, 0, 0);
  }

  template <can_populate_sqe FD>
  ::STDEXEC::sender auto
  sync(FD& fd, std::uint64_t const offset, std::uint32_t const length) noexcept
  {
    return detail::fsync(fd, offset, length, 0);
  }

  // Flushes fd's data, and only the metadata needed to read it (fdatasync)
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto datasync(FD& fd) noexcept
  {
    return detail::fsync(fd, 0, 0, IORING_FSYNC_DATASYNC);
  }

  template <can_populate_sqe FD>
  ::STDEXEC::sender auto
  datasync(FD& fd, std::uint64_t const offset, std::uint32_t const length) noexcept
  {
    return detail::fsync(fd, offset, length, IORING_FSYNC_DATASYNC);
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
