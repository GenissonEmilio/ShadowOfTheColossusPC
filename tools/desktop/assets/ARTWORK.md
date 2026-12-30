# Launcher artwork

`hero.png` and `icon.png` are adaptations of the illustration supplied by the
project owner on 29 October 2026. They were edited with the built-in imagegen
tool. They are separate from the GPL licensing of the launcher source code;
no license to Sony / Team Ico characters or trademarks is granted by this repo.
The original attachment is preserved in the owner's Downloads folder.

The banner has a 3:1 composition and no baked-in UI text. GTK draws the real
labels and buttons above it. The icon has an actual alpha channel, and is used
by the sidebar, window and desktop shortcut. Artwork is loaded from bundled
assets and does not require a network connection.

## Repository button

`github-colossus.png` is a transparent cutout of the stone cat illustration
supplied by the project owner on 16 December 2026. The imagegen edit isolates
the head, retaining its cyan eyes and forehead sigil. The supplied illustration
is preserved in the owner's Downloads folder.

## Banner prompt

Use case: precise-object-edit. Asset type: wide desktop game launcher hero banner, 3:1 landscape composition. Edit target: supplied illustration of Wander raising his sword on the giant colossus with cyan eyes. Preserve the original illustrated appearance, the character pose, sword, the colossus face, cyan glowing eyes, and birds. Remove the entire purple console frame and PS2 badge, without replacing them with any text or marks. Recompose for a wide 3:1 landscape banner: the full sword, Wander and both eyes must fit comfortably in the RIGHT half of the image; the LEFT half is quiet, almost solid deep forest green #1f2b24 to hold actual UI text later. Blend the illuminated misty sky into that dark green smoothly across the middle, with no vertical seam. Match an atmospheric dark green, muted gold and cyan game launcher. No lettering, no UI, no frame, no icons, no logos. Keep the sword tip and both glowing eyes inside the canvas, with some breathing room. Finished production artwork, not a screenshot.

## Icon prompt

Use case: background-extraction. Asset type: transparent square desktop launcher icon and small sidebar emblem. Edit the supplied illustration: retain the colossus head with both glowing cyan eyes, dark shaggy fur, its forehead crest, and the full silhouette of Wander standing on top raising his sword. Preserve the original style, colors and pose. Remove the purple border, the PS2 badge, all text, sky and birds entirely. Real transparent background outside the silhouette. Compose the head centered, approximately symmetrical, sword tip inside the square canvas with 5% clear padding. Fur and head occupy the lower two-thirds; Wander and raised sword occupy the upper third. At the bottom, fade the black neck smoothly into transparency. High contrast cyan eyes readable at small icon sizes. No frame, no console logo, no text, no extra objects.

## Landscape for the cinematic menu

`launcher-landscape.jpg` was generated with the built-in imagegen tool using
the owner's launcher mockup as a reference for composition. The artwork has
no interface elements. GTK draws the live controls, title, and status strip.

> Create a production background plate for a desktop launcher based on the attached layout reference's mood and composition, stylized-concept. Output a landscape 16:9 image, full bleed, scene artwork only. Dark weathered megalithic wall and foreground pillars on the left, shadowed and with subdued texture so cream controls can be placed over it later. A small original hooded rider with a horse at lower middle-right seen from behind, in the mossy foreground. Jagged ruined aqueduct crossing a misty ravine, and on the far right a colossal original ancient stone sentinel, half silhouette against a break in thick cloud. Design an original angular monolithic silhouette with an offset crown of eroded slabs and architectural shoulders; no known character designs. Backlit smoky olive green and warm gray limestone, desaturated cream backlight. Rich cinematic realism, fine grain, mellow contrast, dark olive-black at top left and lower edge. Preserve clear atmospheric depth, carefully avoid any bright area at far left; place highest brightness top right. Do not include any words, letters, branding, windows, menus, UI or borders. The reference is for color, image placement and scene composition only.

## Desktop menu artwork

The PNGs in `menu/` are transparent cutouts of the five illustrations supplied
by the project maintainer for Settings, About, Achievements, Check now and Exit.
The built-in imagegen edit isolated each stone emblem and its cyan details
from the wall. The launcher scales the cutouts to 32 pixels.

## Launcher icons

The PNGs in `icons/` are white 96 pixel renders of [Lucide](https://lucide.dev)
icons, with a 1.75 stroke. `play.png` is an original triangle. The launcher uses
their alpha as a mask and paints them with the text colour of the widget.
See `icons/LICENSE`.
