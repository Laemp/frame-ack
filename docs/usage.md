# FrameACK · Linux Ethernet timing lab

PC1 sends a single 2048-byte group
frame through an isolated switch. PC2 and PC3 each validate the frame,
increment their own counter and send a reply. PC1 waits for both replies
before sending the next frame. There is no need to assign IP addresses,
edit a config or start SSH for a local launch.

Use the same executable and launcher version on every PC. Keep previous
reports in their own directory. The standalone kit covers all physical
roles, probes, self-tests and report export. Use the full project for
building, remote operation and offline analysis.

## First launch

Copy the full frame-ack.tar.gz archive to each participant’s home directory. Use separate
local working directories if the lab uses network home directories. Extract
a fresh copy once per host on a Linux drive that allows execution. Start a
terminal in the home directory. Use docs/FrameACK-Guide.pdf for printing, or open docs/FrameACK-Guide.html offline.

```bash
cd ~
tar -xzf frame-ack.tar.gz
cd frame-ack
bash lab check
bash lab test
```

For the runtime-only archive, use frame-ack-runtime.tar.gz and the frame-ack-runtime directory instead.
On later launches of the full project just enter `cd ~/frame-ack`. Use `bash lab help` for
options. The optional `bash lab test` checks three local UDP processes in two
seconds. It makes no changes to the Ethernet port. Look for SELFTEST OK.
If you have access to an authorized isolated Ethernet port, use
`bash lab probe` to test the local packet socket, multicast membership and
TPACKET_V2 receive ring. This can temporarily raise MTU or bring up the port.
It sends no lab frames. PORT PROBE OK confirms local access only.
A normal role already uses the same mechanisms. The probe is optional.
`bash lab check` and `bash lab test` never request privileges.

## On three computers

Plug all three into one dedicated gigabit switch. Start receivers first.
Wait for `WAIT PC2` and `WAIT PC3` before starting PC1. The program pairs
the roles, warms up for 100 cycles and runs for the duration selected on PC1.
Start the receivers again for each new row.

| Run | PC2 | PC3 | PC1, started last |
|---|---|---|---|
| Connectivity check | `bash lab 2` | `bash lab 3` | `bash lab 1 --seconds 10` |
| Compare reply sizes | `bash lab 2 --compare` | `bash lab 3 --compare` | `bash lab 1 --compare` |
| Full test with standard replies | `bash lab 2` | `bash lab 3` | `bash lab 1` |
| Full test with short replies | `bash lab 2` | `bash lab 3` | `bash lab 1 --compact` |
| Extended rehearsal, 10 minutes | `bash lab 2` | `bash lab 3` | `bash lab 1 --seconds 600` |
| Manual stop | `bash lab 2` | `bash lab 3` | `bash lab 1 --seconds 0` |

The standard three-PC test lasts 300 seconds. PC1 accepts a positive whole
number of seconds with no application time cap. A timed run has one warmup,
one run ID and one END exchange. Both receivers learn the duration from PC1.
All modes keep DATA at 2048 bytes. Use the shorter ACK only if it helps.

For a single open-ended run choose `--seconds 0`. After MEASURING, press
Ctrl+C once on PC1 when ready to finish. Let it collect the last replies,
send END and save the reports on all hosts. Leave PC2 and PC3 running until
they exit. A second interrupt can abort the exchange. Manual runs are
diagnostic. Interrupting a timed run early leaves it incomplete.

The receivers wait up to five minutes for PC1. PC1 waits up to 20 seconds
for ready replies. These timeouts apply only to startup. Expect MEASURING and then quiet until the trial ends.
On PC1 compare sent and completed, missing_ack=0 and end_ack=2. The two
receivers must each show duplicates=0 errors=0 end=yes and the same run ID.
A successful exchange can still report NOT_CONFIRMED.

## Terminal histogram

