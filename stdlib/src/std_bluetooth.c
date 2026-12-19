#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "std_bytes_internal.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define BLE_THREAD_LOCAL __declspec(thread)
#else
#define BLE_THREAD_LOCAL _Thread_local
#endif

static BLE_THREAD_LOCAL char ble_error[512];

static void set_error(const char* message)
{
    snprintf(ble_error, sizeof(ble_error), "%s", message ? message : "");
}

const char* __mlang_std_bluetooth_last_error(void)
{
    return ble_error;
}

#ifdef __APPLE__

#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>

static BLE_THREAD_LOCAL char ble_text[512];

enum { NOTIFICATION_CAPACITY = 256 };

typedef NS_ENUM(NSInteger, MlangBleOperation) {
    MlangBleNone,
    MlangBleReady,
    MlangBleScan,
    MlangBleConnect,
    MlangBleDisconnect,
    MlangBleRead,
    MlangBleWrite,
    MlangBleSubscribe
};

// CoreBluetooth objects and state are accessed only on this private queue.
// Public calls run on the caller's thread and wait for delegate completion.
@interface MlangBleCentral : NSObject <CBCentralManagerDelegate, CBPeripheralDelegate>
@property(nonatomic, strong) dispatch_queue_t queue;
@property(nonatomic, strong) CBCentralManager* manager;
@property(nonatomic, strong) NSMutableArray<CBPeripheral*>* devices;
@property(nonatomic, strong) NSMutableArray<NSNumber*>* rssi;
@property(nonatomic, strong) NSMutableArray<NSString*>* names;
@property(nonatomic, strong) CBPeripheral* peripheral;
@property(nonatomic, strong) NSMutableArray<CBCharacteristic*>* characteristics;
@property(nonatomic, strong) NSMutableArray<NSArray*>* notifications;
@property(nonatomic, strong) NSString* notificationError;
@property(nonatomic) int64_t dropped;
@property(nonatomic) NSUInteger remainingServices;
@property(nonatomic) MlangBleOperation operation;
@property(nonatomic, strong) dispatch_semaphore_t completion;
@property(nonatomic, strong) NSString* operationError;
@property(nonatomic, strong) CBCharacteristic* pendingCharacteristic;
@property(nonatomic, strong) NSData* value;
@property(nonatomic) BOOL invalidated;
- (dispatch_semaphore_t)begin:(MlangBleOperation)operation;
- (void)complete:(NSString*)error;
- (void)clearConnection;
- (void)invalidate:(NSString*)error;
@end

@implementation MlangBleCentral

- (instancetype)init
{
    self = [super init];
    if(self)
    {
        _queue = dispatch_queue_create("mlang.bluetooth.central", DISPATCH_QUEUE_SERIAL);
        _devices = [NSMutableArray array];
        _rssi = [NSMutableArray array];
        _names = [NSMutableArray array];
        _characteristics = [NSMutableArray array];
        _notifications = [NSMutableArray array];
    }
    return self;
}

- (dispatch_semaphore_t)begin:(MlangBleOperation)operation
{
    self.operation = operation;
    self.operationError = nil;
    self.pendingCharacteristic = nil;
    self.value = nil;
    self.completion = dispatch_semaphore_create(0);
    return self.completion;
}

- (void)complete:(NSString*)error
{
    if(self.operation == MlangBleNone)
        return;
    self.operationError = error;
    self.operation = MlangBleNone;
    self.pendingCharacteristic = nil;
    dispatch_semaphore_signal(self.completion);
}

- (void)clearConnection
{
    self.peripheral.delegate = nil;
    self.peripheral = nil;
    [self.characteristics removeAllObjects];
    [self.notifications removeAllObjects];
    self.notificationError = nil;
    self.remainingServices = 0;
}

- (void)invalidate:(NSString*)error
{
    self.invalidated = YES;
    [self.manager stopScan];
    if(self.peripheral)
        [self.manager cancelPeripheralConnection:self.peripheral];
    [self clearConnection];
    self.manager.delegate = nil;
    self.manager = nil;
    [self complete:error];
}

