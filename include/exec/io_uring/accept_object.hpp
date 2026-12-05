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
#include "../enter_scope_sender.hpp"
#include "accept.hpp"
#include "context.hpp"
#include "file_descriptor.hpp"

#include <new>

#include <sys/socket.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // An async object: a connection that it accepts on a listening socket (a file_descriptor,
  // with the peer's address), which it closes on exit.
  struct accept_object
  {
    struct type : file_descriptor
    {
      constexpr explicit type(io_uring::context&       ctx,
                              int const                fd,
                              ::sockaddr_storage const addr) noexcept
        : file_descriptor(ctx, fd)
        , addr_(addr)
      {}

      type(type const &)            = delete;
      type& operator=(type const &) = delete;

      constexpr ::sockaddr_storage const & remote_address() const noexcept
      {
        return addr_;
      }

     private:
      ::sockaddr_storage addr_;
    };

    constexpr explicit accept_object(file_descriptor& fd, int const flags = 0) noexcept
      : fd_(fd)
      , flags_(flags)
    {}

    ::exec::enter_scope_sender auto operator()(type* storage) const noexcept
    {
      return ::exec::io_uring::accept(fd_, flags_)
           | ::STDEXEC::then(
               [&ctx = fd_.context(), storage](int const                  fd,
                                               ::sockaddr_storage const & addr) noexcept
               {
                 auto* const ptr = ::new (static_cast<void*>(storage)) type(ctx, fd, addr);
                 return ptr->close();
               });
    }

   private:
    file_descriptor& fd_;
    int              flags_;
  };
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
