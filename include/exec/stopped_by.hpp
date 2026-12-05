/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Robert Leahy. All rights reserved.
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

#include "../stdexec/__detail/__optional.hpp"
#include "../stdexec/__detail/__sender_facade.hpp"
#include "../stdexec/__detail/__storage_for_completion_signatures.hpp"
#include "../stdexec/execution.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

#include "../stdexec/__detail/__prologue.hpp"

namespace experimental::execution
{
  struct stopped_by_t;

  namespace detail::stopped_by
  {
    using namespace STDEXEC;

    // The classifier when none is given
    struct no_classifier
    {};

    template <class _Factory, class _Operation>
    struct STOP_FACTORY_MUST_BE_NOTHROW_INVOCABLE
    {};

    template <class _StopSender, class _Env>
    struct STOP_FACTORY_MUST_RETURN_A_SENDER_IN
    {};

    template <class _StopSender, class _Env>
    struct STOP_SENDER_MUST_BE_NOTHROW_CONNECTABLE
    {};

    template <class _StopSender, class _Signatures>
    struct STOP_SENDER_MUST_SEND_EXACTLY_NULLARY_SET_VALUE
    {};

    template <class _Classifier, class _Tag, class... _Args>
    struct CLASSIFIER_MUST_BE_NOTHROW_INVOCABLE_FOR_EACH_COMPLETION
    {};

    // The key of the stop operation, which the stop factory's sender is connected to, and
    // which is started when stop is requested
    struct __stop_op
    {};

    struct __algo;

    template <class _Sender>
    using __data_t = __decay_t<__facade::__data_of_t<_Sender>>;

    template <class _Sender>
    using __factory_t = __decay_t<decltype(STDEXEC::__get<0>(__declval<__data_t<_Sender>&>()))>;

    template <class _Sender>
    using __classifier_t = __decay_t<decltype(STDEXEC::__get<1>(__declval<__data_t<_Sender>&>()))>;

    template <class _Sender>
    inline constexpr bool __has_classifier_v = !__same_as<__classifier_t<_Sender>, no_classifier>;

    // Can the classifier classify the completion _Tag(_Args...)? (set_stopped is never
    // classified.)
    template <class _Classifier, class _Tag, class... _Args>
    inline constexpr bool __classifies_v =
      __same_as<_Tag, set_stopped_t>
      || std::is_nothrow_invocable_r_v<
        bool,
        _Classifier&&,
        _Tag,
        std::add_lvalue_reference_t<std::add_const_t<std::remove_reference_t<_Args>>>...>;

    // The completions that the operation may store: the child's, and set_stopped_t() if
    // a classifier can turn a completion into one
    template <class _Sender, class _ChildSignatures>
    using __stored_signatures_t = __if_c<
      __has_classifier_v<_Sender>,
      __concat_completion_signatures_t<_ChildSignatures, completion_signatures<set_stopped_t()>>,
      _ChildSignatures>;

    // The child's operation, connected to an archetype of the receiver that the facade
    // connects it to, in the environment _Env: the stop factory is checked against it (as
    // P4390's check-types does), and the walk asks the sender that it returns for its
    // completions.
    template <class _Sender, class _Env>
    using __archetype_child_op_t =
      connect_result_t<__facade::__nth_child_of_t<_Sender, 0>,
                       __facade::__nested_receiver_archetype<__facade::__env_t<
                         __facade::__algorithm<typename __decay_t<_Sender>::__tag_t>,
                         __facade::__child<0>,
                         _Sender,
                         _Env>>>;

    template <class _Sender, class _Env>
    using __archetype_stop_sender_t =
      std::invoke_result_t<__factory_t<_Sender>, __archetype_child_op_t<_Sender, _Env>&>;

    // The state when the receiver's stop token cannot be stopped: the child's operation,
    // whose completions are forwarded
    template <class _Sender, class _Receiver>
    struct __transparent_state
    {
      using __child_rcvr_t = __facade::
        __receiver_t<__algo, __facade::__child<0>, __transparent_state, _Sender, _Receiver>;
      using __child_op_t = __facade::__state_op_t<_Receiver,
                                                  connect_result_t,
                                                  __facade::__nth_child_of_t<_Sender, 0>,
                                                  __child_rcvr_t>;

      static constexpr bool __transparent = true;

      static constexpr bool __nothrow_v =
        __nothrow_connectable<__facade::__nth_child_of_t<_Sender, 0>, __child_rcvr_t>;

