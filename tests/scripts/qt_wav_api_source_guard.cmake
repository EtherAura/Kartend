# Qt Multimedia WAV API source guard (Kartend-z5nq2).
#
# An unverified advisory says some Qt Multimedia releases can be crashed by a
# crafted WAV file handed to QSoundEffect, QSpatialSound, QAmbientSound or
# QAudioDecoder. Kartend links Qt Multimedia but uses none of them; this script
# keeps it that way by failing when one of them appears in a source file.
#
# It scans one tree recursively (directory symlinks are not followed) and
# reads:
#   C++ sources and headers, Objective-C++ and Qt Designer .ui files for the
#   Q-prefixed class names and their lower-case header names
#   (qsoundeffect.h and the like);
#   QML and JavaScript files for the class names and the QML types
#   SoundEffect, SpatialSound, AmbientSound and AudioDecoder.
# A name counts only as a whole word: QSoundEffectFactory or MyQAudioDecoder
# do not match. A match in a comment counts too, so no text can hide a use.
#
# Modes (cmake -P, CMake 3.20, no other tool needed):
#   -DSCAN_ROOT=<dir>
#       Scan <dir>. Fails if <dir> is missing or not a directory, if it holds
#       no file of the scanned kinds, or if any forbidden name appears; each
#       match is reported as "<relative path>: <name>".
#   -DSELF_TEST=ON -DFIXTURE_DIR=<dir> -DSOURCE_DIR=<src>
#       First proves the detector on disposable fixture trees under <dir>
#       (a clean tree passes; each forbidden name in a representative file is
#       rejected and named; a missing, empty or non-directory root fails),
#       then scans <src>. This is how the QtWavApiSourceGuard test runs it.

cmake_minimum_required(VERSION 3.20)

set(_qwg_cpp_names
  QSoundEffect QAudioDecoder QSpatialSound QAmbientSound
  qsoundeffect qaudiodecoder qspatialsound qambientsound)
set(_qwg_qml_names
  QSoundEffect QAudioDecoder QSpatialSound QAmbientSound
  SoundEffect AudioDecoder SpatialSound AmbientSound)
set(_qwg_cpp_ext_regex "\\.(c|cc|cpp|cxx|c\\+\\+|h|hh|hpp|hxx|h\\+\\+|inl|ipp|tpp|m|mm|ui)$")
set(_qwg_qml_ext_regex "\\.(qml|js|mjs)$")
set(_qwg_word "[^A-Za-z0-9_]")

# Sets <out_hits> to a list of "<relative path>: <name>" and <out_count> to the
# number of files of the scanned kinds. Fails the script when <root> is not an
# existing directory.
function(qwg_scan root out_hits out_count)
  # A relative root is taken from the current directory.
  get_filename_component(root "${root}" ABSOLUTE)
  if (NOT IS_DIRECTORY "${root}")
    message(NOTICE "QtWavApiSourceGuard: scan root is not a directory: ${root}")
    message(FATAL_ERROR "QtWavApiSourceGuard failed")
  endif()
  file(GLOB_RECURSE _files LIST_DIRECTORIES false "${root}/*")
  list(SORT _files)
  set(_hits "")
  set(_count 0)
  foreach (_file IN LISTS _files)
    string(TOLOWER "${_file}" _lower)
    if (_lower MATCHES "${_qwg_cpp_ext_regex}")
      set(_names ${_qwg_cpp_names})
    elseif (_lower MATCHES "${_qwg_qml_ext_regex}")
      set(_names ${_qwg_qml_names})
    else()
      continue()
    endif()
    math(EXPR _count "${_count} + 1")
    file(READ "${_file}" _content)
    file(RELATIVE_PATH _rel "${root}" "${_file}")
    foreach (_name IN LISTS _names)
      if ("${_content}" MATCHES "(^|${_qwg_word})${_name}(${_qwg_word}|$)")
        list(APPEND _hits "${_rel}: ${_name}")
      endif()
    endforeach()
  endforeach()
  set(${out_hits} "${_hits}" PARENT_SCOPE)
  set(${out_count} "${_count}" PARENT_SCOPE)
endfunction()

