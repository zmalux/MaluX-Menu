# MaluX-Menu.exe: the installer for people who have never installed a mod. The core, the menu, the native table
# and the languages are built into it as resources; see setup.cpp.
set(CHIEV_VERSION "0.7.7x")  # not a cache entry: an old build folder kept showing 0.6.9 (2026-12-11)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(setup_bin ${CMAKE_CURRENT_BINARY_DIR})
set(lang_src ${PROJECT_SOURCE_DIR}/samples/trainer/lang)
set(lang_out ${setup_bin}/lang/ar.txt ${setup_bin}/lang/es.txt ${setup_bin}/lang/fr.txt ${setup_bin}/lang/pt.txt ${setup_bin}/lang/zh.txt)
add_custom_command(OUTPUT ${lang_out}
                   COMMAND ${Python3_EXECUTABLE} ${lang_src}/make_lang.py ${setup_bin}/lang
                   DEPENDS ${lang_src}/translations.txt ${lang_src}/make_lang.py
                   COMMENT "Chiev VI setup: language files")

# Windows wants four numbers: 0.5 -> 0,5,0,0 and 0.5.1 -> 0,5,1,0.
string(REGEX MATCH "^[0-9]+([.][0-9]+)*" chiev_numeric_version "${CHIEV_VERSION}")
string(REPLACE "." ";" chiev_version_parts "${chiev_numeric_version}")
list(LENGTH chiev_version_parts chiev_version_count)
while(chiev_version_count LESS 4)
  list(APPEND chiev_version_parts 0)
  math(EXPR chiev_version_count "${chiev_version_count} + 1")
endwhile()
string(REPLACE ";" "," CHIEV_VERSION_RC "${chiev_version_parts}")
configure_file(payload_ids.h.in ${setup_bin}/payload_ids.h @ONLY)
# Optional: Modmee Character Editor (GPL-3.0, by Modmee; patched for Chiev VI, source in modmee-chiev) and VISE
# 0.3.1 (MIT, by letilav0), packed when CHIEV_ADDONS_DIR holds addons\modmee and addons\vise. The order matches
# kModmee in setup.cpp (IDR_MM_FIRST + index).
set(CHIEV_ADDONS_DIR "" CACHE PATH "Folder with modmee\ and vise\ to pack Modmee into the installer (empty: without it)")
set(modmee_files
    vise/xinput1_4.dll vise/vise_core.dll vise/vise.ini vise/vise-bundle.json vise/profiles/1.0.2.1.json
    vise/profiles/natives.1.0.2.1.json vise/LICENSE-VISE.txt modmee/modmee.asi modmee/modmee_core/modmee_core.dll
    modmee/modmee_people.txt modmee/modmee_src_shape.txt modmee/modmee_controls_default.txt
    modmee/modmee_controls_default_072b3ff4.txt modmee/LICENSE modmee/NOTICE.md modmee/NOTICE-Z-ROX.md)
set(modmee_rc "")
set(has_modmee OFF)
if(CHIEV_ADDONS_DIR AND EXISTS "${CHIEV_ADDONS_DIR}/modmee/modmee.asi")
  set(has_modmee ON)
  set(mm_id 220)
  foreach(f IN LISTS modmee_files)
    if(NOT EXISTS "${CHIEV_ADDONS_DIR}/${f}")
      message(FATAL_ERROR "Chiev VI setup: ${CHIEV_ADDONS_DIR}/${f} is missing (Modmee)")
    endif()
    string(APPEND modmee_rc "${mm_id} RCDATA \"${CHIEV_ADDONS_DIR}/${f}\"\n")
    math(EXPR mm_id "${mm_id} + 1")
  endforeach()
  message(STATUS "Chiev VI setup: Modmee Character Editor packed from ${CHIEV_ADDONS_DIR}")
