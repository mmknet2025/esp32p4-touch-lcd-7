/*
 * Network glue: ConnectivityIface -> esp_wifi/netif, SntpClientIface -> esp_sntp.
 * SPDX-License-Identifier: MIT
 */
#include "glue_audio.hpp"

#include <cstdlib>
#include <ctime>
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "board_wifi.h"
#include "lwip/ip4_addr.h"

static const char *TAG = "glue_net";

namespace glue {

namespace nw = esp_brookesia::hal::network;

// ===========================================================================
// Connectivity
// ===========================================================================
nw::NetworkStatus Connectivity::get_status() const
{
    nw::NetworkStatus s;
    s.interface_type = nw::InterfaceType::WifiStation;
    bool conn = board_wifi_service_is_connected();
    s.link_state = conn ? nw::LinkState::Up : nw::LinkState::Down;
    if (conn) {
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t ip = {};
        if (netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0) {
            s.ip_state = nw::IpState::Ready;
            nw::IpInfo ii;
            ii.ip = ip4addr_ntoa(reinterpret_cast<const ip4_addr_t *>(&ip.ip));
            ii.netmask = ip4addr_ntoa(reinterpret_cast<const ip4_addr_t *>(&ip.netmask));
            ii.gateway = ip4addr_ntoa(reinterpret_cast<const ip4_addr_t *>(&ip.gw));
            esp_netif_dns_info_t dns = {};
            if (esp_netif_get_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK) {
                ii.dns = ip4addr_ntoa(reinterpret_cast<const ip4_addr_t *>(&dns.ip.u_addr.ip4));
            }
            s.ip_info = std::move(ii);
            s.reachability = nw::Reachability::Internet;
        } else {
            s.ip_state = nw::IpState::Acquiring;
        }
    }
    return s;
}

// ===========================================================================
// SntpClient
// ===========================================================================
bool SntpClient::init(const Config &config)
{
    servers_ = config.servers;
    if (servers_.empty()) servers_ = {"ntp.aliyun.com", "pool.ntp.org"};
    if (!config.timezone.empty()) set_timezone(config.timezone);
    if (!esp_sntp_enabled()) {
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        for (size_t i = 0; i < servers_.size() && i < 4; ++i) {
            esp_sntp_setservername(i, servers_[i].c_str());
        }
        esp_sntp_init();
    }
    inited_ = true;
    running_ = true;
    ESP_LOGI(TAG, "SntpClient init (%zu servers)", servers_.size());
    return true;
}

void SntpClient::deinit()
{
    if (esp_sntp_enabled()) esp_sntp_stop();
    inited_ = false;
    running_ = false;
}

bool SntpClient::start()
{
    if (!inited_) return false;
    running_ = true;
    return true;
}

void SntpClient::stop()
{
    running_ = false;  // 保留系统时钟；esp_sntp 轮询继续（低功耗）
}

bool SntpClient::is_initialized() const { return inited_ || esp_sntp_enabled(); }
bool SntpClient::is_running() const { return running_ && esp_sntp_enabled(); }

bool SntpClient::is_time_synced() const
{
    return esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED || time(nullptr) > 1700000000;
}

bool SntpClient::wait_time_sync(uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (!is_time_synced() && waited < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(200));
        waited += 200;
    }
    return is_time_synced();
}

bool SntpClient::set_servers(const std::vector<std::string> &servers)
{
    if (servers.empty()) return false;
    servers_ = servers;
    if (esp_sntp_enabled()) {
        for (size_t i = 0; i < servers_.size() && i < 4; ++i) {
            esp_sntp_setservername(i, servers_[i].c_str());
        }
    }
    return true;
}

bool SntpClient::set_timezone(const std::string &tz)
{
    setenv("TZ", tz.c_str(), 1);
    tzset();
    return true;
}

std::string SntpClient::get_timezone() const
{
    const char *tz = getenv("TZ");
    return tz ? tz : "";
}

} // namespace glue