PC1 prints an English ASCII histogram after each measurement without any
per-packet printing. Separate columns count replies from each receiver.
The Last ACK column counts complete cycles by the time of the later reply.
Bars show its distribution. A plus sign marks a tiny nonzero share.
The right endpoint belongs to each bin. The 100 us bin edge is separate
from the 99 us proof cutoff, which includes a 1 us allowance.

To revisit results, use Python 3.8 or later. `bash lab hist` shows the latest
local summary or replays PC1.tar.gz if there are no local summaries.
`bash lab hist ~/reports/PC1.tar.gz` replays all summaries from that
archive. You can also pass one run JSON with its sibling .hist.csv.
The built-in histogram printed during a normal launch needs no Python.

## Reports to take away

After each local physical launch, allow time for restoration, then wait for
REPORT READY. Copy PC1.tar.gz, PC2.tar.gz and PC3.tar.gz from the respective
kit directories. Each archive is replaced atomically on the next save and
contains this role's attempts in the current working directory. Keep a fresh
directory for a different stand. Old raw results remain on the host.
Use a separate USB folder for each set of reports. REPORT READY can also
appear after a failed start. Check the duration and matching counters before
counting a trial as complete.

If a check, probe or build failed, use the role number, e.g. `bash lab save 2`.
This command works without an executable, Ethernet link, root or Python. Supply `--dev NAME` to select one
port when saving manually. Otherwise the manual report lists local wired
adapters. With missing archive tools, keep the results folder and review it
locally. It can contain unredacted network identifiers.

The report contains index.txt, host.txt, launch status, system and port
snapshots (when available), role logs and configurations. PC1 also includes
summary JSON, SVG, histogram CSV and text when generated. Check, probe and
local test logs are separate. A snapshot can contain the OS, CPU, memory,
board and firmware models, logical CPU, governor, driver, bus IDs, link
state, MTU, IRQ affinity, hardware timestamp support and cumulative counters.
Optional tools like ethtool improve coverage. Compare before.txt and after.txt.
The lab snapshots run outside measurement. System timestamps can differ
between PCs. Use the run IDs to pair results.

The collector runs locally without elevated commands. It does not query
host or account names, serial numbers, unrelated home files or IP address
assignments. It filters log lines and masks common MAC address formats on
export. Interface names, hardware models, timestamps, protocol addresses
and driver information remain. Review the archives before sharing.
Nothing is uploaded. Record the switch model, revision and port mapping
separately, preferably with cables labeled by role.

Optional offline cross-check on a machine with Python 3.8+ after copying
all three report files to one folder, without extracting them:

```bash
bash lab verify ~/reports
```

Use `bash lab verify` if all three files are in the kit directory. MATCH
indicates consistent IDs, counts, histograms, timing verdict and termination.
CHECK flags an incomplete or inconsistent attempt. Inspect each line even if
another attempt matched. Verify hardware topology and clock accuracy separately.

## Common issues

| Message or symptom | Next action |
|---|---|
| Permission denied, noexec | Extract the original tarball on a writable local drive that permits execution. Ask the lab administrator if execution is restricted. |
| Missing tools | Ask for Bash, coreutils, awk, grep, sed, tar, gzip, iproute2 and util-linux with setpriv and ambient capabilities. |
| Cannot run the program | Run `uname -m`. On non-x86-64 try `bash lab build`, then `bash lab test`. This needs make, binutils, Linux headers and a C++20 compiler. |
| Select a dedicated Ethernet port | Repeat with the name from the list, e.g. `bash lab 2 --dev enp3s0`. Keep that argument for the same host. |
| No dedicated physical port | Confirm that this is a separate authorized lab port. A default route, bridge, VLAN parent or Wi-Fi is excluded. Keep the campus connection intact. |
| No link or incorrect speed | Check the gigabit switch and cable. Retry after link negotiation. This experiment expects exactly 1000 Mb/s full duplex. |
| Cannot raise MTU | Check access and driver support for MTU 2048. A port with MTU already at least 2030 is kept unchanged. Do not reduce DATA. |
| Operation not permitted, authentication error | Ask staff for approved lab privileges. If su is authorized, try `bash lab probe --su`. |
| No ready reply or no invitation | Check distinct roles, same release and channel, correct NIC, untagged segment, multicast and 2048-byte frames. Restart PC2 and PC3 first. |
| ACK timeout | Save all reports. Check the receiver logs, NIC error counters and the link. A timeout means the exchange did not complete. |
| No physical test allowed | Run `bash lab test` and `bash lab save N` with the assigned number. These preserve diagnostics for the next session. |

