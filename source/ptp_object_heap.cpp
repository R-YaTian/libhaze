/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <haze.hpp>

namespace haze {

    namespace {

        /* Max heap to allocate. */
        /* Original Haze allocates the entire heap as there's no reason not to. */
        /* As we are a library, we want to allocate as little as possible. */
        static constexpr u32 HeapBlock = 4_MB;
        static constexpr u32 AppletHeapBlock = 1_MB;
        static constexpr u32 ApplicationMaxHeapBlocks = 64;
        static constexpr u32 AppletMaxHeapBlocks = 64;
    }

    void PtpObjectHeap::Initialize() {
        /* If we're already initialized, skip re-initialization. */
        if (m_heap_block_size != 0) {
            log_write("Heap already initialized, skipping re-initialization\n");
            return;
        }

        /* Estimate how much memory we can reserve. */
        size_t mem_used = 0;
        HAZE_R_ABORT_UNLESS(svcGetInfo(std::addressof(mem_used), InfoType_UsedMemorySize, svc::CurrentProcess, 0));

        /* Calculate size of blocks. */
        m_heap_block_size = mem_used / 2;
        HAZE_ASSERT(m_heap_block_size > 0);

        /* Allocate the memory. */
        const auto applet_type = appletGetAppletType();
        const bool is_application = applet_type == AppletType_Application || applet_type == AppletType_SystemApplication;
        m_heap_block_size = std::min(is_application ? HeapBlock : AppletHeapBlock, m_heap_block_size);
        m_max_heap_blocks = is_application ? ApplicationMaxHeapBlocks : AppletMaxHeapBlocks;
        log_write("Allocating %u bytes for each heap block, up to %u blocks\n", m_heap_block_size, m_max_heap_blocks);
        m_heap_blocks[0] = std::malloc(m_heap_block_size);
        HAZE_ASSERT(m_heap_blocks[0] != nullptr);
        m_num_heap_blocks = 1;
        m_current_heap_block = 0;

        /* Set the address to allocate from. */
        m_next_address = m_heap_blocks[0];
    }

    bool PtpObjectHeap::AdvanceToNextBlock() {
        if (m_current_heap_block + 1 >= m_max_heap_blocks) {
            return false;
        }

        void *block = std::malloc(m_heap_block_size);
        if (block == nullptr) {
            return false;
        }

        m_current_heap_block++;
        m_heap_blocks[m_current_heap_block] = block;
        m_num_heap_blocks = m_current_heap_block + 1;
        m_next_address = block;
        return true;
    }

    void PtpObjectHeap::Finalize() {
        if (m_heap_block_size == 0) {
            log_write("Heap not initialized, skipping finalization\n");
            return;
        }

        /* Tear down the heap, allowing a subsequent call to Initialize() if desired. */
        for (size_t i = 0; i < m_num_heap_blocks; i++) {
            std::free(m_heap_blocks[i]);
            m_heap_blocks[i] = nullptr;
        }

        m_next_address       = nullptr;
        m_heap_block_size    = 0;
        m_current_heap_block = 0;
        m_num_heap_blocks    = 0;
        log_write("Heap finalized\n");
    }

}
