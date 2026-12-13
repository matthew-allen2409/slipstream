#!/usr/bin/env python3
"""Independent reference for slipstream's --verbose quote trace (M2 ticket 11).

Recomputes, straight from the CSV and with none of slipstream's code, the line slipstream prints
for each --symbol quote:

    md: ts=<ns> bid=<qty>@<px>|none ask=<qty>@<px>|none vwap=<px>|none

following the README Assumptions: per-quote VWAP (bid_qty*bid_px + ask_qty*ask_px) /
(bid_qty + ask_qty); the rolling VWAP is the mean of the per-quote VWAPs with ts > now - window
(2, 14); zero quantity empties a side, both zero adds nothing to the window (15); each division
rounds half away from zero to 4 decimal places (16). Integers only, no floats.

The window is deliberately recomputed from scratch over every quote so far: no ring buffer, no
running sum. That makes it a check on slipstream's O(1) version, not a copy of it.

Usage: vwap_reference.py CSV SYMBOL WINDOW_MS
Prints the trace, then "counts: <consumed> <discarded>" for the quotes.
"""

import sys

SCALE = 10_000


def parse_price(text: str) -> int:
    """'101.25' -> 1012500, exactly."""
    negative = text.startswith("-")
    whole, _, frac = text.lstrip("-").partition(".")
    if len(frac) > 4:
        raise ValueError(f"more than 4 decimals: {text}")
    raw = int(whole) * SCALE + int(frac.ljust(4, "0") or "0")
    return -raw if negative else raw


def parse_ts(text: str) -> int:
    """'09:30:00.215' -> nanoseconds since midnight (README Assumption 6)."""
    hms, _, ms = text.partition(".")
    h, m, s = (int(x) for x in hms.split(":"))
    return (((h * 60 + m) * 60 + s) * 1000 + int(ms)) * 1_000_000


def divide(n: int, d: int) -> int:
    """n / d rounded half away from zero."""
    q, r = divmod(abs(n), d)
    if 2 * r >= d:
        q += 1
    return -q if n < 0 else q


def fmt_price(raw: int) -> str:
    sign = "-" if raw < 0 else ""
    return f"{sign}{abs(raw) // SCALE}.{abs(raw) % SCALE:04d}"


def fmt_side(qty: int, px: int) -> str:
    return f"{qty}@{fmt_price(px)}" if qty else "none"


def main() -> None:
    path, symbol, window_ms = sys.argv[1], sys.argv[2], int(sys.argv[3])
    window_ns = window_ms * 1_000_000

    history = []  # (ts, per-quote VWAP) for every --symbol quote that had one
    consumed = discarded = 0
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            fields = line.split(",")
            if fields[1] != "Q":
                continue
            if fields[2] != symbol:
                discarded += 1
                continue
            consumed += 1

            ts = parse_ts(fields[0])
            bid_px, bid_qty = parse_price(fields[3]), int(fields[4])
            ask_px, ask_qty = parse_price(fields[5]), int(fields[6])
            if bid_qty + ask_qty:
                history.append((ts, divide(bid_qty * bid_px + ask_qty * ask_px, bid_qty + ask_qty)))

            in_window = [v for t, v in history if t > ts - window_ns]
            vwap = fmt_price(divide(sum(in_window), len(in_window))) if in_window else "none"
            print(f"md: ts={ts} bid={fmt_side(bid_qty, bid_px)} "
                  f"ask={fmt_side(ask_qty, ask_px)} vwap={vwap}")

    print(f"counts: {consumed} {discarded}")


if __name__ == "__main__":
    main()
