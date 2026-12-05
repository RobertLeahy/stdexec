#include <exec/io_uring/context.hpp>

#include <linux/io_uring.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <list>
#include <optional>
#include <thread>
#include <utility>
#include <vector>
#include <exec/finally.hpp>
#include <exec/linux/safe_file_descriptor.hpp>
#include <exec/start_detached.hpp>
#include <exec/static_thread_pool.hpp>
#include <stdexec/execution.hpp>
#include <test_common/receivers.hpp>
#include <test_common/type_helpers.hpp>

#include <catch2/catch_all.hpp>

namespace {

using namespace exec;

TEST_CASE("IORING_OP_NOP can be submitted by directly forming a continuation "
  "and then polled", "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      CHECK(!source.get_token().stop_requested());
      source.request_stop();
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept
      override
    {
      FAIL("Unexpected big CQE");
    }
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQPOLL;
      retr.sq_thread_idle = 5000;
      return retr;
    }());
  const auto sqe = ctx.get_sqe();
  REQUIRE(sqe);
  std::memset(sqe, 0, sizeof(*sqe));
  sqe->opcode = IORING_OP_NOP;
  ctx.consume_sqe(continuation);
  CHECK(!continuation.source.get_token().stop_requested());
  ctx.poll(continuation.source.get_token());
  CHECK(continuation.source.get_token().stop_requested());
}

TEST_CASE("IORING_OP_NOP can be submitted by directly forming a continuation "
  "and then execution can be blocked until that operation completes",
  "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      CHECK(!source.get_token().stop_requested());
      source.request_stop();
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept
      override
    {
      FAIL("Unexpected big CQE");
    }
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  io_uring::context ctx(
    32,
    ::io_uring_params{});
  const auto sqe = ctx.get_sqe();
  REQUIRE(sqe);
  std::memset(sqe, 0, sizeof(*sqe));
  sqe->opcode = IORING_OP_NOP;
  ctx.consume_sqe(continuation);
  CHECK(!continuation.source.get_token().stop_requested());
  ctx.run(continuation.source.get_token());
  CHECK(continuation.source.get_token().stop_requested());
}

#if defined(IORING_SETUP_CQE_MIXED) && defined(IORING_NOP_CQE32) && \
  defined(IORING_CQE_F_32) && defined(IORING_CQE_F_SKIP)
TEST_CASE("Mixed CQE rings can consume a 32-byte completion followed by a "
  "normal completion", "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&& cqe) noexcept override
    {
      REQUIRE(small_completions < small_flags.size());
      small_flags[small_completions++] = cqe.flags;
      if (small_completions + big_completions == 2) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&& cqe) noexcept
      override
    {
      REQUIRE(big_completions < big_flags.size());
      big_flags[big_completions] = cqe.flags;
      big_cqes[big_completions] = cqe.big_cqe;
      ++big_completions;
      if (small_completions + big_completions == 2) {
        source.request_stop();
      }
    }
    std::array<std::uint32_t, 2> small_flags{};
    std::array<std::uint32_t, 2> big_flags{};
    std::array<std::array<std::uint64_t, 2>, 2> big_cqes{};
    std::size_t small_completions{0};
    std::size_t big_completions{0};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  constexpr std::uint64_t extra1 = 100;
  constexpr std::uint64_t extra2 = 200;
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_CQE_MIXED;
      return retr;
    }());
  {
    const auto sqe = ctx.get_sqe();
    REQUIRE(sqe);
    std::memset(sqe, 0, sizeof(*sqe));
    sqe->opcode = IORING_OP_NOP;
    sqe->nop_flags = IORING_NOP_CQE32;
    sqe->off = extra1;
    sqe->addr = extra2;
    ctx.consume_sqe(continuation);
  }
  {
    const auto sqe = ctx.get_sqe();
    REQUIRE(sqe);
    std::memset(sqe, 0, sizeof(*sqe));
    sqe->opcode = IORING_OP_NOP;
    ctx.consume_sqe(continuation);
  }
  ctx.run(continuation.source.get_token());
  CHECK(continuation.big_completions == 1);
  CHECK(continuation.small_completions == 1);
  CHECK(continuation.big_flags[0] & IORING_CQE_F_32);
  CHECK(!(continuation.small_flags[0] & IORING_CQE_F_32));
  CHECK(continuation.big_cqes[0][0] == extra1);
  CHECK(continuation.big_cqes[0][1] == extra2);
}

