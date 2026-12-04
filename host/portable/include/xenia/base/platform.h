// Copyright 2026 ZeroFG authors. SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-or-later
//
// The portable host kit's stand-in for Xenia's platform switches. On Android
// the presenter moves frames as AHardwareBuffers with sync files and presents
// on an ANativeWindow; on Apple (MoltenVK) it shares Metal textures and events
// between the devices, observes completion on timelines and presents on a
// CAMetalLayer.
#ifndef ZEROFG_PORTABLE_XENIA_BASE_PLATFORM_H_
#define ZEROFG_PORTABLE_XENIA_BASE_PLATFORM_H_

#if defined(__ANDROID__)
#define XE_PLATFORM_ANDROID 1
#else
#define XE_PLATFORM_ANDROID 0
#endif

#if defined(__APPLE__)
#define XE_PLATFORM_APPLE 1
#else
#define XE_PLATFORM_APPLE 0
#endif

#endif  // ZEROFG_PORTABLE_XENIA_BASE_PLATFORM_H_
