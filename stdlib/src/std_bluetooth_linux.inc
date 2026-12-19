// Linux BLE central backend: BlueZ's public D-Bus API, accessed through the
// separately installed GIO runtime. Use its stable public C ABI so MLang can
// build and run without GIO development headers or a running Bluetooth daemon.
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

typedef struct _GVariant BluezVariant;
typedef struct _GVariantType BluezVariantType;
typedef struct _GDBusConnection BluezBus;
typedef struct _GMainContext BluezMainContext;
typedef struct _GCancellable BluezCancellable;

typedef struct bluez_error
{
    unsigned int domain;
    int code;
    char* message;
} bluez_error_t;

typedef void (*bluez_signal_fn)(
    BluezBus*,
    const char*,
    const char*,
    const char*,
    const char*,
    BluezVariant*,
    void*);

#define BLUEZ_TYPE(signature) ((const BluezVariantType*)(signature))
#define BLUEZ_SERVICE "org.bluez"
#define ADAPTER_IFACE "org.bluez.Adapter1"
#define DEVICE_IFACE "org.bluez.Device1"
#define GATT_SERVICE_IFACE "org.bluez.GattService1"
#define CHARACTERISTIC_IFACE "org.bluez.GattCharacteristic1"
#define PROPERTIES_IFACE "org.freedesktop.DBus.Properties"
#define OBJECT_MANAGER_IFACE "org.freedesktop.DBus.ObjectManager"

enum
{
    BLUEZ_SYSTEM_BUS = 1,
    BLUEZ_AUTH_CLIENT = 1,
    BLUEZ_MESSAGE_BUS = 8,
    BLUEZ_IO_TIMED_OUT = 24,
    BLUEZ_CONTROL_TIMEOUT_MS = 5000,
    BLUEZ_NOTIFICATION_CAPACITY = 256,
    GATT_READ = 2,
    GATT_WRITE_COMMAND = 4,
    GATT_WRITE_REQUEST = 8,
    GATT_NOTIFY = 16,
    GATT_INDICATE = 32
};

typedef struct bluez_api
{
    void* library;
    BluezMainContext* (*g_main_context_new)(void);
    void (*g_main_context_unref)(BluezMainContext*);
    void (*g_main_context_push_thread_default)(BluezMainContext*);
    void (*g_main_context_pop_thread_default)(BluezMainContext*);
    int (*g_main_context_iteration)(BluezMainContext*, int);
    void (*g_main_context_wakeup)(BluezMainContext*);
    BluezCancellable* (*g_cancellable_new)(void);
    void (*g_cancellable_cancel)(BluezCancellable*);
    char* (*g_dbus_address_get_for_bus_sync)(
        int,
        BluezCancellable*,
        bluez_error_t**);
    BluezBus* (*g_dbus_connection_new_for_address_sync)(
        const char*,
        unsigned int,
        void*,
        BluezCancellable*,
        bluez_error_t**);
    void (*g_dbus_connection_set_exit_on_close)(BluezBus*, int);
    int (*g_dbus_connection_is_closed)(BluezBus*);
    int (*g_dbus_connection_close_sync)(
        BluezBus*,
        BluezCancellable*,
        bluez_error_t**);
    BluezVariant* (*g_dbus_connection_call_sync)(
        BluezBus*,
        const char*,
        const char*,
        const char*,
        const char*,
        BluezVariant*,
        const BluezVariantType*,
        unsigned int,
        int,
        BluezCancellable*,
        bluez_error_t**);
    unsigned int (*g_dbus_connection_signal_subscribe)(
        BluezBus*,
        const char*,
        const char*,
        const char*,
        const char*,
        const char*,
        unsigned int,
        bluez_signal_fn,
        void*,
        void (*)(void*));
    void (*g_dbus_connection_signal_unsubscribe)(BluezBus*, unsigned int);
    unsigned int (*g_io_error_quark)(void);
    char* (*g_dbus_error_get_remote_error)(const bluez_error_t*);
    void (*g_error_free)(bluez_error_t*);
    void (*g_object_unref)(void*);
    void (*g_free)(void*);
    int (*g_variant_is_of_type)(BluezVariant*, const BluezVariantType*);
    size_t (*g_variant_n_children)(BluezVariant*);
    BluezVariant* (*g_variant_get_child_value)(BluezVariant*, size_t);
    BluezVariant* (*g_variant_lookup_value)(
        BluezVariant*,
        const char*,
        const BluezVariantType*);
    const char* (*g_variant_get_string)(BluezVariant*, size_t*);
    int (*g_variant_get_boolean)(BluezVariant*);
    int16_t (*g_variant_get_int16)(BluezVariant*);
    const void* (*g_variant_get_fixed_array)(BluezVariant*, size_t*, size_t);
    BluezVariant* (*g_variant_new_string)(const char*);
    BluezVariant* (*g_variant_new_variant)(BluezVariant*);
    BluezVariant* (*g_variant_new_dict_entry)(BluezVariant*, BluezVariant*);
    BluezVariant* (*g_variant_new_array)(
        const BluezVariantType*,
        BluezVariant* const*,
        size_t);
    BluezVariant* (*g_variant_new_tuple)(BluezVariant* const*, size_t);
    BluezVariant* (*g_variant_new_fixed_array)(
        const BluezVariantType*,
        const void*,
        size_t,
        size_t);
    void (*g_variant_unref)(BluezVariant*);
} bluez_api_t;

static bluez_api_t gio;
static pthread_once_t gio_once = PTHREAD_ONCE_INIT;
static char gio_error[256];
static BLE_THREAD_LOCAL char ble_text[512];

