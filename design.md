# garnet and quartz-core

garnet is init only. It runs as Linux PID 1 and supervises processes.
An opaque scope supplied by quartz-core groups processes for supervision
and teardown. Garnet has no login, desktop, or session registry.
quartz-core owns login, seats, session lifecycle, power policy, and service
authorization. GNOME and native clients use the libquartz C API to reach
quartz-core. corundum supplies permission decisions. quartz-core translates
authorized operations into requests on a private garnet interface.

## Boot and deployment

The bootloader and initramfs select and mount the atomic deployment before
garnet starts. The Scheme deployment compiler validates service definitions and
emits a versioned, read-only manifest in that deployment. PID 1 consumes data
and executes absolute binary paths with explicit argument lists. The same
manifest travels with the base when it is rolled back.

Each service declares an ID, an executable and argument list, a system or
session scope, execution credentials, required dependencies, a readiness mode,
and start and stop deadlines. Restart policy is either never or on failure,
with a fixed retry budget and backoff. Unknown dependencies and cycles fail
deployment validation. garnet validates the boot manifest again and keeps the
serial recovery console available if boot-critical services fail.

## Supervision

garnet tracks stopped, starting, ready, stopping, and failed states. Simple
services become ready when exec succeeds. Services with a genuine readiness
condition signal it over an inherited socket using `quartz_service_ready`.
A child dying before readiness
fails its start. Required dependents wait for readiness and stop when their
dependency loses readiness. Explicit stop suppresses restart.

garnet reaps all adopted children. Each service instance has a cgroup v2
boundary for descendant cleanup. The initial VM milestone can exercise
foreground test services in process groups, with cgroup-based cleanup required
before the reference desktop. Normal shutdown stops dependents before their
dependencies, sends SIGTERM, applies deadlines, then kills remaining processes.
garnet syncs storage and hands the final power action to the kernel.

### Service definition and lifecycle

For example, a deployment can express the following system service. The
compiler writes the declaration into the boot manifest. The native
`garnet --check` command validates fields and the dependency graph on the
build host. PID 1 repeats validation when it reads the staged manifest.

```scheme
(service
  (id "example")
  (scope system)
  (uid 1000)
  (gid 1000)
  (mode manual)
  (exec "/usr/libexec/quartz/example")
  (args ("--foreground"))
  (requires ("system-bus"))
  (ready notify)
  (start-ms 10000)
  (stop-ms 5000)
  (retries 3)
  (window-ms 60000))
```

The initial manifest has one dependency relation. A required service must
be ready before its dependent starts. If a required service loses readiness,
garnet stops its dependents and suspends their starts until recovery. Explicitly
stopped dependents stay stopped. Retry budgets count automatic attempts against
a monotonic clock. A service whose budget is exhausted stays failed until an
authorized explicit start. Service definitions use foreground processes and
contain no shell hooks. stdout and stderr go to a deployment-selected logging
provider, with the serial console available during early boot.

An instance belongs to the system, a user, or a particular login session.
User-scoped services can be shared by that user's concurrent sessions.
Session-scoped services, including the compositor, are stopped at logout.
User-scoped services are stopped when that user's last session ends.
Persistent user files and gems remain in their current writable locations.

## Control and authority

garnet starts quartz-core with an inherited Unix socket. The versioned private
protocol carries bounded messages for start, stop, status, lifecycle events,
and shutdown. Commands refer to declared service IDs and supervisor-issued
instance handles. The protocol has no arbitrary executable or shell-command
operation. Status can be queried after a channel reconnect, and clients can
refresh their state if an event stream is interrupted.

quartz-core authenticates clients using the local connection credentials and
binds each operation to the caller and session. It asks corundum for the
relevant decision and fails closed for permissions it cannot establish.
quartz-core can crash and restart without dropping the running desktop or its
services. On reconnect it rebuilds its view from garnet and its session
providers. garnet continues supervising during the outage.

### Private link

Use a connected Unix socket pair per quartz-core process. garnet keeps its
end and passes the other end into the child at exec. A replacement quartz-core
gets a fresh pair and performs a version handshake and a state snapshot.
The socket is never advertised to apps and is closed before quartz-core
starts other programs. The first protocol serializes requests and replies.
Each packet has explicit versioned wire fields independent of C struct layout.
After reconnecting, quartz-core can query the services it tracks by name and
scope. The supervisor retains the latest 128 sequenced state and exit events.
If a peer falls behind that window, garnet returns an explicit gap and the
current sequence so the peer can refresh the statuses it tracks.

### quartz-core and corundum

quartz-core owns the session record and maps a trusted login provider's
authenticated identity to a user, seat, runtime directory, and session
service set. It asks garnet to start and stop those services. Authentication
stays in the login provider through PAM. Device discovery, graphics drivers,
networking, and the session bus stay with their existing providers.

