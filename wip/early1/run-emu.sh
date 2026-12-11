#!/bin/sh
# run-emu.sh (nbt-aa-tile 5-early1, TEST) - EMULATED head unit only, no phone, nbt-aad NOT running.
# Runs aa-tile from RAM in follow mode and aa-sim, which writes /dev/shmem/nbt-aad-state and nbt-aad-media in
# nbt-aad's place and checks in aa-tile's log when the tile was shown and hidden. Installs nothing.
# Run INSIDE the omap shell:
#   sh <kit>/run-emu.sh early   [stress loops] [hammer writes]   early show expected (defaults 300 and 3000)
#   sh <kit>/run-emu.sh old     [stress loops] [hammer writes]   aa-tile started with noearly: build 5 behaviour
#   sh <kit>/run-emu.sh selfoff                                  the early show must switch itself off
# Logs are saved next to this script: emu-<phase>-<N>-tile.log, -sim.log, -proc.txt

PHASE="$1"; LOOPS="$2"; HAMMER="$3"
case "$PHASE" in early|old|selfoff) ;; *) echo "usage: sh run-emu.sh early|old|selfoff [stress loops] [hammer writes]"; exit 2 ;; esac
[ -n "$LOOPS" ] || LOOPS=300
[ -n "$HAMMER" ] || HAMMER=3000
size() { Z=$(wc -c < "$1" 2>/dev/null); echo $Z; }
K="${0%/*}"
T=/dev/shmem/aa-tile; S=/dev/shmem/aa-sim; TL=/dev/shmem/aa-tile.log; SL=/dev/shmem/aa-sim.log
if [ ! -d /opt/hmi ]; then echo "ERROR: /opt/hmi not found - are you in the omap shell?"; exit 1; fi
if pidin ar 2>/dev/null | grep -v grep | grep -q "nbt-aad"; then
  echo "ERROR: nbt-aad is running. aa-sim writes the same two files: stop nbt-aad first. Nothing was started."; exit 1
fi
for f in aa-tile aa-sim; do
  if [ ! -f "$K/$f" ]; then echo "ERROR: $K/$f not found"; exit 1; fi
  read WANT < "$K/$f.size"
  if [ "$(size "$K/$f")" != "$WANT" ]; then echo "ERROR: $f is $(size "$K/$f") bytes, $f.size says $WANT. Nothing was started."; exit 1; fi
done
N=1
while [ -f "$K/emu-$PHASE-$N-sim.log" ]; do N=$((N+1)); done
# nbt-aad's two files as they are now (normally not there on the emulated unit): put back at the end
for f in nbt-aad-state nbt-aad-media; do
  rm -f /dev/shmem/$f.early-bak
  if [ -f /dev/shmem/$f ]; then cat /dev/shmem/$f > /dev/shmem/$f.early-bak; fi
done
rm -f "$T" "$S" "$TL" "$SL"
# RAM copies with the execute bit (cp of an executable, then its content is overwritten)
cp /bin/ls "$T" && cat "$K/aa-tile" > "$T" || { echo "ERROR: cannot copy aa-tile to RAM"; exit 1; }
cp /bin/ls "$S" && cat "$K/aa-sim" > "$S" || { echo "ERROR: cannot copy aa-sim to RAM"; exit 1; }
if [ "$(size "$T")" != "$(size "$K/aa-tile")" ] || [ "$(size "$S")" != "$(size "$K/aa-sim")" ]; then
  echo "ERROR: wrong copy in RAM"; rm -f "$T" "$S"; exit 1
fi
ARG=""
[ "$PHASE" = "old" ] && ARG="noearly"
echo "phase $PHASE: aa-tile follow $ARG, aa-sim $PHASE $LOOPS $HAMMER (log number $N)"
"$T" follow 0 $ARG >> "$TL" 2>&1 &
TP=$!
sleep 10
{ echo "== start, aa-tile pid $TP"; date; pidin -p $TP mem 2>&1; pidin -p $TP fds 2>&1; } > /dev/shmem/aa-proc.txt
"$S" "$TL" "$PHASE" "$LOOPS" "$HAMMER" > "$SL" 2>&1
RC=$?
{ echo "== end, aa-sim exit $RC"; date; pidin -p $TP mem 2>&1; pidin -p $TP fds 2>&1; } >> /dev/shmem/aa-proc.txt
kill $TP 2>/dev/null
W=0
while [ $W -lt 8 ] && pidin -p $TP 2>/dev/null | grep -q aa-tile; do sleep 1; W=$((W+1)); done
if pidin -p $TP 2>/dev/null | grep -q aa-tile; then echo "WARNING: aa-tile did not stop in 8 s: kill -9"; kill -9 $TP 2>/dev/null; fi
grep -E "RESULT|FAIL|ABORT|latency" "$SL"
grep -E "nbt-aa-tile|\[early\]|RESULT|MISSING|REFUSED|crash" "$TL"
echo "aa-sim exit code: $RC   (0 all passed, 1 at least one FAIL, 3 the iDrive never subscribed)"
cat "$TL" > "$K/emu-$PHASE-$N-tile.log"
cat "$SL" > "$K/emu-$PHASE-$N-sim.log"
cat /dev/shmem/aa-proc.txt > "$K/emu-$PHASE-$N-proc.txt"
for f in nbt-aad-state nbt-aad-media; do
  rm -f /dev/shmem/$f
  if [ -f /dev/shmem/$f.early-bak ]; then cat /dev/shmem/$f.early-bak > /dev/shmem/$f; rm -f /dev/shmem/$f.early-bak; fi
done
rm -f "$T" "$S" "$TL" "$SL" /dev/shmem/aa-proc.txt /dev/shmem/aa-tile-probe
echo "DONE: logs saved as $K/emu-$PHASE-$N-*.log"
exit $RC