static void load_gio(void)
{
    gio.library = dlopen("libgio-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if(!gio.library)
    {
        snprintf(
            gio_error,
            sizeof(gio_error),
            "GIO runtime library is unavailable");
        return;
    }
#define LOAD_GIO(field)                                                        \
    do                                                                         \
    {                                                                          \
        void* symbol = dlsym(gio.library, #field);                             \
        if(!symbol)                                                            \
        {                                                                      \
            snprintf(gio_error, sizeof(gio_error), "GIO is missing " #field);  \
            dlclose(gio.library);                                              \
            gio.library = NULL;                                                \
            return;                                                            \
        }                                                                      \
        _Static_assert(sizeof(gio.field) == sizeof(symbol), "GIO ABI");        \
        memcpy(&gio.field, &symbol, sizeof(symbol));                           \
    } while(0)
    LOAD_GIO(g_main_context_new);
    LOAD_GIO(g_main_context_unref);
    LOAD_GIO(g_main_context_push_thread_default);
    LOAD_GIO(g_main_context_pop_thread_default);
    LOAD_GIO(g_main_context_iteration);
    LOAD_GIO(g_main_context_wakeup);
    LOAD_GIO(g_cancellable_new);
    LOAD_GIO(g_cancellable_cancel);
    LOAD_GIO(g_dbus_address_get_for_bus_sync);
    LOAD_GIO(g_dbus_connection_new_for_address_sync);
    LOAD_GIO(g_dbus_connection_set_exit_on_close);
    LOAD_GIO(g_dbus_connection_is_closed);
    LOAD_GIO(g_dbus_connection_close_sync);
    LOAD_GIO(g_dbus_connection_call_sync);
    LOAD_GIO(g_dbus_connection_signal_subscribe);
    LOAD_GIO(g_dbus_connection_signal_unsubscribe);
    LOAD_GIO(g_io_error_quark);
    LOAD_GIO(g_dbus_error_get_remote_error);
    LOAD_GIO(g_error_free);
    LOAD_GIO(g_object_unref);
    LOAD_GIO(g_free);
    LOAD_GIO(g_variant_is_of_type);
    LOAD_GIO(g_variant_n_children);
    LOAD_GIO(g_variant_get_child_value);
    LOAD_GIO(g_variant_lookup_value);
    LOAD_GIO(g_variant_get_string);
    LOAD_GIO(g_variant_get_boolean);
    LOAD_GIO(g_variant_get_int16);
    LOAD_GIO(g_variant_get_fixed_array);
    LOAD_GIO(g_variant_new_string);
    LOAD_GIO(g_variant_new_variant);
    LOAD_GIO(g_variant_new_dict_entry);
    LOAD_GIO(g_variant_new_array);
    LOAD_GIO(g_variant_new_tuple);
    LOAD_GIO(g_variant_new_fixed_array);
    LOAD_GIO(g_variant_unref);
#undef LOAD_GIO
    // GIO owns process-wide worker threads. Keep a successful load resident.
}

typedef struct bluez_device
{
    char* path;
    char address[64];
    char name[512];
    int32_t rssi;
} bluez_device_t;

typedef struct bluez_characteristic
{
    char* path;
    char service[64];
    char uuid[64];
    int64_t properties;
    int subscribed;
} bluez_characteristic_t;

typedef struct bluez_notification
{
    int64_t index;
    size_t length;
    unsigned char* data;
} bluez_notification_t;

typedef struct bluez_central
{
    BluezBus* bus;
    BluezMainContext* context;
    BluezCancellable* startup_cancel;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    int startup_done;
    int closing;
    int invalidated;
    int daemon_lost;
    char startup_error[512];
    char* adapter_path;
    int discovery_started;
    int discovery_filter;
    int scanning;
    int scan_failed;
    char** scan_paths;
    size_t scan_count;
    size_t scan_capacity;
    bluez_device_t* devices;
    size_t device_count;
    char* device_path;
    int owns_link;
    int connecting;
    int link_ready;
    int link_lost;
    int connected;
    bluez_characteristic_t* characteristics;
    size_t characteristic_count;
    bluez_notification_t notifications[BLUEZ_NOTIFICATION_CAPACITY];
    size_t notification_head;
    size_t notification_count;
    int64_t dropped;
} bluez_central_t;

static int64_t now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

static struct timespec deadline_time(int64_t deadline)
{
    struct timespec time =
        {(time_t)(deadline / 1000), (long)(deadline % 1000) * 1000000};
    return time;
}

static int valid_timeout(int64_t timeout)
{
    if(timeout <= 0 || timeout > INT32_MAX)
    {
        set_error("BLE timeout must be 1..2147483647 ms");
        return 0;
    }
    return 1;
}

static int remaining_ms(int64_t deadline)
{
    int64_t remaining = deadline - now_ms();
    return remaining > 0 ? (int)remaining : 0;
}

static void unref(BluezVariant* value)
{
    if(value)
        gio.g_variant_unref(value);
}

static BluezVariant* lookup(
    BluezVariant* dictionary,
    const char* name,
    const char* signature)
{
    return dictionary ? gio.g_variant_lookup_value(
                            dictionary,
                            name,
                            BLUEZ_TYPE(signature))
                      : NULL;
}

static int string_property(
    BluezVariant* props,
    const char* name,
    const char* signature,
    char* output,
    size_t capacity)
{
    BluezVariant* value = lookup(props, name, signature);
    if(!value)
        return 0;
    snprintf(output, capacity, "%s", gio.g_variant_get_string(value, NULL));
    unref(value);
    return 1;
}

static int boolean_property(BluezVariant* props, const char* name)
{
    BluezVariant* value = lookup(props, name, "b");
    if(!value)
        return -1;
    int result = gio.g_variant_get_boolean(value);
    unref(value);
    return result;
}

static BluezVariant* empty_options(void)
{
    return gio.g_variant_new_array(BLUEZ_TYPE("{sv}"), NULL, 0);
}

static BluezVariant* string_option(const char* key, const char* value)
{
    BluezVariant* entry = gio.g_variant_new_dict_entry(
        gio.g_variant_new_string(key),
        gio.g_variant_new_variant(gio.g_variant_new_string(value)));
    return gio.g_variant_new_array(BLUEZ_TYPE("{sv}"), &entry, 1);
}

static BluezVariant* one_parameter(BluezVariant* value)
{
    return gio.g_variant_new_tuple(&value, 1);
}

// All notification and connection state shared with the signal thread is
// protected by the central mutex. Public calls are serialized by its owner.
static void clear_notifications(bluez_central_t* central)
{
    while(central->notification_count)
    {
        bluez_notification_t* item =
            &central->notifications[central->notification_head];
        free(item->data);
        central->notification_head =
            (central->notification_head + 1) % BLUEZ_NOTIFICATION_CAPACITY;
        --central->notification_count;
    }
    central->notification_head = 0;
}

static void drop_characteristic_notifications(
    bluez_central_t* central,
    int64_t index)
{
    size_t keep = 0;
    for(size_t i = 0; i < central->notification_count; ++i)
    {
        size_t slot =
            (central->notification_head + i) % BLUEZ_NOTIFICATION_CAPACITY;
        bluez_notification_t item = central->notifications[slot];
        if(item.index == index)
            free(item.data);
        else
        {
            size_t destination = (central->notification_head + keep++) %
                                 BLUEZ_NOTIFICATION_CAPACITY;
            central->notifications[destination] = item;
        }
    }
    central->notification_count = keep;
}

static void count_drop(bluez_central_t* central)
{
    if(central->dropped < INT64_MAX)
        ++central->dropped;
}

static void clear_connection(bluez_central_t* central)
{
    clear_notifications(central);
    for(size_t i = 0; i < central->characteristic_count; ++i)
        free(central->characteristics[i].path);
    free(central->characteristics);
    central->characteristics = NULL;
    central->characteristic_count = 0;
    free(central->device_path);
    central->device_path = NULL;
    central->connected = 0;
    central->connecting = 0;
    central->owns_link = 0;
    central->link_ready = 0;
    central->link_lost = 0;
}

static void invalidate_locked(bluez_central_t* central)
{
    central->invalidated = 1;
    central->connected = 0;
    clear_notifications(central);
    pthread_cond_broadcast(&central->changed);
}

static void enqueue_notification(
    bluez_central_t* central,
    size_t index,
    BluezVariant* bytes)
{
    if(central->notification_count == BLUEZ_NOTIFICATION_CAPACITY)
    {
        count_drop(central);
        return;
    }
    size_t length = 0;
    const void* data = gio.g_variant_get_fixed_array(bytes, &length, 1);
    // ATT attribute values are at most 512 bytes, but honor the actual value
    // returned by BlueZ rather than assuming a negotiated MTU.
    unsigned char* copy = malloc(length ? length : 1);
    if(!copy)
    {
        count_drop(central);
        return;
    }
    if(length)
        memcpy(copy, data, length);
    size_t tail = (central->notification_head + central->notification_count) %
                  BLUEZ_NOTIFICATION_CAPACITY;
    central->notifications[tail] =
        (bluez_notification_t){(int64_t)index, length, copy};
    ++central->notification_count;
}

static void connection_lost_locked(bluez_central_t* central)
{
    central->connected = 0;
    central->owns_link = 0;
    central->link_lost = 1;
    for(size_t i = 0; i < central->characteristic_count; ++i)
        central->characteristics[i].subscribed = 0;
    clear_notifications(central);
    pthread_cond_broadcast(&central->changed);
}

// BlueZ retains cached Device1 objects after scanning. Record objects that
// actually produce discovery events during our scan instead of returning
// stale cached or paired devices.
static void clear_scan_paths(bluez_central_t* central)
{
    for(size_t i = 0; i < central->scan_count; ++i)
        free(central->scan_paths[i]);
    free(central->scan_paths);
    central->scan_paths = NULL;
    central->scan_count = 0;
    central->scan_capacity = 0;
    central->scan_failed = 0;
}

static int seen_during_scan(bluez_central_t* central, const char* path)
{
    for(size_t i = 0; i < central->scan_count; ++i)
        if(strcmp(central->scan_paths[i], path) == 0)
            return 1;
    return 0;
}

static void record_scan_path(bluez_central_t* central, const char* path)
{
    if(!central->scanning || central->scan_failed ||
       seen_during_scan(central, path))
        return;
    if(central->scan_count == central->scan_capacity)
    {
        size_t capacity =
            central->scan_capacity ? central->scan_capacity * 2 : 32;
        char** resized =
            capacity > central->scan_capacity &&
                    capacity <= SIZE_MAX / sizeof(*resized)
                ? realloc(central->scan_paths, capacity * sizeof(*resized))
                : NULL;
        if(!resized)
        {
            central->scan_failed = 1;
            pthread_cond_broadcast(&central->changed);
            return;
        }
        central->scan_paths = resized;
        central->scan_capacity = capacity;
    }
    char* copy = strdup(path);
    if(!copy)
    {
        central->scan_failed = 1;
        pthread_cond_broadcast(&central->changed);
        return;
    }
    central->scan_paths[central->scan_count++] = copy;
}

static void interfaces_added(
    BluezBus* connection,
    const char* sender,
    const char* path,
    const char* interface,
    const char* signal,
    BluezVariant* parameters,
    void* user_data)
{
    (void)connection;
    (void)sender;
    (void)path;
    (void)interface;
    (void)signal;
    if(!gio.g_variant_is_of_type(parameters, BLUEZ_TYPE("(oa{sa{sv}})")))
        return;
    bluez_central_t* central = user_data;
    BluezVariant* object = gio.g_variant_get_child_value(parameters, 0);
    BluezVariant* interfaces = gio.g_variant_get_child_value(parameters, 1);
    BluezVariant* device = lookup(interfaces, DEVICE_IFACE, "a{sv}");
    if(device)
    {
        pthread_mutex_lock(&central->mutex);
        record_scan_path(central, gio.g_variant_get_string(object, NULL));
        pthread_mutex_unlock(&central->mutex);
    }
    unref(device);
    unref(interfaces);
    unref(object);
}

static void properties_changed(
    BluezBus* connection,
    const char* sender,
    const char* path,
    const char* interface,
    const char* signal,
    BluezVariant* parameters,
    void* user_data)
{
    (void)connection;
    (void)sender;
    (void)interface;
    (void)signal;
    if(!gio.g_variant_is_of_type(parameters, BLUEZ_TYPE("(sa{sv}as)")))
        return;
    bluez_central_t* central = user_data;
    BluezVariant* type = gio.g_variant_get_child_value(parameters, 0);
    BluezVariant* changes = gio.g_variant_get_child_value(parameters, 1);
    const char* iface = gio.g_variant_get_string(type, NULL);

    pthread_mutex_lock(&central->mutex);
    if(central->scanning && strcmp(iface, DEVICE_IFACE) == 0)
    {
        BluezVariant* rssi = lookup(changes, "RSSI", "n");
        if(rssi)
            record_scan_path(central, path);
        unref(rssi);
    }
    if(central->adapter_path && strcmp(path, central->adapter_path) == 0 &&
       strcmp(iface, ADAPTER_IFACE) == 0 &&
       boolean_property(changes, "Powered") == 0)
        invalidate_locked(central);

    if(central->device_path && strcmp(path, central->device_path) == 0 &&
       strcmp(iface, DEVICE_IFACE) == 0)
    {
        int connected = boolean_property(changes, "Connected");
        if(connected > 0)
            central->link_ready = 1;
        if(connected == 0 && (central->connected || central->link_ready))
            connection_lost_locked(central);
        if(central->connected &&
           boolean_property(changes, "ServicesResolved") == 0)
            invalidate_locked(central);
        pthread_cond_broadcast(&central->changed);
    }

    if(central->connected && strcmp(iface, CHARACTERISTIC_IFACE) == 0)
    {
        for(size_t i = 0; i < central->characteristic_count; ++i)
        {
            bluez_characteristic_t* characteristic =
                &central->characteristics[i];
            if(strcmp(characteristic->path, path) != 0)
                continue;
            if(characteristic->subscribed)
            {
                BluezVariant* bytes = lookup(changes, "Value", "ay");
                if(bytes)
                {
                    enqueue_notification(central, i, bytes);
                    unref(bytes);
                }
            }
            break;
        }
    }
    pthread_mutex_unlock(&central->mutex);
    unref(changes);
    unref(type);
}

static void interfaces_removed(
    BluezBus* connection,
    const char* sender,
    const char* path,
    const char* interface,
    const char* signal,
    BluezVariant* parameters,
    void* user_data)
{
    (void)connection;
    (void)sender;
    (void)path;
    (void)interface;
    (void)signal;
    if(!gio.g_variant_is_of_type(parameters, BLUEZ_TYPE("(oas)")))
        return;
    bluez_central_t* central = user_data;
    BluezVariant* object = gio.g_variant_get_child_value(parameters, 0);
    const char* removed = gio.g_variant_get_string(object, NULL);
    pthread_mutex_lock(&central->mutex);
    if(central->adapter_path && strcmp(central->adapter_path, removed) == 0)
        invalidate_locked(central);
    if(central->device_path && strcmp(central->device_path, removed) == 0)
        connection_lost_locked(central);
    if(central->connected)
    {
        for(size_t i = 0; i < central->characteristic_count; ++i)
            if(strcmp(central->characteristics[i].path, removed) == 0 ||
               (strncmp(
                    central->characteristics[i].path,
                    removed,
                    strlen(removed)) == 0 &&
                central->characteristics[i].path[strlen(removed)] == '/'))
            {
                invalidate_locked(central);
                break;
            }
    }
    pthread_mutex_unlock(&central->mutex);
    unref(object);
}

static void owner_changed(
    BluezBus* connection,
    const char* sender,
    const char* path,
    const char* interface,
    const char* signal,
    BluezVariant* parameters,
    void* user_data)
{
    (void)connection;
    (void)sender;
    (void)path;
    (void)interface;
    (void)signal;
    if(!gio.g_variant_is_of_type(parameters, BLUEZ_TYPE("(sss)")))
        return;
    BluezVariant* previous = gio.g_variant_get_child_value(parameters, 1);
    bluez_central_t* central = user_data;
    if(gio.g_variant_get_string(previous, NULL)[0])
    {
        pthread_mutex_lock(&central->mutex);
        invalidate_locked(central);
        connection_lost_locked(central);
        central->daemon_lost = 1;
        pthread_mutex_unlock(&central->mutex);
    }
    unref(previous);
}

static void* signal_worker(void* data)
{
    bluez_central_t* central = data;
    gio.g_main_context_push_thread_default(central->context);
    bluez_error_t* error = NULL;
    char* address = gio.g_dbus_address_get_for_bus_sync(
        BLUEZ_SYSTEM_BUS,
        central->startup_cancel,
        &error);
    BluezBus* bus = NULL;
    if(address)
    {
        bus = gio.g_dbus_connection_new_for_address_sync(
            address,
            BLUEZ_AUTH_CLIENT | BLUEZ_MESSAGE_BUS,
            NULL,
            central->startup_cancel,
            &error);
        gio.g_free(address);
    }
    unsigned int subscriptions[4] = {0, 0, 0, 0};
    if(bus)
    {
        // A private connection owns scan and notification sessions. Never let a
        // lost bus connection terminate the hosting MLang process.
        gio.g_dbus_connection_set_exit_on_close(bus, 0);
        subscriptions[0] = gio.g_dbus_connection_signal_subscribe(
            bus,
            BLUEZ_SERVICE,
            PROPERTIES_IFACE,
            "PropertiesChanged",
            NULL,
            NULL,
            0,
            properties_changed,
            central,
            NULL);
        subscriptions[1] = gio.g_dbus_connection_signal_subscribe(
            bus,
            BLUEZ_SERVICE,
            OBJECT_MANAGER_IFACE,
            "InterfacesRemoved",
            NULL,
            NULL,
            0,
            interfaces_removed,
            central,
            NULL);
        subscriptions[2] = gio.g_dbus_connection_signal_subscribe(
            bus,
            "org.freedesktop.DBus",
            "org.freedesktop.DBus",
            "NameOwnerChanged",
            "/org/freedesktop/DBus",
            BLUEZ_SERVICE,
            0,
            owner_changed,
            central,
            NULL);
        subscriptions[3] = gio.g_dbus_connection_signal_subscribe(
            bus,
            BLUEZ_SERVICE,
            OBJECT_MANAGER_IFACE,
            "InterfacesAdded",
            NULL,
            NULL,
            0,
            interfaces_added,
            central,
            NULL);
    }
    pthread_mutex_lock(&central->mutex);
    central->bus = bus;
    if(!bus)
        snprintf(
            central->startup_error,
            sizeof(central->startup_error),
            "%s",
            error ? error->message : "Unable to connect to the system D-Bus");
    central->startup_done = 1;
    pthread_cond_broadcast(&central->changed);
    pthread_mutex_unlock(&central->mutex);
    if(error)
        gio.g_error_free(error);

    if(bus)
    {
        for(;;)
        {
            pthread_mutex_lock(&central->mutex);
            int closing = central->closing;
            pthread_mutex_unlock(&central->mutex);
            if(closing)
                break;
            gio.g_main_context_iteration(central->context, 1);
            if(gio.g_dbus_connection_is_closed(bus))
            {
                pthread_mutex_lock(&central->mutex);
                invalidate_locked(central);
                connection_lost_locked(central);
                pthread_mutex_unlock(&central->mutex);
            }
        }
        for(size_t i = 0; i < 4; ++i)
            gio.g_dbus_connection_signal_unsubscribe(bus, subscriptions[i]);
        gio.g_dbus_connection_close_sync(bus, NULL, NULL);
        // Dispatch any queued subscription destroy callbacks before releasing
        // the context; no callback may outlive the central.
        while(gio.g_main_context_iteration(central->context, 0))
            ;
        gio.g_object_unref(bus);
    }
    gio.g_main_context_pop_thread_default(central->context);
    return NULL;
}

static bluez_central_t* central_from_handle(int64_t handle)
{
    if(!handle)
        set_error("Invalid BLE central");
    return (bluez_central_t*)(intptr_t)handle;
}

static int central_ready(bluez_central_t* central)
{
    if(!central)
        return 0;
    pthread_mutex_lock(&central->mutex);
    int ready =
        !central->invalidated && !gio.g_dbus_connection_is_closed(central->bus);
    pthread_mutex_unlock(&central->mutex);
    if(!ready)
        set_error("BLE central unavailable; reopen it");
    return ready;
}

static void invalidate_timeout(bluez_central_t* central)
{
    pthread_mutex_lock(&central->mutex);
    invalidate_locked(central);
    pthread_mutex_unlock(&central->mutex);
}

static int error_is_timeout(const bluez_error_t* error)
{
    if(!error)
        return 0;
    if(error->domain == gio.g_io_error_quark() &&
       error->code == BLUEZ_IO_TIMED_OUT)
        return 1;
    char* name = gio.g_dbus_error_get_remote_error(error);
    int timeout =
        name && (strcmp(name, "org.freedesktop.DBus.Error.NoReply") == 0 ||
                 strcmp(name, "org.freedesktop.DBus.Error.Timeout") == 0);
    gio.g_free(name);
    return timeout;
}

static BluezVariant* call_method(
    bluez_central_t* central,
    const char* path,
    const char* iface,
    const char* method,
    BluezVariant* parameters,
    const char* reply_type,
    int64_t deadline,
    int invalidate_on_timeout)
{
    int timeout = remaining_ms(deadline);
    if(!timeout)
    {
        unref(parameters);
        set_error("BLE operation timed out");
        if(invalidate_on_timeout)
            invalidate_timeout(central);
        return NULL;
    }

    bluez_error_t* error = NULL;
    BluezVariant* reply = gio.g_dbus_connection_call_sync(
        central->bus,
        BLUEZ_SERVICE,
        path,
        iface,
        method,
        parameters,
        BLUEZ_TYPE(reply_type),
        0,
        timeout,
        NULL,
        &error);
    if(!reply)
    {
        snprintf(
            ble_error,
            sizeof(ble_error),
            "%s: %s",
            method,
            error ? error->message : "D-Bus operation failed");
        if(invalidate_on_timeout && error_is_timeout(error))
            invalidate_timeout(central);
    }
    else
        set_error(NULL);
    if(error)
        gio.g_error_free(error);
    return reply;
}

static int call_void(
    bluez_central_t* central,
    const char* path,
    const char* iface,
    const char* method,
    BluezVariant* parameters,
    int64_t deadline,
    int invalidate_on_timeout)
{
    BluezVariant* reply = call_method(
        central,
        path,
        iface,
        method,
        parameters,
        "()",
        deadline,
        invalidate_on_timeout);
    if(!reply)
        return -1;
    unref(reply);
    return 0;
}

static BluezVariant* managed_objects(
    bluez_central_t* central,
    int64_t deadline,
    int invalidate)
{
    BluezVariant* reply = call_method(
        central,
        "/",
        OBJECT_MANAGER_IFACE,
        "GetManagedObjects",
        NULL,
        "(a{oa{sa{sv}}})",
        deadline,
        invalidate);
    if(!reply)
        return NULL;
    BluezVariant* objects = gio.g_variant_get_child_value(reply, 0);
    unref(reply);
    return objects;
}

static BluezVariant* device_properties(
    bluez_central_t* central,
    const char* path,
    int64_t deadline)
{
    BluezVariant* reply = call_method(
        central,
        path,
        PROPERTIES_IFACE,
        "GetAll",
        one_parameter(gio.g_variant_new_string(DEVICE_IFACE)),
        "(a{sv})",
        deadline,
        1);
    if(!reply)
        return NULL;
    BluezVariant* props = gio.g_variant_get_child_value(reply, 0);
    unref(reply);
    return props;
}

static char* powered_adapter(BluezVariant* objects)
{
    char* path = NULL;
    for(size_t i = 0; i < gio.g_variant_n_children(objects) && !path; ++i)
    {
        BluezVariant* entry = gio.g_variant_get_child_value(objects, i);
        BluezVariant* interfaces = gio.g_variant_get_child_value(entry, 1);
        BluezVariant* props = lookup(interfaces, ADAPTER_IFACE, "a{sv}");
        if(boolean_property(props, "Powered") == 1)
        {
            BluezVariant* key = gio.g_variant_get_child_value(entry, 0);
            path = strdup(gio.g_variant_get_string(key, NULL));
            unref(key);
        }
        unref(props);
        unref(interfaces);
        unref(entry);
    }
    return path;
}

static void free_devices(bluez_device_t* devices, size_t count)
{
    for(size_t i = 0; i < count; ++i)
        free(devices[i].path);
    free(devices);
}

static int collect_devices(bluez_central_t* central, BluezVariant* objects)
{
    size_t entries = gio.g_variant_n_children(objects);
    bluez_device_t* devices = calloc(entries ? entries : 1, sizeof(*devices));
    if(!devices)
    {
        set_error("BLE device snapshot allocation failed");
        return -1;
    }
    size_t count = 0;
    int status = 0;
    for(size_t i = 0; i < entries; ++i)
    {
        BluezVariant* entry = gio.g_variant_get_child_value(objects, i);
        BluezVariant* interfaces = gio.g_variant_get_child_value(entry, 1);
        BluezVariant* props = lookup(interfaces, DEVICE_IFACE, "a{sv}");
        BluezVariant* rssi = lookup(props, "RSSI", "n");
        BluezVariant* key = gio.g_variant_get_child_value(entry, 0);
        const char* path = gio.g_variant_get_string(key, NULL);
        char adapter[256];
        if(seen_during_scan(central, path) &&
           string_property(props, "Adapter", "o", adapter, sizeof(adapter)) &&
           strcmp(adapter, central->adapter_path) == 0 &&
           string_property(
               props,
               "Address",
               "s",
               devices[count].address,
               sizeof(devices[count].address)))
        {
            devices[count].path = strdup(path);
            if(!devices[count].path)
            {
                set_error("BLE device path allocation failed");
                status = -1;
            }
            else
            {
                if(!string_property(
                       props,
                       "Name",
                       "s",
                       devices[count].name,
                       sizeof(devices[count].name)))
                    string_property(
                        props,
                        "Alias",
                        "s",
                        devices[count].name,
                        sizeof(devices[count].name));
                devices[count].rssi =
                    rssi ? gio.g_variant_get_int16(rssi) : 127;
                ++count;
            }
        }
        unref(rssi);
        unref(key);
        unref(props);
        unref(interfaces);
        unref(entry);
        if(status)
            break;
    }
    if(status)
    {
        free_devices(devices, count);
        return -1;
    }
    free_devices(central->devices, central->device_count);
    central->devices = devices;
    central->device_count = count;
    return 0;
}

static void destroy_central(bluez_central_t* central)
{
    pthread_mutex_lock(&central->mutex);
    central->closing = 1;
    pthread_mutex_unlock(&central->mutex);
    gio.g_cancellable_cancel(central->startup_cancel);
    gio.g_main_context_wakeup(central->context);
    pthread_join(central->thread, NULL);
    clear_connection(central);
    clear_scan_paths(central);
    free_devices(central->devices, central->device_count);
    free(central->adapter_path);
    gio.g_object_unref(central->startup_cancel);
    gio.g_main_context_unref(central->context);
    pthread_cond_destroy(&central->changed);
    pthread_mutex_destroy(&central->mutex);
    free(central);
}

const char* __mlang_std_bluetooth_backend_name(void)
{
    return "bluez-ble";
}

int64_t __mlang_std_bluetooth_open(int64_t timeout)
{
    if(!valid_timeout(timeout))
        return 0;
    pthread_once(&gio_once, load_gio);
    if(!gio.library)
    {
        set_error(gio_error);
        return 0;
    }

    bluez_central_t* central = calloc(1, sizeof(*central));
    if(!central)
    {
        set_error("BLE central allocation failed");
        return 0;
    }
    if(pthread_mutex_init(&central->mutex, NULL) != 0)
    {
        free(central);
        set_error("BLE mutex initialization failed");
        return 0;
    }
    pthread_condattr_t attributes;
    int attr_status = pthread_condattr_init(&attributes);
    int cond_status = attr_status;
    if(!attr_status)
    {
        cond_status = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
        if(!cond_status)
            cond_status = pthread_cond_init(&central->changed, &attributes);
        pthread_condattr_destroy(&attributes);
    }
    if(cond_status)
    {
        pthread_mutex_destroy(&central->mutex);
        free(central);
        set_error("BLE condition initialization failed");
        return 0;
    }
    central->context = gio.g_main_context_new();
    central->startup_cancel = gio.g_cancellable_new();
    int64_t deadline = now_ms() + timeout;
    if(pthread_create(&central->thread, NULL, signal_worker, central) != 0)
    {
        gio.g_object_unref(central->startup_cancel);
        gio.g_main_context_unref(central->context);
        pthread_cond_destroy(&central->changed);
        pthread_mutex_destroy(&central->mutex);
        free(central);
        set_error("BLE signal worker creation failed");
        return 0;
    }

    pthread_mutex_lock(&central->mutex);
    struct timespec end = deadline_time(deadline);
    while(!central->startup_done)
    {
        if(pthread_cond_timedwait(&central->changed, &central->mutex, &end) !=
           0)
            break;
    }
    int started = central->startup_done && central->bus;
    if(!started)
        set_error(
            central->startup_done ? central->startup_error
                                  : "System D-Bus connection timed out");
    pthread_mutex_unlock(&central->mutex);
    if(!started)
    {
        destroy_central(central);
        return 0;
    }

    BluezVariant* objects = managed_objects(central, deadline, 0);
    if(!objects)
    {
        destroy_central(central);
        return 0;
    }
    char* adapter = powered_adapter(objects);
    unref(objects);
    if(!adapter)
    {
        set_error("No powered BlueZ Bluetooth adapter is available");
        destroy_central(central);
        return 0;
    }
    pthread_mutex_lock(&central->mutex);
    central->adapter_path = adapter;
    pthread_mutex_unlock(&central->mutex);
    return (int64_t)(intptr_t)central;
}

static int stop_discovery(bluez_central_t* central, int64_t deadline)
{
    pthread_mutex_lock(&central->mutex);
    int daemon_lost = central->daemon_lost;
    pthread_mutex_unlock(&central->mutex);
    if(daemon_lost)
    {
        central->discovery_started = 0;
        central->discovery_filter = 0;
        return 0;
    }
    int status = 0;
    if(central->discovery_started)
    {
        status = call_void(
            central,
            central->adapter_path,
            ADAPTER_IFACE,
            "StopDiscovery",
            NULL,
            deadline,
            1);
        if(status == 0)
            central->discovery_started = 0;
    }
    if(central->discovery_filter)
    {
        char saved[sizeof(ble_error)];
        snprintf(saved, sizeof(saved), "%s", ble_error);
        int reset = call_void(
            central,
            central->adapter_path,
            ADAPTER_IFACE,
            "SetDiscoveryFilter",
            one_parameter(empty_options()),
            deadline,
            1);
        if(reset == 0)
            central->discovery_filter = 0;
        if(status)
            set_error(saved);
        else
            status = reset;
    }
    return status;
}

int32_t __mlang_std_bluetooth_scan(int64_t handle, int64_t duration)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!valid_timeout(duration) || !central_ready(central))
        return -1;

    pthread_mutex_lock(&central->mutex);
    int busy = central->connected || central->connecting;
    pthread_mutex_unlock(&central->mutex);
    if(busy)
    {
        set_error("Disconnect before starting another BLE scan");
        return -1;
    }
    if(call_void(
           central,
           central->adapter_path,
           ADAPTER_IFACE,
           "SetDiscoveryFilter",
           one_parameter(string_option("Transport", "le")),
           now_ms() + BLUEZ_CONTROL_TIMEOUT_MS,
           1))
        return -1;
    central->discovery_filter = 1;
    pthread_mutex_lock(&central->mutex);
    clear_scan_paths(central);
    central->scanning = 1;
    pthread_mutex_unlock(&central->mutex);
    int status = call_void(
        central,
        central->adapter_path,
        ADAPTER_IFACE,
        "StartDiscovery",
        NULL,
        now_ms() + BLUEZ_CONTROL_TIMEOUT_MS,
        1);
    if(status == 0)
    {
        central->discovery_started = 1;
        struct timespec end = deadline_time(now_ms() + duration);
        pthread_mutex_lock(&central->mutex);
        while(!central->invalidated && !central->scan_failed)
            if(pthread_cond_timedwait(
                   &central->changed,
                   &central->mutex,
                   &end) != 0)
                break;
        int available = !central->invalidated && !central->scan_failed;
        int scan_failed = central->scan_failed;
        central->scanning = 0;
        pthread_mutex_unlock(&central->mutex);

        if(available)
        {
            BluezVariant* objects = managed_objects(
                central,
                now_ms() + BLUEZ_CONTROL_TIMEOUT_MS,
                1);
            status = objects ? collect_devices(central, objects) : -1;
            unref(objects);
        }
        else
        {
            set_error(
                scan_failed
                    ? "BLE discovery allocation failed"
                    : "BlueZ adapter became unavailable during discovery");
            status = -1;
        }
    }

    pthread_mutex_lock(&central->mutex);
    central->scanning = 0;
    clear_scan_paths(central);
    pthread_mutex_unlock(&central->mutex);
    char saved[sizeof(ble_error)];
    snprintf(saved, sizeof(saved), "%s", ble_error);
    int stopped = stop_discovery(central, now_ms() + BLUEZ_CONTROL_TIMEOUT_MS);
    if(status)
        set_error(saved);
    else
        status = stopped;

    if(stopped < 0)
        invalidate_timeout(central);
    return status;
}

int64_t __mlang_std_bluetooth_device_count(int64_t handle)
{
    bluez_central_t* central = central_from_handle(handle);
    return central ? (int64_t)central->device_count : -1;
}

static bluez_device_t* device_at(bluez_central_t* central, int64_t index)
{
    if(!central || index < 0 || (uint64_t)index >= central->device_count)
    {
        set_error("BLE device index out of range");
        return NULL;
    }
    return &central->devices[index];
}

static const char* text_result(const char* value)
{
    snprintf(ble_text, sizeof(ble_text), "%s", value);
    set_error(NULL);
    return ble_text;
}

const char* __mlang_std_bluetooth_device_string(
    int64_t handle,
    int64_t index,
    int32_t field)
{
    bluez_device_t* device = device_at(central_from_handle(handle), index);
    if(!device)
        return NULL;
    if(field == 0)
        return text_result(device->address);
    if(field == 1)
        return text_result(device->name);
    set_error("Invalid BLE device string field");
    return NULL;
}

int32_t __mlang_std_bluetooth_device_rssi(int64_t handle, int64_t index)
{
    bluez_device_t* device = device_at(central_from_handle(handle), index);
    if(!device)
        return INT32_MIN;
    set_error(NULL);
    return device->rssi;
}

static int property_matches(
    BluezVariant* props,
    const char* name,
    const char* expected)
{
    BluezVariant* value = lookup(props, name, "o");
    int matches =
        value && strcmp(gio.g_variant_get_string(value, NULL), expected) == 0;
    unref(value);
    return matches;
}

static BluezVariant* object_interface(
    BluezVariant* objects,
    const char* path,
    const char* iface)
{
    for(size_t i = 0; i < gio.g_variant_n_children(objects); ++i)
    {
        BluezVariant* entry = gio.g_variant_get_child_value(objects, i);
        BluezVariant* key = gio.g_variant_get_child_value(entry, 0);
        int matches = strcmp(gio.g_variant_get_string(key, NULL), path) == 0;
        unref(key);
        if(matches)
        {
            BluezVariant* interfaces = gio.g_variant_get_child_value(entry, 1);
            BluezVariant* props = lookup(interfaces, iface, "a{sv}");
            unref(interfaces);
            unref(entry);
            return props;
        }
        unref(entry);
    }
    return NULL;
}

static int64_t characteristic_flags(BluezVariant* props)
{
    BluezVariant* flags = lookup(props, "Flags", "as");
    if(!flags)
        return 0;
    int64_t properties = 0;
    for(size_t i = 0; i < gio.g_variant_n_children(flags); ++i)
    {
        BluezVariant* item = gio.g_variant_get_child_value(flags, i);
        const char* flag = gio.g_variant_get_string(item, NULL);
        if(strcmp(flag, "broadcast") == 0)
            properties |= 1;
        else if(
            strcmp(flag, "read") == 0 || strcmp(flag, "encrypt-read") == 0 ||
            strcmp(flag, "encrypt-authenticated-read") == 0 ||
            strcmp(flag, "secure-read") == 0)
            properties |= GATT_READ;
        else if(strcmp(flag, "write-without-response") == 0)
            properties |= GATT_WRITE_COMMAND;
        else if(
            strcmp(flag, "write") == 0 || strcmp(flag, "encrypt-write") == 0 ||
            strcmp(flag, "encrypt-authenticated-write") == 0 ||
            strcmp(flag, "secure-write") == 0)
            properties |= GATT_WRITE_REQUEST;
        else if(strcmp(flag, "notify") == 0)
            properties |= GATT_NOTIFY;
        else if(strcmp(flag, "indicate") == 0)
            properties |= GATT_INDICATE;
        else if(strcmp(flag, "authenticated-signed-writes") == 0)
            properties |= 64;
        else if(strcmp(flag, "extended-properties") == 0)
            properties |= 128;
        unref(item);
    }
    unref(flags);
    return properties;
}

static void free_characteristics(
    bluez_characteristic_t* characteristics,
    size_t count)
{
    for(size_t i = 0; i < count; ++i)
        free(characteristics[i].path);
    free(characteristics);
}

static int collect_characteristics(
    bluez_central_t* central,
    BluezVariant* objects)
{
    size_t entries = gio.g_variant_n_children(objects);
    bluez_characteristic_t* characteristics =
        calloc(entries ? entries : 1, sizeof(*characteristics));
    if(!characteristics)
    {
        set_error("BLE characteristic snapshot allocation failed");
        return -1;
    }
    size_t count = 0;
    int status = 0;
    for(size_t i = 0; i < entries; ++i)
    {
        BluezVariant* entry = gio.g_variant_get_child_value(objects, i);
        BluezVariant* interfaces = gio.g_variant_get_child_value(entry, 1);
        BluezVariant* props = lookup(interfaces, CHARACTERISTIC_IFACE, "a{sv}");
        BluezVariant* service_path = lookup(props, "Service", "o");
        if(service_path)
        {
            BluezVariant* service = object_interface(
                objects,
                gio.g_variant_get_string(service_path, NULL),
                GATT_SERVICE_IFACE);
            if(property_matches(service, "Device", central->device_path) &&
               string_property(
                   service,
                   "UUID",
                   "s",
                   characteristics[count].service,
                   sizeof(characteristics[count].service)) &&
               string_property(
                   props,
                   "UUID",
                   "s",
                   characteristics[count].uuid,
                   sizeof(characteristics[count].uuid)))
            {
                BluezVariant* key = gio.g_variant_get_child_value(entry, 0);
                characteristics[count].path =
                    strdup(gio.g_variant_get_string(key, NULL));
                unref(key);
                if(!characteristics[count].path)
                {
                    set_error("BLE characteristic path allocation failed");
                    status = -1;
                }
                else
                {
                    characteristics[count].properties =
                        characteristic_flags(props);
                    ++count;
                }
            }
            unref(service);
        }
        unref(service_path);
        unref(props);
        unref(interfaces);
        unref(entry);
        if(status)
            break;
    }
    if(status)
    {
        free_characteristics(characteristics, count);
        return -1;
    }

    pthread_mutex_lock(&central->mutex);
    if(central->invalidated || central->link_lost)
    {
        pthread_mutex_unlock(&central->mutex);
        free_characteristics(characteristics, count);
        set_error("BLE peripheral disconnected during GATT discovery");
        return -1;
    }
    central->characteristics = characteristics;
    central->characteristic_count = count;
    central->connected = 1;
    central->connecting = 0;
    pthread_mutex_unlock(&central->mutex);
    return 0;
}

static int wait_for_services(bluez_central_t* central, int64_t deadline)
{
    while(remaining_ms(deadline))
    {
        BluezVariant* props =
            device_properties(central, central->device_path, deadline);
        if(!props)
            return -1;
        int connected = boolean_property(props, "Connected");
        int resolved = boolean_property(props, "ServicesResolved");
        unref(props);
        if(connected != 1)
        {
            set_error("BLE peripheral disconnected during GATT discovery");
            return -1;
        }
        if(resolved == 1)
            return 0;

        pthread_mutex_lock(&central->mutex);
        if(central->invalidated || central->link_lost)
        {
            pthread_mutex_unlock(&central->mutex);
            set_error("BLE peripheral disconnected during GATT discovery");
            return -1;
        }
        // Signals wake this wait early; bounded polling also handles a service
        // change whose notification arrived before we subscribed.
        int64_t next = now_ms() + 50;
        if(next > deadline)
            next = deadline;
        struct timespec end = deadline_time(next);
        pthread_cond_timedwait(&central->changed, &central->mutex, &end);
        pthread_mutex_unlock(&central->mutex);
    }
    set_error("BLE GATT discovery timed out; reopen the central");
    invalidate_timeout(central);
    return -1;
}

int32_t __mlang_std_bluetooth_connect(
    int64_t handle,
    int64_t index,
    int64_t timeout)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!valid_timeout(timeout) || !central_ready(central))
        return -1;
    bluez_device_t* selected = device_at(central, index);
    if(!selected)
        return -1;
    pthread_mutex_lock(&central->mutex);
    if(central->connected || central->connecting || central->owns_link)
    {
        pthread_mutex_unlock(&central->mutex);
        set_error("Disconnect the current BLE peripheral first");
        return -1;
    }
    clear_connection(central);
    central->device_path = strdup(selected->path);
    central->connecting = central->device_path != NULL;
    central->dropped = 0;
    pthread_mutex_unlock(&central->mutex);
    if(!central->device_path)
    {
        set_error("BLE device path allocation failed");
        return -1;
    }

    int64_t deadline = now_ms() + timeout;
    BluezVariant* props =
        device_properties(central, central->device_path, deadline);
    if(!props)
        goto failed;
    int already_connected = boolean_property(props, "Connected");
    unref(props);
    if(already_connected < 0)
    {
        set_error("BlueZ device connection state is unavailable");
        goto failed;
    }

    if(!already_connected)
    {
        pthread_mutex_lock(&central->mutex);
        central->owns_link = 1;
        pthread_mutex_unlock(&central->mutex);
        if(call_void(
               central,
               central->device_path,
               DEVICE_IFACE,
               "Connect",
               NULL,
               deadline,
               1))
        {
            pthread_mutex_lock(&central->mutex);
            if(!central->invalidated)
                central->owns_link = 0;
            pthread_mutex_unlock(&central->mutex);
            goto failed;
        }
    }

    pthread_mutex_lock(&central->mutex);
    central->link_ready = 1;
    pthread_mutex_unlock(&central->mutex);
    if(wait_for_services(central, deadline))
        goto failed;

    BluezVariant* objects = managed_objects(central, deadline, 1);
    if(!objects)
        goto failed;
    int status = collect_characteristics(central, objects);
    unref(objects);
    if(status)
        goto failed;
    return 0;

