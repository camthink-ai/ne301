/**
 * @file json_config_nvs.c
 * @brief AI Camera JSON Configuration NVS Storage Implementation
 * @details This file handles the saving and loading of configuration
 * values to and from the NVS (Non-Volatile Storage) system.
 */

#include "json_config_internal.h"
#include "board_hw.h"
#include "version.h"
#include "buffer_mgr.h"
#include "storage.h"
#include <sys/stat.h>
/* communication_type_t for the upload_comm_type range check below. */
#include "communication_service.h"

/* ==================== NVS Storage Implementation ==================== */

// save log configuration to NVS
aicam_result_t json_config_save_log_config_to_nvs(const log_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_uint8(NVS_KEY_LOG_LEVEL, config->log_level);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save log level to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LOG_FILE_SIZE, config->log_file_size_kb);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save log file size to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LOG_FILE_COUNT, config->log_file_count);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save log file count to NVS");

    LOG_CORE_INFO("Log configuration saved to NVS successfully");
    return result;
}

// save ai debug configuration to NVS
aicam_result_t json_config_save_ai_debug_config_to_nvs(const ai_debug_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_bool(NVS_KEY_AI_ENABLE, config->ai_enabled);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save ai enable to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_AI_1_ACTIVE, config->ai_1_active);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save ai_1_active to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_CONFIDENCE, config->confidence_threshold);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save confidence threshold to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_NMS_THRESHOLD, config->nms_threshold);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save nms threshold to NVS");

    aicam_result_t overlay_result = json_config_nvs_write_bool(NVS_KEY_OVERLAY_RESULTS, config->overlay_results);
    if (overlay_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save overlay results to NVS");
        result = overlay_result;
    }

    // Do not overwrite an earlier field's failure status with this write's success
    aicam_result_t interval_result = json_config_nvs_write_uint32(NVS_KEY_INFER_INTERVAL, config->inference_interval_ms);
    if (interval_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save inference interval to NVS");
        result = interval_result;
    }

    LOG_CORE_INFO("AI debug configuration saved to NVS successfully");
    return result;
}

// save work mode configuration to NVS
aicam_result_t json_config_save_work_mode_config_to_nvs(const work_mode_config_t *config)
{
    if (!config)
    {
        LOG_CORE_ERROR("Invalid work mode configuration");
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_uint32(NVS_KEY_WORK_MODE, (uint32_t)config->work_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save work mode to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_IMAGE_MODE_ENABLE, config->image_mode.enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image mode enable to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_VIDEO_STREAM_MODE_ENABLE, config->video_stream_mode.enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save video stream mode enable to NVS");

    // Save RTMP configuration (part of video_stream_mode)
    result = json_config_nvs_write_bool(NVS_KEY_RTMP_ENABLE, config->video_stream_mode.rtmp_enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTMP enable to NVS");

    result = json_config_nvs_write_string(NVS_KEY_RTMP_URL, config->video_stream_mode.rtmp_url);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTMP URL to NVS");

    result = json_config_nvs_write_string(NVS_KEY_RTMP_STREAM_KEY, config->video_stream_mode.rtmp_stream_key);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTMP stream key to NVS");

    /* RTSP server configuration (part of video_stream_mode). The dedicated
     * RTSP APIs write these keys via json_config_set_video_stream_mode, but
     * the config-file import lands in this full save — without these writes
     * imported RTSP settings are silently dropped from NVS. */
    result = json_config_nvs_write_bool(NVS_KEY_RTSP_ENABLE, config->video_stream_mode.rtsp_enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTSP enable to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_RTSP_PORT, (uint32_t)config->video_stream_mode.rtsp_port);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTSP port to NVS");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_AUTH_MODE, config->video_stream_mode.rtsp_auth_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTSP auth mode to NVS");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_USERNAME, config->video_stream_mode.rtsp_username);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTSP username to NVS");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_PASSWORD, config->video_stream_mode.rtsp_password);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save RTSP password to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_PIR_ENABLE, config->pir_trigger.enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir trigger enable to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_PIR_PIN, config->pir_trigger.pin_number);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir pin to NVS");
    result = json_config_nvs_write_uint8(NVS_KEY_PIR_TRIGGER_TYPE, config->pir_trigger.trigger_type);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir trigger type to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_PIR_DEVICE_TYPE, (uint8_t)config->pir_trigger.device_type);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir device type to NVS");

    // Save PIR sensor configuration parameters
    result = json_config_nvs_write_uint8(NVS_KEY_PIR_SENSITIVITY, config->pir_trigger.sensitivity_level);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir sensitivity to NVS");
    
    result = json_config_nvs_write_uint8(NVS_KEY_PIR_IGNORE_TIME, config->pir_trigger.ignore_time_s);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir ignore time to NVS");
    
    result = json_config_nvs_write_uint8(NVS_KEY_PIR_PULSE_COUNT, config->pir_trigger.pulse_count);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir pulse count to NVS");
    
    result = json_config_nvs_write_uint8(NVS_KEY_PIR_WINDOW_TIME, config->pir_trigger.window_time_s);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir window time to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_PIR_DISABLE_PREVIEW, config->pir_trigger.disable_in_preview);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save pir disable in preview to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_TIMER_ENABLE, config->timer_trigger.enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer capture enable to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_TIMER_CAPTURE_MODE, config->timer_trigger.capture_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer capture mode to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_TIMER_INTERVAL, config->timer_trigger.interval_sec);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer interval to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_TIMER_NODE_COUNT, config->timer_trigger.time_node_count);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer node count to NVS");

    // Save time nodes array
    for (int i = 0; i < config->timer_trigger.time_node_count; i++)
    {
        char key_name[32];
        snprintf(key_name, sizeof(key_name), "%s%d", NVS_KEY_TIMER_NODE_PREFIX, i);
        result = json_config_nvs_write_uint32(key_name, config->timer_trigger.time_node[i]);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save timer node %d to NVS", i);
    }

    // Save weekdays array
    for (int i = 0; i < config->timer_trigger.time_node_count; i++)
    {
        char key_name[32];
        snprintf(key_name, sizeof(key_name), "%s%d", NVS_KEY_TIMER_WEEKDAYS_PREFIX, i);
        result = json_config_nvs_write_uint8(key_name, config->timer_trigger.weekdays[i]);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save timer weekday %d to NVS", i);
    }

    // Save timer interval mode and start time
    result = json_config_nvs_write_uint8(NVS_KEY_TIMER_INTERVAL_MODE, config->timer_trigger.interval_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer interval mode to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_TIMER_START_TIME, config->timer_trigger.start_time);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer start time to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_TIMER_END_TIME, config->timer_trigger.end_time);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer end time to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_TIMER_ANCHOR, config->timer_trigger.anchor_time);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timer anchor to NVS");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_URL, config->video_stream_mode.rtsp_server_url);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save rtsp url to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_REMOTE_TRIGGER_ENABLE, config->remote_trigger.enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save remote trigger enable to NVS");

    // Save IO trigger configuration (array of IO_TRIGGER_MAX triggers)
    for (int i = 0; i < IO_TRIGGER_MAX; i++)
    {
        char key_suffix[16];
        snprintf(key_suffix, sizeof(key_suffix), "_%d", i); // e.g., "_0"

        char key_name[32];

        // Use prefix from internal.h (e.g., "io_enable")
        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_ENABLE_PREFIX, key_suffix);
        result = json_config_nvs_write_bool(key_name, config->io_trigger[i].enable);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save io trigger %d enable to NVS", i);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_PIN_PREFIX, key_suffix);
        result = json_config_nvs_write_uint8(key_name, config->io_trigger[i].pin_number);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save io trigger %d pin to NVS", i);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_INPUT_EN_PREFIX, key_suffix);
        result = json_config_nvs_write_bool(key_name, config->io_trigger[i].input_enable);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save io trigger %d input enable to NVS", i);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_OUTPUT_EN_PREFIX, key_suffix);
        result = json_config_nvs_write_bool(key_name, config->io_trigger[i].output_enable);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save io trigger %d output enable to NVS", i);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_INPUT_TYPE_PREFIX, key_suffix);
        result = json_config_nvs_write_uint8(key_name, config->io_trigger[i].input_trigger_type);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save io trigger %d input type to NVS", i);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_OUTPUT_TYPE_PREFIX, key_suffix);
        result = json_config_nvs_write_uint8(key_name, config->io_trigger[i].output_trigger_type);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save io trigger %d output type to NVS", i);
    }
    LOG_CORE_INFO("Work mode configuration saved to NVS successfully");
    return result;
}

// save power mode configuration to NVS
aicam_result_t json_config_save_power_mode_config_to_nvs(const power_mode_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_uint32(NVS_KEY_POWER_CURRENT_MODE, (uint32_t)config->current_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save power current mode to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_POWER_DEFAULT_MODE, (uint32_t)config->default_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save power default mode to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_POWER_TIMEOUT, config->low_power_timeout_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save power timeout to NVS");

    result = json_config_nvs_write_uint64(NVS_KEY_POWER_LAST_ACTIVITY, config->last_activity_time);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save power last activity to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_POWER_SWITCH_COUNT, config->mode_switch_count);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save power switch count to NVS");

    LOG_CORE_INFO("Power mode configuration saved to NVS successfully");
    return result;
}

// save device info configuration to NVS
aicam_result_t json_config_save_device_info_config_to_nvs(const device_info_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_NAME, config->device_name);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save device name to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_MAC, config->mac_address);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MAC address to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_SERIAL, config->serial_number);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save serial number to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_HW_VER, config->hardware_version);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save hardware version to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_FW_VER, config->software_version);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save firmware version to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_CAMERA, config->camera_module);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save camera module to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_EXTENSION, config->extension_modules);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save extension modules to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_STORAGE, config->storage_card_info);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save storage card info to NVS");

    result = json_config_nvs_write_float(NVS_KEY_DEVICE_INFO_STORAGE_PCT, config->storage_usage_percent);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save storage usage percent to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_POWER, config->power_supply_type);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save power supply type to NVS");

    result = json_config_nvs_write_float(NVS_KEY_DEVICE_INFO_BATTERY_PCT, config->battery_percent);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save battery percent to NVS");

    result = json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_COMM, config->communication_type);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save communication type to NVS");

    LOG_CORE_INFO("Device info configuration saved to NVS successfully");
    return result;
}

// Save auth manager configuration to NVS
aicam_result_t json_config_save_auth_mgr_config_to_nvs(const auth_mgr_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }

    aicam_result_t result;

    result = json_config_nvs_write_uint32(NVS_KEY_AUTH_SESSION_TIMEOUT, config->session_timeout_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save auth session timeout to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_AUTH_ENABLE_TIMEOUT, config->enable_session_timeout);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save auth enable timeout to NVS");

    result = json_config_nvs_write_string(NVS_KEY_AUTH_PASSWORD, config->admin_password);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save admin password to NVS");

    LOG_CORE_INFO("Auth manager configuration saved to NVS successfully");
    return result;
}

aicam_result_t json_config_save_webhook_config_to_nvs(const webhook_config_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;

    aicam_result_t result;

    result = json_config_nvs_write_bool(NVS_KEY_WEBHOOK_ENABLE, config->enable);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save webhook enable to NVS");

    result = json_config_nvs_write_string(NVS_KEY_WEBHOOK_URL, config->url);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save webhook URL to NVS");

    result = json_config_nvs_write_string(NVS_KEY_WEBHOOK_AUTH_TYPE, config->auth_type);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save webhook auth_type to NVS");

    result = json_config_nvs_write_string(NVS_KEY_WEBHOOK_SECRET, config->secret);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save webhook secret to NVS");

    LOG_CORE_INFO("Webhook configuration saved to NVS");
    return result;
}

aicam_result_t json_config_load_webhook_from_nvs(webhook_config_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;

    memset(config, 0, sizeof(webhook_config_t));
    snprintf(config->auth_type, sizeof(config->auth_type), "none");

    aicam_bool_t temp_bool;
    if (json_config_nvs_read_bool(NVS_KEY_WEBHOOK_ENABLE, &temp_bool) == AICAM_OK)
        config->enable = temp_bool;

    json_config_nvs_read_string(NVS_KEY_WEBHOOK_URL, config->url, sizeof(config->url));
    json_config_nvs_read_string(NVS_KEY_WEBHOOK_AUTH_TYPE, config->auth_type, sizeof(config->auth_type));
    json_config_nvs_read_string(NVS_KEY_WEBHOOK_SECRET, config->secret, sizeof(config->secret));

    if (config->auth_type[0] == '\0')
        snprintf(config->auth_type, sizeof(config->auth_type), "none");

    return AICAM_OK;
}

/* ==================== Capture-Upload Configuration ==================== */

aicam_result_t json_config_save_capture_upload_to_nvs(const capture_upload_config_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;

    aicam_result_t result = AICAM_OK;
    aicam_result_t r;

    r = json_config_nvs_write_uint32(NVS_KEY_CAPUP_VERSION, config->version);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup version"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_MODE, (uint8_t)config->mode);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup mode"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_STORAGE, (uint8_t)config->storage);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup storage"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_POLICY, (uint8_t)config->policy);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup policy"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_PROTO, (uint8_t)config->upload_protocol);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup proto"); result = r; }

    r = json_config_nvs_write_bool(NVS_KEY_CAPUP_RETRY_EN, config->retry_enable);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup retry_enable"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_RETRY_MAX, config->retry_max_attempts);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup retry_max"); result = r; }

    r = json_config_nvs_write_uint32(NVS_KEY_CAPUP_BATCH_N, (uint32_t)config->batch_count);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup batch_count"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_SCHED_CNT, config->schedule_node_count);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup schedule_count"); result = r; }

    for (uint8_t i = 0; i < CAPTURE_SCHEDULE_MAX_NODES; i++) {
        char key[16];
        snprintf(key, sizeof(key), NVS_KEY_CAPUP_SCHED_MIN_FMT, (unsigned)i);
        r = json_config_nvs_write_uint32(key, (uint32_t)config->schedule_minutes[i]);
        if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup sched[%u]", (unsigned)i); result = r; }
    }

    r = json_config_nvs_write_uint32(NVS_KEY_CAPUP_KEEP_HOURS, config->keep_sent_hours);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup keep_hours"); result = r; }

    r = json_config_nvs_write_uint32(NVS_KEY_CAPUP_MAX_PENDING, config->max_pending_records);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup max_pending"); result = r; }

    r = json_config_nvs_write_uint32(NVS_KEY_CAPUP_FLASH_MAX, config->flash_max_records);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup flash_max"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_COMM_TYPE, (uint8_t)config->upload_comm_type);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup upload_comm_type"); result = r; }

    r = json_config_nvs_write_bool(NVS_KEY_CAPUP_AI_FLT_EN, config->ai_filter_enable);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup ai_filter_enable"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_CAPUP_AI_FLT_TH, config->ai_filter_threshold);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup ai_filter_threshold"); result = r; }

    r = json_config_nvs_write_string(NVS_KEY_CAPUP_AI_FLT_LB, config->ai_filter_labels);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save capup ai_filter_labels"); result = r; }

    LOG_CORE_INFO("Capture-upload configuration saved to NVS");
    return result;
}

aicam_result_t json_config_load_capture_upload_from_nvs(capture_upload_config_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;

    /* Start with defaults, then overlay anything found in NVS. */
    json_config_capture_upload_defaults(config);

    uint32_t u32 = 0;
    uint8_t  u8  = 0;
    aicam_bool_t b = AICAM_FALSE;

    if (json_config_nvs_read_uint32(NVS_KEY_CAPUP_VERSION, &u32) == AICAM_OK) config->version = u32;
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_MODE,    &u8 ) == AICAM_OK) config->mode = (capture_mode_t)u8;
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_STORAGE, &u8 ) == AICAM_OK) config->storage = (capture_storage_t)u8;
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_POLICY,  &u8 ) == AICAM_OK) config->policy = (storage_policy_t)u8;
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_PROTO,   &u8 ) == AICAM_OK) config->upload_protocol = (upload_proto_t)u8;
    if (json_config_nvs_read_bool  (NVS_KEY_CAPUP_RETRY_EN, &b) == AICAM_OK) config->retry_enable = b;
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_RETRY_MAX, &u8) == AICAM_OK) config->retry_max_attempts = u8;
    if (json_config_nvs_read_uint32(NVS_KEY_CAPUP_BATCH_N, &u32) == AICAM_OK) config->batch_count = (uint16_t)u32;
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_SCHED_CNT, &u8) == AICAM_OK) {
        config->schedule_node_count = (u8 > CAPTURE_SCHEDULE_MAX_NODES) ? CAPTURE_SCHEDULE_MAX_NODES : u8;
    }
    for (uint8_t i = 0; i < CAPTURE_SCHEDULE_MAX_NODES; i++) {
        char key[16];
        snprintf(key, sizeof(key), NVS_KEY_CAPUP_SCHED_MIN_FMT, (unsigned)i);
        if (json_config_nvs_read_uint32(key, &u32) == AICAM_OK) {
            config->schedule_minutes[i] = (u32 > 1439) ? 0 : (uint16_t)u32;
        }
    }
    if (json_config_nvs_read_uint32(NVS_KEY_CAPUP_KEEP_HOURS, &u32) == AICAM_OK) config->keep_sent_hours = u32;
    if (json_config_nvs_read_uint32(NVS_KEY_CAPUP_MAX_PENDING, &u32) == AICAM_OK) config->max_pending_records = u32;
    if (json_config_nvs_read_uint32(NVS_KEY_CAPUP_FLASH_MAX, &u32) == AICAM_OK) {
        /* Same normalization as json_config_set_capture_upload_config:
         * 0 or out-of-range = default, floor at min. */
        if (u32 == 0 || u32 > CAPUP_FLASH_RECORDS_MAX) u32 = CAPUP_FLASH_RECORDS_DEFAULT;
        if (u32 < CAPUP_FLASH_RECORDS_MIN) u32 = CAPUP_FLASH_RECORDS_MIN;
        config->flash_max_records = u32;
    }
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_COMM_TYPE, &u8) == AICAM_OK) {
        /* upload_comm_type stores communication_type_t. Compare against the
         * enum's real ceiling, not a hard-coded 4: COMM_TYPE_POE is 4 today,
         * and the stale bound silently reset a saved PoE upload network to
         * default on every reboot. */
        config->upload_comm_type =
            (u8 >= (uint8_t)COMM_TYPE_MAX) ? (uint32_t)COMM_TYPE_NONE : (uint32_t)u8;
    }
    if (json_config_nvs_read_bool  (NVS_KEY_CAPUP_AI_FLT_EN, &b) == AICAM_OK) config->ai_filter_enable = b;
    if (json_config_nvs_read_uint8 (NVS_KEY_CAPUP_AI_FLT_TH, &u8) == AICAM_OK) {
        /* Same normalization as the setter: 0/out-of-range = default. */
        if (u8 == 0 || u8 > CAPUP_AI_FILTER_TH_MAX) u8 = CAPUP_AI_FILTER_TH_DEFAULT;
        if (u8 < CAPUP_AI_FILTER_TH_MIN) u8 = CAPUP_AI_FILTER_TH_MIN;
        config->ai_filter_threshold = u8;
    }
    /* Empty string (key absent) = all labels allowed. */
    (void)json_config_nvs_read_string(NVS_KEY_CAPUP_AI_FLT_LB,
                                      config->ai_filter_labels,
                                      sizeof(config->ai_filter_labels));

    return AICAM_OK;
}

