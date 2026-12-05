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
#include "open.hpp"

#include <cstdint>
#include <new>

#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // An async object: a file_descriptor of a file that it opens, and closes on exit.
  struct open_object
  {
    using type = file_descriptor;

    explicit open_object(context&           ctx,
                         int const          dirfd,
                         char const * const path,
                         int const          flags,
                         ::mode_t const     mode = 0) noexcept
      : open_object(ctx, dirfd, path, detail::make_open_how(flags, mode))
    {}

    explicit open_object(context&           ctx,
                         int const          dirfd,
                         char const * const path,
                         ::open_how const   how) noexcept
      : ctx_(ctx)
      , dirfd_(dirfd)
      , path_(path)
      , how_(how)
    {}

    explicit open_object(context&           ctx,
                         char const * const path,
                         int const          flags,
                         ::mode_t const     mode = 0) noexcept
      : open_object(ctx, AT_FDCWD, path, flags, mode)
    {}

    explicit open_object(context& ctx, char const * const path, ::open_how const how) noexcept
      : open_object(ctx, AT_FDCWD, path, how)
    {}

    ::exec::enter_scope_sender auto operator()(type* storage) const noexcept
    {
      return ::exec::io_uring::open(ctx_, dirfd_, path_, how_)
           | ::STDEXEC::then(
               [&ctx = ctx_, storage](int const fd) noexcept
               {
                 auto* const ptr = ::new (static_cast<void*>(storage)) type(ctx, fd);
                 return ptr->close();
               });
    }

   private:
    context&     ctx_;
    int          dirfd_;
    char const * path_;
    ::open_how   how_;
  };
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
