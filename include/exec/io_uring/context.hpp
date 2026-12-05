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

#if !__has_include(<linux/io_uring.h>)
#  error "io_uring.h not found. Your kernel is probably too old."
#else
#  include <linux/io_uring.h>

#  include "../../stdexec/__detail/__sender_facade.hpp"
#  include "../../stdexec/__detail/__storage_for_completion_signatures.hpp"
#  include "../../stdexec/execution.hpp"
#  include "../lifetime.hpp"
#  include "../linux/memory_mapped_region.hpp"
#  include "../linux/safe_file_descriptor.hpp"
#  include "../repeat_until.hpp"
#  include "../sequence.hpp"
#  include "../started_by.hpp"
#  include "../stopped_by.hpp"
#  include "../sync_object.hpp"

#  include <algorithm>
#  include <array>
#  include <atomic>
#  include <concepts>
#  include <cstddef>
#  include <cstdint>
#  include <cstring>
#  include <functional>
#  include <new>
#  include <stdexcept>
#  include <system_error>
#  include <type_traits>
#  include <utility>

#  include <errno.h>
#  include <sys/eventfd.h>
#  include <sys/mman.h>
#  include <sys/syscall.h>
#  include <unistd.h>

#  include "../../stdexec/__detail/__prologue.hpp"

namespace experimental::execution::io_uring
{
  namespace detail
  {
    // The base of an operation that a foreign API (here, the kernel) completes: a pure
    // virtual complete(Tag, Args&&...) for each signature Tag(Args...), which started_by
    // implements (P4394). (The operation's lifetime is not managed through this base, so it
    // has no virtual destructor.)
    template <class _Signature>
    struct continuation_base;

    template <class _Tag, class... _Args>
    struct continuation_base<_Tag(_Args...)>
    {
      virtual void complete(_Tag, _Args&&...) noexcept = 0;
    };

    template <class _Signatures>
    struct continuation;

    template <class... _Signatures>
    struct continuation<::STDEXEC::completion_signatures<_Signatures...>>
      : continuation_base<_Signatures>...
    {
      using continuation_base<_Signatures>::complete...;
    };

    // Completes the operation of never() with set_stopped. (Not constexpr: then's
    // completions are computed while stopped_by's operation state is incomplete, and Clang
    // instantiates a constexpr function as soon as it is named, and this one completes into
    // that state.)
    template <class _Operation>
    struct stop_never
    {
      void operator()() const noexcept
      {
        op_->complete(::STDEXEC::set_stopped);
      }

      _Operation* op_;
    };

    // A sender which completes with set_stopped when stop is requested (and never, if stop
    // cannot be requested): an operation that nothing completes but stopping it.
    inline constexpr auto never = []() noexcept
    {
      return ::exec::stopped_by(
        ::exec::started_by<::STDEXEC::completion_signatures<::STDEXEC::set_stopped_t()>>(
          [](auto&) noexcept {}),
        [](auto& op) noexcept
        { return ::STDEXEC::just() | ::STDEXEC::then(stop_never{std::addressof(op)}); });
    };

    enum class queue_end
    {
      head,
      tail
    };

    struct params : ::io_uring_params
    {
      explicit params(::io_uring_params params) noexcept
        : ::io_uring_params(std::move(params))
      {}

      constexpr bool has_flag(std::uint32_t const flag) const noexcept
      {
        return bool(flags & flag);
      }

      constexpr bool has_feature(std::uint32_t const feature) const noexcept
      {
        return bool(features & feature);
      }

      constexpr void check_features() const
      {
        if (!has_feature(IORING_FEAT_NODROP))
        {
          throw std::runtime_error("Kernel does not support \"almost never dropping completion "
                                   "events,\" dropped completion events lead to violation of the "
                                   "receiver contract, please upgrade your kernel");
        }
      }

      constexpr bool supports_single_mmap() const noexcept
      {
        return has_feature(IORING_FEAT_SINGLE_MMAP);
      }

      constexpr bool supports_completion_queue_entry_skip() const noexcept
      {
        return has_feature(IORING_FEAT_CQE_SKIP);
      }

      constexpr std::size_t submission_queue_size() const noexcept
      {
        return sq_off.array + (sq_entries * sizeof(unsigned));
      }

      constexpr std::size_t completion_queue_size() const noexcept
      {
        return cq_off.cqes + (cq_entries * sizeof(::io_uring_cqe));
      }

      constexpr std::size_t submission_queue_entries_size() const noexcept
      {
        //  TODO: Big SQEs?
        return sq_entries * sizeof(::io_uring_sqe);
      }
    };

    template <typename T>
    class queue
    {
      static constexpr void* get_(void* ptr, std::uint32_t const offset) noexcept
      {
        return static_cast<std::byte*>(ptr) + offset;
      }

      template <typename U>
      static constexpr U& get_as_(void* ptr, std::uint32_t const offset) noexcept
      {
        return *std::launder(reinterpret_cast<U*>(get_(ptr, offset)));
      }

      constexpr unsigned to_index_(unsigned const offset) const noexcept
      {
        return offset & ring_mask_;
      }

      constexpr unsigned ring_entries_() const noexcept
      {
        return ring_mask_ + 1;
      }