/* ==================== Video Stream Parameters ==================== */

aicam_result_t json_config_save_video_stream_to_nvs(const video_stream_param_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;

    aicam_result_t result = AICAM_OK;
    aicam_result_t r;

    r = json_config_nvs_write_uint32(NVS_KEY_VSTREAM_VERSION, config->version);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save vstream version"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_VSTREAM_RESOLUTION, config->resolution);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save vstream resolution"); result = r; }

    r = json_config_nvs_write_uint32(NVS_KEY_VSTREAM_BITRATE, config->bitrate_kbps);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save vstream bitrate"); result = r; }

    r = json_config_nvs_write_uint8(NVS_KEY_VSTREAM_GOP_SEC, config->gop_sec);
    if (r != AICAM_OK) { LOG_CORE_ERROR("Failed to save vstream gop"); result = r; }

    LOG_CORE_INFO("Video stream parameters saved to NVS");
    return result;
}

aicam_result_t json_config_load_video_stream_from_nvs(video_stream_param_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;

    /* Start with defaults, then overlay anything found in NVS. */
    json_config_video_stream_defaults(config);

    uint32_t u32 = 0;
    uint8_t  u8  = 0;

    if (json_config_nvs_read_uint32(NVS_KEY_VSTREAM_VERSION, &u32) == AICAM_OK) config->version = u32;
    if (json_config_nvs_read_uint8 (NVS_KEY_VSTREAM_RESOLUTION, &u8) == AICAM_OK &&
        u8 <= (uint8_t)STREAM_RES_1080P) {
        config->resolution = u8;
    }
    if (json_config_nvs_read_uint32(NVS_KEY_VSTREAM_BITRATE, &u32) == AICAM_OK &&
        u32 >= VSTREAM_BITRATE_MIN_KBPS && u32 <= VSTREAM_BITRATE_MAX_KBPS) {
        config->bitrate_kbps = u32;
    }
    if (json_config_nvs_read_uint8 (NVS_KEY_VSTREAM_GOP_SEC, &u8) == AICAM_OK &&
        (u8 == 1 || u8 == 2 || u8 == 4)) {
        config->gop_sec = u8;
    }

    return AICAM_OK;
}

#define CERT_DIR              "/certs"
#define WEBHOOK_CA_CERT_PATH  "/certs/webhook_ca.pem"

void json_config_ensure_cert_dir(void)
{
    /* Nothing else creates it on a new flash. Stat first, as upload_coordinator.c
     * does: lfs_mkdir runs a consistency pass before it checks the path exists. */
    struct stat st = {0};
    if (flash_lfs_stat(CERT_DIR, &st) != 0) {
        flash_lfs_mkdir(CERT_DIR);
    }
}

aicam_result_t json_config_get_webhook_ca_cert(char **cert_data, size_t *cert_len)
{
    if (!cert_data || !cert_len) return AICAM_ERROR_INVALID_PARAM;

    *cert_data = NULL;
    *cert_len = 0;

    char path[128] = {0};
    if (json_config_nvs_read_string(NVS_KEY_WEBHOOK_CA_CERT_PATH, path, sizeof(path)) != AICAM_OK || path[0] == '\0') {
        return AICAM_ERROR;
    }

    struct stat st = {0};
    if (flash_lfs_stat(path, &st) != 0 || st.st_size == 0) {
        return AICAM_ERROR;
    }

    char *buf = (char *)buffer_calloc(1, st.st_size + 1);
    if (!buf) return AICAM_ERROR_NO_MEMORY;

    void *fd = flash_lfs_fopen(path, "r");
    if (!fd) {
        buffer_free(buf);
        return AICAM_ERROR;
    }

    int read_len = flash_lfs_fread(fd, buf, st.st_size);
    flash_lfs_fclose(fd);

    if (read_len <= 0 || strncmp(buf, "-----BEGIN", 10) != 0) {
        buffer_free(buf);
        return AICAM_ERROR;
    }

    *cert_data = buf;
    *cert_len = (size_t)read_len;
    return AICAM_OK;
}

aicam_result_t json_config_set_webhook_ca_cert(const char *cert_data, size_t cert_len)
{
    if (!cert_data || cert_len == 0) return AICAM_ERROR_INVALID_PARAM;

    json_config_ensure_cert_dir();
    void *fd = flash_lfs_fopen(WEBHOOK_CA_CERT_PATH, "w");
    if (!fd) {
        LOG_CORE_ERROR("Failed to open webhook CA cert file for writing");
        return AICAM_ERROR;
    }

    int written = flash_lfs_fwrite(fd, cert_data, cert_len);
    flash_lfs_fclose(fd);

    if (written != (int)cert_len) {
        LOG_CORE_ERROR("Failed to write webhook CA cert file (%d/%zu)", written, cert_len);
        flash_lfs_remove(WEBHOOK_CA_CERT_PATH);
        return AICAM_ERROR;
    }

    aicam_result_t result = json_config_nvs_write_string(NVS_KEY_WEBHOOK_CA_CERT_PATH, WEBHOOK_CA_CERT_PATH);
    if (result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save webhook CA cert path to NVS");
        return result;
    }

    LOG_CORE_INFO("Webhook CA certificate saved to %s (%zu bytes)", WEBHOOK_CA_CERT_PATH, cert_len);
    return AICAM_OK;
}

aicam_result_t json_config_delete_webhook_ca_cert(void)
{
    char path[128] = {0};
    json_config_nvs_read_string(NVS_KEY_WEBHOOK_CA_CERT_PATH, path, sizeof(path));

    if (path[0]) {
        flash_lfs_remove(path);
    }

    json_config_nvs_write_string(NVS_KEY_WEBHOOK_CA_CERT_PATH, "");
    LOG_CORE_INFO("Webhook CA certificate deleted");
    return AICAM_OK;
}

// save device service image configuration to NVS
aicam_result_t json_config_save_device_service_image_config_to_nvs(const image_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_BRIGHTNESS, config->brightness);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image brightness to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_CONTRAST, config->contrast);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image contrast to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_IMAGE_HFLIP, config->horizontal_flip);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image horizontal flip to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_IMAGE_VFLIP, config->vertical_flip);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image vertical flip to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_AEC, config->aec);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image AEC to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_ISP_MODE, config->isp_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image ISP mode to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_SKIP_FRAMES, config->startup_skip_frames);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image startup skip frames to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_FAST_SKIP_FRAMES, config->fast_capture_skip_frames);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image fast capture skip frames to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_EXPOSURE_CAP, config->exposure_cap_us);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image exposure cap to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_FAST_RESOLUTION, config->fast_capture_resolution);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image fast capture resolution to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_FAST_JPEG_QUALITY, config->fast_capture_jpeg_quality);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image fast capture JPEG quality to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_RUNTIME_SKIP_FRAMES, config->runtime_capture_skip_frames);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save runtime capture skip frames to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_IMAGE_RUNTIME_JPEG_QUALITY, config->runtime_capture_jpeg_quality);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save runtime capture JPEG quality to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_CAPTURE_DISABLE_COMM, config->capture_disable_comm);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save capture disable comm to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_CAPTURE_STORAGE_AI, config->capture_storage_ai);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save capture storage AI to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_IMAGE_AI_CAPTURE, config->ai_capture_enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save AI capture enable to NVS");

    LOG_CORE_INFO("Device service image configuration saved to NVS successfully");
    return result;
}

// save device service light configuration to NVS
aicam_result_t json_config_save_device_service_light_config_to_nvs(const light_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_bool(NVS_KEY_LIGHT_CONNECTED, config->connected);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light connected to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LIGHT_MODE, (uint32_t)config->mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light mode to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LIGHT_START_HOUR, config->start_hour);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light start hour to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LIGHT_START_MIN, config->start_minute);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light start minute to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LIGHT_END_HOUR, config->end_hour);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light end hour to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LIGHT_END_MIN, config->end_minute);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light end minute to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LIGHT_BRIGHTNESS, config->brightness_level);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light brightness to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_LIGHT_AUTO_TRIGGER, config->auto_trigger_enabled);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light auto trigger to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_LIGHT_THRESHOLD, config->light_threshold);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light threshold to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_LIGHT_FILL_STREAMING, config->fill_light_while_streaming);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light fill-while-streaming to NVS");

    LOG_CORE_INFO("Device service light configuration saved to NVS successfully");
    return result;
}

// save day/night configuration to NVS (IR board feature; dormant on standard)
aicam_result_t json_config_save_day_night_config_to_nvs(const day_night_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_uint32(NVS_KEY_DN_SOURCE, (uint32_t)config->auto_source);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night source to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_TIME_S_H, config->time_start_hour);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night time start hour to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_TIME_S_M, config->time_start_minute);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night time start minute to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_TIME_E_H, config->time_end_hour);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night time end hour to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_TIME_E_M, config->time_end_minute);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night time end minute to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_LS_NIGHT_TH, config->light_sensor_night_threshold);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night light-sensor night threshold to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_LS_DAY_TH, config->light_sensor_day_threshold);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night light-sensor day threshold to NVS");

#if DAY_NIGHT_ISP_STATS_SOURCE_ENABLE
    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_LUX, config->isp_night_enter_lux);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp night lux to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_LUX, config->isp_day_enter_lux);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp day lux to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_EXPO, config->isp_night_enter_exposure_us);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp night exposure to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_GAIN, config->isp_night_enter_gain_mdb);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp night gain to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_AVGL, config->isp_night_enter_avgl);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp night avgl to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_EXPO, config->isp_day_enter_exposure_us);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp day exposure to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_GAIN, config->isp_day_enter_gain_mdb);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp day gain to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_AVGL, config->isp_day_enter_avgl);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp day avgl to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_EMA_NUM, config->isp_ema_alpha_num);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp ema numerator to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_ISP_EMA_DEN, config->isp_ema_alpha_den);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night isp ema denominator to NVS");
#endif

    result = json_config_nvs_write_uint32(NVS_KEY_DN_IR_BRIGHTNESS, config->ir_brightness);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night IR brightness to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_DN_DAY_SCENE, config->day_scene);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night day scene to NVS");

    LOG_CORE_INFO("Day/night configuration saved to NVS successfully");
    return result;
}

// save USB device configuration to NVS
aicam_result_t json_config_save_usb_config_to_nvs(const usb_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = json_config_nvs_write_bool(NVS_KEY_USB_DEVICE_ENABLE, config->device_enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save USB device enable to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_USB_FOLLOW_AP, config->follow_ap);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save USB follow-AP to NVS");

    result = json_config_nvs_write_string(NVS_KEY_USB_IP, config->ip);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save USB IP to NVS");

    result = json_config_nvs_write_string(NVS_KEY_USB_NETMASK, config->netmask);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save USB netmask to NVS");

    LOG_CORE_INFO("USB configuration saved to NVS successfully");
    return result;
}

// save ISP configuration to NVS
aicam_result_t json_config_save_isp_config_to_nvs(const isp_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_bool(NVS_KEY_ISP_VALID, config->valid);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save ISP valid flag to NVS");

    // StatRemoval
    json_config_nvs_write_bool(NVS_KEY_ISP_SR_ENABLE, config->stat_removal_enable);
    json_config_nvs_write_uint32(NVS_KEY_ISP_SR_HEADLINES, config->stat_removal_head_lines);
    json_config_nvs_write_uint32(NVS_KEY_ISP_SR_VALIDLINES, config->stat_removal_valid_lines);

    // Demosaicing
    json_config_nvs_write_bool(NVS_KEY_ISP_DEMO_ENABLE, config->demosaic_enable);
    json_config_nvs_write_uint8(NVS_KEY_ISP_DEMO_TYPE, config->demosaic_type);
    json_config_nvs_write_uint8(NVS_KEY_ISP_DEMO_PEAK, config->demosaic_peak);
    json_config_nvs_write_uint8(NVS_KEY_ISP_DEMO_LINEV, config->demosaic_line_v);
    json_config_nvs_write_uint8(NVS_KEY_ISP_DEMO_LINEH, config->demosaic_line_h);
    json_config_nvs_write_uint8(NVS_KEY_ISP_DEMO_EDGE, config->demosaic_edge);

    // Contrast
    json_config_nvs_write_bool(NVS_KEY_ISP_CONTRAST_ENABLE, config->contrast_enable);
    storage_nvs_write(NVS_USER, NVS_KEY_ISP_CONTRAST_LUT, config->contrast_lut, sizeof(config->contrast_lut));

    // StatArea
    json_config_nvs_write_uint32(NVS_KEY_ISP_STAT_X, config->stat_area_x);
    json_config_nvs_write_uint32(NVS_KEY_ISP_STAT_Y, config->stat_area_y);
    json_config_nvs_write_uint32(NVS_KEY_ISP_STAT_W, config->stat_area_width);
    json_config_nvs_write_uint32(NVS_KEY_ISP_STAT_H, config->stat_area_height);

    // Sensor Gain/Exposure
    json_config_nvs_write_uint32(NVS_KEY_ISP_SENSOR_GAIN, config->sensor_gain);
    json_config_nvs_write_uint32(NVS_KEY_ISP_SENSOR_EXPO, config->sensor_exposure);

    // BadPixel Algo
    json_config_nvs_write_bool(NVS_KEY_ISP_BPA_ENABLE, config->bad_pixel_algo_enable);
    json_config_nvs_write_uint32(NVS_KEY_ISP_BPA_THRESH, config->bad_pixel_algo_threshold);

    // BadPixel Static
    json_config_nvs_write_bool(NVS_KEY_ISP_BP_ENABLE, config->bad_pixel_enable);
    json_config_nvs_write_uint8(NVS_KEY_ISP_BP_STRENGTH, config->bad_pixel_strength);

    // BlackLevel
    json_config_nvs_write_bool(NVS_KEY_ISP_BL_ENABLE, config->black_level_enable);
    json_config_nvs_write_uint8(NVS_KEY_ISP_BL_R, config->black_level_r);
    json_config_nvs_write_uint8(NVS_KEY_ISP_BL_G, config->black_level_g);
    json_config_nvs_write_uint8(NVS_KEY_ISP_BL_B, config->black_level_b);

    // AEC
    json_config_nvs_write_bool(NVS_KEY_ISP_AEC_ENABLE, config->aec_enable);
    json_config_nvs_write_int32(NVS_KEY_ISP_AEC_EXPCOMP, config->aec_exposure_compensation);
    json_config_nvs_write_uint32(NVS_KEY_ISP_AEC_AFLK, config->aec_anti_flicker_freq);

    // AWB (save as binary blob due to large size)
    json_config_nvs_write_bool(NVS_KEY_ISP_AWB_ENABLE, config->awb_enable);
    // AWB data blob: labels + ref_color_temp + gains + ccm + ref_rgb
    typedef struct {
        char label[ISP_AWB_PROFILES_MAX][ISP_AWB_LABEL_MAX_LEN];
        uint32_t ref_color_temp[ISP_AWB_PROFILES_MAX];
        uint32_t gain_r[ISP_AWB_PROFILES_MAX];
        uint32_t gain_g[ISP_AWB_PROFILES_MAX];
        uint32_t gain_b[ISP_AWB_PROFILES_MAX];
        int32_t ccm[ISP_AWB_PROFILES_MAX][3][3];
        uint8_t ref_rgb[ISP_AWB_PROFILES_MAX][3];
    } awb_data_t;
    awb_data_t awb_data;
    memcpy(awb_data.label, config->awb_label, sizeof(awb_data.label));
    memcpy(awb_data.ref_color_temp, config->awb_ref_color_temp, sizeof(awb_data.ref_color_temp));
    memcpy(awb_data.gain_r, config->awb_gain_r, sizeof(awb_data.gain_r));
    memcpy(awb_data.gain_g, config->awb_gain_g, sizeof(awb_data.gain_g));
    memcpy(awb_data.gain_b, config->awb_gain_b, sizeof(awb_data.gain_b));
    memcpy(awb_data.ccm, config->awb_ccm, sizeof(awb_data.ccm));
    memcpy(awb_data.ref_rgb, config->awb_ref_rgb, sizeof(awb_data.ref_rgb));
    storage_nvs_write(NVS_USER, NVS_KEY_ISP_AWB_DATA, &awb_data, sizeof(awb_data));

    // ISP Gain
    json_config_nvs_write_bool(NVS_KEY_ISP_GAIN_ENABLE, config->isp_gain_enable);
    json_config_nvs_write_uint32(NVS_KEY_ISP_GAIN_R, config->isp_gain_r);
    json_config_nvs_write_uint32(NVS_KEY_ISP_GAIN_G, config->isp_gain_g);
    json_config_nvs_write_uint32(NVS_KEY_ISP_GAIN_B, config->isp_gain_b);

    // Color Conversion Matrix
    json_config_nvs_write_bool(NVS_KEY_ISP_CCM_ENABLE, config->color_conv_enable);
    storage_nvs_write(NVS_USER, NVS_KEY_ISP_CCM_DATA, config->color_conv_matrix, sizeof(config->color_conv_matrix));

    // Gamma
    json_config_nvs_write_bool(NVS_KEY_ISP_GAMMA_ENABLE, config->gamma_enable);

    // Sensor Delay
    json_config_nvs_write_uint8(NVS_KEY_ISP_SENSOR_DELAY, config->sensor_delay);

    // Lux Reference (save as binary blob)
    typedef struct {
        uint32_t hl_ref, hl_expo1, hl_expo2;
        uint8_t hl_lum1, hl_lum2;
        uint32_t ll_ref, ll_expo1, ll_expo2;
        uint8_t ll_lum1, ll_lum2;
        float calib_factor;
    } lux_data_t;
    lux_data_t lux_data = {
        .hl_ref = config->lux_hl_ref, .hl_expo1 = config->lux_hl_expo1, .hl_expo2 = config->lux_hl_expo2,
        .hl_lum1 = config->lux_hl_lum1, .hl_lum2 = config->lux_hl_lum2,
        .ll_ref = config->lux_ll_ref, .ll_expo1 = config->lux_ll_expo1, .ll_expo2 = config->lux_ll_expo2,
        .ll_lum1 = config->lux_ll_lum1, .ll_lum2 = config->lux_ll_lum2,
        .calib_factor = config->lux_calib_factor
    };
    storage_nvs_write(NVS_USER, NVS_KEY_ISP_LUX_DATA, &lux_data, sizeof(lux_data));

    LOG_CORE_INFO("ISP configuration saved to NVS successfully");
    return result;
}