- (void)centralManagerDidUpdateState:(CBCentralManager*)central
{
    switch(central.state)
    {
        case CBManagerStatePoweredOn:
            if(self.operation == MlangBleReady)
                [self complete:nil];
            return;
        case CBManagerStateUnknown:
        case CBManagerStateResetting:
            if(self.operation == MlangBleReady)
                return;
            [self invalidate:@"Bluetooth adapter is resetting"];
            return;
        case CBManagerStatePoweredOff:
            [self invalidate:@"Bluetooth adapter is powered off"];
            return;
        case CBManagerStateUnauthorized:
            [self invalidate:@"Bluetooth access is unauthorized"];
            return;
        case CBManagerStateUnsupported:
            [self invalidate:@"Bluetooth Low Energy is unsupported"];
            return;
        default:
            [self invalidate:@"Bluetooth adapter is unavailable"];
            return;
    }
}

- (void)centralManager:(CBCentralManager*)central
 didDiscoverPeripheral:(CBPeripheral*)peripheral
     advertisementData:(NSDictionary<NSString*, id>*)advertisementData
                  RSSI:(NSNumber*)RSSI
{
    (void)central;
    if(self.operation != MlangBleScan)
        return;
    NSUInteger index = [self.devices indexOfObject:peripheral];
    NSString* name = advertisementData[CBAdvertisementDataLocalNameKey] ?: peripheral.name ?: @"";
    if(index == NSNotFound)
    {
        [self.devices addObject:peripheral];
        [self.rssi addObject:RSSI];
        [self.names addObject:name];
    }
    else
    {
        self.rssi[index] = RSSI;
        if(name.length)
            self.names[index] = name;
    }
}

- (void)centralManager:(CBCentralManager*)central didConnectPeripheral:(CBPeripheral*)peripheral
{
    (void)central;
    if(self.peripheral != peripheral || self.operation != MlangBleConnect)
        return;
    peripheral.delegate = self;
    [peripheral discoverServices:nil];
}

- (void)centralManager:(CBCentralManager*)central
 didFailToConnectPeripheral:(CBPeripheral*)peripheral error:(NSError*)error
{
    (void)central;
    if(self.peripheral != peripheral)
        return;
    [self clearConnection];
    [self complete:error.localizedDescription ?: @"BLE connection failed"];
}

- (void)centralManager:(CBCentralManager*)central
 didDisconnectPeripheral:(CBPeripheral*)peripheral error:(NSError*)error
{
    (void)central;
    if(self.peripheral != peripheral)
        return;
    BOOL requested = self.operation == MlangBleDisconnect;
    [self clearConnection];
    [self complete:error.localizedDescription ?: (requested ? nil : @"BLE peripheral disconnected")];
}

- (void)peripheral:(CBPeripheral*)peripheral didDiscoverServices:(NSError*)error
{
    if(self.peripheral != peripheral || self.operation != MlangBleConnect)
        return;
    if(error)
    {
        [self invalidate:error.localizedDescription];
        return;
    }
    self.remainingServices = peripheral.services.count;
    if(self.remainingServices == 0)
    {
        [self complete:nil];
        return;
    }
    for(CBService* service in peripheral.services)
        [peripheral discoverCharacteristics:nil forService:service];
}

- (void)peripheral:(CBPeripheral*)peripheral
 didDiscoverCharacteristicsForService:(CBService*)service error:(NSError*)error
{
    if(self.peripheral != peripheral || self.operation != MlangBleConnect)
        return;
    if(error)
    {
        [self invalidate:error.localizedDescription];
        return;
    }
    if(service.characteristics)
        [self.characteristics addObjectsFromArray:service.characteristics];
    if(--self.remainingServices == 0)
        [self complete:nil];
}

- (void)peripheral:(CBPeripheral*)peripheral didModifyServices:(NSArray<CBService*>*)services
{
    (void)services;
    if(self.peripheral == peripheral)
        [self invalidate:@"BLE services changed; reopen and rediscover the peripheral"];
}

- (void)peripheral:(CBPeripheral*)peripheral
 didUpdateValueForCharacteristic:(CBCharacteristic*)characteristic error:(NSError*)error
{
    if(self.peripheral != peripheral)
        return;
    if(self.operation == MlangBleRead && self.pendingCharacteristic == characteristic)
    {
        if(!error)
            self.value = [characteristic.value copy] ?: [NSData data];
        [self complete:error.localizedDescription];
        return;
    }
    if(!characteristic.isNotifying)
        return;
    if(error)
    {
        self.notificationError = error.localizedDescription;
        return;
    }
    NSUInteger index = [self.characteristics indexOfObjectIdenticalTo:characteristic];
    if(index == NSNotFound)
        return;
    if(self.notifications.count >= NOTIFICATION_CAPACITY)
    {
        if(self.dropped < INT64_MAX)
            ++self.dropped;
        return;
    }
    [self.notifications addObject:@[@(index), [characteristic.value copy] ?: [NSData data]]];
}