      std::atomic_ref<unsigned> head_;
      std::atomic_ref<unsigned> tail_;
      unsigned                  ring_mask_;
      T*                        array_;

      template <queue_end End, bool Const>
      class acquired_
      {
        using queue_type = std::conditional_t<Const, queue const, queue>;
        using reference  = std::conditional_t<Const, T const &, T&>;

        constexpr std::atomic_ref<unsigned> const & local_index_() const noexcept
        {
          if constexpr (End == queue_end::head)
          {
            return queue_.head_;
          }
          else
          {
            return queue_.tail_;
          }
        }

        constexpr std::atomic_ref<unsigned> const & remote_index_() const noexcept
        {
          if constexpr (End == queue_end::head)
          {
            return queue_.tail_;
          }
          else
          {
            return queue_.head_;
          }
        }

        queue_type& queue_;
        unsigned    local_{0};
        unsigned    remote_{0};
       public:
        acquired_(acquired_ const &)                         = delete;
        constexpr acquired_& operator=(acquired_ const &)    = delete;
        acquired_(acquired_&&)                               = delete;
        constexpr acquired_& operator=(acquired_&&) noexcept = delete;

        constexpr explicit acquired_(queue_type&             queue,
                                     std::memory_order const remote_order) noexcept
          : queue_(queue)
          , local_(local_index_().load(std::memory_order_relaxed))
          , remote_(remote_index_().load(remote_order))
        {}

        constexpr bool has_available(unsigned const count = 1) const noexcept
        {
          if constexpr (End == queue_end::head)
          {
            return (local_ + count) <= remote_;
          }
          else
          {
            return (local_ + count) - remote_ <= queue_.ring_entries_();
          }
        }

        constexpr bool at_last() const noexcept
        {
          return queue_.to_index_(local_) == (queue_.ring_entries_() - 1);
        }

        constexpr reference get() const noexcept
        {
          STDEXEC_ASSERT(has_available());
          return queue_.array_[queue_.to_index_(local_)];
        }

        constexpr void advance(unsigned const count = 1) noexcept
        {
          STDEXEC_ASSERT(has_available(count));
          local_ += count;
        }

        constexpr void publish() const noexcept
        {
          local_index_().store(local_, std::memory_order_release);
        }
      };

     public:
      using acquired_head = acquired_<queue_end::head, true>;
      using acquired_tail = acquired_<queue_end::tail, false>;

      explicit constexpr queue(void* const         storage,
                               std::uint32_t const head_offset,
                               std::uint32_t const tail_offset,
                               std::uint32_t const mask_offset,
                               void* const         array)
        : head_(get_as_<unsigned>(storage, head_offset))
        , tail_(get_as_<unsigned>(storage, tail_offset))
        , ring_mask_(get_as_<unsigned>(storage, mask_offset))
        , array_(static_cast<T*>(array))
      {}

      explicit constexpr queue(void* const         storage,
                               std::uint32_t const head_offset,
                               std::uint32_t const tail_offset,
                               std::uint32_t const mask_offset,
                               std::uint32_t const array_offset) noexcept
        : queue(storage, head_offset, tail_offset, mask_offset, get_(storage, array_offset))
      {}

      constexpr bool empty() const noexcept
      {
        return head_.load(std::memory_order_relaxed) == tail_.load(std::memory_order_relaxed);
      }

      constexpr std::size_t size() const noexcept
      {
        return tail_.load(std::memory_order_relaxed) - head_.load(std::memory_order_relaxed);
      }

      constexpr acquired_head
      acquire_head(std::memory_order const order = std::memory_order_acquire) const noexcept
      {
        return acquired_head(*this, order);
      }

      constexpr acquired_tail
      acquire_tail(std::memory_order const order = std::memory_order_acquire) noexcept
      {
        return acquired_tail(*this, order);
      }
    };
  }  // namespace detail

  struct context
  {
    struct completion_queue_entry_type
    {
      std::int32_t  res;
      std::uint32_t flags;
    };

    struct big_completion_queue_entry_type : completion_queue_entry_type
    {
      std::array<std::uint64_t, 2> big_cqe;
    };

   private:
    using signatures_ =
      ::STDEXEC::completion_signatures<::STDEXEC::set_value_t(completion_queue_entry_type),
                                       ::STDEXEC::set_value_t(big_completion_queue_entry_type)>;
   public:
    // The base of an operation that a CQE completes: its address is the SQE's user_data.
    using continuation_type = detail::continuation<signatures_>;

    struct scheduler_type
    {
      using scheduler_concept = ::STDEXEC::scheduler_t;

      constexpr explicit scheduler_type(context& ctx) noexcept;
      constexpr bool                   operator==(scheduler_type const & rhs) const noexcept;
      constexpr bool                   operator!=(scheduler_type const &) const noexcept = default;
      constexpr ::STDEXEC::sender auto schedule() const noexcept;

      // (Work scheduled here runs in the default domain. Saying so here, rather than letting
      // it be derived from schedule()'s sender, ends the recursion in which that sender's
      // domain is derived from the environment's scheduler, which is this one.)
      [[nodiscard]]
      constexpr auto
        query(::STDEXEC::get_completion_domain_t<::STDEXEC::set_value_t>) const noexcept
        -> ::STDEXEC::default_domain
      {
        return {};
      }

