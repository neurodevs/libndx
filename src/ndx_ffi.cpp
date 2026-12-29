#include <cstring>
#include <cstdint>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <nlohmann/json.hpp>

#include "ndx/ndx_ffi.hpp"
#include "ndx/ndx_ffi_impl.hpp"
#include "ndx/acquisition_backend.hpp"
#include "ndx/ble_gatt_backend.hpp"
#include "ndx/ble_provider.hpp"
#include "ndx/rfcomm_backend.hpp"
#include "ndx/rfcomm_provider.hpp"
#include "ndx/usb_backend.hpp"
#include "ndx/usb_provider.hpp"

static std::unordered_map<std::string, std::shared_ptr<ndx::BleGattBackend>> g_ble_gatt_backends;

static std::mutex g_stopped_ble_gatt_backends_mutex;
static std::unordered_map<ndx::BleGattBackend*, std::shared_ptr<ndx::BleGattBackend>> g_stopped_ble_gatt_backends;
static std::unordered_map<std::string, std::shared_ptr<ndx::BleObserverBackend>> g_ble_observer_backends;
static std::unordered_map<std::string, std::unique_ptr<ndx::BleProvider>> g_ble_scanners;

struct BleScan {
    std::unique_ptr<ndx::BleProvider> provider;
    bool is_scanning = false;
};

static std::unordered_map<std::string, BleScan> g_ble_scans;

static std::unordered_map<std::string, std::shared_ptr<ndx::UsbBackend>> g_usb_backends;

static std::unordered_map<std::string, std::shared_ptr<ndx::RfcommBackend>> g_rfcomm_backends;

static BleGattFactory g_ble_gatt_factory = [](const std::string& device_uuid) {
    return std::make_shared<ndx::BleGattBackend>(device_uuid, ndx::create_ble_provider());
};

static BleObserverFactory g_ble_observer_factory = [](const std::string& device_uuid) {
    return std::make_shared<ndx::BleObserverBackend>(device_uuid, ndx::create_ble_provider());
};

static BleProviderFactory g_ble_provider_factory = []() {
    return ndx::create_ble_provider();
};

template <typename Backend>
static void release_without_blocking_caller(std::shared_ptr<Backend> backend) {
    std::thread([backend = std::move(backend)]() mutable { backend.reset(); }).detach();
}

static void close_without_blocking_caller(std::shared_ptr<ndx::UsbBackend> backend) {
    std::thread([backend = std::move(backend)] { backend->close(); }).detach();
}

static void release_stopped_ble_gatt_backend(ndx::BleGattBackend* backend) {
    std::shared_ptr<ndx::BleGattBackend> released;
    {
        std::lock_guard<std::mutex> lock(g_stopped_ble_gatt_backends_mutex);
        auto it = g_stopped_ble_gatt_backends.find(backend);
        if (it == g_stopped_ble_gatt_backends.end()) return;
        released = std::move(it->second);
        g_stopped_ble_gatt_backends.erase(it);
    }
    release_without_blocking_caller(std::move(released));
}

std::shared_ptr<ndx::BleGattBackend> get_ble_gatt_backend(const std::string& device_uuid) {
    auto it = g_ble_gatt_backends.find(device_uuid);
    return it != g_ble_gatt_backends.end() ? it->second : nullptr;
}

std::shared_ptr<ndx::BleObserverBackend> get_ble_observer_backend(const std::string& device_uuid) {
    auto it = g_ble_observer_backends.find(device_uuid);
    return it != g_ble_observer_backends.end() ? it->second : nullptr;
}

static bool is_ble_gatt_registered(const std::string& device_uuid) {
    return g_ble_gatt_backends.count(device_uuid) > 0;
}

static bool is_ble_observer_registered(const std::string& device_uuid) {
    return g_ble_observer_backends.count(device_uuid) > 0;
}

static UsbFactory g_usb_factory = [](const std::string& serial_number) {
    return std::make_shared<ndx::UsbBackend>(serial_number, ndx::create_usb_provider());
};

std::shared_ptr<ndx::UsbBackend> get_usb_backend(const std::string& serial_number) {
    auto it = g_usb_backends.find(serial_number);
    return it != g_usb_backends.end() ? it->second : nullptr;
}

