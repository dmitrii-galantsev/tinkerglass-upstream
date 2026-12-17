# On the goggles: sh run-with-hook.sh <mhz> <seconds> <bursts> <outdir> [pause s]   (README.md, "With another tree's hook")
# From the directory that holds cap4, hold and radio_hook.bin (build-with.sh). Inside one hold: the hook loaded,
# <bursts> recordings of <seconds> into <outdir>/bNN.cs8, [pause s] apart, then the installed hook loaded again (stock if that fails).
# Start it detached (setsid), so that it does not end with the adb session.
cd "$(dirname "$0")" || exit 1
VIEW=/vendor/tinkerglass/current/mods/analog/bin/analog_view
HOOK=/vendor/tinkerglass/current/mods/analog/assets/radio_hook.bin
[ -x "$VIEW" ] && [ -f "$HOOK" ] && [ -f radio_hook.bin ] || { echo "missing analog_view, the installed hook or radio_hook.bin"; exit 1; }
[ -d "$4" ] || { echo "no directory $4"; exit 1; }
chmod 755 cap4 hold
cat > inner.sh <<EOF
echo "load capture hook \$(date +%T)"
if ! $VIEW load $PWD/radio_hook.bin; then echo "load failed"; $VIEW load $HOOK || $VIEW stock; exit 1; fi
i=1
while [ \$i -le $3 ]; do
  n=\$(printf %02d \$i)
  echo "burst \$n \$(date +%T.%N) \$(grep MemAvailable /proc/meminfo)"
  ./cap4 $1 $2 $4/b\$n.cs8 || echo "burst \$n: cap4 failed"
  i=\$((i + 1))
  [ \$i -le $3 ] && sleep ${5:-0}
done
echo "load installed \$(date +%T)"
$VIEW load $HOOK || { echo "installed hook did not load: stock"; $VIEW stock; }
echo "done \$(date +%T)"
EOF
exec ./hold "sh $PWD/inner.sh"