TEST_CASE("Mixed CQE rings ignore skip CQEs while draining overflow",
  "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      ++small_completions;
      if (small_completions + big_completions == expected) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&& cqe) noexcept
      override
    {
      CHECK(cqe.flags & IORING_CQE_F_32);
      ++big_completions;
      if (small_completions + big_completions == expected) {
        source.request_stop();
      }
    }
    std::size_t small_completions{0};
    std::size_t big_completions{0};
    std::size_t expected{8};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  io_uring::context ctx(
    8,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_CQE_MIXED | IORING_SETUP_CQSIZE;
      retr.cq_entries = 8;
      return retr;
    }());
  continuation.expected = ctx.completion_queue_entries();
  for (std::size_t i = 0; i != continuation.expected; ++i) {
    const auto sqe = ctx.get_sqe();
    REQUIRE(sqe);
    std::memset(sqe, 0, sizeof(*sqe));
    sqe->opcode = IORING_OP_NOP;
    if (i != 0) {
      sqe->nop_flags = IORING_NOP_CQE32;
    }
    ctx.consume_sqe(continuation);
  }
  ctx.run(continuation.source.get_token());
  CHECK(continuation.small_completions == 1);
  CHECK(continuation.big_completions == continuation.expected - 1);
}
#endif


#if defined(IORING_SETUP_SQE_MIXED) && defined(IOSQE_CQE_SKIP_SUCCESS)
TEST_CASE("wait_for_sqe(true) uses two SQE slots on an empty ring",
  "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      REQUIRE(outstanding);
      --outstanding;
      ++completions;
      if (!outstanding) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept override
    {
      FAIL("Unexpected big CQE");
    }
    std::size_t outstanding{0};
    std::size_t completions{0};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  io_uring::context ctx(
    8,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQE_MIXED;
      return retr;
    }());
  ::io_uring_sqe* big_sqe = nullptr;
  bool got_sqe = false;
  auto op = ::STDEXEC::connect(
    ctx.wait_for_sqe(true) | ::STDEXEC::then([&](::io_uring_sqe& sqe) noexcept {
      CHECK(!got_sqe);
      got_sqe = true;
      big_sqe = &sqe;
      std::memset(&sqe, 0, 2 * sizeof(sqe));
      sqe.opcode = IORING_OP_NOP128;
      ++continuation.outstanding;
      ctx.consume_sqe(continuation, true);
      const auto next_sqe = ctx.get_sqe();
      REQUIRE(next_sqe);
      CHECK(next_sqe == big_sqe + 2);
      std::memset(next_sqe, 0, sizeof(*next_sqe));
      next_sqe->opcode = IORING_OP_NOP;
      ++continuation.outstanding;
      ctx.consume_sqe(continuation);
    }),
    expect_void_receiver{});
  ::STDEXEC::start(op);
  CHECK(got_sqe);
  ctx.run(continuation.source.get_token());
  CHECK(continuation.source.stop_requested());
  CHECK(continuation.completions == 2);
}

TEST_CASE("wait_for_sqe(true) queues on a full SQ ring",
  "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      REQUIRE(outstanding);
      --outstanding;
      ++completions;
      if (!outstanding) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept override
    {
      FAIL("Unexpected big CQE");
    }
    std::size_t outstanding{0};
    std::size_t completions{0};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      FAIL("Unexpected completion");
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept override
    {
      FAIL("Unexpected big CQE");
    }
  } skipped;
  io_uring::context ctx(
    8,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQE_MIXED;
      return retr;
    }());
  for (;;) {
    const auto sqe = ctx.get_sqe();
    if (!sqe) {
      break;
    }
    std::memset(sqe, 0, sizeof(*sqe));
    sqe->opcode = IORING_OP_NOP;
    sqe->flags = IOSQE_CQE_SKIP_SUCCESS;
    ctx.consume_sqe(skipped);
  }
  bool got_sqe = false;
  auto op = ::STDEXEC::connect(
    ctx.wait_for_sqe(true) | ::STDEXEC::then([&](::io_uring_sqe& sqe) noexcept {
      CHECK(!got_sqe);
      got_sqe = true;
      std::memset(&sqe, 0, 2 * sizeof(sqe));
      sqe.opcode = IORING_OP_NOP128;
      ++continuation.outstanding;
      ctx.consume_sqe(continuation, true);
      const auto next_sqe = ctx.get_sqe();
      REQUIRE(next_sqe);
      CHECK(next_sqe == (&sqe + 2));
      std::memset(next_sqe, 0, sizeof(*next_sqe));
      next_sqe->opcode = IORING_OP_NOP;
      ++continuation.outstanding;
      ctx.consume_sqe(continuation);
    }),
    expect_void_receiver{});
  ::STDEXEC::start(op);
  CHECK(!got_sqe);
  ctx.run(continuation.source.get_token());
  CHECK(continuation.source.stop_requested());
  CHECK(got_sqe);
  CHECK(continuation.completions == 2);
}