static bool is_usb_registered(const std::string& serial_number) {
    return g_usb_backends.count(serial_number) > 0;
}

static RfcommFactory g_rfcomm_factory = [](const std::string& address, int port) {
    return std::make_shared<ndx::RfcommBackend>(address, port, ndx::create_rfcomm_provider());
};

std::shared_ptr<ndx::RfcommBackend> get_rfcomm_backend(const std::string& address) {
    auto it = g_rfcomm_backends.find(address);
    return it != g_rfcomm_backends.end() ? it->second : nullptr;
}

static bool is_rfcomm_registered(const std::string& address) {
    return g_rfcomm_backends.count(address) > 0;
}

extern "C" char* discover_ble_uuid(const char* name_prefix, on_discovered_fn on_discovered) {
    return try_to_run([&] {
        std::string prefix = name_prefix;
        auto provider = g_ble_provider_factory();
        auto* prov = provider.get();
        g_ble_scanners[prefix] = std::move(provider);
        prov->discover_ble_uuid(prefix, [prefix, on_discovered](const std::string& uuid) {
            auto it = g_ble_scanners.find(prefix);
            if (it != g_ble_scanners.end()) {
                g_ble_scanners[uuid] = std::move(it->second);
                g_ble_scanners.erase(prefix);
            }
            if (on_discovered) on_discovered(uuid.c_str());
        });
        return to_ffi_result({{"status", 200}});
    });
}

static void stop_scanning(BleScan& scan) {
    if (!scan.is_scanning) return;

    scan.provider->stop_ble_scan();
    scan.is_scanning = false;
}

