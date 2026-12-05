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

#include "context.hpp"
#include "open_object.hpp"

#include <fcntl.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // An open_object of /dev/urandom
  struct random_object : open_object
  {
    using type = open_object::type;

    explicit random_object(context& ctx) noexcept
      : open_object(ctx, "/dev/urandom", O_RDONLY)
    {}
  };
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
