#!/bin/sh
# Inside `unshare -Urn --map-root-user`: a private address for the goggles on lo, then the test.
ip link set lo up && ip addr add 10.77.0.1/32 dev lo
exec node "$(dirname "$0")/connect.mjs" "$@"