// save network service configuration to NVS
aicam_result_t json_config_save_network_service_config_to_nvs(const network_service_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_uint32(NVS_KEY_NETWORK_AP_SLEEP_TIME, config->ap_sleep_time);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save AP sleep time to NVS");

    result = json_config_nvs_write_string(NVS_KEY_NETWORK_SSID, config->ssid);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save network SSID to NVS");

    result = json_config_nvs_write_string(NVS_KEY_NETWORK_PASSWORD, config->password);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save network password to NVS");

    result = json_config_nvs_write_string(NVS_KEY_NETWORK_AP_IP, config->wifi_ap_ip);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save AP IP to NVS");

    result = json_config_nvs_write_string(NVS_KEY_NETWORK_AP_NETMASK, config->wifi_ap_netmask);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save AP netmask to NVS");

    /* Save HaLow last-connected info */
    result = json_config_nvs_write_string(NVS_KEY_HALOW_SSID, config->halow_ssid);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow SSID to NVS");

    result = json_config_nvs_write_string(NVS_KEY_HALOW_PASSWORD, config->halow_password);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow password to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_HALOW_SECURITY, config->halow_security);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow security to NVS");

    result = json_config_nvs_write_string(NVS_KEY_HALOW_COUNTRY_CODE, config->halow_country_code);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow country code to NVS");

    result = json_config_nvs_write_string(NVS_KEY_WIFI_COUNTRY_CODE, config->wifi_country_code);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save WiFi country code to NVS");

    result = json_config_nvs_write_string(NVS_KEY_HALOW_BSSID, config->halow_bssid);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow BSSID to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_HALOW_IP_MODE, config->halow_ip_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow IP mode to NVS");

    {
        uint32_t ip_val = ((uint32_t)config->halow_ip_addr[0] << 24) | ((uint32_t)config->halow_ip_addr[1] << 16) |
                          ((uint32_t)config->halow_ip_addr[2] << 8) | config->halow_ip_addr[3];
        result = json_config_nvs_write_uint32(NVS_KEY_HALOW_IP_ADDR, ip_val);

        uint32_t mask_val = ((uint32_t)config->halow_netmask[0] << 24) | ((uint32_t)config->halow_netmask[1] << 16) |
                            ((uint32_t)config->halow_netmask[2] << 8) | config->halow_netmask[3];
        result = json_config_nvs_write_uint32(NVS_KEY_HALOW_NETMASK, mask_val);

        uint32_t gw_val = ((uint32_t)config->halow_gateway[0] << 24) | ((uint32_t)config->halow_gateway[1] << 16) |
                          ((uint32_t)config->halow_gateway[2] << 8) | config->halow_gateway[3];
        result = json_config_nvs_write_uint32(NVS_KEY_HALOW_GATEWAY, gw_val);
    }

    result = json_config_nvs_write_uint32(NVS_KEY_HALOW_TX_POWER, config->halow_tx_power_dbm);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow TX power to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_HALOW_SCAN_DWELL, config->halow_scan_dwell_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow scan dwell to NVS");

    result = json_config_nvs_write_int32(NVS_KEY_HALOW_RC_MCS, config->halow_rc_mcs);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow rate MCS to NVS");

    result = json_config_nvs_write_int32(NVS_KEY_HALOW_RC_BW, config->halow_rc_bw_mhz);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow rate BW to NVS");

    result = json_config_nvs_write_int32(NVS_KEY_HALOW_RC_GI, config->halow_rc_gi);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow rate GI to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_HALOW_PS_MODE, config->halow_ps_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow PS mode to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_HALOW_JOIN_CHANNEL, config->halow_join_channel);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save HaLow join channel to NVS");

    // Save known_network_count
    result = json_config_nvs_write_uint32(NVS_KEY_NETWORK_KNOWN_COUNT, config->known_network_count);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save known network count to NVS");

    // Save known_networks array (limit to 16)
    uint32_t count = config->known_network_count > 16 ? 16 : config->known_network_count;
    for (unsigned int i = 0; i < count; i++)
    {
        char key_name[32];
        
        snprintf(key_name, sizeof(key_name), "net_%u_ssid", i);
        result = json_config_nvs_write_string(key_name, config->known_networks[i].ssid);
        
        snprintf(key_name, sizeof(key_name), "net_%u_bssid", i);
        result = json_config_nvs_write_string(key_name, config->known_networks[i].bssid);
        
        snprintf(key_name, sizeof(key_name), "net_%u_pwd", i);
        result = json_config_nvs_write_string(key_name, config->known_networks[i].password);
        
        snprintf(key_name, sizeof(key_name), "net_%u_rssi", i);
        result = json_config_nvs_write_int32(key_name, config->known_networks[i].rssi);
        
        snprintf(key_name, sizeof(key_name), "net_%u_ch", i);
        result = json_config_nvs_write_uint32(key_name, config->known_networks[i].channel);
        
        snprintf(key_name, sizeof(key_name), "net_%u_sec", i);
        result = json_config_nvs_write_uint32(key_name, (uint32_t)config->known_networks[i].security);
        
        snprintf(key_name, sizeof(key_name), "net_%u_conn", i);
        result = json_config_nvs_write_bool(key_name, config->known_networks[i].connected);
        
        snprintf(key_name, sizeof(key_name), "net_%u_known", i);
        result = json_config_nvs_write_bool(key_name, config->known_networks[i].is_known);
        
        snprintf(key_name, sizeof(key_name), "net_%u_time", i);
        result = json_config_nvs_write_uint32(key_name, config->known_networks[i].last_connected_time);
    }
    
    // Save communication type settings
    result = json_config_nvs_write_uint32(NVS_KEY_COMM_PREFERRED_TYPE, config->preferred_comm_type);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save preferred comm type to NVS");
    
    result = json_config_nvs_write_bool(NVS_KEY_COMM_AUTO_PRIORITY, config->enable_auto_priority);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save auto priority to NVS");
    
    // Save cellular configuration
    result = json_config_nvs_write_string(NVS_KEY_CELLULAR_APN, config->cellular.apn);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular APN to NVS");
    
    result = json_config_nvs_write_string(NVS_KEY_CELLULAR_USERNAME, config->cellular.username);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular username to NVS");
    
    result = json_config_nvs_write_string(NVS_KEY_CELLULAR_PASSWORD, config->cellular.password);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular password to NVS");
    
    result = json_config_nvs_write_string(NVS_KEY_CELLULAR_PIN, config->cellular.pin_code);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular PIN to NVS");
    
    result = json_config_nvs_write_uint8(NVS_KEY_CELLULAR_AUTH, config->cellular.authentication);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular authentication to NVS");
    
    result = json_config_nvs_write_bool(NVS_KEY_CELLULAR_ROAMING, config->cellular.enable_roaming);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular roaming to NVS");

    // Save cellular operator
    result = json_config_nvs_write_uint8(NVS_KEY_CELLULAR_OPERATOR, config->cellular.operator);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular operator to NVS");

    // Save cellular PLMN
    result = json_config_nvs_write_string(NVS_KEY_CELLULAR_PLMN, config->cellular.plmn);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save cellular PLMN to NVS");

    // Save PoE configuration
    aicam_result_t poe_result = json_config_save_poe_config_to_nvs(&config->poe);
    if (poe_result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save PoE configuration to NVS");

    // Save NTP time-sync configuration
    aicam_result_t ntp_result = json_config_save_ntp_config_to_nvs(&config->ntp);
    if (ntp_result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save NTP configuration to NVS");

    LOG_CORE_INFO("Network service configuration saved to NVS successfully");
    return result;
}

// Save PoE configuration to NVS
aicam_result_t json_config_save_poe_config_to_nvs(const poe_config_persist_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    // IP Mode
    result = json_config_nvs_write_uint32(NVS_KEY_POE_IP_MODE, (uint32_t)config->ip_mode);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save PoE IP mode to NVS");

    // Static IP configuration (stored as 4-byte arrays converted to uint32)
    uint32_t ip_val = ((uint32_t)config->ip_addr[0] << 24) | ((uint32_t)config->ip_addr[1] << 16) |
                      ((uint32_t)config->ip_addr[2] << 8) | config->ip_addr[3];
    result = json_config_nvs_write_uint32(NVS_KEY_POE_IP_ADDR, ip_val);
    
    uint32_t mask_val = ((uint32_t)config->netmask[0] << 24) | ((uint32_t)config->netmask[1] << 16) |
                        ((uint32_t)config->netmask[2] << 8) | config->netmask[3];
    result = json_config_nvs_write_uint32(NVS_KEY_POE_NETMASK, mask_val);
    
    uint32_t gw_val = ((uint32_t)config->gateway[0] << 24) | ((uint32_t)config->gateway[1] << 16) |
                      ((uint32_t)config->gateway[2] << 8) | config->gateway[3];
    result = json_config_nvs_write_uint32(NVS_KEY_POE_GATEWAY, gw_val);
    
    uint32_t dns1_val = ((uint32_t)config->dns_primary[0] << 24) | ((uint32_t)config->dns_primary[1] << 16) |
                        ((uint32_t)config->dns_primary[2] << 8) | config->dns_primary[3];
    result = json_config_nvs_write_uint32(NVS_KEY_POE_DNS_PRIMARY, dns1_val);
    
    uint32_t dns2_val = ((uint32_t)config->dns_secondary[0] << 24) | ((uint32_t)config->dns_secondary[1] << 16) |
                        ((uint32_t)config->dns_secondary[2] << 8) | config->dns_secondary[3];
    result = json_config_nvs_write_uint32(NVS_KEY_POE_DNS_SECONDARY, dns2_val);
    
    result = json_config_nvs_write_string(NVS_KEY_POE_HOSTNAME, config->hostname);

    // DHCP settings
    result = json_config_nvs_write_uint32(NVS_KEY_POE_DHCP_TIMEOUT, config->dhcp_timeout_ms);
    result = json_config_nvs_write_uint32(NVS_KEY_POE_DHCP_RETRY_COUNT, config->dhcp_retry_count);
    result = json_config_nvs_write_uint32(NVS_KEY_POE_DHCP_RETRY_INTERVAL, config->dhcp_retry_interval_ms);

    // Recovery settings
    result = json_config_nvs_write_uint32(NVS_KEY_POE_RECOVERY_DELAY, config->power_recovery_delay_ms);
    result = json_config_nvs_write_bool(NVS_KEY_POE_AUTO_RECONNECT, config->auto_reconnect);
    result = json_config_nvs_write_bool(NVS_KEY_POE_PERSIST_LAST_IP, config->persist_last_ip);
    
    uint32_t last_ip_val = ((uint32_t)config->last_dhcp_ip[0] << 24) | ((uint32_t)config->last_dhcp_ip[1] << 16) |
                           ((uint32_t)config->last_dhcp_ip[2] << 8) | config->last_dhcp_ip[3];
    result = json_config_nvs_write_uint32(NVS_KEY_POE_LAST_DHCP_IP, last_ip_val);

    // Validation settings
    result = json_config_nvs_write_bool(NVS_KEY_POE_VALIDATE_GATEWAY, config->validate_gateway);
    result = json_config_nvs_write_bool(NVS_KEY_POE_DETECT_CONFLICT, config->detect_ip_conflict);

    LOG_CORE_INFO("PoE configuration saved to NVS successfully");
    return AICAM_OK;
}

// Save NTP time-sync configuration to NVS
aicam_result_t json_config_save_ntp_config_to_nvs(const ntp_config_persist_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    static const char *ntp_server_keys[NTP_SERVER_MAX_COUNT] = {
        NVS_KEY_NTP_SERVER_0, NVS_KEY_NTP_SERVER_1,
        NVS_KEY_NTP_SERVER_2, NVS_KEY_NTP_SERVER_3,
    };

    result = json_config_nvs_write_bool(NVS_KEY_NTP_ENABLE, config->enable);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save NTP enable to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_NTP_SERVER_COUNT, config->server_count);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save NTP server count to NVS");

    for (int i = 0; i < NTP_SERVER_MAX_COUNT; i++)
    {
        result = json_config_nvs_write_string(ntp_server_keys[i], config->servers[i]);
        if (result != AICAM_OK)
            LOG_CORE_ERROR("Failed to save NTP server %d to NVS", i);
    }

    LOG_CORE_INFO("NTP configuration saved to NVS successfully");
    return AICAM_OK;
}

// Load NTP time-sync configuration from NVS
aicam_result_t json_config_load_ntp_config_from_nvs(ntp_config_persist_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }

    static const char *ntp_server_keys[NTP_SERVER_MAX_COUNT] = {
        NVS_KEY_NTP_SERVER_0, NVS_KEY_NTP_SERVER_1,
        NVS_KEY_NTP_SERVER_2, NVS_KEY_NTP_SERVER_3,
    };

    json_config_nvs_read_bool(NVS_KEY_NTP_ENABLE, &config->enable);

    uint32_t temp_val = 0;
    if (json_config_nvs_read_uint32(NVS_KEY_NTP_SERVER_COUNT, &temp_val) == AICAM_OK)
    {
        config->server_count = (temp_val > NTP_SERVER_MAX_COUNT) ? NTP_SERVER_MAX_COUNT
                                                                 : (uint8_t)temp_val;
    }
    else
    {
        json_config_nvs_write_uint32(NVS_KEY_NTP_SERVER_COUNT, config->server_count);
    }

    for (int i = 0; i < NTP_SERVER_MAX_COUNT; i++)
    {
        if (json_config_nvs_read_string(ntp_server_keys[i], config->servers[i],
                                        sizeof(config->servers[i])) != AICAM_OK)
        {
            /* Key absent (first boot after OTA): keep the default_config
             * value already primed in *config and persist it, so a later
             * partial write never sees a missing slot. */
            json_config_nvs_write_string(ntp_server_keys[i], config->servers[i]);
        }
    }

    /* Defense against corrupt data: enabled sync with no usable server falls
     * back to the compiled defaults (default_config already primed config). */
    uint8_t usable = 0;
    for (int i = 0; i < config->server_count; i++)
    {
        if (config->servers[i][0] != '\0') usable++;
    }
    if (config->enable && usable == 0)
    {
        LOG_CORE_WARN("NTP enabled but no usable server in NVS, using defaults");
        config->server_count = 3;
        strncpy(config->servers[0], "time.windows.com", sizeof(config->servers[0]) - 1);
        strncpy(config->servers[1], "pool.ntp.org", sizeof(config->servers[1]) - 1);
        strncpy(config->servers[2], "time1.google.com", sizeof(config->servers[2]) - 1);
        config->servers[3][0] = '\0';
    }

    return AICAM_OK;
}

// Load PoE configuration from NVS
aicam_result_t json_config_load_poe_config_from_nvs(poe_config_persist_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }

    uint32_t temp_val = 0;

    // IP Mode
    if (json_config_nvs_read_uint32(NVS_KEY_POE_IP_MODE, &temp_val) == AICAM_OK)
        config->ip_mode = (poe_ip_mode_t)temp_val;

    // Static IP configuration
    if (json_config_nvs_read_uint32(NVS_KEY_POE_IP_ADDR, &temp_val) == AICAM_OK) {
        config->ip_addr[0] = (temp_val >> 24) & 0xFF;
        config->ip_addr[1] = (temp_val >> 16) & 0xFF;
        config->ip_addr[2] = (temp_val >> 8) & 0xFF;
        config->ip_addr[3] = temp_val & 0xFF;
    }
    
    if (json_config_nvs_read_uint32(NVS_KEY_POE_NETMASK, &temp_val) == AICAM_OK) {
        config->netmask[0] = (temp_val >> 24) & 0xFF;
        config->netmask[1] = (temp_val >> 16) & 0xFF;
        config->netmask[2] = (temp_val >> 8) & 0xFF;
        config->netmask[3] = temp_val & 0xFF;
    }
    
    if (json_config_nvs_read_uint32(NVS_KEY_POE_GATEWAY, &temp_val) == AICAM_OK) {
        config->gateway[0] = (temp_val >> 24) & 0xFF;
        config->gateway[1] = (temp_val >> 16) & 0xFF;
        config->gateway[2] = (temp_val >> 8) & 0xFF;
        config->gateway[3] = temp_val & 0xFF;
    }
    
    if (json_config_nvs_read_uint32(NVS_KEY_POE_DNS_PRIMARY, &temp_val) == AICAM_OK) {
        config->dns_primary[0] = (temp_val >> 24) & 0xFF;
        config->dns_primary[1] = (temp_val >> 16) & 0xFF;
        config->dns_primary[2] = (temp_val >> 8) & 0xFF;
        config->dns_primary[3] = temp_val & 0xFF;
    }
    
    if (json_config_nvs_read_uint32(NVS_KEY_POE_DNS_SECONDARY, &temp_val) == AICAM_OK) {
        config->dns_secondary[0] = (temp_val >> 24) & 0xFF;
        config->dns_secondary[1] = (temp_val >> 16) & 0xFF;
        config->dns_secondary[2] = (temp_val >> 8) & 0xFF;
        config->dns_secondary[3] = temp_val & 0xFF;
    }
    
    json_config_nvs_read_string(NVS_KEY_POE_HOSTNAME, config->hostname, sizeof(config->hostname));

    // DHCP settings
    json_config_nvs_read_uint32(NVS_KEY_POE_DHCP_TIMEOUT, &config->dhcp_timeout_ms);
    json_config_nvs_read_uint32(NVS_KEY_POE_DHCP_RETRY_COUNT, &config->dhcp_retry_count);
    json_config_nvs_read_uint32(NVS_KEY_POE_DHCP_RETRY_INTERVAL, &config->dhcp_retry_interval_ms);

    // Recovery settings
    json_config_nvs_read_uint32(NVS_KEY_POE_RECOVERY_DELAY, &config->power_recovery_delay_ms);
    json_config_nvs_read_bool(NVS_KEY_POE_AUTO_RECONNECT, &config->auto_reconnect);
    json_config_nvs_read_bool(NVS_KEY_POE_PERSIST_LAST_IP, &config->persist_last_ip);
    
    if (json_config_nvs_read_uint32(NVS_KEY_POE_LAST_DHCP_IP, &temp_val) == AICAM_OK) {
        config->last_dhcp_ip[0] = (temp_val >> 24) & 0xFF;
        config->last_dhcp_ip[1] = (temp_val >> 16) & 0xFF;
        config->last_dhcp_ip[2] = (temp_val >> 8) & 0xFF;
        config->last_dhcp_ip[3] = temp_val & 0xFF;
    }

    // Validation settings
    json_config_nvs_read_bool(NVS_KEY_POE_VALIDATE_GATEWAY, &config->validate_gateway);
    json_config_nvs_read_bool(NVS_KEY_POE_DETECT_CONFLICT, &config->detect_ip_conflict);

    return AICAM_OK;
}

