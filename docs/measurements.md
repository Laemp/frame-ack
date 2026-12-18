# Three-host measurements

Three Linux hosts shared a dedicated gigabit Ethernet switch. All three
ports reported 1000 Mb/s full duplex, the igb driver and a test MTU of
2048. Each trial used 2048-byte multicast DATA frames, 118-byte unicast
ACKs and 100 warmup cycles excluded from the results.

The table reports time to the last acknowledgement on PC1. Each row
represents one complete trial. Percentiles are rounded up to 0.1 µs.

| Seconds | RX coalescing setting (rx-usecs) | Completed cycles | Cycles/s | Median (µs) | P99 (µs) | Confirmed cycles |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 120 | 3 | 465,098 | 3,875.81 | 257.8 | 260.2 | 1 |
| 60 | 0 | 909,300 | 15,154.99 | 65.6 | 68.1 | 909,019 |
| 600 | 0 | 9,089,754 | 15,149.59 | 65.6 | 68.1 | 9,087,274 |

The receiver totals agree with PC1 in each trial. All three trials ended
with `NOT_CONFIRMED`. The setting above came from the recorded port
state. The default launcher does not change it. The trials differed in
length, so the numbers alone do not isolate the effect of this setting.

## Ten-minute run

PC1 received 18,179,508 DATA acknowledgements and both END replies.
There were no missing or duplicate acknowledgements and no receiver errors.
P99.9 was 72.6 µs and the maximum was 4,599.126 µs.

| Time to the later ACK | Cycles | Interpretation |
| --- | ---: | --- |
| At most 99 µs | 9,087,274 | Confirmed including the 1 µs allowance |
| Above 99 µs through 100 µs | 63 | Insufficient margin |
| Above 100 µs | 2,417 | Forward completion time unresolved |

A cycle includes two replies. The slower reply determines the cycle's
bound, so adding per-receiver counts would double-count some cycles.
PC1 uses a single local clock. Reply transmission and processing contribute
to the measurement. These observations cannot establish an exact one-way
delay or a hard real-time guarantee.

## Provenance

The three role reports for each trial matched by run ID and counters using
`bash lab verify`. The executable recorded on all three hosts had SHA-256
`dc5b8e631f23bc05b13fcf78ead1eb39752866b4560c69e86d7facd72311e1a9`.
It is the ArchLab Plus executable distributed in this repository. The new
directory layout and launcher paths were tested locally after the field run.

Only aggregate data is included here. Host snapshots, port identifiers,
raw archives and timestamps stay outside the repository.
