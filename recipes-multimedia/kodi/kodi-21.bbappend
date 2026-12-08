require kodi-21-apache-archive.inc

# Kodi Omega does not build with these warnings promoted to errors by the
# scarthgap GCC.
TARGET_CXXFLAGS += "-Wno-error=deprecated-copy -Wno-error=nonnull-compare -Wno-attributes"
