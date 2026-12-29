#include <catch2/catch_all.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <vector>
#include "ndx/acquisition_backend.hpp"
#include "ndx/ndx_ffi.hpp"

struct AlwaysOnBleProvider : ndx::BleProvider {
  std::unordered_map<std::string, std::function<void(const ndx::Packet&)>> callbacks;
  ndx::OnConnectedCallback on_connected;
  ndx::OnPeripheralDisconnectedCallback on_disconnected;
  bool is_powered_on() override { return true; }
  void scan_for_peripheral(const std::string&, ndx::CharCallbacks cbs,  ndx::OnConnectedCallback connected,
                           ndx::OnPeripheralDisconnectedCallback disconnected) override {
    for (auto& e : cbs) callbacks[e.char_uuid] = std::move(e.on_data);
    on_connected = std::move(connected);
    on_disconnected = std::move(disconnected);
  }
  // Like the real provider, waits for any callback in progress before it is
  // destroyed, since a confirmed disconnect releases its backend.
  std::mutex callback_mutex;
  ~AlwaysOnBleProvider() override { std::lock_guard<std::mutex> lock(callback_mutex); }

  void simulate_disconnected(bool intentional) {
    std::lock_guard<std::mutex> lock(callback_mutex);
    if (on_disconnected) on_disconnected(intentional);
  }
  void add_char_callbacks(ndx::CharCallbacks cbs) override {
    for (auto& e : cbs) callbacks[e.char_uuid] = std::move(e.on_data);
  }
  ndx::OnAdvertisementCallback on_advertisement;
  void start_advertisement_listen(const std::string&, ndx::OnAdvertisementCallback cb) override {
    on_advertisement = std::move(cb);
  }
  void stop_advertisement_listen() override {}
  void simulate_advertisement(const ndx::Advertisement& a) {
    std::lock_guard<std::mutex> lock(callback_mutex);
    if (on_advertisement) on_advertisement(a);
  }
  bool discover_ble_uuid_called = false;
  std::function<void(const std::string&)> discover_ble_uuid_callback;
  void discover_ble_uuid(const std::string&, std::function<void(const std::string&)> cb) override {
    discover_ble_uuid_called = true;
    discover_ble_uuid_callback = std::move(cb);
  }
  void simulate_discovery(const std::string& uuid) {
    if (discover_ble_uuid_callback) discover_ble_uuid_callback(uuid);
  }
  std::string scan_prefix;
  bool is_scanning = false;
  int* num_scans_stopped = nullptr;
  std::function<void(const std::string&, const std::string&)> on_scanned;
  void start_ble_scan(const std::string& prefix,
                      std::function<void(const std::string&, const std::string&)> cb) override {
    scan_prefix = prefix;
    is_scanning = true;
    on_scanned = std::move(cb);
  }
  void stop_ble_scan() override {
    is_scanning = false;
    if (num_scans_stopped) ++*num_scans_stopped;
  }
  void simulate_scanned(const std::string& uuid, const std::string& name) {
    if (on_scanned) on_scanned(uuid, name);
  }
  void simulate_packet(const ndx::Packet& p) {
    for (auto& [uuid, cb] : callbacks) cb(p);
  }
  void simulate_connected(ndx::Device* peripheral = nullptr) {
    if (on_connected) on_connected(peripheral);
  }
  int rssi = 0;
  int read_rssi() override { return rssi; }
  bool rssi_interval_active = false;
  int rssi_interval_ms = 0;
  std::function<void(int)> on_rssi;
  void set_rssi_interval(int interval_ms, std::function<void(int)> cb) override {
    rssi_interval_active = true;
    rssi_interval_ms = interval_ms;
    on_rssi = std::move(cb);
  }
  void stop_rssi_interval() override { rssi_interval_active = false; }
  void simulate_rssi(int value) { if (on_rssi) on_rssi(value); }

  std::string last_write_char_uuid;
  std::vector<uint8_t> last_write_data;
  void write_characteristic(const std::string& char_uuid, const uint8_t* data, size_t len) override {
    last_write_char_uuid = char_uuid;
    last_write_data.assign(data, data + len);
  }

  std::string reconnect_requested_for;
  void reconnect_peripheral(const std::string& uuid) override {
    reconnect_requested_for = uuid;
  }

  std::string disconnect_requested_for;
  void disconnect_peripheral(const std::string& uuid) override {
    disconnect_requested_for = uuid;
  }
};

static bool eventually(const std::function<bool()>& is_done) {
  for (int checks = 0; checks < 100 && !is_done(); ++checks) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return is_done();
}

struct BleFfiFixture {
  AlwaysOnBleProvider* provider = nullptr;

