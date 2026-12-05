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
#include "../lifetime.hpp"
#include "../repeat_until.hpp"
#include "../sync_object.hpp"
#include "../variant_sender.hpp"
#include "context.hpp"
#include "file_descriptor.hpp"
#include "open.hpp"
#include "random_object.hpp"
#include "read_some.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  namespace detail::tmpfile
  {
    // The X suffix of a template, which is replaced with random characters
    inline std::span<char> suffix_or_throw(std::string& path_template)
    {
      auto const it   = std::find_if_not(path_template.rbegin(),
                                       path_template.rend(),
                                       [](char const c) noexcept { return c == 'X'; });
      auto const base = it.base();
      if (base == path_template.end())
      {
        throw std::invalid_argument("tmpfile template has no X suffix");
      }
      return std::span<char>(base, path_template.end());
    }

    //  Defining this as a function local doesn't work with GCC
    inline constexpr char const alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                             "abcdefghijklmnopqrstuvwxyz"
                                             "0123456789";

    // Reads random bytes into out, and keeps those that map evenly to the alphabet, as its
    // characters, at its front. Sends how many it kept.
    inline ::STDEXEC::sender auto
    fill_alnum_some(file_descriptor& random, std::span<char> const out) noexcept
    {
      constexpr std::size_t  alphabet_size = sizeof(alphabet) - 1U;
      constexpr unsigned int byte_range    = static_cast<unsigned int>(
                                            std::numeric_limits<unsigned char>::max())
                                        + 1;
      constexpr unsigned int max_accepted = alphabet_size * (byte_range / alphabet_size);
      return ::exec::io_uring::read_some(random, std::as_writable_bytes(out))
           | ::STDEXEC::then(
               [out](std::size_t const bytes_read) noexcept
               {
                 auto const  view   = out.first(bytes_read);
                 std::size_t filled = 0;
                 for (char const c: view)
                 {
                   auto const value = static_cast<unsigned char>(c);
                   if (value < max_accepted)
                   {
                     view[filled] = alphabet[value % alphabet_size];
                     ++filled;
                   }
                 }
                 return filled;
               });
    }

    // Replaces the X suffix of path_template with random characters, and invokes attempt with
    // the path (a std::string&), until the sender that it returns sends true. (attempt can
    // move from the path then.) This is one loop: each iteration reads random characters
    // into what is left of the suffix, and when it is full, makes an attempt (which starts it
    // over, if it sends false).
    template <typename Attempt>
    ::STDEXEC::sender auto
    generate_random_path_until(context& ctx, std::string path_template, Attempt attempt)
      noexcept(std::is_nothrow_move_constructible_v<Attempt>)
    {
      return ::exec::lifetime(
        [](file_descriptor& random,
           std::string&     path,
           Attempt&         attempt,
           std::span<char>& suffix,
           std::span<char>& remaining) noexcept
        {
          using fill_sender_t    = decltype(::STDEXEC::just(false));
          using attempt_sender_t = decltype(attempt(path));
          using sender_t         = ::exec::variant_sender<fill_sender_t, attempt_sender_t>;
          return ::STDEXEC::just()
               | ::STDEXEC::then(
                   [&path, &suffix, &remaining]
                   {
                     suffix    = suffix_or_throw(path);
                     remaining = suffix;
                   })
               | ::STDEXEC::let_value(
                   [&random, &path, &attempt, &suffix, &remaining]() noexcept
                   {
                     return ::exec::repeat_until(
                       ::STDEXEC::just()
                       | ::STDEXEC::let_value([&random, &remaining]() noexcept
                                              { return fill_alnum_some(random, remaining); })
                       | ::STDEXEC::let_value(
                         [&path, &attempt, &suffix, &remaining](std::size_t const filled) noexcept
                         {
                           remaining = remaining.subspan(filled);
                           if (!remaining.empty())
                           {
                             return sender_t(::STDEXEC::just(false));
                           }
                           remaining = suffix;
                           return sender_t(attempt(path));
                         }));
                   });
        },
        random_object(ctx),
        ::exec::make_sync_object<std::string>(std::move(path_template)),
        ::exec::make_sync_object<Attempt>(std::move(attempt)),
        ::exec::make_sync_object<std::span<char>>(),
        ::exec::make_sync_object<std::span<char>>());
    }
  }  // namespace detail::tmpfile

  // An async object: a file that it creates with a unique name, made from a template whose
  // X suffix is replaced with random characters, which it closes on exit. (It does not
  // remove the file.)
  struct tmpfile_object
  {
    struct type : file_descriptor
    {
      explicit type(io_uring::context& ctx, int const fd, std::string path) noexcept
        : file_descriptor(ctx, fd)
        , path_(std::move(path))
      {}

      constexpr std::string const & path() const noexcept
      {
        return path_;
      }

     private:
      std::string path_;
    };

    explicit tmpfile_object(context&       ctx,
                            std::string    path_template,
                            int const      flags = O_CREAT | O_EXCL | O_RDWR,
                            ::mode_t const mode  = 0600) noexcept
      : tmpfile_object(ctx, AT_FDCWD, std::move(path_template), flags, mode)
    {}

    explicit tmpfile_object(context&       ctx,
                            int const      dirfd,
                            std::string    relative_template,
                            int const      flags = O_CREAT | O_EXCL | O_RDWR,
                            ::mode_t const mode  = 0600) noexcept
      : ctx_(ctx)
      , path_template_(std::move(relative_template))
      , flags_(flags)
      , mode_(mode)
      , dirfd_(dirfd)
    {}

   private:
    static ::exec::enter_scope_sender auto make_sender_(context&       ctx,
                                                        std::string    path_template,
                                                        int const      flags,
                                                        ::mode_t const mode,
                                                        int const      dirfd,
                                                        type* const    storage) noexcept
    {
      return detail::tmpfile::generate_random_path_until(
               ctx,
               std::move(path_template),
               [&ctx, storage, flags, mode, dirfd](std::string& path) noexcept
               {
                 return ::exec::io_uring::open(ctx, dirfd, path.c_str(), flags, mode)
                      | ::STDEXEC::then(
                          [&ctx, storage, &path](int const fd) noexcept
                          {
                            ::new (static_cast<void*>(storage)) type(ctx, fd, std::move(path));
                            return true;
                          })
                      | ::STDEXEC::upon_error(
                          [](std::exception_ptr const & ex) -> bool
                          {
                            // The name was taken: try another.
                            try
                            {
                              std::rethrow_exception(ex);
                            }
                            catch (std::system_error const & error)
                            {
                              if (error.code() == std::errc::file_exists)
                              {
                                return false;
                              }
                              throw;
                            }
                          });
               })
           | ::STDEXEC::then(
               [storage]() noexcept
               {
                 auto* const ptr = std::launder(storage);
                 return ptr->close() | ::STDEXEC::then([ptr]() noexcept { ptr->~type(); });
               });
    }

   public:
    ::exec::enter_scope_sender auto operator()(type* storage) const &
    {
      return make_sender_(ctx_, path_template_, flags_, mode_, dirfd_, storage);
    }

    ::exec::enter_scope_sender auto operator()(type* storage) && noexcept
    {
      return make_sender_(ctx_, std::move(path_template_), flags_, mode_, dirfd_, storage);
    }

   private:
    context&    ctx_;
    std::string path_template_;
    int         flags_;
    ::mode_t    mode_;
    int         dirfd_;
  };
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
