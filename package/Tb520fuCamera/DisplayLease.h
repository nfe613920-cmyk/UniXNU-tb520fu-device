// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// Shared with the development NativeLegacyDisplay translation unit. Never
// sleep on its work loop. A camera cannot preempt an in-flight transfer.
extern "C" void lapis_camera_scanout_ready(bool linear);
extern "C" bool lapis_camera_writer_enter();
extern "C" void lapis_camera_writer_leave();

class LapisDisplayWriter {
    bool held=lapis_camera_writer_enter();
public:
    LapisDisplayWriter()=default;
    LapisDisplayWriter(const LapisDisplayWriter &)=delete;
    ~LapisDisplayWriter() { if (held) lapis_camera_writer_leave(); }
    explicit operator bool() const { return held; }
};
