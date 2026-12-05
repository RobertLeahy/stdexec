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

#include <concepts>
#include <system_error>
#include <type_traits>
#include <utility>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // ctx.syscall(prepare), which completes with the CQE, unless the syscall failed: then it
  // completes with a std::system_error for its errno, whose message names the operation
  // (what).
  template <std::invocable<::io_uring_sqe&> Prepare>
  ::STDEXEC::sender auto syscall_or_throw(context& ctx, char const * const what, Prepare prepare)
    noexcept(std::is_nothrow_move_constructible_v<Prepare>)
  {
    return ctx.syscall(std::move(prepare))
         | ::STDEXEC::then(
             [what](context::completion_queue_entry_type const & cqe)
               -> context::completion_queue_entry_type
             {
               if (cqe.res < 0)
               {
                 throw std::system_error(std::error_code(-cqe.res, std::system_category()), what);
               }
               return cqe;
             });
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