TEST_CASE("wait_for_sqe(true) wraps to the first SQ slot when only the last "
  "SQ slot is free",
  "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      REQUIRE(outstanding);
      --outstanding;
      ++completions;
      if (!outstanding) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept override
    {
      FAIL("Unexpected big CQE");
    }
    std::size_t outstanding{0};
    std::size_t completions{0};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      FAIL("Unexpected completion");
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept override
    {
      FAIL("Unexpected big CQE");
    }
  } skipped;
  io_uring::context ctx(
    8,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQE_MIXED;
      return retr;
    }());
  const auto first = ctx.get_sqe();
  REQUIRE(first);
  std::memset(first, 0, sizeof(*first));
  first->opcode = IORING_OP_NOP;
  first->flags = IOSQE_CQE_SKIP_SUCCESS;
  ctx.consume_sqe(skipped);
  for (std::size_t i = 1; i != ctx.submission_queue_entries() - 1; ++i) {
    const auto sqe = ctx.get_sqe();
    REQUIRE(sqe);
    std::memset(sqe, 0, sizeof(*sqe));
    sqe->opcode = IORING_OP_NOP;
    sqe->flags = IOSQE_CQE_SKIP_SUCCESS;
    ctx.consume_sqe(skipped);
  }
  const auto pad = ctx.get_sqe();
  REQUIRE(pad);
  bool got_sqe = false;
  auto op = ::STDEXEC::connect(
    ctx.wait_for_sqe(true) | ::STDEXEC::then([&](::io_uring_sqe& sqe) noexcept {
      CHECK(!got_sqe);
      got_sqe = true;
      //  The stable property here is that the waiter receives the wrapped
      //  first slot rather than the last free slot. Once run() starts, the
      //  internal scheduler machinery may reuse the padding slot before we
      //  inspect it here.
      CHECK(&sqe == first);
      CHECK(&sqe != pad);
      std::memset(&sqe, 0, 2 * sizeof(sqe));
      sqe.opcode = IORING_OP_NOP128;
      ++continuation.outstanding;
      ctx.consume_sqe(continuation, true);
      const auto next_sqe = ctx.get_sqe();
      REQUIRE(next_sqe);
      CHECK(next_sqe == (&sqe + 2));
      std::memset(next_sqe, 0, sizeof(*next_sqe));
      next_sqe->opcode = IORING_OP_NOP;
      ++continuation.outstanding;
      ctx.consume_sqe(continuation);
    }),
    expect_void_receiver{});
  ::STDEXEC::start(op);
  CHECK(!got_sqe);
  ctx.run(continuation.source.get_token());
  CHECK(continuation.source.stop_requested());
  CHECK(got_sqe);
  CHECK(continuation.completions == 2);
}

TEST_CASE("syscall128() uses two SQE slots on an empty ring", "[io_uring]")
{
  ::STDEXEC::inplace_stop_source source;
  io_uring::context ctx(
    8,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQE_MIXED;
      return retr;
    }());
  ::io_uring_sqe* big_sqe = nullptr;
  bool completed = false;
  auto op = ::STDEXEC::connect(
    ctx.syscall128([&](::io_uring_sqe& sqe) noexcept {
      big_sqe = &sqe;
      std::memset(&sqe, 0, 2 * sizeof(sqe));
      sqe.opcode = IORING_OP_NOP128;
    }) |
    ::STDEXEC::then([&](auto&&...) noexcept {
      CHECK(!completed);
      completed = true;
      source.request_stop();
    }),
    expect_void_receiver{});
  ::STDEXEC::start(op);
  REQUIRE(big_sqe);
  const auto next_sqe = ctx.get_sqe();
  REQUIRE(next_sqe);
  CHECK(next_sqe == big_sqe + 2);
  ctx.run(source.get_token());
  CHECK(completed);
}
#endif

