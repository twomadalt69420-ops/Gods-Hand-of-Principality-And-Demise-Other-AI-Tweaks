#pragma once
// Keep the updater and data migration on the numeric CMake version.
#ifndef GH_VERSION
#define GH_VERSION "dev"
#endif
#if defined(GH_ENABLE_GHX) || defined(GH_GHX_PORTABLE_READER)
#define GH_DISPLAY_VERSION GH_VERSION " (GHX)"
#else
#define GH_DISPLAY_VERSION GH_VERSION
#endif
