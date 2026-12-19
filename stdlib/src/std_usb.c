#include "std_bytes_internal.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define USB_CALL WINAPI
#define USB_THREAD_LOCAL __declspec(thread)
typedef HMODULE usb_library_t;
#else
#include <dlfcn.h>
#define USB_CALL
#define USB_THREAD_LOCAL _Thread_local
typedef void* usb_library_t;
#endif

// The libusb 1.0 public ABI is loaded on demand, so the compiler and programs
// without USB access can be built without libusb development headers.
typedef struct libusb_context libusb_context;
typedef struct libusb_device libusb_device;
typedef struct libusb_device_handle libusb_device_handle;

typedef struct usb_descriptor
{
    uint8_t length;
    uint8_t descriptor_type;
    uint16_t usb_version;
    uint8_t device_class;
    uint8_t device_subclass;
    uint8_t device_protocol;
    uint8_t max_packet_size;
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t device_version;
    uint8_t manufacturer;
    uint8_t product;
    uint8_t serial;
    uint8_t configurations;
} usb_descriptor_t;

_Static_assert(sizeof(usb_descriptor_t) == 18, "libusb descriptor ABI");

typedef struct usb_api
{
    usb_library_t library;
    int (USB_CALL *init)(libusb_context**);
    void (USB_CALL *exit)(libusb_context*);
    const char* (USB_CALL *error_name)(int);
    intptr_t (USB_CALL *get_device_list)(libusb_context*, libusb_device***);
    void (USB_CALL *free_device_list)(libusb_device**, int);
    int (USB_CALL *get_device_descriptor)(libusb_device*, usb_descriptor_t*);
    uint8_t (USB_CALL *get_bus_number)(libusb_device*);
    uint8_t (USB_CALL *get_device_address)(libusb_device*);
    int (USB_CALL *get_device_speed)(libusb_device*);
    int (USB_CALL *open)(libusb_device*, libusb_device_handle**);
    void (USB_CALL *close)(libusb_device_handle*);
    int (USB_CALL *get_string_descriptor_ascii)(libusb_device_handle*, uint8_t,
                                                unsigned char*, int);
    int (USB_CALL *get_configuration)(libusb_device_handle*, int*);
    int (USB_CALL *set_configuration)(libusb_device_handle*, int);
    int (USB_CALL *claim_interface)(libusb_device_handle*, int);
    int (USB_CALL *release_interface)(libusb_device_handle*, int);
    int (USB_CALL *set_interface_alt_setting)(libusb_device_handle*, int, int);
    int (USB_CALL *set_auto_detach_kernel_driver)(libusb_device_handle*, int);
    int (USB_CALL *clear_halt)(libusb_device_handle*, unsigned char);
    int (USB_CALL *control_transfer)(libusb_device_handle*, uint8_t, uint8_t,
                                    uint16_t, uint16_t, unsigned char*, uint16_t,
                                    unsigned int);
    int (USB_CALL *bulk_transfer)(libusb_device_handle*, unsigned char,
                                 unsigned char*, int, int*, unsigned int);
    int (USB_CALL *interrupt_transfer)(libusb_device_handle*, unsigned char,
                                      unsigned char*, int, int*, unsigned int);
} usb_api_t;

typedef struct usb_context
{
    usb_api_t api;
    libusb_context* context;
    atomic_int references;
} usb_context_t;

typedef struct usb_devices
{
    usb_context_t* context;
    libusb_device** devices;
    intptr_t count;
} usb_devices_t;

typedef struct usb_device
{
    usb_context_t* context;
    libusb_device_handle* handle;
    usb_descriptor_t descriptor;
    unsigned char claimed[256];
} usb_device_t;

static USB_THREAD_LOCAL char usb_error[512];
static USB_THREAD_LOCAL char usb_text[256];
static USB_THREAD_LOCAL int32_t usb_status;

enum { USB_ERROR_TIMEOUT = -7 };

static void set_error(const char* message)
{
    usb_status = -1;
    snprintf(usb_error, sizeof(usb_error), "%s", message);
}

static void set_status(usb_api_t* api, const char* operation, int status)
{
    usb_status = status;
    if(status < 0)
        snprintf(usb_error, sizeof(usb_error), "%s: %s (%d)",
                 operation, api->error_name(status), status);
    else
        usb_error[0] = '\0';
}

const char* __mlang_std_usb_backend_name(void)
{
    return "libusb";
}

const char* __mlang_std_usb_last_error(void)
{
    return usb_error;
}

int32_t __mlang_std_usb_last_status(void)
{
    return usb_status;
}