      constexpr explicit __transparent_state(_Sender&& __sndr, _Receiver&& __rcvr)
        noexcept(__nothrow_v)
        : __rcvr_(static_cast<_Receiver&&>(__rcvr))
        , __op_(__facade::__make_state_op<_Receiver>(STDEXEC::connect,
                                                     __facade::__get_child<0>(
                                                       static_cast<_Sender&&>(__sndr)),
                                                     __child_rcvr_t{this}))
      {}

      STDEXEC_IMMOVABLE(__transparent_state);

      _Receiver    __rcvr_;
      __child_op_t __op_;
    };

    // The state otherwise (and in the walk without an environment, which conservatively
    // assumes the receiver's stop token can be stopped). It follows P4390's
    // stopped-by-state.
    template <class _Sender, class _Receiver>
    struct __state
    {
      using __sender_t     = _Sender;
      using __child_t      = __facade::__nth_child_of_t<_Sender, 0>;
      using __factory_t    = stopped_by::__factory_t<_Sender>;
      using __classifier_t = stopped_by::__classifier_t<_Sender>;
      using __child_rcvr_t =
        __facade::__receiver_t<__algo, __facade::__child<0>, __state, _Sender, _Receiver>;
      using __stop_rcvr_t = __facade::__receiver_t<__algo, __stop_op, __state, _Sender, _Receiver>;
      using __child_op_t =
        __facade::__state_op_t<_Receiver, connect_result_t, __child_t, __child_rcvr_t>;

      // The stop operation (a placeholder in the walk, which does not invoke the factory with
      // the child's operation, as that is a placeholder too)
      struct __stop_op_lazy
      {
        using __t =
          connect_result_t<std::invoke_result_t<__factory_t, __child_op_t&>, __stop_rcvr_t>;
      };
      using __stop_op_t =
        __facade::__lazy_state_ops_t<_Receiver, __stop_op_lazy, __facade::__walk_op>;

      using __storage_t = __storage_for_completion_signatures<__stored_signatures_t<
        _Sender,
        __facade::__completions_of_t<__algo, __facade::__child<0>, _Sender, _Receiver>>>;

      // Requests stop: unless the operation has already been claimed for completion, starts
      // the stop operation
      struct __on_stop_request
      {
        constexpr void operator()() noexcept
        {
          __state_->__request_stop();
        }

        __state* __state_;
      };

      using __stop_token_t    = stop_token_of_t<env_of_t<_Receiver>>;
      using __stop_callback_t = stop_callback_for_t<__stop_token_t, __on_stop_request>;

      static constexpr bool __transparent = false;

      static constexpr bool __nothrow_v = __nothrow_move_constructible<__factory_t>
                                       && __nothrow_move_constructible<__classifier_t>
                                       && __nothrow_connectable<__child_t, __child_rcvr_t>;

      static consteval auto __walking() noexcept -> bool
      {
        return __facade::__walking_receiver<_Receiver>;
      }

      constexpr explicit __state(_Sender&& __sndr, _Receiver&& __rcvr) noexcept(__nothrow_v)
        : __rcvr_(static_cast<_Receiver&&>(__rcvr))
        , __factory_(STDEXEC::__get<0>(__facade::__get_data(static_cast<_Sender&&>(__sndr))))
        , __classifier_(STDEXEC::__get<1>(__facade::__get_data(static_cast<_Sender&&>(__sndr))))
        , __op_(__facade::__make_state_op<_Receiver>(STDEXEC::connect,
                                                     __facade::__get_child<0>(
                                                       static_cast<_Sender&&>(__sndr)),
                                                     __child_rcvr_t{this}))
      {
        if constexpr (!__walking())
        {
          // P4390 constrains connect on the stop factory, invoked with the child's real
          // operation. That is checked here: the walk checked it with an archetype.
          using __stop_sender_t = std::invoke_result_t<__factory_t, __child_op_t&>;
          static_assert(std::is_nothrow_invocable_v<__factory_t, __child_op_t&>,
                        "exec::stopped_by: the stop factory must be nothrow invocable with the "
                        "child's operation");
          static_assert(__nothrow_connectable<__stop_sender_t, __stop_rcvr_t>,
                        "exec::stopped_by: the stop factory's sender must be nothrow "
                        "connectable");
          static_assert(__same_as<completion_signatures_of_t<__stop_sender_t, env_of_t<_Receiver>>,
                                  completion_signatures<set_value_t()>>,
                        "exec::stopped_by: the stop factory's sender must complete only with "
                        "set_value_t()");
        }
      }

      STDEXEC_IMMOVABLE(__state);