failed:
    // An owned link may still be connecting after a timeout. Preserve the
    // selected object path so Disconnect during close can cancel that request.
    pthread_mutex_lock(&central->mutex);
    central->connecting = 0;
    if(central->owns_link)
        invalidate_locked(central);
    else
        clear_connection(central);
    pthread_mutex_unlock(&central->mutex);
    return -1;
}

static int disconnect_link(bluez_central_t* central, int64_t deadline)
{
    pthread_mutex_lock(&central->mutex);
    int owned = central->owns_link;
    int connected = central->connected;
    const char* path = central->device_path;
    pthread_mutex_unlock(&central->mutex);
    if(!path)
        return 0;

    int status = 0;
    if(owned)
    {
        // BlueZ Disconnect also cancels a pending Device1.Connect.
        status = call_void(
            central,
            path,
            DEVICE_IFACE,
            "Disconnect",
            NULL,
            deadline,
            1);
    }
    else if(connected)
    {
        // An existing link may belong to another application. Release only
        // notification sessions established by this private D-Bus connection.
        for(size_t i = 0; i < central->characteristic_count; ++i)
        {
            bluez_characteristic_t* characteristic =
                &central->characteristics[i];
            pthread_mutex_lock(&central->mutex);
            int subscribed = characteristic->subscribed;
            pthread_mutex_unlock(&central->mutex);
            if(subscribed)
            {
                status = call_void(
                    central,
                    characteristic->path,
                    CHARACTERISTIC_IFACE,
                    "StopNotify",
                    NULL,
                    deadline,
                    1);
                if(status)
                    break;
                pthread_mutex_lock(&central->mutex);
                characteristic->subscribed = 0;
                pthread_mutex_unlock(&central->mutex);
            }
        }
    }

    pthread_mutex_lock(&central->mutex);
    if(!status || (!central->owns_link && !central->connected))
    {
        clear_connection(central);
        status = 0;
    }
    pthread_mutex_unlock(&central->mutex);
    return status;
}