static aicam_result_t save_mqtt_base_config_to_nvs(const mqtt_base_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_PROTOCOL_VER, config->protocol_ver);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT protocol version to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_HOST, config->hostname);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT hostname to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_PORT, config->port);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT port to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_ID, config->client_id);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT client ID to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_CLEAN_SESSION, config->clean_session);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT clean session to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_KEEPALIVE, config->keepalive);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT keepalive to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_USERNAME, config->username);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT username to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_PASSWORD, config->password);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT password to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CA_CERT_PATH, config->ca_cert_path);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT CA certificate path to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CA_CERT_DATA, config->ca_cert_data);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT CA certificate data to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_CA_CERT_LEN, config->ca_cert_len);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT CA certificate length to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_CERT_PATH, config->client_cert_path);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT client certificate path to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_CERT_DATA, config->client_cert_data);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT client certificate data to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_CLIENT_CERT_LEN, config->client_cert_len);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT client certificate length to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_KEY_PATH, config->client_key_path);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT client key path to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_KEY_DATA, config->client_key_data);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT client key data to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_CLIENT_KEY_LEN, config->client_key_len);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT client key length to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_VERIFY_HOSTNAME, config->verify_hostname);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT verify hostname to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_LWT_TOPIC, config->lwt_topic);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT LWT topic to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_LWT_MESSAGE, config->lwt_message);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT LWT message to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_LWT_MSG_LEN, config->lwt_msg_len);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT LWT message length to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_LWT_QOS, config->lwt_qos);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT LWT QoS to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_LWT_RETAIN, config->lwt_retain);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT LWT retain to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_TASK_PRIORITY, config->task_priority);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT task priority to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_TASK_STACK, config->task_stack_size);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT task stack size to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_DISABLE_RECONNECT, config->disable_auto_reconnect);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT disable auto reconnect to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_OUTBOX_LIMIT, config->outbox_limit);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT outbox limit to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_OUTBOX_RESEND_IV, config->outbox_resend_interval_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT outbox resend interval to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_OUTBOX_EXPIRE, config->outbox_expired_timeout_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT outbox expired timeout to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_RECONNECT_INTERVAL, config->reconnect_interval_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT reconnect interval to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_TIMEOUT, config->timeout_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT timeout to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_BUFFER_SIZE, config->buffer_size);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT buffer size to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_TX_BUF_SIZE, config->tx_buf_size);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT TX buffer size to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_RX_BUF_SIZE, config->rx_buf_size);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT RX buffer size to NVS");

    LOG_CORE_INFO("MQTT base service configuration saved to NVS successfully");
    return result;
}

// save mqtt service configuration to NVS
aicam_result_t json_config_save_mqtt_service_config_to_nvs(const mqtt_service_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }
    aicam_result_t result = AICAM_OK;

    // base configuration
    result = save_mqtt_base_config_to_nvs(&config->base_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT base configuration to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_RECV_TOPIC, config->data_receive_topic);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT data receive topic to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_REPORT_TOPIC, config->data_report_topic);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT data report topic to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_STATUS_TOPIC, config->status_topic);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT status topic to NVS");

    result = json_config_nvs_write_string(NVS_KEY_MQTT_CMD_TOPIC, config->command_topic);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT command topic to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_RECV_QOS, config->data_receive_qos);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT data receive QoS to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_REPORT_QOS, config->data_report_qos);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT data report QoS to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_STATUS_QOS, config->status_qos);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT status QoS to NVS");

    result = json_config_nvs_write_uint8(NVS_KEY_MQTT_CMD_QOS, config->command_qos);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT command QoS to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_MQTT_AUTO_SUB_RECV, config->auto_subscribe_receive);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT auto subscribe receive to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_MQTT_AUTO_SUB_CMD, config->auto_subscribe_command);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT auto subscribe command to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_MQTT_ENABLE_STATUS, config->enable_status_report);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT enable status report to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_STATUS_INTERVAL, config->status_report_interval_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT status report interval to NVS");

    result = json_config_nvs_write_bool(NVS_KEY_MQTT_ENABLE_HEARTBEAT, config->enable_heartbeat);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT enable heartbeat to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MQTT_HEARTBEAT_INTERVAL, config->heartbeat_interval_ms);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT heartbeat interval to NVS");

    // Do not overwrite an earlier field's failure status with this write's success
    aicam_result_t write_res = json_config_nvs_write_uint8(NVS_KEY_MQTT_REPORT_CONTENT, config->report_content);
    if (write_res != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save MQTT report content mode to NVS");
        result = write_res;
    }

    // Do not overwrite an earlier field's failure status with these writes' success
    aicam_result_t telemetry_result = json_config_nvs_write_bool(NVS_KEY_MQTT_TELEMETRY_ENABLE, config->telemetry_enabled);
    if (telemetry_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save MQTT telemetry enable to NVS");
        result = telemetry_result;
    }

    telemetry_result = json_config_nvs_write_string(NVS_KEY_MQTT_TELEMETRY_TOPIC, config->telemetry_topic);
    if (telemetry_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save MQTT telemetry topic to NVS");
        result = telemetry_result;
    }

    telemetry_result = json_config_nvs_write_uint8(NVS_KEY_MQTT_TELEMETRY_QOS, config->telemetry_qos);
    if (telemetry_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save MQTT telemetry qos to NVS");
        result = telemetry_result;
    }

    telemetry_result = json_config_nvs_write_uint8(NVS_KEY_MQTT_TELEMETRY_FORMAT, config->telemetry_format);
    if (telemetry_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save MQTT telemetry format to NVS");
        result = telemetry_result;
    }

    telemetry_result = json_config_nvs_write_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_MS, config->telemetry_batch_ms);
    if (telemetry_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save MQTT telemetry batch ms to NVS");
        result = telemetry_result;
    }

    telemetry_result = json_config_nvs_write_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_BYTES, config->telemetry_batch_bytes);
    if (telemetry_result != AICAM_OK) {
        LOG_CORE_ERROR("Failed to save MQTT telemetry batch bytes to NVS");
        result = telemetry_result;
    }

    LOG_CORE_INFO("MQTT full service configuration saved to NVS successfully");
    return result;
}

/*=================== Video Stream Mode Configuration NVS Implementation ====================*/

aicam_result_t json_config_get_video_stream_mode(video_stream_mode_config_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;
    
    aicam_result_t result;
    aicam_bool_t temp_bool;
    
    result = json_config_nvs_read_bool(NVS_KEY_VIDEO_STREAM_MODE_ENABLE, &temp_bool);
    if (result == AICAM_OK) config->enable = temp_bool;
    
    result = json_config_nvs_read_string(NVS_KEY_RTSP_URL, config->rtsp_server_url, sizeof(config->rtsp_server_url));
    if (result != AICAM_OK) config->rtsp_server_url[0] = '\0';
    
    result = json_config_nvs_read_bool(NVS_KEY_RTMP_ENABLE, &temp_bool);
    if (result == AICAM_OK) config->rtmp_enable = temp_bool;
    
    result = json_config_nvs_read_string(NVS_KEY_RTMP_URL, config->rtmp_url, sizeof(config->rtmp_url));
    if (result != AICAM_OK) config->rtmp_url[0] = '\0';
    
    result = json_config_nvs_read_string(NVS_KEY_RTMP_STREAM_KEY, config->rtmp_stream_key, sizeof(config->rtmp_stream_key));
    if (result != AICAM_OK) config->rtmp_stream_key[0] = '\0';

    // RTSP server configuration
    result = json_config_nvs_read_bool(NVS_KEY_RTSP_ENABLE, &temp_bool);
    if (result == AICAM_OK) config->rtsp_enable = temp_bool;

    {
        uint32_t temp_port;
        result = json_config_nvs_read_uint32(NVS_KEY_RTSP_PORT, &temp_port);
        if (result == AICAM_OK) config->rtsp_port = (uint16_t)temp_port;
        else config->rtsp_port = 554;
    }

    result = json_config_nvs_read_string(NVS_KEY_RTSP_AUTH_MODE, config->rtsp_auth_mode, sizeof(config->rtsp_auth_mode));
    if (result != AICAM_OK) snprintf(config->rtsp_auth_mode, sizeof(config->rtsp_auth_mode), "none");

    result = json_config_nvs_read_string(NVS_KEY_RTSP_USERNAME, config->rtsp_username, sizeof(config->rtsp_username));
    if (result != AICAM_OK) config->rtsp_username[0] = '\0';

    result = json_config_nvs_read_string(NVS_KEY_RTSP_PASSWORD, config->rtsp_password, sizeof(config->rtsp_password));
    if (result != AICAM_OK) config->rtsp_password[0] = '\0';

    return AICAM_OK;
}

aicam_result_t json_config_set_video_stream_mode(const video_stream_mode_config_t *config)
{
    if (!config) return AICAM_ERROR_INVALID_PARAM;

    aicam_result_t result = AICAM_OK;

    result = json_config_nvs_write_bool(NVS_KEY_VIDEO_STREAM_MODE_ENABLE, config->enable);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save video stream mode enable");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_URL, config->rtsp_server_url);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTSP URL");

    result = json_config_nvs_write_bool(NVS_KEY_RTMP_ENABLE, config->rtmp_enable);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTMP enable");

    result = json_config_nvs_write_string(NVS_KEY_RTMP_URL, config->rtmp_url);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTMP URL");

    result = json_config_nvs_write_string(NVS_KEY_RTMP_STREAM_KEY, config->rtmp_stream_key);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTMP stream key");

    // RTSP server configuration
    result = json_config_nvs_write_bool(NVS_KEY_RTSP_ENABLE, config->rtsp_enable);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTSP enable");

    result = json_config_nvs_write_uint32(NVS_KEY_RTSP_PORT, (uint32_t)config->rtsp_port);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTSP port");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_AUTH_MODE, config->rtsp_auth_mode);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTSP auth mode");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_USERNAME, config->rtsp_username);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTSP username");

    result = json_config_nvs_write_string(NVS_KEY_RTSP_PASSWORD, config->rtsp_password);
    if (result != AICAM_OK) LOG_CORE_ERROR("Failed to save RTSP password");

    LOG_CORE_INFO("Video stream mode configuration saved");

    /* Sync the RAM copy: other save paths (work-mode config full write,
     * e.g. the pre-sleep save) rewrite these NVS keys from current_config;
     * without this they would clobber the values just saved above. */
    if (g_json_config_ctx.initialized) {
        g_json_config_ctx.current_config.work_mode_config.video_stream_mode = *config;
    }
    return AICAM_OK;
}