     private:
      context* ctx_;
    };

    constexpr scheduler_type get_scheduler() noexcept;

   private:
    using schedule_signatures_ = ::STDEXEC::completion_signatures<::STDEXEC::set_value_t()>;

    struct schedule_base_type_ : detail::continuation<schedule_signatures_>
    {
      std::atomic<schedule_base_type_*> next{nullptr};
    };

    using wait_for_sqe_signatures_ =
      ::STDEXEC::completion_signatures<::STDEXEC::set_value_t(::io_uring_sqe&)>;

    struct wait_for_sqe_base_type_ : detail::continuation<wait_for_sqe_signatures_>
    {
      wait_for_sqe_base_type_* next{nullptr};
      bool                     big{false};
    };

    struct receiver_type_
    {
      using receiver_concept = ::STDEXEC::receiver_t;

      constexpr void set_value() && noexcept {}
    };

    detail::params                    params_;
    exec::safe_file_descriptor        fd_;
    exec::memory_mapped_region        submission_queue_map_;
    exec::memory_mapped_region        completion_queue_map_;
    exec::memory_mapped_region        submission_queue_entries_map_;
    detail::queue<::io_uring_sqe>     submission_queue_;
    detail::queue<::io_uring_cqe>     completion_queue_;
    std::atomic_ref<unsigned const>   submission_queue_flags_;
    wait_for_sqe_base_type_*          wait_for_sqe_head_{nullptr};
    wait_for_sqe_base_type_*          wait_for_sqe_tail_{nullptr};
    exec::safe_file_descriptor        scheduler_fd_;
    std::atomic<schedule_base_type_*> scheduled_head_{nullptr};
    std::atomic<schedule_base_type_*> scheduled_tail_{nullptr};
   public:
    //  These are only public for testing, in order to induce certain situations you need to
    //  know the kernel:
    //
    //  - Sized the rings
    constexpr unsigned submission_queue_entries() const noexcept;
    constexpr unsigned completion_queue_entries() const noexcept;
    //
    //  - Is no longer watching the submission queue, or
    bool needs_wakeup() const noexcept;
    //  - Can no longer add CQEs to the completion queue
    bool completion_queue_overflowed() const noexcept;
   private:
    int  enter_(unsigned     to_submit,
                unsigned     min_complete,
                unsigned     flags,
                void const * arg,
                std::size_t  argsz) noexcept;
    void complete_() noexcept;
    void initiate_() noexcept;
   public:
    explicit context(std::uint32_t entries, ::io_uring_params const & params);
    int native_handle() const noexcept;
    constexpr ::io_uring_sqe*
         get_sqe(bool big = false, std::memory_order order = std::memory_order_acquire) noexcept;
    void consume_sqe(continuation_type& continuation, bool big = false) noexcept;
    constexpr ::STDEXEC::sender auto wait_for_sqe(bool big = false) noexcept;
    constexpr ::STDEXEC::sender auto consume_sqe(bool big = false) noexcept;
    template <std::invocable<::io_uring_sqe&> Prepare>
    constexpr ::STDEXEC::sender auto
    syscall(Prepare prepare) noexcept(std::is_nothrow_move_constructible_v<Prepare>);
    template <std::invocable<::io_uring_sqe&> Prepare>
    constexpr ::STDEXEC::sender auto
    syscall128(Prepare prepare) noexcept(std::is_nothrow_move_constructible_v<Prepare>);
   private:
    void dispatch_(std::uint64_t count) noexcept;
    template <::STDEXEC::stoppable_token StopToken>
    constexpr ::STDEXEC::sender auto run_scheduled_operations_(StopToken token) noexcept;
    template <::STDEXEC::stoppable_token StopToken, typename F>
    constexpr void loop_(StopToken token, F f) noexcept;
   public:
    template <::STDEXEC::stoppable_token StopToken>
    void run(StopToken token) noexcept;
    template <::STDEXEC::stoppable_token StopToken>
    void poll(StopToken token) noexcept;
  };

  constexpr context::scheduler_type::scheduler_type(context& ctx) noexcept
    : ctx_(&ctx)
  {}

  constexpr bool context::scheduler_type::operator==(scheduler_type const & rhs) const noexcept
  {
    return ctx_ == rhs.ctx_;
  }

  constexpr ::STDEXEC::sender auto context::scheduler_type::schedule() const noexcept
  {
    return ::exec::started_by<schedule_signatures_, schedule_base_type_>(
      [ctx = ctx_](schedule_base_type_& base) noexcept
      {
        STDEXEC_ASSERT(!base.next.load(std::memory_order_relaxed));
        auto const prev = ctx->scheduled_tail_.exchange(&base, std::memory_order_acq_rel);
        if (prev)
        {
          prev->next.store(&base, std::memory_order_release);
        }
        else
        {
          ctx->scheduled_head_.store(&base, std::memory_order_release);
        }
        std::uint64_t const to_write = 1;
        if (::write(ctx->scheduler_fd_.native_handle(), &to_write, sizeof(to_write))
            != sizeof(to_write))
        {
          //  If this happens the operation can never complete, but it must (due to the
          //  receiver contract), so we intentionally throw into noexcept
          STDEXEC_PRAGMA_PUSH()
          STDEXEC_PRAGMA_IGNORE_GNU("-Wterminate")
          STDEXEC_PRAGMA_IGNORE_GNU("-Wexceptions")
          throw std::system_error(std::error_code(errno, std::system_category()),
                                  "write(eventfd, ...)");
          STDEXEC_PRAGMA_POP()
        }
      });
  }