int32_t __mlang_std_bluetooth_disconnect(int64_t handle, int64_t timeout)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!valid_timeout(timeout) || !central_ready(central))
        return -1;
    int status = disconnect_link(central, now_ms() + timeout);
    if(!status)
        set_error(NULL);
    return status;
}

int32_t __mlang_std_bluetooth_connected(int64_t handle)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!central)
        return 0;
    pthread_mutex_lock(&central->mutex);
    int connected = central->connected && !central->invalidated &&
                    !gio.g_dbus_connection_is_closed(central->bus);
    pthread_mutex_unlock(&central->mutex);
    return connected;
}

int32_t __mlang_std_bluetooth_close(int64_t handle)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!central)
        return -1;
    int status = 0;
    if(!gio.g_dbus_connection_is_closed(central->bus))
    {
        int64_t deadline = now_ms() + BLUEZ_CONTROL_TIMEOUT_MS;
        status = disconnect_link(central, deadline);
        char saved[sizeof(ble_error)];
        snprintf(saved, sizeof(saved), "%s", ble_error);
        int stopped = stop_discovery(central, deadline);
        if(status)
            set_error(saved);
        else
            status = stopped;
    }
    destroy_central(central);
    if(!status)
        set_error(NULL);
    return status;
}

int64_t __mlang_std_bluetooth_characteristic_count(int64_t handle)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!central)
        return -1;
    pthread_mutex_lock(&central->mutex);
    int64_t count =
        central->connected ? (int64_t)central->characteristic_count : 0;
    pthread_mutex_unlock(&central->mutex);
    return count;
}

