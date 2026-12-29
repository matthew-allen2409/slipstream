/// @file
/// flood_client: load generator for tick-to-order benchmarks.
///
/// Plays both clients at once: connects to slipstream's market-data and order-entry ports, waits
/// for OPEN on both, sends warm-up quotes, then N trades (each preceded by K quotes) on a
/// synthetic feed clock. A reader thread drains the NewOrders as they come back (it must: the
/// server sends with a blocking send(), so an unread OE socket would stall it), and closes order
/// entry once every trade has its order, which ends the session and makes slipstream print its
/// report, tick-to-order percentiles included.
///
/// Two modes:
///   --rate 0 (default)  as fast as the sockets allow: a saturation test. Many frames arrive per
///                       recv(), so slipstream's tick-to-order includes batching.
///   --rate R            R trades per second, open loop: each trade is due at start + i / R and
///                       is sent then however far behind the server is.
///
/// It also prints its own view: the round trip from each trade's send time (or, with --rate,
/// its *due* time) to its NewOrder arriving. That includes the kernel, loopback and any time the
/// trade queued before slipstream read it, which slipstream's own number cannot see. Measuring
/// from the due time, not the actual send, is what keeps the round trip honest when the client
/// falls behind (coordinated omission).

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "codec/codec.hpp"
#include "codec/messages.hpp"
#include "codec/wire.hpp"
#include "core/symbol.hpp"
#include "net/connection.hpp"
#include "net/format.hpp"  // IWYU pragma: keep
#include "net/tcp.hpp"
#include "perf/clock.hpp"
#include "perf/latency_recorder.hpp"
#include "synthetic_feed.hpp"

namespace {

using namespace slipstream;

[[noreturn]] void fail(std::string_view what) {
    std::println(stderr, "flood_client: {}", what);
    std::exit(1);
}

constexpr std::string_view kUsage =
    "usage: flood_client [--host H] [--md-port P] [--oe-port P] [--symbol SYM]\n"
    "                    [--trades N] [--quotes-per-trade K] [--rate TRADES_PER_SEC]\n"
    "                    [--warmup-quotes W] [--feed-step-ms MS]\n"
    "\n"
    "  --host H              slipstream's address (default 127.0.0.1)\n"
    "  --md-port P           market-data port (default 14200)\n"
    "  --oe-port P           order-entry port (default 14300)\n"
    "  --symbol SYM          instrument; must match slipstream's --symbol (default SYNTH1)\n"
    "  --trades N            trades to send after warm-up (default 200000)\n"
    "  --quotes-per-trade K  quotes sent before each trade (default 2)\n"
    "  --rate R              trades per second, open loop; 0 = as fast as possible (default 0)\n"
    "  --warmup-quotes W     quotes before the first trade (default 3500)\n"
    "  --feed-step-ms MS     feed time between quotes (default 10). slipstream's VWAP window\n"
    "                        holds 4096 quotes, so keep vwap-window-ms / MS below that; and\n"
    "                        W * MS should exceed the window so trades are past warm-up.\n";

struct Options {
    std::string host = "127.0.0.1";
    std::uint16_t md_port = 14200;
    std::uint16_t oe_port = 14300;
    std::string symbol = "SYNTH1";
    std::uint64_t trades = 200'000;
    std::uint64_t quotes_per_trade = 2;
    std::uint64_t rate = 0;
    std::uint64_t warmup_quotes = 3'500;
    std::uint64_t feed_step_ms = 10;
};

template <typename Int>
Int parse_int(std::string_view flag, std::string_view value) {
    Int out{};
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), out);
    if (ec != std::errc{} || end != value.data() + value.size()) {
        fail(std::format("{}: not a valid number: '{}'", flag, value));
    }
    return out;
}

