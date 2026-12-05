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

#include "../stdexec/__detail/__sender_facade.hpp"
#include "../stdexec/execution.hpp"

#include <cstddef>
#include <exception>
#include <functional>
#include <type_traits>

#include "../stdexec/__detail/__prologue.hpp"

namespace experimental::execution
{
  namespace detail::started_by
  {
    // The base class of started_by's operation state when none is given
    struct default_base
    {};
  }  // namespace detail::started_by

  template <STDEXEC::__valid_completion_signatures _Signatures,
            class _Base = detail::started_by::default_base>
    requires std::is_class_v<_Base> && (!std::is_final_v<_Base>)
  struct started_by_t;

  namespace detail::started_by
  {
    using namespace STDEXEC;

    template <class _Base, class... _Args>
    struct BASE_MUST_BE_CONSTRUCTIBLE_FROM
    {};

    template <class _Initiation, class _Operation>
    struct INITIATION_MUST_BE_INVOCABLE_WITH_OPERATION_STATE
    {};

    // The base of the operation state: _Base, and a member function complete(_Tag,
    // _Args&&...) for each completion signature _Tag(_Args...), which _Derived implements
    // with __complete. (So a _Base can declare them virtual, and complete the operation
    // through a _Base&.)
    //
    // complete is constexpr unless _Base is polymorphic. Then complete can be virtual, and
    // Clang instantiates a constexpr virtual function along with its class, which is while
    // _Derived, which complete casts to, is incomplete.
    template <class _Derived, class _Base, bool _Polymorphic, class... _Signatures>
    struct __op_base_node;

    // Does _Base declare (or inherit) a member named complete? (Then naming it in a class
    // derived from both it and __complete_probe is ambiguous.)
    struct __complete_probe
    {
      void complete();
    };

    template <class _Base>
    struct __complete_probe_of
      : _Base
      , __complete_probe
    {};

    template <class _Base>
    concept __declares_complete = !requires { &__complete_probe_of<_Base>::complete; };

    // The end of the chain: _Base, and the name complete for the nodes to bring into scope.
    // That is _Base's, if it has one (which the nodes' complete must not hide: _Base can
    // declare a virtual complete for each signature), and otherwise one that cannot be
    // called.
    template <class _Derived, class _Base, bool _Polymorphic>
    struct __op_base_node<_Derived, _Base, _Polymorphic> : _Base
    {
      __op_base_node() = default;

      using _Base::_Base;

      template <class... _Args>
        requires(sizeof...(_Args) != 0) && (!std::is_abstract_v<_Base>)
             && std::is_constructible_v<_Base, _Args...>
      constexpr explicit __op_base_node(_Args&&... __args)
        noexcept(std::is_nothrow_constructible_v<_Base, _Args...>)
        : _Base(static_cast<_Args&&>(__args)...)
      {}

      struct __no_completion;
      void complete(__no_completion) = delete;
    };

    template <class _Derived, class _Base, bool _Polymorphic>
      requires __declares_complete<_Base>
    struct __op_base_node<_Derived, _Base, _Polymorphic> : _Base
    {
      __op_base_node() = default;

      using _Base::_Base;

      template <class... _Args>
        requires(sizeof...(_Args) != 0) && (!std::is_abstract_v<_Base>)
             && std::is_constructible_v<_Base, _Args...>
      constexpr explicit __op_base_node(_Args&&... __args)
        noexcept(std::is_nothrow_constructible_v<_Base, _Args...>)
        : _Base(static_cast<_Args&&>(__args)...)
      {}

      using _Base::complete;
    };

    // complete for a signature, and (brought into scope) for those after it
#define STDEXEC_STARTED_BY_NODE(_POLYMORPHIC, _CONSTEXPR)                                       \
    template <class _Derived, class _Base, class _Tag, class... _Args, class... _Rest>            \
    struct __op_base_node<_Derived, _Base, _POLYMORPHIC, _Tag(_Args...), _Rest...>                \
      : __op_base_node<_Derived, _Base, _POLYMORPHIC, _Rest...>                                   \
    {                                                                                             \
      using __base_t = __op_base_node<_Derived, _Base, _POLYMORPHIC, _Rest...>;                   \
      using __base_t::__base_t;                                                                   \
      using __base_t::complete;                                                                   \
                                                                                                  \
      _CONSTEXPR void complete(_Tag __tag, _Args&&... __args) noexcept                            \
      {                                                                                           \
        static_cast<_Derived&>(*this).__complete(__tag, static_cast<_Args&&>(__args)...);         \
      }                                                                                           \
    }

    STDEXEC_STARTED_BY_NODE(false, constexpr);
    STDEXEC_STARTED_BY_NODE(true, );

#undef STDEXEC_STARTED_BY_NODE