Each libquartz connection has an authenticated local peer. For sandboxed
apps, the launch broker supplies a connection bound to the app and its launch
instance. A request's claimed app ID never establishes identity. corundum
evaluates that identity, the requested action and resource, and any user
grant. quartz-core enforces the decision where it controls the operation.
Confinement itself is enforced by kernel policy, including service roles for
the base and a sandbox for gems. An unavailable authorization provider causes
protected operations to fail closed. PID 1's boot and shutdown machinery can
still operate independently of the desktop.

GNOME and the quartz CLI use the same grant names and policy. GNOME can
present a trusted prompt or file picker. A one-file grant returns an opened
descriptor scoped to the app launch. Revocation blocks subsequent access
through the broker and closes any access still held by the broker. A process
that already received a descriptor may retain it until its launch ends.
The UI and CLI report when ending that launch is required. Foreign runtime path
translation is handled by the subsystem integration and needs its own tests.

### Public C contract

libquartz is the public C17 library for OS services. mica supplies the libc
and ordinary operations on a descriptor once it has been granted.
quartz-contract owns the published ABI and behavioral tests. The public API
uses opaque handles, fixed-width status codes, and explicit resource ownership.
It exposes no Linux PID, unit name, or garnet wire identifier as a service
identity. A handle is bound to its authorized connection and can be released.
When a connection goes away, the client must reopen it and reacquire handles.

The first public surface opens a local connection, resolves a permitted
service by its published ID, starts or stops it when authorized, and reads its
state. Start acknowledges an accepted operation. Readiness is observed
separately through status. Repeating start on a desired-running instance is
safe and does not create another process. Repeating stop on a stopped instance
is safe. Define stable outcomes for invalid arguments, denied access, missing
visible services, temporarily unavailable providers, stale handles, and
unsupported operations. Clients without visibility receive the same result
for hidden and absent services.

Publish the exact C declarations and ownership rules before building the
archived test client. Reserve compatible additions for new functions or
explicitly versioned structures. Keep notifications, seats and session
controls, and access grants as distinct parts of the same library. A release
gate exercises the archived client against the shipped library and services.

## GNOME integration

The GNOME path starts with GDM/PAM authentication, a user runtime directory,
a session bus, a Wayland session, and seat access to graphics and input. Audit
the pinned GNOME revision for the exact manager calls needed by GDM,
gnome-session, Mutter, and GNOME Shell. Keep the libquartz integration patches
small and continue syncing the forks with upstream. Ordinary desktop buses
remain available to applications that use them. The official combination is
garnet with GNOME on Wayland, subject to the VM acceptance test.

For GNOME Shell, Mutter, and every quartz fork, keep the upstream tracking
branch synchronized with the original repository. Keep quartz changes as
explicit patches on a separate integration branch. Build official images from
a pinned upstream revision plus the tested quartz patch series. On update,
reapply the series, resolve conflicts in the patches, run the acceptance
checks, and pin the resulting build. Record which upstream calls each quartz
patch replaces so it can be dropped when upstream provides the needed
interface. Use the quartz interfaces for integration, with no systemd adapter.
Store the actual patch files, application order, and upstream pin in
`quartz-system/patches/<component>/`. The fork's integration branch is built
from the same series.

For the pinned GNOME version, record the actual hooks at each boundary.

| Boundary | Acceptance evidence |
| --- | --- |
| GDM and PAM | Greeter authenticates, creates a session with quartz-core, launches the requested user session, and closes it at logout. |
| gnome-session | Session startup orders the required components, exposes the user bus, reports readiness, and tears down session-scoped processes. |
| Mutter and GNOME Shell | Wayland starts with the correct seat and permitted graphics and input access. Lock and unlock preserve the session. |
| Desktop services | Files launches, notifications appear, and the trusted picker gives a confined test app access to only the selected file. |
| Failure and recovery | A failed graphical login leaves serial recovery available. Reboot and rollback preserve the user's home files and installed gems. |

## First testable milestone

Boot a separate x86-64 QEMU profile from the existing prototype with garnet as
PID 1 and a serial console. Bring up a minimal quartz-core and drive a declared
test service through a compiled libquartz client. Show start, readiness, exit,
bounded restart after a forced crash, and clean shutdown. Restart quartz-core
mid-test and verify the service survives and remains queryable. Verify an
unprivileged client cannot start a restricted service.

Then complete GNOME login, Files launch, logout, and relogin in the same profile.
Keep the existing GNOME preview bootable throughout. Archive the exact compiled
public API test client and rerun it after a base update and after a GNOME or
init component update. Compare its checksum and verify the documented outcomes.

## Repository responsibilities

| Repository | Deliverable |
| --- | --- |
| garnet | C17 PID 1, service supervisor, manifest reader, and private control transport. |
| quartz-core | Policy-facing system daemon, session and seat state, and provider integration. |
| libquartz | Public C ABI and local client transport. |
| quartz-security | corundum policy, confinement, grant broker, and denied-access tests. |
| quartz-contract | Published ABI and behavior, validation tests, and archived client binaries or reproducible test artifacts with pinned digests. |
| quartz-system and quartz-deploy | Manifest generation and image wiring, separate QEMU profile, and atomic deployment and rollback tests. |
| GNOME component forks | Integration patches and upstream revision pins. |