TEST_CASE("When the submission queue fills operations can wait for an SQE when "
  "the ring is polled", "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      CHECK(!source.get_token().stop_requested());
      REQUIRE(outstanding);
      REQUIRE(expected);
      --outstanding;
      if (!outstanding) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept
      override
    {
      FAIL("Unexpected big CQE");
    }
    std::size_t outstanding{0};
    std::size_t expected{0};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  bool got_sqe = false;
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQPOLL;
      retr.sq_thread_idle = 100;
      return retr;
    }());
  //  Wait for the kernel thread to go to sleep so we can fill the submission
  //  queue without the kernel draining it
  while (!ctx.needs_wakeup());
  for (;;) {
    const auto sqe = ctx.get_sqe();
    if (!sqe) {
      break;
    }
    ++continuation.expected;
    ++continuation.outstanding;
    std::memset(sqe, 0, sizeof(*sqe));
    sqe->opcode = IORING_OP_NOP;
    ctx.consume_sqe(continuation);
  }
  const auto sender =
    ctx.wait_for_sqe() |
    ::STDEXEC::then([&](::io_uring_sqe& sqe) noexcept {
      CHECK(!got_sqe);
      got_sqe = true;
      std::memset(&sqe, 0, sizeof(sqe));
      sqe.opcode = IORING_OP_NOP;
      ctx.consume_sqe(continuation);
    });
  auto op = ::STDEXEC::connect(
    sender,
    expect_void_receiver{});
  ++continuation.expected;
  ++continuation.outstanding;
  ::STDEXEC::start(op);
  CHECK(!got_sqe);
  CHECK(!continuation.source.get_token().stop_requested());
  ctx.poll(continuation.source.get_token());
  CHECK(continuation.source.get_token().stop_requested());
  CHECK(got_sqe);
}

TEST_CASE("When the submission queue fills operations can wait for an SQE when "
  "the ring is run in a blocking fashion", "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&&) noexcept override
    {
      CHECK(!source.get_token().stop_requested());
      REQUIRE(outstanding);
      REQUIRE(expected);
      --outstanding;
      if (!outstanding) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept
      override
    {
      FAIL("Unexpected big CQE");
    }
    std::size_t outstanding{0};
    std::size_t expected{0};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  bool got_sqe = false;
  io_uring::context ctx(32, ::io_uring_params{});
  for (;;) {
    const auto sqe = ctx.get_sqe();
    if (!sqe) {
      break;
    }
    ++continuation.expected;
    ++continuation.outstanding;
    std::memset(sqe, 0, sizeof(*sqe));
    sqe->opcode = IORING_OP_NOP;
    ctx.consume_sqe(continuation);
  }
  const auto sender =
    ctx.wait_for_sqe() |
    ::STDEXEC::then([&](::io_uring_sqe& sqe) noexcept {
      CHECK(!got_sqe);
      got_sqe = true;
      std::memset(&sqe, 0, sizeof(sqe));
      sqe.opcode = IORING_OP_NOP;
      ctx.consume_sqe(continuation);
    });
  auto op = ::STDEXEC::connect(
    sender,
    expect_void_receiver{});
  ++continuation.expected;
  ++continuation.outstanding;
  ::STDEXEC::start(op);
  CHECK(!got_sqe);
  CHECK(!continuation.source.get_token().stop_requested());
  ctx.run(continuation.source.get_token());
  CHECK(continuation.source.get_token().stop_requested());
}

TEST_CASE("Sender interface may be used to wait for operation completion",
  "[io_uring]")
{
  ::STDEXEC::inplace_stop_source source;
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQPOLL;
      retr.sq_thread_idle = 5000;
      return retr;
    }());
  const auto sqe = ctx.get_sqe();
  REQUIRE(sqe);
  std::memset(sqe, 0, sizeof(*sqe));
  sqe->opcode = IORING_OP_NOP;
  static_assert(
    set_equivalent<
      ::STDEXEC::completion_signatures_of_t<
        decltype(ctx.consume_sqe()),
        ::STDEXEC::env<>>,
      ::STDEXEC::completion_signatures<
        ::STDEXEC::set_value_t(io_uring::context::completion_queue_entry_type),
        ::STDEXEC::set_value_t(
          io_uring::context::big_completion_queue_entry_type)>>);
  const auto sender =
    ctx.consume_sqe() |
    ::STDEXEC::then([&](io_uring::context::completion_queue_entry_type&&)
      noexcept
    {
      CHECK(!source.stop_requested());
      source.request_stop();
    });
  auto op = ::STDEXEC::connect(
    sender,
    expect_void_receiver{});
  ::STDEXEC::start(op);
  CHECK(!source.stop_requested());
  ctx.poll(source.get_token());
  CHECK(source.stop_requested());
}

