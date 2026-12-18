# User callbacks invoked while holding internal locks

> **Status.** Analysis and proposal. Item A was a confirmed deadlock and is
> fixed on this branch, with a regression test. Item C is fixed. Items B,
> D and E are open for discussion. Line numbers refer to branch `smenon/RemoveMutexes`.

## 1. Summary

In several places vsomeip calls application-supplied code (handlers,
predicates, completion callbacks) while it holds one or more of its own
mutexes. The user code is arbitrary. It may call back into the vsomeip API,
block on its own synchronization, or wait for another vsomeip callback.
Each of these can deadlock, and none of them is visible to the user, who
has no way to know which locks are held when their handler runs.

There is one confirmed self-deadlock (A) and four places where the risk
is real but depends on what the handler does (B–E).

## 2. The rule we should adopt

**Never invoke user code with an internal lock held.** Under the lock, copy
out whatever the callback needs (the handler object, its arguments, a
decision). Then release the lock and invoke it.

Corollaries:

- **Notifications** (fire-and-forget handlers) go to the application's
  dispatch strand, like availability, message and state handlers already
  do. Then they run on the thread the user expects, serialized with every
  other handler.
- **Predicates** (handlers whose return value we need: SD acceptance,
  synchronous subscription handler) must run inline. Run them with no
  locks held, and compute their inputs before taking any lock.
- **A mutex protects data, not a sequence of calls.** If an operation
  needs to be atomic across a callback, that's a state machine and should
  be modelled as one. Example: the "send this subscription ack exactly
  once" decision is now `remote_subscription_ack::try_finish()` instead of
  a recursive lock held across `send_subscription_ack`.

## 3. Why this is worse than it looks

### 3.1 Users synchronizing across callbacks

A common application pattern: handler X sets a promise or condition
variable, and handler Y, or the application's main thread, waits for it.
If X runs inline on an io thread under internal lock L, and Y's path into
vsomeip needs L, the two block each other. From the user's point of view
they did nothing wrong. They used the public API from their own
callbacks.

### 3.2 Shutdown and thread joins

`application_impl::shutdown()` does, in order:

1. Wait for the handler currently running on `dispatch_strand_` to finish
   (`its_idle_future.wait()`, application_impl.cpp ~1792).
2. `routing_->stop()`.
3. `io_.stop()`, then `join()` every io thread (~1815).

Any thread stuck in a user callback that waits on an internal lock, or
holds one while the user waits on something, makes step 1 or step 3 hang
forever. Inline callbacks on io threads are the worst case: the stop
thread can't interrupt them, and `io_.stop()` doesn't unblock a thread
waiting on a mutex. Because these hangs need a particular interleaving,
I expect they show up as rare, unreproducible "stuck on shutdown" reports.
Strands help only if the callback actually goes through the strand. The
inline ones below bypass it.

### 3.3 Locks held for a whole SD message

`service_discovery_impl::on_message` holds `check_ttl_mutex_` and
`sessions_received_mutex_` for the entire message. That covers
deserialization, every entry, and every call into the routing manager:
`add_routing_info`, `expire_services`, `on_remote_subscribe`, and so on.
Anything inline under those calls, user code included, runs with both
locks held. Until today `subscribed_mutex_` was held this way too (see
section 6).

## 4. Findings

### A. Routing-ready handler under `on_state_change_mutex_` (confirmed deadlock)

`routing_manager_impl::on_net_interface_or_route_state_changed` (netlink
thread) takes `on_state_change_mutex_` and calls `start_ip_routing()`,
which invokes `routing_ready_handler_()` inline:

```cpp
// routing_manager_impl.cpp ~4058
{
    std::scoped_lock its_lock(on_state_change_mutex_);
    ...
    if (is_external_routing_ready()) {
        if (!routing_running_) {
            start_ip_routing();          // -> routing_ready_handler_()
        }
```

If the handler calls `app->set_routing_state(RS_RESUMED)`, which is the
obvious thing to do when routing becomes ready,
`routing_manager_impl::set_routing_state` takes `on_state_change_mutex_`
again (~3937). That mutex is a plain `std::mutex`, so the netlink thread
deadlocks against itself. Every later netlink event and route change is
lost with it.

`routing_manager_impl::offer_service` takes the same mutex (~615), so
offering a service from the handler deadlocks too. That's how the
regression test reproduces it.

