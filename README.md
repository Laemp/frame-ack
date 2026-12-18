# FrameACK

**Ethernet multicast with per-receiver acknowledgements on Linux.**

PC1 sends one 2048-byte frame through a switch. PC2 and PC3 validate the
data, increment their counters and reply independently. PC1 waits for
both acknowledgements before sending the next frame.

The lab's official title is *Программное обеспечение сетевого обмена
данными (ПО «СОД»)*. The tested C++20 engine and its original binary keep
the internal name `archlab`.

## Quick start

On Linux x86-64, run this from the project root. The included executable
is checked against its SHA-256 digest before launch.

```bash
bash lab test
```

Look for `SELFTEST OK`. This runs three processes on localhost over UDP.
It checks the protocol without privileges or changes to a network adapter.

For deployment, copy only [runtime/](runtime/) to each host, or run
`make package` to create `dist/frame-ack-runtime.tar.gz`. The same launch
commands work in the full project root and the unpacked runtime. Run each
copy from a writable local Linux filesystem that permits execution.

## Three-PC experiment

Use three dedicated 1 Gb/s full-duplex Ethernet ports and an isolated
switch that passes untagged 2048-byte multicast frames. Physical runs use
Linux packet sockets (`AF_PACKET`) and a memory-mapped `TPACKET_V2`
receive ring. The launcher generates the configuration and pairs the
roles at layer 2. There is no IP setup step.

Run `bash lab check` on each host. Use `--dev NAME` if it detects multiple
eligible ports. Run the receivers first and wait for `WAIT PC2` and
`WAIT PC3`. Restart both receivers for each trial.

| Trial | PC2 | PC3 | PC1, started last |
| --- | --- | --- | --- |
| Connectivity | `bash lab 2` | `bash lab 3` | `bash lab 1 --seconds 10` |
| Standard | `bash lab 2` | `bash lab 3` | `bash lab 1` |
| Ten minutes | `bash lab 2` | `bash lab 3` | `bash lab 1 --seconds 600` |

The launcher requires Bash 4.3+, common shell utilities, iproute2,
util-linux with setpriv, tar and gzip. Use a dedicated port with authorized
access. The launcher may temporarily bring it up or raise its MTU to 2048.
Wait for cleanup and `REPORT READY` before copying the reports.
See the [setup guide](docs/usage.md) for permission modes and recovery.

## How to read the result

PC1 measures elapsed time from just before send until the later ACK.
Each receiver replies after its computation, so this interval includes
return traffic and gives an upper bound on completion time. For a cycle
to be confirmed, the bound plus the 1 µs allowance must fit within 100 µs.
A late ACK alone cannot establish a missed forward deadline.

In the [600-second field test](docs/measurements.md) all three hosts
completed **9,089,754 cycles** with zero missing ACKs. The median time to
the last ACK was **65.6 µs**. The bound confirmed **99.9727%** of cycles.
The verdict was `NOT_CONFIRMED` because 2,480 cycles remained unresolved.

The terminal histogram is built in. To review the files offline, copy
`PC1.tar.gz`, `PC2.tar.gz` and `PC3.tar.gz` into one folder, then run
these from the full project root with Python 3.8+.

```bash
bash lab verify ~/reports
bash lab hist ~/reports/PC1.tar.gz
```

`MATCH` checks consistency across the three reports. The timing verdict
is a separate field. Keep the host reports, raw logs and crash dumps private.

## Project layout

| Path | Contents |
| --- | --- |
| [runtime/](runtime/) | Standalone launcher, x86-64 executable, checksum, required shell helpers and runtime notices |
| [tools/](tools/) | Optional report readers, comparisons, detailed trials, manual configs and SSH helper |
| [include/](include/) · [src/](src/) · [app/](app/) | C++20 API, protocol implementation and CLI |
| [tests/](tests/) | Unit, loopback, launcher, packaging and configuration fuzz tests |
| [docs/](docs/) | [Quick guide in Russian](docs/FrameACK-Guide.pdf), [usage](docs/usage.md), [implementation](docs/advanced.md) and [validation](docs/validation.md) |

## Build from source

Use GNU Make, a C++20 compiler, binutils and Linux development headers.
The supplied executable remains available after a local build.

```bash
bash lab build
bash lab test
make test
make integration
bash lab bundled
```

`make` also produces `build/libarchlab.a`. Run `make kit-test` for launcher
and simulated SSH checks, `make kit-e2e` for three simulated ports, and
`make package-test` to exercise a standalone archive on Linux x86-64.
Runtime library notices are in [runtime/notices/](runtime/notices/).
