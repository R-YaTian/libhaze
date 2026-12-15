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

#include <atomic>
#include <haze/common.hpp>

namespace haze {

    enum UsbSessionEndpoint {
        UsbSessionEndpoint_Read      = 0,
        UsbSessionEndpoint_Write     = 1,
        UsbSessionEndpoint_Interrupt = 2,
        UsbSessionEndpoint_Count     = 3,
    };

    class UsbSession {
        private:
            struct ControlEpoch {
                std::atomic<u32> requested{0};
                std::atomic<u32> handled{0};

                constexpr ControlEpoch() = default;

                void Reset() {
                    requested.store(0, std::memory_order_release);
                    handled.store(0, std::memory_order_release);
                }

                void Signal() {
                    requested.fetch_add(1, std::memory_order_acq_rel);
                }

                u32 Get() const {
                    return requested.load(std::memory_order_acquire);
                }

                bool IsPending() const {
                    return requested.load(std::memory_order_acquire) != handled.load(std::memory_order_acquire);
                }

                void Acknowledge(u32 epoch) {
                    u32 cur = handled.load(std::memory_order_acquire);
                    while (cur < epoch && !handled.compare_exchange_weak(cur, epoch, std::memory_order_acq_rel, std::memory_order_acquire)) {
                    }
                }
            };
        private:
            UsbDsInterface *m_interface;
            UsbDsEndpoint *m_endpoints[UsbSessionEndpoint_Count];
            Thread m_ctrl_thread{};
            bool m_ctrl_thread_running{};
            UEvent m_ctrl_stop_event{};
            /* Signaled while a cancel or reset is pending. */
            UEvent m_ctrl_event{};
            ControlEpoch m_cancel_epoch{};
            ControlEpoch m_reset_epoch{};
        private:
            Result Initialize1x(const UsbCommsInterfaceInfo *info);
            Result Initialize5x(const UsbCommsInterfaceInfo *info);

            Result StartCtrlThread();
            void StopCtrlThread();
            static void CtrlThreadFunc(void *arg);
            void CtrlThreadMain();
            void HandleSetupPacket();
            void HandleGetDeviceStatus(const UsbCtrlRequest &setup);
            void HandleCancel(const UsbCtrlRequest &setup);
            void HandleDeviceReset(const UsbCtrlRequest &setup);
            Result CtrlTransfer(bool in, void *buffer, u32 size, u32 *out_transferred_size);
            Result CtrlStatusStage(bool in);
            void StallCtrl();
        public:
            constexpr explicit UsbSession() : m_interface(), m_endpoints() { /* ... */ }

            Result Initialize(const UsbCommsInterfaceInfo *info, u16 id_vendor, u16 id_product);
            void Finalize();

            bool GetConfigured() const;
            Event *GetCompletionEvent(UsbSessionEndpoint ep) const;
            Result TransferAsync(UsbSessionEndpoint ep, void *buffer, u32 size, u32 *out_urb_id);
            Result GetTransferResult(UsbSessionEndpoint ep, u32 urb_id, u32 *out_transferred_size);
            Result CancelEndpoint(UsbSessionEndpoint ep);
            u32 GetMaxPacketSize() const;
            UEvent *GetControlEvent() { return std::addressof(m_ctrl_event); }
            void ClearControlEvent();

            u32 GetCancelEpoch() const { return m_cancel_epoch.Get(); }
            u32 GetResetEpoch() const { return m_reset_epoch.Get(); }
            bool IsCancelRequested() const { return m_cancel_epoch.IsPending(); }
            bool IsResetRequested() const { return m_reset_epoch.IsPending(); }
            void AcknowledgeCancel(u32 epoch) { m_cancel_epoch.Acknowledge(epoch); }
            void AcknowledgeReset(u32 epoch) { m_reset_epoch.Acknowledge(epoch); }
    };

}
