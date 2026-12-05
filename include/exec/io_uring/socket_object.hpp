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
#include "context.hpp"
#include "file_descriptor.hpp"
#include "socket.hpp"

#include <new>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // An async object: a file_descriptor of a socket that it creates, and closes on exit.
  struct socket_object
  {
    using type = file_descriptor;

    constexpr explicit socket_object(context&  ctx,
                                     int const domain,
                                     int const type,
                                     int const protocol) noexcept
      : ctx_(ctx)
      , domain_(domain)
      , type_(type)
      , protocol_(protocol)
    {}

    ::exec::enter_scope_sender auto operator()(type* storage) const noexcept
    {
      return ::exec::io_uring::socket(ctx_, domain_, type_, protocol_)
           | ::STDEXEC::then(
               [&ctx = ctx_, storage](int const fd) noexcept
               {
                 auto* const ptr = ::new (static_cast<void*>(storage)) type(ctx, fd);
                 return ptr->close();
               });
    }

   private:
    context& ctx_;
    int      domain_;
    int      type_;
    int      protocol_;
  };
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
