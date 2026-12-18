#!/bin/bash
# Run the shipped sender and two receivers over localhost; never touch the NIC.
set -euo pipefail
export LC_ALL=C
if (( BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] < 4 )); then set +u; fi
umask 077
app=$1
duration=${2:-2}
[[ $duration =~ ^[1-9][0-9]*$ ]] || { echo "Use a positive whole number of seconds." >&2; exit 1; }
mkdir -p results
dir=$(mktemp -d "results/test-$(date +%Y%m%d-%H%M%S)-XXXXXX")
base=$((25000+RANDOM))
group="239.255.$((RANDOM%254+1)).$((RANDOM%254+1))"
pids=()
finish() {
    for p in "${pids[@]}"; do
        if kill -0 "$p" 2>/dev/null; then kill "$p" 2>/dev/null || true; fi
        wait "$p" 2>/dev/null || true
    done
}
trap finish EXIT
trap 'exit 130' INT HUP TERM
echo "Local UDP test on one host. This checks protocol logic only. Ethernet timing is out of scope."
echo "Results $PWD/$dir"
for node in 2 3 1; do
    file=$dir/pc$node.conf
    {
        cat <<CONF
node_id=$node
local_ip=127.0.0.$node
sender_ip=127.0.0.1
interface=lo
multicast_loop=true
transport=udp
group=$group
data_port=$base
ack_port=$((base+1))
duration_s=$duration
warmup_rounds=100
wait_mode=poll
startup_timeout_ms=10000
ack_timeout_ms=1000
idle_timeout_ms=5000
summary_only=true
output_dir=$dir
CONF
        if [[ $node == 1 ]]; then echo role=sender; echo expected=2@127.0.0.2,3@127.0.0.3
        else echo role=receiver; fi
    } > "$file"
    "$app" "$file" --check
    if [[ $node == 1 ]]; then break; fi
    log=$dir/pc$node.log
    "$app" "$file" > "$log" 2>&1 &
    pids+=("$!")
    for ((i=0;i<150;i++)); do
        if grep -q "^READY node=$node " "$log"; then break; fi
        kill -0 "${pids[-1]}" 2>/dev/null || break
        sleep .025
    done
    grep -q "^READY node=$node " "$log" || { cat "$log"; exit 1; }
done
rc=0
"$app" "$dir/pc1.conf" > "$dir/pc1.log" 2>&1 || rc=$?
cat "$dir/pc1.log"
(( rc==0 || rc==3 )) || exit 1
for p in "${pids[@]}"; do wait "$p" || exit 1; done
pids=()
read -r unused rid rest < "$dir/pc1.log"
[[ $rid =~ ^[0-9]+$ ]] || exit 1
n=$(awk '/^duration=/{split($2,a,"=");split($3,b,"=");if (a[2]==b[2])print a[2]}' "$dir/pc1.log")
[[ $n =~ ^[1-9][0-9]*$ ]] || exit 1
grep -q ' missing_ack=0 end_ack=2 ' "$dir/pc1.log"
for node in 2 3; do
    grep -Fx "RECEIVER node=$node run=$rid warmup=100 data_processed=$n duplicates=0 errors=0 end=yes" "$dir/pc$node.log"
done
for ext in json hist.csv svg summary.txt; do [[ -s "$dir/run_$rid.$ext" ]]; done
echo "SELFTEST OK | $n cycles | two receivers | no loss | local logic only"
