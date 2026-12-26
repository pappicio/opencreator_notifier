#!/bin/sh
# SBC: "NAME IP" like avahi-resolve-host-name, with what the system has.   usage: resolve.sh -4 NAME
N="$2"
ip="$(getent ahostsv4 "$N" 2>/dev/null | awk 'NR==1{print $1}')"
[ -n "$ip" ] || ip="$(avahi-resolve-host-name -4 "$N" 2>/dev/null | awk 'NR==1{print $2}')"
[ -n "$ip" ] || ip="$(resolvectl query -4 --legend=no "$N" 2>/dev/null | grep -Eo '[0-9]{1,3}(\.[0-9]{1,3}){3}' | head -n 1)"
[ -n "$ip" ] || exit 1
printf '%s\t%s\n' "$N" "$ip"