**Fixed.** `start_ip_routing()` no longer invokes the handler.
`on_net_interface_or_route_state_changed` records that it started IP
routing and invokes `routing_ready_handler_` after the lock scope closes,
the same way it already handled `switch_to_resumed`. The non-netlink
`start()` path invokes it right after `start_ip_routing()`. One visible
difference: the handler now runs after SD has started and pending offers
have been initialized, rather than before. So when it runs, routing
really is ready.

Regression test:
`fake_socket_tests/test_routing_ready_handler.cpp` offers a service from
the routing-ready handler. It uses its own config (`conf/routing_ready.json.in`,
SD disabled), so the fake netlink "interface up" event makes routing
ready. Before the fix it hangs: the offer never returns and the router's
shutdown blocks until the test times out. After the fix it completes in
about 20 ms.

Still worth considering: post `routing_ready_handler_` to the
application's dispatcher, so it behaves like every other notification
handler instead of running on the netlink io thread.

### B. Synchronous subscription handler under `update_remote_subscription_mutex_` (+ SD locks)

```
service_discovery_impl::on_message           [check_ttl_mutex_, sessions_received_mutex_]
 -> handle_eventgroup_subscription
  -> routing_manager_impl::on_remote_subscribe   [update_remote_subscription_mutex_] (~3110)
   -> send_subscription (~3125 / ~3161)
    -> host_->on_subscription(...)              // routing host offers the service itself
     -> application_impl::on_subscription
      -> user subscription_handler(...)         // inline, on the SD io thread
```

`on_remote_unsubscribe` (~3194, via `send_unsubscription`) and the
subscription-expiry path (~3460, via `send_expired_subscription`) have
the same shape.

Consequences:

- A slow subscription handler stalls all SD processing on the node, for
  every service, for as long as it runs.
- A handler that waits for anything that needs SD, the routing manager
  or the dispatcher, such as another handler setting a promise, can
  deadlock, and then shutdown hangs (3.2).
- The handler runs on an io thread, not the dispatcher, unlike every
  other application handler. That's surprising in its own right.

`application_impl::on_subscription` itself is fine: it copies the handler
out of `subscription_mutex_` before calling it. The problem is entirely
in what the callers hold.

**What the lock is for.** The header comment says
`update_remote_subscription_mutex_` exists to "synchronize
update*remote_subscription() and send*(un)subscription()". I read that as
ordering: an unsubscribe for an eventgroup shouldn't overtake the
subscribe that's still being forwarded. That's a real requirement, but a
mutex held across a callback is the wrong tool for it. The eventgroup's
remote-subscription state (`pending` / `acked` / `expired`, already
tracked in `remote_subscription`) is where the ordering belongs. A late
answer for a superseded subscription can be recognized and dropped by
id.

**Fix (minimal).** Release `its_update_lock` before `send_subscription`
in all three paths. The `eventgroupinfo` update and the id assignment
stay under the lock; forwarding happens after.

**Fix (proper).** Narrow the SD `on_message` locks (E) so this path
isn't under them either. Consider dispatching the synchronous
subscription handler through the strand with an async completion, as the
async variant already does.

### C. Security update handlers under `security_update_handlers_mutex_`

`routing_manager_stub::on_security_update_timeout` (~2145) and
`on_security_update_response` (~2344) both do:

```cpp
std::scoped_lock<std::recursive_mutex> its_lock(security_update_handlers_mutex_);
auto found_handler = security_update_handlers_.find(_id);
if (found_handler != security_update_handlers_.end()) {
    found_handler->second(state);          // user code, lock held
    security_update_handlers_.erase(found_handler);
}
```

This is why that mutex is recursive. A handler that issues another policy
update goes back into `add_pending_security_update_handler` (~2038) and
locks it again. It also calls the handler while the map iterator is live,
so a re-entrant insert that rehashes or erases would be undefined
behaviour if the container weren't a node-based map.

**Fixed.** `take_pending_security_update_handler()` moves the handler out
and erases the entry under the lock, and both callers invoke it after the
lock is released. `security_update_handlers_mutex_` is now a plain
`std::mutex`. Because the entry is erased under the lock, only one of the
timeout and response paths can ever claim the handler, so it still runs
exactly once.

### D. SD acceptance and reboot notification handlers under the SD message locks

Both run inside `service_discovery_impl::on_message` with
`check_ttl_mutex_` and `sessions_received_mutex_` held:

