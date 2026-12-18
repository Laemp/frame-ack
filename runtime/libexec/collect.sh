#!/bin/bash
# Offline stand report. Run with the same user as lab. No sudo, scans or uploads.
set -uo pipefail
export LC_ALL=C
export PATH=/usr/sbin:/usr/bin:/sbin:/bin:/run/current-system/sw/bin
umask 077
# Run from the launcher's selected working directory.
runtime=$(cd -- "$(dirname -- "$0")/.." && pwd -P) || exit 1
net=/sys/class/net
usage() {
    echo 'Usage: bash lab save 1|2|3 [--dev NAME]'
    echo 'Create PC1.tar.gz, PC2.tar.gz or PC3.tar.gz in the kit directory.'
}
die() { echo "Report error. $*" >&2; exit 1; }
read_value() {
    local v=''
    if [[ -r $1 ]] && { IFS= read -r v < "$1" || [[ -n $v ]]; } 2>/dev/null; then
        printf '%s' "$v"
    fi
    return 0
}
field() {
    local x
    x=$(read_value "$2")
    if [[ -n $x ]]; then printf '%s=%s\n' "$1" "$x"; fi
}
query() {
    # Limit optional queries if a system helper is stuck.
    if command -v timeout >/dev/null; then timeout 2 "$@" 2>/dev/null
    else "$@" 2>/dev/null; fi
}
port_info() {
    local port=$1 p=$net/$1 f x irq path n driver
    printf '\n[Ethernet %s]\n' "$port"
    if [[ ! -d $p ]]; then echo 'present=no'; return; fi
    for f in operstate carrier speed duplex mtu flags tx_queue_len carrier_changes carrier_up_count carrier_down_count; do
        field "$f" "$p/$f"
    done
    [[ -e $p/master ]] && echo "master_present=yes"
    for f in rx_packets tx_packets rx_bytes tx_bytes rx_dropped tx_dropped rx_errors tx_errors rx_crc_errors rx_length_errors rx_missed_errors rx_fifo_errors tx_fifo_errors collisions; do
        field "$f" "$p/statistics/$f"
    done
    for f in vendor device subsystem_vendor subsystem_device revision numa_node local_cpulist current_link_speed current_link_width; do
        field "$f" "$p/device/$f"
    done
    driver=$(readlink "$p/device/driver" 2>/dev/null || :)
    [[ -n $driver ]] && echo "kernel_driver=${driver##*/}"
    if [[ -r $p/device/../idVendor ]]; then
        field usb_mbps "$p/device/../speed"
        field usb_vendor "$p/device/../idVendor"
        field usb_product "$p/device/../idProduct"
        field usb_power "$p/device/../power/control"
    fi
    local list
    for f in rx tx; do
        list=("$p"/queues/"$f"-*)
        if [[ -d ${list[0]:-} ]]; then echo "${f}_queues=${#list[@]}"; fi
    done
    n=0
    for path in "$p"/device/msi_irqs/* "$p"/device/irq; do
        [[ -e $path ]] || continue
        irq=${path##*/}
        if [[ $irq == irq ]]; then irq=$(read_value "$path"); fi
        [[ $irq =~ ^[1-9][0-9]*$ ]] || continue
        field "irq_${irq}_cpus" "/proc/irq/$irq/effective_affinity_list"
        if (( ++n >= 64 )); then break; fi
    done
    if command -v ip >/dev/null; then
        query ip -d -o link show dev "$port" |
          awk '{for(i=1;i<NF;i++)if($i~/^(minmtu|maxmtu|qdisc|numtxqueues|numrxqueues)$/)print $i"="$(i+1)}'
        # No gateway, route or address values are written to the report.
        for f in 4 6; do
            if x=$(query ip -o "-$f" route show table all dev "$port"); then
                if grep -Eq '(^|[[:space:]])(default|0\.0\.0\.0/0|::/0)([[:space:]]|$)' <<<"$x"; then
                    echo "ipv${f}_default_route=yes"
                else echo "ipv${f}_default_route=no"; fi
            else echo "ipv${f}_default_route=unknown"; fi
        done
    fi
    if command -v ethtool >/dev/null; then
        query ethtool -i "$port" | grep -E '^(driver|version|firmware-version|bus-info):'
        query ethtool "$port" | grep -E '^[[:space:]]+(Speed|Duplex|Port|Auto-negotiation|Link detected|MDI-X):'
        query ethtool -c "$port" | grep -E '^(Adaptive RX|rx-usecs|rx-frames|tx-usecs|tx-frames):'
        query ethtool --show-eee "$port" | grep -E '^[[:space:]]*(EEE status|Tx LPI):'
        query ethtool -T "$port" | grep -E '(hardware-|software-|PTP Hardware Clock)'
        query ethtool -k "$port" | grep -E '^(rx-checksumming|tx-checksumming|generic-receive-offload|large-receive-offload|generic-segmentation-offload|tcp-segmentation-offload|rx-fcs|rx-vlan-offload|tx-vlan-offload):'
        query ethtool -g "$port" | grep -A 6 '^Current hardware settings:' | grep -E '^(RX|TX):'
    else echo 'ethtool=unavailable'; fi
    return 0
}
snapshot() {
    local dev=${1:-} cpu=${2:-} f p tool n=0 model
    printf 'ArchLab Plus | host snapshot | UTC %s\n' "$(date -u '+%F %T')"
    echo "kernel=$(uname -srm)"
    if [[ -r /etc/os-release ]]; then grep -E '^(PRETTY_NAME|ID|VERSION_ID)=' /etc/os-release; fi
    echo "bash=$BASH_VERSION"
    echo "selected_port=${dev:-automatic}"
    echo "selected_cpu=${cpu:-automatic}"
    if (( EUID == 0 )); then echo "account=root"; else echo "account=regular"; fi
    for tool in bash sha256sum awk grep sed mktemp tee tar gzip ip setpriv sudo su ethtool make g++; do
        if command -v "$tool" >/dev/null; then echo "tool_$tool=present"
        else echo "tool_$tool=missing"; fi
    done
    if command -v setpriv >/dev/null; then query setpriv --version | head -1; fi
    if command -v ip >/dev/null; then query ip -Version | head -1; fi
    if command -v systemd-detect-virt >/dev/null; then
       echo "virtualization=$(query systemd-detect-virt || :)"
    fi
    if command -v sha256sum >/dev/null; then
        (cd -- "$runtime" && {
            for f in lab libexec/collect.sh bin/archlab-x86_64; do
                if [[ -f $f && ! -L $f ]]; then sha256sum "$f"; fi
            done
        })
        if [[ -f build/local && ! -L build/local ]]; then sha256sum build/local; fi
    fi
    printf '\n[System]\n'
    for f in sys_vendor product_name board_vendor board_name bios_vendor bios_version bios_date; do
        field "$f" "/sys/class/dmi/id/$f"
    done
    if [[ -r /proc/cpuinfo ]]; then
        awk -F: '/^(vendor_id|model name|cpu family|model[ \t]+:|stepping|microcode|cpu cores|siblings|Hardware|CPU implementer|CPU part)/ && !seen[$1]++ {print}' /proc/cpuinfo
    fi
    if [[ -r /proc/meminfo ]]; then grep -E '^(MemTotal|MemAvailable|SwapTotal|SwapFree):' /proc/meminfo; fi
    if [[ -r /proc/self/status ]]; then grep -E '^(Cpus_allowed_list|NoNewPrivs|Seccomp):' /proc/self/status; fi
    if command -v lscpu >/dev/null; then
        query lscpu | grep -E '^(Architecture|CPU\(s\)|On-line CPU\(s\) list|Thread\(s\) per core|Core\(s\) per socket|Socket\(s\)|NUMA node\(s\)|CPU max MHz|CPU min MHz|Hypervisor vendor):'
    fi
    field clocksource /sys/devices/system/clocksource/clocksource0/current_clocksource
    field realtime /sys/kernel/realtime
    field smt /sys/devices/system/cpu/smt/active
    for f in online isolated nohz_full; do field "$f" "/sys/devices/system/cpu/$f"; done
    if [[ -r /proc/loadavg ]]; then awk '{print "load_1_5_15=" $1,$2,$3}' /proc/loadavg; fi
    if [[ $cpu =~ ^[0-9]{1,4}$ ]]; then
        p=/sys/devices/system/cpu/cpu$cpu
        for f in core_id physical_package_id thread_siblings_list; do field "$f" "$p/topology/$f"; done
        for f in scaling_driver scaling_governor energy_performance_preference scaling_min_freq scaling_max_freq scaling_cur_freq; do
            field "$f" "$p/cpufreq/$f"
        done
    fi
    if [[ -n $dev ]]; then port_info "$dev"
    else
        for p in "$net"/*; do
            [[ -d $p/device && ! -d $p/wireless && ! -d $p/phy80211 && $(read_value "$p/type") == 1 ]] || continue
            f=${p##*/}
            [[ $f =~ ^[A-Za-z0-9][A-Za-z0-9._-]{0,14}$ ]] || continue
            port_info "$f"
            (( ++n >= 12 )) && break
        done
        if (( !n )); then echo "No physical Ethernet port visible in sysfs."; fi
    fi
    return 0
}
redact() {
    sed -E 's/([0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}/[MAC]/g; s/enx[0-9a-fA-F]{12}/enxREDACTED/g; s@/(home|Users)/[^ /]+@/home/USER@g; s@[[:cntrl:]]@ @g'
}
validdev() { [[ -z $1 || $1 =~ ^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,14}$ ]]; }
if [[ ${1:-} == --snapshot ]]; then
    validdev "${2:-}" || die 'Invalid device name.'
    [[ -z ${3:-} || $3 =~ ^[0-9]{1,4}$ ]] || die 'Invalid CPU.'
    snapshot "${2:-}" "${3:-}" 2>/dev/null | redact
    exit $?
