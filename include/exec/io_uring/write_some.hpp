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

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // One write of fd, at offset, which sends how many bytes it transferred (which
  // can be fewer than buffer has).
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto
  write_some(FD& fd, std::span<std::byte const> const buffer, std::uint64_t const offset) noexcept
  {
    return syscall_or_throw(fd.context(),
                            "IORING_OP_WRITE",
                            [&fd, buffer, offset](::io_uring_sqe& sqe) noexcept
                            {
                              std::memset(&sqe, 0, sizeof(sqe));
                              sqe.opcode = IORING_OP_WRITE;
                              fd.populate_sqe(sqe);
                              sqe.addr = reinterpret_cast<std::uintptr_t>(buffer.data());
                              sqe.len  = static_cast<std::uint32_t>(buffer.size());
                              sqe.off  = offset;
                            })
         | ::STDEXEC::then([](context::completion_queue_entry_type const & cqe) noexcept
                           { return std::size_t(cqe.res); });
  }

  // The same, at the file's current offset (which it advances)
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto write_some(FD& fd, std::span<std::byte const> const buffer) noexcept
  {
    constexpr auto current_offset = std::numeric_limits<decltype(::io_uring_sqe::off)>::max();
    return ::exec::io_uring::write_some(fd, buffer, current_offset);
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