    template <class _Derived, class _Base, class _Signatures>
    struct __op_base_of;

    template <class _Derived, class _Base, class... _Signatures>
    struct __op_base_of<_Derived, _Base, completion_signatures<_Signatures...>>
    {
      using __t = __op_base_node<_Derived, _Base, std::is_polymorphic_v<_Base>, _Signatures...>;
    };

    template <class _Derived, class _Base, class _Signatures>
    using __op_base = __op_base_of<_Derived, _Base, _Signatures>::__t;

    // A class derived from __op_base that implements complete, to ask whether the
    // operation's base can be made from the sender's arguments: _Base must be constructible
    // from them, and nothing that _Base declares pure virtual may remain unimplemented.
    template <class _Signatures, class _Base>
    struct __op_base_probe : __op_base<__op_base_probe<_Signatures, _Base>, _Base, _Signatures>
    {
      using __base_t = __op_base<__op_base_probe, _Base, _Signatures>;
      using __base_t::__base_t;

      template <class _Tag, class... _Args>
      constexpr void __complete(_Tag, _Args&&...) noexcept
      {}
    };

    // The key of the operation that the initiation starts, which the user's code completes
    // later, with complete, from wherever it likes
    struct __initiation
    {};

    // That operation as the facade sees it: it completes as the signatures say. Nothing says
    // where. It is known only by its type.
    template <class _Signatures>
    struct __initiation_sender
    {
      using sender_concept        = sender_tag;
      using completion_signatures = _Signatures;
    };

    struct __algo;

    template <class _Sender, class _Receiver>
    struct __op;

    template <class _Sender>
    using __tag_of_t = __decay_t<_Sender>::__tag_t;

    template <class _Sender>
    using __signatures_of_t = __tag_of_t<_Sender>::__signatures_t;

    template <class _Sender>
    using __base_of_t = __tag_of_t<_Sender>::__base_t;

    template <class _Sender>
    using __data_t = __decay_t<__facade::__data_of_t<_Sender>>;

    // The initiation, and the arguments from which the operation's base is constructed,
    // with the sender's value category
    template <class _Sender>
    using __initiation_t = __decay_t<decltype(STDEXEC::__get<0>(__declval<__data_t<_Sender>>()))>;

    template <class _Sender, std::size_t _Idx>
    using __base_arg_t = decltype(STDEXEC::__get<_Idx + 1>(
      __declval<__facade::__data_of_t<_Sender>>()));

    template <class _Sender>
    inline constexpr std::size_t __nbr_base_args_v = __tuple_size_v<__data_t<_Sender>> - 1;

    template <class _Sender, class = __make_indices<__nbr_base_args_v<_Sender>>>
    struct __base_args;

    template <class _Sender, std::size_t... _Is>
    struct __base_args<_Sender, __indices<_Is...>>
    {
      using __probe_t = __op_base_probe<__signatures_of_t<_Sender>, __base_of_t<_Sender>>;

      static constexpr bool __constructible =
        std::is_constructible_v<__probe_t, __base_arg_t<_Sender, _Is>...>;

      static constexpr bool __nothrow =
        std::is_nothrow_constructible_v<__probe_t, __base_arg_t<_Sender, _Is>...>;

      using __error_t =
        BASE_MUST_BE_CONSTRUCTIBLE_FROM<__base_of_t<_Sender>, __base_arg_t<_Sender, _Is>...>;
    };

    // The state that the facade keeps in the operation. The operation, which derives from
    // the facade's, sets __self_ to point at itself, and the initiation is invoked with
    // *__self_.
    template <class _Sender, class _Receiver>
    struct __state
    {
      using __op_t         = __op<_Sender, _Receiver>;
      using __initiation_t = started_by::__initiation_t<_Sender>;

      static constexpr bool __nothrow_v = __nothrow_constructible_from<
        __initiation_t,
        decltype(STDEXEC::__get<0>(__declval<__facade::__data_of_t<_Sender>>()))>;

      _Receiver      __rcvr_;
      __initiation_t __init_;
      __op_t*        __self_ = nullptr;
    };

    // started_by<Signatures, Base>(init, args...): when the operation starts, init is invoked
    // with the operation state, which derives from Base (constructed from args...) and has a
    // member function complete for each of the signatures. init starts something that later
    // completes the operation with one of them. If invoking init throws, the operation
    // completes with the exception instead.
    struct __algo : __facade::__defaults
    {
      // The operation is started_by's own (see __op), which the sender's connect makes. A
      // sender that loses that connect, as when a domain re-tags facade senders, cannot be
      // connected, rather than connected without it.
      static constexpr bool __supports_connect = false;