- (void)peripheral:(CBPeripheral*)peripheral
 didWriteValueForCharacteristic:(CBCharacteristic*)characteristic error:(NSError*)error
{
    if(self.peripheral == peripheral && self.operation == MlangBleWrite &&
       self.pendingCharacteristic == characteristic)
        [self complete:error.localizedDescription];
}

- (void)peripheral:(CBPeripheral*)peripheral
 didUpdateNotificationStateForCharacteristic:(CBCharacteristic*)characteristic error:(NSError*)error
{
    if(self.peripheral == peripheral && self.operation == MlangBleSubscribe &&
       self.pendingCharacteristic == characteristic)
        [self complete:error.localizedDescription];
}

@end

const char* __mlang_std_bluetooth_backend_name(void)
{
    return "corebluetooth-ble";
}

static MlangBleCentral* central_from_handle(int64_t handle)
{
    if(!handle)
    {
        set_error("Invalid BLE central");
        return nil;
    }
    return (__bridge MlangBleCentral*)(void*)(intptr_t)handle;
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

// A timeout on GATT or connection operations invalidates the central so a
// delayed delegate callback can never complete a subsequent operation.
static int wait_for_operation(MlangBleCentral* central, dispatch_semaphore_t completion,
                              int64_t timeout, BOOL scan)
{
    long timed_out = dispatch_semaphore_wait(completion,
        dispatch_time(DISPATCH_TIME_NOW, timeout * NSEC_PER_MSEC));
    __block NSString* error;
    dispatch_sync(central.queue, ^{
        if(timed_out && central.operation != MlangBleNone)
        {
            if(scan)
            {
                [central.manager stopScan];
                [central complete:nil];
            }
            else
                [central invalidate:@"BLE operation timed out; reopen the central"];
        }
        error = central.operationError;
    });
    set_error(error.UTF8String);
    return error ? -1 : 0;
}

static NSString* ready_error(MlangBleCentral* central)
{
    if(central.invalidated || central.manager.state != CBManagerStatePoweredOn)
        return @"BLE central unavailable; reopen it";
    if(central.operation != MlangBleNone)
        return @"BLE central already has an outstanding operation";
    return nil;
}

static int run_operation(MlangBleCentral* central, int64_t timeout,
                         MlangBleOperation operation, NSString* (^start)(void))
{
    if(!central || !valid_timeout(timeout))
        return -1;
    __block NSString* error;
    __block dispatch_semaphore_t completion;
    dispatch_sync(central.queue, ^{
        error = ready_error(central);
        if(error)
            return;
        completion = [central begin:operation];
        error = start();
        if(error)
            [central complete:error];
    });
    if(!completion)
    {
        set_error(error.UTF8String);
        return -1;
    }
    return wait_for_operation(central, completion, timeout, operation == MlangBleScan);
}

int64_t __mlang_std_bluetooth_open(int64_t timeout)
{
    if(!valid_timeout(timeout))
        return 0;
    @autoreleasepool
    {
        MlangBleCentral* central = [[MlangBleCentral alloc] init];
        __block dispatch_semaphore_t completion;
        dispatch_sync(central.queue, ^{
            completion = [central begin:MlangBleReady];
            central.manager = [[CBCentralManager alloc] initWithDelegate:central queue:central.queue
                options:@{CBCentralManagerOptionShowPowerAlertKey: @NO}];
        });
        if(wait_for_operation(central, completion, timeout, NO) != 0)
            return 0;
        return (int64_t)(intptr_t)(__bridge_retained void*)central;
    }
}

int32_t __mlang_std_bluetooth_close(int64_t handle)
{
    if(!handle)
    {
        set_error("Invalid BLE central");
        return -1;
    }
    @autoreleasepool
    {
        MlangBleCentral* central = (__bridge_transfer MlangBleCentral*)(void*)(intptr_t)handle;
        dispatch_sync(central.queue, ^{
            [central invalidate:@"BLE central closed"];
        });
    }
    set_error(NULL);
    return 0;
}

int32_t __mlang_std_bluetooth_scan(int64_t handle, int64_t duration)
{
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        return run_operation(central, duration, MlangBleScan, ^NSString*{
            if(central.peripheral)
                return @"Disconnect before starting another BLE scan";
            [central.devices removeAllObjects];
            [central.rssi removeAllObjects];
            [central.names removeAllObjects];
            [central.manager scanForPeripheralsWithServices:nil
                options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @NO}];
            return nil;
        });
    }
}

