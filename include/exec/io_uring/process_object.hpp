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

#include <cstdint>
#include <cstring>
#include <new>
#include <system_error>
#include <utility>

#include <errno.h>
#include <fcntl.h>
#include <linux/sched.h>
#include <poll.h>
#include <signal.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  // How a process ended
  struct process_exit_status
  {
    ::siginfo_t info{};

    constexpr bool exited() const noexcept
    {
      return info.si_code == CLD_EXITED;
    }

    constexpr int exit_code() const noexcept
    {
      return info.si_status;
    }

    constexpr bool signaled() const noexcept
    {
      return info.si_code == CLD_KILLED || info.si_code == CLD_DUMPED;
    }

    constexpr int term_signal() const noexcept
    {
      return info.si_status;
    }

    constexpr bool core_dumped() const noexcept
    {
      return info.si_code == CLD_DUMPED;
    }
  };

  // A child process, by its pidfd
  struct process
  {
    constexpr explicit process(io_uring::context& ctx, int const pidfd, ::pid_t const pid) noexcept
      : pidfd_(ctx, pidfd)
      , pid_(pid)
    {}

    process(process const &)            = delete;
    process& operator=(process const &) = delete;

    constexpr io_uring::context& context() const noexcept
    {
      return pidfd_.context();
    }

    constexpr int pidfd() noexcept
    {
      return pidfd_.native_handle();
    }

    constexpr ::pid_t pid() const noexcept
    {
      return pid_;
    }

    // Waits for the process to end (once: after that, this sends how it ended again), and
    // reaps it.
    ::STDEXEC::sender auto wait() noexcept
    {
      return ::STDEXEC::just()
           | ::STDEXEC::let_value(
               [this]() noexcept
               {
                 return context().syscall(
                          [this](::io_uring_sqe& sqe) noexcept
                          {
                            std::memset(&sqe, 0, sizeof(sqe));
                            sqe.opcode      = IORING_OP_POLL_ADD;
                            sqe.fd          = pidfd_.native_handle();
                            sqe.poll_events = static_cast<std::uint32_t>(POLLIN | POLLHUP);
                          })
                      | ::STDEXEC::then([this](context::completion_queue_entry_type const &)
                                        { return reap_(); });
               });
    }

    // Sends the process sig
    ::STDEXEC::sender auto signal(int const sig) noexcept
    {
      return ::STDEXEC::just()
           | ::STDEXEC::then(
               [this, sig]()
               {
                 if (::syscall(SYS_pidfd_send_signal, pidfd_.native_handle(), sig, nullptr, 0)
                     == -1)
                 {
                   throw std::system_error(errno,
                                           std::system_category(),
                                           "syscall(SYS_pidfd_send_signal)");
                 }
               });
    }

    // Closes the pidfd. (This does not wait for the process, or reap it.)
    ::STDEXEC::sender auto close() noexcept
    {
      return ::STDEXEC::just() | ::STDEXEC::let_value([this]() noexcept { return pidfd_.close(); })
           | ::STDEXEC::then([this]() noexcept { pid_ = -1; });
    }

   private:
    process_exit_status reap_()
    {
      if (waited_)
      {
        return status_;
      }
      ::siginfo_t info{};
      std::memset(&info, 0, sizeof(info));
      for (;;)
      {
        if (::waitid(P_PIDFD, static_cast<::id_t>(pidfd_.native_handle()), &info, WEXITED) == 0)
        {
          break;
        }
        if (errno == EINTR)
        {
          continue;
        }
        throw std::system_error(errno, std::system_category(), "waitid(P_PIDFD)");
      }
      waited_ = true;
      status_ = process_exit_status{info};
      return status_;
    }

    file_descriptor     pidfd_;
    ::pid_t             pid_;
    bool                waited_{false};
    process_exit_status status_{};
  };

  // An async object: a process that it spawns (with clone3, and execve), with pipes to its
  // stdin, stdout, and stderr, which it closes on exit. (Exiting does not wait for the
  // process, or reap it: wait() does.)
  struct process_object
  {
    struct type : process
    {
      constexpr explicit type(io_uring::context& ctx,
                              int const          pidfd,
                              ::pid_t const      pid,
                              int const          stdin_write_fd,
                              int const          stdout_read_fd,
                              int const          stderr_read_fd) noexcept
        : process(ctx, pidfd, pid)
        , stdin_write_(ctx, stdin_write_fd)
        , stdout_read_(ctx, stdout_read_fd)
        , stderr_read_(ctx, stderr_read_fd)
      {}

      constexpr file_descriptor& stdin_write() noexcept
      {
        return stdin_write_;
      }

      constexpr file_descriptor& stdout_read() noexcept
      {
        return stdout_read_;
      }

      constexpr file_descriptor& stderr_read() noexcept
      {
        return stderr_read_;
      }

      ::STDEXEC::sender auto close() noexcept
      {
        return ::STDEXEC::just()
             | ::STDEXEC::let_value(
                 [this]() noexcept
                 {
                   return ::STDEXEC::when_all(stdin_write_.close(),
                                              stdout_read_.close(),
                                              stderr_read_.close(),
                                              process::close());
                 });
      }

     private:
      file_descriptor stdin_write_;
      file_descriptor stdout_read_;
      file_descriptor stderr_read_;
    };

    constexpr explicit process_object(context&           ctx,
                                      char const * const path,
                                      char* const *      argv,
                                      char* const *      envp = nullptr) noexcept
      : ctx_(ctx)
      , path_(path)
      , argv_(argv)
      , envp_(envp)
    {}

    ::exec::enter_scope_sender auto operator()(type* storage) const noexcept
    {
      return ::STDEXEC::just()
           | ::STDEXEC::then([&ctx = ctx_, storage, path = path_, argv = argv_, envp = envp_]()
                             { return spawn_(ctx, storage, path, argv, envp)->close(); });
    }

   private:
    static type* spawn_(context&           ctx,
                        type* const        storage,
                        char const * const path,
                        char* const *      argv,
                        char* const *      envp)
    {
      int        stdin_pipe[2]{-1, -1};
      int        stdout_pipe[2]{-1, -1};
      int        stderr_pipe[2]{-1, -1};
      int        pidfd      = -1;
      long       pid        = -1;
      auto const close_pair = [](int (&fds)[2]) noexcept
      {
        if (fds[0] != -1)
        {
          (void) ::close(fds[0]);
        }
        if (fds[1] != -1)
        {
          (void) ::close(fds[1]);
        }
        fds[0] = -1;
        fds[1] = -1;
      };

      if (::pipe2(stdin_pipe, O_CLOEXEC) == -1)
      {
        throw std::system_error(errno, std::system_category(), "pipe2(stdin)");
      }
      if (::pipe2(stdout_pipe, O_CLOEXEC) == -1)
      {
        close_pair(stdin_pipe);
        throw std::system_error(errno, std::system_category(), "pipe2(stdout)");
      }
      if (::pipe2(stderr_pipe, O_CLOEXEC) == -1)
      {
        close_pair(stdin_pipe);
        close_pair(stdout_pipe);
        throw std::system_error(errno, std::system_category(), "pipe2(stderr)");
      }

      ::clone_args args{};
      std::memset(&args, 0, sizeof(args));
      args.flags       = CLONE_PIDFD;
      args.pidfd       = reinterpret_cast<std::uintptr_t>(&pidfd);
      args.exit_signal = SIGCHLD;
      pid              = ::syscall(SYS_clone3, &args, sizeof(args));
      if (pid == -1)
      {
        close_pair(stdin_pipe);
        close_pair(stdout_pipe);
        close_pair(stderr_pipe);
        throw std::system_error(errno, std::system_category(), "syscall(SYS_clone3)");
      }
      if (!pid)
      {
        if (::dup2(stdin_pipe[0], STDIN_FILENO) == -1)
        {
          ::_exit(127);
        }
        if (::dup2(stdout_pipe[1], STDOUT_FILENO) == -1)
        {
          ::_exit(127);
        }
        if (::dup2(stderr_pipe[1], STDERR_FILENO) == -1)
        {
          ::_exit(127);
        }
        ::execve(path, argv, envp ? envp : ::environ);
        ::_exit(127);
      }

      (void) ::close(stdin_pipe[0]);
      (void) ::close(stdout_pipe[1]);
      (void) ::close(stderr_pipe[1]);

      return ::new (static_cast<void*>(storage))
        type(ctx, pidfd, static_cast<::pid_t>(pid), stdin_pipe[1], stdout_pipe[0], stderr_pipe[0]);
    }

    context&      ctx_;
    char const *  path_;
    char* const * argv_;
    char* const * envp_;
  };
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

#include "../../stdexec/__detail/__epilogue.hpp"