TEST_CASE("Operations started via the sender interface may be stopped",
  "[io_uring]")
{
  char buffer[16];
  auto [read, write] = [&]() {
    int pipes[2];
    REQUIRE(::pipe(pipes) != -1);
    return std::pair(
      ::exec::safe_file_descriptor(pipes[0]),
      ::exec::safe_file_descriptor(pipes[1]));
  }();
  ::STDEXEC::inplace_stop_source poll_source;
  ::STDEXEC::inplace_stop_source cancel_source;
  cancel_source.request_stop();
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQPOLL;
      retr.sq_thread_idle = 5000;
      return retr;
    }());
  const auto sqe = ctx.get_sqe();
  REQUIRE(sqe);
  std::memset(sqe, 0, sizeof(*sqe));
  sqe->opcode = IORING_OP_READ;
  sqe->fd = read.native_handle();
  sqe->len = sizeof(buffer);
  sqe->addr = reinterpret_cast<std::uint64_t>(&buffer[0]);
  static_assert(
    set_equivalent<
      ::STDEXEC::completion_signatures_of_t<
        decltype(ctx.consume_sqe()),
        ::STDEXEC::prop<
          ::STDEXEC::get_stop_token_t,
          ::STDEXEC::inplace_stop_token>>,
      ::STDEXEC::completion_signatures<
        ::STDEXEC::set_value_t(io_uring::context::completion_queue_entry_type),
        ::STDEXEC::set_value_t(
          io_uring::context::big_completion_queue_entry_type),
        ::STDEXEC::set_stopped_t()>>);
  const auto sender =
    ctx.consume_sqe() |
    ::exec::finally(
      ::STDEXEC::just() |
      ::STDEXEC::then([&]() noexcept {
        poll_source.request_stop();
      }));
  auto op = ::STDEXEC::connect(
    sender,
    expect_stopped_receiver(
      ::STDEXEC::prop(
        ::STDEXEC::get_stop_token,
        cancel_source.get_token())));
  ::STDEXEC::start(op);
  CHECK(!poll_source.stop_requested());
  ctx.poll(poll_source.get_token());
  CHECK(poll_source.stop_requested());
}

TEST_CASE("Scheduling works on a polled ring", "[io_uring]") {
  ::STDEXEC::inplace_stop_source source;
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQPOLL;
      retr.sq_thread_idle = 5000;
      return retr;
    }());
  const auto tid = std::this_thread::get_id();
  auto op = ::STDEXEC::connect(
    ::STDEXEC::schedule(ctx.get_scheduler()) | ::STDEXEC::then([&]() {
      CHECK(std::this_thread::get_id() == tid);
      CHECK(!source.stop_requested());
      source.request_stop();
    }),
    expect_void_receiver{});
  std::thread([&]() noexcept { ::STDEXEC::start(op); }).join();
  CHECK(!source.stop_requested());
  ctx.poll(source.get_token());
  CHECK(source.stop_requested());
}

TEST_CASE("Scheduling works on a blocking ring", "[io_uring]") {
  ::STDEXEC::inplace_stop_source source;
  io_uring::context ctx(32, ::io_uring_params{});
  const auto tid = std::this_thread::get_id();
  auto op = ::STDEXEC::connect(
    ::STDEXEC::schedule(ctx.get_scheduler()) | ::STDEXEC::then([&]() {
      CHECK(std::this_thread::get_id() == tid);
      CHECK(!source.stop_requested());
      source.request_stop();
    }),
    expect_void_receiver{});
  std::thread([&]() noexcept { ::STDEXEC::start(op); }).join();
  CHECK(!source.stop_requested());
  ctx.run(source.get_token());
  CHECK(source.stop_requested());
}

TEST_CASE("The completion of a schedule operation can delete its operation state", "[io_uring]") {
  ::STDEXEC::inplace_stop_source source;
  io_uring::context ctx(32, ::io_uring_params{});
  std::size_t completed = 0;
  std::size_t expected = 1;
  const auto s =
    ::STDEXEC::schedule(ctx.get_scheduler()) |
    ::STDEXEC::then([&]() noexcept {
      ++completed;
      if (completed == expected) {
        source.request_stop();
      }
    });
  ::exec::start_detached(s);
  try {
    ::exec::start_detached(s);
    ++expected;
  } catch (...) {}
  CHECK(!source.stop_requested());
  ctx.run(source.get_token());
  CHECK(source.stop_requested());
  CHECK(completed == expected);
  CHECK(expected == 2);
}

