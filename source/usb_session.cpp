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
#include <haze/thread.hpp>
#include <iterator>

namespace haze {

    namespace {

        constexpr const u32 DefaultInterfaceNumber = USBDS_DEFAULT_InterfaceNumber;
        constexpr u8 CtrlReqTypeClassInterfaceIn  = static_cast<u8>(USB_ENDPOINT_IN) | static_cast<u8>(USB_REQUEST_TYPE_CLASS) | static_cast<u8>(USB_RECIPIENT_INTERFACE);
        constexpr u8 CtrlReqTypeClassInterfaceOut = static_cast<u8>(USB_ENDPOINT_OUT) | static_cast<u8>(USB_REQUEST_TYPE_CLASS) | static_cast<u8>(USB_RECIPIENT_INTERFACE);
        alignas(4_KB) u8 g_ctrl_buffer[4_KB]{};

#if defined(__SWITCH2__)
        /* Switch 2's usb:ds takes Switch 1 11.0.0's commands, except on the
         * interface: AppendConfigurationData is command 6 (Switch 1: 10), and
         * the control transfer events that usbDsRegisterInterface asks for
         * (command 5) fail. So the interface and its endpoints are registered
         * here, as OunceMTP does (github.com/venustrikes/ouncemtp, ISC). */
        constexpr const char *ProductName = "Nintendo Switch 2";
        constexpr bool HasControlRequests = false;
        constexpr u8 InterfaceSlots = 4;

        constinit UsbDsInterface g_interface;
        constinit UsbDsEndpoint g_endpoints[UsbSessionEndpoint_Count];
        constinit u32 g_endpoint_count;

        Result RegisterInterface(UsbDsInterface **out) {
            Service *ds = usbDsGetServiceSession();
            Result rc = 0;
            for (u8 slot = 0; slot < InterfaceSlots; slot++) {
                g_interface = {};
                serviceAssumeDomain(ds);
                rc = serviceDispatchIn(ds, 1, slot, .out_num_objects = 1, .out_objects = std::addressof(g_interface.s));
                if (R_SUCCEEDED(rc)) {
                    g_interface.initialized = true;
                    g_interface.interface_index = slot;
                    *out = std::addressof(g_interface);
                    R_SUCCEED();
                }
            }
            R_RETURN(rc);
        }

        Result AppendConfigurationData(UsbDsInterface *interface, UsbDeviceSpeed speed, const void *buffer, size_t size) {
            const u32 in = speed;
            serviceAssumeDomain(std::addressof(interface->s));
            R_RETURN(serviceDispatchIn(std::addressof(interface->s), 6, in,
                .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
                .buffers = { { buffer, size } }));
        }

        Result RegisterEndpoint(UsbDsInterface *interface, UsbDsEndpoint **out, u8 address) {
            UsbDsEndpoint *endpoint = std::addressof(g_endpoints[g_endpoint_count]);
            *endpoint = {};
            serviceAssumeDomain(std::addressof(interface->s));
            R_TRY(serviceDispatchIn(std::addressof(interface->s), 0, address, .out_num_objects = 1, .out_objects = std::addressof(endpoint->s)));
            endpoint->initialized = true;
            g_endpoint_count++;

            Handle event = INVALID_HANDLE;
            serviceAssumeDomain(std::addressof(endpoint->s));
            R_TRY(serviceDispatch(std::addressof(endpoint->s), 2, .out_handle_attrs = { SfOutHandleAttr_HipcCopy }, .out_handles = std::addressof(event)));
            eventLoadRemote(std::addressof(endpoint->CompletionEvent), event, false);

            *out = endpoint;
            R_SUCCEED();
        }

