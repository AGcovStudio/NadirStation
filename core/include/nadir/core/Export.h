// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Export/import decoration for the classes that live in nadir_core.
//
// Why this is not cosmetic: on Windows, taking the address of a function that lives in another
// module gives the address of the import thunk, not of the function itself. Qt matches a signal
// against its metaobject by comparing member function pointers, so without a declaration that says
// "this class comes from a DLL", every connect() to a ReceiverBridge failed with
//
//     QObject::connect: signal not found in nadir::ReceiverBridge
//
// and no samples ever reached the decoder. Marking the class __declspec(dllimport) makes the
// compiler take the member's address through the import table, so both sides compare equal. On
// ELF the same declaration is the default visibility, which is what a plugin needs anyway.

#if defined(_WIN32) || defined(__CYGWIN__)
#  if defined(NADIR_CORE_BUILD)
#    define NADIR_CORE_API __declspec(dllexport)
#  else
#    define NADIR_CORE_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define NADIR_CORE_API __attribute__((visibility("default")))
#else
#  define NADIR_CORE_API
#endif
