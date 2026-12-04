# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file LICENSE.rst or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION ${CMAKE_VERSION}) # this file comes with cmake

# If CMAKE_DISABLE_SOURCE_CHANGES is set to true and the source directory is an
# existing directory in our source tree, calling file(MAKE_DIRECTORY) on it
# would cause a fatal error, even though it would be a no-op.
if(NOT EXISTS "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-src")
  file(MAKE_DIRECTORY "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-src")
endif()
file(MAKE_DIRECTORY
  "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-build"
  "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-subbuild/msga_harfbuzz-populate-prefix"
  "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-subbuild/msga_harfbuzz-populate-prefix/tmp"
  "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-subbuild/msga_harfbuzz-populate-prefix/src/msga_harfbuzz-populate-stamp"
  "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-subbuild/msga_harfbuzz-populate-prefix/src"
  "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-subbuild/msga_harfbuzz-populate-prefix/src/msga_harfbuzz-populate-stamp"
)

set(configSubDirs )
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-subbuild/msga_harfbuzz-populate-prefix/src/msga_harfbuzz-populate-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "/Users/bed/source/make-slack-great-again/build-release-mac-multi/_deps/msga_harfbuzz-subbuild/msga_harfbuzz-populate-prefix/src/msga_harfbuzz-populate-stamp${cfgdir}") # cfgdir has leading slash
endif()