  constexpr auto context::get_scheduler() noexcept -> scheduler_type
  {
    return scheduler_type(*this);
  }

  inline bool context::needs_wakeup() const noexcept
  {
    auto const flags = submission_queue_flags_.load(std::memory_order_relaxed);
    return bool(flags & IORING_SQ_NEED_WAKEUP);
  }

  inline bool context::completion_queue_overflowed() const noexcept
  {
    auto const flags = submission_queue_flags_.load(std::memory_order_relaxed);
    return bool(flags & IORING_SQ_CQ_OVERFLOW);
  }

  inline void context::complete_() noexcept
  {
    auto head = completion_queue_.acquire_head();
    for (;;)
    {
      if (!head.has_available())
      {
        return;
      }
      auto&& cqe = head.get();
#  ifdef IORING_CQE_F_SKIP
      if (cqe.flags & IORING_CQE_F_SKIP)
      {
        head.advance();
        head.publish();
        continue;
      }
#  endif
#  ifdef IORING_CQE_F_32
      if (cqe.flags & IORING_CQE_F_32)
      {
        auto const continuation = reinterpret_cast<continuation_type*>(cqe.user_data);
        continuation->complete(::STDEXEC::set_value,
                               big_completion_queue_entry_type{
                                 {       cqe.res,      cqe.flags},
                                 {cqe.big_cqe[0], cqe.big_cqe[1]}
        });
        head.advance(2);
        head.publish();
        continue;
      }
#  endif
      auto const continuation = reinterpret_cast<continuation_type*>(cqe.user_data);
      continuation->complete(::STDEXEC::set_value, completion_queue_entry_type{cqe.res, cqe.flags});
      head.advance();
      head.publish();
    }
  }

  inline void context::initiate_() noexcept
  {
    for (;;)
    {
      auto const waiter = wait_for_sqe_head_;
      if (!waiter)
      {
        return;
      }
      auto const ptr = get_sqe(waiter->big);
      if (!ptr)
      {
        return;
      }
      wait_for_sqe_head_ = waiter->next;
      if (!wait_for_sqe_head_)
      {
        wait_for_sqe_tail_ = nullptr;
      }
      waiter->complete(::STDEXEC::set_value, *ptr);
    }
  }

  inline int context::enter_(unsigned const     to_submit,
                             unsigned const     min_complete,
                             unsigned const     flags,
                             void const * const arg,
                             std::size_t const  argsz) noexcept
  {
    auto const res = ::syscall(SYS_io_uring_enter,
                               fd_.native_handle(),
                               to_submit,
                               min_complete,
                               flags,
                               arg,
                               argsz);
    if (res < 0)
    {
      if (errno == EINTR)
      {
        return 0;
      }
      //  If this happens we can't make forward progress, but we must make forward progress
      //  (due to the receiver contract), so we intentionally throw into noexcept
      STDEXEC_PRAGMA_PUSH()
      STDEXEC_PRAGMA_IGNORE_GNU("-Wterminate")
      STDEXEC_PRAGMA_IGNORE_GNU("-Wexceptions")
      throw std::system_error(std::error_code(errno, std::system_category()),
                              "syscall(SYS_io_uring_enter, ...)");
      STDEXEC_PRAGMA_POP()
    }
    return int(res);
  }

