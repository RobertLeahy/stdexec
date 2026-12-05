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
#include "../variant_sender.hpp"
#include "close.hpp"
#include "context.hpp"

#include <type_traits>
#include <utility>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // A file descriptor of a context, which closes it asynchronously.
  struct file_descriptor
  {
    using native_handle_type = int;

    constexpr explicit file_descriptor(io_uring::context& ctx, int const fd) noexcept
      : ctx_(ctx)
      , fd_(fd)
    {}

    file_descriptor(file_descriptor const &)            = delete;
    file_descriptor& operator=(file_descriptor const &) = delete;

    constexpr native_handle_type native_handle() noexcept
    {
      return fd_;
    }

    constexpr io_uring::context& context() const noexcept
    {
      return ctx_;
    }

    constexpr void populate_sqe(::io_uring_sqe& sqe) noexcept
    {
      sqe.fd = native_handle();
    }

    // Closes the file descriptor, unless it was released. (Whether it was is decided when
    // this starts, so an object's exit sender, which is made on entry, still sees a later
    // release.)
    ::STDEXEC::sender auto close() noexcept
    {
      return ::STDEXEC::just()
           | ::STDEXEC::let_value(
               [this]() noexcept
               {
                 auto close_sender = ::exec::io_uring::close(*this)
                                   | ::STDEXEC::then([this]() noexcept { fd_ = -1; });
                 using just_sender_t  = decltype(::STDEXEC::just());
                 using close_sender_t = decltype(close_sender);
                 using sender_t       = ::exec::variant_sender<just_sender_t, close_sender_t>;
                 if (fd_ < 0)
                 {
                   return sender_t(::STDEXEC::just());
                 }
                 return sender_t(std::move(close_sender));
               });
    }

    constexpr int release() noexcept
    {
      return std::exchange(fd_, -1);
    }

   private:
    io_uring::context& ctx_;
    int                fd_;
  };

  static_assert(std::is_trivially_destructible_v<file_descriptor>);
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