      // Drops a reference. If it was the last, sends the stored completion. (The token is
      // that of what the storage can send, which it returns only in the walk.)
      constexpr auto __maybe_complete() noexcept
      {
        using __complete_t =
          __completion_storage::__completion_token_t<typename __storage_t::completion_signatures,
                                                     _Receiver>;
        using __result_t =
          __facade::__token_t<_Receiver, __facade::__union_t<__facade::__effects<>, __complete_t>>;
        // Each participant publishes its work before dropping its reference.
        if (__outstanding_.fetch_sub(1, std::memory_order_release) != 1)
        {
          return __result_t(__facade::__effects<>{});
        }
        // The last participant acquires those publications and delivers the stored
        // completion.
        std::atomic_thread_fence(std::memory_order_acquire);
        __stop_callback_.reset();
        (void) static_cast<__storage_t&&>(__storage_).complete(__rcvr_);
        return __result_t(__facade::__token<__complete_t>(__rcvr_));
      }

      constexpr void __request_stop() noexcept
      {
        if (__outstanding_.fetch_add(1, std::memory_order_relaxed) == 0)
        {
          // Completion has already been claimed. Destroying the callback synchronizes with
          // this invocation, so it is enough to return.
          return;
        }
        if constexpr (!__walking())
        {
          auto& __op = __stop_op_.__emplace_from(STDEXEC::connect,
                                                 std::invoke(static_cast<__factory_t&&>(__factory_),
                                                             __op_),
                                                 __stop_rcvr_t{this});
          (void) __facade::__start_nested<__stop_op>(__op);
        }
      }

      _Receiver __rcvr_;
      STDEXEC_ATTRIBUTE(no_unique_address) __factory_t __factory_;
      STDEXEC_ATTRIBUTE(no_unique_address) __classifier_t __classifier_;
      __optional<__stop_op_t>       __stop_op_{};
      __storage_t                   __storage_{};
      __optional<__stop_callback_t> __stop_callback_{};
      __child_op_t                  __op_;
      // One reference for start and one for the child operation. Requesting stop adds a
      // third for the stop operation. (The byte-sized counter is last, in the tail
      // padding, so that a compact child operation can make the state smaller.)
      std::atomic<std::uint8_t> __outstanding_{2};
    };

    template <class _Sender, class _Receiver>
    inline constexpr bool __transparent_v = !__same_as<_Receiver, __facade::__no_env_receiver>
                                         && unstoppable_token<stop_token_of_t<env_of_t<_Receiver>>>;

    // stopped_by(sndr, factory[, classifier]) (P4390): when stop is requested of the
    // operation, it connects and starts the sender that factory returns when invoked with
    // sndr's operation, and it completes once that sender and sndr have both completed,
    // with sndr's completion. classifier can say that a completion of sndr is the result of
    // stopping it, in which case the operation completes with set_stopped. If the
    // receiver's stop token cannot be stopped, it forwards sndr's completions.
    struct __algo : __facade::__defaults
    {
      // The child is connected in the state, so that the stop factory can be invoked with its
      // operation.
      static constexpr bool __connects_children = false;

      template <class _Sender, class _Env>
      STDEXEC_ATTRIBUTE(always_inline)
      static constexpr auto __nested_sender(__stop_op, _Sender const &, _Env const &) noexcept
        -> __mtype<__archetype_stop_sender_t<_Sender, _Env>>
      {
        return {};
      }

      using __facade::__defaults::__nested_sender;

      // (See __facade::__state_type_t.)
      template <class _Sender, class _Receiver>
      using __state_type = __if_c<__transparent_v<_Sender, _Receiver>,
                                  __transparent_state<_Sender, _Receiver>,
                                  __state<_Sender, _Receiver>>;

      template <class _Sender, class _Receiver>
      static constexpr auto __get_state(_Sender&& __sndr, _Receiver __rcvr)
        noexcept(__state_type<_Sender, _Receiver>::__nothrow_v) -> __state_type<_Sender, _Receiver>
      {
        return __state_type<_Sender, _Receiver>(static_cast<_Sender&&>(__sndr),
                                                static_cast<_Receiver&&>(__rcvr));
      }