      template <class _Sender, class... _Env>
      STDEXEC_ATTRIBUTE(always_inline)
      static constexpr auto __nested_sender(__initiation, _Sender const &, _Env const &...) noexcept
        -> __mtype<__initiation_sender<__signatures_of_t<_Sender>>>
      {
        return {};
      }

      using __facade::__defaults::__nested_sender;

      // (See __facade::__state_type_t.)
      template <class _Sender, class _Receiver>
      using __state_type = __state<_Sender, _Receiver>;

      template <class _Sender, class _Receiver>
      static constexpr auto __get_state(_Sender&& __sndr, _Receiver __rcvr)
        noexcept(__state<_Sender, _Receiver>::__nothrow_v) -> __state<_Sender, _Receiver>
      {
        return __state<_Sender, _Receiver>{static_cast<_Receiver&&>(__rcvr),
                                           STDEXEC::__get<0>(
                                             __facade::__get_data(static_cast<_Sender&&>(__sndr)))};
      }

      template <class _State, class _Children>
      static constexpr auto __start(_State& __state, _Children&) noexcept
      {
        using __op_t         = _State::__op_t;
        using __initiation_t = _State::__initiation_t;
        using __rcvr_t       = decltype(__state.__rcvr_);
        using __starts_t     = __facade::__effects<__facade::__starts<__initiation>>;
        using __error_t      = __facade::__effects<set_error_t(std::exception_ptr)>;
        using __result_t =
          __facade::__token_t<__rcvr_t, __facade::__union_t<__starts_t, __error_t>>;

        if constexpr (__same_as<__rcvr_t, __facade::__no_env_receiver>)
        {
          // Without an environment, the operation's type is unknown, so whether invoking the
          // initiation can throw is too: conservatively, it can.
          return __result_t(__facade::__token<__starts_t>(__state.__rcvr_));
        }
        else if constexpr (__facade::__walking_receiver<__rcvr_t>)
        {
          // The operation's type here has an archetype for its receiver. connect checks the
          // real one against it (see __op).
          using __sender_t = __op_t::__sender_t;
          using __args_t   = __base_args<__sender_t>;
          if constexpr (!__args_t::__constructible)
          {
            return __facade::__type_error(
              __mexception<typename __args_t::__error_t, _WITH_SENDER_<__sender_t>>());
          }
          else if constexpr (!std::is_invocable_v<__initiation_t, __op_t&>)
          {
            return __facade::__type_error(
              __mexception<
                INITIATION_MUST_BE_INVOCABLE_WITH_OPERATION_STATE<__initiation_t, __op_t>,
                _WITH_SENDER_<__sender_t>>());
          }
          else if constexpr (std::is_nothrow_invocable_v<__initiation_t, __op_t&>)
          {
            return __facade::__token<__starts_t>(__state.__rcvr_);
          }
          else
          {
            return __result_t(__facade::__token<__starts_t>(__state.__rcvr_));
          }
        }
        else
        {
          // (The token is made first: invoking the initiation can complete the operation, and
          // so end the lifetime of the state.)
          auto __starts = __facade::__token<__starts_t>(__state.__rcvr_);
          if constexpr (std::is_nothrow_invocable_v<__initiation_t, __op_t&>)
          {
            std::invoke(static_cast<__initiation_t&&>(__state.__init_), *__state.__self_);
            return __starts;
          }
          else
          {
            STDEXEC_TRY
            {
              std::invoke(static_cast<__initiation_t&&>(__state.__init_), *__state.__self_);
              return __result_t(__starts);
            }
            STDEXEC_CATCH_ALL
            {
              return __result_t(
                __facade::__send(__state.__rcvr_, set_error, std::current_exception()));
            }
          }
        }
      }
    };

