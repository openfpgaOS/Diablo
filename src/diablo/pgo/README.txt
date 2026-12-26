Execution profile of Diablo

pgo/diablo-profile/ holds GCC 15.2 counter files (.gcda), one per source file. The build compiles every file with its
counters: GCC then knows which branches are taken, which functions are hot and which code hardly ever runs. The files
contain execution counts, no data from an MPQ file and no executable code.

Training: the app simulator (qsim) plays timedemos of a cathedral level, a catacomb level and the lair, each once with
the sprite blitter of os20 and once with the CPU alone. Test: town, caves and hell, which the training did not use.
Effect in the app simulator: 22 to 28% less CPU time per picture with the blitter, 13% with software drawing. In a
simulation of the whole core with the blitter: 1 to 5% less. All pictures are the same.

The object names in the counter files start with /diablo-profile/, a made-up path, and the compiler runs in the top
folder with relative source paths. GCC mixes both into its profile IDs; this way a build gives the same code in any
folder. No folder /diablo-profile is needed.

After a change of the source: a changed function is compiled without its counters and GCC warns about it
(-Wcoverage-mismatch). The code stays correct, only this function loses the gain. Train again after larger changes or
with another compiler version:

  bash tools/pgo/train.sh QSIM DATA_DIR

It builds with PGO_TRAIN=1 into .obj/diablo-train (platform/pgo_train.c prints the counters at the end), plays the
scenes, merges the counters and prints the new folder. The simulator is openfpgaSDK/tools/qsim with the blitter
and a few more system calls, which are not in the SDK yet; its app profile
and the scenes (recorded input and a save game each) are in tools/pgo. "make PGO=0" builds without the profile, "make LTO=0" without link-time
optimization.