  inline context::context(std::uint32_t const entries, ::io_uring_params const & params)
    : params_(params)
    , fd_(
        [&]()
        {
          if (params_.flags & IORING_SETUP_SQE128)
          {
            throw std::logic_error("Unsupported flag IORING_SETUP_SQE128");
          }
          if (params_.flags & IORING_SETUP_CQE32)
          {
            throw std::logic_error("Unsupported flag IORING_SETUP_CQE32");
          }
          params_.flags |= IORING_SETUP_NO_SQARRAY;
          auto const retr = ::syscall(SYS_io_uring_setup, entries, &params_);
          if (retr < 0)
          {
            throw std::system_error(std::error_code(errno, std::system_category()),
                                    "syscall(SYS_io_uring_setup, ...)");
          }
          return int(retr);
        }())
    , submission_queue_map_(
        [&]()
        {
          params_.check_features();
          std::size_t size = params_.submission_queue_size();
          if (params_.supports_single_mmap())
          {
            size = std::max(size, params_.completion_queue_size());
          }
          auto const retr = ::mmap(0,
                                   size,
                                   PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_POPULATE,
                                   fd_.native_handle(),
                                   IORING_OFF_SQ_RING);
          if (retr == MAP_FAILED)
          {
            throw std::system_error(std::error_code(errno, std::system_category()),
                                    "mmap(..., IORING_OFF_SQ_RING)");
          }
          return exec::memory_mapped_region(retr, size);
        }())
    , completion_queue_map_(
        [&]()
        {
          if (params_.supports_single_mmap())
          {
            return exec::memory_mapped_region();
          }
          auto const size = params_.completion_queue_size();
          auto const retr = ::mmap(0,
                                   size,
                                   PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_POPULATE,
                                   fd_.native_handle(),
                                   IORING_OFF_CQ_RING);
          if (retr == MAP_FAILED)
          {
            throw std::system_error(std::error_code(errno, std::system_category()),
                                    "mmap(..., IORING_OFF_CQ_RING)");
          }
          return exec::memory_mapped_region(retr, size);
        }())
    , submission_queue_entries_map_(
        [&]()
        {
          auto const size = params_.submission_queue_entries_size();
          auto const retr = ::mmap(0,
                                   size,
                                   PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_POPULATE,
                                   fd_.native_handle(),
                                   IORING_OFF_SQES);
          if (retr == MAP_FAILED)
          {
            throw std::system_error(std::error_code(errno, std::system_category()),
                                    "mmap(..., IORING_OFF_SQES)");
          }
          return exec::memory_mapped_region(retr, size);
        }())
    , submission_queue_(submission_queue_map_.data(),
                        params_.sq_off.head,
                        params_.sq_off.tail,
                        params_.sq_off.ring_mask,
                        submission_queue_entries_map_.data())
    , completion_queue_(
        (completion_queue_map_ ? completion_queue_map_ : submission_queue_map_).data(),
        params_.cq_off.head,
        params_.cq_off.tail,
        params_.cq_off.ring_mask,
        params_.cq_off.cqes)
    , submission_queue_flags_(
        [&]() noexcept -> unsigned&
        {
          auto const ptr = static_cast<std::byte*>(submission_queue_map_.data());
          return *std::launder(reinterpret_cast<unsigned*>(ptr + params_.sq_off.flags));
        }())
    , scheduler_fd_(
        [&]()
        {
          auto const fd = ::eventfd(0, EFD_CLOEXEC);
          if (fd == -1)
          {
            throw std::system_error(std::error_code(errno, std::system_category()),
                                    "eventfd(0, EFD_CLOEXEC)");
          }
          return exec::safe_file_descriptor(fd);
        }())
  {}

  inline int context::native_handle() const noexcept
  {
    return fd_.native_handle();
  }

  constexpr unsigned context::submission_queue_entries() const noexcept
  {
    return params_.sq_entries;
  }

  constexpr unsigned context::completion_queue_entries() const noexcept
  {
    return params_.cq_entries;
  }

  constexpr ::io_uring_sqe* context::get_sqe(bool const big, std::memory_order const order) noexcept
  {
    auto tail = submission_queue_.acquire_tail(order);
    if (!big)
    {
      if (!tail.has_available())
      {
        return nullptr;
      }
      return &tail.get();
    }
    if (!tail.has_available(2))
    {
      return nullptr;
    }
    auto&& sqe = tail.get();
    if (!tail.at_last())
    {
      return &sqe;
    }
    if (!tail.has_available(3))
    {
      return nullptr;
    }
    std::memset(&sqe, 0, sizeof(sqe));
    sqe.opcode = IORING_OP_NOP;
    sqe.flags  = IOSQE_CQE_SKIP_SUCCESS;
    tail.advance();
    tail.publish();
    return &tail.get();
  }

  inline void context::consume_sqe(continuation_type& continuation, bool const big) noexcept
  {
    auto   tail   = submission_queue_.acquire_tail(std::memory_order_relaxed);
    auto&& sqe    = tail.get();
    sqe.user_data = reinterpret_cast<std::uint64_t>(&continuation);
    if (big)
    {
      tail.advance(2);
    }
    else
    {
      tail.advance(1);
    }
    tail.publish();
  }

  constexpr ::STDEXEC::sender auto context::wait_for_sqe(bool const big) noexcept
  {
    return ::exec::started_by<wait_for_sqe_signatures_, wait_for_sqe_base_type_>(
      [this, big](wait_for_sqe_base_type_& waiter) noexcept
      {
        waiter.big = big;
        if (auto const sqe = get_sqe(waiter.big); sqe)
        {
          waiter.complete(::STDEXEC::set_value, *sqe);
          return;
        }
        STDEXEC_ASSERT(!waiter.next);
        if (wait_for_sqe_head_)
        {
          wait_for_sqe_tail_->next = &waiter;
        }
        else
        {
          wait_for_sqe_head_ = &waiter;
        }
        wait_for_sqe_tail_ = &waiter;
      });
  }

  // Consumes the SQE that the caller populated. When stop is requested, an
  // IORING_OP_ASYNC_CANCEL for it is submitted (on the context's thread, as the queues are
  // not thread safe), and a CQE with -ECANCELED is classified as set_stopped.
  constexpr ::STDEXEC::sender auto context::consume_sqe(bool const big) noexcept
  {
    return ::exec::stopped_by(
      ::exec::started_by<signatures_, continuation_type>(
        [this, big](continuation_type& continuation) noexcept { consume_sqe(continuation, big); }),
      [this](continuation_type& continuation) noexcept
      {
        auto sender = ::exec::sequence(wait_for_sqe()
                                         | ::STDEXEC::then(
                                           [&continuation](::io_uring_sqe& sqe) noexcept
                                           {
                                             std::memset(&sqe, 0, sizeof(sqe));
                                             sqe.opcode = IORING_OP_ASYNC_CANCEL;
                                             sqe.addr   = reinterpret_cast<std::uint64_t>(
                                               &continuation);
                                           }),
                                       ::exec::started_by<signatures_, continuation_type>(
                                         [this](continuation_type& cancel_continuation) noexcept
                                         { consume_sqe(cancel_continuation); })
                                         | ::STDEXEC::then([](auto&&) noexcept {}));
        return ::STDEXEC::starts_on(get_scheduler(), std::move(sender));
      },
      [](::STDEXEC::set_value_t, completion_queue_entry_type const & cqe) noexcept
      { return cqe.res == -ECANCELED; });
  }

