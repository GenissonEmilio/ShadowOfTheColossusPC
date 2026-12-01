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

PAL uses the OpenGL compatibility renderer and the video mode selected in the
original game. The 50/60 Hz choice controls the guest video signal. To see
how often the game renders a new frame, open F1 and enable **Show FPS**.
The counter shows the rate of new pictures and how often the game submits
display lists. Use the memory card to save progress. Frame generation, quick
save states, and the dedicated assist patches require the North American edition.

## Native renderer development

On desktop, `SOTC_PAL_NATIVE_PREVIEW=compare` draws the native preview alongside
the compatibility renderer. The compatibility image remains on screen. The
preview reads the PAL draw and scanout sizes, the game's cinematic bars and
fade commands, and the PAL fog and bloom parameters. It also draws the title
backdrop and regular sprites that use NTO2 textures. Fonts, HUD, subtitles,
the projected solar flare and other scene effects still need their native
implementations.

For a hidden benchmark on a separate test profile, set
`SOTC_PAL_NATIVE_PREVIEW=present`, `PS2X_HIDDEN_WINDOW=1` and
`PS2X_GS_NODRAW=1`. The original renderer runs through startup and switches
after the native renderer publishes a 3D frame. Run the same input route with
and without the preview and count new frames. Take comparison captures in a
separate run so readback stays out of the timing measurement.
