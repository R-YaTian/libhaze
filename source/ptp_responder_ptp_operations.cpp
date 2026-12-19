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
#include <haze/ptp_data_builder.hpp>
#include <haze/ptp_data_parser.hpp>
#include <haze/ptp_responder_types.hpp>
#include <haze/thread.hpp>
#include "haze/threaded_file_transfer.hpp"
#include <limits>
#include <string_view>

namespace haze {

    Result PtpResponder::GetDeviceInfo(PtpDataParser &dp) {
        PtpDataBuilder db(m_buffers->usb_bulk_write_buffer, std::addressof(m_usb_server));

        /* Write the device info data. */
        R_TRY(db.WriteVariableLengthData(m_request_header, [&] () {
            R_TRY(db.Add(MtpStandardVersion));
            R_TRY(db.Add(MtpVendorExtensionId));
            R_TRY(db.Add(MtpStandardVersion));
            R_TRY(db.AddString(MtpVendorExtensionDesc));
            R_TRY(db.Add(MtpFunctionalModeDefault));
            R_TRY(db.AddArray(SupportedOperationCodes, util::size(SupportedOperationCodes)));
            R_TRY(db.AddArray(SupportedEventCodes, util::size(SupportedEventCodes)));
            R_TRY(db.AddArray(SupportedDeviceProperties, util::size(SupportedDeviceProperties)));
            R_TRY(db.AddArray(SupportedCaptureFormats, util::size(SupportedCaptureFormats)));
            R_TRY(db.AddArray(SupportedPlaybackFormats, util::size(SupportedPlaybackFormats)));
            R_TRY(db.AddString(MtpDeviceManufacturer));
            R_TRY(db.AddString(MtpDeviceModel));
            R_TRY(db.AddString(GetDeviceDescription()));
            R_TRY(db.AddString(GetSerialNumber()));

            R_SUCCEED();
        }));

        /* Write the success response. */
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::OpenSession(PtpDataParser &dp) {
        log_write("Opening session...\n");
        R_TRY(dp.Finalize());

        /* Close, if we're already open. */
        this->ForceCloseSession();

        /* Initialize the database. */
        m_session_open = true;
        m_object_database.Initialize(m_object_heap);

        /* Create the root storages. */
        for (const auto& fs : m_fs_entries) {
            const auto name = fs.impl.GetName();
            const auto storage_id = fs.storage_id;

            PtpObject *object;
            R_TRY(m_object_database.CreateOrFindObject("", name, PtpGetObjectHandles_RootParent, storage_id, std::addressof(object)));

            /* Register the root storages. */
            m_object_database.RegisterObject(object, storage_id);
            object->SetType(FileAttrType_DIR);
        }

        WriteCallbackSession(CallbackType_OpenSession);

        /* Write the success response. */
        log_write("Session opened.\n");
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::CloseSession(PtpDataParser &dp) {
        log_write("Closing session...\n");
        R_TRY(dp.Finalize());

        this->ForceCloseSession();

        WriteCallbackSession(CallbackType_CloseSession);

        /* Write the success response. */
        log_write("Session closed.\n");
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::GetStorageIds(PtpDataParser &dp) {
        log_write("GetStorageIds\n");
        R_TRY(dp.Finalize());

        PtpDataBuilder db(m_buffers->usb_bulk_write_buffer, std::addressof(m_usb_server));

        std::vector<u32> storage_ids;
        for (const auto& e : m_fs_entries) {
            storage_ids.emplace_back(e.storage_id);
        }

        /* Write the storage ID array. */
        R_TRY(db.WriteVariableLengthData(m_request_header, [&] {
            R_RETURN(db.AddArray(storage_ids.data(), std::size(storage_ids)));
        }));

        /* Write the success response. */
        log_write("Returning %zu storage IDs\n", storage_ids.size());
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::GetStorageInfo(PtpDataParser &dp) {
        log_write("GetStorageInfo\n");
        PtpDataBuilder db(m_buffers->usb_bulk_write_buffer, std::addressof(m_usb_server));
        PtpStorageInfo storage_info(DefaultStorageInfo);

        /* Get the storage ID the client requested information for. */
        u32 storage_id;
        R_TRY(dp.Read(std::addressof(storage_id)));
        R_TRY(dp.Finalize());
        log_write("Requested info for storage ID %u\n", storage_id);

        const auto it = std::find_if(m_fs_entries.cbegin(), m_fs_entries.cend(), [storage_id](auto& e){
            return storage_id == e.storage_id;
        });
        R_UNLESS(it != m_fs_entries.cend(), haze::ResultInvalidStorageId());

        s64 total_space, free_space;
        R_TRY(Fs(storage_id).GetTotalSpace("/", std::addressof(total_space)));
        R_TRY(Fs(storage_id).GetFreeSpace("/", std::addressof(free_space)));

        storage_info.max_capacity         = total_space;
        storage_info.free_space_in_bytes  = free_space;
        storage_info.free_space_in_images = 0;
        storage_info.storage_description = it->impl.GetDisplayName();

        if (it->impl.IsReadOnly()) {
            // todo: support removeable devices.
            storage_info.storage_type = PtpStorageType_FixedRom;
            storage_info.access_capability = PtpAccessCapability_ReadOnly;
        }

        /* Write the storage info data. */
        R_TRY(db.WriteVariableLengthData(m_request_header, [&] () {
            R_TRY(db.Add(storage_info.storage_type));
            R_TRY(db.Add(storage_info.filesystem_type));
            R_TRY(db.Add(storage_info.access_capability));
            R_TRY(db.Add(storage_info.max_capacity));
            R_TRY(db.Add(storage_info.free_space_in_bytes));
            R_TRY(db.Add(storage_info.free_space_in_images));
            R_TRY(db.AddString(storage_info.storage_description));
            R_TRY(db.AddString(storage_info.volume_label));

            R_SUCCEED();
        }));

        /* Write the success response. */
        log_write("Returning info for storage ID %u: total=%ld, free=%ld\n", storage_id, total_space, free_space);
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::GetObjectHandles(PtpDataParser &dp) {
        PtpDataBuilder db(m_buffers->usb_bulk_write_buffer, std::addressof(m_usb_server));

        /* Get the object ID the client requested enumeration for. */
        u32 storage_id, object_format_code, association_object_handle;
        R_TRY(dp.Read(std::addressof(storage_id)));
        R_TRY(dp.Read(std::addressof(object_format_code)));
        R_TRY(dp.Read(std::addressof(association_object_handle)));
        R_TRY(dp.Finalize());
        log_write("GetObjectHandles: storage_id=%u, format_code=%u, association_object_handle=%u\n", storage_id, object_format_code, association_object_handle);

        /* Handle top-level requests. */
        if (storage_id == PtpGetObjectHandles_AllStorage) {
            storage_id = StorageId_DefaultStorage;
        }

        /* Rewrite requests for enumerating storage directories. */
        if (association_object_handle == PtpGetObjectHandles_RootParent) {
            association_object_handle = storage_id;
        }

        /* Check if we know about the object. If we don't, it's an error. */
        auto * const obj = m_object_database.GetObjectById(association_object_handle);
        R_UNLESS(obj != nullptr, haze::ResultInvalidObjectId());
        log_write("Enumerating children of object %u (%s)\n", obj->GetObjectId(), obj->GetName());

        /* Try to read the object as a directory. */
        Dir dir;
        R_TRY(Fs(obj).OpenDirectory(obj->GetName(), std::addressof(dir)));

        /* Ensure we maintain a clean state on exit. */
        ON_SCOPE_EXIT { Fs(obj).CloseDirectory(std::addressof(dir)); };

        /* Create every handle before sending, so that a failure can still be reported. */
        std::vector<u32> handles;
        while (true) {
            /* Get the next batch. */
            s64 read_count = 0;
            R_TRY(Fs(obj).ReadDirectory(std::addressof(dir), std::addressof(read_count), DirectoryReadSize, m_buffers->file_system_entry_buffer));

            for (s64 i = 0; i < read_count; i++) {
                const auto &entry = m_buffers->file_system_entry_buffer[i];

                PtpObject *child;
                R_TRY(m_object_database.CreateOrFindObject(obj->GetName(), entry.name, obj->GetObjectId(), obj->GetStorageId(), std::addressof(child)));
                m_object_database.RegisterObject(child);
                if (entry.has_type) {
                    child->SetType(entry.type);
                }
                handles.push_back(child->GetObjectId());
            }

            /* If we read fewer than the batch size, we're done. */
            if (read_count < DirectoryReadSize) {
                break;
            }
        }

        /* Write the handles. */
        R_TRY(db.AddDataHeader(m_request_header, sizeof(u32) + (handles.size() * sizeof(u32))));
        R_TRY(db.AddArray(handles.data(), handles.size()));
        R_TRY(db.Commit());

        /* Write the success response. */
        log_write("Returning %zu object handles\n", handles.size());
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::GetObjectInfo(PtpDataParser &dp) {
        PtpDataBuilder db(m_buffers->usb_bulk_write_buffer, std::addressof(m_usb_server));

        /* Get the object ID the client requested info for. */
        u32 object_id;
        R_TRY(dp.Read(std::addressof(object_id)));
        R_TRY(dp.Finalize());
        log_write("GetObjectInfo: object_id=%u\n", object_id);

        /* Check if we know about the object. If we don't, it's an error. */
        auto * const obj = m_object_database.GetObjectById(object_id);
        R_UNLESS(obj != nullptr, haze::ResultInvalidObjectId());
        log_write("Returning info for object %u (%s)\n", object_id, obj->GetName());

        /* Build info about the object. */
        PtpObjectInfo object_info(DefaultObjectInfo);

        const auto it = std::find_if(m_fs_entries.cbegin(), m_fs_entries.cend(), [object_id](auto& e){
            return object_id == e.storage_id;
        });

        if (it != m_fs_entries.cend()) {
            /* The SD Card directory has some special properties. */
            object_info.object_format    = PtpObjectFormatCode_Association;
            object_info.association_type = PtpAssociationType_GenericFolder;
            object_info.filename         = it->impl.GetDisplayName();
            if (it->impl.IsReadOnly()) {
                object_info.protection_status = PtpProtectionStatus_ReadOnly;
            }
        } else {
            /* Get the file attributes. */
            FileAttr file_attr{};
            R_TRY(Fs(obj).GetEntryAttributes(obj->GetName(), std::addressof(file_attr)));

            object_info.filename               = std::strrchr(obj->GetName(), '/') + 1;
            object_info.object_compressed_size = file_attr.size;
            object_info.parent_object          = obj->GetParentId();

            if (file_attr.type == FileAttrType_DIR) {
                object_info.object_format    = PtpObjectFormatCode_Association;
                object_info.association_type = PtpAssociationType_GenericFolder;
            } else {
                object_info.object_format    = PtpObjectFormatCode_Undefined;
                object_info.association_type = PtpAssociationType_Undefined;
            }

            object_info.capture_date = BuildTimeStamp(m_buffers->capture_date_string_buffer, file_attr.ctime);
            object_info.modification_date = BuildTimeStamp(m_buffers->modification_date_string_buffer, file_attr.mtime);

            // note: mtp clients seem to ignore this and try and delete / write files anyway...
            if (Fs(obj).IsReadOnly()) {
                object_info.protection_status = PtpProtectionStatus_ReadOnly;
            }
        }

        /* Write the object info data. */
        R_TRY(db.WriteVariableLengthData(m_request_header, [&] () {
            R_TRY(db.Add(object_info.storage_id));
            R_TRY(db.Add(object_info.object_format));
            R_TRY(db.Add(object_info.protection_status));
            R_TRY(db.Add(object_info.object_compressed_size));
            R_TRY(db.Add(object_info.thumb_format));
            R_TRY(db.Add(object_info.thumb_compressed_size));
            R_TRY(db.Add(object_info.thumb_width));
            R_TRY(db.Add(object_info.thumb_height));
            R_TRY(db.Add(object_info.image_width));
            R_TRY(db.Add(object_info.image_height));
            R_TRY(db.Add(object_info.image_depth));
            R_TRY(db.Add(object_info.parent_object));
            R_TRY(db.Add(object_info.association_type));
            R_TRY(db.Add(object_info.association_desc));
            R_TRY(db.Add(object_info.sequence_number));
            const char *filename = object_info.filename;
            char16_t *filename_utf16 = UTF8toUTF16(filename);
            if (filename_utf16 == nullptr) {
                R_TRY(db.AddString(filename));
            } else {
                R_TRY(db.AddString(filename_utf16));
                delete[] filename_utf16;
            }
            R_TRY(db.AddString(object_info.capture_date));
            R_TRY(db.AddString(object_info.modification_date));
            R_TRY(db.AddString(object_info.keywords));

            R_SUCCEED();
        }));

        /* Write the success response. */
        log_write("Returned info for object %u (%s)\n", object_id, obj->GetName());
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::GetObject(PtpDataParser &dp) {
        PtpDataBuilder db(m_buffers->usb_bulk_write_buffer, std::addressof(m_usb_server));

        /* Get the object ID the client requested. */
        u32 object_id;
        R_TRY(dp.Read(std::addressof(object_id)));
        R_TRY(dp.Finalize());
        log_write("\n\n\nGetObject: object_id=%u\n", object_id);

        /* Check if we know about the object. If we don't, it's an error. */
        auto * const obj = m_object_database.GetObjectById(object_id);
        R_UNLESS(obj != nullptr, haze::ResultInvalidObjectId());
        log_write("Sending object %u (%s)\n", object_id, obj->GetName());

        /* Lock the object as a file. */
        File file;
        R_TRY(Fs(obj).OpenFile(obj->GetName(), FileOpenMode_READ, std::addressof(file)));
        log_write("Opened file %s\n", obj->GetName());

        /* Ensure we maintain a clean state on exit. */
        ON_SCOPE_EXIT { Fs(obj).CloseFile(std::addressof(file)); };

        /* Get the file's size. */
        s64 file_size = 0;
        R_TRY(Fs(obj).GetFileSize(std::addressof(file), std::addressof(file_size)));
        log_write("File size: %ld\n", file_size);

        /* Send the header and file size. */
        R_TRY(db.AddDataHeader(m_request_header, file_size));

        WriteCallbackFile(CallbackType_ReadBegin, obj->GetName());
        ON_SCOPE_EXIT { WriteCallbackFile(CallbackType_ReadEnd, obj->GetName()); };

        const Result transfer_rc = sphaira::thread::Transfer(file_size,
            [this, &file, &obj](void* data, s64 off, s64 size, u64* bytes_read) -> Result {
                /* Get the next batch. */
                R_TRY(Fs(obj).ReadFile(std::addressof(file), off, data, size, bytes_read));
                R_SUCCEED();
            },
            [this, &db](const void* data, s64 off, s64 size) -> Result {
                /* Write to output. */
                R_TRY(db.AddBuffer((const u8*)data, size));
                WriteCallbackProgress(CallbackType_ReadProgress, off, size);
                R_SUCCEED();
            }, sphaira::thread::BUFFER_SIZE_READ, sphaira::thread::Mode::SingleThreadedIfSmaller, sphaira::utils::DefaultThreadPriority, sphaira::utils::MtpIoThreadPriority
        );
        if (R_FAILED(transfer_rc)) {
            /* End the data phase before the error response. */
            if (!IsTransportFailure(transfer_rc)) {
                R_TRY(db.Commit());
            }
            R_RETURN(transfer_rc);
        }

        /* Flush the data response. */
        R_TRY(db.Commit());

        /* Write the success response. */
        log_write("Sent object %u (%s)\n\n\n", object_id, obj->GetName());
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::SendObjectInfo(PtpDataParser &rdp) {
        m_send_object_id = 0;
        m_send_prop_list.reset();

        /* Get the storage ID and parent object and flush the request packet. */
        u32 storage_id, parent_object;
        R_TRY(rdp.Read(std::addressof(storage_id)));
        R_TRY(rdp.Read(std::addressof(parent_object)));
        R_TRY(rdp.Finalize());
        log_write("SendObjectInfo: storage_id=%u, parent_object=%u\n", storage_id, parent_object);

        PtpDataParser dp(m_buffers->usb_bulk_read_buffer, std::addressof(m_usb_server));
        PtpObjectInfo info(DefaultObjectInfo);

        /* Ensure we have a data header. */
        PtpUsbBulkContainer data_header;
        R_TRY(dp.Read(std::addressof(data_header)));
        R_UNLESS(data_header.type == PtpUsbBulkContainerType_Data,  haze::ResultUnknownRequestType());
        R_UNLESS(data_header.code == m_request_header.code,         haze::ResultOperationNotSupported());
        R_UNLESS(data_header.trans_id == m_request_header.trans_id, haze::ResultOperationNotSupported());

        /* Read in the object info. */
        R_TRY(dp.Read(std::addressof(info.storage_id)));
        R_TRY(dp.Read(std::addressof(info.object_format)));
        R_TRY(dp.Read(std::addressof(info.protection_status)));
        R_TRY(dp.Read(std::addressof(info.object_compressed_size)));
        R_TRY(dp.Read(std::addressof(info.thumb_format)));
        R_TRY(dp.Read(std::addressof(info.thumb_compressed_size)));
        R_TRY(dp.Read(std::addressof(info.thumb_width)));
        R_TRY(dp.Read(std::addressof(info.thumb_height)));
        R_TRY(dp.Read(std::addressof(info.image_width)));
        R_TRY(dp.Read(std::addressof(info.image_height)));
        R_TRY(dp.Read(std::addressof(info.image_depth)));
        R_TRY(dp.Read(std::addressof(info.parent_object)));
        R_TRY(dp.Read(std::addressof(info.association_type)));
        R_TRY(dp.Read(std::addressof(info.association_desc)));
        R_TRY(dp.Read(std::addressof(info.sequence_number)));
        R_TRY(dp.ReadString(m_buffers->filename_string_buffer));
        R_TRY(dp.ReadString(m_buffers->capture_date_string_buffer));
        R_TRY(dp.ReadString(m_buffers->modification_date_string_buffer));
        R_TRY(dp.ReadString(m_buffers->keywords_string_buffer));
        R_TRY(dp.Finalize());

        R_RETURN(this->PrepareSendObject(storage_id, parent_object, info.object_format, info.object_compressed_size));
    }

    Result PtpResponder::PrepareSendObject(u32 storage_id, u32 parent_object, u32 format_code, u64 size) {
        /* Only a single child name may be created or reused. */
        const std::string_view name{m_buffers->filename_string_buffer};
        R_UNLESS(!name.empty() && name != "." && name != ".." && name.find_first_of("/\\") == std::string_view::npos, haze::ResultInvalidPropertyValue());

        /* Hosts may specify the root as zero or 0xffffffff. */
        if (parent_object == 0 || parent_object == PtpGetObjectHandles_RootParent) {
            parent_object = storage_id;
        }
        auto * const parent = m_object_database.GetObjectById(parent_object);
        R_UNLESS(parent != nullptr, haze::ResultInvalidObjectId());

        PtpObject *obj;
        R_TRY(m_object_database.CreateOrFindObject(parent->GetName(), name.data(), parent_object, parent->GetStorageId(), std::addressof(obj)));

        /* A failed create must not invalidate a handle from an earlier listing. */
        const bool was_registered = obj->GetIsRegistered();
        ON_RESULT_FAILURE {
            if (!was_registered) {
                m_object_database.DeleteObject(obj);
            }
        };

        const bool folder = format_code == PtpObjectFormatCode_Association;
        if (folder) {
            const Result rc = Fs(obj).CreateDirectory(obj->GetName());
            if (ams::fs::ResultPathAlreadyExists::Includes(rc)) {
                /* Merge only real directories. A cached type may be stale. */
                FileAttrType type;
                R_TRY(Fs(obj).GetEntryType(obj->GetName(), std::addressof(type)));
                R_UNLESS(type == FileAttrType_DIR, rc);
            } else {
                R_TRY(rc);
                WriteCallbackFile(CallbackType_CreateFolder, obj->GetName());
            }
            obj->SetType(FileAttrType_DIR);
        } else {
            R_TRY(Fs(obj).CreateFile(obj->GetName(), size));
            obj->SetType(FileAttrType_FILE);
            WriteCallbackFile(CallbackType_CreateFile, obj->GetName());
        }

        m_object_database.RegisterObject(obj);
        const PtpNewObjectInfo info{
            .storage_id = parent->GetStorageId(),
            .parent_object_id = parent_object == parent->GetStorageId() ? 0 : parent_object,
            .object_id = obj->GetObjectId(),
        };
        R_TRY(this->WriteResponse(PtpResponseCode_Ok, info));

        if (!folder) {
            m_send_object_id = obj->GetObjectId();
            if (m_request_header.code == PtpOperationCode_MtpSendObjectPropList) {
                m_send_prop_list = ObjectPropList{size};
            }
        }
        R_SUCCEED();
    }

    Result PtpResponder::SendObject(PtpDataParser &rdp) {
        /* Reset SendObject object ID on exit. */
        ON_SCOPE_EXIT { m_send_object_id = 0; };

        R_TRY(rdp.Finalize());

        PtpDataParser dp(m_buffers->usb_bulk_read_buffer, std::addressof(m_usb_server));

        /* Ensure we have a data header. */
        PtpUsbBulkContainer data_header;
        R_TRY(dp.Read(std::addressof(data_header)));
        R_UNLESS(data_header.type == PtpUsbBulkContainerType_Data,  haze::ResultUnknownRequestType());
        R_UNLESS(data_header.code == m_request_header.code,         haze::ResultOperationNotSupported());
        R_UNLESS(data_header.trans_id == m_request_header.trans_id, haze::ResultOperationNotSupported());

        /* Drain the data phase, unless the transfer itself failed. */
        bool finalized = false;
        auto drain_recoverable = [&](Result err) -> Result {
            if (!finalized && !IsTransportFailure(err)) {
                finalized = true;
                R_TRY(dp.Finalize());
            }
            R_RETURN(err);
        };

        /* Check if we know about the object. If we don't, it's an error. */
        auto * const obj = m_object_database.GetObjectById(m_send_object_id);
        if (obj == nullptr) {
            R_RETURN(drain_recoverable(haze::ResultInvalidObjectId()));
        }
        log_write("\n\n\nReceiving object %u (%s)\n", m_send_object_id, obj->GetName());

        /* Lock the object as a file. */
        File file;
        if (const Result rc = Fs(obj).OpenFile(obj->GetName(), FileOpenMode_WRITE, std::addressof(file)); R_FAILED(rc)) {
            R_RETURN(drain_recoverable(rc));
        }
        log_write("Opened file %s\n", obj->GetName());

        bool file_open = true;
        auto close_file = [&]() {
            if (file_open) {
                file_open = false;
                Fs(obj).CloseFile(std::addressof(file));
            }
        };

        /* Ensure we maintain a clean state on exit. */
        ON_SCOPE_EXIT { close_file(); };

        /* Dummy file size for the threaded transfer when length is unknown (>4GB). */
        s64 file_size = std::numeric_limits<s64>::max();
        u64 expected_file_size = 0;
        u64 offset = 0;

        if (m_send_prop_list) {
            file_size = static_cast<s64>(std::min<u64>(m_send_prop_list->size, std::numeric_limits<s64>::max()));
            expected_file_size = m_send_prop_list->size;
            log_write("File size from property list: %llu\n", static_cast<unsigned long long>(expected_file_size));
        } else {
            if (data_header.length >= sizeof(PtpUsbBulkContainer) && data_header.length != 0xFFFFFFFFu) {
                /* Got the real file size. */
                file_size = static_cast<s64>(data_header.length - sizeof(PtpUsbBulkContainer));
                expected_file_size = static_cast<u64>(file_size);
                log_write("File size from data header: %llu\n", static_cast<unsigned long long>(expected_file_size));
            } else {
                log_write("File size unknown, streaming until EOT\n");
            }
        }

        /* Truncate the file to the received size. */
        ON_SCOPE_EXIT{
            if (file_open && offset < expected_file_size) {
                R_DISCARD(Fs(obj).SetFileSize(std::addressof(file), offset));
            }
        };

        WriteCallbackFile(CallbackType_WriteBegin, obj->GetName());
        ON_SCOPE_EXIT { WriteCallbackFile(CallbackType_WriteEnd, obj->GetName()); };

        bool is_done = false;

        const Result transfer_rc = sphaira::thread::Transfer(file_size,
            [this, &dp, &is_done](void* data, s64 off, s64 size, u64* bytes_read) -> Result {
                if (is_done) {
                    *bytes_read = 0;
                    R_SUCCEED();
                }

                /* Read as many bytes as we can. */
                u32 bytes_received;
                log_write("Reading up to %ld bytes at offset %ld\n", size, off);
                const Result read_res = dp.ReadBuffer((u8*)data, size, std::addressof(bytes_received));
                log_write("Received %u bytes\n", bytes_received);
                *bytes_read = bytes_received;

                /* If we received fewer bytes than the batch size, we're done. */
                if (haze::ResultEndOfTransmission::Includes(read_res)) {
                    is_done = true;
                    R_SUCCEED();
                }

                R_RETURN(read_res);
            },
            [this, &file, &obj, &offset, expected_file_size](const void* data, s64 off, s64 size) -> Result {
                /* Write to the file. */
                // during the first write, set the file size (if possible).
                // the reason we do this here is so that we do not block for too long
                // as windows will freeze if we take 3s+ between usb transfers.
                if (!off && expected_file_size) {
                    log_write("Setting file size to %ld\n", expected_file_size);
                    R_TRY(Fs(obj).SetFileSize(std::addressof(file), expected_file_size));
                }

                log_write("Writing %ld bytes at offset %ld\n", size, off);
                R_TRY(Fs(obj).WriteFile(std::addressof(file), off, data, size));
                log_write("Wrote %ld bytes at offset %ld\n", size, off);
                WriteCallbackProgress(CallbackType_WriteProgress, off, size);
                offset += size;
                R_SUCCEED();
            }, sphaira::thread::BUFFER_SIZE_WRITE, sphaira::thread::Mode::MultiThreaded, sphaira::utils::MtpIoThreadPriority, sphaira::utils::DefaultThreadPriority
        );
        if (R_FAILED(transfer_rc)) {
            /* Remove the partial file. */
            close_file();
            R_DISCARD(Fs(obj).DeleteFile(obj->GetName()));
            m_object_database.UnregisterObject(obj);
            R_RETURN(drain_recoverable(transfer_rc));
        }

        /* Write the success response. */
        // note: it can timeout here if the final write takes too long.
        log_write("Received object %u (%s), total size %ld\n\n\n", m_send_object_id, obj->GetName(), offset);

        /* Read the trailing zero-length packet if the data ended on a packet boundary. */
        R_TRY(dp.Finalize());
        finalized = true;

        /* Flush buffered writes before sending the response. */
        R_TRY(Fs(obj).FlushFile(std::addressof(file)));

        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

    Result PtpResponder::DeleteObject(PtpDataParser &dp) {
        /* Get the object ID and flush the request packet. */
        u32 object_id;
        R_TRY(dp.Read(std::addressof(object_id)));
        R_TRY(dp.Finalize());
        log_write("DeleteObject: object_id=%u\n", object_id);

        /* Disallow deleting the storage root. */
        const auto it = std::find_if(m_fs_entries.cbegin(), m_fs_entries.cend(), [object_id](auto& e){
            return object_id == e.storage_id;
        });
        R_UNLESS(it == m_fs_entries.cend(), haze::ResultInvalidObjectId());

        /* Check if we know about the object. If we don't, it's an error. */
        auto * const obj = m_object_database.GetObjectById(object_id);
        R_UNLESS(obj != nullptr, haze::ResultInvalidObjectId());
        log_write("Deleting object %u (%s)\n", object_id, obj->GetName());

        /* Figure out what type of object this is. */
        FileAttrType entry_type;
        R_TRY(Fs(obj).GetEntryType(obj->GetName(), std::addressof(entry_type)));

        /* Remove the object from the filesystem. */
        if (entry_type == FileAttrType_DIR) {
            WriteCallbackFile(CallbackType_DeleteFolder, obj->GetName());
            R_TRY(Fs(obj).DeleteDirectoryRecursively(obj->GetName()));
        } else {
            WriteCallbackFile(CallbackType_DeleteFile, obj->GetName());
            R_TRY(Fs(obj).DeleteFile(obj->GetName()));
        }

        /* Remove the object and its children from the database. */
        if (entry_type == FileAttrType_DIR) {
            m_object_database.UnregisterChildren(obj->GetName());
        }
        m_object_database.DeleteObject(obj);

        /* Write the success response. */
        log_write("Deleted object %u (%s)\n", object_id, obj->GetName());
        R_RETURN(this->WriteResponse(PtpResponseCode_Ok));
    }

}