## On a laptop and one desktop

Use the laptop as PC2 and the desktop as PC1. The names are lab roles,
independent of the IP addresses used to manage the computers.

1. On the laptop, run `bash lab 2 --compare`.
2. Once it prints `WAIT PC2`, run `bash lab 1 --two --compare` on the desktop.
3. For a single 10 s run use `bash lab 2` and `bash lab 1 --two`. To test one
   short-reply run add `--compact` only on PC1.

### Both commands from the laptop

This option assumes a working SSH connection to an x86-64 desktop, a
previously verified host key, and a management connection that can stay up
throughout the test. If SSH uses the lab cable, set an MTU of at least 2030
at both ends before launching remotely. An existing MTU of 3000 is fine.
Only the laptop needs the unpacked archive.

In terminal 1, for the previously tested RTL8153B on USB 3.x, run

```bash
cd ~/frame-ack
bash lab 2 --compare --rx128
```

Use `bash lab 2 --compare` instead if the adapter or the driver differs, or to
keep the current receive setting. In terminal 2, after `WAIT PC2`, run

```bash
cd ~/frame-ack
bash tools/remote lab@192.168.77.2 1 --two --compare --su
```

SSH may ask for the lab account password more than once. The su prompt is
for the desktop root password. Omit `--su` if that account uses sudo. The
helper sends only the included x86-64 executable, its checksum and the
launch scripts. It uses a fresh directory, starts the role and copies the
results back to `results/remote-*/results/`. Neither copy is deleted. If
SSH fails, run the desktop command on the desktop itself. The helper
does not configure SSH. Run locally on both hosts when using custom builds.

## Reading the comparison

Every participant needs `--compare`. PC1 runs four trials of 10 seconds in
the order 118, 64, 64, 118 bytes per reply. Set `--seconds 5` on PC1 to
shorten each trial to five seconds. Each comparison trial needs a positive duration.
Each role keeps its chosen CPU. Setup and warmup start again before each
measurement. The standard reply remains the default to keep a baseline.

Look at the table at the end of `pc1.log`. Compare both middle rows with
both outer rows. More cycles per second means faster turnover. Lower P99
and P99.9 mean shorter delays in the slow tail. Check the maximum, count
above 100 us and proof percentage as well. A consistent improvement on
these PCs is more useful than one unusually fast run. Keep the cable,
direction, CPU, driver settings and background load fixed when comparing.

PC1 measures U from just before sending DATA until it observes the last
required ACK. A receiver sends its ACK after computing. U includes that
return trip. With correct nodes, the completion time is bounded above by U
subject to clock uncertainty. The lab uses a 1 us allowance by default.
It is an assumption, without independent calibration on the target system.

- A cycle is confirmed if every U plus 1 us is at most 100 us.
- If U is between 99 and 100 us, excluding 99 us, it is within the raw
  threshold but the allowance leaves the cycle unconfirmed.
- U over 100 us alone cannot prove that computation was late. Do not divide U
  by two. Short replies can improve the bound without changing forward time.
- The graph uses microseconds (us). The comparison rounds each percentile
  up to 0.1 us. The threshold counters and maximum use original nanoseconds.

## Files and exit codes