Options parse_args(int argc, char** argv) {
    Options opts;
    const std::span args(argv, static_cast<std::size_t>(argc));
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view flag{args[i]};
        if (flag == "-h" || flag == "--help") {
            std::print("{}", kUsage);
            std::exit(0);
        }
        if (i + 1 == args.size()) {
            fail(std::format("{}: missing value\n{}", flag, kUsage));
        }
        const std::string_view value{args[++i]};
        if (flag == "--host") {
            opts.host = value;
        } else if (flag == "--md-port") {
            opts.md_port = parse_int<std::uint16_t>(flag, value);
        } else if (flag == "--oe-port") {
            opts.oe_port = parse_int<std::uint16_t>(flag, value);
        } else if (flag == "--symbol") {
            opts.symbol = value;
        } else if (flag == "--trades") {
            opts.trades = parse_int<std::uint64_t>(flag, value);
        } else if (flag == "--quotes-per-trade") {
            opts.quotes_per_trade = parse_int<std::uint64_t>(flag, value);
        } else if (flag == "--rate") {
            opts.rate = parse_int<std::uint64_t>(flag, value);
        } else if (flag == "--warmup-quotes") {
            opts.warmup_quotes = parse_int<std::uint64_t>(flag, value);
        } else if (flag == "--feed-step-ms") {
            opts.feed_step_ms = parse_int<std::uint64_t>(flag, value);
        } else {
            fail(std::format("unknown option {}\n{}", flag, kUsage));
        }
    }
    if (opts.trades == 0 || opts.feed_step_ms == 0) {
        fail("--trades and --feed-step-ms must be at least 1");
    }
    return opts;
}

net::Connection connect(const Options& opts, std::uint16_t port, std::string_view name) {
    auto stream = net::TcpStream::connect(opts.host, port);
    if (!stream) {
        fail(std::format("cannot connect {} to {}:{}: {}", name, opts.host, port, stream.error()));
    }
    return net::Connection{std::move(*stream)};
}

/// Blocks until @p conn delivers SessionControl{OPEN}.
void wait_for_open(net::Connection& conn, std::string_view name) {
    for (;;) {
        if (auto r = conn.receive(); !r) {
            fail(std::format("{} ended before OPEN: {}", name, r.error()));
        }
        for (;;) {
            auto frame = conn.next_frame();
            if (!frame) {
                fail(std::format("{}: bad frame before OPEN: {}", name, frame.error()));
            }
            if (!*frame) {
                break;
            }
            if ((**frame).type != codec::MsgType::SessionControl) {
                continue;
            }
            const auto msg = codec::decode<codec::SessionControl>((**frame).body);
            if (msg && msg->state == codec::SessionState::Open) {
                return;
            }
            fail(std::format("{}: session closed before it opened", name));
        }
    }
}

template <typename Msg>
void send(net::Connection& conn, const Msg& msg, std::string_view name) {
    if (auto sent = conn.send(msg); !sent) {
        fail(std::format("cannot send on {}: {}", name, sent.error()));
    }
}

/// What the order-entry reader thread saw.
struct ReaderResult {
    std::uint64_t orders = 0;
    std::uint64_t accepted = 0;
    std::optional<std::string> ended;  ///< Set if order entry ended before every order came.
};

/// Reads NewOrders off @p oe until @p expected have arrived, recording each one's round trip
/// from @p sent_ns[trade_id]. Runs on its own thread, alongside the main thread's sends on the
/// same socket: receive() and send() touch different halves of the Connection (the parser vs.
/// only reading the fd), and TCP is full duplex.
ReaderResult read_orders(net::Connection& oe, std::span<const std::atomic<std::uint64_t>> sent_ns,
                         std::uint64_t expected, perf::LatencyRecorder& rtt) {
    ReaderResult result;
    while (result.orders < expected) {
        if (auto r = oe.receive(); !r) {
            result.ended = std::format("{}", r.error());
            return result;
        }
        const std::uint64_t now = perf::now_ns();
        for (;;) {
            auto frame = oe.next_frame();
            if (!frame) {
                result.ended = std::format("bad frame: {}", frame.error());
                return result;
            }
            if (!*frame) {
                break;
            }
            if ((**frame).type != codec::MsgType::NewOrder) {
                continue;  // Heartbeat, or a SessionControl the session-end path will report.
            }
            const auto order = codec::decode<codec::NewOrder>((**frame).body);
            if (!order || order->trade_id < 0 ||
                static_cast<std::uint64_t>(order->trade_id) >= sent_ns.size()) {
                result.ended = "NewOrder for a trade that was never sent";
                return result;
            }
            const auto id = static_cast<std::size_t>(order->trade_id);
            rtt.record(now - sent_ns[id].load(std::memory_order_acquire));
            ++result.orders;
            if (order->status == codec::OrderStatus::Accepted) {
                ++result.accepted;
            }
        }
    }
    return result;
}

