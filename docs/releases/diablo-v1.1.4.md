# Diablo for Analogue Pocket 1.1.4

Release candidate — 2026-12-03.

## Changes

- Fixed a possible crash when saving while music plays. Music is read ahead
  into memory that is shared with the save files. If a save finished before
  the last piece of music had been copied out, the next copy failed and the
  game stopped. 1.1.3 is the only release affected. In a model that runs the
  game's music code and the OS file and save code, about 6% of saves during
  steady playback were at risk; with the fix none are. The crash was found
  in the code, not reported from a Pocket.
- New os20 core (openfpgaOS 081ddd0) with a 128 KB data cache instead of
  64 KB. In a simulated os20 system running the released 1.1.3 game and
  kernel, six scenes take 3.8% to 7.6% fewer CPU cycles per frame, with
  identical pictures:

| Scene | Change in cycles per frame |
| --- | --- |
| Town, walking | -5.7% |
| Cathedral (level 2), fighting | -5.4% |
| Catacombs (level 8), fighting | -5.3% |
| Caves (level 11), fighting | -3.8% |
| Hell (level 14), fighting | -4.5% |
| Lair (level 16), walking | -7.6% |

Normal play already held 30 frames per second in 1.1.3, so this mostly adds
margin. The heaviest simulated fights still need more than one frame's time.

`os.bin` is the same file as in 1.1.3. `diablo.elf` differs only by the fix
above.

## Installation

Merge the ZIP's `Cores`, `Assets`, and `Platforms` folders into the SD card
root. Keep the existing `Saves` folder and game MPQs. `DIABDAT.mpq` and the
optional Hellfire MPQs must come from your own game copy. The candidate
includes the redistributable `devilutionx.mpq` engine assets.

## Verification

- The `diablo.elf`, core and kernel in this package were played together on a
  Pocket.
- The five host regression suites pass.
- Frame rate was not measured on the Pocket and no long-session soak was
  made. If this version is less stable than 1.1.3 on your Pocket, reinstall
  1.1.3 and report it.
- Hellfire was not simulated with the new core.
- MiSTer is not part of this release.

The os20 image is configured at 100 MHz and does not close main-clock setup
timing: seed 18 has setup -0.609 ns and worst hold +0.035 ns (1.1.3: -0.734
and +0.071 ns). This remains an overclocked build.

## Executable and runtime identity

| Artifact | SHA-256 |
| --- | --- |
| diablo.elf | `788cdfba336c3ab22fb60614f2888d9abf32d276cdf92acd55a2809b3c92d578` |
| os20.rbf_r | `a9179441504d43dbec797e75e0f299b031cabbf7a569cc24c9ebbdc38595433e` |
| os.bin | `a2fdfb30459473c9bb9a2e6fab666f928b1a0d48f5e13b8155bde9e986efc628` |
