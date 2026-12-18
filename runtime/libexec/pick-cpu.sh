#!/usr/bin/env bash
# A read-only heuristic. Penalize a core that services Ethernet/USB IRQs,
# including the other logical CPU of an SMT pair. No irqbalance changes.
set -euo pipefail
export LC_ALL=C
allowed=$(awk '/^Cpus_allowed_list:/ {print $2}' /proc/self/status)
irqs=$(awk -v nic="${1:-__none__}" '
  NR==1{for(i=1;i<=NF;i++){cpu[i]=$i;sub(/^CPU/,"",cpu[i])}n=NF;next}
  /xhci|XHCI|r8169|r8152/ || index($0,nic)>0 {
    for(i=1;i<=n;i++) if($(i+1)+0>0) print cpu[i]
  }' /proc/interrupts 2>/dev/null | sort -nu | paste -sd, -) || irqs=
proc_stat(){ awk '/^cpu[0-9]+ /{sub(/^cpu/,"",$1);print $1, $2+$3+$4+$7+$8+$9}' /proc/stat; }
before=$(proc_stat)
sleep 0.25
after=$(proc_stat)
{
  printf '%s\n' "$before" | awk '{print "a",$0}'
  printf '%s\n' "$after" | awk '{print "b",$0}'
  while read -r cpu ticks; do
    file=/sys/devices/system/cpu/cpu"$cpu"/topology/thread_siblings_list
    peers=$cpu
    if [[ -r $file ]]; then read -r peers < "$file"; fi
    printf 'c %s %s\n' "$cpu" "$peers"
  done <<<"$after"
} | awk -v allow="$allowed" -v irq="$irqs" '
function expand(s,t,  a,b,n,i,k) {
  n=split(s,a,",")
  for(i=1;i<=n;i++){
    if(a[i]=="")continue
    if(split(a[i],b,"-")==1)b[2]=b[1]
    for(k=b[1]+0;k<=b[2]+0;k++)t[k]=1
  }
}
BEGIN{expand(allow,ok);expand(irq,hot);best=-1}
$1=="a"{old[$2]=$3}
$1=="b"{load[$2]=$3-old[$2]}
$1=="c" && ($2 in ok) && $2 < 1024 {
  delete siblings; expand($3,siblings)
  cost=0
  for(k in siblings)cost+=load[k]+((k in hot)?1000:0)+(k==0?500:0)
  if(best<0 || cost<lowest){lowest=cost;best=$2}
}
END{if(best<0)exit 1;print best}'