void print_us(std::string_view label, std::uint64_t ns) {
    std::println("{:<20}{:.1f} us", label, static_cast<double>(ns) / 1'000.0);
}

}  // namespace

int main(int argc, char** argv) {
    const Options opts = parse_args(argc, argv);
    const auto symbol = core::Symbol::from_string(opts.symbol);
    if (!symbol) {
        fail(std::format("--symbol: '{}' is not a valid symbol", opts.symbol));
    }

    net::Connection md = connect(opts, opts.md_port, "market data");
    net::Connection oe = connect(opts, opts.oe_port, "order entry");
    wait_for_open(md, "market data");
    wait_for_open(oe, "order entry");

    bench::SyntheticFeed feed{*symbol, opts.feed_step_ms * 1'000'000};
    for (std::uint64_t i = 0; i < opts.warmup_quotes; ++i) {
        send(md, feed.next_quote(), "market data");
    }
    // The two legs are separate sockets, so give slipstream a moment to take the warm-up quotes
    // before the first trade could overtake them.
    std::this_thread::sleep_for(std::chrono::milliseconds{200});

    // All allocation happens here, before the clock starts.
    const auto sent_ns = std::make_unique<std::atomic<std::uint64_t>[]>(opts.trades);
    perf::LatencyRecorder rtt{opts.trades};
    ReaderResult reader_result;
    std::jthread reader{[&] {
        reader_result = read_orders(oe, std::span(sent_ns.get(), opts.trades), opts.trades, rtt);
    }};

    const std::uint64_t period_ns = opts.rate == 0 ? 0 : 1'000'000'000 / opts.rate;
    const std::uint64_t start = perf::now_ns();
    for (std::uint64_t i = 0; i < opts.trades; ++i) {
        std::uint64_t stamp = 0;
        if (period_ns != 0) {
            stamp = start + i * period_ns;  // when it was due, even if we are behind
            while (perf::now_ns() < stamp) {
                // Spin: sleeping would add the scheduler's wake-up jitter to every trade.
            }
        }
        for (std::uint64_t q = 0; q < opts.quotes_per_trade; ++q) {
            send(md, feed.next_quote(), "market data");
        }
        if (period_ns == 0) {
            stamp = perf::now_ns();
        }
        sent_ns[i].store(stamp, std::memory_order_release);
        send(oe, feed.trade(i), "order entry");
    }
    const std::uint64_t sent_done = perf::now_ns();

    reader.join();
    const std::uint64_t done = perf::now_ns();
    // Closing both (destructors) ends the session: slipstream prints its report.

    const double send_s = static_cast<double>(sent_done - start) / 1e9;
    const double total_s = static_cast<double>(done - start) / 1e9;
    const auto summary = perf::summarize(rtt);
    std::println("=== FLOOD CLIENT ===");
    std::println("{:<20}{}", "mode",
                 opts.rate == 0 ? std::string{"flood (as fast as possible)"}
                                : std::format("paced, {} trades/s", opts.rate));
    std::println("{:<20}{} trades, {} quotes ({} warm-up)", "sent", opts.trades,
                 opts.warmup_quotes + opts.trades * opts.quotes_per_trade, opts.warmup_quotes);
    std::println("{:<20}{} ({} accepted)", "orders received", reader_result.orders,
                 reader_result.accepted);
    std::println("{:<20}{:.3f} s sending, {:.3f} s until the last order", "elapsed", send_s,
                 total_s);
    std::println("{:<20}{:.0f} trades/s", "throughput",
                 static_cast<double>(reader_result.orders) / total_s);
    if (summary.count > 0) {
        print_us("round trip p50", summary.p50);
        print_us("round trip p99", summary.p99);
        print_us("round trip p99.9", summary.p999);
        print_us("round trip max", summary.max);
    }
    if (reader_result.ended) {
        std::println(stderr, "flood_client: order entry ended after {} of {} orders: {}",
                     reader_result.orders, opts.trades, *reader_result.ended);
        return 1;
    }
    return 0;
}
