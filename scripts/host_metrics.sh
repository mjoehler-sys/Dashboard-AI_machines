#!/bin/sh
printf 'hostname:%s\n' "$(hostname)"
printf 'os:%s\n' "$(uname -sr)"
cpu_model=$(awk -F': ' '/^model name/{print $2; exit}' /proc/cpuinfo)
[ -z "$cpu_model" ] && cpu_model=$(awk -F': ' '/^(Model|Hardware)/{print $2; exit}' /proc/cpuinfo)
[ -n "$cpu_model" ] && printf 'cpu_model:%s\n' "$cpu_model"
set -- $(cat /proc/uptime)
printf 'uptime_seconds:%s\n' "$1"
set -- $(cat /proc/loadavg)
printf 'load1:%s\nload5:%s\nload15:%s\n' "$1" "$2" "$3"
grep '^cpu ' /proc/stat | sed 's/^cpu /cpu:/'
awk '/^MemTotal/{printf "mem_total_kb:%s\n", $2} /^MemAvailable/{printf "mem_available_kb:%s\n", $2}' /proc/meminfo
df -P / | awk 'NR==2{gsub(/%/, "", $5); printf "disk_total_kb:%s\ndisk_used_kb:%s\ndisk_use_percent:%s\n", $2, $3, $5}'
awk -F'[: ]+' 'NR>2 && $2!="lo" && $2!=""{printf "net:%s:%s:%s\n", $2, $3, $11}' /proc/net/dev