aicam_result_t json_config_save_to_nvs(const aicam_global_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR_INVALID_PARAM;
    }

    aicam_result_t result;

    // Save basic configuration information
    result = json_config_nvs_write_uint32(NVS_KEY_CONFIG_VERSION, config->config_version);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save config version to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_MAGIC_NUMBER, config->magic_number);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save magic number to NVS");

    result = json_config_nvs_write_uint32(NVS_KEY_CHECKSUM, config->checksum);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save checksum to NVS");

    result = json_config_nvs_write_uint64(NVS_KEY_TIMESTAMP, config->timestamp);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save timestamp to NVS");

    // Save log configuration
    result = json_config_save_log_config_to_nvs(&config->log_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save log configuration to NVS");

    // Save ai debug configuration
    result = json_config_save_ai_debug_config_to_nvs(&config->ai_debug);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save ai debug configuration to NVS");

    // Save work mode configuration
    result = json_config_save_work_mode_config_to_nvs(&config->work_mode_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save work mode configuration to NVS");

    // Save power mode configuration
    result = json_config_save_power_mode_config_to_nvs(&config->power_mode_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save power mode configuration to NVS");

    // Save device info configuration
    result = json_config_save_device_info_config_to_nvs(&config->device_info);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save device info configuration to NVS");

    // Save device service configuration - image config
    result = json_config_save_device_service_image_config_to_nvs(&config->device_service.image_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save image configuration to NVS");

    /* Custom ISP IQ block (isp_valid, lux blob, etc.). Required on factory reset so old NVS tuning
     * does not survive after defaults (device_service.isp_config is zeroed in default_config). */
    result = json_config_save_isp_config_to_nvs(&config->device_service.isp_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save ISP configuration to NVS");

    // Save device service configuration - light config
    result = json_config_save_device_service_light_config_to_nvs(&config->device_service.light_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save light configuration to NVS");

    // Save device service configuration - day/night config (IR board)
    result = json_config_save_day_night_config_to_nvs(&config->device_service.day_night_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save day/night configuration to NVS");
    // Save USB device configuration
    result = json_config_save_usb_config_to_nvs(&config->usb_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save USB configuration to NVS");

    // Save network service configuration
    result = json_config_save_network_service_config_to_nvs(&config->network_service);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save network configuration to NVS");

    // Save MQTT service configuration - base config (persistable, no pointers)
    result = json_config_save_mqtt_service_config_to_nvs(&config->mqtt_service);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save MQTT service configuration to NVS");

    // Note: RTMP config is now part of video_stream_mode, saved via work_mode_config

    // Save auth manager configuration
    result = json_config_save_auth_mgr_config_to_nvs(&config->auth_mgr);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save auth manager configuration to NVS");

    // Save webhook configuration
    result = json_config_save_webhook_config_to_nvs(&config->webhook_config);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save webhook configuration to NVS");

    // Save capture-upload configuration
    result = json_config_save_capture_upload_to_nvs(&config->capture_upload);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save capture-upload configuration to NVS");

    // Save live video stream parameters
    result = json_config_save_video_stream_to_nvs(&config->video_stream);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to save video stream parameters to NVS");

    LOG_CORE_INFO("All config saved to NVS successfully");
    return AICAM_OK;
}

aicam_result_t json_config_load_from_nvs(aicam_global_config_t *config)
{
    if (!config)
    {
        return AICAM_ERROR;
    }

    // First load default configuration as a base
    memcpy(config, &default_config, sizeof(aicam_global_config_t));

    aicam_result_t result;
    int32_t temp_int32;
    uint32_t temp_uint32;
    uint64_t temp_uint64;
    uint8_t temp_uint8;
    aicam_bool_t temp_bool;
    bool is_first_boot = false;

    // Check magic number to detect first boot
    result = json_config_nvs_read_uint32(NVS_KEY_MAGIC_NUMBER, &temp_uint32);
    if (result != AICAM_OK || temp_uint32 != 0x41494341) {  // "AICA"
        is_first_boot = true;
        LOG_CORE_INFO("First boot detected, will initialize NVS with defaults");
    }

    // Load basic configuration information
    result = json_config_nvs_read_uint32(NVS_KEY_CONFIG_VERSION, &temp_uint32);
    if (result == AICAM_OK) {
        config->config_version = temp_uint32;
        /* Forward-migrate a stored old version: the schema is backward
         * compatible (imports of older-version files are still accepted),
         * so the marker is simply raised to CURRENT — otherwise a device
         * last saved by an older build keeps exporting the old version.
         * Persist so the migration survives the next boot. */
        if (config->config_version < JSON_CONFIG_VERSION_CURRENT) {
            config->config_version = JSON_CONFIG_VERSION_CURRENT;
            json_config_nvs_write_uint32(NVS_KEY_CONFIG_VERSION, config->config_version);
            LOG_CORE_INFO("Config version migrated to %d", config->config_version);
        }
    }
    else if (is_first_boot)
        json_config_nvs_write_uint32(NVS_KEY_CONFIG_VERSION, config->config_version);

    result = json_config_nvs_read_uint32(NVS_KEY_MAGIC_NUMBER, &temp_uint32);
    if (result == AICAM_OK)
        config->magic_number = temp_uint32;
    else if (is_first_boot) {
        config->magic_number = 0x41494341;  // "AICA"
        json_config_nvs_write_uint32(NVS_KEY_MAGIC_NUMBER, config->magic_number);
    }

    result = json_config_nvs_read_uint32(NVS_KEY_CHECKSUM, &temp_uint32);
    if (result == AICAM_OK)
        config->checksum = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_CHECKSUM, config->checksum);

    result = json_config_nvs_read_uint64(NVS_KEY_TIMESTAMP, &temp_uint64);
    if (result == AICAM_OK)
        config->timestamp = temp_uint64;
    else
        json_config_nvs_write_uint64(NVS_KEY_TIMESTAMP, config->timestamp);

    // Load log configuration
    result = json_config_nvs_read_uint8(NVS_KEY_LOG_LEVEL, &temp_uint8);
    if (result == AICAM_OK)
        config->log_config.log_level = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_LOG_LEVEL, config->log_config.log_level);

    result = json_config_nvs_read_uint32(NVS_KEY_LOG_FILE_SIZE, &temp_uint32);
    if (result == AICAM_OK)
        config->log_config.log_file_size_kb = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LOG_FILE_SIZE, config->log_config.log_file_size_kb);

    result = json_config_nvs_read_uint32(NVS_KEY_LOG_FILE_COUNT, &temp_uint32);
    if (result == AICAM_OK)
        config->log_config.log_file_count = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LOG_FILE_COUNT, config->log_config.log_file_count);

    // Load ai debug configuration
    result = json_config_nvs_read_bool(NVS_KEY_AI_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->ai_debug.ai_enabled = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_AI_ENABLE, config->ai_debug.ai_enabled);

    result = json_config_nvs_read_bool(NVS_KEY_AI_1_ACTIVE, &temp_bool);
    if (result == AICAM_OK)
        config->ai_debug.ai_1_active = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_AI_1_ACTIVE, config->ai_debug.ai_1_active);

    result = json_config_nvs_read_uint32(NVS_KEY_CONFIDENCE, &temp_uint32);
    if (result == AICAM_OK)
        config->ai_debug.confidence_threshold = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_CONFIDENCE, config->ai_debug.confidence_threshold);

    result = json_config_nvs_read_uint32(NVS_KEY_NMS_THRESHOLD, &temp_uint32);
    if (result == AICAM_OK)
        config->ai_debug.nms_threshold = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_NMS_THRESHOLD, config->ai_debug.nms_threshold);

    result = json_config_nvs_read_bool(NVS_KEY_OVERLAY_RESULTS, &temp_bool);
    if (result == AICAM_OK)
        config->ai_debug.overlay_results = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_OVERLAY_RESULTS, config->ai_debug.overlay_results);

    result = json_config_nvs_read_uint32(NVS_KEY_INFER_INTERVAL, &temp_uint32);
    if (result == AICAM_OK)
        config->ai_debug.inference_interval_ms = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_INFER_INTERVAL, config->ai_debug.inference_interval_ms);

    // Load power mode configuration
    result = json_config_nvs_read_uint32(NVS_KEY_POWER_CURRENT_MODE, &temp_uint32);
    if (result == AICAM_OK)
        config->power_mode_config.current_mode = (power_mode_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_POWER_CURRENT_MODE, (uint32_t)config->power_mode_config.current_mode);

    result = json_config_nvs_read_uint32(NVS_KEY_POWER_DEFAULT_MODE, &temp_uint32);
    if (result == AICAM_OK)
        config->power_mode_config.default_mode = (power_mode_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_POWER_DEFAULT_MODE, (uint32_t)config->power_mode_config.default_mode);

    result = json_config_nvs_read_uint32(NVS_KEY_POWER_TIMEOUT, &temp_uint32);
    if (result == AICAM_OK)
        config->power_mode_config.low_power_timeout_ms = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_POWER_TIMEOUT, config->power_mode_config.low_power_timeout_ms);

    result = json_config_nvs_read_uint64(NVS_KEY_POWER_LAST_ACTIVITY, &temp_uint64);
    if (result == AICAM_OK)
        config->power_mode_config.last_activity_time = temp_uint64;
    else
        json_config_nvs_write_uint64(NVS_KEY_POWER_LAST_ACTIVITY, config->power_mode_config.last_activity_time);

    result = json_config_nvs_read_uint32(NVS_KEY_POWER_SWITCH_COUNT, &temp_uint32);
    if (result == AICAM_OK)
        config->power_mode_config.mode_switch_count = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_POWER_SWITCH_COUNT, config->power_mode_config.mode_switch_count);

    // Load device info configuration
    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_NAME, config->device_info.device_name, sizeof(config->device_info.device_name));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_NAME, config->device_info.device_name);

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_MAC, config->device_info.mac_address, sizeof(config->device_info.mac_address));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_MAC, config->device_info.mac_address);

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_SERIAL, config->device_info.serial_number, sizeof(config->device_info.serial_number));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_SERIAL, config->device_info.serial_number);

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_HW_VER, config->device_info.hardware_version, sizeof(config->device_info.hardware_version));
    if (result != AICAM_OK || config->device_info.hardware_version[0] == '\0') {
        /* No factory-written hardware version: report the PE9 board strap band
         * instead of materializing a default into NVS (a factory write later
         * still takes precedence). */
        strncpy(config->device_info.hardware_version, board_hw_version_str(),
                sizeof(config->device_info.hardware_version) - 1);
        config->device_info.hardware_version[sizeof(config->device_info.hardware_version) - 1] = '\0';
    }

    // Software version is ALWAYS from compiled FW_VERSION_STRING, not from NVS
    // This ensures version is updated after OTA upgrade
    strncpy(config->device_info.software_version, FW_VERSION_STRING, sizeof(config->device_info.software_version) - 1);
    config->device_info.software_version[sizeof(config->device_info.software_version) - 1] = '\0';

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_CAMERA, config->device_info.camera_module, sizeof(config->device_info.camera_module));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_CAMERA, config->device_info.camera_module);

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_EXTENSION, config->device_info.extension_modules, sizeof(config->device_info.extension_modules));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_EXTENSION, config->device_info.extension_modules);

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_STORAGE, config->device_info.storage_card_info, sizeof(config->device_info.storage_card_info));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_STORAGE, config->device_info.storage_card_info);

    result = json_config_nvs_read_float(NVS_KEY_DEVICE_INFO_STORAGE_PCT, &config->device_info.storage_usage_percent);
    if (result != AICAM_OK)
        json_config_nvs_write_float(NVS_KEY_DEVICE_INFO_STORAGE_PCT, config->device_info.storage_usage_percent);

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_POWER, config->device_info.power_supply_type, sizeof(config->device_info.power_supply_type));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_POWER, config->device_info.power_supply_type);

    result = json_config_nvs_read_float(NVS_KEY_DEVICE_INFO_BATTERY_PCT, &config->device_info.battery_percent);
    if (result != AICAM_OK)
        json_config_nvs_write_float(NVS_KEY_DEVICE_INFO_BATTERY_PCT, config->device_info.battery_percent);

    result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_COMM, config->device_info.communication_type, sizeof(config->device_info.communication_type));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_DEVICE_INFO_COMM, config->device_info.communication_type);

    // Load auth manager configuration
    result = json_config_nvs_read_uint32(NVS_KEY_AUTH_SESSION_TIMEOUT, &temp_uint32);
    if (result == AICAM_OK)
        config->auth_mgr.session_timeout_ms = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_AUTH_SESSION_TIMEOUT, config->auth_mgr.session_timeout_ms);

    result = json_config_nvs_read_bool(NVS_KEY_AUTH_ENABLE_TIMEOUT, &temp_bool);
    if (result == AICAM_OK)
        config->auth_mgr.enable_session_timeout = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_AUTH_ENABLE_TIMEOUT, config->auth_mgr.enable_session_timeout);

    // Try new key first, fallback to old key for backward compatibility
    result = json_config_nvs_read_string(NVS_KEY_AUTH_PASSWORD, config->auth_mgr.admin_password, sizeof(config->auth_mgr.admin_password));
    if (result != AICAM_OK) {
        // Fallback to old key for backward compatibility
        result = json_config_nvs_read_string(NVS_KEY_DEVICE_INFO_PASSWORD, config->auth_mgr.admin_password, sizeof(config->auth_mgr.admin_password));
        if (result == AICAM_OK) {
            // Migrate to new key
            json_config_nvs_write_string(NVS_KEY_AUTH_PASSWORD, config->auth_mgr.admin_password);
        } else {
            json_config_nvs_write_string(NVS_KEY_AUTH_PASSWORD, config->auth_mgr.admin_password);
        }
    }

    // Load webhook configuration
    result = json_config_nvs_read_bool(NVS_KEY_WEBHOOK_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->webhook_config.enable = temp_bool;

    result = json_config_nvs_read_string(NVS_KEY_WEBHOOK_URL,
                config->webhook_config.url, sizeof(config->webhook_config.url));
    if (result != AICAM_OK) config->webhook_config.url[0] = '\0';

    result = json_config_nvs_read_string(NVS_KEY_WEBHOOK_AUTH_TYPE,
                config->webhook_config.auth_type, sizeof(config->webhook_config.auth_type));
    if (result != AICAM_OK) snprintf(config->webhook_config.auth_type, sizeof(config->webhook_config.auth_type), "none");

    result = json_config_nvs_read_string(NVS_KEY_WEBHOOK_SECRET,
                config->webhook_config.secret, sizeof(config->webhook_config.secret));
    if (result != AICAM_OK) config->webhook_config.secret[0] = '\0';

    // Load capture-upload configuration (idempotent — fills with defaults when keys missing)
    json_config_load_capture_upload_from_nvs(&config->capture_upload);

    // Load live video stream parameters (idempotent — defaults when keys missing)
    json_config_load_video_stream_from_nvs(&config->video_stream);

    // Load device service configuration - image config
    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_BRIGHTNESS, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.brightness = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_BRIGHTNESS, config->device_service.image_config.brightness);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_CONTRAST, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.contrast = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_CONTRAST, config->device_service.image_config.contrast);

    result = json_config_nvs_read_bool(NVS_KEY_IMAGE_HFLIP, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.image_config.horizontal_flip = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_IMAGE_HFLIP, config->device_service.image_config.horizontal_flip);

    result = json_config_nvs_read_bool(NVS_KEY_IMAGE_VFLIP, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.image_config.vertical_flip = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_IMAGE_VFLIP, config->device_service.image_config.vertical_flip);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_AEC, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.aec = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_AEC, config->device_service.image_config.aec);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_ISP_MODE, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.isp_mode = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_ISP_MODE, config->device_service.image_config.isp_mode);
    /* Validate against the board-variant legal set (json_config_isp_mode_legal);
     * an invalid stored value (e.g. IR-board values on a standard board or
     * vice versa, or the ir_ver test firmware's AUTO=2) falls back to the
     * default mode and is rewritten. Legacy standard-board values (0/1/255)
     * and the IR board's day(0)/night(2)/auto(3) load unchanged — zero
     * migration needed. Note the ir_ver test firmware's NIGHT=1 now reads as
     * the IR board's "day indoor" instead of being reset. */
    if (json_config_isp_mode_legal(config->device_service.image_config.isp_mode) != AICAM_TRUE) {
        uint32_t mode = config->device_service.image_config.isp_mode;
        LOG_CORE_WARN("Invalid stored isp_mode %u for this board variant, resetting to default",
                      mode);
        config->device_service.image_config.isp_mode = IMAGE_ISP_MODE_OUTDOOR;
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_ISP_MODE, config->device_service.image_config.isp_mode);
    }
    /* Legacy NVS_KEY_IMAGE_GRAYSCALE ("img_gray") is intentionally ignored:
     * the grayscale feature was removed; stale keys are left in place. */

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_SKIP_FRAMES, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.startup_skip_frames = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_SKIP_FRAMES, config->device_service.image_config.startup_skip_frames);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_FAST_SKIP_FRAMES, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.fast_capture_skip_frames = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_FAST_SKIP_FRAMES, config->device_service.image_config.fast_capture_skip_frames);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_EXPOSURE_CAP, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.exposure_cap_us = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_EXPOSURE_CAP, config->device_service.image_config.exposure_cap_us);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_FAST_RESOLUTION, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.fast_capture_resolution = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_FAST_RESOLUTION, config->device_service.image_config.fast_capture_resolution);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_FAST_JPEG_QUALITY, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.fast_capture_jpeg_quality = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_FAST_JPEG_QUALITY, config->device_service.image_config.fast_capture_jpeg_quality);

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_RUNTIME_SKIP_FRAMES, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.runtime_capture_skip_frames = temp_uint32 > 30 ? 0 : temp_uint32;
    else {
        config->device_service.image_config.runtime_capture_skip_frames = 0;   /* field default */
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_RUNTIME_SKIP_FRAMES, 0);
    }

    result = json_config_nvs_read_uint32(NVS_KEY_IMAGE_RUNTIME_JPEG_QUALITY, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.image_config.runtime_capture_jpeg_quality =
            (temp_uint32 >= 1 && temp_uint32 <= 100) ? temp_uint32 : 60;
    else {
        config->device_service.image_config.runtime_capture_jpeg_quality = 60; /* field default */
        json_config_nvs_write_uint32(NVS_KEY_IMAGE_RUNTIME_JPEG_QUALITY, 60);
    }

    result = json_config_nvs_read_bool(NVS_KEY_CAPTURE_DISABLE_COMM, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.image_config.capture_disable_comm = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_CAPTURE_DISABLE_COMM, config->device_service.image_config.capture_disable_comm);

    result = json_config_nvs_read_bool(NVS_KEY_CAPTURE_STORAGE_AI, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.image_config.capture_storage_ai = temp_bool;

    result = json_config_nvs_read_bool(NVS_KEY_IMAGE_AI_CAPTURE, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.image_config.ai_capture_enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_CAPTURE_STORAGE_AI, config->device_service.image_config.capture_storage_ai);

    // Load device service configuration - light config
    result = json_config_nvs_read_bool(NVS_KEY_LIGHT_CONNECTED, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.light_config.connected = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_LIGHT_CONNECTED, config->device_service.light_config.connected);

    result = json_config_nvs_read_uint32(NVS_KEY_LIGHT_MODE, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.light_config.mode = (light_mode_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LIGHT_MODE, (uint32_t)config->device_service.light_config.mode);

    result = json_config_nvs_read_uint32(NVS_KEY_LIGHT_START_HOUR, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.light_config.start_hour = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LIGHT_START_HOUR, config->device_service.light_config.start_hour);

    result = json_config_nvs_read_uint32(NVS_KEY_LIGHT_START_MIN, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.light_config.start_minute = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LIGHT_START_MIN, config->device_service.light_config.start_minute);

    result = json_config_nvs_read_uint32(NVS_KEY_LIGHT_END_HOUR, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.light_config.end_hour = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LIGHT_END_HOUR, config->device_service.light_config.end_hour);

    result = json_config_nvs_read_uint32(NVS_KEY_LIGHT_END_MIN, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.light_config.end_minute = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LIGHT_END_MIN, config->device_service.light_config.end_minute);

    result = json_config_nvs_read_uint32(NVS_KEY_LIGHT_BRIGHTNESS, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.light_config.brightness_level = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LIGHT_BRIGHTNESS, config->device_service.light_config.brightness_level);

    result = json_config_nvs_read_bool(NVS_KEY_LIGHT_AUTO_TRIGGER, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.light_config.auto_trigger_enabled = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_LIGHT_AUTO_TRIGGER, config->device_service.light_config.auto_trigger_enabled);

    result = json_config_nvs_read_uint32(NVS_KEY_LIGHT_THRESHOLD, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.light_config.light_threshold = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_LIGHT_THRESHOLD, config->device_service.light_config.light_threshold);

    result = json_config_nvs_read_bool(NVS_KEY_LIGHT_FILL_STREAMING, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.light_config.fill_light_while_streaming = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_LIGHT_FILL_STREAMING, config->device_service.light_config.fill_light_while_streaming);

    // Load day/night configuration (IR board feature; dormant on standard)
    result = json_config_nvs_read_uint32(NVS_KEY_DN_SOURCE, &temp_uint32);
    if (result == AICAM_OK) {
#if DAY_NIGHT_ISP_STATS_SOURCE_ENABLE
        if (temp_uint32 <= (uint32_t)DAY_NIGHT_SOURCE_MAX)
            config->device_service.day_night_config.auto_source = (day_night_source_t)temp_uint32;
#else
        /* Legacy ISP_STATS (2) collapses to ambient light — the product UI
         * already treats that path as "adaptive by brightness". */
        if (temp_uint32 == DAY_NIGHT_SOURCE_ISP_STATS_LEGACY) {
            config->device_service.day_night_config.auto_source = DAY_NIGHT_SOURCE_LIGHT_SENSOR;
            (void)json_config_nvs_write_uint32(NVS_KEY_DN_SOURCE,
                                               (uint32_t)DAY_NIGHT_SOURCE_LIGHT_SENSOR);
        } else if (temp_uint32 <= (uint32_t)DAY_NIGHT_SOURCE_MAX) {
            config->device_service.day_night_config.auto_source = (day_night_source_t)temp_uint32;
        }
#endif
    } else
        json_config_nvs_write_uint32(NVS_KEY_DN_SOURCE, (uint32_t)config->device_service.day_night_config.auto_source);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_TIME_S_H, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.time_start_hour = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_TIME_S_H, config->device_service.day_night_config.time_start_hour);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_TIME_S_M, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.time_start_minute = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_TIME_S_M, config->device_service.day_night_config.time_start_minute);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_TIME_E_H, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.time_end_hour = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_TIME_E_H, config->device_service.day_night_config.time_end_hour);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_TIME_E_M, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.time_end_minute = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_TIME_E_M, config->device_service.day_night_config.time_end_minute);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_LS_NIGHT_TH, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.light_sensor_night_threshold = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_LS_NIGHT_TH, config->device_service.day_night_config.light_sensor_night_threshold);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_LS_DAY_TH, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.light_sensor_day_threshold = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_LS_DAY_TH, config->device_service.day_night_config.light_sensor_day_threshold);

#if DAY_NIGHT_ISP_STATS_SOURCE_ENABLE
    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_NIGHT_LUX, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_night_enter_lux = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_LUX, config->device_service.day_night_config.isp_night_enter_lux);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_DAY_LUX, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_day_enter_lux = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_LUX, config->device_service.day_night_config.isp_day_enter_lux);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_NIGHT_EXPO, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_night_enter_exposure_us = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_EXPO, config->device_service.day_night_config.isp_night_enter_exposure_us);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_NIGHT_GAIN, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_night_enter_gain_mdb = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_GAIN, config->device_service.day_night_config.isp_night_enter_gain_mdb);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_NIGHT_AVGL, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_night_enter_avgl = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_NIGHT_AVGL, config->device_service.day_night_config.isp_night_enter_avgl);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_DAY_EXPO, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_day_enter_exposure_us = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_EXPO, config->device_service.day_night_config.isp_day_enter_exposure_us);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_DAY_GAIN, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_day_enter_gain_mdb = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_GAIN, config->device_service.day_night_config.isp_day_enter_gain_mdb);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_DAY_AVGL, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_day_enter_avgl = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_DAY_AVGL, config->device_service.day_night_config.isp_day_enter_avgl);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_EMA_NUM, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_ema_alpha_num = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_EMA_NUM, config->device_service.day_night_config.isp_ema_alpha_num);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_ISP_EMA_DEN, &temp_uint32);
    if (result == AICAM_OK)
        config->device_service.day_night_config.isp_ema_alpha_den = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_ISP_EMA_DEN, config->device_service.day_night_config.isp_ema_alpha_den);