  template <std::invocable<::io_uring_sqe&> Prepare>
  constexpr ::STDEXEC::sender auto
  context::syscall(Prepare prepare) noexcept(std::is_nothrow_move_constructible_v<Prepare>)
  {
    return ::exec::sequence(wait_for_sqe() | ::STDEXEC::then(std::move(prepare)), consume_sqe());
  }

  template <std::invocable<::io_uring_sqe&> Prepare>
  constexpr ::STDEXEC::sender auto
  context::syscall128(Prepare prepare) noexcept(std::is_nothrow_move_constructible_v<Prepare>)
  {
    return ::exec::sequence(wait_for_sqe(true) | ::STDEXEC::then(std::move(prepare)),
                            consume_sqe(true));
  }

  inline void context::dispatch_(std::uint64_t count) noexcept
  {
    STDEXEC_ASSERT(count);
    auto curr = [&]() noexcept
    {
      for (;;)
      {
        //  We can enter this function despite head being nullptr, consider:
        //
        //  1. Producer A exchanges itself into the tail, loads nullptr, and commits to
        //     write the head
        //  2. Producer B does the same, reads producer A's pointer, finishes the protocol,
        //     and writes to the eventfd
        //  3. Consumer awakens, reads head, finds it still nullptr because producer A
        //     hasn't proceeded yet
        auto const retr = scheduled_head_.load(std::memory_order_acquire);
        if (retr) [[likely]]
        {
          return retr;
        }
      }
    }();
    while (count > 1)
    {
      for (;;)
      {
        //  Despite reading N from the eventfd we can still find a null next pointer after
        //  <N nodes have been consumed, consider:
        //
        //  1. Producer A exchanges itself into the tail, loads a non-null pointer (assume
        //     there's exactly one node already in the list for the sake of the example),
        //     and commits to write the loaded pointer's next pointer
        //  2. Producer B exchange itself into the tail, loads producer A's pointer, and
        //     finishes the protocol and writes to the eventfd
        //  3. Consumer reads two from the eventfd, but because producer A hasn't finished
        //     the protocol yet it'll find a null next pointer after consuming one node (the
        //     node that as already in the list at the beginning of the example)
        auto const next = curr->next.load(std::memory_order_acquire);
        if (next) [[likely]]
        {
          curr->complete(::STDEXEC::set_value);
          curr = next;
          --count;
          break;
        }
      }
    }
    //  We assume that we're about to empty the list in which case consumers will expect to
    //  find both head and tail null, so we setup the head in advance (writing the tail
    //  publishes this value since consumers only regard the head if they read nullptr from
    //  the tail)
    scheduled_head_.store(nullptr, std::memory_order_relaxed);
    {
      auto expected = curr;
      if (scheduled_tail_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel))
        [[unlikely]]
      {
        //  We successfully emptied the list, dispatch the last piece of work
        curr->complete(::STDEXEC::set_value);
        return;
      }
    }
    //  Another producer started adding a node to the list while we were running, wait for
    //  them to complete linking themselves in then update the head
    //
    //  One might expect that we would eagerly consume work here, but it's critical we don't
    //  do this, consider:
    //
    //  1. Producer publishes their node, but hasn't written to the eventfd
    //  2. Consumer sees their node, opportunistically consumes it, and the dispatched work
    //     ends the poll(...) or run(...) call
    //  3. Caller of poll(...) or run(...) ends the lifetime of the context
    //  4. Producer attempts to write to the eventfd which is UB
    //
    //  Therefore we simply fix up the data structure here and allow the next eventfd wake up
    //  to consume the node
    for (;;)
    {
      auto const next = curr->next.load(std::memory_order_acquire);
      if (next) [[likely]]
      {
        scheduled_head_.store(next, std::memory_order_relaxed);
        curr->complete(::STDEXEC::set_value);
        return;
      }
    }
  }

  template <::STDEXEC::stoppable_token StopToken>
  constexpr ::STDEXEC::sender auto context::run_scheduled_operations_(StopToken token) noexcept
  {
    return ::exec::lifetime(
      [this, token = std::move(token)](std::uint64_t& i, bool& stop_dispatched) noexcept
      {
        auto dispatch = ::exec::repeat_until(syscall(
                                               [this, &i](::io_uring_sqe& sqe) noexcept
                                               {
                                                 std::memset(&sqe, 0, sizeof(sqe));
                                                 sqe.fd     = scheduler_fd_.native_handle();
                                                 sqe.opcode = IORING_OP_READ;
                                                 sqe.addr   = reinterpret_cast<std::uint64_t>(&i);
                                                 sqe.len    = sizeof(i);
                                               })
                                             | ::STDEXEC::then(
                                               [this, &i, &stop_dispatched](auto&&...) noexcept
                                               {
                                                 dispatch_(i);
                                                 return stop_dispatched;
                                               }));
        //  This formulation seems confusing but here's what it does:
        //
        //  1. Waits for a stop request (first sender), and then
        //  2. Schedules back onto this execution context
        //
        //  Step 2 is important as it does two things:
        //
        //  - Wakes the loop that's constantly reading from the eventfd, and
        //  - Causes when_all to always complete on this scheduler
        //
        //  The second bullet is vitally important.  The dispatch loop stops only after this
        //  scheduled continuation has run; merely observing stop_requested() is not enough
        //  because the callback might not have scheduled this wake yet.
        auto stop = ::STDEXEC::continues_on(
                      ::STDEXEC::write_env(detail::never()
                                             | ::STDEXEC::upon_stopped([]() noexcept {}),
                                           ::STDEXEC::prop(::STDEXEC::get_stop_token, token)),
                      get_scheduler())
                  | ::STDEXEC::then([&stop_dispatched]() noexcept { stop_dispatched = true; });
        return ::STDEXEC::when_all(
          //  Unstoppable is necessary to "shield" the senders from the stop source generated
          //  by when_all
          ::STDEXEC::unstoppable(std::move(dispatch)),
          ::STDEXEC::unstoppable(std::move(stop)));
      },
      ::exec::make_sync_object<std::uint64_t>(),
      ::exec::make_sync_object<bool>(false));
  }

  template <::STDEXEC::stoppable_token StopToken, typename F>
  constexpr void context::loop_(StopToken token, F f) noexcept
  {
    static_assert(std::is_nothrow_invocable_v<F&>);
    bool done = false;
    // (This bridges the synchronous run(...) and poll(...) and the asynchronous dispatch
    // loop.)
    auto op = ::STDEXEC::connect(run_scheduled_operations_(std::move(token))
                                   | ::STDEXEC::then([&]() noexcept { done = true; }),
                                 receiver_type_{});
    ::STDEXEC::start(op);
    do
    {
      std::invoke(f);
    }
    while (!done);
  }

  template <::STDEXEC::stoppable_token StopToken>
  void context::run(StopToken token) noexcept
  {
    STDEXEC_ASSERT(!params_.has_flag(IORING_SETUP_SQPOLL));
    loop_(std::move(token),
          [&]() noexcept
          {
            constexpr unsigned flags = []() noexcept
            {
              unsigned flags = IORING_ENTER_GETEVENTS;
#  ifdef IORING_ENTER_NO_IOWAIT
              flags |= IORING_ENTER_NO_IOWAIT;
#  endif
              return flags;
            }();
            enter_(unsigned(submission_queue_.size()),
                   //  If there are operations waiting for SQEs we don't want to wait for
                   //  completions
                   wait_for_sqe_head_ ? 0 : 1,
                   flags,
                   nullptr,
                   0);
            complete_();
            initiate_();
          });
  }

  template <::STDEXEC::stoppable_token StopToken>
  void context::poll(StopToken token) noexcept
  {
    STDEXEC_ASSERT(params_.has_flag(IORING_SETUP_SQPOLL));
    loop_(std::move(token),
          [&]() noexcept
          {
            complete_();
            initiate_();
            unsigned flags = 0;
            if (completion_queue_overflowed())
            {
              flags |= IORING_ENTER_GETEVENTS;
            }
            if (needs_wakeup() && !submission_queue_.empty())
            {
              flags |= IORING_ENTER_SQ_WAKEUP;
            }
            if (flags)
            {
              enter_(0, 0, flags, nullptr, 0);
            }
          });
  }

  static_assert(::STDEXEC::scheduler<context::scheduler_type>);

  namespace detail::run
  {
    using namespace STDEXEC;

    template <typename F>
    concept factory = requires(F f, ::exec::io_uring::context& ctx) {
      { std::invoke(static_cast<F&&>(f), ctx) } -> ::STDEXEC::sender;
    };

    template <typename F>
    concept runner = std::default_initializable<F>
                  && requires(F f, ::exec::io_uring::context& ctx, inplace_stop_token token) {
                       {
                         std::invoke(std::move(f), ctx, std::move(token))
                       } noexcept -> std::same_as<void>;
                     };

    struct poll_runner
    {
      void operator()(::exec::io_uring::context& ctx, inplace_stop_token token) const noexcept
      {
        ctx.poll(std::move(token));
      }
    };

    struct run_runner
    {
      void operator()(::exec::io_uring::context& ctx, inplace_stop_token token) const noexcept
      {
        ctx.run(std::move(token));
      }
    };

    // The key of the operation of the sender that the factory makes, given the context
    struct __child_op
    {};

    struct __algo;

    template <class _Sender>
    using __factory_t = decltype(STDEXEC::__get<0>(__facade::__get_data(__declval<_Sender>())));

    template <class _Sender>
    using __child_t = std::invoke_result_t<__factory_t<_Sender>, ::exec::io_uring::context&>;

    template <class _Sender>
    using __runner_t = __decay_t<_Sender>::__tag_t::runner_type_;

    // Owns the context, and the operation of the sender that the factory makes with it.
    // Starting it starts that operation, and runs the context until the operation
    // completes, and then sends its completion (which is stored meanwhile, as the context
    // must be done running when it is sent).
    template <class _Sender, class _Receiver>
    struct __state
    {
      using __runner_t = run::__runner_t<_Sender>;
      using __child_rcvr_t =
        __facade::__receiver_t<__algo, __child_op, __state, _Sender, _Receiver>;
      using __op_t =
        __facade::__state_op_t<_Receiver, connect_result_t, __child_t<_Sender>, __child_rcvr_t>;
      using __storage_t = __storage_for_completion_signatures<
        __facade::__completions_of_t<__algo, __child_op, _Sender, _Receiver>>;

      constexpr explicit __state(_Sender&& __sndr, _Receiver&& __rcvr)
        : __rcvr_(static_cast<_Receiver&&>(__rcvr))
        , __ctx_(STDEXEC::__get<1>(__facade::__get_data(static_cast<_Sender&&>(__sndr))),
                 STDEXEC::__get<2>(__facade::__get_data(static_cast<_Sender&&>(__sndr))))
        , __op_(__facade::__make_state_op<_Receiver>(
            STDEXEC::connect,
            std::invoke(STDEXEC::__get<0>(__facade::__get_data(static_cast<_Sender&&>(__sndr))),
                        __ctx_),
            __child_rcvr_t{this}))
      {}

      STDEXEC_IMMOVABLE(__state);

      _Receiver                 __rcvr_;
      inplace_stop_source       __source_{};
      __storage_t               __storage_{};
      ::exec::io_uring::context __ctx_;
      __op_t                    __op_;
    };

    struct __algo : __facade::__defaults
    {
      template <class _Sender, class... _Env>
      STDEXEC_ATTRIBUTE(always_inline)
      static constexpr auto __nested_sender(__child_op, _Sender const &, _Env const &...) noexcept
        -> __mtype<__child_t<_Sender>>
      {
        return {};
      }

      using __facade::__defaults::__nested_sender;

      // (See __facade::__state_type_t.)
      template <class _Sender, class _Receiver>
      using __state_type = __state<_Sender, _Receiver>;

      template <class _Sender, class _Receiver>
      static constexpr auto
      __get_state(_Sender&& __sndr, _Receiver __rcvr) -> __state<_Sender, _Receiver>
      {
        return __state<_Sender, _Receiver>(static_cast<_Sender&&>(__sndr),
                                           static_cast<_Receiver&&>(__rcvr));
      }

      template <class _State, class _Children>
      static constexpr auto __start(_State& __state, _Children&) noexcept
      {
        using __rcvr_t    = decltype(__state.__rcvr_);
        using __storage_t = _State::__storage_t;
        using __start_t   = decltype(__facade::__start_nested<__child_op>(__state.__op_));
        using __complete_t =
          __completion_storage::__completion_token_t<typename __storage_t::completion_signatures,
                                                     __rcvr_t>;
        using __result_t =
          __facade::__token_t<__rcvr_t, __facade::__union_t<__start_t, __complete_t>>;
        if constexpr (!__facade::__walking_receiver<__rcvr_t>)
        {
          (void) __facade::__start_nested<__child_op>(__state.__op_);
          std::invoke(typename _State::__runner_t{}, __state.__ctx_, __state.__source_.get_token());
          (void) static_cast<__storage_t&&>(__state.__storage_).complete(__state.__rcvr_);
        }
        return __result_t(__facade::__token<__complete_t>(__state.__rcvr_));
      }

      // The operation completed: store its completion, and stop running the context.
      template <class _State, class _Tag, class... _Args>
      static constexpr auto
      __complete(__child_op, _State& __state, _Tag __tag, _Args&&... __args) noexcept
      {
        if constexpr (!__facade::__walking_receiver<decltype(__state.__rcvr_)>)
        {
          __state.__storage_.arrive(__tag, static_cast<_Args&&>(__args)...);
          __state.__source_.request_stop();
        }
        return __facade::__token<__facade::__effects<>>(__state.__rcvr_);
      }
    };

    template <runner Runner>
    struct t
    {
      using runner_type_ = Runner;

      template <factory F>
      constexpr ::STDEXEC::sender auto
      operator()(F f, std::uint32_t const entries, ::io_uring_params const & params) const
        noexcept(std::is_nothrow_move_constructible_v<F>)
      {
        return __facade::__sender{
          t(),
          __tuple<F, std::uint32_t, ::io_uring_params>{std::move(f), entries, params}
        };
      }
    };
  }  // namespace detail::run

  using run_blocking_t = detail::run::t<detail::run::run_runner>;
  inline constexpr run_blocking_t run_blocking;

  using run_polled_t = detail::run::t<detail::run::poll_runner>;
  inline constexpr run_polled_t run_polled;
}  // namespace experimental::execution::io_uring

namespace exec = experimental::execution;

namespace STDEXEC
{
  template <class _Runner>
  struct __facade::__algorithm<exec::io_uring::detail::run::t<_Runner>>
    : exec::io_uring::detail::run::__algo
  {};
}  // namespace STDEXEC

#  include "../../stdexec/__detail/__epilogue.hpp"

#endif  // if __has_include(<linux/io_uring.h>)
