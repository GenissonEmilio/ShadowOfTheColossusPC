# Fonts of the settings menu and the status text

Subsets of Roboto Regular and Medium 3.015 and Noto Serif Regular 2.015, taken
from the npm packages `@expo-google-fonts/roboto` 0.4.3 and
`@expo-google-fonts/noto-serif` 0.4.2. They are the faces Android uses for the
port's launcher and game menu. `OFL.txt` applies to them.

To regenerate, for each font:

    pyftsubset <font>.ttf --layout-features='' --no-hinting --output-file=<name>.ttf \
      --unicodes=U+0020-007E,U+00A0-017F,U+2013,U+2014,U+2018,U+2019,U+201C,U+201D,U+2022,U+2026,U+2039,U+203A,U+2212

`cmake/EmbedFonts.cmake` puts them in the runtime library. The proportions in
`src/lib/host_ui.cpp` come from their `hhea` and `OS/2` tables.
