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
#include "../repeat_until.hpp"
#include "../sync_object.hpp"
#include "can_populate_sqe.hpp"
#include "write_some.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  namespace detail
  {
    // How many bytes a write_some transferred: the rest of the buffer is what is left. If
    // that is not nothing, and it transferred nothing, it never will.
    inline bool write_advance(std::span<std::byte const>& remaining, std::size_t const bytes)
    {
      remaining = remaining.subspan(bytes);
      if (remaining.empty())
      {
        return true;
      }
      if (!bytes)
      {
        throw std::runtime_error("exec::io_uring::write: nothing was written");
      }
      return false;
    }
  }  // namespace detail

  // write_somes until all of buffer is transferred, at the file's current offset. (Each
  // write_some is made when it starts, from what is left.)
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto write(FD& fd, std::span<std::byte const> const buffer) noexcept
  {
    return ::exec::lifetime(
      [&fd](std::span<std::byte const>& remaining) noexcept
      {
        return ::exec::repeat_until(
          ::STDEXEC::just()
          | ::STDEXEC::let_value([&fd, &remaining]() noexcept
                                 { return ::exec::io_uring::write_some(fd, remaining); })
          | ::STDEXEC::then([&remaining](std::size_t const bytes)
                            { return detail::write_advance(remaining, bytes); }));
      },
      ::exec::make_sync_object<std::span<std::byte const>>(buffer));
  }

  // The same, starting at offset
  template <can_populate_sqe FD>
  ::STDEXEC::sender auto
  write(FD& fd, std::span<std::byte const> const buffer, std::uint64_t const offset) noexcept
  {
    return ::exec::lifetime(
      [&fd](std::span<std::byte const>& remaining, std::uint64_t& at) noexcept
      {
        return ::exec::repeat_until(
          ::STDEXEC::just()
          | ::STDEXEC::let_value([&fd, &remaining, &at]() noexcept
                                 { return ::exec::io_uring::write_some(fd, remaining, at); })
          | ::STDEXEC::then(
            [&remaining, &at](std::size_t const bytes)
            {
              at += bytes;
              return detail::write_advance(remaining, bytes);
            }));
      },
      ::exec::make_sync_object<std::span<std::byte const>>(buffer),
      ::exec::make_sync_object<std::uint64_t>(offset));
  }
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
