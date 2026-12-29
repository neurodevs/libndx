#pragma once

#include <memory>
#include <functional>
#include <string>
#include <cstdint>
#include <cstddef>

#include "ndx/acquisition_backend.hpp"
#include "ndx/ble_observer_backend.hpp"
#include "ndx/ble_gatt_backend.hpp"
#include "ndx/rfcomm_backend.hpp"
#include "ndx/usb_backend.hpp"

extern "C" {

typedef void (*on_connected_fn)(const char* uuid, const char* name);
typedef void (*on_lost_fn)(void);
typedef void (*on_reconnect_fn)(void);
typedef void (*on_disconnected_fn)(void);
typedef void (*on_data_fn)(const uint8_t* data, size_t len, double timestamp_sec);
typedef void (*on_rssi_fn)(int rssi);
typedef void (*on_discovered_fn)(const char* uuid);
typedef void (*on_scanned_fn)(const char* uuid, const char* name);
typedef void (*on_advertisement_fn)(const char* advertisement_json);

struct CharCallback {
  const char* char_uuid;  // required
  const char* char_name;  // optional, may be NULL
  on_data_fn  callback;
};

char* discover_ble_uuid(const char* name_prefix, on_discovered_fn on_discovered);

char* start_ble_scan(const char* name_prefix, on_scanned_fn on_scanned);
char* stop_ble_scan(const char* name_prefix);

char* create_ble_gatt_backend(const char* config_json);
char* start_ble_gatt_backend(const char* device_uuid, on_connected_fn on_connected, on_lost_fn on_lost, on_reconnect_fn on_reconnect, on_disconnected_fn on_disconnected, const CharCallback* callbacks, size_t num_callbacks);
char* register_ble_gatt_char_callbacks(const char* device_uuid, const CharCallback* callbacks, size_t num_callbacks);
char* write_ble_gatt_char(const char* device_uuid, const char* char_uuid, const char* value);
char* write_ble_gatt_char_bytes(const char* device_uuid, const char* char_uuid, const uint8_t* data, size_t len);
char* start_ble_gatt_rssi_polling(const char* device_uuid, int interval_ms, on_rssi_fn on_rssi);
char* stop_ble_gatt_rssi_polling(const char* device_uuid);
char* stop_ble_gatt_backend(const char* device_uuid);

char* create_ble_observer_backend(const char* config_json);
char* start_ble_observer_backend(const char* device_uuid, on_advertisement_fn on_advertisement);
char* stop_ble_observer_backend(const char* device_uuid);

char* discover_usb_serial_numbers();

char* create_usb_backend(const char* config_json);
char* start_usb_backend(const char* serial_number, void (*on_data)(const uint8_t* data, size_t len, double timestamp_sec));
char* write_usb_backend(const char* serial_number, const char* value);
char* stop_usb_backend(const char* serial_number);

char* discover_rfcomm_addresses(const char* name_prefix);

char* create_rfcomm_backend(const char* config_json);
char* start_rfcomm_backend(const char* address, on_data_fn on_data);
char* write_rfcomm_backend(const char* address, const uint8_t* data, size_t len);
char* stop_rfcomm_backend(const char* address);
char* pump_rfcomm_events();

}

using BleGattFactory = std::function<std::shared_ptr<ndx::BleGattBackend>(const std::string&)>;
using BleObserverFactory = std::function<std::shared_ptr<ndx::BleObserverBackend>(const std::string&)>;
using BleProviderFactory = std::function<std::unique_ptr<ndx::BleProvider>()>;
using UsbFactory = std::function<std::shared_ptr<ndx::UsbBackend>(const std::string&)>;
using RfcommFactory = std::function<std::shared_ptr<ndx::RfcommBackend>(const std::string&, int)>;

#ifdef NDX_TESTING
std::shared_ptr<ndx::BleGattBackend> get_ble_gatt_backend(const std::string& device_uuid);
std::shared_ptr<ndx::BleObserverBackend> get_ble_observer_backend(const std::string& device_uuid);
std::shared_ptr<ndx::UsbBackend> get_usb_backend(const std::string& serial_number);
std::shared_ptr<ndx::RfcommBackend> get_rfcomm_backend(const std::string& address);
void reset_ble_gatt_backends();
void reset_ble_observer_backends();
void reset_ble_scans();
void reset_usb_backends();
void reset_rfcomm_backends();
void set_ble_gatt_factory(BleGattFactory factory);
void set_ble_observer_factory(BleObserverFactory factory);
void set_ble_provider_factory(BleProviderFactory factory);
void set_usb_factory(UsbFactory factory);
void set_rfcomm_factory(RfcommFactory factory);
#endif
