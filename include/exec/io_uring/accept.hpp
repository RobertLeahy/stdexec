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
#include "../lifetime.hpp"
#include "../sync_object.hpp"
#include "can_populate_sqe.hpp"
#include "context.hpp"
#include "syscall_or_throw.hpp"

#include <cstdint>
#include <cstring>

#include <sys/socket.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // Accepts a connection on the listening socket fd, and sends the connected socket's file
  // descriptor and the peer's address.
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto accept(FD& fd, int const flags = 0) noexcept
  {
    return ::exec::lifetime(
      [&fd, flags](::sockaddr_storage& addr, ::socklen_t& addr_len) noexcept
      {
        return syscall_or_throw(fd.context(),
                                "IORING_OP_ACCEPT",
                                [&fd, flags, &addr, &addr_len](::io_uring_sqe& sqe) noexcept
                                {
                                  std::memset(&sqe, 0, sizeof(sqe));
                                  sqe.opcode = IORING_OP_ACCEPT;
                                  fd.populate_sqe(sqe);
                                  sqe.addr         = reinterpret_cast<std::uintptr_t>(&addr);
                                  sqe.addr2        = reinterpret_cast<std::uintptr_t>(&addr_len);
                                  sqe.accept_flags = static_cast<std::uint32_t>(flags);
                                })
             | ::STDEXEC::let_value(
                 [&addr](context::completion_queue_entry_type const & cqe) noexcept
                 { return ::STDEXEC::just(cqe.res, addr); });
      },
      ::exec::make_sync_object<::sockaddr_storage>(),
      ::exec::make_sync_object<::socklen_t>(::socklen_t{sizeof(::sockaddr_storage)}));
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