int64_t __mlang_std_bluetooth_device_count(int64_t handle)
{
    MlangBleCentral* central = central_from_handle(handle);
    if(!central)
        return -1;
    __block int64_t count;
    dispatch_sync(central.queue, ^{ count = (int64_t)central.devices.count; });
    return count;
}

static const char* text_result(NSString* value, const char* error)
{
    if(!value)
    {
        set_error(error);
        return NULL;
    }
    set_error(NULL);
    snprintf(ble_text, sizeof(ble_text), "%s", value.UTF8String ?: "");
    return ble_text;
}

const char* __mlang_std_bluetooth_device_string(int64_t handle, int64_t index, int32_t field)
{
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        if(!central)
            return NULL;
        __block NSString* value;
        dispatch_sync(central.queue, ^{
            if(index < 0 || (uint64_t)index >= central.devices.count)
                return;
            if(field == 0)
                value = central.devices[(NSUInteger)index].identifier.UUIDString;
            else if(field == 1)
                value = central.names[(NSUInteger)index];
        });
        return text_result(value, "BLE device index or field out of range");
    }
}

int32_t __mlang_std_bluetooth_device_rssi(int64_t handle, int64_t index)
{
    MlangBleCentral* central = central_from_handle(handle);
    if(!central)
        return INT32_MIN;
    __block NSNumber* value;
    dispatch_sync(central.queue, ^{
        if(index >= 0 && (uint64_t)index < central.rssi.count)
            value = central.rssi[(NSUInteger)index];
    });
    if(!value)
    {
        set_error("BLE device index out of range");
        return INT32_MIN;
    }
    set_error(NULL);
    return value.intValue;
}

int32_t __mlang_std_bluetooth_connect(int64_t handle, int64_t index, int64_t timeout)
{
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        return run_operation(central, timeout, MlangBleConnect, ^NSString*{
            if(central.peripheral)
                return @"Disconnect the current BLE peripheral first";
            if(index < 0 || (uint64_t)index >= central.devices.count)
                return @"BLE device index out of range";
            central.peripheral = central.devices[(NSUInteger)index];
            [central.characteristics removeAllObjects];
            [central.notifications removeAllObjects];
            central.dropped = 0;
            [central.manager connectPeripheral:central.peripheral options:nil];
            return nil;
        });
    }
}

int32_t __mlang_std_bluetooth_disconnect(int64_t handle, int64_t timeout)
{
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        return run_operation(central, timeout, MlangBleDisconnect, ^NSString*{
            if(!central.peripheral || central.peripheral.state == CBPeripheralStateDisconnected)
            {
                [central clearConnection];
                [central complete:nil];
            }
            else
                [central.manager cancelPeripheralConnection:central.peripheral];
            return nil;
        });
    }
}

int32_t __mlang_std_bluetooth_connected(int64_t handle)
{
    MlangBleCentral* central = central_from_handle(handle);
    if(!central)
        return 0;
    __block BOOL connected;
    dispatch_sync(central.queue, ^{
        connected = central.peripheral && central.peripheral.state == CBPeripheralStateConnected &&
                    !central.invalidated && central.operation != MlangBleConnect;
    });
    return connected ? 1 : 0;
}

static CBCharacteristic* characteristic_at(MlangBleCentral* central, int64_t index)
{
    if(!central.peripheral || central.peripheral.state != CBPeripheralStateConnected ||
       index < 0 || (uint64_t)index >= central.characteristics.count)
        return nil;
    return central.characteristics[(NSUInteger)index];
}

int64_t __mlang_std_bluetooth_characteristic_count(int64_t handle)
{
    MlangBleCentral* central = central_from_handle(handle);
    if(!central)
        return -1;
    __block int64_t count;
    dispatch_sync(central.queue, ^{ count = (int64_t)central.characteristics.count; });
    return count;
}