#endif

    result = json_config_nvs_read_uint32(NVS_KEY_DN_IR_BRIGHTNESS, &temp_uint32);
    if (result == AICAM_OK && temp_uint32 <= 100u)
        config->device_service.day_night_config.ir_brightness = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_IR_BRIGHTNESS, config->device_service.day_night_config.ir_brightness);

    result = json_config_nvs_read_uint32(NVS_KEY_DN_DAY_SCENE, &temp_uint32);
    if (result == AICAM_OK && temp_uint32 <= (uint32_t)IMAGE_ISP_MODE_INDOOR)
        config->device_service.day_night_config.day_scene = (uint8_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_DN_DAY_SCENE, config->device_service.day_night_config.day_scene);

    // Load USB device configuration (absent key keeps the compiled-in
    // default: device_enable = FALSE — NE301 ships with USB off)
    result = json_config_nvs_read_bool(NVS_KEY_USB_DEVICE_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->usb_config.device_enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_USB_DEVICE_ENABLE, config->usb_config.device_enable);

    result = json_config_nvs_read_bool(NVS_KEY_USB_FOLLOW_AP, &temp_bool);
    if (result == AICAM_OK)
        config->usb_config.follow_ap = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_USB_FOLLOW_AP, config->usb_config.follow_ap);

    {
        char temp_str[USB_IP_STR_LEN];
        if (json_config_nvs_read_string(NVS_KEY_USB_IP, temp_str, sizeof(temp_str)) == AICAM_OK &&
            temp_str[0] != '\0')
            strncpy(config->usb_config.ip, temp_str, sizeof(config->usb_config.ip) - 1);
        else
            json_config_nvs_write_string(NVS_KEY_USB_IP, config->usb_config.ip);

        if (json_config_nvs_read_string(NVS_KEY_USB_NETMASK, temp_str, sizeof(temp_str)) == AICAM_OK &&
            temp_str[0] != '\0')
            strncpy(config->usb_config.netmask, temp_str, sizeof(config->usb_config.netmask) - 1);
        else
            json_config_nvs_write_string(NVS_KEY_USB_NETMASK, config->usb_config.netmask);
    }

    // Load ISP configuration
    result = json_config_nvs_read_bool(NVS_KEY_ISP_VALID, &temp_bool);
    if (result == AICAM_OK)
        config->device_service.isp_config.valid = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_ISP_VALID, config->device_service.isp_config.valid);

    // Only load ISP params if valid flag is set
    if (config->device_service.isp_config.valid) {
        isp_config_t *isp = &config->device_service.isp_config;

        // StatRemoval
        if (json_config_nvs_read_bool(NVS_KEY_ISP_SR_ENABLE, &temp_bool) == AICAM_OK)
            isp->stat_removal_enable = temp_bool;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_SR_HEADLINES, &temp_uint32) == AICAM_OK)
            isp->stat_removal_head_lines = temp_uint32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_SR_VALIDLINES, &temp_uint32) == AICAM_OK)
            isp->stat_removal_valid_lines = temp_uint32;

        // Demosaicing
        if (json_config_nvs_read_bool(NVS_KEY_ISP_DEMO_ENABLE, &temp_bool) == AICAM_OK)
            isp->demosaic_enable = temp_bool;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_DEMO_TYPE, &temp_uint8) == AICAM_OK)
            isp->demosaic_type = temp_uint8;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_DEMO_PEAK, &temp_uint8) == AICAM_OK)
            isp->demosaic_peak = temp_uint8;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_DEMO_LINEV, &temp_uint8) == AICAM_OK)
            isp->demosaic_line_v = temp_uint8;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_DEMO_LINEH, &temp_uint8) == AICAM_OK)
            isp->demosaic_line_h = temp_uint8;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_DEMO_EDGE, &temp_uint8) == AICAM_OK)
            isp->demosaic_edge = temp_uint8;

        // Contrast
        if (json_config_nvs_read_bool(NVS_KEY_ISP_CONTRAST_ENABLE, &temp_bool) == AICAM_OK)
            isp->contrast_enable = temp_bool;
        size_t lut_size = sizeof(isp->contrast_lut);
        storage_nvs_read(NVS_USER, NVS_KEY_ISP_CONTRAST_LUT, isp->contrast_lut, lut_size);

        // StatArea
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_STAT_X, &temp_uint32) == AICAM_OK)
            isp->stat_area_x = temp_uint32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_STAT_Y, &temp_uint32) == AICAM_OK)
            isp->stat_area_y = temp_uint32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_STAT_W, &temp_uint32) == AICAM_OK)
            isp->stat_area_width = temp_uint32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_STAT_H, &temp_uint32) == AICAM_OK)
            isp->stat_area_height = temp_uint32;

        // Sensor Gain/Exposure
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_SENSOR_GAIN, &temp_uint32) == AICAM_OK)
            isp->sensor_gain = temp_uint32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_SENSOR_EXPO, &temp_uint32) == AICAM_OK)
            isp->sensor_exposure = temp_uint32;

        // BadPixel Algo
        if (json_config_nvs_read_bool(NVS_KEY_ISP_BPA_ENABLE, &temp_bool) == AICAM_OK)
            isp->bad_pixel_algo_enable = temp_bool;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_BPA_THRESH, &temp_uint32) == AICAM_OK)
            isp->bad_pixel_algo_threshold = temp_uint32;

        // BadPixel Static
        if (json_config_nvs_read_bool(NVS_KEY_ISP_BP_ENABLE, &temp_bool) == AICAM_OK)
            isp->bad_pixel_enable = temp_bool;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_BP_STRENGTH, &temp_uint8) == AICAM_OK)
            isp->bad_pixel_strength = temp_uint8;

        // BlackLevel
        if (json_config_nvs_read_bool(NVS_KEY_ISP_BL_ENABLE, &temp_bool) == AICAM_OK)
            isp->black_level_enable = temp_bool;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_BL_R, &temp_uint8) == AICAM_OK)
            isp->black_level_r = temp_uint8;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_BL_G, &temp_uint8) == AICAM_OK)
            isp->black_level_g = temp_uint8;
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_BL_B, &temp_uint8) == AICAM_OK)
            isp->black_level_b = temp_uint8;

        // AEC
        if (json_config_nvs_read_bool(NVS_KEY_ISP_AEC_ENABLE, &temp_bool) == AICAM_OK)
            isp->aec_enable = temp_bool;
        if (json_config_nvs_read_int32(NVS_KEY_ISP_AEC_EXPCOMP, &temp_int32) == AICAM_OK)
            isp->aec_exposure_compensation = temp_int32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_AEC_AFLK, &temp_uint32) == AICAM_OK)
            isp->aec_anti_flicker_freq = temp_uint32;

        // AWB
        if (json_config_nvs_read_bool(NVS_KEY_ISP_AWB_ENABLE, &temp_bool) == AICAM_OK)
            isp->awb_enable = temp_bool;
        // AWB data blob
        typedef struct {
            char label[ISP_AWB_PROFILES_MAX][ISP_AWB_LABEL_MAX_LEN];
            uint32_t ref_color_temp[ISP_AWB_PROFILES_MAX];
            uint32_t gain_r[ISP_AWB_PROFILES_MAX];
            uint32_t gain_g[ISP_AWB_PROFILES_MAX];
            uint32_t gain_b[ISP_AWB_PROFILES_MAX];
            int32_t ccm[ISP_AWB_PROFILES_MAX][3][3];
            uint8_t ref_rgb[ISP_AWB_PROFILES_MAX][3];
        } awb_data_t;
        awb_data_t awb_data;
        size_t awb_size = sizeof(awb_data);
        if (storage_nvs_read(NVS_USER, NVS_KEY_ISP_AWB_DATA, &awb_data, awb_size) >= 0) {
            memcpy(isp->awb_label, awb_data.label, sizeof(isp->awb_label));
            memcpy(isp->awb_ref_color_temp, awb_data.ref_color_temp, sizeof(isp->awb_ref_color_temp));
            memcpy(isp->awb_gain_r, awb_data.gain_r, sizeof(isp->awb_gain_r));
            memcpy(isp->awb_gain_g, awb_data.gain_g, sizeof(isp->awb_gain_g));
            memcpy(isp->awb_gain_b, awb_data.gain_b, sizeof(isp->awb_gain_b));
            memcpy(isp->awb_ccm, awb_data.ccm, sizeof(isp->awb_ccm));
            memcpy(isp->awb_ref_rgb, awb_data.ref_rgb, sizeof(isp->awb_ref_rgb));
        }

        // ISP Gain
        if (json_config_nvs_read_bool(NVS_KEY_ISP_GAIN_ENABLE, &temp_bool) == AICAM_OK)
            isp->isp_gain_enable = temp_bool;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_GAIN_R, &temp_uint32) == AICAM_OK)
            isp->isp_gain_r = temp_uint32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_GAIN_G, &temp_uint32) == AICAM_OK)
            isp->isp_gain_g = temp_uint32;
        if (json_config_nvs_read_uint32(NVS_KEY_ISP_GAIN_B, &temp_uint32) == AICAM_OK)
            isp->isp_gain_b = temp_uint32;

        // Color Conversion Matrix
        if (json_config_nvs_read_bool(NVS_KEY_ISP_CCM_ENABLE, &temp_bool) == AICAM_OK)
            isp->color_conv_enable = temp_bool;
        size_t ccm_size = sizeof(isp->color_conv_matrix);
        storage_nvs_read(NVS_USER, NVS_KEY_ISP_CCM_DATA, isp->color_conv_matrix, ccm_size);

        // Gamma
        if (json_config_nvs_read_bool(NVS_KEY_ISP_GAMMA_ENABLE, &temp_bool) == AICAM_OK)
            isp->gamma_enable = temp_bool;

        // Sensor Delay
        if (json_config_nvs_read_uint8(NVS_KEY_ISP_SENSOR_DELAY, &temp_uint8) == AICAM_OK)
            isp->sensor_delay = temp_uint8;

        // Lux Reference
        typedef struct {
            uint32_t hl_ref, hl_expo1, hl_expo2;
            uint8_t hl_lum1, hl_lum2;
            uint32_t ll_ref, ll_expo1, ll_expo2;
            uint8_t ll_lum1, ll_lum2;
            float calib_factor;
        } lux_data_t;
        lux_data_t lux_data;
        size_t lux_size = sizeof(lux_data);
        if (storage_nvs_read(NVS_USER, NVS_KEY_ISP_LUX_DATA, &lux_data, lux_size) >= 0) {
            isp->lux_hl_ref = lux_data.hl_ref;
            isp->lux_hl_expo1 = lux_data.hl_expo1;
            isp->lux_hl_expo2 = lux_data.hl_expo2;
            isp->lux_hl_lum1 = lux_data.hl_lum1;
            isp->lux_hl_lum2 = lux_data.hl_lum2;
            isp->lux_ll_ref = lux_data.ll_ref;
            isp->lux_ll_expo1 = lux_data.ll_expo1;
            isp->lux_ll_expo2 = lux_data.ll_expo2;
            isp->lux_ll_lum1 = lux_data.ll_lum1;
            isp->lux_ll_lum2 = lux_data.ll_lum2;
            isp->lux_calib_factor = lux_data.calib_factor;
        }

        LOG_CORE_INFO("ISP configuration loaded from NVS");
    }

    // Load network service configuration
    result = json_config_nvs_read_uint32(NVS_KEY_NETWORK_AP_SLEEP_TIME, &temp_uint32);
    if (result == AICAM_OK)
        config->network_service.ap_sleep_time = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_NETWORK_AP_SLEEP_TIME, config->network_service.ap_sleep_time);

    result = json_config_nvs_read_string(NVS_KEY_NETWORK_SSID, config->network_service.ssid, sizeof(config->network_service.ssid));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_NETWORK_SSID, config->network_service.ssid);

    result = json_config_nvs_read_string(NVS_KEY_NETWORK_PASSWORD, config->network_service.password, sizeof(config->network_service.password));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_NETWORK_PASSWORD, config->network_service.password);

    /* Hotspot address (empty = factory plan; validated by
     * nm_wifi_ap_addr_plan when applied, not here) */
    result = json_config_nvs_read_string(NVS_KEY_NETWORK_AP_IP, config->network_service.wifi_ap_ip, sizeof(config->network_service.wifi_ap_ip));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_NETWORK_AP_IP, config->network_service.wifi_ap_ip);

    result = json_config_nvs_read_string(NVS_KEY_NETWORK_AP_NETMASK, config->network_service.wifi_ap_netmask, sizeof(config->network_service.wifi_ap_netmask));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_NETWORK_AP_NETMASK, config->network_service.wifi_ap_netmask);

    /* Load HaLow last-connected info */
    result = json_config_nvs_read_string(NVS_KEY_HALOW_SSID, config->network_service.halow_ssid, sizeof(config->network_service.halow_ssid));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_HALOW_SSID, config->network_service.halow_ssid);

    result = json_config_nvs_read_string(NVS_KEY_HALOW_PASSWORD, config->network_service.halow_password, sizeof(config->network_service.halow_password));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_HALOW_PASSWORD, config->network_service.halow_password);

    result = json_config_nvs_read_uint32(NVS_KEY_HALOW_SECURITY, &temp_uint32);
    if (result == AICAM_OK)
        config->network_service.halow_security = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_HALOW_SECURITY, config->network_service.halow_security);

    result = json_config_nvs_read_string(NVS_KEY_HALOW_COUNTRY_CODE, config->network_service.halow_country_code, sizeof(config->network_service.halow_country_code));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_HALOW_COUNTRY_CODE, config->network_service.halow_country_code);

    result = json_config_nvs_read_string(NVS_KEY_WIFI_COUNTRY_CODE, config->network_service.wifi_country_code, sizeof(config->network_service.wifi_country_code));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_WIFI_COUNTRY_CODE, config->network_service.wifi_country_code);

    result = json_config_nvs_read_string(NVS_KEY_HALOW_BSSID, config->network_service.halow_bssid, sizeof(config->network_service.halow_bssid));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_HALOW_BSSID, config->network_service.halow_bssid);

    result = json_config_nvs_read_uint32(NVS_KEY_HALOW_IP_MODE, &temp_uint32);
    if (result == AICAM_OK) {
        config->network_service.halow_ip_mode = temp_uint32;
    } else {
        json_config_nvs_write_uint32(NVS_KEY_HALOW_IP_MODE, config->network_service.halow_ip_mode);
    }

    if (json_config_nvs_read_uint32(NVS_KEY_HALOW_IP_ADDR, &temp_uint32) == AICAM_OK) {
        config->network_service.halow_ip_addr[0] = (temp_uint32 >> 24) & 0xFF;
        config->network_service.halow_ip_addr[1] = (temp_uint32 >> 16) & 0xFF;
        config->network_service.halow_ip_addr[2] = (temp_uint32 >> 8) & 0xFF;
        config->network_service.halow_ip_addr[3] = temp_uint32 & 0xFF;
    }
    if (json_config_nvs_read_uint32(NVS_KEY_HALOW_NETMASK, &temp_uint32) == AICAM_OK) {
        config->network_service.halow_netmask[0] = (temp_uint32 >> 24) & 0xFF;
        config->network_service.halow_netmask[1] = (temp_uint32 >> 16) & 0xFF;
        config->network_service.halow_netmask[2] = (temp_uint32 >> 8) & 0xFF;
        config->network_service.halow_netmask[3] = temp_uint32 & 0xFF;
    }
    if (json_config_nvs_read_uint32(NVS_KEY_HALOW_GATEWAY, &temp_uint32) == AICAM_OK) {
        config->network_service.halow_gateway[0] = (temp_uint32 >> 24) & 0xFF;
        config->network_service.halow_gateway[1] = (temp_uint32 >> 16) & 0xFF;
        config->network_service.halow_gateway[2] = (temp_uint32 >> 8) & 0xFF;
        config->network_service.halow_gateway[3] = temp_uint32 & 0xFF;
    }

    result = json_config_nvs_read_uint32(NVS_KEY_HALOW_TX_POWER, &temp_uint32);
    if (result == AICAM_OK) {
        config->network_service.halow_tx_power_dbm = (uint16_t)temp_uint32;
    } else {
        json_config_nvs_write_uint32(NVS_KEY_HALOW_TX_POWER, config->network_service.halow_tx_power_dbm);
    }

    result = json_config_nvs_read_uint32(NVS_KEY_HALOW_SCAN_DWELL, &temp_uint32);
    if (result == AICAM_OK) {
        config->network_service.halow_scan_dwell_ms = temp_uint32;
    } else {
        json_config_nvs_write_uint32(NVS_KEY_HALOW_SCAN_DWELL, config->network_service.halow_scan_dwell_ms);
    }

    result = json_config_nvs_read_int32(NVS_KEY_HALOW_RC_MCS, &temp_int32);
    if (result == AICAM_OK) {
        config->network_service.halow_rc_mcs = temp_int32;
    } else {
        json_config_nvs_write_int32(NVS_KEY_HALOW_RC_MCS, config->network_service.halow_rc_mcs);
    }

    result = json_config_nvs_read_int32(NVS_KEY_HALOW_RC_BW, &temp_int32);
    if (result == AICAM_OK) {
        config->network_service.halow_rc_bw_mhz = temp_int32;
    } else {
        json_config_nvs_write_int32(NVS_KEY_HALOW_RC_BW, config->network_service.halow_rc_bw_mhz);
    }

    result = json_config_nvs_read_int32(NVS_KEY_HALOW_RC_GI, &temp_int32);
    if (result == AICAM_OK) {
        config->network_service.halow_rc_gi = temp_int32;
    } else {
        json_config_nvs_write_int32(NVS_KEY_HALOW_RC_GI, config->network_service.halow_rc_gi);
    }

    result = json_config_nvs_read_uint32(NVS_KEY_HALOW_PS_MODE, &temp_uint32);
    if (result == AICAM_OK) {
        config->network_service.halow_ps_mode = (temp_uint32 != 0U) ? 1U : 0U;
    } else {
        json_config_nvs_write_uint32(NVS_KEY_HALOW_PS_MODE, config->network_service.halow_ps_mode);
    }

    result = json_config_nvs_read_uint32(NVS_KEY_HALOW_JOIN_CHANNEL, &temp_uint32);
    if (result == AICAM_OK) {
        config->network_service.halow_join_channel =
            (temp_uint32 <= 0xFFU) ? (uint8_t)temp_uint32 : 0U;
    } else {
        json_config_nvs_write_uint32(NVS_KEY_HALOW_JOIN_CHANNEL, config->network_service.halow_join_channel);
    }

    // Load known_network_count
    result = json_config_nvs_read_uint32(NVS_KEY_NETWORK_KNOWN_COUNT, &temp_uint32);
    if (result == AICAM_OK) {
        config->network_service.known_network_count = temp_uint32 > 16 ? 16 : temp_uint32;
    } else {
        json_config_nvs_write_uint32(NVS_KEY_NETWORK_KNOWN_COUNT, config->network_service.known_network_count);
    }

    // Load known_networks array
    for (unsigned int i = 0; i < config->network_service.known_network_count; i++)
    {
        char key_name[32];
        
        snprintf(key_name, sizeof(key_name), "net_%u_ssid", i);
        result = json_config_nvs_read_string(key_name, config->network_service.known_networks[i].ssid, 
                                            sizeof(config->network_service.known_networks[i].ssid));
        
        snprintf(key_name, sizeof(key_name), "net_%u_bssid", i);
        result = json_config_nvs_read_string(key_name, config->network_service.known_networks[i].bssid, 
                                            sizeof(config->network_service.known_networks[i].bssid));
        
        snprintf(key_name, sizeof(key_name), "net_%u_pwd", i);
        result = json_config_nvs_read_string(key_name, config->network_service.known_networks[i].password, 
                                            sizeof(config->network_service.known_networks[i].password));
        
        snprintf(key_name, sizeof(key_name), "net_%u_rssi", i);
        if (json_config_nvs_read_int32(key_name, &temp_int32) == AICAM_OK) {
            config->network_service.known_networks[i].rssi = temp_int32;
        }
        
        snprintf(key_name, sizeof(key_name), "net_%u_ch", i);
        result = json_config_nvs_read_uint32(key_name, &config->network_service.known_networks[i].channel);
        
        snprintf(key_name, sizeof(key_name), "net_%u_sec", i);
        if (json_config_nvs_read_uint32(key_name, &temp_uint32) == AICAM_OK) {
            config->network_service.known_networks[i].security = (wireless_security_t)temp_uint32;
        }
        
        snprintf(key_name, sizeof(key_name), "net_%u_conn", i);
        result = json_config_nvs_read_bool(key_name, &config->network_service.known_networks[i].connected);
        
        snprintf(key_name, sizeof(key_name), "net_%u_known", i);
        result = json_config_nvs_read_bool(key_name, &config->network_service.known_networks[i].is_known);
        
        snprintf(key_name, sizeof(key_name), "net_%u_time", i);
        result = json_config_nvs_read_uint32(key_name, &config->network_service.known_networks[i].last_connected_time);
    }
    
    // Load communication type settings
    result = json_config_nvs_read_uint32(NVS_KEY_COMM_PREFERRED_TYPE, &temp_uint32);
    if (result == AICAM_OK)
        config->network_service.preferred_comm_type = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_COMM_PREFERRED_TYPE, config->network_service.preferred_comm_type);
    
    result = json_config_nvs_read_bool(NVS_KEY_COMM_AUTO_PRIORITY, &config->network_service.enable_auto_priority);
    if (result != AICAM_OK)
        json_config_nvs_write_bool(NVS_KEY_COMM_AUTO_PRIORITY, config->network_service.enable_auto_priority);
    
    // Load cellular configuration
    result = json_config_nvs_read_string(NVS_KEY_CELLULAR_APN, config->network_service.cellular.apn, 
                                        sizeof(config->network_service.cellular.apn));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_CELLULAR_APN, config->network_service.cellular.apn);
    
    result = json_config_nvs_read_string(NVS_KEY_CELLULAR_USERNAME, config->network_service.cellular.username, 
                                        sizeof(config->network_service.cellular.username));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_CELLULAR_USERNAME, config->network_service.cellular.username);
    
    result = json_config_nvs_read_string(NVS_KEY_CELLULAR_PASSWORD, config->network_service.cellular.password, 
                                        sizeof(config->network_service.cellular.password));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_CELLULAR_PASSWORD, config->network_service.cellular.password);
    
    result = json_config_nvs_read_string(NVS_KEY_CELLULAR_PIN, config->network_service.cellular.pin_code, 
                                        sizeof(config->network_service.cellular.pin_code));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_CELLULAR_PIN, config->network_service.cellular.pin_code);
    
    result = json_config_nvs_read_uint8(NVS_KEY_CELLULAR_AUTH, &temp_uint8);
    if (result == AICAM_OK)
        config->network_service.cellular.authentication = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_CELLULAR_AUTH, config->network_service.cellular.authentication);

    result = json_config_nvs_read_bool(NVS_KEY_CELLULAR_ROAMING, &config->network_service.cellular.enable_roaming);
    if (result != AICAM_OK)
        json_config_nvs_write_bool(NVS_KEY_CELLULAR_ROAMING, config->network_service.cellular.enable_roaming);

    result = json_config_nvs_read_uint8(NVS_KEY_CELLULAR_OPERATOR, &temp_uint8);
    if (result == AICAM_OK)
        config->network_service.cellular.operator = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_CELLULAR_OPERATOR, config->network_service.cellular.operator);

    result = json_config_nvs_read_string(NVS_KEY_CELLULAR_PLMN, config->network_service.cellular.plmn,
                                        sizeof(config->network_service.cellular.plmn));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_CELLULAR_PLMN, config->network_service.cellular.plmn);

    // Load PoE configuration
    result = json_config_load_poe_config_from_nvs(&config->network_service.poe);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to load PoE configuration from NVS");

    // Load NTP time-sync configuration
    result = json_config_load_ntp_config_from_nvs(&config->network_service.ntp);
    if (result != AICAM_OK)
        LOG_CORE_ERROR("Failed to load NTP configuration from NVS");

    // Load MQTT service configuration - base config (persistable, no pointers)
    // Basic connection
    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_PROTOCOL_VER, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.protocol_ver = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_PROTOCOL_VER, config->mqtt_service.base_config.protocol_ver);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_HOST, config->mqtt_service.base_config.hostname, sizeof(config->mqtt_service.base_config.hostname));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_HOST, config->mqtt_service.base_config.hostname);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_PORT, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.port = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_PORT, (uint32_t)config->mqtt_service.base_config.port);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_CLIENT_ID, config->mqtt_service.base_config.client_id, sizeof(config->mqtt_service.base_config.client_id));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_ID, config->mqtt_service.base_config.client_id);

    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_CLEAN_SESSION, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.clean_session = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_CLEAN_SESSION, config->mqtt_service.base_config.clean_session);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_KEEPALIVE, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.keepalive = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_KEEPALIVE, (uint32_t)config->mqtt_service.base_config.keepalive);

    // Authentication
    result = json_config_nvs_read_string(NVS_KEY_MQTT_USERNAME, config->mqtt_service.base_config.username, sizeof(config->mqtt_service.base_config.username));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_USERNAME, config->mqtt_service.base_config.username);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_PASSWORD, config->mqtt_service.base_config.password, sizeof(config->mqtt_service.base_config.password));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_PASSWORD, config->mqtt_service.base_config.password);

    // SSL/TLS - CA certificate
    result = json_config_nvs_read_string(NVS_KEY_MQTT_CA_CERT_PATH, config->mqtt_service.base_config.ca_cert_path, sizeof(config->mqtt_service.base_config.ca_cert_path));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CA_CERT_PATH, config->mqtt_service.base_config.ca_cert_path);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_CA_CERT_DATA, config->mqtt_service.base_config.ca_cert_data, sizeof(config->mqtt_service.base_config.ca_cert_data));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CA_CERT_DATA, config->mqtt_service.base_config.ca_cert_data);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_CA_CERT_LEN, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.ca_cert_len = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_CA_CERT_LEN, (uint32_t)config->mqtt_service.base_config.ca_cert_len);

    // SSL/TLS - Client certificate
    result = json_config_nvs_read_string(NVS_KEY_MQTT_CLIENT_CERT_PATH, config->mqtt_service.base_config.client_cert_path, sizeof(config->mqtt_service.base_config.client_cert_path));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_CERT_PATH, config->mqtt_service.base_config.client_cert_path);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_CLIENT_CERT_DATA, config->mqtt_service.base_config.client_cert_data, sizeof(config->mqtt_service.base_config.client_cert_data));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_CERT_DATA, config->mqtt_service.base_config.client_cert_data);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_CLIENT_CERT_LEN, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.client_cert_len = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_CLIENT_CERT_LEN, (uint32_t)config->mqtt_service.base_config.client_cert_len);

    // SSL/TLS - Client key
    result = json_config_nvs_read_string(NVS_KEY_MQTT_CLIENT_KEY_PATH, config->mqtt_service.base_config.client_key_path, sizeof(config->mqtt_service.base_config.client_key_path));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_KEY_PATH, config->mqtt_service.base_config.client_key_path);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_CLIENT_KEY_DATA, config->mqtt_service.base_config.client_key_data, sizeof(config->mqtt_service.base_config.client_key_data));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CLIENT_KEY_DATA, config->mqtt_service.base_config.client_key_data);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_CLIENT_KEY_LEN, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.client_key_len = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_CLIENT_KEY_LEN, (uint32_t)config->mqtt_service.base_config.client_key_len);

    // SSL/TLS - Settings
    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_VERIFY_HOSTNAME, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.verify_hostname = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_VERIFY_HOSTNAME, config->mqtt_service.base_config.verify_hostname);

    // Last Will and Testament
    result = json_config_nvs_read_string(NVS_KEY_MQTT_LWT_TOPIC, config->mqtt_service.base_config.lwt_topic, sizeof(config->mqtt_service.base_config.lwt_topic));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_LWT_TOPIC, config->mqtt_service.base_config.lwt_topic);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_LWT_MESSAGE, config->mqtt_service.base_config.lwt_message, sizeof(config->mqtt_service.base_config.lwt_message));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_LWT_MESSAGE, config->mqtt_service.base_config.lwt_message);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_LWT_MSG_LEN, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.lwt_msg_len = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_LWT_MSG_LEN, (uint32_t)config->mqtt_service.base_config.lwt_msg_len);

    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_LWT_QOS, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.lwt_qos = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_LWT_QOS, config->mqtt_service.base_config.lwt_qos);

    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_LWT_RETAIN, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.lwt_retain = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_LWT_RETAIN, config->mqtt_service.base_config.lwt_retain);

    // Task parameters
    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_TASK_PRIORITY, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.task_priority = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TASK_PRIORITY, (uint32_t)config->mqtt_service.base_config.task_priority);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_TASK_STACK, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.task_stack_size = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TASK_STACK, config->mqtt_service.base_config.task_stack_size);

    // Network parameters
    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_DISABLE_RECONNECT, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.disable_auto_reconnect = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_DISABLE_RECONNECT, config->mqtt_service.base_config.disable_auto_reconnect);

    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_OUTBOX_LIMIT, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.outbox_limit = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_OUTBOX_LIMIT, config->mqtt_service.base_config.outbox_limit);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_OUTBOX_RESEND_IV, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.outbox_resend_interval_ms = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_OUTBOX_RESEND_IV, (uint32_t)config->mqtt_service.base_config.outbox_resend_interval_ms);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_OUTBOX_EXPIRE, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.outbox_expired_timeout_ms = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_OUTBOX_EXPIRE, (uint32_t)config->mqtt_service.base_config.outbox_expired_timeout_ms);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_RECONNECT_INTERVAL, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.reconnect_interval_ms = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_RECONNECT_INTERVAL, (uint32_t)config->mqtt_service.base_config.reconnect_interval_ms);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_TIMEOUT, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.timeout_ms = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TIMEOUT, (uint32_t)config->mqtt_service.base_config.timeout_ms);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_BUFFER_SIZE, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.buffer_size = temp_uint32;   
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_BUFFER_SIZE, config->mqtt_service.base_config.buffer_size);
    

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_TX_BUF_SIZE, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.tx_buf_size = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TX_BUF_SIZE, config->mqtt_service.base_config.tx_buf_size);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_RX_BUF_SIZE, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.base_config.rx_buf_size = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_RX_BUF_SIZE, config->mqtt_service.base_config.rx_buf_size);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_RECV_TOPIC, config->mqtt_service.data_receive_topic, sizeof(config->mqtt_service.data_receive_topic));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_RECV_TOPIC, config->mqtt_service.data_receive_topic);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_REPORT_TOPIC, config->mqtt_service.data_report_topic, sizeof(config->mqtt_service.data_report_topic));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_REPORT_TOPIC, config->mqtt_service.data_report_topic);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_STATUS_TOPIC, config->mqtt_service.status_topic, sizeof(config->mqtt_service.status_topic));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_STATUS_TOPIC, config->mqtt_service.status_topic);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_CMD_TOPIC, config->mqtt_service.command_topic, sizeof(config->mqtt_service.command_topic));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_CMD_TOPIC, config->mqtt_service.command_topic);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_RECV_QOS, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.data_receive_qos = (int)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_RECV_QOS, (uint32_t)config->mqtt_service.data_receive_qos);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_REPORT_QOS, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.data_report_qos = (int)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_REPORT_QOS, (uint32_t)config->mqtt_service.data_report_qos);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_STATUS_QOS, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.status_qos = (int)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_STATUS_QOS, (uint32_t)config->mqtt_service.status_qos);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_CMD_QOS, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.command_qos = (int)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_CMD_QOS, (uint32_t)config->mqtt_service.command_qos);

    result = json_config_nvs_read_bool(NVS_KEY_MQTT_AUTO_SUB_RECV, &temp_bool);
    if (result == AICAM_OK)
        config->mqtt_service.auto_subscribe_receive = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_MQTT_AUTO_SUB_RECV, config->mqtt_service.auto_subscribe_receive);

    result = json_config_nvs_read_bool(NVS_KEY_MQTT_AUTO_SUB_CMD, &temp_bool);
    if (result == AICAM_OK)
        config->mqtt_service.auto_subscribe_command = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_MQTT_AUTO_SUB_CMD, config->mqtt_service.auto_subscribe_command);

    result = json_config_nvs_read_bool(NVS_KEY_MQTT_ENABLE_STATUS, &temp_bool);
    if (result == AICAM_OK)
        config->mqtt_service.enable_status_report = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_MQTT_ENABLE_STATUS, config->mqtt_service.enable_status_report);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_STATUS_INTERVAL, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.status_report_interval_ms = (int)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_STATUS_INTERVAL, (uint32_t)config->mqtt_service.status_report_interval_ms);

    result = json_config_nvs_read_bool(NVS_KEY_MQTT_ENABLE_HEARTBEAT, &temp_bool);
    if (result == AICAM_OK)
        config->mqtt_service.enable_heartbeat = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_MQTT_ENABLE_HEARTBEAT, config->mqtt_service.enable_heartbeat);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_HEARTBEAT_INTERVAL, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.heartbeat_interval_ms = (int)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_HEARTBEAT_INTERVAL, (uint32_t)config->mqtt_service.heartbeat_interval_ms);

    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_REPORT_CONTENT, &temp_uint8);
    if (result == AICAM_OK &&
        (temp_uint8 == MQTT_REPORT_CONTENT_FULL || temp_uint8 == MQTT_REPORT_CONTENT_METADATA_ONLY)) {
        config->mqtt_service.report_content = temp_uint8;
    } else {
        // Missing or out-of-range stored value: normalize to full and persist it
        config->mqtt_service.report_content = MQTT_REPORT_CONTENT_FULL;
        json_config_nvs_write_uint8(NVS_KEY_MQTT_REPORT_CONTENT, config->mqtt_service.report_content);
    }

    result = json_config_nvs_read_bool(NVS_KEY_MQTT_TELEMETRY_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->mqtt_service.telemetry_enabled = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_MQTT_TELEMETRY_ENABLE, config->mqtt_service.telemetry_enabled);

    result = json_config_nvs_read_string(NVS_KEY_MQTT_TELEMETRY_TOPIC, config->mqtt_service.telemetry_topic, sizeof(config->mqtt_service.telemetry_topic));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_MQTT_TELEMETRY_TOPIC, config->mqtt_service.telemetry_topic);

    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_TELEMETRY_QOS, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.telemetry_qos = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_TELEMETRY_QOS, config->mqtt_service.telemetry_qos);

    result = json_config_nvs_read_uint8(NVS_KEY_MQTT_TELEMETRY_FORMAT, &temp_uint8);
    if (result == AICAM_OK)
        config->mqtt_service.telemetry_format = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_MQTT_TELEMETRY_FORMAT, config->mqtt_service.telemetry_format);

    // Stored as uint32 (no uint16 helper); saturate so the invariants clamp
    // an out-of-range value instead of a wrapped one
    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_MS, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.telemetry_batch_ms = (uint16_t)(temp_uint32 > UINT16_MAX ? UINT16_MAX : temp_uint32);
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_MS, config->mqtt_service.telemetry_batch_ms);

    result = json_config_nvs_read_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_BYTES, &temp_uint32);
    if (result == AICAM_OK)
        config->mqtt_service.telemetry_batch_bytes = (uint16_t)(temp_uint32 > UINT16_MAX ? UINT16_MAX : temp_uint32);
    else
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_BYTES, config->mqtt_service.telemetry_batch_bytes);

    // Note: RTMP config is now part of video_stream_mode, loaded below

    // Load work mode configuration
    result = json_config_nvs_read_uint32(NVS_KEY_WORK_MODE, &temp_uint32);
    if (result == AICAM_OK)
        config->work_mode_config.work_mode = (aicam_work_mode_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_WORK_MODE, (uint32_t)config->work_mode_config.work_mode);

    // Load image mode enable
    result = json_config_nvs_read_bool(NVS_KEY_IMAGE_MODE_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.image_mode.enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_IMAGE_MODE_ENABLE, config->work_mode_config.image_mode.enable);

    // Load video stream mode configuration (includes RTMP)
    result = json_config_nvs_read_bool(NVS_KEY_VIDEO_STREAM_MODE_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.video_stream_mode.enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_VIDEO_STREAM_MODE_ENABLE, config->work_mode_config.video_stream_mode.enable);

    // Load RTMP enable
    result = json_config_nvs_read_bool(NVS_KEY_RTMP_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.video_stream_mode.rtmp_enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_RTMP_ENABLE, config->work_mode_config.video_stream_mode.rtmp_enable);

    // Load RTMP URL
    result = json_config_nvs_read_string(NVS_KEY_RTMP_URL, config->work_mode_config.video_stream_mode.rtmp_url, sizeof(config->work_mode_config.video_stream_mode.rtmp_url));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_RTMP_URL, config->work_mode_config.video_stream_mode.rtmp_url);

    // Load RTMP stream key
    result = json_config_nvs_read_string(NVS_KEY_RTMP_STREAM_KEY, config->work_mode_config.video_stream_mode.rtmp_stream_key, sizeof(config->work_mode_config.video_stream_mode.rtmp_stream_key));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_RTMP_STREAM_KEY, config->work_mode_config.video_stream_mode.rtmp_stream_key);

    /* Load RTSP server configuration: these keys are written by the dedicated
     * RTSP APIs (and the full save above). Loading them here keeps the RAM
     * copy in sync — otherwise the first full save after boot would rewrite
     * the boot defaults over the user's NVS values. */
    result = json_config_nvs_read_bool(NVS_KEY_RTSP_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.video_stream_mode.rtsp_enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_RTSP_ENABLE, config->work_mode_config.video_stream_mode.rtsp_enable);

    result = json_config_nvs_read_uint32(NVS_KEY_RTSP_PORT, &temp_uint32);
    if (result == AICAM_OK)
        config->work_mode_config.video_stream_mode.rtsp_port = (uint16_t)temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_RTSP_PORT, (uint32_t)config->work_mode_config.video_stream_mode.rtsp_port);

    result = json_config_nvs_read_string(NVS_KEY_RTSP_AUTH_MODE, config->work_mode_config.video_stream_mode.rtsp_auth_mode, sizeof(config->work_mode_config.video_stream_mode.rtsp_auth_mode));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_RTSP_AUTH_MODE, config->work_mode_config.video_stream_mode.rtsp_auth_mode);

    result = json_config_nvs_read_string(NVS_KEY_RTSP_USERNAME, config->work_mode_config.video_stream_mode.rtsp_username, sizeof(config->work_mode_config.video_stream_mode.rtsp_username));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_RTSP_USERNAME, config->work_mode_config.video_stream_mode.rtsp_username);

    result = json_config_nvs_read_string(NVS_KEY_RTSP_PASSWORD, config->work_mode_config.video_stream_mode.rtsp_password, sizeof(config->work_mode_config.video_stream_mode.rtsp_password));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_RTSP_PASSWORD, config->work_mode_config.video_stream_mode.rtsp_password);

    result = json_config_nvs_read_bool(NVS_KEY_PIR_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_PIR_ENABLE, config->work_mode_config.pir_trigger.enable);

    result = json_config_nvs_read_uint8(NVS_KEY_PIR_PIN, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.pin_number = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_PIR_PIN, config->work_mode_config.pir_trigger.pin_number);

    result = json_config_nvs_read_uint8(NVS_KEY_PIR_TRIGGER_TYPE, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.trigger_type = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_PIR_TRIGGER_TYPE, config->work_mode_config.pir_trigger.trigger_type);

    result = json_config_nvs_read_uint8(NVS_KEY_PIR_DEVICE_TYPE, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.device_type =
            (temp_uint8 <= (uint8_t)AICAM_PIR_DEVICE_IO) ? (aicam_pir_device_type_t)temp_uint8
                                                          : AICAM_PIR_DEVICE_PIR;
    else
        json_config_nvs_write_uint8(NVS_KEY_PIR_DEVICE_TYPE, (uint8_t)config->work_mode_config.pir_trigger.device_type);

    // Load PIR sensor configuration parameters
    result = json_config_nvs_read_uint8(NVS_KEY_PIR_SENSITIVITY, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.sensitivity_level = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_PIR_SENSITIVITY, config->work_mode_config.pir_trigger.sensitivity_level);
    
    result = json_config_nvs_read_uint8(NVS_KEY_PIR_IGNORE_TIME, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.ignore_time_s = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_PIR_IGNORE_TIME, config->work_mode_config.pir_trigger.ignore_time_s);
    
    result = json_config_nvs_read_uint8(NVS_KEY_PIR_PULSE_COUNT, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.pulse_count = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_PIR_PULSE_COUNT, config->work_mode_config.pir_trigger.pulse_count);
    
    result = json_config_nvs_read_uint8(NVS_KEY_PIR_WINDOW_TIME, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.window_time_s = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_PIR_WINDOW_TIME, config->work_mode_config.pir_trigger.window_time_s);

    result = json_config_nvs_read_bool(NVS_KEY_PIR_DISABLE_PREVIEW, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.pir_trigger.disable_in_preview = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_PIR_DISABLE_PREVIEW, config->work_mode_config.pir_trigger.disable_in_preview);

    // Load IO trigger configuration (array of IO_TRIGGER_MAX triggers)
    for (int i = 0; i < IO_TRIGGER_MAX; i++)
    {
        char key_suffix[16];
        snprintf(key_suffix, sizeof(key_suffix), "_%d", i); // e.g., "_0"

        char key_name[32];

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_ENABLE_PREFIX, key_suffix);
        result = json_config_nvs_read_bool(key_name, &config->work_mode_config.io_trigger[i].enable);
        if (result != AICAM_OK)
            json_config_nvs_write_bool(key_name, config->work_mode_config.io_trigger[i].enable);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_PIN_PREFIX, key_suffix);
        result = json_config_nvs_read_uint32(key_name, &config->work_mode_config.io_trigger[i].pin_number);
        if (result != AICAM_OK)
            json_config_nvs_write_uint32(key_name, config->work_mode_config.io_trigger[i].pin_number);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_INPUT_EN_PREFIX, key_suffix);
        result = json_config_nvs_read_bool(key_name, &config->work_mode_config.io_trigger[i].input_enable);
        if (result != AICAM_OK)
            json_config_nvs_write_bool(key_name, config->work_mode_config.io_trigger[i].input_enable);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_OUTPUT_EN_PREFIX, key_suffix);
        result = json_config_nvs_read_bool(key_name, &config->work_mode_config.io_trigger[i].output_enable);
        if (result != AICAM_OK)
            json_config_nvs_write_bool(key_name, config->work_mode_config.io_trigger[i].output_enable);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_INPUT_TYPE_PREFIX, key_suffix);
        result = json_config_nvs_read_uint8(key_name, &config->work_mode_config.io_trigger[i].input_trigger_type);
        if (result != AICAM_OK)
            json_config_nvs_write_uint8(key_name, config->work_mode_config.io_trigger[i].input_trigger_type);

        snprintf(key_name, sizeof(key_name), "%s%s", NVS_KEY_IO_OUTPUT_TYPE_PREFIX, key_suffix);
        result = json_config_nvs_read_uint8(key_name, &config->work_mode_config.io_trigger[i].output_trigger_type);
        if (result != AICAM_OK)
            json_config_nvs_write_uint8(key_name, config->work_mode_config.io_trigger[i].output_trigger_type);
    }

    result = json_config_nvs_read_bool(NVS_KEY_TIMER_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.timer_trigger.enable = temp_bool;
    else
        json_config_nvs_write_bool(NVS_KEY_TIMER_ENABLE, config->work_mode_config.timer_trigger.enable);

    result = json_config_nvs_read_uint8(NVS_KEY_TIMER_CAPTURE_MODE, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.timer_trigger.capture_mode = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_TIMER_CAPTURE_MODE, config->work_mode_config.timer_trigger.capture_mode);

    result = json_config_nvs_read_uint32(NVS_KEY_TIMER_INTERVAL, &temp_uint32);
    if (result == AICAM_OK)
        config->work_mode_config.timer_trigger.interval_sec = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_TIMER_INTERVAL, config->work_mode_config.timer_trigger.interval_sec);

    result = json_config_nvs_read_uint32(NVS_KEY_TIMER_NODE_COUNT, &temp_uint32);
    if (result == AICAM_OK)
        config->work_mode_config.timer_trigger.time_node_count = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_TIMER_NODE_COUNT, config->work_mode_config.timer_trigger.time_node_count);

    // Load time nodes array
    for (int i = 0; i < config->work_mode_config.timer_trigger.time_node_count; i++)
    {
        char key_name[32];
        snprintf(key_name, sizeof(key_name), "%s%d", NVS_KEY_TIMER_NODE_PREFIX, i);
        result = json_config_nvs_read_uint32(key_name, &config->work_mode_config.timer_trigger.time_node[i]);
        if (result != AICAM_OK)
            json_config_nvs_write_uint32(key_name, config->work_mode_config.timer_trigger.time_node[i]);
    }

    // Load weekdays array
    for (int i = 0; i < config->work_mode_config.timer_trigger.time_node_count; i++)
    {
        char key_name[32];
        snprintf(key_name, sizeof(key_name), "%s%d", NVS_KEY_TIMER_WEEKDAYS_PREFIX, i);
        result = json_config_nvs_read_uint8(key_name, &config->work_mode_config.timer_trigger.weekdays[i]);
        if (result != AICAM_OK)
            json_config_nvs_write_uint8(key_name, config->work_mode_config.timer_trigger.weekdays[i]);
    }

    // Load timer interval mode and start time
    result = json_config_nvs_read_uint8(NVS_KEY_TIMER_INTERVAL_MODE, &temp_uint8);
    if (result == AICAM_OK)
        config->work_mode_config.timer_trigger.interval_mode = temp_uint8;
    else
        json_config_nvs_write_uint8(NVS_KEY_TIMER_INTERVAL_MODE, config->work_mode_config.timer_trigger.interval_mode);

    result = json_config_nvs_read_uint32(NVS_KEY_TIMER_START_TIME, &temp_uint32);
    if (result == AICAM_OK)
        config->work_mode_config.timer_trigger.start_time = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_TIMER_START_TIME, config->work_mode_config.timer_trigger.start_time);

    result = json_config_nvs_read_uint32(NVS_KEY_TIMER_END_TIME, &temp_uint32);
    if (result == AICAM_OK) {
        config->work_mode_config.timer_trigger.end_time = temp_uint32;
    } else {
        /* Key absent = config written by firmware that had no end_time at
         * all (its web UI could not even set one): the SCHEDULED scheduler
         * IGNORED the field and ran a full-day grid anchored at start_time.
         * Translate that observed behavior into the new semantics instead
         * of letting 0 fall through as "ends at midnight" (which would
         * silently drop every post-midnight node after OTA): full day =
         * start T with end T-1min. This branch writes the key back, so the
         * migration is strictly ONE-SHOT (first boot after OTA) and
         * idempotent on a failed write. start_time == 0 needs no migration
         * (0/0 is the full-day representation already). */
        timer_trigger_config_t *tt = &config->work_mode_config.timer_trigger;
        if (tt->interval_mode == AICAM_TIMER_INTERVAL_MODE_SCHEDULED &&
            tt->start_time != 0 && tt->start_time < 86400u) {
            tt->end_time = (tt->start_time + 86400u - 60u) % 86400u;
            LOG_CORE_INFO("Legacy config: end_time migrated to full-day window (start %lu, end %lu)",
                          (unsigned long)tt->start_time, (unsigned long)tt->end_time);
        }
        json_config_nvs_write_uint32(NVS_KEY_TIMER_END_TIME, tt->end_time);
    }

    result = json_config_nvs_read_uint32(NVS_KEY_TIMER_ANCHOR, &temp_uint32);
    if (result == AICAM_OK)
        config->work_mode_config.timer_trigger.anchor_time = temp_uint32;
    else
        json_config_nvs_write_uint32(NVS_KEY_TIMER_ANCHOR, config->work_mode_config.timer_trigger.anchor_time);

    result = json_config_nvs_read_string(NVS_KEY_RTSP_URL, config->work_mode_config.video_stream_mode.rtsp_server_url, sizeof(config->work_mode_config.video_stream_mode.rtsp_server_url));
    if (result != AICAM_OK)
        json_config_nvs_write_string(NVS_KEY_RTSP_URL, config->work_mode_config.video_stream_mode.rtsp_server_url);

    result = json_config_nvs_read_bool(NVS_KEY_REMOTE_TRIGGER_ENABLE, &temp_bool);
    if (result == AICAM_OK)
        config->work_mode_config.remote_trigger.enable = temp_bool;
    else if (is_first_boot)
        json_config_nvs_write_bool(NVS_KEY_REMOTE_TRIGGER_ENABLE, config->work_mode_config.remote_trigger.enable);

    // On first boot, flush all default config to Flash at once
    if (is_first_boot) {
        LOG_CORE_INFO("First boot: writing all default config to NVS");
        json_config_save_to_nvs(config);  // Will call flush internally
    }

    // Stored values violating an invariant are corrected in place; persist
    // the corrected fields so the next boot loads a consistent state
    if (json_config_enforce_invariants(config)) {
        json_config_nvs_write_uint8(NVS_KEY_MQTT_TELEMETRY_ENABLE,
                                    config->mqtt_service.telemetry_enabled);
        json_config_nvs_write_uint8(NVS_KEY_MQTT_TELEMETRY_FORMAT,
                                    config->mqtt_service.telemetry_format);
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_MS,
                                     config->mqtt_service.telemetry_batch_ms);
        json_config_nvs_write_uint32(NVS_KEY_MQTT_TELEMETRY_BATCH_BYTES,
                                     config->mqtt_service.telemetry_batch_bytes);
    }

    LOG_CORE_INFO("Config loaded from NVS successfully");
    return AICAM_OK;
}