static bluez_characteristic_t* characteristic_at(
    bluez_central_t* central,
    int64_t index)
{
    if(!central_ready(central))
        return NULL;
    pthread_mutex_lock(&central->mutex);
    bluez_characteristic_t* characteristic = NULL;
    if(central->connected && index >= 0 &&
       (uint64_t)index < central->characteristic_count)
        characteristic = &central->characteristics[index];
    pthread_mutex_unlock(&central->mutex);
    if(!characteristic)
        set_error("BLE characteristic is unavailable or index is out of range");
    return characteristic;
}

const char* __mlang_std_bluetooth_characteristic_string(
    int64_t handle,
    int64_t index,
    int32_t field)
{
    bluez_characteristic_t* characteristic =
        characteristic_at(central_from_handle(handle), index);
    if(!characteristic)
        return NULL;
    if(field == 0)
        return text_result(characteristic->service);
    if(field == 1)
        return text_result(characteristic->uuid);
    set_error("Invalid BLE characteristic string field");
    return NULL;
}

int64_t __mlang_std_bluetooth_characteristic_properties(
    int64_t handle,
    int64_t index)
{
    bluez_characteristic_t* characteristic =
        characteristic_at(central_from_handle(handle), index);
    return characteristic ? characteristic->properties : -1;
}