        /* usbDsExit only closes the objects libnx registered. */
        void ReleaseObjects() {
            for (u32 i = 0; i < g_endpoint_count; i++) {
                UsbDsEndpoint *endpoint = std::addressof(g_endpoints[i]);
                usbDsEndpoint_Cancel(endpoint);
                eventClose(std::addressof(endpoint->CompletionEvent));
                serviceAssumeDomain(std::addressof(endpoint->s));
                serviceClose(std::addressof(endpoint->s));
                endpoint->initialized = false;
            }
            g_endpoint_count = 0;

            if (g_interface.initialized) {
                serviceAssumeDomain(std::addressof(g_interface.s));
                serviceClose(std::addressof(g_interface.s));
                g_interface.initialized = false;
            }
        }
#else
        constexpr const char *ProductName = "Nintendo Switch";
        constexpr bool HasControlRequests = true;

        Result RegisterInterface(UsbDsInterface **out) {
            R_RETURN(usbDsRegisterInterface(out));
        }

        Result AppendConfigurationData(UsbDsInterface *interface, UsbDeviceSpeed speed, const void *buffer, size_t size) {
            R_RETURN(usbDsInterface_AppendConfigurationData(interface, speed, buffer, size));
        }

        Result RegisterEndpoint(UsbDsInterface *interface, UsbDsEndpoint **out, u8 address) {
            R_RETURN(usbDsInterface_RegisterEndpoint(interface, out, address));
        }

        void ReleaseObjects() { /* ... */ }
#endif

    }

    Result UsbSession::Initialize1x(const UsbCommsInterfaceInfo *info) {
        struct usb_interface_descriptor interface_descriptor = {
            .bLength            = USB_DT_INTERFACE_SIZE,
            .bDescriptorType    = USB_DT_INTERFACE,
            .bInterfaceNumber   = DefaultInterfaceNumber,
            .bInterfaceClass    = info->bInterfaceClass,
            .bInterfaceSubClass = info->bInterfaceSubClass,
            .bInterfaceProtocol = info->bInterfaceProtocol,
        };

        struct usb_endpoint_descriptor endpoint_descriptor_in = {
            .bLength          = USB_DT_ENDPOINT_SIZE,
            .bDescriptorType  = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_IN,
            .bmAttributes     = USB_TRANSFER_TYPE_BULK,
            .wMaxPacketSize   = PtpUsbBulkHighSpeedMaxPacketLength,
        };

        struct usb_endpoint_descriptor endpoint_descriptor_out = {
            .bLength          = USB_DT_ENDPOINT_SIZE,
            .bDescriptorType  = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_OUT,
            .bmAttributes     = USB_TRANSFER_TYPE_BULK,
            .wMaxPacketSize   = PtpUsbBulkHighSpeedMaxPacketLength,
        };

        struct usb_endpoint_descriptor endpoint_descriptor_interrupt = {
            .bLength          = USB_DT_ENDPOINT_SIZE,
            .bDescriptorType  = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_IN,
            .bmAttributes     = USB_TRANSFER_TYPE_INTERRUPT,
            .wMaxPacketSize   = 0x18,
            .bInterval        = 0x4,
        };

        /* Set up interface. */
        R_TRY(usbDsGetDsInterface(std::addressof(m_interface), std::addressof(interface_descriptor), "usb"));

        /* Set up endpoints. */
        R_TRY(usbDsInterface_GetDsEndpoint(m_interface, std::addressof(m_endpoints[UsbSessionEndpoint_Write]), std::addressof(endpoint_descriptor_in)));
        R_TRY(usbDsInterface_GetDsEndpoint(m_interface, std::addressof(m_endpoints[UsbSessionEndpoint_Read]), std::addressof(endpoint_descriptor_out)));
        R_TRY(usbDsInterface_GetDsEndpoint(m_interface, std::addressof(m_endpoints[UsbSessionEndpoint_Interrupt]), std::addressof(endpoint_descriptor_interrupt)));

        R_RETURN(usbDsInterface_EnableInterface(m_interface));
    }

