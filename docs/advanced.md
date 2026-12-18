# Library and diagnostics

## Production path

The public C++20 API lives in `include/archlab.hpp`. Run `make -j2` to
produce `build/libarchlab.a` and `build/archlab`. Use `bash lab build` to
select the new executable for local launches. A static AMD64 release can
be rebuilt with `make -B portable` when static system libraries are available.
The remote helper always transfers the bundled binary.

- `src/config.cpp` implements `read_config` and `parse_config`. Validate a
  file without opening a socket with `./build/archlab tools/configs/pc1-two.conf --check`.
  Physical auto-pairing configurations are generated under each results
  directory. IP fields in these files are logical identifiers. The actual
  link uses the selected device and peer MAC addresses.
- `src/join.cpp` exchanges full-size invitations and readiness replies on
  the selected channel. The invitation announces the duration, receiver
  count, run ID, ACK format and comparison step. Use the same release on
  every node. A role mismatch can require restarting all participants.
- `SenderTransport` and `ReceiverTransport` provide the I/O API. On L2 the
  sender stages a DATA packet once. Keep the view returned by `stage` on
  the same sender and update the header in place. Sending a different
  buffer replaces staged contents. On UDP the caller owns the storage.
  A received `DatagramView` is valid only until the next receive operation
  or transport destruction. Copy it if long-term ownership is required.
- `src/ethernet.cpp` uses a TPACKET_V2 receive ring mapped into user space.
  The normal transmitter still calls send. The optimization removes a
  repeated application copy. It does not imply zero-copy hardware or a
  complete bypass of Linux. The receiver still validates the entire DATA
  body. No promiscuous mode is required.
- `run_sender` and `run_receiver` in `src/run.cpp` implement the stop-and-wait
  exchange. Each receiver increments a real atomic counter before replying.
  A valid reply must match the channel, MAC, node, run, sequence and type.
  PC1 sends the next frame only after all expected replies and counter
  checks. A missing reply stops the run. There are no per-frame disk writes
  or console messages during measurement.
- `src/summary.cpp` exports SVG and text. `Summary` counts raw thresholds
  and fixed 100 ns bins. The fine bins are used in memory to find
  nearest-rank percentiles. Values over 1000 us share an overflow bucket.
  The raw maximum is retained even for large spikes. The standard kit
  saves aggregate counts. It cannot reconstruct exact individual samples.
  For saved summaries, `python3 tools/report.py PATH_TO_JSON` validates
  the matching .hist.csv and regenerates the SVG and text at the same
  base path. Use a copy if you want to keep the original presentation.

## Frame accounting

All lengths include the Ethernet FCS. Preamble and inter-frame gap are
outside the frame. The network adapter normally supplies the 4-byte FCS.
No VLAN tags are assumed.

| Frame | Ethernet header | Channel tag | Body | FCS | Total |
|---|---:|---:|---:|---:|---:|
| DATA | 14 | 28 | 2002 | 4 | 2048 |
| Standard ACK | 14 | 28 | 72 | 4 | 118 |
| Compact ACK | 14 | 12 | 34 | 4 | 64 |

The DATA body includes a 40-byte internal header. Numeric fields use
network byte order. Setup messages use a 64-bit duration in seconds.
The launcher and all receivers must use this release. Zero selects manual
stop by one Ctrl+C on PC1 after measurement starts. Both histogram bin
counts and sequence numbers use 64 bits.

The 64-byte reply includes a node, type, 64-bit run ID, sequence and
processed count, 16-bit duplicate and error counts, 64-bit completion
time and 32-bit processing interval. Short runs use two 32-bit fields for
sequence and count. Once sequence exceeds the 32-bit range, a flag selects
a single 64-bit sequence. The receiver first checks that its processed count
equals the sequence for DATA or the sequence minus one for END. An inconsistent
reply is rejected. Compact mode is for automatic L2 pairing with ACK timing
only. PC1 selects it using `--compact`. It is used in the middle two comparison
trials.

At 1 Gb/s, serializing 2048 bytes alone takes 16.384 us per link. Cutting
54 reply bytes saves 0.432 us of serialization on one link. This does not
predict total delay through a switch, NIC, USB controller or scheduler.

## Development tests

```bash
make -j2
make test
make integration
make stand-test
make kit-test
make frame-cost
```

These tests cover parsing, frame sizes, enrollment with one and two
receivers, short and standard ACKs, malformed frames, role conflicts,
timing boundaries, packet ring handling, the local UDP path, a missing
ACK, simulated launcher cleanup and a simulated SSH transfer. The CPU
microbenchmark compares two ways of preparing identical DATA frames in
a warm cache. It excludes the network. `bash lab test` is the two-second
self-test. For a five-minute local logic check, use
`bash runtime/libexec/local.sh ./runtime/bin/archlab-x86_64 300` on x86-64. If extraction lost the executable bit, run `bash lab bundled` and `bash lab test` first, then use `./build/bundled` as the executable path. For ten minutes, replace 300 with 600.

## Optional detailed logging

The standard launcher keeps fixed-size histograms and writes results after
measurement. Optional full CSV logging uses batches of 524288 records and
temporary storage. The space required increases with the run length.
Spilling batches during a detailed trial may perturb its timing. Use the
standard launcher to measure performance.

The separate manual experiments in `tools/trial.sh` use assigned IPv4
addresses 192.168.77.1, .2 and optionally .3 on a dedicated network.
The configs in `tools/configs/` belong to this manual mode. Match IP suffixes
to role numbers and set MTU >= 2030 beforehand. The automatic launcher
does not have this IP requirement.

Build first with `make -j2`. Start `bash tools/trial.sh pc2 l2 10 auto`,
then `bash tools/trial.sh pc1 l2 10 auto`. For three roles also start PC3
and select `pc1-three` on the sender. The second argument is a transport
name, one of `udp`, `l2`, `l2-bypass` or `suite`. The optional CPU is last.
UDP uses IPv4 multicast. The manual L2 variants require an existing peer
neighbor entry. The bypass variant requests PACKET_QDISC_BYPASS and can
drop frames under load. Keep detailed comparisons short to limit temporary file sizes.

For these detailed CSV files only, use `python3 tools/analyze.py FILE.csv`
or `python3 tools/timing_paths.py FILE.csv`. The timing path estimates are
conditional on assumptions about the relative clock rates. The real-time
clock mode requires an independently established clock error bound. The
standard kit uses one sender clock and does not require synchronization.

## Configuration testing and debug exercise

`make fuzz-smoke` runs 40006 deterministic inputs against the local
configuration parser using ASan and UBSan. `make fuzz` uses Clang with
compiler-rt and libFuzzer for 30 seconds on that same parser. See
`build/fuzz.log`. Neither test requires Ethernet.

For the deliberate crash exercise, use an ordinary user in a separate
shell. The following commands trigger SIGABRT in the debug build only.

```bash
make debug
ulimit -c unlimited
cat /proc/sys/kernel/core_pattern
./build/archlab-debug --crash
```

If systemd collects cores, identify the new PID with
`coredumpctl list archlab-debug` and replace PID in
`coredumpctl dump PID --output=core.archlab`. For a core file written by
the kernel, use its actual path. Inspect it with
`gdb -q ./build/archlab-debug core.archlab -ex bt -ex quit`.
Find `archlab::intentional_crash`. Keep raw dumps private because they
may contain process memory. There is no need to change core_pattern.