static int copy_data(int64_t buffer, const void* data, size_t length)
{
    if(length > INT64_MAX ||
       __mlang_std_bytes_reserve(buffer, (int64_t)length) != 0)
    {
        set_error("BLE receive buffer allocation failed");
        return 0;
    }
    if(length)
        memcpy(__mlang_std_bytes_data(buffer), data, length);
    return __mlang_std_bytes_set_len(buffer, (int64_t)length) == 0;
}

int64_t __mlang_std_bluetooth_read(
    int64_t handle,
    int64_t index,
    int64_t buffer,
    int64_t timeout)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!valid_timeout(timeout))
        return -1;
    if(__mlang_std_bytes_len(buffer) < 0)
    {
        set_error("Invalid BLE receive buffer");
        return -1;
    }

    bluez_characteristic_t* characteristic = characteristic_at(central, index);
    if(!characteristic)
        return -1;
    if(!(characteristic->properties & GATT_READ))
    {
        set_error("BLE characteristic is not readable");
        return -1;
    }
    pthread_mutex_lock(&central->mutex);
    int subscribed = characteristic->subscribed;
    pthread_mutex_unlock(&central->mutex);
    if(subscribed)
    {
        set_error("Unsubscribe from this characteristic before reading");
        return -1;
    }

    BluezVariant* reply = call_method(
        central,
        characteristic->path,
        CHARACTERISTIC_IFACE,
        "ReadValue",
        one_parameter(empty_options()),
        "(ay)",
        now_ms() + timeout,
        1);
    if(!reply)
        return -1;
    BluezVariant* bytes = gio.g_variant_get_child_value(reply, 0);
    size_t length = 0;
    const void* data = gio.g_variant_get_fixed_array(bytes, &length, 1);
    int copied = copy_data(buffer, data, length);
    unref(bytes);
    unref(reply);
    return copied ? (int64_t)length : -1;
}

