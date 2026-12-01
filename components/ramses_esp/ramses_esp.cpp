#include "ramses_esp.h"
#include "esphome/core/log.h"
#if __has_include("esp_timer.h")
#include "esp_timer.h"
#endif
#include <algorithm>
#include <arpa/inet.h>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

static const char *const TAG = "ramses_esp";

namespace esphome {
namespace ramses_esp {

void RamsesESPComponent::setup() {
  ESP_LOGCONFIG(TAG, "Setting up RAMSES ESP component...");

  this->poller_.set_gateway_address(this->gateway_address_);
  // Active polling runs automatically for registered native entities/discovery
  // unless a TCP client (e.g. ramses_cc) connects and takes over polling.
  this->poller_.set_enabled(true);

  this->radio_mutex_ = xSemaphoreCreateMutex();
  this->rx_msg_queue_ = xQueueCreate(16, sizeof(RamsesMessage));
  this->tx_msg_queue_ = xQueueCreate(8, sizeof(RamsesMessage));

  if (!this->cc1101_.init(SPI2_HOST, this->sck_pin_, this->mosi_pin_,
                          this->miso_pin_, this->cs_pin_)) {
    ESP_LOGE(TAG, "Failed to initialize CC1101 transceiver!");
    this->mark_failed();
    return;
  }

  if (!this->frame_handler_.init(this->uart_num_, this->gdo0_pin_,
                                 this->gdo2_pin_, &this->cc1101_)) {
    ESP_LOGE(TAG, "Failed to initialize RAMSES frame handler!");
    this->mark_failed();
    return;
  }

  this->frame_handler_.set_on_message_callback(
      [this](const RamsesMessage &msg) {
        if (this->rx_msg_queue_ != nullptr) {
          xQueueSend(this->rx_msg_queue_, &msg, 0);
        }
      });

  xTaskCreatePinnedToCore(RamsesESPComponent::radio_task_trampoline,
                          "ramses_radio", 4096, this, 10,
                          &this->radio_task_handle_, 0);

  this->start_tcp_server();
}

void RamsesESPComponent::radio_task_trampoline(void *arg) {
  reinterpret_cast<RamsesESPComponent *>(arg)->radio_task();
}

void RamsesESPComponent::radio_task() {
  ESP_LOGI(TAG, "RAMSES Radio task started");
  while (true) {
    if (!this->paused_) {
      if (xSemaphoreTake(this->radio_mutex_, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (!this->paused_) {
          this->frame_handler_.work();
        }
        xSemaphoreGive(this->radio_mutex_);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(1));
  }
}

void RamsesESPComponent::pause() {
  if (this->paused_)
    return;
  ESP_LOGD(TAG, "Pausing RAMSES Radio for external operation...");
  if (xSemaphoreTake(this->radio_mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
    this->paused_ = true;
    this->frame_handler_.rx_disable();
    this->cc1101_.enter_idle_mode();
  }
}

void RamsesESPComponent::resume() {
  if (!this->paused_)
    return;
  ESP_LOGD(TAG, "Resuming RAMSES Radio reception...");
  this->cc1101_.apply_ramses_config();
  this->frame_handler_.rx_enable();
  this->paused_ = false;
  xSemaphoreGive(this->radio_mutex_);
}

void RamsesESPComponent::start_tcp_server() {
  this->server_fd_ = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
  if (this->server_fd_ < 0) {
    ESP_LOGE(TAG, "Unable to create TCP socket: errno %d", errno);
    return;
  }

  int opt = 1;
  setsockopt(this->server_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
  fcntl(this->server_fd_, F_SETFL, O_NONBLOCK);

  struct sockaddr_in dest_addr = {
      .sin_family = AF_INET,
      .sin_port = htons(this->port_),
      .sin_addr =
          {
              .s_addr = htonl(INADDR_ANY),
          },
  };

  int err =
      bind(this->server_fd_, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
  if (err != 0) {
    ESP_LOGE(TAG, "Socket unable to bind on port %u: errno %d", this->port_,
             errno);
    close(this->server_fd_);
    this->server_fd_ = -1;
    return;
  }

  err = listen(this->server_fd_, 4);
  if (err != 0) {
    ESP_LOGE(TAG, "Error occurred during listen: errno %d", errno);
    close(this->server_fd_);
    this->server_fd_ = -1;
    return;
  }

  ESP_LOGI(TAG, "RAMSES HGI80 TCP Server listening on port %u", this->port_);
}

void RamsesESPComponent::register_polled_device(const RamsesAddress &addr,
                                                PollerDeviceType type) {
  uint64_t now_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000ULL);
  this->poller_.register_device(addr, type, now_ms);
}

void RamsesESPComponent::register_polled_zone(const RamsesAddress &ctl_addr,
                                              uint8_t zone_index,
                                              bool has_sensor) {
  uint64_t now_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000ULL);
  this->poller_.register_zone(ctl_addr, zone_index, has_sensor, now_ms);
}

void RamsesESPComponent::loop() {
  uint64_t now_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000ULL);

  // 1. Drain decoded incoming RAMSES messages from Radio queue
  RamsesMessage rx_msg;
  while (this->rx_msg_queue_ != nullptr &&
         xQueueReceive(this->rx_msg_queue_, &rx_msg, 0) == pdTRUE) {
    this->poller_.on_message(rx_msg, now_ms);
    std::string hgi80 = rx_msg.to_hgi80();
    this->broadcast_hgi80(hgi80);
    for (auto &cb : this->on_message_callbacks_) {
      cb(hgi80);
    }
    for (auto &cb : this->raw_message_callbacks_) {
      cb(rx_msg);
    }
  }

  // 2. Accept and manage TCP clients
  this->handle_tcp_clients();
  this->poller_.set_tcp_client_connected(!this->client_fds_.empty());

  // 3. Process outbound RAMSES messages and scheduled active polls
  if (!this->paused_) {
    this->poller_.tick(now_ms, [this](const RamsesMessage &msg) {
      return this->send_message(msg);
    });
    this->process_tx_queue();
  }
}

bool RamsesESPComponent::send_message(const RamsesMessage &msg) {
  if (this->tx_msg_queue_ == nullptr)
    return false;
  return xQueueSend(this->tx_msg_queue_, &msg, 0) == pdTRUE;
}

void RamsesESPComponent::handle_tcp_clients() {
  if (this->server_fd_ < 0)
    return;

  // Accept new clients
  struct sockaddr_in source_addr;
  socklen_t addr_len = sizeof(source_addr);
  int client_fd =
      accept(this->server_fd_, (struct sockaddr *)&source_addr, &addr_len);
  if (client_fd >= 0) {
    fcntl(client_fd, F_SETFL, O_NONBLOCK);
    this->client_fds_.push_back(client_fd);
    ESP_LOGI(TAG, "TCP Client connected from %s (Total clients: %d)",
             inet_ntoa(source_addr.sin_addr), (int)this->client_fds_.size());
    if (this->client_fds_.size() == 1) {
      ESP_LOGI(TAG, "Active polling paused while TCP client is connected");
    }
  }

  // Read data from existing clients
  for (auto it = this->client_fds_.begin(); it != this->client_fds_.end();) {
    int fd = *it;
    char rx_buffer[256];
    int len = recv(fd, rx_buffer, sizeof(rx_buffer) - 1, 0);
    if (len > 0) {
      rx_buffer[len] = '\0';
      std::string line(rx_buffer);
      // Remove trailing CR/LF
      line.erase(std::remove(line.begin(), line.end(), '\r'), line.end());
      line.erase(std::remove(line.begin(), line.end(), '\n'), line.end());
      if (!line.empty()) {
        ESP_LOGI(TAG, "TCP Rx Command: %s", line.c_str());
        this->send_hgi80_command(line);
      }
      ++it;
    } else if (len == 0 ||
               (len < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
      ESP_LOGI(TAG, "TCP Client disconnected");
      close(fd);
      it = this->client_fds_.erase(it);
      if (this->client_fds_.empty()) {
        ESP_LOGI(TAG, "All TCP clients disconnected; active polling resumed");
      }
    } else {
      ++it;
    }
  }
}

void RamsesESPComponent::broadcast_hgi80(const std::string &hgi80) {
  std::string line = hgi80 + "\r\n";
  for (auto it = this->client_fds_.begin(); it != this->client_fds_.end();) {
    int fd = *it;
    int sent = send(fd, line.c_str(), line.length(), 0);
    if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
      close(fd);
      it = this->client_fds_.erase(it);
    } else {
      ++it;
    }
  }
}

bool RamsesESPComponent::send_hgi80_command(const std::string &cmd) {
  RamsesMessage msg;
  if (!msg.from_hgi80(cmd)) {
    ESP_LOGW(TAG, "Invalid HGI80 command format: %s", cmd.c_str());
    return false;
  }

  if (this->tx_msg_queue_ != nullptr) {
    return xQueueSend(this->tx_msg_queue_, &msg, pdMS_TO_TICKS(100)) == pdTRUE;
  }
  return false;
}

void RamsesESPComponent::process_tx_queue() {
  if (this->tx_msg_queue_ == nullptr)
    return;

  // Enforce CSMA/CD quiet window: wait at least 250ms after receiving an RF
  // packet before transmitting to avoid stepping on reply frames from
  // destination devices
  uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
  if (now_ms - this->frame_handler_.get_last_rx_ms() < 250)
    return;

  RamsesMessage tx_msg;

  if (xQueueReceive(this->tx_msg_queue_, &tx_msg, 0) == pdTRUE) {
    if (xSemaphoreTake(this->radio_mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
      ESP_LOGI(TAG, "Transmitting RAMSES packet: %s",
               tx_msg.to_hgi80().c_str());

      this->frame_handler_.rx_disable();
      this->cc1101_.enter_idle_mode();

      std::vector<uint8_t> raw_frame = tx_msg.to_raw_frame();
      // The FIFO path wrote the bytes without the UART start/stop bits and
      // LSB-first order that RAMSES-II uses on air. Send through the UART
      // into GDO0 in asynchronous serial mode instead, which adds them.
      this->cc1101_.enter_async_tx_mode();
      if (!this->frame_handler_.tx_write(raw_frame)) {
        ESP_LOGW(TAG, "UART TX did not complete");
      }
      // let the last stop bit leave the modulator
      delayMicroseconds(300);

      // Only PKTCTRL0/IOCFG0 changed for TX, so go straight back to RX instead
      // of reloading every register: the destination replies within a few ms.
      this->cc1101_.enter_rx_mode();
      this->frame_handler_.rx_enable();

      xSemaphoreGive(this->radio_mutex_);
    }
  }
}

void RamsesESPComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "RAMSES ESP Transceiver & Gateway:");
  ESP_LOGCONFIG(TAG, "  SCK Pin: GPIO%d", this->sck_pin_);
  ESP_LOGCONFIG(TAG, "  MOSI Pin: GPIO%d", this->mosi_pin_);
  ESP_LOGCONFIG(TAG, "  MISO Pin: GPIO%d", this->miso_pin_);
  ESP_LOGCONFIG(TAG, "  CS Pin: GPIO%d", this->cs_pin_);
  ESP_LOGCONFIG(TAG, "  GDO0 Pin (CC1101 TX): GPIO%d", this->gdo0_pin_);
  if (this->gdo2_pin_ != GPIO_NUM_NC) {
    ESP_LOGCONFIG(TAG, "  GDO2 Pin (CC1101 RX): GPIO%d", this->gdo2_pin_);
  }
  ESP_LOGCONFIG(TAG, "  UART Port: UART%d", this->uart_num_);
  ESP_LOGCONFIG(TAG, "  TCP Server Port: %u", this->port_);
  ESP_LOGCONFIG(TAG, "  Gateway Address: %s",
                this->gateway_address_.to_string().c_str());
  ESP_LOGCONFIG(TAG,
                "  Active Polling: AUTO (paused when TCP client connected)");
}

} // namespace ramses_esp
} // namespace esphome
