# On the goggles: sh run.sh <mhz> <seconds> [snap]   (README.md)
# cap4 into /data/local/tmp/iqcap while the analog picture is paused; "snap" adds the ring snapshots.
cd /data/local/tmp || exit 1
chmod 755 cap4 hold
rm -rf iqcap && mkdir iqcap
if [ "$3" = snap ]; then ./hold "./cap4 $1 $2 iqcap/stream.cs8 iqcap"; else ./hold "./cap4 $1 $2 iqcap/stream.cs8"; fi