/* ==================== NVS Helper Functions Implementation ==================== */

// Note: These functions are no longer 'static' as they are part of the
// internal API defined in json_config_internal.h

aicam_result_t json_config_nvs_write_string(const char *key, const char *value)
{
    int result = storage_nvs_write(NVS_USER, key, value, strlen(value) + 1);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}

aicam_result_t json_config_nvs_read_string(const char *key, char *value, size_t max_len)
{
    int result = storage_nvs_read(NVS_USER, key, value, max_len);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}


aicam_result_t json_config_nvs_write_uint32(const char *key, uint32_t value)
{
    char value_str[12];
    snprintf(value_str, sizeof(value_str), "%lu", value);
    int result = storage_nvs_write(NVS_USER, key, value_str, strlen(value_str) + 1);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}

aicam_result_t json_config_nvs_read_uint32(const char *key, uint32_t *value)
{
    char value_str[12];
    int result = storage_nvs_read(NVS_USER, key, value_str, sizeof(value_str));
    if (result >= 0)
    {
        *value = (uint32_t)strtoul(value_str, NULL, 10);
        return AICAM_OK;
    }
    return AICAM_ERROR;
}

aicam_result_t json_config_nvs_write_uint64(const char *key, uint64_t value)
{
    char value_str[21] = {0};
    int i = 0;

    if (value == 0) {
        value_str[i++] = '0';
    } else {
        while (value > 0 && i < 20) {
            value_str[i++] = '0' + (value % 10);
            value /= 10;
        }
    }
    value_str[i] = '\0';
    for (int j = 0; j < i / 2; j++) {
        char tmp = value_str[j];
        value_str[j] = value_str[i - 1 - j];
        value_str[i - 1 - j] = tmp;
    }
    int result = storage_nvs_write(NVS_USER, key, value_str, i + 1);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}

