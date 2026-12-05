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
#include <memory>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // Shuts down the socket fd (how is SHUT_RD, SHUT_WR, or SHUT_RDWR).
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto shutdown(FD& fd, int const how) noexcept
  {
    return syscall_or_throw(fd.context(),
                            "IORING_OP_SHUTDOWN",
                            [&fd, how](::io_uring_sqe& sqe) noexcept
                            {
                              std::memset(&sqe, 0, sizeof(sqe));
                              sqe.opcode = IORING_OP_SHUTDOWN;
                              fd.populate_sqe(sqe);
                              sqe.len = static_cast<std::uint32_t>(how);
                            })
         | ::STDEXEC::then([](context::completion_queue_entry_type const &) noexcept {});
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
