cmake_minimum_required(VERSION 3.18)

file(WRITE "${OUTPUT}" "// Generated from assets/fonts.\n")
foreach(font Roboto-Regular Roboto-Medium NotoSerif-Regular)
    file(READ "${ASSET_DIR}/${font}.ttf" hex HEX)
    string(REGEX REPLACE "(..)" "0x\\1," bytes "${hex}")
    string(REPLACE "-" "" name "${font}")
    file(APPEND "${OUTPUT}" "constexpr unsigned char k${name}[] = {${bytes}};\n")
endforeach()