  BleFfiFixture() {
    reset_ble_gatt_backends();
    set_ble_gatt_factory([this](const std::string& uuid) {
      auto p = std::make_unique<AlwaysOnBleProvider>();
      provider = p.get();
      return std::make_shared<ndx::BleGattBackend>(uuid, std::move(p));
    });
    valid_uuid = "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX";
  }

  nlohmann::json create_and_parse(std::string uuid) {
    std::string config_json = "{\"uuid\":\"" + uuid + "\"}";
    const char* result = create_ble_gatt_backend(config_json.c_str());
    return nlohmann::json::parse(result);
  }

  nlohmann::json create_and_parse_valid() {
    return create_and_parse(valid_uuid);
  }

  nlohmann::json start() {
    static CharCallback cb{"test-char", nullptr, [](const uint8_t*, size_t, double) {}};
    const char* result = start_ble_gatt_backend(valid_uuid.c_str(), nullptr, nullptr, nullptr, nullptr, &cb, 1);
    return nlohmann::json::parse(result);
  }

  nlohmann::json write(const char* char_uuid = "char-uuid", const char* cmd = "p50") {
    const char* result = write_ble_gatt_char(valid_uuid.c_str(), char_uuid, cmd);
    return nlohmann::json::parse(result);
  }

  nlohmann::json write_bytes(const std::vector<uint8_t>& bytes) {
    const char* result = write_ble_gatt_char_bytes(valid_uuid.c_str(), "char-uuid", bytes.data(), bytes.size());
    return nlohmann::json::parse(result);
  }

  nlohmann::json stop() {
    const char* result = stop_ble_gatt_backend(valid_uuid.c_str());
    return nlohmann::json::parse(result);
  }

  nlohmann::json set_rssi_interval(int interval_ms = 5000) {
    static on_rssi_fn fn = [](int) {};
    const char* result = start_ble_gatt_rssi_polling(valid_uuid.c_str(), interval_ms, fn);
    return nlohmann::json::parse(result);
  }

  nlohmann::json stop_rssi_interval() {
    const char* result = stop_ble_gatt_rssi_polling(valid_uuid.c_str());
    return nlohmann::json::parse(result);
  }

  std::string valid_uuid;

  void set_throwing_factory() {
    set_ble_gatt_factory([](const std::string& uuid) -> std::shared_ptr<ndx::BleGattBackend> {
      struct ThrowingBleGattBackend : ndx::BleGattBackend {
        using ndx::BleGattBackend::BleGattBackend;
        void start(ndx::CharCallbacks, ndx::OnConnectedCallback, ndx::OnLostCallback, ndx::OnReconnectCallback, ndx::OnDisconnectedCallback) override { throw std::runtime_error("internal server error"); }
        void add_char_callbacks(ndx::CharCallbacks) override { throw std::runtime_error("internal server error"); }
        void stop() override { throw std::runtime_error("internal server error"); }
        int read_rssi() override { return 0; }
        void set_rssi_interval(int, std::function<void(int)>) override { throw std::runtime_error("internal server error"); }
        void stop_rssi_interval() override { throw std::runtime_error("internal server error"); }
        void write_characteristic(const std::string&, const uint8_t*, size_t) override {
          throw std::runtime_error("internal server error");
        }
      };
      return std::make_shared<ThrowingBleGattBackend>(uuid, std::make_unique<AlwaysOnBleProvider>());
    });
  }
};

struct ValidBleFixture : BleFfiFixture {
  nlohmann::json json = create_and_parse_valid();
};