static usb_library_t library_open(void)
{
#ifdef _WIN32
    return LoadLibraryExA("libusb-1.0.dll", NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#else
#ifdef __APPLE__
    const char* names[] = { "libusb-1.0.0.dylib", "libusb-1.0.dylib",
        "/opt/homebrew/opt/libusb/lib/libusb-1.0.0.dylib",
        "/usr/local/opt/libusb/lib/libusb-1.0.0.dylib" };
#else
    const char* names[] = { "libusb-1.0.so.0", "libusb-1.0.so" };
#endif
    for(size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
    {
        usb_library_t library = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if(library)
            return library;
    }
    return NULL;
#endif
}

static void library_close(usb_library_t library)
{
#ifdef _WIN32
    FreeLibrary(library);
#else
    dlclose(library);
#endif
}

static void* library_symbol(usb_library_t library, const char* name)
{
#ifdef _WIN32
    return (void*)GetProcAddress(library, name);
#else
    return dlsym(library, name);
#endif
}

static int load_api(usb_api_t* api)
{
    api->library = library_open();
    if(!api->library)
    {
        set_error("libusb 1.0 runtime library is unavailable");
        return 0;
    }

    // Copy the platform's dynamic symbol into its typed function pointer.
    // The supported libusb platforms use the same representation for both.
#define LOAD_USB(field)                                                        \
    do                                                                        \
    {                                                                         \
        void* symbol = library_symbol(api->library, "libusb_" #field);          \
        if(!symbol)                                                           \
        {                                                                     \
            set_error("libusb is missing libusb_" #field);                     \
            library_close(api->library);                                      \
            return 0;                                                         \
        }                                                                     \
        _Static_assert(sizeof(api->field) == sizeof(symbol), "libusb ABI");     \
        memcpy(&api->field, &symbol, sizeof(symbol));                           \
    } while(0)
    LOAD_USB(init);
    LOAD_USB(exit);
    LOAD_USB(error_name);
    LOAD_USB(get_device_list);
    LOAD_USB(free_device_list);
    LOAD_USB(get_device_descriptor);
    LOAD_USB(get_bus_number);
    LOAD_USB(get_device_address);
    LOAD_USB(get_device_speed);
    LOAD_USB(open);
    LOAD_USB(close);
    LOAD_USB(get_string_descriptor_ascii);
    LOAD_USB(get_configuration);
    LOAD_USB(set_configuration);
    LOAD_USB(claim_interface);
    LOAD_USB(release_interface);
    LOAD_USB(set_interface_alt_setting);
    LOAD_USB(set_auto_detach_kernel_driver);
    LOAD_USB(clear_halt);
    LOAD_USB(control_transfer);
    LOAD_USB(bulk_transfer);
    LOAD_USB(interrupt_transfer);
#undef LOAD_USB
    return 1;
}

static usb_context_t* context_open(void)
{
    usb_context_t* context = calloc(1, sizeof(*context));
    if(!context)
    {
        set_error("USB context allocation failed");
        return NULL;
    }
    if(!load_api(&context->api))
    {
        free(context);
        return NULL;
    }
    int status = context->api.init(&context->context);
    set_status(&context->api, "USB initialization failed", status);
    if(status < 0)
    {
        library_close(context->api.library);
        free(context);
        return NULL;
    }
    atomic_init(&context->references, 1);
    return context;
}

static void context_release(usb_context_t* context)
{
    if(atomic_fetch_sub(&context->references, 1) == 1)
    {
        context->api.exit(context->context);
        library_close(context->api.library);
        free(context);
    }
}

int64_t __mlang_std_usb_scan(void)
{
    usb_context_t* context = context_open();
    if(!context)
        return 0;
    usb_devices_t* snapshot = calloc(1, sizeof(*snapshot));
    if(!snapshot)
    {
        set_error("USB device list allocation failed");
        context_release(context);
        return 0;
    }
    snapshot->context = context;
    snapshot->count = context->api.get_device_list(context->context, &snapshot->devices);
    if(snapshot->count < 0)
    {
        set_status(&context->api, "USB device enumeration failed", (int)snapshot->count);
        context_release(context);
        free(snapshot);
        return 0;
    }
    return (int64_t)(intptr_t)snapshot;
}

int64_t __mlang_std_usb_device_count(int64_t handle)
{
    usb_devices_t* snapshot = (usb_devices_t*)(intptr_t)handle;
    if(!snapshot)
    {
        set_error("Invalid USB device list");
        return -1;
    }
    return snapshot->count;
}

static libusb_device* snapshot_device(usb_devices_t* snapshot, int64_t index)
{
    if(!snapshot || index < 0 || index >= snapshot->count)
    {
        set_error("USB device index out of range");
        return NULL;
    }
    return snapshot->devices[index];
}

int32_t __mlang_std_usb_device_field(int64_t handle, int64_t index, int32_t field)
{
    usb_devices_t* snapshot = (usb_devices_t*)(intptr_t)handle;
    libusb_device* device = snapshot_device(snapshot, index);
    if(!device)
        return -1;
    usb_api_t* api = &snapshot->context->api;
    usb_descriptor_t descriptor;
    int status = api->get_device_descriptor(device, &descriptor);
    set_status(api, "USB device descriptor failed", status);
    if(status < 0)
        return -1;
    switch(field)
    {
        case 0: return descriptor.vendor_id;
        case 1: return descriptor.product_id;
        case 2: return api->get_bus_number(device);
        case 3: return api->get_device_address(device);
        case 4: return descriptor.device_class;
        case 5: return api->get_device_speed(device);
        default: set_error("Invalid USB descriptor field"); return -1;
    }
}

int32_t __mlang_std_usb_list_close(int64_t handle)
{
    usb_devices_t* snapshot = (usb_devices_t*)(intptr_t)handle;
    if(!snapshot)
    {
        set_error("Invalid USB device list");
        return -1;
    }
    snapshot->context->api.free_device_list(snapshot->devices, 1);
    context_release(snapshot->context);
    free(snapshot);
    return 0;
}

int64_t __mlang_std_usb_open(int64_t handle, int64_t index)
{
    usb_devices_t* snapshot = (usb_devices_t*)(intptr_t)handle;
    libusb_device* selected = snapshot_device(snapshot, index);
    if(!selected)
        return 0;
    usb_device_t* device = calloc(1, sizeof(*device));
    if(!device)
    {
        set_error("USB connection allocation failed");
        return 0;
    }
    device->context = snapshot->context;
    usb_api_t* api = &device->context->api;
    int status = api->get_device_descriptor(selected, &device->descriptor);
    if(status < 0)
    {
        set_status(api, "USB device descriptor failed", status);
        free(device);
        return 0;
    }
    status = api->open(selected, &device->handle);
    set_status(api, "USB device open failed", status);
    if(status < 0)
    {
        free(device);
        return 0;
    }
    atomic_fetch_add(&device->context->references, 1);
    return (int64_t)(intptr_t)device;
}

static usb_device_t* checked_device(int64_t handle)
{
    usb_device_t* device = (usb_device_t*)(intptr_t)handle;
    if(!device)
        set_error("Invalid USB connection");
    return device;
}

int32_t __mlang_std_usb_close(int64_t handle)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    usb_api_t* api = &device->context->api;
    int first_error = 0;
    for(int interface_number = 0; interface_number < 256; ++interface_number)
    {
        if(device->claimed[interface_number])
        {
            int status = api->release_interface(device->handle, interface_number);
            if(status < 0 && first_error == 0)
                first_error = status;
        }
    }
    api->close(device->handle);
    set_status(api, "USB interface release during close failed", first_error);
    context_release(device->context);
    free(device);
    return first_error;
}

const char* __mlang_std_usb_string(int64_t handle, int32_t field)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return NULL;
    uint8_t index;
    switch(field)
    {
        case 0: index = device->descriptor.manufacturer; break;
        case 1: index = device->descriptor.product; break;
        case 2: index = device->descriptor.serial; break;
        default: set_error("Invalid USB string field"); return NULL;
    }
    usb_api_t* api = &device->context->api;
    usb_text[0] = '\0';
    if(index == 0)
    {
        set_status(api, "", 0);
        return usb_text;
    }
    int status = api->get_string_descriptor_ascii(device->handle, index,
        (unsigned char*)usb_text, (int)sizeof(usb_text) - 1);
    set_status(api, "USB string descriptor failed", status);
    if(status < 0)
        return NULL;
    usb_text[status] = '\0';
    return usb_text;
}

int32_t __mlang_std_usb_configuration(int64_t handle)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    int config = 0;
    usb_api_t* api = &device->context->api;
    int status = api->get_configuration(device->handle, &config);
    set_status(api, "USB get configuration failed", status);
    return status < 0 ? -1 : config;
}

int32_t __mlang_std_usb_set_configuration(int64_t handle, int32_t config)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    if(config < -1 || config > 255)
    {
        set_error("USB configuration must be -1..255");
        return -1;
    }
    usb_api_t* api = &device->context->api;
    int status = api->set_configuration(device->handle, config);
    set_status(api, "USB set configuration failed", status);
    return status;
}