fi
role=${1:-}
[[ $role == [123] ]] || { usage; exit 1; }
shift
dev=''
if [[ $# == 2 && $1 == --dev ]]; then dev=$2; shift 2; fi
(( ! $# )) && validdev "$dev" || { usage; exit 1; }
for t in tar gzip sed mktemp; do command -v "$t" >/dev/null || die "Missing $t. Keep the results directory."; done
temp=$(mktemp -d .stand-XXXXXXXX) || die "Extract the kit into a writable local directory."
trap 'rm -rf -- "$temp"' EXIT
trap 'exit 130' INT HUP TERM
label=PC$role
dest=$temp/$label
mkdir -p "$dest" || die 'Cannot create report directory.'
snapshot "$dev" 2>/dev/null | redact > "$dest/host.txt" || die 'Snapshot failed.'
{
    echo "ArchLab Plus | $label"
    echo 'The switch, cabling and patch panel cannot be inferred from a host.'
    echo 'Record switch model/revision and PC-to-port mapping separately.'
    echo 'Configuration addresses in auto_pair mode are labels, not system IP settings.'
    echo 'Counters in snapshots are cumulative. Compare the same interface before and after.'
    echo 'Local UDP self-tests and port probes do not establish physical timing.'
    echo 'Missing values usually indicate unsupported or restricted system queries.'
} > "$dest/about.txt"
count=0
# Allow only files generated by this launcher. Never recurse into unrelated directories.
if [[ -d results && ! -L results ]]; then
    for dir in results/pc"$role"-* results/probe-* results/check-* results/test-*; do
        key=${dir##*/}
        [[ -d $dir && ! -L $dir && $key =~ ^(pc[123]|probe|check|test)-[0-9]{8}-[0-9]{6}-[A-Za-z0-9]{6}$ ]] || continue
        for file in "$dir"/*; do
            [[ -f $file && ! -L $file ]] || continue
            name=${file##*/}
            if [[ $key == test-* ]]; then
                [[ $name =~ ^pc[123]\.log$ ]] || continue
            else
                [[ $name =~ ^(before\.txt|after\.txt|port\.txt|status\.txt|check\.txt|probe\.log|pc$role\.conf|pc$role\.log|run_[0-9]+\.(json|summary\.txt|hist\.csv|svg))$ ]] || continue
            fi
            size=$(wc -c < "$file") || continue
            if ((size > 2097152)); then echo "Skipped large file $key/$name" >> "$dest/about.txt"; continue; fi
            mkdir -p "$dest/$key" || die 'No space for report.'
            if [[ $name == *.log ]]; then
                # Keep the program's messages only. Exclude any authentication banners.
                sed -nE '/^(WAIT PC|PC1 |Ready PC|Lab addresses |PORT PROBE |ACK size |READY |RECEIVER |receiver |sender |RUN |TRIAL |MEASURING|CYCLES |RESULT |Last ACK |duration=|max ACK |CSV |META |INTERMEDIATE |EXTENDED |MANUAL |ACK histogram |PC[23] [|] P50 | +Range +PC| +([0-9]+-[0-9]+|<=25|>1000) +[0-9]+ |Complete cycles: |ACK time includes |ERROR: |COMPARISON |proof% | *# +ACK| +[1-4] +[0-9]+ )/p' "$file" |
                    redact > "$dest/$key/$name" || die "Cannot read $key/$name."
            else
                redact < "$file" > "$dest/$key/$name" || die "Cannot read $key/$name."
            fi
            ((count+=1))
        done
    done
fi
{
    echo "ArchLab Plus | $label | saved attempts"
    for item in "$dest"/*/status.txt; do
        [[ -f $item ]] || continue
        parent=${item%/*}
        printf '\n[%s]\n' "${parent##*/}"
        grep -E '^(Stopped|started_utc|device=|channel=|final_stage|exit_code|restoration_failed|CHECK OK)' "$item" || :
        for log in "$parent"/*.log; do
            [[ -f $log ]] || continue
            grep -E '^(PORT PROBE OK|ERROR:|RUN |RESULT |duration=|CYCLES |RECEIVER |COMPARISON COMPLETE)' "$log" || :
        done
    done
} > "$dest/index.txt"
if grep -q -- '--numeric-owner' <<<"$(tar --help 2>&1)"; then
    tar --numeric-owner -czf "$temp/bundle.tar.gz" -C "$temp" "$label" || die "Cannot create archive."
else
    tar -czf "$temp/bundle.tar.gz" -C "$temp" "$label" || die "Cannot create archive."
fi
tar -tzf "$temp/bundle.tar.gz" >/dev/null || die "Archive check failed."
[[ ! -d $label.tar.gz && ! -L $label.tar.gz ]] || die 'Destination is a link or directory.'
mv -f -- "$temp/bundle.tar.gz" "$label.tar.gz" || die 'Cannot save archive.'
echo "REPORT READY | $label.tar.gz | $count diagnostic and result files plus host details"
echo "Keep this file from $label. Review it before sharing. No data was uploaded."
