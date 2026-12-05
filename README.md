# garnet

## Service logging

Garnet captures combined service stdout and stderr and records service starts
and exits with the service ID, UID, and session. The supervisor queues up to
64 records and forwards them over a private channel to quartz-core. If the
queue fills, the oldest records are dropped and garnet reports the count to
core. Supervision does not wait for the log reader.

See [the garnet and quartz-core design](design.md) for boot, supervision,
authorization, and the first VM acceptance tests.

garnet is the Linux init and process supervisor for quartz. It runs as
PID 1, starts declared boot services and quartz-core, reaps children, and
performs orderly shutdown.

## Service management

The supervisor starts and stops system, user, and login-session services,
reports status and recent lifecycle events, and applies bounded restart policies. User services can be
shared across a user's sessions. quartz-core controls session lifetime
over the private socket. Login policy and public service authorization
live with quartz-core and corundum.

GNOME and native apps use [libquartz](https://github.com/quartz-os-org/libquartz)
for service operations. [quartz-core](https://github.com/quartz-os-org/quartz-core)
checks permissions and forwards the request to garnet over a private
control interface. quartz-core is the second program in this design.
It owns the desktop-facing policy for login, seats, power, and desktop
notifications and can delegate to existing providers.

## First milestone

Boot an isolated x86-64 QEMU guest with garnet as PID 1. Start a
harmless test service through quartz-core, observe its status and exit,
check bounded restart behavior, and verify clean shutdown. Keep the
existing GNOME preview available for desktop reference while developing
the garnet profile. The first quartz service API implementation uses
garnet directly.

## Build and boot

Run `make` to build garnet by itself and `make install` to install it in
`PREFIX/sbin`. Set `DESTDIR` to stage the installation. Run `make check`
on Linux with Python 3 to test the manifest and the private control protocol.

An initramfs should mount the selected deployment, prepare the console,
mount cgroup v2 at `/sys/fs/cgroup`, then exec garnet with absolute paths
to quartz-core and the service manifest. An optional third path names a
trusted recovery shell. Without that path garnet remains at PID 1 if the
manifest is invalid or a critical service exhausts its boot retries.
The explicit `--process-groups` option is for development without a writable
cgroup mount. Regular boot requires cgroup v2.

Garnet reads a tab-separated manifest from the selected deployment. The
header is `garnet-v1`. Blank lines and lines starting with `#` are ignored.
Every record contains these fields in order.

| Field | Values |
| --- | --- |
| Service ID | Up to 31 lowercase letters, digits, dots, underscores, and hyphens. |
| Scope | `system`, `user`, or `session`. |
| UID and GID | Two numeric fields. The manifest UID is used for system services. User and session services take their UID from quartz-core. The manifest supplies the primary GID and supplementary groups are cleared. |
| Start mode | `manual`, `auto`, or `critical`. Automatic and critical services are system-scoped. |
| Readiness | `exec` for successful exec, or `notify` for an explicit `R` byte on the descriptor in `GARNET_READY_FD`. |
| Start and stop deadlines | Two fields in milliseconds. |
| Restart policy | Two fields. Maximum automatic retry attempts followed by the retry window in milliseconds. Zero attempts disables restart. |
| Dependencies | Comma-separated service IDs or `-`. Dependencies may be in the same or a broader scope. |
| Command | Absolute executable path followed by one tab-separated field per argument. |

Validate a generated manifest with `garnet --check path`. The VM fixture
in `test/services.scm` is a working example. This version accepts 64 service
definitions, 256 live or retained instances, and up to 15 explicit arguments
per service. It emits no shell commands and runs without a Scheme interpreter.

On the build host, `guile compile-manifest.scm test/services.scm` emits
the corresponding manifest to stdout. The compiler reads the declarations as
data. Run `garnet --check` on the generated file before staging the deployment.

## QEMU integration test

Clone `quartz-core`, `libquartz`, and `quartz-contract` beside this repository.
On a Linux host with a C17 compiler, static libc, Guile, cpio, and QEMU, run
`make check-vm KERNEL=/absolute/path/to/bzImage`. Use an x86-64 kernel with
initramfs, devtmpfs, and serial console support. The initramfs and serial log
are under `build/`. This guest is independent of the GNOME preview.

The fixture verifies dependency ordering across three services, cleanup of a
descendant that leaves its process group, denial for another UID, survival of
the same service process after quartz-core restarts, bounded crash retries,
and orderly poweroff. The VM client still uses the prototype quartz-core UID
policy and static libquartz build. GNOME login, corundum, and the published
cross-release shared-library ABI belong to the separate integration work.

## Contributing

Read the [contribution guidelines](CONTRIBUTING.md) before proposing a change.

## License

Original quartz code and documentation in this repository are available under the [MIT License](LICENSE). Third-party material and upstream-derived patches remain subject to their applicable licenses and notices.
