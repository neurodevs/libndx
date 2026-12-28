#include <catch2/catch_all.hpp>
#include <functional>
#include <vector>
#include "ndx/usb_backend.hpp"
#include "ndx/usb_provider.hpp"

namespace {

struct FakeUsbProvider : ndx::UsbProvider {
  std::string connect_requested_for;
  bool disconnect_called = false;
  ndx::OnDataCallback captured_on_data;
  int last_wait_after_connect_ms = -1;
  bool should_fail_to_connect = false;

  void connect(const std::string& device_id,
               ndx::OnDataCallback on_data,
               ndx::OnConnectedCallback,
               int wait_after_connect_ms = 0) override {
    if (should_fail_to_connect) throw std::runtime_error("could not open port");
    connect_requested_for = device_id;
    captured_on_data = std::move(on_data);
    last_wait_after_connect_ms = wait_after_connect_ms;
  }

  void disconnect() override { disconnect_called = true; }

  bool stop_reading_called = false;
  void stop_reading() override { stop_reading_called = true; }

  speed_t configured_baud_rate = 0;
  bool configured_rts_cts = false;
  void configure_port(speed_t baud_rate, bool uses_rts_cts) override {
    configured_baud_rate = baud_rate;
    configured_rts_cts = uses_rts_cts;
  }

  std::vector<uint8_t> written_data;
  bool write(const uint8_t* data, size_t len) override {
    written_data.assign(data, data + len);
    return true;
  }

  void simulate_packet(const ndx::Packet& p) {
    if (captured_on_data) captured_on_data(p);
  }
};

}

struct UsbBackendFixture {
  FakeUsbProvider* provider;
  ndx::UsbBackend backend;

  UsbBackendFixture()
    : provider(new FakeUsbProvider()),
      backend("ABCD1234", std::unique_ptr<ndx::UsbProvider>(provider)) {}

  void start() {
    backend.start([](const ndx::Packet&) {});
  }

  void stop() {
    backend.stop();
  }

};

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend can be instantiated") {
  REQUIRE(true);
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend start sets is_running to true") {
  start();
  REQUIRE(backend.is_running());
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend start rethrows when provider fails to connect") {
  provider->should_fail_to_connect = true;
  REQUIRE_THROWS_WITH(start(), "could not open port");
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend configure_port passes port settings to the provider") {
  backend.configure_port(1000000, true);
  REQUIRE(provider->configured_baud_rate == 1000000);
  REQUIRE(provider->configured_rts_cts);
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend invokes callback when packet received") {
  bool called = false;
  backend.start([&](const ndx::Packet&) { called = true; });
  provider->simulate_packet(ndx::Packet{});
  REQUIRE(called);
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend start connects with device id") {
  start();
  REQUIRE(provider->connect_requested_for == "ABCD1234");
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend stop sets is_running to false") {
  start();
  stop();
  REQUIRE_FALSE(backend.is_running());
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend stop stops reading without waiting for the provider to disconnect") {
  start();
  stop();
  REQUIRE(provider->stop_reading_called);
  REQUIRE_FALSE(provider->disconnect_called);
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend close disconnects the provider") {
  start();
  stop();
  backend.close();
  REQUIRE(provider->disconnect_called);
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend start throws if already running") {
  start();
  REQUIRE_THROWS_WITH(start(), "UsbBackend: start called while already running");
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend stop throws if not running") {
  REQUIRE_THROWS_WITH(stop(), "UsbBackend: stop called while not running");
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend write forwards bytes to the provider") {
  start();
  std::vector<uint8_t> data{1, 2, 3};
  REQUIRE(backend.write(data.data(), data.size()));
  REQUIRE(provider->written_data == data);
}

TEST_CASE_METHOD(UsbBackendFixture, "UsbBackend start forwards wait_after_connect_ms to the provider") {
  backend.start([](const ndx::Packet&) {}, nullptr, 2000);
  REQUIRE(provider->last_wait_after_connect_ms == 2000);
}
