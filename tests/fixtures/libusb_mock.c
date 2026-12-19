#include <assert.h>
#include <libusb.h>
#include <stdlib.h>
#include <string.h>

struct libusb_context
{
    int active;
};

struct libusb_device
{
    libusb_context* context;
};

struct libusb_device_handle
{
    libusb_context* context;
    int claimed;
};
static struct libusb_device device;
static int open_handles;

int libusb_init(libusb_context** ctx)
{
    *ctx = calloc(1, sizeof(**ctx));
    (*ctx)->active = 1;
    return 0;
}

void libusb_exit(libusb_context* ctx)
{
    assert(open_handles == 0);
    free(ctx);
}

const char* libusb_error_name(int error)
{
    return error == LIBUSB_ERROR_TIMEOUT ? "TIMEOUT" : "ERROR";
}

ssize_t libusb_get_device_list(libusb_context* ctx, libusb_device*** list)
{
    device.context = ctx;
    *list = calloc(2, sizeof(**list));
    (*list)[0] = &device;
    return 1;
}

void libusb_free_device_list(libusb_device** list, int unref)
{
    (void)unref;
    free(list);
}

int libusb_get_device_descriptor(
    libusb_device* dev,
    struct libusb_device_descriptor* desc)
{
    assert(dev->context->active);
    memset(desc, 0, sizeof(*desc));
    desc->idVendor = 0x0bda;
    desc->idProduct = 0x2838;
    desc->iSerialNumber = 3;
    return 0;
}

uint8_t libusb_get_bus_number(libusb_device* dev)
{
    (void)dev;
    return 1;
}

uint8_t libusb_get_device_address(libusb_device* dev)
{
    (void)dev;
    return 2;
}

int libusb_get_device_speed(libusb_device* dev)
{
    (void)dev;
    return LIBUSB_SPEED_HIGH;
}

int libusb_open(libusb_device* dev, libusb_device_handle** handle)
{
    *handle = calloc(1, sizeof(**handle));
    (*handle)->context = dev->context;
    ++open_handles;
    return 0;
}

void libusb_close(libusb_device_handle* handle)
{
    assert(handle->context->active);
    assert(handle->claimed == 0);
    --open_handles;
    free(handle);
}

int libusb_get_string_descriptor_ascii(
    libusb_device_handle* handle,
    uint8_t idx,
    unsigned char* data,
    int length)
{
    (void)handle;
    assert(idx == 3 && length >= 8);
    memcpy(data, "00000433", 8);
    return 8;
}

int libusb_get_configuration(libusb_device_handle* handle, int* config)
{
    (void)handle;
    *config = 1;
    return 0;
}

int libusb_set_configuration(libusb_device_handle* handle, int config)
{
    (void)handle;
    (void)config;
    return 0;
}

int libusb_claim_interface(libusb_device_handle* handle, int number)
{
    assert(number == 0);
    handle->claimed = 1;
    return 0;
}

int libusb_release_interface(libusb_device_handle* handle, int number)
{
    assert(number == 0);
    handle->claimed = 0;
    return 0;
}

int libusb_set_interface_alt_setting(
    libusb_device_handle* handle,
    int number,
    int alternate)
{
    (void)handle;
    (void)number;
    (void)alternate;
    return 0;
}

int libusb_set_auto_detach_kernel_driver(
    libusb_device_handle* handle,
    int enabled)
{
    (void)handle;
    (void)enabled;
    return 0;
}

int libusb_clear_halt(libusb_device_handle* handle, unsigned char ep)
{
    (void)handle;
    (void)ep;
    return 0;
}

int libusb_control_transfer(
    libusb_device_handle* handle,
    uint8_t type,
    uint8_t request,
    uint16_t value,
    uint16_t index,
    unsigned char* data,
    uint16_t length,
    unsigned int timeout)
{
    (void)request;
    (void)value;
    (void)index;
    (void)timeout;
    assert(handle->context->active && handle->claimed);
    if(type & 0x80)
    {
        assert(length >= 2);
        data[0] = 0x10;
        data[1] = 0x20;
        return 2;
    }
    assert(length == 2 && data[0] == 0x10 && data[1] == 0x20);
    return 2;
}

int libusb_bulk_transfer(
    libusb_device_handle* handle,
    unsigned char endpoint,
    unsigned char* data,
    int length,
    int* transferred,
    unsigned int timeout)
{
    assert(handle->context->active && handle->claimed && timeout == 20);
    if(endpoint & 0x80)
    {
        assert(length >= 3);
        data[0] = 0;
        data[1] = 255;
        data[2] = 42;
        *transferred = 3;
        return LIBUSB_ERROR_TIMEOUT;
    }
    assert(length == 3 && data[0] == 0 && data[1] == 255 && data[2] == 42);
    *transferred = 3;
    return 0;
}

int libusb_interrupt_transfer(
    libusb_device_handle* handle,
    unsigned char ep,
    unsigned char* data,
    int length,
    int* transferred,
    unsigned int timeout)
{
    return libusb_bulk_transfer(handle, ep, data, length, transferred, timeout);
}
