"""One instrument per stream. History never enters the strategy engine."""

import csv
import math
from pathlib import Path
import time
import re
from typing import NamedTuple


class Snapshot(NamedTuple):
    timestamp_ns: int
    sequence: int
    bids: tuple
    asks: tuple
    orders: tuple | None


def rows(path):
    path = Path(path)
    if path.suffix == ".csv":
        with path.open(newline="") as f:
            reader = csv.DictReader(f)
            if len(set(reader.fieldnames or [])) != len(reader.fieldnames or []):
                raise ValueError("duplicate column")
            yield from reader
    elif path.suffix == ".parquet":
        import pyarrow.parquet as pq

        for batch in pq.ParquetFile(path).iter_batches():
            yield from batch.to_pylist()
    else:
        raise ValueError("expected .csv or .parquet")


def number(row, key, minimum=0, maximum=2**63 - 1):
    value = row.get(key)
    if isinstance(value, str) and re.fullmatch("[0-9]+", value):
        value = int(value)
    if type(value) != int or not minimum <= value <= maximum:
        raise ValueError(f"invalid {key}")
    return value


def replay(path, mode, speed=0):
    """Yield immutable L2 views and, for MBO only, live order identities."""
    if mode not in ("MBO", "MBP") or not math.isfinite(speed) or speed < 0:
        raise ValueError("invalid mode or speed")
    orders = {}
    levels = {"B": {}, "S": {}}
    last = None
    prev = 0
    for row in rows(path):
        ts = number(row, "timestamp_ns")
        seq = number(row, "sequence", maximum=2**64 - 1)
        if last is not None and seq != last + 1:
            raise ValueError(f"sequence gap or reorder at {seq}")
        if ts < prev:
            raise ValueError("timestamp regression")
        if last is None:
            start = time.monotonic_ns()
            first = ts
        action = row.get("action")
        if action == "RESET":
            orders.clear()
            levels = {"B": {}, "S": {}}
        else:
            side = row.get("side")
            if side not in levels:
                raise ValueError("invalid side")
            price = number(row, "price", 1, 2**63 - 2)
            qty = number(row, "quantity")
            book = levels[side]
            if mode == "MBP":
                if action != "SET" or row.get("order_id") not in ("", None):
                    raise ValueError("expected aggregated SET")
                total = qty
            else:
                oid = number(row, "order_id", maximum=2**64 - 1)
                old = orders.get(oid)
                if action == "ADD" and not old and qty:
                    before = 0
                elif action == "UPDATE" and old and old[:2] == (side, price):
                    before = old[2]
                else:
                    raise ValueError("invalid MBO transition")
                if qty:
                    orders[oid] = (side, price, qty)
                else:
                    del orders[oid]
                total = book.get(price, 0) + qty - before
            if total > 2**63 - 1:
                raise ValueError("depth overflow")
            if total:
                book[price] = total
            else:
                book.pop(price, None)
        if speed:
            delay = ((ts - first) / speed - (time.monotonic_ns() - start)) / 1e9
            if delay > 0:
                time.sleep(delay)
        yield Snapshot(
            ts,
            seq,
            tuple(sorted(levels["B"].items(), reverse=True)),
            tuple(sorted(levels["S"].items())),
            tuple(sorted(orders.items())) if mode == "MBO" else None,
        )
        prev, last = ts, seq