extern "C" char* start_ble_scan(const char* name_prefix, on_scanned_fn on_scanned) {
    return try_to_run([&] {
        std::string prefix = name_prefix;
        auto& scan = g_ble_scans[prefix];

        if (scan.provider) {
            stop_scanning(scan);
        } else {
            scan.provider = g_ble_provider_factory();
        }

        scan.provider->start_ble_scan(prefix, [on_scanned](const std::string& uuid, const std::string& name) {
            if (on_scanned) on_scanned(uuid.c_str(), name.c_str());
        });
        scan.is_scanning = true;

        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* stop_ble_scan(const char* name_prefix) {
    return try_to_run([&] {
        auto it = g_ble_scans.find(name_prefix);
        if (it == g_ble_scans.end()) return to_ffi_result(BACKEND_NOT_FOUND);

        stop_scanning(it->second);
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* create_ble_gatt_backend(const char* config_json) {
    return try_to_run([&] {
        auto j = nlohmann::json::parse(config_json, nullptr, false);

        if (j.is_discarded()) {
            return to_ffi_result({{"status", 400}, {"error", "malformed JSON"}});
        }

        if (!j.contains("uuid") || !j["uuid"].is_string()) {
            return to_ffi_result({{"status", 400}, {"error", "missing uuid"}});
        }

        std::string uuid = j["uuid"].get<std::string>();

        if (!is_valid_uuid(uuid)) {
            return to_ffi_result({{"status", 400}, {"error", "invalid uuid"}});
        }

        if (is_ble_gatt_registered(uuid)) {
            return to_ffi_result({{"status", 400}, {"error", "uuid already registered"}});
        }

        auto sit = g_ble_scanners.find(uuid);
        
        if (sit != g_ble_scanners.end()) {
            g_ble_gatt_backends[uuid] = std::make_shared<ndx::BleGattBackend>(uuid, std::move(sit->second));
            g_ble_scanners.erase(sit);
        } else {
            g_ble_gatt_backends[uuid] = g_ble_gatt_factory(uuid);
        }
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* start_ble_gatt_backend(const char* device_uuid, on_connected_fn on_connected, on_lost_fn on_lost, on_reconnect_fn on_reconnect, on_disconnected_fn on_disconnected, const CharCallback* callbacks, size_t num_callbacks) {
    return try_to_run([&] {
        auto backend = get_ble_gatt_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        ndx::CharCallbacks cbs;
        for (size_t i = 0; i < num_callbacks; ++i) {
            auto& c = callbacks[i];
            cbs.push_back({c.char_uuid ? c.char_uuid : "", c.char_name ? c.char_name : "", [fn = c.callback](const ndx::Packet& p) {
                fn(p.data.data(), p.data.size(), p.timestamp_sec);
            }});
        }
        ndx::OnConnectedCallback connected_cb = on_connected
            ? ndx::OnConnectedCallback([on_connected](const ndx::Device* p) {
                on_connected(p ? p->id.c_str() : nullptr, p ? p->name.c_str() : nullptr);
              })
            : nullptr;
        ndx::OnLostCallback lost_cb = on_lost ? ndx::OnLostCallback(on_lost) : nullptr;
        ndx::OnReconnectCallback reconnect_cb = on_reconnect ? ndx::OnReconnectCallback(on_reconnect) : nullptr;
        ndx::OnDisconnectedCallback disconnected_cb = [on_disconnected, released = backend.get()] {
            if (on_disconnected) on_disconnected();
            release_stopped_ble_gatt_backend(released);
        };
        backend->start(std::move(cbs), std::move(connected_cb), std::move(lost_cb), std::move(reconnect_cb),
                       std::move(disconnected_cb));
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* register_ble_gatt_char_callbacks(const char* device_uuid, const CharCallback* callbacks, size_t num_callbacks) {
    return try_to_run([&] {
        auto backend = get_ble_gatt_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        ndx::CharCallbacks cbs;
        for (size_t i = 0; i < num_callbacks; ++i) {
            auto& c = callbacks[i];
            cbs.push_back({c.char_uuid ? c.char_uuid : "", c.char_name ? c.char_name : "", [fn = c.callback](const ndx::Packet& p) {
                fn(p.data.data(), p.data.size(), p.timestamp_sec);
            }});
        }
        backend->add_char_callbacks(std::move(cbs));
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* write_ble_gatt_char(const char* device_uuid, const char* char_uuid, const char* cmd) {
    return try_to_run([&] {
        auto backend = get_ble_gatt_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        size_t cmd_len = strlen(cmd);
        std::vector<char> buf(cmd_len + 2);
        buf[0] = (char)(cmd_len + 1);
        memcpy(buf.data() + 1, cmd, cmd_len);
        buf[1 + cmd_len] = '\n';
        backend->write_characteristic(char_uuid, reinterpret_cast<const uint8_t*>(buf.data()), buf.size());
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* write_ble_gatt_char_bytes(const char* device_uuid, const char* char_uuid, const uint8_t* data, size_t len) {
    return try_to_run([&] {
        auto backend = get_ble_gatt_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        backend->write_characteristic(char_uuid, data, len);
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* start_ble_gatt_rssi_polling(const char* device_uuid, int interval_ms, on_rssi_fn on_rssi) {
    return try_to_run([&] {
        auto backend = get_ble_gatt_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        backend->set_rssi_interval(interval_ms, [on_rssi](int rssi) { on_rssi(rssi); });
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* stop_ble_gatt_rssi_polling(const char* device_uuid) {
    return try_to_run([&] {
        auto backend = get_ble_gatt_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        backend->stop_rssi_interval();
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* stop_ble_gatt_backend(const char* device_uuid)  {
    return try_to_run([&] {
        auto result = stop_backend(device_uuid, get_ble_gatt_backend);
        auto it = g_ble_gatt_backends.find(device_uuid);
        if (it != g_ble_gatt_backends.end()) {
            std::lock_guard<std::mutex> lock(g_stopped_ble_gatt_backends_mutex);
            g_stopped_ble_gatt_backends[it->second.get()] = std::move(it->second);
            g_ble_gatt_backends.erase(it);
        }
        return result;
    });
}

extern "C" char* create_ble_observer_backend(const char* config_json) {
    return try_to_run([&] {
        auto j = nlohmann::json::parse(config_json, nullptr, false);

        if (j.is_discarded()) {
            return to_ffi_result({{"status", 400}, {"error", "malformed JSON"}});
        }

        if (!j.contains("uuid") || !j["uuid"].is_string()) {
            return to_ffi_result({{"status", 400}, {"error", "missing uuid"}});
        }

        std::string uuid = j["uuid"].get<std::string>();

        if (!is_valid_uuid(uuid)) {
            return to_ffi_result({{"status", 400}, {"error", "invalid uuid"}});
        }

        if (is_ble_observer_registered(uuid)) {
            return to_ffi_result({{"status", 400}, {"error", "uuid already registered"}});
        }

        g_ble_observer_backends[uuid] = g_ble_observer_factory(uuid);
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* start_ble_observer_backend(const char* device_uuid, on_advertisement_fn on_advertisement) {
    return try_to_run([&] {
        auto backend = get_ble_observer_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);

        backend->start([on_advertisement](const ndx::Advertisement& a) {
            on_advertisement(a.to_json().dump().c_str());
        });

        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* stop_ble_observer_backend(const char* device_uuid) {
    return try_to_run([&] {
        auto backend = get_ble_observer_backend(device_uuid);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        
        backend->stop();
        g_ble_observer_backends.erase(device_uuid);
        release_without_blocking_caller(std::move(backend));

        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* discover_usb_serial_numbers() {
    return try_to_run([&] {
        return to_ffi_result({{"status", 200}, {"serial_numbers", ndx::list_usb_serial_numbers()}});
    });
}

extern "C" char* create_usb_backend(const char* config_json) {
    return try_to_run([&] {
        auto j = nlohmann::json::parse(config_json, nullptr, false);

        if (j.is_discarded()) {
            return to_ffi_result({{"status", 400}, {"error", "malformed JSON"}});
        }

        std::string serial_number = j["serial_number"].get<std::string>();

        if (!is_valid_serial(serial_number)) {
            return to_ffi_result({{"status", 400}, {"error", "invalid serial number"}});
        }

        if (is_usb_registered(serial_number)) {
            return to_ffi_result({{"status", 400}, {"error", "serial number already registered"}});
        }

        const auto baud_rate = j.value("baud_rate", nlohmann::json(115200));

        if (!baud_rate.is_number_integer() || baud_rate.get<long long>() <= 0) {
            return to_ffi_result({{"status", 400}, {"error", "invalid baud rate"}});
        }

        const auto flow_control = j.value("flow_control", nlohmann::json("none"));

        if (flow_control != "none" && flow_control != "rts_cts") {
            return to_ffi_result({{"status", 400}, {"error", "invalid flow control"}});
        }

        auto backend = g_usb_factory(serial_number);
        backend->configure_port(baud_rate.get<speed_t>(), flow_control == "rts_cts");

        g_usb_backends[serial_number] = backend;
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* start_usb_backend(const char* serial_number, void (*on_data)(const uint8_t* data, size_t len, double timestamp_sec)) {
    return try_to_run([&] {
        auto backend = get_usb_backend(serial_number);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);

        if (backend->is_running()) {
            return to_ffi_result({{"status", 400}, {"error", "usb backend already running"}});
        }

        try {
            backend->start([fn = on_data](const ndx::Packet& p) {
                fn(p.data.data(), p.data.size(), p.timestamp_sec);
            });
        } catch (const std::exception& e) {
            g_usb_backends.erase(serial_number);
            return to_ffi_result({{"status", 500}, {"error", e.what()}});
        }

        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* write_usb_backend(const char* serial_number, const char* value) {
    return try_to_run([&] {
        auto backend = get_usb_backend(serial_number);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        backend->write(reinterpret_cast<const uint8_t*>(value), strlen(value));
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* stop_usb_backend(const char* serial_number) {
    return try_to_run([&] {
        auto backend = get_usb_backend(serial_number);
        auto result = stop_backend(serial_number, get_usb_backend);

        if (backend) {
            g_usb_backends.erase(serial_number);
            close_without_blocking_caller(std::move(backend));
        }

        return result;
    });
}

extern "C" char* discover_rfcomm_addresses(const char* name_prefix) {
    return try_to_run([&] {
        return to_ffi_result({{"status", 200}, {"addresses", ndx::list_rfcomm_addresses(name_prefix)}});
    });
}

extern "C" char* create_rfcomm_backend(const char* config_json) {
    return try_to_run([&] {
        auto j = nlohmann::json::parse(config_json, nullptr, false);

        if (j.is_discarded()) {
            return to_ffi_result({{"status", 400}, {"error", "malformed JSON"}});
        }

        std::string address = j["address"].get<std::string>();

        if (!is_valid_bluetooth_address(address)) {
            return to_ffi_result({{"status", 400}, {"error", "invalid address"}});
        }

        if (is_rfcomm_registered(address)) {
            return to_ffi_result({{"status", 400}, {"error", "address already registered"}});
        }

        const auto port = j.value("port", nlohmann::json(1));

        if (!port.is_number_integer() || port.get<long long>() < 1 || port.get<long long>() > 30) {
            return to_ffi_result({{"status", 400}, {"error", "invalid port"}});
        }

        g_rfcomm_backends[address] = g_rfcomm_factory(address, port.get<int>());
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* start_rfcomm_backend(const char* address, on_data_fn on_data) {
    return try_to_run([&] {
        auto backend = get_rfcomm_backend(address);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);

        if (backend->is_running()) {
            return to_ffi_result({{"status", 400}, {"error", "rfcomm backend already running"}});
        }

        try {
            backend->start([fn = on_data](const ndx::Packet& p) {
                fn(p.data.data(), p.data.size(), p.timestamp_sec);
            });
        } catch (const std::exception& e) {
            g_rfcomm_backends.erase(address);
            return to_ffi_result({{"status", 500}, {"error", e.what()}});
        }

        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* write_rfcomm_backend(const char* address, const uint8_t* data, size_t len) {
    return try_to_run([&] {
        auto backend = get_rfcomm_backend(address);
        if (!backend) return to_ffi_result(BACKEND_NOT_FOUND);
        backend->write(data, len);
        return to_ffi_result({{"status", 200}});
    });
}

extern "C" char* stop_rfcomm_backend(const char* address) {
    return try_to_run([&] {
        auto result = stop_backend(address, get_rfcomm_backend);
        g_rfcomm_backends.erase(address);
        return result;
    });
}

extern "C" char* pump_rfcomm_events() {
    return try_to_run([&] {
        ndx::pump_rfcomm_events();
        return to_ffi_result({{"status", 200}});
    });
}

// For tests only

void reset_ble_gatt_backends() {
    g_ble_gatt_backends.clear();
    {
        std::lock_guard<std::mutex> lock(g_stopped_ble_gatt_backends_mutex);
        g_stopped_ble_gatt_backends.clear();
    }
    g_ble_scanners.clear();
    g_ble_gatt_factory = [](const std::string& device_uuid) {
        return std::make_shared<ndx::BleGattBackend>(device_uuid, ndx::create_ble_provider());
    };
    g_ble_provider_factory = []() { return ndx::create_ble_provider(); };
}

void reset_ble_observer_backends() {
    g_ble_observer_backends.clear();
    g_ble_observer_factory = [](const std::string& device_uuid) {
        return std::make_shared<ndx::BleObserverBackend>(device_uuid, ndx::create_ble_provider());
    };
}

void reset_ble_scans() {
    g_ble_scans.clear();
    g_ble_provider_factory = []() { return ndx::create_ble_provider(); };
}

void reset_usb_backends() {
    g_usb_backends.clear();
    g_usb_factory = [](const std::string& serial_number) {
        return std::make_shared<ndx::UsbBackend>(serial_number, ndx::create_usb_provider());
    };
}

void reset_rfcomm_backends() {
    g_rfcomm_backends.clear();
    g_rfcomm_factory = [](const std::string& address, int port) {
        return std::make_shared<ndx::RfcommBackend>(address, port, ndx::create_rfcomm_provider());
    };
}

void set_ble_gatt_factory(BleGattFactory factory) {
    g_ble_gatt_factory = factory;
}

void set_ble_observer_factory(BleObserverFactory factory) {
    g_ble_observer_factory = std::move(factory);
}

void set_ble_provider_factory(BleProviderFactory factory) {
    g_ble_provider_factory = factory;
}

void set_usb_factory(UsbFactory factory) {
    g_usb_factory = factory;
}

void set_rfcomm_factory(RfcommFactory factory) {
    g_rfcomm_factory = factory;
}
