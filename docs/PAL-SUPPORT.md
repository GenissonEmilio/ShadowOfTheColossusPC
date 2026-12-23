# European PAL edition

The launcher accepts the European SCES-53326 v1.00 disc alongside the North
American SCUS-97472 edition. Select the ISO or its 7Z, ZIP, or RAR archive in
the launcher. RecompLauncher Easy Setup takes the ISO.

The importer checks the boot identifier in `SYSTEM.CNF`, verifies the boot
ELF and the KERNEL, MANAGER, and GAMECORE modules, and checks the five contiguous
extents of the European data archive. It copies them into the local `NICO.DAT`
that the game uses for sector reads. The compilation cache is separate from the
North American edition.

On Linux x86_64, preparation also recompiles four VU1 programs from the
verified v1.00 `MANAGER.XFF`. Other revisions and programs without a compiled
entry use the interpreter. The launcher links the programs into the local PAL
executable and reuses that executable on subsequent launches.

The default **Automatic** setting selects native rendering on Linux and
Windows. GS compatibility is much heavier on the CPU. Choose
**Graphics → PAL renderer** in the standalone launcher to select either
renderer manually. RecompLauncher exposes the same preference under
**PAL renderer**. Changes take effect the next time you open the game. An existing renderer preference is kept. You can select
**GS compatibility** for scenes that still have visual differences.

Both renderers honor the game's original 50/60 Hz selection. Open F1 and
enable **Show FPS** to see the rate of new pictures and how often the game
submits display lists. Use the memory card to save PAL progress. Quick save
states and the dedicated assist patches require the North American edition.

## Native renderer development

On desktop, `SOTC_PAL_NATIVE_PREVIEW=compare` draws the native preview alongside
the compatibility renderer. The compatibility image remains on screen. The
native path reads the PAL draw and scanout sizes, the game's cinematic bars
and fade commands, and the PAL fog and bloom parameters. It also captures
the title backdrop, textured captions, grip and charge gauges, SDK glyphs,
animated cloth, and stencil shadows from their original draw data. It uses
the PAL draw layers for planar reflections and water refraction. The projected
solar flare uses the game's fan geometry and sprite sequence, with occlusion
evaluated against the scene depth on the GPU.

The launcher starts native PAL with `SOTC_PAL_NATIVE_PREVIEW=play` and
`PS2X_GS_NODRAW=1`. The compatibility renderer displays startup and PSS
movies. The game resumes native presentation when the next 3D frame is ready.
Both desktop renderers feed the PAL movie decoder from the original game's
stream reader, including when a movie is reopened after skipping it.

For a hidden benchmark on a separate test profile, also set
`PS2X_HIDDEN_WINDOW=1` on the game process. Count new frames on the same input
route with both renderers. Take comparison captures in a separate run to keep
readback out of the timing measurement.
