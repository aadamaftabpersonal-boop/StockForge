# StockForge video script (about 5 minutes)

Record the screen with a voice-over. Any recorder works (OBS, Windows Game Bar with Win+G, or Clipchamp).

## Before recording

1. Start the stack in dev-HTTP mode and reset the demo data:
   `scripts/reset-demo.sh` (then open http://localhost:8081).
2. Admin login: `admin@stockforge.test` / `Admin-Demo-2026!`.
3. Open three windows: the storefront, the admin console, and a terminal in the repo root.
4. Use a 1080p window, browser zoom 110%, and dark mode off for the first scenes.

## Scenes

| Time | On screen | Say |
|---|---|---|
| 0:00 | README header and screenshots | "StockForge is an online retail store backend written in C on Linux. Its one job is to make checkout correct when many people buy at the same time: it must never sell stock it doesn't have." |
| 0:25 | Architecture diagram (README) | "Browser to Apache, which terminates TLS and proxies to a C server. The server has one acceptor thread, a bounded queue, and a pool of worker threads. Each worker has its own MySQL connection. If the queue is full it answers 503 instead of falling over." |
| 1:00 | Storefront: browse, add to cart | "This is the customer side: catalogue, cart, checkout. Plain HTML, CSS and JavaScript with no framework." |
| 1:30 | Checkout, then the order page | "Checkout is one database transaction. It locks the inventory rows in a fixed order, reserves stock, and creates the order. Every request carries an idempotency key, so a retry or double click returns the same order instead of creating a second one." |
| 2:00 | Order state diagram (README) | "Orders move through a fixed state machine: pending, paid, shipped, or cancelled and expired. Unpaid reservations expire and the stock is released." |
| 2:20 | Terminal: run the 300-buyer test | "300 buyers race for the last unit. Exactly one wins. The test is `test_last_unit_300_buyers_exactly_one_wins`." Command: `scripts/dev.ps1 test` (or the single test from docs/INSTALL.md). |
| 2:50 | Admin console: Overview, Orders, Products | "The admin console shows revenue, orders, and stock. I can ship an order, adjust stock, or add a product." |
| 3:20 | Admin System view, then "Run consistency check" | "Ten invariants are checked against the database, for example reserved never exceeds on-hand. All pass." |
| 3:45 | Benchmark charts (`bench/charts/*.svg`) | "Measured, not estimated. Browsing: 466 requests per second with 1 worker, 1,604 with 8, 2,162 with 32. Buying: when every buyer wants the same product the engine completes 45 purchase cycles per second, against 188 when they spread over 16 products, because one hot row serialises everyone." |
| 4:15 | README testing table | "188 integration tests and 239 unit checks. The suite also runs under AddressSanitizer, UBSan and ThreadSanitizer, and a mutation harness breaks the code on purpose in 28 ways to prove the tests notice. CI runs all of it on GitHub." |
| 4:40 | README "honest limits" section | "Payments are simulated, rate limits are per process, and there is no keep-alive. I documented the limits instead of hiding them." |
| 4:55 | GitHub repo page | "Code, docs and the install guide are in the repo. Thanks for watching." |

## Tips

- Don't narrate typing. Pre-type commands and paste them.
- If a scene runs long, cut the benchmark scene first; keep the 300-buyer test.
- For a 12-minute technical version, follow `docs/DEMO.md` instead.
