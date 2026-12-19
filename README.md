# Order Matching Engine

C++17, one instrument per book, one writer per engine. The core owns price-time matching. A separate event layer produces synchronous execution reports. Python historical reconstruction maintains independent state.

## Build and Verify

Use CMake 3.18+, a C++17 compiler with PMR, and threads. CMake fetches GoogleTest 1.14.0. For offline builds pass `-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/absolute/path/to/googletest`. Disable tests with `-DBUILD_TESTING=OFF`.

```bash
cmake -S . -B out/release -DCMAKE_BUILD_TYPE=Release
cmake --build out/release -j
ctest --test-dir out/release --output-on-failure

# Separate sanitizer builds on Linux
for mode in address,undefined thread; do
  cmake -S . -B out/$mode -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="-fsanitize=$mode -fno-omit-frame-pointer"
  cmake --build out/$mode --target engine_tests -j
done
UBSAN_OPTIONS=halt_on_error=1 out/address,undefined/engine_tests
out/thread/engine_tests --gtest_filter='SPSC.*'
```

Local verification used GCC 15.2 with `-O1 -g`, instrumented engine and test sources, and the Release GoogleTest library. All 28 tests passed in Release and ASan/UBSan. Both SPSC tests passed under TSan. LeakSanitizer failed to initialize under tracing, so the successful address run used `ASAN_OPTIONS=detect_leaks=0`. Tests include deterministic randomized conservation, FIFO, uncrossed books, index consistency, fault injection, and a C++/Python execution fixture.

## API and Order Semantics

```cpp
#include "matching_engine.hpp"

BookPool memory(8 * 1024 * 1024);
MatchingEngine engine(STP::RejectIncoming, &memory.pool, 256);
engine.book.order_index.reserve(10000);
engine.submit({1, 101, 7, Side::SELL, OrderType::LIMIT});
auto reports = engine.submit({2, 101, 5, Side::BUY, OrderType::LIMIT, TIF::FOK});
auto asks = engine.book.depth(Side::SELL, 10);
```

- **Identifiers & Ranges:** Orders use unsigned 64-bit IDs including zero. Only live IDs must be unique. Quantities are positive signed 64-bit integer units. Limit prices range from `1` to `INT64_MAX - 1` ticks. Empty bid and ask sentinels are `0` and `INT64_MAX`. Interpret spread only with both sides populated.
- **Matching Rules:** Highest bid and lowest ask lead. Equal prices execute FIFO at the maker price. GTC limits rest until filled or cancelled. IOC expires unfilled quantity. Market orders ignore price and expire any remainder even with default GTC. Limit and market FOK reject unless the entire quantity can execute immediately.
- **Post-Only & STP:** Post-only requires a GTC limit; any immediate cross rejects it. STP defaults to `Allow`. `RejectIncoming` rejects the whole request if its prospective fills reach the same nonzero owner, even after other liquidity. Owner zero is anonymous. The caller handles authorization.
- **Lifecycle & Modifications:** Cancel uses ID alone. Modify takes absolute remaining quantity and price, preserving other fields. Same-price reductions and unchanged size retain priority; increases and repricing re-enter at the back and can trade. Zero size is invalid. Replace requires the same side and owner, allows the old ID or a fresh ID, and always resets priority. Failed changes retain the original.
- **Sequencing & Reports:** Every engine starts at sequence `1`. A rejection produces one `Reject` with a `Status`. Success produces `Ack` with requested quantity, then `Trade` per maker with both IDs, ticks, and executed quantity, then `Expire` for any discarded remainder. Cancel produces `Cancel`. Replace emits `Cancel` before `Ack`. Modify emits `Ack` on success. Sequence exhaustion throws before mutation. Reports are valid until the next engine call—copy for retention. Only `Trade` events populate the trade payload.
- **Legacy & Book Access:** Legacy `match_into` clears the supplied vector and updates incoming quantity to the unexecuted amount. `match` returns a new vector. These APIs have no rejection stream and allow self-trades. Pass incoming orders from outside the book. Treat exposed containers as read-only except for initialization, reservation, and whole-book clear.
- **Depth:** Depth returns best-first price and aggregate quantity pairs. Zero limit means all levels. A level exceeding `INT64_MAX` throws `std::overflow_error`. The matcher subtracts quantities from demand without summing liquidity.

## Storage and Concurrency

[Book](include/order_book.hpp) uses ordered PMR maps, PMR FIFO lists, and a hash index. One stateful comparator type allows both sides to share the same iterator type. Each ID holds a stable map iterator and list iterator. Rehash preserves those handles, and erasure invalidates only removed nodes. Books cannot be copied or moved because indexes refer into their own storage.