TEST_CASE_METHOD(ValidBleFixture, "create_ble_gatt_backend returns ok") {
    REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(ValidBleFixture, "create_ble_gatt_backend constructs BleGattBackend instance") {
    auto backend = get_ble_gatt_backend(valid_uuid);
    REQUIRE(backend != nullptr);
}

TEST_CASE_METHOD(ValidBleFixture, "create_ble_gatt_backend sets proper uuid on backend") {
    auto backend = get_ble_gatt_backend(valid_uuid);
    REQUIRE(backend->device_id() == "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
}

TEST_CASE_METHOD(BleFfiFixture, "create_ble_gatt_backend returns 400 if uuid missing from json") {
  auto json = nlohmann::json::parse(create_ble_gatt_backend("{}"));
  REQUIRE(json["status"] == 400);
}

TEST_CASE_METHOD(ValidBleFixture, "create_ble_gatt_backend returns 400 if uuid is already registered") {
    auto json = create_and_parse_valid();
    REQUIRE(json["status"] == 400);
    REQUIRE(json["error"] == "uuid already registered");
}

TEST_CASE_METHOD(BleFfiFixture, "create_ble_gatt_backend returns 400 if uuid is not size 36") {
    auto json = create_and_parse("not-a-valid-uuid");
    REQUIRE(json["status"] == 400);
    REQUIRE(json["error"] == "invalid uuid");
}

TEST_CASE_METHOD(BleFfiFixture, "create_ble_gatt_backend returns 400 if uuid does not contain 4 hyphens") {
    auto json = create_and_parse("XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX");
    REQUIRE(json["status"] == 400);
    REQUIRE(json["error"] == "invalid uuid");
}

TEST_CASE_METHOD(BleFfiFixture, "create_ble_gatt_backend returns 400 if JSON is malformed") {
    auto json = nlohmann::json::parse(create_ble_gatt_backend("{"));
    REQUIRE(json["status"] == 400);
    REQUIRE(json["error"] == "malformed JSON");
}

TEST_CASE_METHOD(BleFfiFixture, "create_ble_gatt_backend returns 500 on unexpected throw") {
  set_ble_gatt_factory([](const std::string&) -> std::shared_ptr<ndx::BleGattBackend> {
    throw std::runtime_error("internal server error");
  });
  auto json = create_and_parse("XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend returns ok") {
    auto json = BleFfiFixture::start();
    REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend calls start on backend") {
    BleFfiFixture::start();
    auto backend = get_ble_gatt_backend(valid_uuid);
    REQUIRE(backend->is_running());
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend invokes C callback when packet fires") {
  static double received_timestamp_sec = 0.0;
  static std::vector<uint8_t> received_data;

  static on_data_fn fn = [](const uint8_t* data, size_t len, double timestamp_sec) {
    received_data.assign(data, data + len);
    received_timestamp_sec = timestamp_sec;
  };
  static CharCallback cb{"test-char", nullptr, fn};

  start_ble_gatt_backend(valid_uuid.c_str(), nullptr, nullptr, nullptr, nullptr, &cb, 1);
  provider->simulate_packet({{42, 43}, 1.0});

  REQUIRE(received_data == std::vector<uint8_t>{42, 43});
  REQUIRE(received_timestamp_sec == Catch::Approx(1.0));
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend preserves sub-millisecond timestamp precision") {
  static double received_timestamp_sec = 0.0;

  static on_data_fn fn = [](const uint8_t*, size_t, double timestamp_sec) {
    received_timestamp_sec = timestamp_sec;
  };
  static CharCallback cb{"test-char", nullptr, fn};

  start_ble_gatt_backend(valid_uuid.c_str(), nullptr, nullptr, nullptr, nullptr, &cb, 1);
  provider->simulate_packet({{}, 1750123456.7891234});

  REQUIRE(received_timestamp_sec == Catch::Approx(1750123456.7891234).epsilon(1e-9));
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend routes multiple callbacks to their respective char UUIDs") {
  static int a_calls = 0, b_calls = 0;
  static CharCallback cbs[] = {
    {"char-a", nullptr, [](const uint8_t*, size_t, double) { a_calls++; }},
    {"char-b", nullptr, [](const uint8_t*, size_t, double) { b_calls++; }},
  };

  start_ble_gatt_backend(valid_uuid.c_str(), nullptr, nullptr, nullptr, nullptr, cbs, 2);
  provider->simulate_packet(ndx::Packet{});

  REQUIRE(a_calls == 1);
  REQUIRE(b_calls == 1);
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend invokes on_connected callback with peripheral name") {
  static std::string received_uuid;
  static std::string received_name;
  static on_connected_fn fn = [](const char* uuid, const char* name) {
    received_uuid = uuid ? uuid : "";
    received_name = name ? name : "";
  };
  static CharCallback cb{"test-char", nullptr, [](const uint8_t*, size_t, double) {}};

  start_ble_gatt_backend(valid_uuid.c_str(), fn, nullptr, nullptr, nullptr, &cb, 1);
  ndx::Device peripheral{.id = "test-uuid", .name = "Muse-1234"};
  provider->simulate_connected(&peripheral);

  REQUIRE(received_uuid == "test-uuid");
  REQUIRE(received_name == "Muse-1234");
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend reports a lost connection and the reconnect") {
  static std::vector<std::string> received;
  received.clear();
  static on_lost_fn lost = [] { received.push_back("lost"); };
  static on_reconnect_fn reconnect = [] { received.push_back("reconnect"); };
  static CharCallback cb{"test-char", nullptr, [](const uint8_t*, size_t, double) {}};

  start_ble_gatt_backend(valid_uuid.c_str(), nullptr, lost, reconnect, nullptr, &cb, 1);
  provider->simulate_connected();
  provider->simulate_disconnected(false);
  provider->simulate_connected();

  REQUIRE(received == std::vector<std::string>{"lost", "reconnect"});
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend does not report an intentional disconnect") {
  static std::vector<std::string> received;
  received.clear();
  static on_lost_fn lost = [] { received.push_back("lost"); };
  static on_reconnect_fn reconnect = [] { received.push_back("reconnect"); };
  static CharCallback cb{"test-char", nullptr, [](const uint8_t*, size_t, double) {}};

  start_ble_gatt_backend(valid_uuid.c_str(), nullptr, lost, reconnect, nullptr, &cb, 1);
  provider->simulate_connected();
  provider->simulate_disconnected(true);

  REQUIRE(received.empty());
}

TEST_CASE_METHOD(BleFfiFixture, "start_ble_gatt_backend returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse("XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
  auto json = BleFfiFixture::start();
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "register_ble_gatt_char_callbacks returns ok") {
  BleFfiFixture::start();
  static CharCallback cb{"added-char", nullptr, [](const uint8_t*, size_t, double) {}};
  auto json = nlohmann::json::parse(register_ble_gatt_char_callbacks(valid_uuid.c_str(), &cb, 1));
  REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(ValidBleFixture, "register_ble_gatt_char_callbacks routes packets to the added callback") {
  static bool called = false;
  called = false;
  static CharCallback cb{"added-char", nullptr, [](const uint8_t*, size_t, double) { called = true; }};

  BleFfiFixture::start();
  register_ble_gatt_char_callbacks(valid_uuid.c_str(), &cb, 1);
  provider->simulate_packet(ndx::Packet{});

  REQUIRE(called);
}

TEST_CASE_METHOD(BleFfiFixture, "register_ble_gatt_char_callbacks returns 400 if backend not found") {
  static CharCallback cb{"added-char", nullptr, [](const uint8_t*, size_t, double) {}};
  auto json = nlohmann::json::parse(register_ble_gatt_char_callbacks("unknown-uuid", &cb, 1));
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "backend not found");
}

TEST_CASE_METHOD(BleFfiFixture, "register_ble_gatt_char_callbacks returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse("XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
  static CharCallback cb{"added-char", nullptr, [](const uint8_t*, size_t, double) {}};
  auto json = nlohmann::json::parse(register_ble_gatt_char_callbacks(valid_uuid.c_str(), &cb, 1));
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "write_ble_gatt_char returns ok") {
    auto json = BleFfiFixture::write();
    REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(BleFfiFixture, "write_ble_gatt_char returns 400 if backend not found") {
  auto json = nlohmann::json::parse(write_ble_gatt_char("unknown-uuid", "char-uuid", ""));
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "backend not found");
}

TEST_CASE_METHOD(ValidBleFixture, "write_ble_gatt_char forwards data to provider") {
  BleFfiFixture::write("273E0001-4C4D-454D-96BE-F03BAC821358", "p50");
  REQUIRE(provider->last_write_char_uuid == "273E0001-4C4D-454D-96BE-F03BAC821358");
  REQUIRE(provider->last_write_data == std::vector<uint8_t>{0x04, 'p', '5', '0', '\n'});
}

TEST_CASE_METHOD(BleFfiFixture, "write_ble_gatt_char returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse("XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
  auto json = BleFfiFixture::write();
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "write_ble_gatt_char_bytes returns ok") {
  REQUIRE(write_bytes({0x02})["status"] == 200);
}

TEST_CASE_METHOD(ValidBleFixture, "write_ble_gatt_char_bytes forwards exactly the bytes passed, including zeros") {
  write_bytes({0x02, 0x00, 0x00, 0x01, 0x82, 0x00});
  REQUIRE(provider->last_write_char_uuid == "char-uuid");
  REQUIRE(provider->last_write_data == std::vector<uint8_t>{0x02, 0x00, 0x00, 0x01, 0x82, 0x00});
}

TEST_CASE_METHOD(BleFfiFixture, "write_ble_gatt_char_bytes returns 400 if backend not found") {
  auto json = write_bytes({0x02});
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "backend not found");
}

TEST_CASE_METHOD(BleFfiFixture, "write_ble_gatt_char_bytes returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse(valid_uuid);
  auto json = write_bytes({0x02});
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_rssi_polling returns ok") {
  auto json = BleFfiFixture::set_rssi_interval();
  REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_rssi_polling starts interval on provider with given ms") {
  BleFfiFixture::set_rssi_interval(3000);
  REQUIRE(provider->rssi_interval_active);
  REQUIRE(provider->rssi_interval_ms == 3000);
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_rssi_polling invokes callback with rssi value") {
  static int received = 0;
  static on_rssi_fn fn = [](int rssi) { received = rssi; };
  start_ble_gatt_rssi_polling(valid_uuid.c_str(), 1000, fn);
  provider->simulate_rssi(-68);
  REQUIRE(received == -68);
}

TEST_CASE_METHOD(BleFfiFixture, "start_ble_gatt_rssi_polling returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse("XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
  auto json = BleFfiFixture::set_rssi_interval();
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "stop_ble_gatt_rssi_polling returns ok") {
  BleFfiFixture::set_rssi_interval();
  auto json = BleFfiFixture::stop_rssi_interval();
  REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(ValidBleFixture, "stop_ble_gatt_rssi_polling stops interval on provider") {
  BleFfiFixture::set_rssi_interval();
  BleFfiFixture::stop_rssi_interval();
  REQUIRE(!provider->rssi_interval_active);
}

TEST_CASE_METHOD(BleFfiFixture, "stop_ble_gatt_rssi_polling returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse("XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
  BleFfiFixture::set_rssi_interval();
  auto json = BleFfiFixture::stop_rssi_interval();
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "stop_ble_gatt_backend returns ok") {
    BleFfiFixture::start();
    auto json = BleFfiFixture::stop();
    REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(ValidBleFixture, "stop_ble_gatt_backend calls stop on backend") {
    auto backend = get_ble_gatt_backend(valid_uuid);
    BleFfiFixture::start();
    BleFfiFixture::stop();
    REQUIRE(!backend->is_running());
}

TEST_CASE_METHOD(BleFfiFixture, "stop_ble_gatt_backend returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse("XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
  start();
  auto json = stop();
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(ValidBleFixture, "stop_ble_gatt_backend keeps the backend until its disconnect is confirmed") {
  std::weak_ptr<ndx::BleGattBackend> backend = get_ble_gatt_backend(valid_uuid);
  start();
  stop();
  REQUIRE_FALSE(backend.expired());
}

TEST_CASE_METHOD(ValidBleFixture, "start_ble_gatt_backend reports disconnected once stop is confirmed") {
  static int num_disconnected = 0;
  num_disconnected = 0;
  static on_disconnected_fn disconnected = [] { num_disconnected++; };
  static CharCallback cb{"test-char", nullptr, [](const uint8_t*, size_t, double) {}};
  std::weak_ptr<ndx::BleGattBackend> backend = get_ble_gatt_backend(valid_uuid);

  start_ble_gatt_backend(valid_uuid.c_str(), nullptr, nullptr, nullptr, disconnected, &cb, 1);
  provider->simulate_connected();
  stop();
  REQUIRE_FALSE(backend.expired());
  provider->simulate_disconnected(true);

  REQUIRE(num_disconnected == 1);
}

TEST_CASE_METHOD(ValidBleFixture, "stop_ble_gatt_backend releases the backend once its disconnect is confirmed") {
  std::weak_ptr<ndx::BleGattBackend> backend = get_ble_gatt_backend(valid_uuid);
  start();
  stop();

  provider->simulate_disconnected(true);

  REQUIRE(eventually([&] { return backend.expired(); }));
}

TEST_CASE_METHOD(ValidBleFixture, "create_ble_gatt_backend runs again after stop_ble_gatt_backend") {
  create_and_parse_valid();
  start();
  stop();

  auto json3 = create_and_parse_valid();
  REQUIRE(json3["status"] == 200);
}

// Auto-discover tests

struct AutoDiscoverFixture : BleFfiFixture {
  static constexpr const char* name_prefix = "Muse";
  static constexpr const char* discovered_uuid = "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX";

  AutoDiscoverFixture() {
    set_ble_provider_factory([this]() {
      auto p = std::make_unique<AlwaysOnBleProvider>();
      provider = p.get();
      return p;
    });
  }

  nlohmann::json start_discover(on_discovered_fn cb = nullptr) {
    const char* result = discover_ble_uuid(name_prefix, cb);
    return nlohmann::json::parse(result);
  }

  void simulate_discovery(const std::string& uuid = discovered_uuid) {
    provider->simulate_discovery(uuid);
  }
};

TEST_CASE_METHOD(AutoDiscoverFixture, "discover_ble_uuid returns 200 immediately") {
  auto json = start_discover();
  REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(AutoDiscoverFixture, "discover_ble_uuid calls discover_ble_uuid on provider") {
  start_discover();
  REQUIRE(provider != nullptr);
  REQUIRE(provider->discover_ble_uuid_called);
}

TEST_CASE_METHOD(AutoDiscoverFixture, "discover_ble_uuid invokes on_discovered with discovered uuid") {
  static std::string received_uuid;
  received_uuid = "";
  static on_discovered_fn cb = [](const char* uuid) { received_uuid = uuid; };

  start_discover(cb);
  REQUIRE(provider != nullptr);
  simulate_discovery();

  REQUIRE(received_uuid == discovered_uuid);
}

struct BleObserverFfiFixture {
  AlwaysOnBleProvider* provider = nullptr;
  std::string valid_uuid = "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX";

  BleObserverFfiFixture() {
    reset_ble_observer_backends();
    set_ble_observer_factory([this](const std::string& uuid) {
      auto p = std::make_unique<AlwaysOnBleProvider>();
      provider = p.get();
      return std::make_shared<ndx::BleObserverBackend>(uuid, std::move(p));
    });
  }

  nlohmann::json create_and_parse(std::string uuid) {
    std::string config_json = "{\"uuid\":\"" + uuid + "\"}";
    return nlohmann::json::parse(create_ble_observer_backend(config_json.c_str()));
  }

  nlohmann::json start() {
    static on_advertisement_fn fn = [](const char*) {};
    return nlohmann::json::parse(start_ble_observer_backend(valid_uuid.c_str(), fn));
  }

  nlohmann::json stop() {
    return nlohmann::json::parse(stop_ble_observer_backend(valid_uuid.c_str()));
  }

  void set_throwing_factory() {
    set_ble_observer_factory([](const std::string& uuid) -> std::shared_ptr<ndx::BleObserverBackend> {
      struct ThrowingBleObserverBackend : ndx::BleObserverBackend {
        using ndx::BleObserverBackend::BleObserverBackend;
        void start(ndx::OnAdvertisementCallback) override { throw std::runtime_error("internal server error"); }
        void stop() override { throw std::runtime_error("internal server error"); }
      };
      return std::make_shared<ThrowingBleObserverBackend>(uuid, std::make_unique<AlwaysOnBleProvider>());
    });
  }

  static std::string to_hex(const std::vector<uint8_t>& bytes) {
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (uint8_t b : bytes) out << std::setw(2) << static_cast<int>(b);
    return out.str();
  }

  ndx::Advertisement fake_advertisement() {
    ndx::Advertisement a;
    a.local_name = "TestSensor_0A1B";
    a.company_id = 0xFFFF;
    a.manufacturer_data = {0xFF, 0xFF, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    a.service_uuids = {"0000180a-0000-1000-8000-00805f9b34fb"};
    a.service_data = {{"0000180a-0000-1000-8000-00805f9b34fb", {0x01, 0x00}}};
    a.rssi = -55;
    a.tx_power_level = 4;
    a.is_connectable = true;
    a.timestamp_sec = 1.0;
    return a;
  }
};

static std::string received_advertisement_json;

static void capture_advertisement(const char* json) {
  received_advertisement_json = json ? json : "";
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend returns ok") {
  auto json = create_and_parse(valid_uuid);
  REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend constructs backend instance") {
  create_and_parse(valid_uuid);
  auto backend = get_ble_observer_backend(valid_uuid);
  REQUIRE(backend != nullptr);
  REQUIRE(backend->device_id() == "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend returns 400 if uuid already registered") {
  create_and_parse(valid_uuid);
  auto json = create_and_parse(valid_uuid);
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "uuid already registered");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend returns 400 if uuid not size 36") {
  auto json = create_and_parse("not-a-valid-uuid");
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "invalid uuid");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend returns 400 if malformed JSON") {
  auto json = nlohmann::json::parse(create_ble_observer_backend("{"));
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "malformed JSON");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend returns 400 if missing uuid") {
  auto json = nlohmann::json::parse(create_ble_observer_backend("{}"));
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "missing uuid");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend returns 500 on unexpected throw") {
  set_ble_observer_factory([](const std::string&) -> std::shared_ptr<ndx::BleObserverBackend> {
    throw std::runtime_error("internal server error");
  });
  auto json = create_and_parse(valid_uuid);
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "start_ble_observer_backend serializes every advertisement field") {
  received_advertisement_json = "";
  auto expected = fake_advertisement();

  create_and_parse(valid_uuid);
  start_ble_observer_backend(valid_uuid.c_str(), capture_advertisement);

  provider->simulate_advertisement(expected);

  auto json = nlohmann::json::parse(received_advertisement_json);
  REQUIRE(json["localName"] == expected.local_name);
  REQUIRE(json["companyId"] == *expected.company_id);
  REQUIRE(json["manufacturerData"] == to_hex(expected.manufacturer_data));
  REQUIRE(json["serviceUuids"] == nlohmann::json(expected.service_uuids));
  REQUIRE(json["serviceData"].size() == expected.service_data.size());
  for (const auto& sd : expected.service_data) {
    REQUIRE(json["serviceData"][sd.uuid] == to_hex(sd.data));
  }
  REQUIRE(json["rssi"] == *expected.rssi);
  REQUIRE(json["txPowerLevel"] == *expected.tx_power_level);
  REQUIRE(json["isConnectable"] == expected.is_connectable);
  REQUIRE(json["timestampSec"] == Catch::Approx(expected.timestamp_sec));
}

TEST_CASE_METHOD(BleObserverFfiFixture, "start_ble_observer_backend serializes absent optional fields as null") {
  received_advertisement_json = "";

  create_and_parse(valid_uuid);
  start_ble_observer_backend(valid_uuid.c_str(), capture_advertisement);

  ndx::Advertisement sparse;
  sparse.manufacturer_data = {0xFF, 0xFF};
  sparse.timestamp_sec = 2.0;
  provider->simulate_advertisement(sparse);

  auto json = nlohmann::json::parse(received_advertisement_json);
  REQUIRE(json["localName"] == "");
  REQUIRE(json["companyId"].is_null());
  REQUIRE(json["rssi"].is_null());
  REQUIRE(json["txPowerLevel"].is_null());
  REQUIRE(json["serviceUuids"].empty());
  REQUIRE(json["serviceData"].empty());
  REQUIRE(json["isConnectable"] == false);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "start_ble_observer_backend serializes empty manufacturer data") {
  received_advertisement_json = "";

  create_and_parse(valid_uuid);
  start_ble_observer_backend(valid_uuid.c_str(), capture_advertisement);

  ndx::Advertisement name_only;
  name_only.local_name = "TestSensor_0A1B";
  name_only.timestamp_sec = 3.0;
  provider->simulate_advertisement(name_only);

  auto json = nlohmann::json::parse(received_advertisement_json);
  REQUIRE(json["localName"] == "TestSensor_0A1B");
  REQUIRE(json["manufacturerData"] == "");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "start_ble_observer_backend returns ok") {
  create_and_parse(valid_uuid);
  auto json = start();
  REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "start_ble_observer_backend returns 400 if backend not found") {
  auto json = start();
  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "backend not found");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "start_ble_observer_backend returns 500 on unexpected throw") {
  create_and_parse(valid_uuid);
  start();
  auto json = start();
  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("already running") != std::string::npos);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "stop_ble_observer_backend returns ok") {
  create_and_parse(valid_uuid);
  start();
  auto json = stop();
  
  REQUIRE(json["status"] == 200);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "stop_ble_observer_backend calls stop on backend") {
  create_and_parse(valid_uuid);
  auto backend = get_ble_observer_backend(valid_uuid);
  start();
  stop();

  REQUIRE_FALSE(backend->is_running());
}

TEST_CASE_METHOD(BleObserverFfiFixture, "stop_ble_observer_backend returns while an advertisement is still waiting for the caller's thread") {
  static std::atomic<bool> is_delivering;
  static std::atomic<bool> is_caller_free;
  static std::atomic<bool> was_caller_freed_in_time;
  is_delivering = false;
  is_caller_free = false;
  was_caller_freed_in_time = false;

  create_and_parse(valid_uuid);
  start_ble_observer_backend(valid_uuid.c_str(), [](const char*) {
    is_delivering = true;
    was_caller_freed_in_time = eventually([] { return is_caller_free.load(); });
  });
  std::thread bluetooth([&, observed = provider] { observed->simulate_advertisement(fake_advertisement()); });
  bool did_deliver = eventually([] { return is_delivering.load(); });

  auto json = stop();
  is_caller_free = true;
  bluetooth.join();

  REQUIRE(did_deliver);
  REQUIRE(json["status"] == 200);
  REQUIRE(was_caller_freed_in_time);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "stop_ble_observer_backend releases the backend") {
  create_and_parse(valid_uuid);
  std::weak_ptr<ndx::BleObserverBackend> backend = get_ble_observer_backend(valid_uuid);
  start();
  stop();

  REQUIRE(eventually([&] { return backend.expired(); }));
}

TEST_CASE_METHOD(BleObserverFfiFixture, "stop_ble_observer_backend returns 400 if backend not found") {
  auto json = stop();

  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "backend not found");
}

TEST_CASE_METHOD(BleObserverFfiFixture, "stop_ble_observer_backend returns 500 on unexpected throw") {
  set_throwing_factory();
  create_and_parse(valid_uuid);
  auto json = stop();

  REQUIRE(json["status"] == 500);
  REQUIRE(json["error"].get<std::string>().find("internal server error") != std::string::npos);
}

TEST_CASE_METHOD(BleObserverFfiFixture, "create_ble_observer_backend runs again after stop") {
  create_and_parse(valid_uuid);
  start();
  stop();

  auto json = create_and_parse(valid_uuid);
  REQUIRE(json["status"] == 200);
}

// Scan tests

struct BleScanFfiFixture {
  static constexpr const char* name_prefix = "Muse";
  AlwaysOnBleProvider* provider = nullptr;
  int num_scans_stopped = 0;
  int num_scanners_created = 0;

  BleScanFfiFixture() {
    reset_ble_scans();
    set_ble_provider_factory([this]() {
      auto p = std::make_unique<AlwaysOnBleProvider>();
      p->num_scans_stopped = &num_scans_stopped;
      ++num_scanners_created;
      provider = p.get();
      return p;
    });
  }

  ~BleScanFfiFixture() { reset_ble_scans(); }

  nlohmann::json start(on_scanned_fn cb = nullptr, const char* prefix = name_prefix) {
    return nlohmann::json::parse(start_ble_scan(prefix, cb));
  }

  nlohmann::json stop(const char* prefix = name_prefix) {
    return nlohmann::json::parse(stop_ble_scan(prefix));
  }
};

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan returns 200") {
  REQUIRE(start()["status"] == 200);
}

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan scans for the name prefix") {
  start();
  REQUIRE(provider != nullptr);
  REQUIRE(provider->is_scanning);
  REQUIRE(provider->scan_prefix == name_prefix);
}

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan reports the uuid and name of each scanned peripheral") {
  static std::vector<std::pair<std::string, std::string>> scanned;
  scanned.clear();
  static on_scanned_fn cb = [](const char* uuid, const char* name) { scanned.emplace_back(uuid, name); };

  start(cb);
  provider->simulate_scanned("UUID-1", "Muse-1A2B");
  provider->simulate_scanned("UUID-2", "MuseS-3C4D");

  REQUIRE(scanned == std::vector<std::pair<std::string, std::string>>{
                         {"UUID-1", "Muse-1A2B"}, {"UUID-2", "MuseS-3C4D"}});
}

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan reports every advertisement so callers can tell a device is still nearby") {
  static std::vector<std::string> scanned_uuids;
  scanned_uuids.clear();
  static on_scanned_fn cb = [](const char* uuid, const char*) { scanned_uuids.emplace_back(uuid); };

  start(cb);
  provider->simulate_scanned("UUID-1", "Muse-1A2B");
  provider->simulate_scanned("UUID-1", "Muse-1A2B");
  provider->simulate_scanned("UUID-2", "Muse-3C4D");

  REQUIRE(scanned_uuids == std::vector<std::string>{"UUID-1", "UUID-1", "UUID-2"});
}

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan reports a uuid again in a later scan") {
  static std::vector<std::string> scanned_uuids;
  scanned_uuids.clear();
  static on_scanned_fn cb = [](const char* uuid, const char*) { scanned_uuids.emplace_back(uuid); };

  start(cb);
  provider->simulate_scanned("UUID-1", "Muse-1A2B");
  stop();
  start(cb);
  provider->simulate_scanned("UUID-1", "Muse-1A2B");

  REQUIRE(scanned_uuids == std::vector<std::string>{"UUID-1", "UUID-1"});
}