    Result UsbSession::Initialize5x(const UsbCommsInterfaceInfo *info) {
        struct usb_interface_descriptor interface_descriptor = {
            .bLength            = USB_DT_INTERFACE_SIZE,
            .bDescriptorType    = USB_DT_INTERFACE,
            .bInterfaceNumber   = DefaultInterfaceNumber,
            .bNumEndpoints      = 3,
            .bInterfaceClass    = info->bInterfaceClass,
            .bInterfaceSubClass = info->bInterfaceSubClass,
            .bInterfaceProtocol = info->bInterfaceProtocol,
        };

        struct usb_endpoint_descriptor endpoint_descriptor_in = {
            .bLength          = USB_DT_ENDPOINT_SIZE,
            .bDescriptorType  = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_IN,
            .bmAttributes     = USB_TRANSFER_TYPE_BULK,
            .wMaxPacketSize   = PtpUsbBulkFullSpeedMaxPacketLength,
        };

        struct usb_endpoint_descriptor endpoint_descriptor_out = {
            .bLength          = USB_DT_ENDPOINT_SIZE,
            .bDescriptorType  = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_OUT,
            .bmAttributes     = USB_TRANSFER_TYPE_BULK,
            .wMaxPacketSize   = PtpUsbBulkFullSpeedMaxPacketLength,
        };

        struct usb_endpoint_descriptor endpoint_descriptor_interrupt = {
            .bLength          = USB_DT_ENDPOINT_SIZE,
            .bDescriptorType  = USB_DT_ENDPOINT,
            .bEndpointAddress = USB_ENDPOINT_IN,
            .bmAttributes     = USB_TRANSFER_TYPE_INTERRUPT,
            .wMaxPacketSize   = 0x18,
            .bInterval        = 0x6,
        };

        struct usb_ss_endpoint_companion_descriptor endpoint_companion = {
            .bLength           = sizeof(struct usb_ss_endpoint_companion_descriptor),
            .bDescriptorType   = USB_DT_SS_ENDPOINT_COMPANION,
            .bMaxBurst         = 0x0f,
            .bmAttributes      = 0x00,
            .wBytesPerInterval = 0x00,
        };

        struct usb_ss_endpoint_companion_descriptor endpoint_companion_interrupt = {
            .bLength           = sizeof(struct usb_ss_endpoint_companion_descriptor),
            .bDescriptorType   = USB_DT_SS_ENDPOINT_COMPANION,
            .bMaxBurst         = 0x00,
            .bmAttributes      = 0x00,
            .wBytesPerInterval = 0x00,
        };

        R_TRY(RegisterInterface(std::addressof(m_interface)));

        u8 iInterface;
        R_TRY(usbDsAddUsbStringDescriptor(std::addressof(iInterface), "MTP"));

        interface_descriptor.bInterfaceNumber = m_interface->interface_index;
        interface_descriptor.iInterface = iInterface;
        endpoint_descriptor_in.bEndpointAddress += interface_descriptor.bInterfaceNumber + 1;
        endpoint_descriptor_out.bEndpointAddress += interface_descriptor.bInterfaceNumber + 1;
        endpoint_descriptor_interrupt.bEndpointAddress += interface_descriptor.bInterfaceNumber + 2;

        /* Full speed config. */
        endpoint_descriptor_in.wMaxPacketSize  = PtpUsbBulkFullSpeedMaxPacketLength;
        endpoint_descriptor_out.wMaxPacketSize = PtpUsbBulkFullSpeedMaxPacketLength;
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Full, std::addressof(interface_descriptor), USB_DT_INTERFACE_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Full, std::addressof(endpoint_descriptor_in), USB_DT_ENDPOINT_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Full, std::addressof(endpoint_descriptor_out), USB_DT_ENDPOINT_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Full, std::addressof(endpoint_descriptor_interrupt), USB_DT_ENDPOINT_SIZE));

        /* High speed config. */
        endpoint_descriptor_in.wMaxPacketSize  = PtpUsbBulkHighSpeedMaxPacketLength;
        endpoint_descriptor_out.wMaxPacketSize = PtpUsbBulkHighSpeedMaxPacketLength;
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_High, std::addressof(interface_descriptor), USB_DT_INTERFACE_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_High, std::addressof(endpoint_descriptor_in), USB_DT_ENDPOINT_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_High, std::addressof(endpoint_descriptor_out), USB_DT_ENDPOINT_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_High, std::addressof(endpoint_descriptor_interrupt), USB_DT_ENDPOINT_SIZE));

        /* Super speed config. */
        endpoint_descriptor_in.wMaxPacketSize  = PtpUsbBulkSuperSpeedMaxPacketLength;
        endpoint_descriptor_out.wMaxPacketSize = PtpUsbBulkSuperSpeedMaxPacketLength;
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Super, std::addressof(interface_descriptor), USB_DT_INTERFACE_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Super, std::addressof(endpoint_descriptor_in), USB_DT_ENDPOINT_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Super, std::addressof(endpoint_companion), USB_DT_SS_ENDPOINT_COMPANION_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Super, std::addressof(endpoint_descriptor_out), USB_DT_ENDPOINT_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Super, std::addressof(endpoint_companion), USB_DT_SS_ENDPOINT_COMPANION_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Super, std::addressof(endpoint_descriptor_interrupt), USB_DT_ENDPOINT_SIZE));
        R_TRY(AppendConfigurationData(m_interface, UsbDeviceSpeed_Super, std::addressof(endpoint_companion_interrupt), USB_DT_SS_ENDPOINT_COMPANION_SIZE));

        /* Set up endpoints. */
        R_TRY(RegisterEndpoint(m_interface, std::addressof(m_endpoints[UsbSessionEndpoint_Write]), endpoint_descriptor_in.bEndpointAddress));
        R_TRY(RegisterEndpoint(m_interface, std::addressof(m_endpoints[UsbSessionEndpoint_Read]), endpoint_descriptor_out.bEndpointAddress));
        R_TRY(RegisterEndpoint(m_interface, std::addressof(m_endpoints[UsbSessionEndpoint_Interrupt]), endpoint_descriptor_interrupt.bEndpointAddress));

        R_RETURN(usbDsInterface_EnableInterface(m_interface));
    }

    Result UsbSession::Initialize(const UsbCommsInterfaceInfo *info, u16 id_vendor, u16 id_product) {
        ueventCreate(std::addressof(m_ctrl_event), false);
        R_TRY(usbDsInitialize());

        if (hosversionAtLeast(5, 0, 0)) {
            /* Report language as US English. */
            static const u16 supported_langs[1] = { 0x0409 };
            R_TRY(usbDsAddUsbLanguageStringDescriptor(nullptr, supported_langs, util::size(supported_langs)));

            /* Report strings. */
            u8 iManufacturer, iProduct, iSerialNumber;
            R_TRY(usbDsAddUsbStringDescriptor(std::addressof(iManufacturer), "Nintendo"));
            R_TRY(usbDsAddUsbStringDescriptor(std::addressof(iProduct), ProductName));
            R_TRY(usbDsAddUsbStringDescriptor(std::addressof(iSerialNumber), GetSerialNumber()));

            /* Send device descriptors */
            struct usb_device_descriptor device_descriptor = {
                .bLength            = USB_DT_DEVICE_SIZE,
                .bDescriptorType    = USB_DT_DEVICE,
                .bcdUSB             = 0x0110, // set below.
                .bDeviceClass       = 0x00,
                .bDeviceSubClass    = 0x00,
                .bDeviceProtocol    = 0x00,
                .bMaxPacketSize0    = 0x40, // set below for SuperSpeed.
                .idVendor           = id_vendor,
                .idProduct          = id_product,
                .bcdDevice          = 0x0100,
                .iManufacturer      = iManufacturer,
                .iProduct           = iProduct,
                .iSerialNumber      = iSerialNumber,
                .bNumConfigurations = 0x01
            };

            device_descriptor.bcdUSB = 0x0110;
            R_TRY(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, std::addressof(device_descriptor)));

            device_descriptor.bcdUSB = 0x0200;
            R_TRY(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, std::addressof(device_descriptor)));

            device_descriptor.bcdUSB = 0x0300;
            device_descriptor.bMaxPacketSize0 = 0x09;
            R_TRY(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, std::addressof(device_descriptor)));

            /* Binary Object Store */
            u8 bos[0x16] = {
                0x05,       /* .bLength */
                USB_DT_BOS, /* .bDescriptorType */
                0x16, 0x00, /* .wTotalLength */
                0x02,       /* .bNumDeviceCaps */

                /* USB 2.0 */
                0x07,                     /* .bLength */
                USB_DT_DEVICE_CAPABILITY, /* .bDescriptorType */
                0x02,                     /* .bDevCapabilityType */
                0x02, 0x00, 0x00, 0x00,   /* .bmAttributes */

                /* USB 3.0 */
                0x0a,                     /* .bLength */
                USB_DT_DEVICE_CAPABILITY, /* .bDescriptorType */
                0x03,                     /* .bDevCapabilityType */
                0x00,                     /* .bmAttributes */
                0x0e, 0x00,               /* .wSpeedSupported */
                0x03,                     /* .bFunctionalitySupport */
                0x00,                     /* .bU1DevExitLat */
                0x00, 0x00                /* .bU2DevExitLat */
            };
            R_TRY(usbDsSetBinaryObjectStore(bos, sizeof(bos)));
        }

        if (hosversionAtLeast(5, 0, 0)) {
            R_TRY(this->Initialize5x(info));
            if constexpr (HasControlRequests) {
                R_TRY(this->StartCtrlThread());
            }
            if (const Result rc = usbDsEnable(); R_FAILED(rc)) {
                this->StopCtrlThread();
                R_RETURN(rc);
            }
        } else {
            R_TRY(this->Initialize1x(info));
            R_TRY(this->StartCtrlThread());
        }

        R_SUCCEED();
    }

    void UsbSession::StopCtrlThread() {
        if (m_ctrl_thread_running) {
            ueventSignal(std::addressof(m_ctrl_stop_event));
            threadWaitForExit(std::addressof(m_ctrl_thread));
            threadClose(std::addressof(m_ctrl_thread));
            m_ctrl_thread_running = false;
        }
    }

    void UsbSession::Finalize() {
        this->StopCtrlThread();

        m_cancel_epoch.Reset();
        m_reset_epoch.Reset();
        ueventClear(std::addressof(m_ctrl_event));
        ReleaseObjects();
        m_interface = nullptr;
        std::fill(std::begin(m_endpoints), std::end(m_endpoints), nullptr);
        usbDsExit();
    }

    Result UsbSession::StartCtrlThread() {
        m_cancel_epoch.Reset();
        m_reset_epoch.Reset();
        ueventClear(std::addressof(m_ctrl_event));

        ueventCreate(std::addressof(m_ctrl_stop_event), false);
        R_TRY(sphaira::utils::CreateThread(std::addressof(m_ctrl_thread), CtrlThreadFunc, this, 32 * 1024, sphaira::utils::MtpCtrlThreadPriority));

        const Result rc = threadStart(std::addressof(m_ctrl_thread));
        if (R_FAILED(rc)) {
            threadClose(std::addressof(m_ctrl_thread));
            R_RETURN(rc);
        }

        m_ctrl_thread_running = true;
        R_SUCCEED();
    }

    void UsbSession::CtrlThreadFunc(void *arg) {
        static_cast<UsbSession *>(arg)->CtrlThreadMain();
    }

    void UsbSession::CtrlThreadMain() {
        log_write("CtrlThread: started\n");
        while (true) {
            s32 waiter_idx = -1;
            const Waiter waiters[] = {
                waiterForUEvent(std::addressof(m_ctrl_stop_event)),
                waiterForEvent(std::addressof(m_interface->SetupEvent)),
            };

            const Result rc = waitObjects(std::addressof(waiter_idx), waiters, 2, UINT64_MAX);
            if (R_FAILED(rc) || waiter_idx == 0) {
                break;
            }

            R_DISCARD(eventClear(std::addressof(m_interface->SetupEvent)));
            this->HandleSetupPacket();
        }
        log_write("CtrlThread: stopped\n");
    }

    Result UsbSession::CtrlTransfer(bool in, void *buffer, u32 size, u32 *out_transferred_size) {
        u32 urb_id = 0;
        if (in) {
            R_TRY(usbDsInterface_CtrlInPostBufferAsync(m_interface, buffer, size, std::addressof(urb_id)));
        } else {
            R_TRY(usbDsInterface_CtrlOutPostBufferAsync(m_interface, buffer, size, std::addressof(urb_id)));
        }

        Event * const comp_event = in
            ? std::addressof(m_interface->CtrlInCompletionEvent)
            : std::addressof(m_interface->CtrlOutCompletionEvent);

        const u64 deadline = armGetSystemTick() + armNsToTicks(2'000'000'000ULL);
        while (true) {
            const u64 now = armGetSystemTick();
            if (now >= deadline) {
                R_THROW(MAKERESULT(Module_Libnx, LibnxError_Timeout));
            }

            s32 waiter_idx = -1;
            const Waiter waiters[] = {
                waiterForUEvent(std::addressof(m_ctrl_stop_event)),
                waiterForEvent(comp_event),
            };

            const Result wait_rc = waitObjects(std::addressof(waiter_idx), waiters, 2, armTicksToNs(deadline - now));
            R_UNLESS(R_SUCCEEDED(wait_rc), wait_rc);
            if (waiter_idx == 0) {
                R_THROW(haze::ResultStopRequested());
            }

            R_TRY(eventClear(comp_event));

            UsbDsReportData report_data{};
            if (in) {
                R_TRY(usbDsInterface_GetCtrlInReportData(m_interface, std::addressof(report_data)));
            } else {
                R_TRY(usbDsInterface_GetCtrlOutReportData(m_interface, std::addressof(report_data)));
            }

            u32 requested_size = 0;
            u32 transferred_size = 0;
            const Result parse_rc = usbDsParseReportData(std::addressof(report_data), urb_id, std::addressof(requested_size), std::addressof(transferred_size));
            if (parse_rc.GetValue() == MAKERESULT(Module_Libnx, LibnxError_NotFound)) {
                /* Earlier timed-out EP0 URB finished late; continue waiting for ours. */
                continue;
            }
            R_TRY(parse_rc);

            if (!in && size > 0) {
                armDCacheFlush(buffer, size);
            }
            if (out_transferred_size) {
                *out_transferred_size = transferred_size;
            }
            R_SUCCEED();
        }
    }

    Result UsbSession::CtrlStatusStage(bool in) {
        /* Horizon OS usb:ds requires an explicit 0-byte opposite-direction transfer for the EP0 Status stage. */
        R_RETURN(this->CtrlTransfer(in, g_ctrl_buffer, 0, nullptr));
    }

    void UsbSession::StallCtrl() {
        R_DISCARD(usbDsInterface_StallCtrl(m_interface));
    }

    void UsbSession::HandleGetDeviceStatus(const UsbCtrlRequest &setup) {
        if (setup.bRequestType != CtrlReqTypeClassInterfaceIn ||
            setup.wValue != 0 ||
            setup.wLength < sizeof(MtpDeviceStatusData)) {
            log_write("CtrlThread: invalid GetDeviceStatus request, stalling EP0\n");
            this->StallCtrl();
            return;
        }

        const bool busy = this->IsCancelRequested() || this->IsResetRequested();
        const MtpDeviceStatusData status{
            .length = sizeof(MtpDeviceStatusData),
            .code   = static_cast<u16>(busy ? PtpResponseCode_DeviceBusy : PtpResponseCode_Ok),
        };
        constexpr u32 xfer_size = sizeof(status);
        std::memcpy(g_ctrl_buffer, std::addressof(status), xfer_size);

        u32 transferred = 0;
        const Result xfer_rc = this->CtrlTransfer(true, g_ctrl_buffer, xfer_size, std::addressof(transferred));
        if (R_SUCCEEDED(xfer_rc)) {
            const Result status_rc = this->CtrlStatusStage(false);
            log_write("CtrlThread: GetDeviceStatus code=0x%04x rc=0x%08x status_rc=0x%08x transferred=%u\n",
                status.code, xfer_rc.GetValue(), status_rc.GetValue(), transferred);
        } else {
            log_write("CtrlThread: GetDeviceStatus code=0x%04x rc=0x%08x transferred=%u\n",
                status.code, xfer_rc.GetValue(), transferred);
            if (!haze::ResultStopRequested::Includes(xfer_rc)) {
                this->StallCtrl();
            }
        }
    }

    void UsbSession::HandleCancel(const UsbCtrlRequest &setup) {
        if (setup.bRequestType != CtrlReqTypeClassInterfaceOut ||
            setup.wValue != 0 ||
            setup.wLength < sizeof(MtpCancelRequestData) ||
            setup.wLength > sizeof(g_ctrl_buffer)) {
            log_write("CtrlThread: invalid Cancel request, stalling EP0\n");
            this->StallCtrl();
            return;
        }

        u32 transferred = 0;
        const Result xfer_rc = this->CtrlTransfer(false, g_ctrl_buffer, setup.wLength, std::addressof(transferred));
        if (R_FAILED(xfer_rc) || transferred < sizeof(MtpCancelRequestData)) {
            log_write("CtrlThread: Cancel OUT transfer failed: rc=0x%08x transferred=%u\n",
                xfer_rc.GetValue(), transferred);
            if (!haze::ResultStopRequested::Includes(xfer_rc)) {
                this->StallCtrl();
            }
            return;
        }

        MtpCancelRequestData cancel_data{};
        std::memcpy(std::addressof(cancel_data), g_ctrl_buffer, sizeof(cancel_data));
        if (cancel_data.cancellation_code != PtpEventCode_CancelTransaction) {
            log_write("CtrlThread: invalid Cancel code=0x%04x trans_id=0x%08x, stalling EP0\n",
                cancel_data.cancellation_code, cancel_data.transaction_id);
            this->StallCtrl();
            return;
        }

        /* The pending transfer, if any, is cancelled by its own thread. */
        m_cancel_epoch.Signal();
        ueventSignal(std::addressof(m_ctrl_event));

        const Result status_rc = this->CtrlStatusStage(true);
        log_write("CtrlThread: Cancel code=0x%04x trans_id=0x%08x status_rc=0x%08x\n",
            cancel_data.cancellation_code, cancel_data.transaction_id, status_rc.GetValue());
    }

    void UsbSession::HandleDeviceReset(const UsbCtrlRequest &setup) {
        if (setup.bRequestType != CtrlReqTypeClassInterfaceOut ||
            setup.wValue != 0 ||
            setup.wLength != 0) {
            log_write("CtrlThread: invalid DeviceReset request, stalling EP0\n");
            this->StallCtrl();
            return;
        }

        log_write("CtrlThread: DeviceReset received\n");
        m_reset_epoch.Signal();
        ueventSignal(std::addressof(m_ctrl_event));

        const Result ack_rc = this->CtrlStatusStage(true);
        log_write("CtrlThread: DeviceReset 0-byte CtrlIn status ACK rc=0x%08x\n", ack_rc.GetValue());
    }

    void UsbSession::HandleSetupPacket() {
        UsbCtrlRequest setup{};
        const Result rc = usbDsInterface_GetSetupPacket(m_interface, std::addressof(setup), sizeof(setup));
        if (R_FAILED(rc)) {
            log_write("CtrlThread: GetSetupPacket failed: 0x%08x\n", rc.GetValue());
            return;
        }

        log_write("CtrlThread: setup bmRequestType=0x%02x bRequest=0x%02x wValue=0x%04x wIndex=0x%04x wLength=%u\n",
            setup.bRequestType, setup.bRequest, setup.wValue, setup.wIndex, setup.wLength);

        const u8 req_type = setup.bRequestType & 0x60;
        const u8 recipient = setup.bRequestType & 0x1F;
        if (req_type != USB_REQUEST_TYPE_CLASS || recipient != USB_RECIPIENT_INTERFACE) {
            log_write("CtrlThread: unsupported non-class/interface setup request, stalling EP0\n");
            this->StallCtrl();
            return;
        }

        switch (setup.bRequest) {
            case MtpClassRequest_GetDeviceStatus:
                this->HandleGetDeviceStatus(setup);
                break;
            case MtpClassRequest_Cancel:
                this->HandleCancel(setup);
                break;
            case MtpClassRequest_DeviceReset:
                this->HandleDeviceReset(setup);
                break;
            default:
                log_write("CtrlThread: unsupported MTP class request 0x%02x, stalling EP0\n", setup.bRequest);
                this->StallCtrl();
                break;
        }
    }

    Result UsbSession::CancelEndpoint(UsbSessionEndpoint ep) {
        if (ep >= UsbSessionEndpoint_Count || !m_endpoints[ep]) {
            R_SUCCEED();
        }
        R_RETURN(usbDsEndpoint_Cancel(m_endpoints[ep]));
    }

    void UsbSession::ClearControlEvent() {
        /* Signal again if a new request came in meanwhile. */
        ueventClear(std::addressof(m_ctrl_event));
        if (this->IsCancelRequested() || this->IsResetRequested()) {
            ueventSignal(std::addressof(m_ctrl_event));
        }
    }

    u32 UsbSession::GetMaxPacketSize() const {
        UsbDeviceSpeed speed;
        if (hosversionAtLeast(8, 0, 0) && R_SUCCEEDED(usbDsGetSpeed(std::addressof(speed)))) {
            switch (speed) {
                case UsbDeviceSpeed_Super: return PtpUsbBulkSuperSpeedMaxPacketLength;
                case UsbDeviceSpeed_Full:  return PtpUsbBulkFullSpeedMaxPacketLength;
                default: break;
            }
        }
        return PtpUsbBulkHighSpeedMaxPacketLength;
    }

    bool UsbSession::GetConfigured() const {
        UsbState usb_state;

        HAZE_R_ABORT_UNLESS(usbDsGetState(std::addressof(usb_state)));

        return usb_state == UsbState_Configured;
    }

    Event *UsbSession::GetCompletionEvent(UsbSessionEndpoint ep) const {
        return std::addressof(m_endpoints[ep]->CompletionEvent);
    }

    Result UsbSession::TransferAsync(UsbSessionEndpoint ep, void *buffer, u32 size, u32 *out_urb_id) {
        log_write("Starting async transfer of %u bytes on endpoint %d\n", size, ep);
        R_RETURN(usbDsEndpoint_PostBufferAsync(m_endpoints[ep], buffer, size, out_urb_id));
    }

    Result UsbSession::GetTransferResult(UsbSessionEndpoint ep, u32 urb_id, u32 *out_transferred_size) {
        UsbDsReportData report_data;

        log_write("Getting transfer result for URB ID %u on endpoint %d\n", urb_id, ep);
        R_TRY(eventClear(std::addressof(m_endpoints[ep]->CompletionEvent)));
        R_TRY(usbDsEndpoint_GetReportData(m_endpoints[ep], std::addressof(report_data)));

        u32 requestedSize;
        R_TRY(usbDsParseReportData(std::addressof(report_data), urb_id, &requestedSize, out_transferred_size));
        log_write("Transfer complete: requested %u bytes, transferred %u bytes same: %u\n", requestedSize, *out_transferred_size, requestedSize == *out_transferred_size);

        R_SUCCEED();
    }

}
