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
#pragma once

#include <haze/common.hpp>

namespace haze {

    /* This simple linear allocator implementation allows us to rapidly reclaim the entire object graph. */
    /* This is critical for maintaining interactivity when a session is closed. */
    /* A new block is allocated when the current one is full. */
    class PtpObjectHeap {
        private:
            static constexpr size_t MaxHeapBlocks = 64;
        private:
            void *m_heap_blocks[MaxHeapBlocks];
            void *m_next_address;
            u32 m_heap_block_size;
            u32 m_current_heap_block;
            u32 m_num_heap_blocks;
            u32 m_max_heap_blocks;
        public:
            constexpr explicit PtpObjectHeap() : m_heap_blocks(), m_next_address(), m_heap_block_size(), m_current_heap_block(), m_num_heap_blocks(), m_max_heap_blocks() { /* ... */ }

            void Initialize();
            void Finalize();
        private:
            constexpr u8 *GetNextAddress()  const { return static_cast<u8 *>(m_next_address); }
            constexpr u8 *GetFirstAddress() const { return static_cast<u8 *>(m_heap_blocks[m_current_heap_block]); }

            constexpr u8 *GetCurrentBlockEnd() const {
                return this->GetFirstAddress() + m_heap_block_size;
            }

            constexpr bool AllocationIsPossible(size_t n) const {
                return n <= m_heap_block_size;
            }

            constexpr bool AllocationIsSatisfyable(size_t n) const {
                /* Check for overflow. */
                if (!util::CanAddWithoutOverflow(reinterpret_cast<uintptr_t>(this->GetNextAddress()), n)) {
                    return false;
                }

                /* Check if we would exceed the size of the current block. */
                if (this->GetNextAddress() + n > this->GetCurrentBlockEnd()) {
                    return false;
                }

                return true;
            }

            bool AdvanceToNextBlock();

            constexpr void *AllocateFromCurrentBlock(size_t n) {
                void *result = this->GetNextAddress();

                m_next_address = this->GetNextAddress() + n;

                return result;
            }
        public:
            template <typename T = void>
            T *Allocate(size_t n) {
                /* Check for overflow in alignment. */
                if (!util::CanAddWithoutOverflow(n, alignof(u64) - 1)) {
                    return nullptr;
                }

                /* Align the amount to satisfy allocation for u64. */
                n = util::AlignUp(n, alignof(u64));

                /* Check if the allocation is possible. */
                if (!this->AllocationIsPossible(n)) {
                    return nullptr;
                }

                /* If the allocation is not satisfyable now, we might be able to satisfy it on the next block. */
                /* However, if the next block would be empty, we won't be able to satisfy the request. */
                if (!this->AllocationIsSatisfyable(n) && !this->AdvanceToNextBlock()) {
                    return nullptr;
                }

                /* Allocate the memory. */
                return static_cast<T *>(this->AllocateFromCurrentBlock(n));
            }

            constexpr void Deallocate(void *p, size_t n) {
                /* Check for overflow in alignment. */
                if (!util::CanAddWithoutOverflow(n, alignof(u64) - 1)) {
                    return;
                }

                /* Align the amount to satisfy allocation for u64. */
                n = util::AlignUp(n, alignof(u64));

                /* If the pointer was the last allocation, return the memory to the heap. */
                if (static_cast<u8 *>(p) + n == this->GetNextAddress()) {
                    m_next_address = this->GetNextAddress() - n;
                }

                /* Otherwise, do nothing. */
                /* ... */
            }
    };

}