TEST_CASE_METHOD(BleScanFfiFixture, "stop_ble_scan stops the scan for the prefix") {
  start();
  auto json = stop();

  REQUIRE(json["status"] == 200);
  REQUIRE(num_scans_stopped == 1);
}

TEST_CASE_METHOD(BleScanFfiFixture, "stop_ble_scan returns 400 for a prefix not being scanned") {
  auto json = stop("Govee");

  REQUIRE(json["status"] == 400);
  REQUIRE(json["error"] == "backend not found");
}

TEST_CASE_METHOD(BleScanFfiFixture, "stop_ble_scan keeps the scanner alive for queued bluetooth work") {
  start();
  stop();

  REQUIRE(num_scanners_created == 1);
  REQUIRE_FALSE(provider->is_scanning);
}

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan again for the same prefix reuses its scanner") {
  start();
  stop();
  start();

  REQUIRE(num_scanners_created == 1);
  REQUIRE(provider->is_scanning);
}

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan while already scanning the prefix restarts its scanner") {
  start();
  start();

  REQUIRE(num_scanners_created == 1);
  REQUIRE(num_scans_stopped == 1);
  REQUIRE(provider->is_scanning);
}

TEST_CASE_METHOD(BleScanFfiFixture, "start_ble_scan gives each prefix its own scanner") {
  start(nullptr, "Muse");
  start(nullptr, "Govee_H5074");

  REQUIRE(num_scanners_created == 2);
}