    // The operation state: the facade's, and the base that P4394 specifies, which the
    // initiation is invoked with
    template <class _Sender, class _Receiver>
    struct __op
      : __op_base<__op<_Sender, _Receiver>, __base_of_t<_Sender>, __signatures_of_t<_Sender>>
      , __facade::__opstate<__algo, _Sender, _Receiver>
    {
      using __sender_t = _Sender;
      using __base_t =
        __op_base<__op<_Sender, _Receiver>, __base_of_t<_Sender>, __signatures_of_t<_Sender>>;
      using __opstate_t = __facade::__opstate<__algo, _Sender, _Receiver>;
      using __state_t   = __state<_Sender, _Receiver>;
      using __rcvr_t = __facade::__receiver_t<__algo, __initiation, __state_t, _Sender, _Receiver>;
      using __args_t = __base_args<_Sender>;

      using operation_state_concept = operation_state_tag;
      using __opstate_t::start;

      static constexpr bool __nothrow_v = __args_t::__nothrow && __opstate_t::__nothrow_v;

      constexpr explicit __op(_Sender&& __sndr, _Receiver __rcvr) noexcept(__nothrow_v)
        : __op(static_cast<_Sender&&>(__sndr),
               static_cast<_Receiver&&>(__rcvr),
               __make_indices<__nbr_base_args_v<_Sender>>())
      {}

      STDEXEC_IMMOVABLE(__op);

      // Completes the operation through the facade's receiver for the initiation's operation
      template <class _Tag, class... _Args>
      constexpr void __complete(_Tag __tag, _Args&&... __args) noexcept
      {
        __tag(__rcvr_t{&this->__state_}, static_cast<_Args&&>(__args)...);
      }

     private:
      template <std::size_t... _Is>
      constexpr explicit __op(_Sender&& __sndr, _Receiver&& __rcvr, __indices<_Is...>)
        noexcept(__nothrow_v)
        // (Each part of the sender is moved only once: the base takes the arguments, and the
        // facade's state the initiation.)
        : __base_t(STDEXEC::__get<_Is + 1>(__facade::__get_data(static_cast<_Sender&&>(__sndr)))...)
        , __opstate_t(static_cast<_Sender&&>(__sndr), static_cast<_Receiver&&>(__rcvr))
      {
        using __initiation_t = __state_t::__initiation_t;
        using __archetype_t  = __op<_Sender, __receiver_archetype<env_of_t<_Receiver>>>;
        static_assert(std::is_invocable_v<__initiation_t, __op&>,
                      "exec::started_by: the initiation cannot be invoked with the operation");
        static_assert(std::is_nothrow_invocable_v<__initiation_t, __op&>
                        == std::is_nothrow_invocable_v<__initiation_t, __archetype_t&>,
                      "exec::started_by: whether invoking the initiation can throw must not "
                      "depend on the receiver (the completion signatures, which say whether "
                      "the operation can complete with an exception_ptr, depend only on "
                      "the environment)");
        this->__state_.__self_ = this;
      }
    };

    // The sender, whose connect makes the operation above
    template <class _Tag, class _Data>
    struct __sender : __facade::__sender<_Tag, _Data>
    {
      using __facade_sender_t = __facade::__sender<_Tag, _Data>;

      template <class _Self, class _Receiver>
      using __op_t = __op<__copy_cvref_t<_Self, __facade_sender_t>, _Receiver>;

      template <class _Self, receiver _Receiver>
        requires sender_in<__copy_cvref_t<_Self, __facade_sender_t>, env_of_t<_Receiver>>
      [[nodiscard]]
      constexpr auto STDEXEC_EXPLICIT_THIS_BEGIN(connect)(this _Self&& __self, _Receiver __rcvr)
        noexcept(__op_t<_Self, _Receiver>::__nothrow_v) -> __op_t<_Self, _Receiver>
      {
        return __op_t<_Self, _Receiver>(STDEXEC::__c_upcast<__facade_sender_t>(
                                          static_cast<_Self&&>(__self)),
                                        static_cast<_Receiver&&>(__rcvr));
      }
      STDEXEC_EXPLICIT_THIS_END(connect)
    };
  }  // namespace detail::started_by

  // started_by<Signatures, Base>(init, args...) (P4394)
  template <STDEXEC::__valid_completion_signatures _Signatures, class _Base>
    requires std::is_class_v<_Base> && (!std::is_final_v<_Base>)
  struct started_by_t
  {
    using __signatures_t = _Signatures;
    using __base_t       = _Base;

    template <STDEXEC::__movable_value _Initiation, STDEXEC::__movable_value... _Args>
    [[nodiscard]]
    constexpr auto operator()(_Initiation&& __init, _Args&&... __args) const
      noexcept(STDEXEC::__nothrow_decay_copyable<_Initiation, _Args...>)
    {
      using __data_t =
        STDEXEC::__tuple<STDEXEC::__decay_t<_Initiation>, STDEXEC::__decay_t<_Args>...>;
      return detail::started_by::__sender<started_by_t, __data_t>{
        {started_by_t(),
         __data_t{static_cast<_Initiation&&>(__init), static_cast<_Args&&>(__args)...}}
      };
    }
  };

  template <STDEXEC::__valid_completion_signatures _Signatures,
            class _Base = detail::started_by::default_base>
    requires std::is_class_v<_Base> && (!std::is_final_v<_Base>)
  inline constexpr started_by_t<_Signatures, _Base> started_by{};
}  // namespace experimental::execution

namespace exec = experimental::execution;

namespace STDEXEC
{
  template <class _Signatures, class _Base>
  struct __facade::__algorithm<exec::started_by_t<_Signatures, _Base>>
    : exec::detail::started_by::__algo
  {};
}  // namespace STDEXEC

#include "../stdexec/__detail/__epilogue.hpp"