struct receiver {
  using receiver_concept = ::STDEXEC::receiver_t;
  void set_value() && noexcept {}
};

template<typename Run>
void threaded_scheduling_test(io_uring::context& ctx, Run run) {
  ::STDEXEC::inplace_stop_source source;
  std::atomic<std::size_t> outstanding{0};
  const auto tid = std::this_thread::get_id();
  ::exec::static_thread_pool pool(16);
  //  This verifies that requesting stop from a different thread is also fine
  auto done = ::STDEXEC::connect(
    ::STDEXEC::schedule(pool.get_scheduler()) | ::STDEXEC::then([&]() noexcept {
      CHECK(tid != std::this_thread::get_id());
      source.request_stop();
    }),
    receiver{});
  const auto sender = ::STDEXEC::starts_on(
    pool.get_scheduler(),
    ::STDEXEC::schedule(ctx.get_scheduler()) |
    ::STDEXEC::then([&]() noexcept {
      if (outstanding.fetch_sub(1, std::memory_order_relaxed) == 1) {
        ::STDEXEC::start(done);
      }
      CHECK(tid == std::this_thread::get_id());
    }));
  std::list<::STDEXEC::connect_result_t<decltype(sender)&, receiver>> ops;
  for (std::size_t i = 0; i < 10000; ++i) {
    ops.emplace_back(::STDEXEC::__emplace_from{[&]() {
      return ::STDEXEC::connect(sender, receiver{});
    }});
    outstanding.fetch_add(1, std::memory_order_relaxed);
  }
  for (auto&& op : ops) {
    ::STDEXEC::start(op);
  }
  run(source.get_token());
  CHECK(!outstanding.load(std::memory_order_relaxed));
}

TEST_CASE("Scheduling is thread safe on a polled ring", "[io_uring]") {
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQPOLL;
      retr.sq_thread_idle = 5000;
      return retr;
    }());
  threaded_scheduling_test(ctx, [&](auto token) noexcept {
    ctx.poll(token);
  });
}

TEST_CASE("Scheduling is thread safe on a blocking ring", "[io_uring]")
{
  io_uring::context ctx(32, ::io_uring_params{});
  threaded_scheduling_test(ctx, [&](auto token) noexcept {
    ctx.run(token);
  });
}

TEST_CASE("A polled ring drains MSG_RING completions after CQ overflow and "
  "SQPOLL sleep", "[io_uring]")
{
  struct : io_uring::context::continuation_type {
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::completion_queue_entry_type&& cqe) noexcept override
    {
      CHECK(cqe.res == 0);
      ++received;
      if (received == expected) {
        source.request_stop();
      }
    }
    virtual void complete(
      ::STDEXEC::set_value_t,
      io_uring::context::big_completion_queue_entry_type&&) noexcept
      override
    {
      FAIL("Unexpected big CQE");
    }
    std::size_t expected{0};
    std::size_t received{0};
    ::STDEXEC::inplace_stop_source source;
  } continuation;
  io_uring::context ctx(
    32,
    []() noexcept {
      ::io_uring_params retr{};
      retr.flags = IORING_SETUP_SQPOLL;
      retr.sq_thread_idle = 1;
      return retr;
    }());
  const auto send_msg_ring = [&](io_uring::context::continuation_type& c) {
    ::io_uring_sqe sqe{};
    sqe.opcode = IORING_OP_MSG_RING;
    sqe.fd = ctx.native_handle();
    sqe.addr = IORING_MSG_DATA;
    sqe.off = reinterpret_cast<std::uint64_t>(&c);
    const auto res = ::syscall(
      SYS_io_uring_register,
      -1,
      IORING_REGISTER_SEND_MSG_RING,
      &sqe,
      1);
    CAPTURE(errno);
    REQUIRE(res == 0);
  };
  do {
    send_msg_ring(continuation);
    ++continuation.expected;
  } while (!ctx.completion_queue_overflowed());
  const auto spin_until = [](auto f) noexcept {
    for (std::size_t i = 0; i != 1'000'000; ++i) {
      if (std::invoke(f)) {
        return true;
      }
      std::this_thread::yield();
    }
    return std::invoke(f);
  };
  REQUIRE(spin_until([&]() noexcept {
    return ctx.completion_queue_overflowed();
  }));
  REQUIRE(spin_until([&]() noexcept {
    return ctx.needs_wakeup();
  }));
  CHECK(!continuation.source.stop_requested());
  ctx.poll(continuation.source.get_token());
  CHECK(continuation.source.stop_requested());
  CHECK(continuation.received == continuation.expected);
}