function(qwg_check root)
  qwg_scan("${root}" _hits _count)
  # NOTICE lines are printed unwrapped, one finding per line, so the file and
  # name stay on one line for whoever (or whichever self-test) reads them.
  if (_count EQUAL 0)
    message(NOTICE "QtWavApiSourceGuard: no C++, .ui or QML source found under ${root}; nothing was checked")
    message(FATAL_ERROR "QtWavApiSourceGuard failed")
  endif()
  if (NOT "${_hits}" STREQUAL "")
    foreach (_hit IN LISTS _hits)
      message(NOTICE "QtWavApiSourceGuard: forbidden Qt Multimedia WAV API in ${_hit}")
    endforeach()
    message(NOTICE "QtWavApiSourceGuard: QSoundEffect, QAudioDecoder, QSpatialSound and QAmbientSound (and their QML types) must not be used under ${root}")
    message(FATAL_ERROR "QtWavApiSourceGuard failed")
  endif()
  message(STATUS "QtWavApiSourceGuard: OK, ${_count} source files under ${root}, none uses the forbidden Qt Multimedia WAV API")
endfunction()

# Runs this script on <root> in a child cmake and checks its result.
# <expect> is PASS or FAIL; every further argument must appear in the output.
function(qwg_expect label root expect)
  execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DSCAN_ROOT=${root}" -P "${CMAKE_CURRENT_LIST_FILE}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err
    TIMEOUT 300)
  set(_all "${_out}${_err}")
  if (expect STREQUAL "PASS")
    if (NOT _rc STREQUAL "0" OR NOT _all MATCHES "QtWavApiSourceGuard: OK")
      message(FATAL_ERROR "self-test '${label}': expected the scan to pass, got exit '${_rc}':\n${_all}")
    endif()
  else()
    if (_rc STREQUAL "0" OR _all MATCHES "QtWavApiSourceGuard: OK")
      message(FATAL_ERROR "self-test '${label}': expected the scan to fail, got exit '${_rc}':\n${_all}")
    endif()
  endif()
  foreach (_needle IN LISTS ARGN)
    string(FIND "${_all}" "${_needle}" _at)
    if (_at EQUAL -1)
      message(FATAL_ERROR "self-test '${label}': output does not name '${_needle}':\n${_all}")
    endif()
  endforeach()
  message(STATUS "self-test '${label}': ${expect} as expected")
endfunction()

# A clean tree: near-miss names that must not match, in every scanned kind.
function(qwg_write_clean_tree dir)
  file(WRITE "${dir}/app/main.cpp"
    "#include <QMediaPlayer>\n"
    "// QSoundEffectFactory, MyQAudioDecoder, QSpatialSounds and QAmbientSound2\n"
    "// are other names; qsoundeffects.h is another header.\n"
    "class QAudioDecoderLike {};\n"
    "int SoundEffect = 0; // bare QML type names are not checked in C++\n"
    "int main() { return 0; }\n")
  file(WRITE "${dir}/app/player.h"
    "#pragma once\nstruct XQSoundEffect { int QAmbientSoundLevel; };\n")
  file(WRITE "${dir}/qml/Main.qml"
    "import QtQuick\nItem { property string label: \"SoundEffects\"; property int AudioDecoderCount: 0 }\n")
  # Files of other kinds are not read.
  file(WRITE "${dir}/notes.txt" "QSoundEffect QAudioDecoder QSpatialSound QAmbientSound\n")
  file(WRITE "${dir}/sound.wav.txt" "SoundEffect\n")
endfunction()