endif()
set(natives ${PROJECT_SOURCE_DIR}/nativedb/db/1794606036/native_table_full.json)
# Optional: the menu's pictures (previews of vehicles, weapons and outfits taken in game, the Pride theme's cat), packed
# from CHIEV_IMAGES_DIR into one resource and unpacked to <game>\shvi\images. Not in the repository (they are large).
set(CHIEV_IMAGES_DIR "" CACHE PATH "Folder with the pictures for <game>\\shvi\\images (empty: without them)")
set(images_rc "")
if(CHIEV_IMAGES_DIR AND EXISTS "${CHIEV_IMAGES_DIR}")
  file(GLOB_RECURSE images_files "${CHIEV_IMAGES_DIR}/*")
  add_custom_command(OUTPUT ${setup_bin}/images.pack
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/pack_images.py "${CHIEV_IMAGES_DIR}" ${setup_bin}/images.pack
                     DEPENDS ${images_files} ${CMAKE_CURRENT_SOURCE_DIR}/pack_images.py
                     COMMENT "Chiev VI setup: pictures")
  set(images_rc "IDR_IMAGES RCDATA \"${setup_bin}/images.pack\"\n")
  set(images_pack ${setup_bin}/images.pack)
  message(STATUS "Chiev VI setup: pictures packed from ${CHIEV_IMAGES_DIR}")
endif()
# One file per configuration (Visual Studio builds Debug and Release from one tree); rc.exe is file-tracked by
# MSBuild, so a change in a packed file rebuilds the resources.
file(GENERATE OUTPUT ${setup_bin}/payload_$<CONFIG>.rc CONTENT
"#include \"payload_ids.h\"
#include <winres.h>
IDR_SHVI_CORE RCDATA \"$<TARGET_FILE:shvi_core>\"
IDR_TRAINER RCDATA \"$<TARGET_FILE:trainer>\"
IDR_CRASH RCDATA \"$<TARGET_FILE:shvi_crash>\"
IDR_NATIVES RCDATA \"${natives}\"
IDR_LANG_AR RCDATA \"${setup_bin}/lang/ar.txt\"
IDR_LANG_ES RCDATA \"${setup_bin}/lang/es.txt\"
IDR_LANG_FR RCDATA \"${setup_bin}/lang/fr.txt\"
IDR_LANG_PT RCDATA \"${setup_bin}/lang/pt.txt\"
IDR_LANG_ZH RCDATA \"${setup_bin}/lang/zh.txt\"
${modmee_rc}${images_rc}VS_VERSION_INFO VERSIONINFO
FILEVERSION CHIEV_VERSION_RC
PRODUCTVERSION CHIEV_VERSION_RC
FILEOS VOS_NT_WINDOWS32
FILETYPE VFT_APP
BEGIN
  BLOCK \"StringFileInfo\"
  BEGIN
    BLOCK \"040904b0\"
    BEGIN
      VALUE \"CompanyName\", \"MaluX Menu (open source, github.com/zmalux/MaluX-Menu)\"
      VALUE \"FileDescription\", \"MaluX Menu installer\"
      VALUE \"FileVersion\", \"${CHIEV_VERSION}\"
      VALUE \"ProductName\", \"MaluX Menu\"
      VALUE \"ProductVersion\", \"${CHIEV_VERSION}\"
      VALUE \"LegalCopyright\", \"GPL-3.0-or-later\"
      VALUE \"OriginalFilename\", \"MaluX-Menu.exe\"
    END
  END
  BLOCK \"VarFileInfo\"
  BEGIN
    VALUE \"Translation\", 0x409, 1200
  END
END
")

add_executable(chiev_vi_setup WIN32 setup.cpp ${setup_bin}/payload_$<CONFIG>.rc setup.manifest ${lang_out} ${images_pack})
set_target_properties(chiev_vi_setup PROPERTIES OUTPUT_NAME MaluX-Menu)
target_include_directories(chiev_vi_setup PRIVATE ${setup_bin})
target_compile_definitions(chiev_vi_setup PRIVATE UNICODE _UNICODE)
if(has_modmee)
  target_compile_definitions(chiev_vi_setup PRIVATE CHIEV_HAS_MODMEE=1)
endif()
target_link_libraries(chiev_vi_setup PRIVATE comctl32 shell32 ole32 advapi32 winhttp bcrypt)
add_dependencies(chiev_vi_setup shvi_core shvi_crash trainer)