| Operation | Expected Cost |
| :--- | :--- |
| Cancel | $O(1)$ average and amortized (previously $O(\log L)$) |
| Rest a limit | $O(\log L)$ with amortized hash insertion |
| Same-price size reduction | $O(1)$ average |
| Sweep $K$ makers | $O(K + 1)$ average plus any residual insertion |
| Depth | Linear in orders visited plus output storage |

*$L$ counts price levels. Hash collisions and growth can cause linear work.*

[Matching](src/matching_engine.cpp) plans fills in reusable trade storage and stages a resting node before committing. A fully covering first maker skips the second pass for new orders. Replacements may temporarily need both nodes. The measured GCC layout reduced `OrderLocation` from 24 to 16 bytes. `Order` grew from 32 to 40 bytes with owner and flags (flags occupy padding before owner). Lists and trees still involve pointer chasing.

### Allocation Audit

Default book storage uses `new`/`delete`. A new price, list entry, ID entry, and hash bucket growth can each allocate. `BookPool` allocates its backing bytes at construction, recycles blocks through an unsynchronized pool, and forbids upstream fallback. It must outlive the book. Capacity includes allocator metadata, fragmentation, and bucket arrays. Large allocations backed by the monotonic arena may remain consumed until destruction.

- Reserve buckets before traffic. Construction and explicit reserve can throw `std::bad_alloc`.
- During submission, exhaustion produces `Reject/Exhausted`, or `std::bad_alloc` with empty output on the legacy API. Prior orders remain intact.
- The byte cap covers book storage only. Trade plans, event vectors, snapshots, Python conversion, and returned copies use ordinary storage. Reserve for peak fills per order via the engine constructor or reuse a reserved legacy vector. Larger sweeps can grow buffers even on a rejected FOK. Cancel and in-place reduction need no new nodes. A depth call creates a separate snapshot.

### Concurrency Model

[Writer](include/writer.hpp) accepts submitted orders (including `CANCEL`) through a bounded power-of-two SPSC ring:

- One producer calls `send` and handles `false` on full.
- One consumer calls `poll(sink)` and synchronously consumes the event range before the next poll. Plain `poll` discards reports.
- Modify and replace are direct writer-thread calls. Stop and join before destruction. No simultaneous book readers.
- The producer release-publishes initialized slots and the consumer acquire-loads `head`. The reverse release/acquire on `tail` protects reuse. Own counters use relaxed loads. Size and empty are approximate, with inconsistent size samples bounded. Lock freedom depends on platform atomics.

## Benchmark

```bash
out/release/benchmark 1024 32 1000 42 50 100 2 4 > results/current.csv

# Build the original matcher with today's common harness
base=$(mktemp -d)
git archive e507244 include src/matching_engine.cpp | tar -x -C "$base"
g++ -std=gnu++17 -O3 -march=native -DNDEBUG -pthread -DBASELINE \
  -I"$base/include" src/benchmark.cpp "$base/src/matching_engine.cpp" -o "$base/bench"
"$base/bench" 1024 32 1000 42 50 100 2 4 > results/original.csv

python results/plot.py
perf stat -r 5 -e cycles,instructions,cache-references,cache-misses,branches,branch-misses \
  out/release/benchmark 1024 32 1000 42 50 100 2 4
```

Arguments are `resting_count`, `batch`, `measured_batches`, `MT19937_seed`, `mixed_crossing_pct`, `warmup_batches`, `producer_cpu`, and `consumer_cpu`. Defaults match the example except CPUs default to `-1` (unpinned). Choose allowed Linux CPUs. Depth must be at least four batches and at most ten million. `perf` covers setup too and may require host permissions.

Each `steady_clock` sample times a batch divided by order count. Nearest-rank percentiles and max describe **batch means**. Use batch `1` for individual calls with greater clock overhead. Throughput divides timed orders by summed elapsed time. Setup and seeding are outside timing. Each batch starts from fresh sells:
- **Single:** Consumes one maker at a common level.
- **Multi:** Sweeps four distinct levels.
- **Market:** Takes one level.
- **Cancel:** Removes spaced IDs.
- **Modify:** Reduces size (includes events).
- **Mixed:** Chooses crossing buys or passive inserts.

Shared cases use `match_into` and a warmed PMR pool. `Direct_events` and `queue` compare equal event-producing fills with default storage. `Queue` spans first enqueue through observed completion of the last order, including spinning and atomic completion signaling. Setup accesses the engine only between completed batches.

[Original CSV](results/original.csv) · [Current CSV](results/current.csv) · [Environment](results/environment.txt)

![Measured latency](results/latency.png)