const char* __mlang_std_bluetooth_characteristic_string(int64_t handle, int64_t index, int32_t field)
{
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        if(!central)
            return NULL;
        __block NSString* value;
        dispatch_sync(central.queue, ^{
            CBCharacteristic* characteristic = characteristic_at(central, index);
            if(field == 0)
                value = characteristic.service.UUID.UUIDString;
            else if(field == 1)
                value = characteristic.UUID.UUIDString;
        });
        return text_result(value, "BLE characteristic index or field out of range");
    }
}

int64_t __mlang_std_bluetooth_characteristic_properties(int64_t handle, int64_t index)
{
    MlangBleCentral* central = central_from_handle(handle);
    if(!central)
        return -1;
    __block int64_t properties = -1;
    dispatch_sync(central.queue, ^{
        CBCharacteristic* characteristic = characteristic_at(central, index);
        if(characteristic)
            properties = (int64_t)characteristic.properties;
    });
    set_error(properties < 0 ? "BLE characteristic index out of range" : NULL);
    return properties;
}

static int copy_data(int64_t buffer, NSData* value)
{
    if(!value || value.length > INT64_MAX ||
       __mlang_std_bytes_reserve(buffer, (int64_t)value.length) != 0)
        return 0;
    if(value.length)
        memcpy(__mlang_std_bytes_data(buffer), value.bytes, value.length);
    return __mlang_std_bytes_set_len(buffer, (int64_t)value.length) == 0;
}

int64_t __mlang_std_bluetooth_read(int64_t handle, int64_t index, int64_t buffer, int64_t timeout)
{
    if(__mlang_std_bytes_len(buffer) < 0)
    {
        set_error("Invalid BLE receive buffer");
        return -1;
    }
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        int status = run_operation(central, timeout, MlangBleRead, ^NSString*{
            CBCharacteristic* characteristic = characteristic_at(central, index);
            if(!characteristic || !(characteristic.properties & CBCharacteristicPropertyRead))
                return @"BLE characteristic is unavailable or not readable";
            if(characteristic.isNotifying)
                return @"Unsubscribe from this characteristic before reading";
            central.pendingCharacteristic = characteristic;
            [central.peripheral readValueForCharacteristic:characteristic];
            return nil;
        });
        if(status < 0)
            return -1;
        __block NSData* value;
        dispatch_sync(central.queue, ^{ value = central.value; });
        if(!copy_data(buffer, value))
        {
            set_error("BLE receive buffer allocation failed");
            return -1;
        }
        return (int64_t)value.length;
    }
}

int64_t __mlang_std_bluetooth_write(int64_t handle, int64_t index, int64_t buffer,
                                  int32_t with_response, int64_t timeout)
{
    int64_t length = __mlang_std_bytes_len(buffer);
    if(length < 0)
    {
        set_error("Invalid BLE write buffer");
        return -1;
    }
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        int status = run_operation(central, timeout, MlangBleWrite, ^NSString*{
            CBCharacteristic* characteristic = characteristic_at(central, index);
            CBCharacteristicProperties required = with_response
                ? CBCharacteristicPropertyWrite : CBCharacteristicPropertyWriteWithoutResponse;
            CBCharacteristicWriteType type = with_response
                ? CBCharacteristicWriteWithResponse : CBCharacteristicWriteWithoutResponse;
            if(!characteristic || !(characteristic.properties & required))
                return @"BLE characteristic is unavailable or does not support this write type";
            if((uint64_t)length > [central.peripheral maximumWriteValueLengthForType:type])
                return @"BLE write exceeds the maximum characteristic write length";
            if(!with_response && !central.peripheral.canSendWriteWithoutResponse)
                return @"BLE write queue is full; retry when ready";
            NSData* data = [NSData dataWithBytes:__mlang_std_bytes_data(buffer)
                                         length:(NSUInteger)length];
            central.pendingCharacteristic = characteristic;
            [central.peripheral writeValue:data forCharacteristic:characteristic type:type];
            if(!with_response)
                [central complete:nil];
            return nil;
        });
        return status < 0 ? -1 : length;
    }
}

int32_t __mlang_std_bluetooth_subscribe(int64_t handle, int64_t index, int32_t enabled,
                                      int64_t timeout)
{
    @autoreleasepool
    {
        MlangBleCentral* central = central_from_handle(handle);
        return run_operation(central, timeout, MlangBleSubscribe, ^NSString*{
            CBCharacteristic* characteristic = characteristic_at(central, index);
            if(!characteristic || !(characteristic.properties &
                (CBCharacteristicPropertyNotify | CBCharacteristicPropertyIndicate)))
                return @"BLE characteristic does not support notifications or indications";
            if(characteristic.isNotifying == (enabled != 0))
            {
                [central complete:nil];
                return nil;
            }
            central.pendingCharacteristic = characteristic;
            [central.peripheral setNotifyValue:(enabled != 0) forCharacteristic:characteristic];
            return nil;
        });
    }
}

