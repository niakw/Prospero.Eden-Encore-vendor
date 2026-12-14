// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/hle/service/nvnflinger/ui/graphic_buffer.h"

namespace Service::android {

static NvGraphicBuffer GetBuffer(std::shared_ptr<NvGraphicBuffer>& buffer) {
    if (buffer) {
        return *buffer;
    } else {
        return {};
    }
}

GraphicBuffer::GraphicBuffer(u32 width_, u32 height_, PixelFormat format_, u32 usage_)
    : NvGraphicBuffer(width_, height_, format_, usage_), m_nvmap(nullptr) {}

GraphicBuffer::GraphicBuffer(Service::Nvidia::NvCore::NvMap& nvmap,
                             std::shared_ptr<NvGraphicBuffer> buffer)
    : NvGraphicBuffer(GetBuffer(buffer)), m_nvmap(std::addressof(nvmap)) {
    if (this->BufferId() > 0) {
        // Acquire the source NVDRV session BEFORE a duplicate or pin. Without
        // this lease, guest FD teardown may unregister the ASID while the
        // compositor still reads a mapped GraphicBuffer.
        const auto session = m_nvmap->RetainHandleSession(this->BufferId());
        if (!session) return;
        m_session_id = *session;
        m_has_session_lease = true;
        // DuplicateHandle's legacy void API conceals a failed duplicate.
        // Acquire the exact handle under its own mutex before pinning. Never
        // unpin/free another owner's count if this acquisition fails.
        bool duplicated = false;
        if (const auto handle = m_nvmap->GetHandle(this->BufferId())) {
            duplicated = handle->Duplicate(true) == Nvidia::NvResult::Success;
        }
        if (!duplicated) {
            return;
        }
        if (!m_nvmap->PinHandle(this->BufferId(), false)) {
            // The duplicate succeeded but mapping did not. Roll it back
            // exactly once; the destructor has no ownership to release.
            const auto freed = m_nvmap->FreeHandle(this->BufferId(), true);
            if (freed && freed->can_unlock)
                m_nvmap->UnlockHandleMemory(m_session_id, *freed);
            return;
        }
        m_has_nvmap_pin = true;
    }
}

GraphicBuffer::~GraphicBuffer() {
    if (m_has_nvmap_pin) {
        m_nvmap->UnpinHandle(this->BufferId());
        const auto freed = m_nvmap->FreeHandle(this->BufferId(), true);
        if (freed && freed->can_unlock)
            m_nvmap->UnlockHandleMemory(m_session_id, *freed);
    }
    // Always drop the lease, including failed duplicate/pin admission.
    // Final ASID and process teardown must happen after the last unpin,
    // internal duplicate release, and guest device-memory unlock.
    if (m_has_session_lease)
        m_nvmap->ReleaseHandleSession(m_session_id);
}

} // namespace Service::android