      template <class _State, class _Children>
      static constexpr auto __start(_State& __state, _Children&) noexcept
      {
        if constexpr (_State::__transparent)
        {
          return __facade::__start_nested<__facade::__child<0>>(__state.__op_);
        }
        else
        {
          using __rcvr_t        = decltype(__state.__rcvr_);
          using __child_t       = _State::__child_t;
          using __factory_t     = _State::__factory_t;
          using __start_child_t = decltype(__facade::__start_nested<__facade::__child<0>>(
            __state.__op_));
          using __complete_t    = decltype(__state.__maybe_complete());
          using __start_stop_t  = __facade::__effects<__facade::__starts<__stop_op>>;
          if constexpr (__same_as<__rcvr_t, __facade::__no_env_receiver>)
          {
            // Without an environment, there is no stop operation to analyze.
            using __result_t =
              __facade::__token_t<__rcvr_t, __facade::__union_t<__start_child_t, __complete_t>>;
            return __result_t(__state.__maybe_complete());
          }
          else if constexpr (__facade::__walking_receiver<__rcvr_t>)
          {
            using __env_t    = env_of_t<__rcvr_t>;
            using __sender_t = __decay_t<typename _State::__sender_t>;
            using __op_t     = __archetype_child_op_t<__sender_t, __env_t>;
            if constexpr (!std::is_nothrow_invocable_v<__factory_t, __op_t&>)
            {
              return __facade::__type_error(
                __mexception<STOP_FACTORY_MUST_BE_NOTHROW_INVOCABLE<__factory_t, __op_t>,
                             _WITH_SENDER_<__child_t>>());
            }
            else
            {
              using __stop_sender_t = std::invoke_result_t<__factory_t, __op_t&>;
              using __stop_rcvr_t   = __facade::__nested_receiver_archetype<
                  __facade::__env_t<__algo, __stop_op, __sender_t, __env_t>>;
              if constexpr (!sender_in<__stop_sender_t, __env_t>)
              {
                return __facade::__type_error(
                  __mexception<STOP_FACTORY_MUST_RETURN_A_SENDER_IN<__stop_sender_t, __env_t>,
                               _WITH_SENDER_<__child_t>>());
              }
              else if constexpr (!__nothrow_connectable<__stop_sender_t, __stop_rcvr_t>)
              {
                return __facade::__type_error(
                  __mexception<STOP_SENDER_MUST_BE_NOTHROW_CONNECTABLE<__stop_sender_t, __env_t>,
                               _WITH_SENDER_<__child_t>>());
              }
              else if constexpr (!__same_as<completion_signatures_of_t<__stop_sender_t, __env_t>,
                                            completion_signatures<set_value_t()>>)
              {
                return __facade::__type_error(
                  __mexception<STOP_SENDER_MUST_SEND_EXACTLY_NULLARY_SET_VALUE<
                                 __stop_sender_t,
                                 completion_signatures_of_t<__stop_sender_t, __env_t>>,
                               _WITH_SENDER_<__child_t>>());
              }
              else
              {
                using __result_t = __facade::__token_t<
                  __rcvr_t,
                  __facade::__union_t<__start_child_t, __start_stop_t, __complete_t>>;
                return __result_t(__state.__maybe_complete());
              }
            }
          }
          else
          {
            using __result_t = __facade::__token_t<
              __rcvr_t,
              __facade::__union_t<__start_child_t, __start_stop_t, __complete_t>>;
            (void) __facade::__start_nested<__facade::__child<0>>(__state.__op_);
            // (A stop request that is already pending starts the stop operation now, once the
            // child's operation has started.)
            __state.__stop_callback_.emplace(STDEXEC::get_stop_token(
                                               STDEXEC::get_env(__state.__rcvr_)),
                                             typename _State::__on_stop_request{&__state});
            return __result_t(__state.__maybe_complete());
          }
        }
      }

