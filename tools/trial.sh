#!/usr/bin/env bash
# Run as your ordinary lab account. No root shell or persistent file capabilities.
set -euo pipefail
export LC_ALL=C
cd -- "$(dirname -- "$0")/.."
die(){ printf '%s\n' "$*" >&2; exit 2; }
[[ $EUID != 0 ]] || die 'Run this as lab (receiver) or your laptop user. Exit the root shell first.'
[[ -x ./build/archlab ]] || die 'Build first with make -j2'
case ${1-} in
  pc1|pc1-two) config=pc1-two; targets=(2); local_id=1 ;;
  pc1-three) config=pc1-three; targets=(2 3); local_id=1 ;;
  pc2) config=pc2; targets=(1); local_id=2 ;;
  pc3) config=pc3; targets=(1); local_id=3 ;;
  *) die 'Usage: bash tools/trial.sh pc1|pc1-three|pc2|pc3 [suite|udp|l2|l2-bypass] [seconds] [CPU|auto|free]' ;;
esac
mode=${2:-suite}
seconds=${3:-10}
cpu=${4:-auto}
[[ $seconds =~ ^[1-9][0-9]*$ ]] || die 'Use positive whole seconds for a timed trial'
case "$mode" in
  suite) args=(--suite) ;;
  udp|l2|l2-bypass) args=(--transport "$mode") ;;
  *) die 'Invalid transport' ;;
esac
if [[ $cpu == auto ]]; then cpu=$(bash runtime/libexec/pick-cpu.sh); fi
if [[ $cpu == free && $mode != suite ]]; then :
elif [[ $cpu =~ ^[0-9]{1,4}$ ]]; then args+=(--cpu "$cpu")
else die 'Use a CPU index, auto or free (free only for a single run)'
fi
ip_self=192.168.77.$local_id
iface=$(ip -o -4 addr show | awk -v want="$ip_self" 'split($4,a,"/") && a[1]==want{print $2}')
[[ -n $iface && $iface != *$'\n'* ]] || die "Need exactly one interface with $ip_self"
printf 'Node %s | %s | CPU candidate %s | %s\n' "$local_id" "$iface" "$cpu" "$mode"
ip -br link show dev "$iface"
if command -v ethtool >/dev/null; then
  ethtool "$iface" 2>/dev/null | grep -E 'Speed:|Duplex:|Link detected:' || true
  ethtool -c "$iface" 2>/dev/null | grep -E '^rx-usecs:' || true
  ethtool --show-eee "$iface" 2>/dev/null | grep 'EEE status:' || true
fi
for target in "${targets[@]}"; do
  dst=192.168.77.$target
  ping -n -4 -I "$iface" -M do -s 2002 -W 2 -c 1 "$dst" >/dev/null ||
    die "Check MTU, profile and connectivity: ping -I $iface -4 -M do -s 2002 -c 2 $dst"
  ip -4 neigh show to "$dst" dev "$iface"
done
mkdir -p results
log="results/trial_${config}_$(date +%Y%m%d_%H%M%S)_$$.log"
cmd=(./build/archlab "tools/configs/$config.conf" "${args[@]}" --seconds "$seconds")
if [[ $mode != udp ]]; then
  [[ -x /usr/bin/setpriv ]] || die 'Need setpriv (util-linux)'
  # The only executable with a transient extra capability is archlab.
  # Numeric uid/gid and all variable arguments have been checked above.
  cap=(/usr/bin/setpriv "--reuid=$(id -u)" "--regid=$(id -g)" --clear-groups
       --bounding-set=-all,+net_raw --inh-caps=-all,+net_raw --ambient-caps=-all,+net_raw --no-new-privs)
  if [[ $local_id == 1 ]]; then
    cmd=(sudo -- "${cap[@]}" "${cmd[@]}")
  else
    printf -v launch '%q ' "${cap[@]}" "${cmd[@]}"
    cmd=(su --shell /bin/bash -c "exec $launch" root)
  fi
fi
printf 'Log %s\n' "$log"
set +e
"${cmd[@]}" 2>&1 | tee "$log"
statuses=("${PIPESTATUS[@]}")
set -e
((statuses[1]==0)) || die 'Cannot save console log'
rc=${statuses[0]}
if [[ $local_id == 1 && $mode == suite ]]; then
  python3 tools/compare.py "$log" || exit 2
fi
exit "$rc"