int32_t __mlang_std_usb_interface(int64_t handle, int32_t interface_number,
                                 int32_t action, int32_t alternate)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    if(interface_number < 0 || interface_number > 255 || alternate < 0 || alternate > 255)
    {
        set_error("USB interface and alternate setting must be 0..255");
        return -1;
    }
    usb_api_t* api = &device->context->api;
    int status;
    switch(action)
    {
        case 0: status = api->claim_interface(device->handle, interface_number); break;
        case 1: status = api->release_interface(device->handle, interface_number); break;
        case 2: status = api->set_interface_alt_setting(device->handle,
                        interface_number, alternate); break;
        default: set_error("Invalid USB interface action"); return -1;
    }
    if(status == 0 && action != 2)
        device->claimed[interface_number] = action == 0;
    set_status(api, "USB interface operation failed", status);
    return status;
}

int32_t __mlang_std_usb_auto_detach(int64_t handle, int32_t enabled)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    usb_api_t* api = &device->context->api;
    int status = api->set_auto_detach_kernel_driver(device->handle, enabled != 0);
    set_status(api, "USB auto-detach configuration failed", status);
    return status;
}

static int valid_endpoint(int32_t endpoint)
{
    return endpoint > 0 && endpoint <= 255 && (endpoint & 0x70) == 0 &&
           (endpoint & 0x0f) != 0;
}

