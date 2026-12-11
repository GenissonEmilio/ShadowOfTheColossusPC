# Bacia do Basalto Linux QA

Private-mode development sources for issue #92. The experimental hooks are
built into the isolated USA QA executable. The campaign runtime and the normal
release build do not load them.

Copy this directory into a separate writable QA workspace. Link the repository
there as `source` and set `SOTC_QA_COMPILER` to the v1.2.31 Linux compiler kit
or place it under `combat-kit/ShadowOfTheColossusPC/compiler`. Set `SOTC_QA_BOOT` to the imported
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

### In-game Arena entry

Relink with `combat-relink.py --bacia` and open the QA executable in OpenGL.
Set `SOTC_QA_ARENA_TITLE_ROOT` to the private session directory and
`SOTC_QA_ARENA_TITLE_CARD` to the test card described above. Set
`SOTC_QA_ARENA_TITLE_CHILD_INPUT` to the input script that loads this card.
With the reference card, the script is
`800v:START:12v;950v:DOWN:12v;1030v:CROSS:12v;1250v:CROSS:12v;1360v:CROSS:12v;1520v:CROSS:12v`.
Use the same Bacia environment as `stage-evidence/run-field-qa.sh field`,
with `SOTC_PRIVATE_BACIA_NATIVE_FIELD=1` and `SOTC_PRIVATE_BACIA_SKIP_SHRINE=1`.
The title session starts without `SOTC_FREE_ROAM_BOSS`.

Select **Arena** on the title screen with Right or the mouse, then choose
**Fight**. The executable opens Gaius using a copy of the test card and a
private save-state directory. The original title entries still load the
usual campaign profile. This path is available in the Linux USA QA build.

### Arena profiles

`arena/arena_profiles.py` defines one original terrain layout for each
colossus. The non-Gaius layouts are offline blockouts. Their render and
collision exports share the authored ramps, ledges, banks and barriers.
The three JSON streams carry the same profile identity and list the native
mechanics still needed for the encounter. The lake layouts export a dry
bed with sloped banks. Water, flying and burrowing paths, moving or
destructible props, attack reactions and grip routes require native
encounter integration. The private runtime still uses the Gaius map and
fixed actor markers.

Gaius's layout marks the main floor and the raised central plate as part of
his battle area. The collision packer assigns the plate the surface class
checked by the native sword script. Its wider floor leaves room to bait the
attack and approach the blade away from the walls. The original swing,
bracelet and damage callbacks drive the fight.

Generate a variant in a separate output directory from the repository root.

```sh
blender -b -t 2 --python-exit-code 1 --python tools/qa/summoning/arena/gerar_arena.py -- \
    --colossus kuromori --output-dir /path/to/qa-profiles --export
```

The generator checks both spawns, the entry lanes, side walls and authored
terrain against the collision geometry before saving the scene and preview.
Use `--no-preview` for geometry-only generation. The render packer and the
full-mesh collision packer accept the variant JSON for format checks.

Set `SOTC_PRIVATE_BACIA_SKIP_SHRINE=1` and run
`bash stage-evidence/run-field-qa.sh field direct-test`. The successful Linux QA
run initialized native area 24 and reached the rendered Bacia at VBlank 3725,
with no area 45 initializations in the trace. A separate controller run
verified reversal and lateral motion near the wall.

For the Gaius combat comparison, enable `SOTC_QA_KNIGHT_NODES=1` and
`SOTC_QA_GAIUS_IMPACT=1` to record the sword surface and the native impact
ray. `SOTC_PRIVATE_GAIUS_TRACE_PLATE=1` checks the plate and an adjacent
control point with the impact filter. `SOTC_PRIVATE_GAIUS_NATIVE_REFERENCE=1`
runs the original arena as a control. Start the live pad guide after
the arena-ready marker and pass `--plate X Y Z` for the tested layout.

For a repeatable section of the fight, run the hidden profile with
`SOTC_QA_LIVE_CHECKPOINT=1`. Atomically replace its `live-checkpoint.txt`
with a new increasing sequence number followed by `save` or `load` and a
newline. Wait for the game's quick-state message after acceptance. Use
`--bracelet-broken` to resume a guide from a state saved after the native
bracelet break. When restoring across processes, check that the player,
colossus and floor pointers on the `[bacia-arena] active=1` line match the
recorded run before using the replay as collision evidence. Reapply R1
immediately after loading a climbing checkpoint because the QA pad clears its
previous command on rewind.

A ray contact with the plate is only the first step in combat validation.
Confirm the native bracelet callback, Wander's attachment to the blade,
damage at the sigils and the native defeat marker before counting the fight.

### Gaius checkpoint

The Linux USA run confirmed the bracelet break, a native grip on blade part
20, and the transition onto the arm with the same arena floor in the
recorded and resumed runs. The latest private quick state was saved at VBlank
14124 after native grip contact on upper-arm part 18 (face `0x1200000f`).
Gaius had full health at this point. The recorded grip was nearly depleted, so
the forearm and blade checkpoints remain useful for a fresh ascent.

The head and abdomen sigils, victory transition, and fights against the other
colossi remain pending.
