# FrameACK validation notes

The x86-64 executable was built on Debian 13 using GCC 14.2. It is statically linked
and targets the baseline x86-64 ISA. The SHA-256 digest is in `runtime/bin/SHA256SUMS`.

## Duration and histogram checks

The launcher and executable use the same unsigned 64-bit duration model.
Three roles default to 300 seconds. Positive integers set a duration.
Zero selects a single open-ended measurement. Tests include parsing
601, 3600, 86400 and the largest unsigned 64-bit value, rejection of
invalid values, both ACK formats, and sequence counts beyond 32 bits.

The launcher integration test uses three local processes, simulated ports
and the production frame codecs. It checks a timed run, four comparison
trials, and a manual stop via SIGINT on PC1. It verifies that the receivers
exit, the summary and terminal histograms agree with the saved run count,
and the report reader flags missing reports or mismatched counters.

The release binary also runs three UDP roles over localhost. Timing on
one machine includes local scheduling. This exercise checks the program
logic only. See the [field measurements](measurements.md) for
the observed results on three real hosts. Local tests cannot reproduce
the timing of that physical setup.

## Repeatable checks

Run these in the unpacked kit directory. Only the first line is needed for a
quick local rehearsal with the bundled binary.

```bash
bash lab test
app=./runtime/bin/archlab-x86_64
[[ -x $app ]] || app=./build/bundled
bash runtime/libexec/local.sh "$app" 601
make test
make integration
make stand-test
make kit-test
make kit-e2e
make package-test
python3 tests/standkit.py --seconds 300
make fuzz-smoke
```

Developer checks require a C++20 build environment and Python 3. The last check
exercised 40,006 deterministic parser inputs under AddressSanitizer and
UndefinedBehaviorSanitizer. Leak detection was disabled in the build environment.

## University checklist

1. On each machine run `bash lab check` and, when authorized, `bash lab probe`.
2. Check three real ports, one isolated switch, 1000 Mb/s full duplex on each link,
   untagged 2048-byte frame delivery and the same release on all hosts.
3. Run a 10-second trial, then restart both receivers and run PC1 for 300 seconds.
4. Retain the role reports and a separate record of switch model, revision,
   cable layout and port numbers. Check each run ID, last ACK and CPU scheduling.
5. Only claim the ACK proof when all cycles satisfy the bound with the stated
   timing allowance and the physical conditions have been independently checked.
   A late acknowledgement alone leaves the forward deadline unresolved.
