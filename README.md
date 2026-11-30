# garnet

garnet is the planned Linux init and process supervisor for quartz. Its
first implementation will run as PID 1, start the essential boot services
and quartz-core, reap children, and perform orderly shutdown.

## Service management

The supervisor will start and stop system and per-user services, report
status and exit events, and apply bounded restart policies. Both scopes
use the same garnet program. The Scheme deployment selects garnet and
supplies its boot service definitions.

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

This repository starts with the design. The supervisor and VM integration
are pending.