      // The child completed
      template <class _State, class _Tag, class... _Args>
      static constexpr auto
      __complete(__facade::__child<0>, _State& __state, _Tag __tag, _Args&&... __args) noexcept
      {
        if constexpr (_State::__transparent)
        {
          return __facade::__send(__state.__rcvr_, __tag, static_cast<_Args&&>(__args)...);
        }
        else
        {
          using __classifier_t      = _State::__classifier_t;
          constexpr bool __classify = !__same_as<__classifier_t, no_classifier>
                                   && !__same_as<_Tag, set_stopped_t>;
          // Without an environment the child's completions can be conservative (as
          // started_by's are: it may say that it can send an exception_ptr), so the classifier
          // is checked against them only in an environment. (Without one, its completions
          // already include set_stopped_t().)
          constexpr bool __no_env =
            __same_as<decltype(__state.__rcvr_), __facade::__no_env_receiver>;
          if constexpr (__classify && !__no_env && !__classifies_v<__classifier_t, _Tag, _Args...>)
          {
            return __facade::__type_error(
              __mexception<CLASSIFIER_MUST_BE_NOTHROW_INVOCABLE_FOR_EACH_COMPLETION<__classifier_t,
                                                                                    _Tag,
                                                                                    _Args...>,
                           _WITH_SENDER_<typename _State::__child_t>>());
          }
          else
          {
            using __send_t =
              decltype(__facade::__send(__state.__rcvr_, __tag, static_cast<_Args&&>(__args)...));
            using __complete_t = decltype(__state.__maybe_complete());
            using __result_t   = __facade::__token_t<decltype(__state.__rcvr_),
                                                     __facade::__union_t<__send_t, __complete_t>>;
            if constexpr (__classify && __classifies_v<__classifier_t, _Tag, _Args...>)
            {
              if (std::invoke(static_cast<__classifier_t&&>(__state.__classifier_),
                              _Tag{},
                              std::as_const(__args)...))
              {
                __state.__storage_.arrive(set_stopped);
                return __result_t(__state.__maybe_complete());
              }
            }

            if (__state.__outstanding_.load(std::memory_order_relaxed) == 1)
            {
              // Usually no stop was requested. Retire the callback and, after checking that
              // it did not race with this, forward the completion without storing it.
              std::atomic_thread_fence(std::memory_order_acquire);
              __state.__stop_callback_.reset();
              if (__state.__outstanding_.load(std::memory_order_acquire) == 1)
              {
                return __result_t(
                  __facade::__send(__state.__rcvr_, __tag, static_cast<_Args&&>(__args)...));
              }
            }

            __state.__storage_.arrive(__tag, static_cast<_Args&&>(__args)...);
            return __result_t(__state.__maybe_complete());
          }
        }
      }

      // The stop operation completed
      template <class _State>
      static constexpr auto __complete(__stop_op, _State& __state, set_value_t) noexcept
      {
        __state.__stop_op_.reset();
        return __state.__maybe_complete();
      }
    };
  }  // namespace detail::stopped_by

  struct stopped_by_t
  {
    template <STDEXEC::sender          _Sender,
              STDEXEC::__movable_value _Factory,
              STDEXEC::__movable_value _Classifier>
    [[nodiscard]]
    constexpr auto
    operator()(_Sender&& __sndr, _Factory&& __factory, _Classifier&& __classifier) const
      noexcept(STDEXEC::__nothrow_decay_copyable<_Sender, _Factory, _Classifier>)
    {
      using __data_t =
        STDEXEC::__tuple<STDEXEC::__decay_t<_Factory>, STDEXEC::__decay_t<_Classifier>>;
      return STDEXEC::__facade::__sender{
        stopped_by_t(),
        __data_t{static_cast<_Factory&&>(__factory), static_cast<_Classifier&&>(__classifier)},
        static_cast<_Sender&&>(__sndr)
      };
    }

    template <STDEXEC::sender _Sender, STDEXEC::__movable_value _Factory>
    [[nodiscard]]
    constexpr auto operator()(_Sender&& __sndr, _Factory&& __factory) const
      noexcept(STDEXEC::__nothrow_decay_copyable<_Sender, _Factory>)
    {
      return (*this)(static_cast<_Sender&&>(__sndr),
                     static_cast<_Factory&&>(__factory),
                     detail::stopped_by::no_classifier{});
    }

    template <STDEXEC::__movable_value _Factory>
    [[nodiscard]]
    constexpr auto
    operator()(_Factory&& __factory) const noexcept(STDEXEC::__nothrow_decay_copyable<_Factory>)
    {
      return STDEXEC::__closure(*this, static_cast<_Factory&&>(__factory));
    }

    template <STDEXEC::__movable_value _Factory, STDEXEC::__movable_value _Classifier>
      requires(!STDEXEC::sender<_Factory>)
    [[nodiscard]]
    constexpr auto operator()(_Factory&& __factory, _Classifier&& __classifier) const
      noexcept(STDEXEC::__nothrow_decay_copyable<_Factory, _Classifier>)
    {
      return STDEXEC::__closure(*this,
                                static_cast<_Factory&&>(__factory),
                                static_cast<_Classifier&&>(__classifier));
    }
  };

  inline constexpr stopped_by_t stopped_by{};
}  // namespace experimental::execution

namespace exec = experimental::execution;

namespace STDEXEC
{
  template <>
  struct __facade::__algorithm<exec::stopped_by_t> : exec::detail::stopped_by::__algo
  {};
}  // namespace STDEXEC

#include "../stdexec/__detail/__epilogue.hpp"