int64_t __mlang_std_bluetooth_write(
    int64_t handle,
    int64_t index,
    int64_t buffer,
    int32_t with_response,
    int64_t timeout)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!valid_timeout(timeout))
        return -1;
    int64_t length = __mlang_std_bytes_len(buffer);
    if(length < 0)
    {
        set_error("Invalid BLE write buffer");
        return -1;
    }

    bluez_characteristic_t* characteristic = characteristic_at(central, index);
    if(!characteristic)
        return -1;
    int required = with_response ? GATT_WRITE_REQUEST : GATT_WRITE_COMMAND;
    if(!(characteristic->properties & required))
    {
        set_error("BLE characteristic does not support this write type");
        return -1;
    }

    BluezVariant* parameters[] =
        {gio.g_variant_new_fixed_array(
             BLUEZ_TYPE("y"),
             __mlang_std_bytes_data(buffer),
             (size_t)length,
             1),
         string_option("type", with_response ? "request" : "command")};
    int status = call_void(
        central,
        characteristic->path,
        CHARACTERISTIC_IFACE,
        "WriteValue",
        gio.g_variant_new_tuple(parameters, 2),
        now_ms() + timeout,
        1);
    return status < 0 ? -1 : length;
}

int32_t __mlang_std_bluetooth_subscribe(
    int64_t handle,
    int64_t index,
    int32_t enabled,
    int64_t timeout)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!valid_timeout(timeout))
        return -1;
    bluez_characteristic_t* characteristic = characteristic_at(central, index);
    if(!characteristic)
        return -1;
    if(!(characteristic->properties & (GATT_NOTIFY | GATT_INDICATE)))
    {
        set_error(
            "BLE characteristic does not support notifications or indications");
        return -1;
    }

    enabled = enabled != 0;
    pthread_mutex_lock(&central->mutex);
    int previous = characteristic->subscribed;
    // BlueZ can emit a Value update before returning from StartNotify.
    if(enabled)
        characteristic->subscribed = 1;
    pthread_mutex_unlock(&central->mutex);
    if(previous == enabled)
    {
        set_error(NULL);
        return 0;
    }
    int status = call_void(
        central,
        characteristic->path,
        CHARACTERISTIC_IFACE,
        enabled ? "StartNotify" : "StopNotify",
        NULL,
        now_ms() + timeout,
        1);

    pthread_mutex_lock(&central->mutex);
    if(status == 0)
        characteristic->subscribed = central->connected && enabled;
    else if(enabled)
    {
        characteristic->subscribed = 0;
        drop_characteristic_notifications(central, index);
    }
    pthread_mutex_unlock(&central->mutex);
    return status;
}