int32_t __mlang_std_usb_clear_halt(int64_t handle, int32_t endpoint)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    if(!valid_endpoint(endpoint))
    {
        set_error("Invalid USB endpoint");
        return -1;
    }
    usb_api_t* api = &device->context->api;
    int status = api->clear_halt(device->handle, (unsigned char)endpoint);
    set_status(api, "USB clear halt failed", status);
    return status;
}

static unsigned char* transfer_buffer(int64_t buffer, int64_t length,
                                     int input, int64_t limit, int64_t timeout)
{
    if(length < 0 || length > limit || timeout < 0 || (uint64_t)timeout > UINT_MAX ||
       __mlang_std_bytes_len(buffer) < 0)
    {
        set_error("Invalid USB transfer length, buffer or timeout");
        return NULL;
    }
    if(input && __mlang_std_bytes_reserve(buffer, length) != 0)
    {
        set_error("USB receive buffer allocation failed");
        return NULL;
    }
    if(!input && length > __mlang_std_bytes_len(buffer))
    {
        set_error("USB transfer exceeds the write buffer");
        return NULL;
    }
    return __mlang_std_bytes_data(buffer);
}

int64_t __mlang_std_usb_transfer(int64_t handle, int32_t endpoint, int64_t buffer,
                               int64_t length, int64_t timeout, int32_t input,
                               int32_t interrupt)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    if(!valid_endpoint(endpoint) || ((endpoint & 0x80) != 0) != (input != 0))
    {
        set_error("USB endpoint direction is invalid");
        return -1;
    }
    unsigned char* data = transfer_buffer(buffer, length, input, INT_MAX, timeout);
    if(!data)
        return -1;
    usb_api_t* api = &device->context->api;
    int transferred = 0;
    int status = interrupt
        ? api->interrupt_transfer(device->handle, (unsigned char)endpoint, data,
                                  (int)length, &transferred, (unsigned int)timeout)
        : api->bulk_transfer(device->handle, (unsigned char)endpoint, data,
                             (int)length, &transferred, (unsigned int)timeout);
    set_status(api, "USB endpoint transfer failed", status);
    // libusb reports partial transfers even when the timeout expires.
    if(status < 0 && status != USB_ERROR_TIMEOUT)
    {
        if(input)
            __mlang_std_bytes_set_len(buffer, 0);
        return -1;
    }
    if(input)
        __mlang_std_bytes_set_len(buffer, transferred);
    return transferred;
}

int64_t __mlang_std_usb_control(int64_t handle, int32_t request_type, int32_t request,
                              int32_t value, int32_t index, int64_t buffer,
                              int64_t length, int64_t timeout, int32_t input)
{
    usb_device_t* device = checked_device(handle);
    if(!device)
        return -1;
    if(request_type < 0 || request_type > 255 || request < 0 || request > 255 ||
       value < 0 || value > 65535 || index < 0 || index > 65535 ||
       ((request_type & 0x80) != 0) != (input != 0))
    {
        set_error("Invalid USB control request or direction");
        return -1;
    }
    unsigned char* data = transfer_buffer(buffer, length, input, UINT16_MAX, timeout);
    if(!data)
        return -1;
    usb_api_t* api = &device->context->api;
    int status = api->control_transfer(device->handle, (uint8_t)request_type,
        (uint8_t)request, (uint16_t)value, (uint16_t)index, data,
        (uint16_t)length, (unsigned int)timeout);
    set_status(api, "USB control transfer failed", status);
    if(input)
        __mlang_std_bytes_set_len(buffer, status < 0 ? 0 : status);
    return status < 0 ? -1 : status;
}
