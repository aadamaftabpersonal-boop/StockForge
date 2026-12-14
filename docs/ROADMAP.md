# Roadmap: phases 8 to 13

Phases 1 to 7 built and verified the system (see [PLAN.md](PLAN.md)). These phases extend it. Each phase ends the
same way: tests added, the full suite green (release and sanitizers), measurements recorded where a claim
is made, docs updated, and the limit it closes removed from the "honest limits" list.

| Phase | Goal | Closes this limit | Done when |
|---|---|---|---|
| 8 | HTTP keep-alive with an epoll idle pool; measure it | "No keep-alive" | opt-in persistent connections, idle sockets hold no worker, tests for every limit, A/B benchmark published whatever it shows |
| 9 | Payment provider flow: signed webhooks, idempotent event handling, a provider simulator service | "Payments are simulated" (partly: still no real card network) | webhook signature verified, replays and out-of-order events harmless, tests, docs |
| 10 | Shared rate limiting (database-backed) | "Rate limits are per process" | limits hold across two server processes, test with two processes |
| 11 | Email notifications through a transactional outbox and a background sender | none (new capability) | order emails sent exactly once per event, survive crashes and SMTP outages, tested against a local SMTP sink |
| 12 | Admin two-factor sign-in (TOTP) | "Admin accounts have no MFA" | enrolment, login challenge, recovery codes, tests |
| 13 | Hardening pass: fuzz the HTTP parser, run Valgrind and TSan in CI, final docs and numbers | "Valgrind not re-run", "CI Apache check advisory" | CI runs all sanitizers on every push, fuzz corpus committed |

## Status

| Phase | Status |
|---|---|
| 8 | built and measured; waiting on the final full-suite and sanitizer runs |
| 9 to 13 | not started |

## Rules for every phase

* A claim about speed is made only with a before/after measurement taken the same way (see [BENCHMARKS.md](BENCHMARKS.md)),
  and a result that does not help is reported as such.
* New behaviour is opt-in or backward compatible unless a test proves otherwise.
* Every new route goes into the authorization matrix test.
* Nothing is committed with failing tests.