Each role prints its output directory. Keep matching run IDs from all PCs.
On PC1, open the SVG chart and the text summary. The JSON stores the verdict,
run parameters, ACK totals and cycle percentiles. The histogram CSV stores
one row per receiver and a row for node 0 with the last ACK per complete
cycle. PC1 reports total ACK counts across receivers and a separate count
of confirmed cycles. Each receiver must report the same data count as PC1.
Expect zero losses, errors and duplicates and one END reply per receiver.

| Result | Meaning |
|---|---|
| `PASS_BOUND`, 0 | All cycles were confirmed. Check that the full three-PC setup and 300 s duration apply. |
| `NOT_CONFIRMED`, 3 | The exchange completed. Some cycle times remain unresolved. |
| `FAIL_PROTOCOL_OR_INCOMPLETE`, 2 | Check the reason and the role logs. A setup error can also exit with 2 before creating a report. |
| Launcher exit 4 | Verify the original port settings in port.txt. |
| `COMPARISON COMPLETE`, 0 | All four diagnostic trials completed. Check each individual timing verdict. |

## Hardware and recovery

- Use Linux with Bash 4.3+, standard core utilities, awk, grep, sed, tar,
  gzip, iproute2 and util-linux (setpriv with ambient capabilities). The included executable is static
  x86-64. No compiler or Python is needed to run the kit on x86-64.
  On a different Linux architecture, run `bash lab build` with make and a
  C++20 compiler. `bash lab bundled` selects the included build again.
- The dedicated Ethernet port must support 1000 Mb/s full duplex, multicast
  and MTU >= 2030. The switch must pass untagged 2048-byte frames. The
  physical run uses Linux AF_PACKET and TPACKET_V2. PACKET_IGNORE_OUTGOING
  is an optional optimization. Source, destination and channel checks apply
  on older kernels too. Security policy and kernel support vary by host.
- Run as an ordinary user with sudo or add `--su` for root authentication.
  A root console works too. The launcher uses setpriv for CAP_NET_RAW on
  the lab process. It does not install permanent capabilities. If administrators
  have already authorized direct CAP_NET_RAW access and prepared an UP port
  with MTU >= 2030, use `--prepared` on that host. This mode never runs
  sudo, su or setpriv, and never changes the port. It grants no new rights.
- Multiple eligible ports require a choice when detection is ambiguous.
  Check `bash lab check`, then use e.g. `bash lab 2 --dev enp3s0`. The launcher
  excludes wireless ports, bridge members and ports carrying a default route.
  If other teams share the setup, use a distinct `--channel N` from 1 to
  254 and the same N on all your machines.
- The process spins on one selected logical CPU during measurement. Use
  `--cpu N` to fix that CPU across launches. No system-wide CPU changes
  are made. No changes to IP, routes, VPN, EEE, power profiles or IRQs.
- A down port may be brought up. MTU below 2030 is temporarily raised to
  2048. The optional `--rx128` requires ethtool, r8152, RTL8153B firmware
  and a USB link of at least 5000 Mb/s. It temporarily requests rx-usecs
  128 and verifies readback. This number controls a driver setting.
  Omit it on university desktops and on a USB 2.0 adapter.
- Wait for cleanup, including any password prompt. On exit or Ctrl+C the
  launcher attempts to restore its changes on the original adapter. After
  power loss, forced termination or an adapter change, match the MAC and
  interface against `port.txt`. For an interrupted change, restore only
  recorded values using `sudo ethtool -C NAME rx-usecs OLD_RX_USECS` and
  `sudo ip link set dev NAME mtu OLD_MTU` as appropriate. Bring the port
  down only if it was originally down and is still dedicated to this lab.

The [Linux packet socket manual](https://man7.org/linux/man-pages/man7/packet.7.html) explains the raw socket access requirements.

See [the developer guide](advanced.md) for the library, detailed
measurements, configuration parser tests and crash demonstration.
