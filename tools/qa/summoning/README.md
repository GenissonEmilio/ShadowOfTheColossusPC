# Bacia do Basalto Linux QA

Private-mode development sources for issue #92. The experimental hooks are
built into the isolated USA QA executable. The campaign runtime and the normal
release build do not load them.

Copy this directory into a separate writable QA workspace. Link the repository
there as `source` and place the matching v1.2.29 Linux compiler kit under
`combat-kit/ShadowOfTheColossusPC/compiler`. Set `SOTC_QA_BOOT` to the imported
USA boot ELF, `SOTC_QA_OBJECTS` to its directory of 284 guest object files, and
`SOTC_QA_CARD` to a local USA test card with Quadratus defeated and Gaius next.
The runner copies the card into its own profile. It uses Gamescope headless,
an isolated virtual controller and an isolated PulseAudio sink. The provided
runner is tailored to the Intel RPL-P Linux host and its CPU layout.

Generate the original mesh using the Blender scripts in `arena`. Pass the
exported render JSON to `pack_render.py` and save
`arena/bacia-do-basalto.textured.bmsh`. Pass the exported collision JSON to
`build_collision_db.py --relocatable --full-mesh` and save
`arena/bacia-do-basalto.complete-floor`. Materials are read from the player's
imported disc during play.

Set `SOTC_PRIVATE_BACIA_SKIP_SHRINE=1` and run
`bash stage-evidence/run-field-qa.sh field direct-test`. The successful Linux QA
run initialized native area 24 and reached the rendered Bacia at VBlank 3725,
with no area 45 initializations in the trace. A separate controller run
verified reversal and lateral motion near the wall.

Gaius loaded and moved in the arena with 170 HP. Grabbing, damage, and defeat
remain unverified. The other colossi and the totem are downstream of the first
complete fight.
