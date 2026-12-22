# Consecutive multitap polls

Gregware-p wrote the [earlier polling change](https://github.com/Gregware-p/psxrecomp/commit/73c83fba2daacd86aa7d2d655963745540d05300)
and [dual-port test](https://github.com/Gregware-p/psxrecomp/commit/a3d3d40c6d9e590ce9d7f0b2141bbee67ea06db6)
in [Gregware-p/psxrecomp](https://github.com/Gregware-p/psxrecomp)
and remains the Git author of the SIO change here.

The test keeps the per-port transaction sequence and slot checks. The
runtime follows the [PSX-SPX Method 1 table](https://psx-spx.consoledev.net/dev/ps1/sio/controllersandmemorycards/controller-and-memory-card-multitap-adaptor/)
for repeated reads, zero commands and clearing REQ. The earlier
unconditional dual-tap behavior and the assumption that a zero-filled
transfer requests another full report are excluded. Mixed commands in
slots B through D still need hardware confirmation.

On master at `e59d6f7a`, the revised fixture failed 27 checks with one tap
and 49 with two. After rebuilding, all three digital command CTests passed.
Standalone port-swap and memory-card tests also passed with a local alias
for the older fixtures' byte-read stub.
