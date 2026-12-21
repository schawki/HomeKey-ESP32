export type SystemInfo = {
  deviceName: string,
  version: string,
  uptime: number,
  free_heap: number,
  min_free_heap?: number,
  largest_free_block?: number,
  min_heap_age_s?: number,
  min_heap_hap_clients?: number,
  min_heap_ws_clients?: number,
  min_heap_web_conns?: number,
  min_heap_requests?: string,
  min_heap_wifi_drops?: number,
  hap_clients?: number,
  hap_clients_max?: number,
  wifi_drops?: number,
  reset_reason?: number,
  wifi_ssid: string,
  wifi_rssi: number,
  eth_enabled: boolean,
  log_level: number,
  chip_model: number,
  nfc_connected: boolean,
  mqtt_connected: boolean,
  mqtt_error_code: number,
  mqtt_error_message?: string,
  backlog_max_size: number
};

export const systemInfo : SystemInfo = $state({
  deviceName: '',
  version: '',
  uptime: 0,
  free_heap: 0,
  min_free_heap: 0,
  largest_free_block: 0,
  min_heap_age_s: -1,
  min_heap_hap_clients: -1,
  min_heap_ws_clients: -1,
  min_heap_web_conns: -1,
  min_heap_requests: '',
  min_heap_wifi_drops: 0,
  hap_clients: 0,
  hap_clients_max: 0,
  wifi_drops: 0,
  reset_reason: 0,
  wifi_ssid: '',
  wifi_rssi: 0,
  eth_enabled: false,
  log_level: 2,
  chip_model: 0,
  nfc_connected: false,
  mqtt_connected: false,
  mqtt_error_code: 0,
  backlog_max_size: 0
});

/**
 * Update system information from API response
 */
export function updateSystemInfo(newInfo : Partial<SystemInfo>) {
  Object.assign(systemInfo, newInfo);
}


let loadingState = $state(false);

export function setLoadingState(value: boolean) {
  loadingState = value;
}

export function getLoadingState() {
  return loadingState;
}