aicam_result_t json_config_nvs_read_uint64(const char *key, uint64_t *value)
{
    char value_str[21] = {0};
    int result = storage_nvs_read(NVS_USER, key, value_str, sizeof(value_str));
    if (result < 0) {
        return AICAM_ERROR;
    }

    uint64_t val = 0;
    const char *p = value_str;
    while (*p == ' ' || *p == '\t') {
        p++;
    }

    while (*p >= '0' && *p <= '9') {
        uint8_t digit = *p - '0';
        if (val > (UINT64_MAX - digit) / 10) {
            return AICAM_ERROR;
        }
        val = val * 10 + digit;
        p++;
    }

    *value = val;
    return AICAM_OK;
}

aicam_result_t json_config_nvs_write_float(const char *key, float value)
{
    char value_str[16];
    snprintf(value_str, sizeof(value_str), "%.6f", value);
    int result = storage_nvs_write(NVS_USER, key, value_str, strlen(value_str) + 1);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}

aicam_result_t json_config_nvs_read_float(const char *key, float *value)
{
    char value_str[16];
    int result = storage_nvs_read(NVS_USER, key, value_str, sizeof(value_str));
    if (result >= 0)
    {
        *value = strtof(value_str, NULL);
        return AICAM_OK;
    }
    return AICAM_ERROR;
}

aicam_result_t json_config_nvs_write_uint8(const char *key, uint8_t value)
{
    char value_str[4];
    snprintf(value_str, sizeof(value_str), "%u", value);
    int result = storage_nvs_write(NVS_USER, key, value_str, strlen(value_str) + 1);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}

aicam_result_t json_config_nvs_read_uint8(const char *key, uint8_t *value)
{
    char value_str[4];
    int result = storage_nvs_read(NVS_USER, key, value_str, sizeof(value_str));
    if (result >= 0)
    {
        *value = (uint8_t)strtoul(value_str, NULL, 10);
        return AICAM_OK;
    }
    return AICAM_ERROR;
}

aicam_result_t json_config_nvs_write_bool(const char *key, aicam_bool_t value)
{
    const char *bool_str = (value == AICAM_TRUE) ? "1" : "0";
    int result = storage_nvs_write(NVS_USER, key, bool_str, strlen(bool_str) + 1);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}

aicam_result_t json_config_nvs_read_bool(const char *key, aicam_bool_t *value)
{
    char value_str[2];
    int result = storage_nvs_read(NVS_USER, key, value_str, sizeof(value_str));
    if (result >= 0)
    {
        *value = (strcmp(value_str, "1") == 0) ? AICAM_TRUE : AICAM_FALSE;
        return AICAM_OK;
    }
    return AICAM_ERROR;
}

aicam_result_t json_config_nvs_write_int32(const char *key, int32_t value)
{
    char value_str[12];
    snprintf(value_str, sizeof(value_str), "%ld", value);
    int result = storage_nvs_write(NVS_USER, key, value_str, strlen(value_str) + 1);
    return (result >= 0) ? AICAM_OK : AICAM_ERROR;
}

aicam_result_t json_config_nvs_read_int32(const char *key, int32_t *value)
{
    char value_str[12];
    int result = storage_nvs_read(NVS_USER, key, value_str, sizeof(value_str));
    if (result >= 0) {
        *value = (int32_t)strtol(value_str, NULL, 10);
        return AICAM_OK;
    }
    return AICAM_ERROR;
}