int64_t __mlang_std_bluetooth_poll(int64_t handle, int64_t buffer)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!central_ready(central) || __mlang_std_bytes_len(buffer) < 0)
    {
        set_error("BLE central unavailable or receive buffer invalid");
        return -2;
    }
    pthread_mutex_lock(&central->mutex);
    int64_t index = -1;
    if(!central->connected)
    {
        set_error("BLE peripheral is disconnected");
        index = -2;
    }
    else if(central->notification_count == 0)
    {
        __mlang_std_bytes_set_len(buffer, 0);
        set_error(NULL);
    }
    else
    {
        bluez_notification_t* item =
            &central->notifications[central->notification_head];
        if(!copy_data(buffer, item->data, item->length))
            index = -2;
        else
        {
            index = item->index;
            free(item->data);
            central->notification_head =
                (central->notification_head + 1) % BLUEZ_NOTIFICATION_CAPACITY;
            --central->notification_count;
            set_error(NULL);
        }
    }
    pthread_mutex_unlock(&central->mutex);
    return index;
}

int64_t __mlang_std_bluetooth_dropped_notifications(int64_t handle)
{
    bluez_central_t* central = central_from_handle(handle);
    if(!central)
        return -1;
    pthread_mutex_lock(&central->mutex);
    int64_t dropped = central->dropped;
    pthread_mutex_unlock(&central->mutex);
    return dropped;
}