// Return characteristic index, -1 for no notification, or -2 on failure.
int64_t __mlang_std_bluetooth_poll(int64_t handle, int64_t buffer)
{
    MlangBleCentral* central = central_from_handle(handle);
    if(!central || __mlang_std_bytes_len(buffer) < 0)
    {
        set_error("Invalid BLE central or receive buffer");
        return -2;
    }
    @autoreleasepool
    {
        __block int64_t index = -1;
        __block NSString* error;
        dispatch_sync(central.queue, ^{
            if(!central.peripheral || central.peripheral.state != CBPeripheralStateConnected)
            {
                error = @"BLE peripheral is disconnected";
                return;
            }
            if(central.notificationError)
            {
                error = central.notificationError;
                central.notificationError = nil;
                return;
            }
            NSArray* notification = central.notifications.firstObject;
            if(!notification)
            {
                __mlang_std_bytes_set_len(buffer, 0);
                return;
            }
            if(!copy_data(buffer, notification[1]))
            {
                error = @"BLE notification buffer allocation failed";
                return;
            }
            index = [notification[0] longLongValue];
            [central.notifications removeObjectAtIndex:0];
        });
        set_error(error.UTF8String);
        return error ? -2 : index;
    }
}

int64_t __mlang_std_bluetooth_dropped_notifications(int64_t handle)
{
    MlangBleCentral* central = central_from_handle(handle);
    if(!central)
        return -1;
    __block int64_t dropped;
    dispatch_sync(central.queue, ^{ dropped = central.dropped; });
    return dropped;
}

#elif defined(__linux__)

#include "std_bluetooth_linux.inc"

#else

// Keep the same native ABI on other targets so programs can import the module
// and receive a runtime capability error without a CoreBluetooth dependency.
const char* __mlang_std_bluetooth_backend_name(void)
{
    return "unsupported";
}

static void unsupported(void)
{
    set_error("Bluetooth Low Energy backend is unavailable on this platform");
}

#define BLE_UNSUPPORTED(type, name, params, value) \
    type __mlang_std_bluetooth_##name params { unsupported(); return value; }

BLE_UNSUPPORTED(int64_t, open, (int64_t timeout), 0)
BLE_UNSUPPORTED(int32_t, close, (int64_t handle), -1)
BLE_UNSUPPORTED(int32_t, scan, (int64_t handle, int64_t duration), -1)
BLE_UNSUPPORTED(int64_t, device_count, (int64_t handle), -1)
BLE_UNSUPPORTED(const char*, device_string, (int64_t handle, int64_t index, int32_t field), NULL)
BLE_UNSUPPORTED(int32_t, device_rssi, (int64_t handle, int64_t index), INT32_MIN)
BLE_UNSUPPORTED(int32_t, connect, (int64_t handle, int64_t index, int64_t timeout), -1)
BLE_UNSUPPORTED(int32_t, disconnect, (int64_t handle, int64_t timeout), -1)
BLE_UNSUPPORTED(int32_t, connected, (int64_t handle), 0)
BLE_UNSUPPORTED(int64_t, characteristic_count, (int64_t handle), -1)
BLE_UNSUPPORTED(const char*, characteristic_string, (int64_t handle, int64_t index, int32_t field), NULL)
BLE_UNSUPPORTED(int64_t, characteristic_properties, (int64_t handle, int64_t index), -1)
BLE_UNSUPPORTED(int64_t, read, (int64_t handle, int64_t index, int64_t buffer, int64_t timeout), -1)
BLE_UNSUPPORTED(int64_t, write, (int64_t handle, int64_t index, int64_t buffer,
                                int32_t with_response, int64_t timeout), -1)
BLE_UNSUPPORTED(int32_t, subscribe, (int64_t handle, int64_t index, int32_t enabled, int64_t timeout), -1)
BLE_UNSUPPORTED(int64_t, poll, (int64_t handle, int64_t buffer), -2)
BLE_UNSUPPORTED(int64_t, dropped_notifications, (int64_t handle), -1)

#undef BLE_UNSUPPORTED
#endif
