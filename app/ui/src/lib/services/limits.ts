import type { HubHttpClient } from './http';

export interface HubLimitsResponse {
  ok?: boolean;
  platform?: string;
  storage_large: boolean;
  storage_total_bytes?: number;
  storage_threshold_bytes?: number;
  ram_mb?: number;
  effective: {
    config_file_max_bytes: number;
    remote_map_file_max: number;
    custom_icon_max_bytes: number;
    custom_icon_max_count: number;
    custom_icon_max_total_bytes: number;
    plugin_upload_max_bytes: number;
    max_ir_devices: number;
    max_activities: number;
    rf_max_activities: number;
    rf_max_devices: number;
    rf_cmd_max: number;
    rf_button_list_max: number;
    rf_act_pages_max: number;
    rf_act_page_name_bytes: number;
    max_activity_steps: number;
    max_input_targets: number;
    ha_max_devices: number;
    max_http_users: number;
    macro_steps_max: number;
    device_delay_max_ms: number;
    step_delay_max_ms: number;
    hw_hold_max_ms: number;
    sleep_timer_max_minutes: number;
    step_cond_leaves: number;
    step_cond_wait_max_ms: number;
  };
  hard_ceilings?: {
    rf_max_activities: number;
    rf_button_list_max: number;
    rf_cmd_max: number;
    rf_icon_max_bytes: number;
    rf_act_pages_max: number;
    rf_act_page_name_bytes: number;
    max_activity_steps: number;
    remote_slot_max: number;
  };
  warnings?: string[];
}

export const DEFAULT_HUB_LIMITS: HubLimitsResponse = {
  storage_large: false,
  effective: {
    config_file_max_bytes: 1_000_000,
    remote_map_file_max: 256 * 1024,
    custom_icon_max_bytes: 16 * 1024,
    custom_icon_max_count: 128,
    custom_icon_max_total_bytes: 512 * 1024,
    plugin_upload_max_bytes: 1024 * 1024,
    max_ir_devices: 96,
    max_activities: 32,
    rf_max_activities: 32,
    rf_max_devices: 32,
    rf_cmd_max: 255,
    rf_button_list_max: 255,
    rf_act_pages_max: 4,
    rf_act_page_name_bytes: 19,
    max_activity_steps: 64,
    max_input_targets: 8,
    ha_max_devices: 64,
    max_http_users: 16,
    macro_steps_max: 32,
    device_delay_max_ms: 10_000,
    step_delay_max_ms: 120_000,
    hw_hold_max_ms: 10_000,
    sleep_timer_max_minutes: 240,
    step_cond_leaves: 8,
    step_cond_wait_max_ms: 30_000,
  },
  warnings: [],
};

/** Reads active Hub limits from `GET /api/limits`, falling back cleanly on older Hubs. */
export async function getHubLimits(http: HubHttpClient): Promise<HubLimitsResponse> {
  try {
    const raw = await http.get<Partial<HubLimitsResponse>>('/api/limits');
    if (raw && raw.effective && typeof raw.effective === 'object') {
      return {
        ...DEFAULT_HUB_LIMITS,
        ...raw,
        storage_large: Boolean(raw.storage_large),
        effective: {
          ...DEFAULT_HUB_LIMITS.effective,
          ...raw.effective,
        },
      };
    }
  } catch {
    // Older Hub firmware without /api/limits falls back to defaults.
  }
  return DEFAULT_HUB_LIMITS;
}
