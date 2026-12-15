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

        constinit UsbSession g_usb_session;

        /* How long a cancelled transfer is given to complete. */
        constexpr u64 CancelTimeoutNs = 1'000'000'000;

        /* The report is of an earlier cancelled transfer, or ours is still pending. */
        bool IsOtherTransfer(Result rc) {
            return rc.GetValue() == MAKERESULT(Module_Libnx, LibnxError_NotFound) || rc.GetValue() == 0x108C;
        }

    }

    bool IsTransportFailure(Result rc) {
        /* 140 is the usb module. */
        return haze::ResultStopRequested::Includes(rc) || haze::ResultFocusLost::Includes(rc) || haze::ResultNotConfigured::Includes(rc) ||
               haze::ResultTransferFailed::Includes(rc) || haze::ResultTransactionCancelled::Includes(rc) || haze::ResultDeviceReset::Includes(rc) ||
               rc.GetModule() == 140 || rc.GetModule() == Module_Kernel;
    }

    Result AsyncUsbServer::Initialize(const UsbCommsInterfaceInfo *interface_info, u16 id_vendor, u16 id_product, EventReactor *reactor) {
        m_reactor = reactor;
        m_observed_cancel_epoch = 0;
        m_observed_reset_epoch = 0;
        m_max_packet_size = 0;
        m_configured = false;

        /* Set up a new USB session. */
        R_TRY(g_usb_session.Initialize(interface_info, id_vendor, id_product));

        R_SUCCEED();
    }

    void AsyncUsbServer::Finalize() {
        g_usb_session.Finalize();
    }

    void AsyncUsbServer::ClearCancelRequest() const {
        g_usb_session.AcknowledgeCancel(m_observed_cancel_epoch);
        g_usb_session.ClearControlEvent();
    }

    void AsyncUsbServer::ClearResetRequest() const {
        g_usb_session.AcknowledgeCancel(m_observed_cancel_epoch);
        g_usb_session.AcknowledgeReset(m_observed_reset_epoch);
        g_usb_session.ClearControlEvent();
    }

    u32 AsyncUsbServer::GetMaxPacketSize() const {
        if (m_max_packet_size == 0) {
            m_max_packet_size = g_usb_session.GetMaxPacketSize();
        }
        return m_max_packet_size;
    }

    Result AsyncUsbServer::CheckControlRequests() const {
        if (g_usb_session.IsResetRequested()) {
            m_observed_cancel_epoch = g_usb_session.GetCancelEpoch();
            m_observed_reset_epoch = g_usb_session.GetResetEpoch();
            R_THROW(haze::ResultDeviceReset());
        }
        if (g_usb_session.IsCancelRequested()) {
            m_observed_cancel_epoch = g_usb_session.GetCancelEpoch();
            R_THROW(haze::ResultTransactionCancelled());
        }
        R_SUCCEED();
    }

    Result AsyncUsbServer::TransferPacketImpl(bool read, void *page, u32 size, u32 *out_size_transferred) const {
        u32 urb_id;
        s32 waiter_idx;

        /* The host may reconnect at another speed. */
        ON_RESULT_FAILURE {
            m_max_packet_size = 0;
            m_configured = false;
        };

        R_TRY(this->CheckControlRequests());

        /* If we're not configured yet, wait to become configured first. */
        if (!m_configured && !g_usb_session.GetConfigured()) {
            log_write("Not configured, waiting for configuration...\n");
            R_TRY(m_reactor->WaitFor(std::addressof(waiter_idx), waiterForEvent(usbDsGetStateChangeEvent())));
            R_TRY(eventClear(usbDsGetStateChangeEvent()));
            log_write("Woke up from configuration wait\n");

            R_THROW(haze::ResultNotConfigured());
        }

        /* Select the appropriate endpoint and begin a transfer. */
        UsbSessionEndpoint ep = read ? UsbSessionEndpoint_Read : UsbSessionEndpoint_Write;
        log_write("%s %u bytes\n", read ? "Reading" : "Writing", size);
        R_TRY(g_usb_session.TransferAsync(ep, page, size, std::addressof(urb_id)));

        while (true) {
            /* Wait for it to complete, or for the host to cancel or reset. */
            log_write("Waiting for transfer completion...\n");
            R_TRY(m_reactor->WaitFor(std::addressof(waiter_idx), waiterForEvent(g_usb_session.GetCompletionEvent(ep)), waiterForUEvent(g_usb_session.GetControlEvent())));
            log_write("Woke up from transfer wait\n");

            if (waiter_idx == 1) {
                /* Cancel it from this thread, and wait for it before the buffer is reused. */
                R_DISCARD(g_usb_session.CancelEndpoint(ep));
                R_DISCARD(waitSingle(waiterForEvent(g_usb_session.GetCompletionEvent(ep)), CancelTimeoutNs));
                u32 cancelled_size;
                R_DISCARD(g_usb_session.GetTransferResult(ep, urb_id, std::addressof(cancelled_size)));
                R_TRY(this->CheckControlRequests());
                R_THROW(haze::ResultTransferFailed());
            }

            /* Return what we transferred. */
            const Result rc = g_usb_session.GetTransferResult(ep, urb_id, out_size_transferred);
            if (IsOtherTransfer(rc)) {
                continue;
            }
            if (R_FAILED(rc)) {
                R_TRY(this->CheckControlRequests());
            }
            R_TRY(rc);
            m_configured = true;
            R_SUCCEED();
        }
    }

}
