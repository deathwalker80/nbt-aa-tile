nbt-aa-tile 5-early1 - TEST build, emulated head unit first. Not a release. Never installed at boot.

What changes against build 5
  In follow mode the tile is shown 2-3 s earlier: from the moment the phone has connected to nbt-aad, instead of
  waiting for the state "connected". nbt-aad is not changed. The rule:
      /dev/shmem/nbt-aad-state says "connecting"  AND  /dev/shmem/nbt-aad-media was rewritten after that began
  (nbt-aad rewrites that file when it accepts the phone's connection: resetMedia("new session") in main.cpp).

When it falls back to build 5 (tile at "connected" only)
  - stat() / unlink() not found in the head unit's libc (they are looked up with dlsym, never linked: the imported
    symbols of aa-tile are the same as in build 5)
  - the start-up self test fails (a 7-byte file written twice 1.5 s apart: size, mode and a file time that moves on)
  - nbt-aad-media does not begin with "state="
  - the state file holds another word than idle / connecting / connected
  - an early show is not followed by "connected" within 15 s (the tile is taken back)
  - 3 early shows in a row without "connected": early show off until aa-tile is restarted
  - third argument "noearly", or the file /var/opt/aa-tile/noearly

Files
  aa-tile, aa-tile.size     the test build (QNX 6.5 ARM)
  aa-sim, aa-sim.size       test tool: plays nbt-aad's part without a phone and checks aa-tile's log
  run-emu.sh                runs one phase on the EMULATED unit: early | old | selfoff
  src/aa_tile.c, aa_sim.c   sources

Not verified yet (this is what the emulator run is for)
  - the layout of struct stat on the head unit (the self test prints the raw words in the log)
  - that the file time in /dev/shmem moves on when a record is written over itself
  - how fast the tile reacts on the emulated unit: aa-tile publishes from the MOST callbacks, about 120 a second
    in the car, possibly far fewer on the emulated unit
Checked on a PC with the same source built for Linux: early 42/42, old 40/40, selfoff 13/13 checks passed.