TEST_CASE("Turnkey operation to create and poll a ring works", "[io_uring]")
{
  bool invoked = false;
  ::STDEXEC::sync_wait(
    ::exec::io_uring::run_polled(
      [&](::exec::io_uring::context& ctx) {
        return
          ctx.syscall([](::io_uring_sqe& sqe) noexcept {
            std::memset(&sqe, 0, sizeof(sqe));
            sqe.opcode = IORING_OP_NOP;
          }) |
          ::STDEXEC::then([&](auto&&...) noexcept {
            CHECK(!invoked);
            invoked = true;
          });
      },
      32,
      []() noexcept {
        ::io_uring_params retr{};
        retr.flags = IORING_SETUP_SQPOLL;
        retr.sq_thread_idle = 5000;
        return retr;
      }()));
  CHECK(invoked);
}

TEST_CASE("Turnkey operation to create and block on a ring works", "[io_uring]")
{
  bool invoked = false;
  ::STDEXEC::sync_wait(
    ::exec::io_uring::run_blocking(
      [&](::exec::io_uring::context& ctx) {
        return
          ctx.syscall([](::io_uring_sqe& sqe) noexcept {
            std::memset(&sqe, 0, sizeof(sqe));
            sqe.opcode = IORING_OP_NOP;
          }) |
          ::STDEXEC::then([&](auto&&...) noexcept {
            CHECK(!invoked);
            invoked = true;
          });
      },
      32,
      ::io_uring_params{}));
  CHECK(invoked);
}

TEST_CASE("When the submission queue fills with submissions of long-running "
  "operations subsequent operations are still submitted when using a blocking "
  "ring", "[io_uring]")
{
  ::STDEXEC::inplace_stop_source source;
  io_uring::context ctx(
    32,
    ::io_uring_params{});
  std::vector<::exec::safe_file_descriptor> read;
  std::vector<::exec::safe_file_descriptor> write;
  std::list<std::array<char, 16>> buffers;
  std::size_t complete = 0;
  const auto make = [&](::io_uring_sqe& sqe) {
    int pipes[2];
    REQUIRE(::pipe(pipes) != -1);
    ::exec::safe_file_descriptor r(pipes[0]);
    ::exec::safe_file_descriptor w(pipes[1]);
    read.push_back(std::move(r));
    write.push_back(std::move(w));
    auto&& buffer = buffers.emplace_back();
    std::memset(&sqe, 0, sizeof(sqe));
    sqe.opcode = IORING_OP_READ;
    sqe.fd = read.back().native_handle();
    sqe.len = sizeof(buffer.size());
    sqe.addr = reinterpret_cast<std::uint64_t>(buffer.data());
    return
      ctx.consume_sqe() |
      ::STDEXEC::then([&](auto&&...) noexcept {
        ++complete;
        if (complete == read.size()) {
          source.request_stop();
        }
      });
  };
  std::list<
    ::STDEXEC::connect_result_t<
      decltype(make(*ctx.get_sqe())),
      expect_void_receiver<>>> ops;
  try {
    for (;;) {
      const auto sqe = ctx.get_sqe();
      if (!sqe) {
        break;
      }
      ::STDEXEC::start(
        ops.emplace_back(
          ::STDEXEC::__emplace_from{[&]() {
            return ::STDEXEC::connect(
              make(*sqe),
              expect_void_receiver{});
          }}));
    }
    auto op = ::STDEXEC::connect(
      ::STDEXEC::schedule(ctx.get_scheduler()) | ::STDEXEC::then([&]() noexcept {
        CHECK(!write.empty());
        //  This causes all the reads above to end with EOF
        write.clear();
      }),
      expect_void_receiver{});
    ::STDEXEC::start(op);
    ctx.run(source.get_token());
  } catch (...) {
    if (!ops.empty()) {
      write.clear();
      ctx.run(source.get_token());
    }
    throw;
  }
}

} // namespace