- `reboot_notification_handler_(ip)` (~1022). A pure notification.
- `sd_acceptance_handler_(remote)` (~1075). A predicate. Its only input is
  the sender address.

**Fix.**

- Reboot: remember that a reboot was detected, and invoke (or post) the
  handler after `on_message` has released its locks.
- Acceptance: evaluate it once, before taking any lock, from `_sender`
  alone. Today it's evaluated lazily on the first entry. Evaluating it
  for an empty message is harmless.

### E. `on_subscribe_ack` / `on_subscribe_nack` (partially fixed)

`handle_eventgroup_subscription_ack` and `_nack` used to call
`host_->on_subscribe_ack` / `on_subscribe_nack` (and endpoint
`restart()`) while holding `subscribed_mutex_`. As of the
`subscribed_mutex_` de-recursion they gather their state under the lock
and call out afterwards. They're still called from inside `on_message`,
so they're still under the two SD message locks. Same root cause as D.

**The underlying fix for B, D and E** is to narrow the SD `on_message`
locks to what they actually protect:

- `sessions_received_mutex_` guards the `sessions_received_` map. It's
  needed only for the reboot and session-sequence checks at the top of
  `on_message` (`is_reboot`, `check_session_id_sequence`), not for entry
  processing.
- `check_ttl_mutex_` keeps the TTL timer from expiring services while a
  message is refreshing them. `check_ttl()` uses `try_to_lock` and skips a
  round if `on_message` is busy. That's a legitimate concern, but it's
  about the routing info's TTL state, and it can be handled where that
  state lives (`update_routing_info` vs. `add_routing_info`) rather than
  by freezing the SD thread for a whole message.

## 5. Checked and fine

- **Availability and state handlers:** `application_impl` queues them to
  the dispatch strand.
- **Synchronous subscription handler, at the application layer:**
  `application_impl::on_subscription` copies the handler out of
  `subscription_mutex_` first. The problem is the callers (B).
- **ACL `message_acceptance_handler_`:** a predicate called from
  `routing_manager_impl::on_message` via `is_acl_message_allowed`, with
  no locks held.
- **`routing_state_handler_`:** called from `set_routing_state` after its
  scoped locks have been released.

## 6. Context: related changes on this branch

- `subscribed_mutex_` (SD) is now a plain `std::mutex`, and the public
  `get_subscribed_mutex()` is gone. It was recursive because `on_message`
  held it across calls into the routing manager that called back into
  `subscribe` / `unsubscribe_all` / `on_endpoint_connected`. The routing
  manager locked it from outside only to keep a lock order with its own
  `pending_subscription_mutex_`.
- `remote_subscription_ack::mutex_` is now private, plain and
  internal. `get_lock()` is gone. The "send exactly once" decision is
  `try_finish()`.

Those were the same pattern as this document, applied to internal
callbacks instead of user ones: a lock held across a call into another
component that can come back.

## 7. Opinion

I don't think the original locking was protecting anything that needed a
lock held across the callback. The pattern looks like "make this whole
function atomic", applied to functions that grew to call out to other
components and, eventually, to user code. Recursion was then added to make
the resulting re-entry stop deadlocking. Each recursive mutex we've looked
at so far (`subscribed_mutex_`, `remote_subscription_ack`,
`security_update_handlers_mutex_`) has turned out to be a symptom of
exactly that.

The user-facing contract should be simple: _your handler is never called
with a vsomeip lock held, and you may call any vsomeip API from it._ We
can't make that promise today. Getting there is mostly mechanical: copy
out, unlock, call. The only parts that need real design are the two SD
message locks (E) and the subscribe/unsubscribe ordering in B. Both are
better expressed as explicit state than as long-held mutexes.

## 8. Suggested order

| Order | Item                                                              | Size                        |
| ----- | ----------------------------------------------------------------- | --------------------------- |
| 1     | A. Routing-ready handler outside `on_state_change_mutex_`         | Done                        |
| 2     | C. Security handlers outside their lock; mutex made non-recursive | Done                        |
| 3     | B. Release `update_remote_subscription_mutex_` before forwarding  | Small–medium                |
| 4     | D. Acceptance and reboot handlers outside the SD message locks    | Small                       |
| 5     | Narrow the SD `on_message` locks (fixes the rest of B, D, E)      | Medium; needs network tests |
