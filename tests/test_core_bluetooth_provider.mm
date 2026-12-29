#include <catch2/catch_all.hpp>

// Compiles the provider into this test under other names, so its CoreBluetooth
// handlers can be driven directly without clashing with the ones in libndx.
#define CoreBluetoothProvider TestedCoreBluetoothProvider
#define CoreBluetoothDelegate TestedCoreBluetoothDelegate
#define create_ble_provider create_tested_ble_provider
#include "../src/platform/macos/core_bluetooth_provider.mm"

@interface FakeCharacteristic : NSObject
@property (nonatomic, strong) CBUUID* UUID;
@property (nonatomic) CBCharacteristicProperties properties;
@end

@implementation FakeCharacteristic
@end

@interface FakeService : NSObject
@property (nonatomic, strong) NSArray* characteristics;
@end

@implementation FakeService
@end

@interface FakePeripheral : NSObject
@property (nonatomic, strong) NSMutableArray<NSString*>* notifiedUuids;
@property (nonatomic, strong) NSMutableArray<NSNumber*>* writeTypes;
@end

@implementation FakePeripheral
- (instancetype)init {
  self = [super init];
  _notifiedUuids = [NSMutableArray array];
  _writeTypes = [NSMutableArray array];
  return self;
}

- (void)setNotifyValue:(BOOL)enabled forCharacteristic:(FakeCharacteristic*)characteristic {
  if (enabled) [self.notifiedUuids addObject:characteristic.UUID.UUIDString];
}

- (void)writeValue:(NSData*)data forCharacteristic:(FakeCharacteristic*)characteristic type:(CBCharacteristicWriteType)type {
  [self.writeTypes addObject:@(type)];
}
@end

namespace {

const std::string HEART_RATE = "2A37";
const std::string PRIVATE_CHAR = "FB005C51-02E7-F387-1CAD-8ACD2D8DF0C8";
const std::string CONTROL_POINT = "FB005C81-02E7-F387-1CAD-8ACD2D8DF0C8";
const std::string WRITE_ONLY = "FB005C53-02E7-F387-1CAD-8ACD2D8DF0C8";

class SpyCoreBluetoothProvider : public ndx::CoreBluetoothProvider {
public:
  void connect_with_callbacks(FakePeripheral* peripheral, const std::vector<std::string>& uuids) {
    run_on_ble_queue(^{
      delegate_.peripheral = (CBPeripheral*)(id)peripheral;
    });
    add_callbacks(uuids);
  }

  void discover_characteristics(FakePeripheral* peripheral) {
    FakeService* service = [FakeService new];
    service.characteristics = @[
      make_characteristic(HEART_RATE, CBCharacteristicPropertyNotify),
      make_characteristic(PRIVATE_CHAR, CBCharacteristicPropertyNotify),
      make_characteristic(CONTROL_POINT, CBCharacteristicPropertyWrite | CBCharacteristicPropertyIndicate),
      make_characteristic(WRITE_ONLY, CBCharacteristicPropertyWrite | CBCharacteristicPropertyWriteWithoutResponse),
    ];
    run_on_ble_queue(^{
      onDiscoveredCharacteristics((CBPeripheral*)(id)peripheral, (CBService*)(id)service);
    });
  }

  void lose_connection(FakePeripheral* peripheral) {
    run_on_ble_queue(^{
      onDisconnectedPeripheral((CBPeripheral*)(id)peripheral);
    });
  }

  void add_callbacks(const std::vector<std::string>& uuids) {
    ndx::CharCallbacks callbacks;
    for (auto& uuid : uuids) callbacks.push_back({uuid, std::nullopt, [](const ndx::Packet&) {}});
    add_char_callbacks(std::move(callbacks));
    run_on_ble_queue(^{});
  }

  void write(const std::string& uuid) {
    const uint8_t data[] = {0x02, 0x00};
    write_characteristic(uuid, data, sizeof(data));
    run_on_ble_queue(^{});
  }

private:
  void run_on_ble_queue(dispatch_block_t block) {
    dispatch_sync(ble_queue_, block);
  }

  static FakeCharacteristic* make_characteristic(const std::string& uuid, CBCharacteristicProperties properties) {
    FakeCharacteristic* characteristic = [FakeCharacteristic new];
    characteristic.UUID = [CBUUID UUIDWithString:[NSString stringWithUTF8String:uuid.c_str()]];
    characteristic.properties = properties;
    return characteristic;
  }
};

std::vector<std::string> notified_uuids(FakePeripheral* peripheral) {
  std::vector<std::string> uuids;
  for (NSString* uuid in peripheral.notifiedUuids) uuids.push_back(uuid.UTF8String);
  return uuids;
}

using Uuids = std::vector<std::string>;

}

TEST_CASE("CoreBluetoothProvider only subscribes to characteristics with a callback") {
  FakePeripheral* peripheral = [FakePeripheral new];
  SpyCoreBluetoothProvider provider;

  provider.connect_with_callbacks(peripheral, {HEART_RATE});
  provider.discover_characteristics(peripheral);

  REQUIRE(notified_uuids(peripheral) == Uuids{HEART_RATE});
}

TEST_CASE("CoreBluetoothProvider subscribes to callbacks added after discovery") {
  FakePeripheral* peripheral = [FakePeripheral new];
  SpyCoreBluetoothProvider provider;

  provider.connect_with_callbacks(peripheral, {});
  provider.discover_characteristics(peripheral);
  provider.add_callbacks({HEART_RATE});

  REQUIRE(notified_uuids(peripheral) == Uuids{HEART_RATE});
}

TEST_CASE("CoreBluetoothProvider does not subscribe to characteristics that cannot notify") {
  FakePeripheral* peripheral = [FakePeripheral new];
  SpyCoreBluetoothProvider provider;

  provider.connect_with_callbacks(peripheral, {WRITE_ONLY});
  provider.discover_characteristics(peripheral);
  provider.add_callbacks({WRITE_ONLY});

  REQUIRE(notified_uuids(peripheral).empty());
}

TEST_CASE("CoreBluetoothProvider subscribes again once reconnected, including to added callbacks") {
  FakePeripheral* peripheral = [FakePeripheral new];
  SpyCoreBluetoothProvider provider;

  provider.connect_with_callbacks(peripheral, {});
  provider.discover_characteristics(peripheral);
  provider.add_callbacks({HEART_RATE});
  provider.lose_connection(peripheral);
  [peripheral.notifiedUuids removeAllObjects];
  provider.discover_characteristics(peripheral);

  REQUIRE(notified_uuids(peripheral) == Uuids{HEART_RATE});
}

TEST_CASE("CoreBluetoothProvider subscribes to characteristics that indicate") {
  FakePeripheral* peripheral = [FakePeripheral new];
  SpyCoreBluetoothProvider provider;

  provider.connect_with_callbacks(peripheral, {CONTROL_POINT});
  provider.discover_characteristics(peripheral);

  REQUIRE(notified_uuids(peripheral) == Uuids{CONTROL_POINT});
}

TEST_CASE("CoreBluetoothProvider writes with a response only if the characteristic requires one") {
  FakePeripheral* peripheral = [FakePeripheral new];
  SpyCoreBluetoothProvider provider;

  provider.connect_with_callbacks(peripheral, {});
  provider.discover_characteristics(peripheral);
  provider.write(CONTROL_POINT);
  provider.write(WRITE_ONLY);

  REQUIRE([peripheral.writeTypes isEqualToArray:@[
    @(CBCharacteristicWriteWithResponse),
    @(CBCharacteristicWriteWithoutResponse),
  ]]);
}
