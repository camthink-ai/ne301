import request from '../request'

/* ISP mode values (match firmware IMAGE_ISP_MODE_*). The value is the scene;
 * the board variant decides which built-in IQ table it maps to. Standard board
 * uses outdoor(0)/indoor(1)/custom(255); the IR board uses day outdoor(0) /
 * day indoor(1) / night(2) / auto(3). The selector options are chosen by board
 * variant (day-night status `configured`), see graphics.tsx. */
export const ISP_MODE_OUTDOOR = 0
export const ISP_MODE_INDOOR = 1
export const ISP_MODE_CUSTOM = 255
export const ISP_MODE_DAY = 0
export const ISP_MODE_NIGHT = 2
export const ISP_MODE_AUTO = 3

export type DayNightSource = 'time' | 'light_sensor'
/** Daytime IQ scene of the IR board: which day profile is used while in DAY. */
export type DayNightScene = 'outdoor' | 'indoor'

export interface DayNightConfig {
    mode: 'day' | 'night' | 'auto'
    day_scene: DayNightScene
    auto_source: DayNightSource
    custom_schedule: {
        start_hour: number
        start_minute: number
        end_hour: number
        end_minute: number
    }
    light_sensor: {
        night_threshold: number
        day_threshold: number
    }
    ir_brightness: number
}

export interface DayNightStatus {
    configured: boolean
    mode: 'day' | 'night' | 'auto'
    control: 'manual' | 'auto'
    source: DayNightSource
    effective_mode: 'day' | 'night' | 'auto'
    day_scene: DayNightScene
    ir_on: boolean
    ir_brightness: number
    ircut_mode: number
    metrics: {
        valid: boolean
        lux: number
        lux_ema: number
        avg_l: number
        avg_l_ema: number
        exposure_us: number
        gain_mdb: number
        light_sensor_percent: number
    }
}

export interface SetHardwareInfoReq {
    brightness: number;
    contrast: number;
    horizontal_flip: boolean;
    vertical_flip: boolean;
    aec: number;
    isp_mode: number;
    /* The following are optional — backend only updates fields that are present
       in the request body. fast_capture_* are edited on the device-tool page. */
    fast_capture_skip_frames?: number;
    fast_capture_resolution?: number;
    fast_capture_jpeg_quality?: number;
    capture_disable_comm?: boolean;
    capture_storage_ai?: boolean;
    /* Motion-blur suppression: AE exposure ceiling in us. 0 = sensor default
       (off), 10000 = anti-blur. Applies live on the running AE. */
    exposure_cap_us?: number;
}
export interface SetLightConfigReq {
    mode: 'auto' | 'custom' | 'off';
    brightness_level: number;
    connected?: boolean;
    /* When true, the device keeps the light in sync with the config above
       for as long as it runs (fill light, regardless of stream viewers),
       and work-time captures stop flashing the light. Wakeup captures are
       unaffected. */
    fill_light_while_streaming?: boolean;
    custom_schedule: {
        start_hour: number;
        start_minute: number;
        end_hour: number;
        end_minute: number;
    }
}

/** FSBL persisted profile ids (see fsbl_app_common.h) */
export type SysClkProfileId = 1 | 2 | 3 | 4;

export interface SysClkConfigRes {
    valid: boolean;
    sys_clk_profile: number;
}

export interface SetSysClkConfigReq {
    sys_clk_profile: SysClkProfileId;
}

const hardwareManagement = {
    getHardwareInfoReq: () => request.get('/api/v1/device/image/config'),
    setHardwareInfoReq: (data: SetHardwareInfoReq) => request.post('/api/v1/device/image/config', data),
    getSysClkConfigReq: () => request.get<SysClkConfigRes>('/api/v1/device/sys-clk/config'),
    setSysClkConfigReq: (data: SetSysClkConfigReq) => request.post('/api/v1/device/sys-clk/config', data),
    getIspProfileExportReq: () => request.get('/api/v1/isp/config/export'),
    postIspProfileImportReq: (body: Record<string, unknown>) => request.post('/api/v1/isp/config/import', body),
    getLightConfigReq: () => request.get('/api/v1/device/light/config'),
    setLightConfigReq: (data: SetLightConfigReq) => request.post('/api/v1/device/light/config', data),
    getDayNightConfigReq: () => request.get<DayNightConfig>('/api/v1/device/day-night/config'),
    setDayNightConfigReq: (
        data: Partial<DayNightConfig>,
        config?: { skipErrorToast?: boolean },
    ) => request.post('/api/v1/device/day-night/config', data, config),
    getDayNightStatusReq: () => request.get<DayNightStatus>('/api/v1/device/day-night/status'),
}

export default hardwareManagement;