function(qwg_self_test fixture_dir)
  get_filename_component(fixture_dir "${fixture_dir}" ABSOLUTE)
  file(REMOVE_RECURSE "${fixture_dir}")
  file(MAKE_DIRECTORY "${fixture_dir}")

  # Clean tree passes.
  qwg_write_clean_tree("${fixture_dir}/clean")
  qwg_expect("clean tree" "${fixture_dir}/clean" PASS)

  # Each Q-prefixed class in a representative C++ file is rejected and named.
  foreach (_cls QSoundEffect QAudioDecoder QSpatialSound QAmbientSound)
    set(_dir "${fixture_dir}/cpp-${_cls}")
    qwg_write_clean_tree("${_dir}")
    file(WRITE "${_dir}/app/sub/uses.cpp"
      "#include <QtMultimedia/${_cls}>\nvoid f() { ${_cls} *p = nullptr; (void)p; }\n")
    qwg_expect("C++ ${_cls}" "${_dir}" FAIL "app/sub/uses.cpp: ${_cls}")
  endforeach()

  # The lower-case header name alone is rejected too.
  foreach (_hdr qsoundeffect qaudiodecoder qspatialsound qambientsound)
    set(_dir "${fixture_dir}/hdr-${_hdr}")
    qwg_write_clean_tree("${_dir}")
    file(WRITE "${_dir}/app/uses.H" "#include <QtMultimedia/${_hdr}.h>\n")
    qwg_expect("header ${_hdr}.h" "${_dir}" FAIL "app/uses.H: ${_hdr}")
  endforeach()

  # A class used only in a Qt Designer form is rejected.
  set(_dir "${fixture_dir}/ui-form")
  qwg_write_clean_tree("${_dir}")
  file(WRITE "${_dir}/forms/panel.ui"
    "<ui><customwidgets><customwidget><class>QSoundEffect</class></customwidget></customwidgets></ui>\n")
  qwg_expect("Designer form" "${_dir}" FAIL "forms/panel.ui: QSoundEffect")

  # Each QML type in a representative QML file is rejected and named.
  foreach (_type SoundEffect AudioDecoder SpatialSound AmbientSound)
    set(_dir "${fixture_dir}/qml-${_type}")
    qwg_write_clean_tree("${_dir}")
    file(WRITE "${_dir}/qml/Uses.qml"
      "import QtMultimedia\nItem {\n    ${_type} { id: s; source: \"click.wav\" }\n}\n")
    qwg_expect("QML ${_type}" "${_dir}" FAIL "qml/Uses.qml: ${_type}")
  endforeach()

  # A name at the very start or end of a file, with no newline around it.
  set(_dir "${fixture_dir}/edges")
  file(WRITE "${_dir}/a.cpp" "QAmbientSound")
  qwg_expect("name is the whole file" "${_dir}" FAIL "a.cpp: QAmbientSound")

  # Several files and names are all reported, not just the first.
  set(_dir "${fixture_dir}/several")
  qwg_write_clean_tree("${_dir}")
  file(WRITE "${_dir}/a.cpp" "QSoundEffect s;\n")
  file(WRITE "${_dir}/b/c.h" "QAudioDecoder *d; QSpatialSound *x;\n")
  qwg_expect("several matches" "${_dir}" FAIL
    "a.cpp: QSoundEffect" "b/c.h: QAudioDecoder" "b/c.h: QSpatialSound")

  # A file symlink inside the tree is read through.
  set(_dir "${fixture_dir}/symlink")
  qwg_write_clean_tree("${_dir}")
  file(WRITE "${fixture_dir}/outside-target.txt" "QSoundEffect s;\n")
  file(CREATE_LINK "${fixture_dir}/outside-target.txt" "${_dir}/app/linked.cpp"
    RESULT _link_rc SYMBOLIC)
  if (_link_rc STREQUAL "0")
    qwg_expect("file symlink" "${_dir}" FAIL "app/linked.cpp: QSoundEffect")
  else()
    message(FATAL_ERROR "self-test 'file symlink': could not create a symlink: ${_link_rc}")
  endif()

  # A missing root, an empty root, a tree with no source file and a regular
  # file given as the root must not pass.
  qwg_expect("missing root" "${fixture_dir}/does-not-exist" FAIL "not a directory")
  file(MAKE_DIRECTORY "${fixture_dir}/empty")
  qwg_expect("empty root" "${fixture_dir}/empty" FAIL "nothing was checked")
  file(WRITE "${fixture_dir}/no-sources/readme.txt" "QSoundEffect\n")
  qwg_expect("no source files" "${fixture_dir}/no-sources" FAIL "nothing was checked")
  qwg_expect("file as root" "${fixture_dir}/outside-target.txt" FAIL "not a directory")
endfunction()

if (SELF_TEST)
  if (NOT FIXTURE_DIR OR NOT SOURCE_DIR)
    message(FATAL_ERROR "QtWavApiSourceGuard: SELF_TEST needs FIXTURE_DIR and SOURCE_DIR")
  endif()
  qwg_self_test("${FIXTURE_DIR}")
  qwg_check("${SOURCE_DIR}")
elseif (DEFINED SCAN_ROOT)
  qwg_check("${SCAN_ROOT}")
else()
  message(FATAL_ERROR "QtWavApiSourceGuard: pass -DSCAN_ROOT=<dir>, or -DSELF_TEST=ON -DFIXTURE_DIR=<dir> -DSOURCE_DIR=<src>")
endif()
