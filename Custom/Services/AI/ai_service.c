/**
 * @file ai_service.c
 * @brief AI Service Implementation
 * @details AI Service Implementation, support video pipeline management and AI inference control
 */

#include "ai_service.h"
#include "aicam_types.h"
#include "debug.h"
#include "buffer_mgr.h"
#include "dev_manager.h"
#include "mem.h"
#include "pixel_format_map.h"
#include "ai_draw_service.h"
#include <string.h>
#include <stdio.h>
#include "buffer_mgr.h"
#include "mem_map.h"
#include "json_config_mgr.h"
#include "video_camera_node.h"
#include "device_service.h"
#include "camera.h"
#include "cmw_camera.h"
#include "image_utils.h"
#include "Services/Video/video_stream_hub.h"
#include "mqtt_service.h"
#include "drtc.h"
#include "common_utils.h"
#include "cbor_enc.h"
#include "rng.h"

/* Geometry of the capture-exclusive PIPE1 while the preview streams PIPE2.
 * Restored to full 4MP after the 720p bandwidth A/B: stripes reduced but
 * white speckles persisted at 720p, so the write bandwidth is not the sole
 * source (see the buffer_get_latest_ready IRQ critical section too). */
#define PIPE2_CAPTURE_PIPE1_W 2688
#define PIPE2_CAPTURE_PIPE1_H 1520

static aicam_result_t apply_stream_params_locked(const video_stream_param_t *override);

/* PIPE2 / AI-pipe geometry: loaded model_info wins over NVS. apply_stream_params
 * used to re-read NVS after init_callback had already programmed the driver from
 * the new model — a stale ai_pipe_width/height (e.g. 480x224) then overwrote
 * pipe2 + encoder and left the preview / AI idle on the wrong size. */
static void resolve_ai_pipe_geometry(uint32_t *width, uint32_t *height)
{
    nn_model_info_t mi;
    if (nn_get_model_info(&mi) == 0 &&
        mi.input_width != 0 && mi.input_height != 0) {
        if (width) *width = mi.input_width;
        if (height) *height = mi.input_height;
        (void)json_config_sync_ai_pipe_nvs_from_input_size(mi.input_width, mi.input_height);
        return;
    }
    json_config_get_ai_pipe_size(width, height);
}

/* ==================== AI Service Context ==================== */

/**
 * @brief AI service context structure
 */
typedef struct {
    aicam_bool_t initialized;              // Service initialization status
    aicam_bool_t running;                  // Service running status
    service_state_t state;                 // Service state
    ai_service_config_t config;            // Service configuration
    ai_service_stats_t stats;              // Service statistics
    
    // Pipeline components - Two separate pipelines
    video_pipeline_t *camera_pipeline;     // Camera->Encoder pipeline handle
    video_pipeline_t *ai_pipeline;         // AI pipeline handle
    
    // Camera pipeline nodes
    video_node_t *camera_node;             // Camera node handle
    video_node_t *encoder_node;            // Encoder node handle
    uint32_t camera_node_id;               // Camera node ID in camera pipeline
    uint32_t encoder_node_id;              // Encoder node ID in camera pipeline
    
    // AI pipeline nodes
    video_node_t *ai_node;                 // AI node handle
    uint32_t ai_node_id;                   // AI node ID in AI pipeline
    
    // Pipeline state
    aicam_bool_t camera_pipeline_initialized;  // Camera pipeline initialization status
    aicam_bool_t camera_pipeline_running;      // Camera pipeline running status
    aicam_bool_t ai_pipeline_initialized;      // AI pipeline initialization status
    aicam_bool_t ai_pipeline_running;          // AI pipeline running status
} ai_service_context_t;

static ai_service_context_t g_ai_service = {0};

/* ==================== Continuous AI Telemetry Context ==================== */

#define AI_TELEMETRY_FLAG_RESULT    0x0001U
#define AI_TELEMETRY_MAX_DETECTS    32   // matches max_detections in the AI configs
#define AI_TELEMETRY_MAX_KEYPOINTS  64

#define AI_TELEMETRY_CBOR_VERSION   1U
// Bounds the worst-case CBOR beat (32 MPE detects x 33 keypoints) with margin
#define AI_TELEMETRY_ENCODE_BUF_SIZE (16U * 1024U)

#define AI_TELEMETRY_BATCH_VERSION  2U
// The largest cap, or a beat as large as the encode buffer alone, plus the envelope
#define AI_TELEMETRY_BATCH_BUF_SIZE (AI_TELEMETRY_ENCODE_BUF_SIZE + 1024U)

/**
 * @brief One published telemetry beat, deep-copied at inference time
 * @details The pp module rewrites its output buffers on every inference (on
 *          any path, including captures), so the pointer-backed payloads in
 *          nn_result_t are rebased into the telemetry-owned buffers below.
 */
typedef struct {
    nn_result_t result;                    // Result with detect/keypoint pointers rebased
    uint32_t frame_id;                     // Sensor frame the inference ran on
    uint32_t inference_time_ms;            // Measured wall time of this inference
    uint64_t timestamp_ms;                 // RTC time the result was snapshotted
    uint32_t tick;                         // OS tick (1 ms) the result was snapshotted
    uint32_t index;                        // Beats offered before this one
    char model_name[64];                   // From nn_model_info_t.name
    aicam_bool_t valid;                    // Snapshot holds a publishable result
    aicam_bool_t consumed;                 // Publisher has taken this beat
} ai_telemetry_snapshot_t;

/*
 * Batches (telemetry_batch_ms > 0): several beats per message, in either format.
 *
 *   CBOR: {v: 2, dev, model, boot, n, dropc, t0, up0, b: [{dt, fid, it, r}, ...]}
 *   JSON: {"type": "ai_telemetry_batch", "device", "model_name", "boot", "n", "dropc",
 *          "timestamp_ms", "uptime_ms", "beats": [{"dt", "frame_id", "inference_time_ms",
 *          "ai_result"}, ...]}
 *
 * The envelope is written when a batch opens with its first beat; each beat
 * follows as encoded bytes, its dt (ms since the first beat) in front. The
 * CBOR beats array header always takes a two-byte count (0x99) so it can be
 * written at close: not the shortest form below 256 beats, which every CBOR
 * decoder accepts.
 */

/**
 * @brief Envelope fields, set by the first beat of a batch
 * @note Between two batches of one (dev, boot), n - (n_prev + count_prev)
 *       beats are missing, dropc - dropc_prev of them lost on the device and
 *       the rest in transport.
 */
typedef struct {
    char dev[64];                          // MQTT client id
    char model[64];                        // Model name
    uint32_t boot;                         // Random, redrawn whenever batching turns on
    uint32_t n;                            // Index of the first beat among all beats offered
    uint32_t dropc;                        // n minus the beats in batches closed before this one
    uint64_t t0_ms;                        // RTC ms of the first beat
    uint32_t up0_ms;                       // OS tick of the first beat
} ai_telemetry_batch_env_t;

/**
 * @brief One batch in a buffer; open while count > 0
 */
typedef struct {
    uint8_t *buf;                          // Payload buffer, allocated when batching first turns on
    size_t size;                           // Buffer size in bytes
    size_t len;                            // Bytes written
    size_t env_len;                        // Envelope bytes, up to the first beat
    uint32_t count;                        // Beats appended
    uint32_t up0_ms;                       // dt base
    uint8_t json;                          // JSON rather than CBOR
} ai_telemetry_batch_t;

static struct {
    aicam_bool_t initialized;              // Telemetry unit initialization status
    volatile aicam_bool_t task_running;    // Publisher task loop gate
    volatile aicam_bool_t task_exited;     // Publisher task exit handshake
    osThreadId_t task_handle;              // Publisher task handle
    osEventFlagsId_t event_flags;          // New-result signal to the publisher task
    osMutexId_t snapshot_mutex;            // Guards snapshot and the copy buffers
    ai_telemetry_snapshot_t snapshot;      // Latest result handed to the publisher
    od_detect_t *od_detects;               // Deep-copy destination (OD)
    mpe_detect_t *mpe_detects;             // Deep-copy destination (MPE)
    spe_keypoint_t *spe_keypoints;         // Deep-copy destination (SPE)
    iseg_detect_t *iseg_detects;           // Deep-copy destination (ISEG, masks omitted)
    uint8_t *encode_buf;                   // Beat encode buffer
    video_hub_subscriber_id_t hub_sub_id;  // Hub subscription that holds the pipeline running
    ai_telemetry_batch_t batch;            // Open batch (publisher task only)
    uint32_t beats_offered;                // Beats offered by the callback (callback thread only)
    uint32_t beats_closed;                 // Beats in batches closed for publishing (task only)
    uint32_t boot_id;                      // Random, redrawn whenever batching turns on
    aicam_bool_t batching;                 // Batching was on at the last wake-up (task only)
    aicam_bool_t model_changed;            // Model reloaded since the last beat batched (snapshot_mutex)
} g_ai_telemetry = {0};

static uint8_t ai_telemetry_task_stack[1024 * 4] ALIGN_32 IN_PSRAM;

/* ==================== Internal Function Declarations ==================== */

static void ai_telemetry_result_callback(const nn_result_t *result, uint32_t frame_id,
                                         uint32_t inference_time_ms, void *user_data);
static aicam_result_t ai_telemetry_hub_frame_cb(const video_hub_frame_t *frame, void *user_data);
static void ai_telemetry_task(void *argument);
static void ai_telemetry_publish(void);
static void ai_telemetry_reconcile_pipeline(void);
static void ai_telemetry_invalidate_snapshot(void);
static aicam_result_t ai_telemetry_init(void);
static aicam_bool_t ai_telemetry_stop_task(void);
static void ai_telemetry_deinit(void);

static void ai_camera_pipeline_event_callback(video_pipeline_t *pipeline,
                                             uint32_t event_type,
                                             void *data,
                                             void *user_data);

static void ai_ai_pipeline_event_callback(video_pipeline_t *pipeline,
                                         uint32_t event_type,
                                         void *data,
                                         void *user_data);

static aicam_result_t ai_create_camera_pipeline_nodes(const ai_service_config_t *config);
static aicam_result_t ai_create_ai_pipeline_nodes(const ai_service_config_t *config);
static aicam_result_t ai_connect_camera_pipeline_nodes(void);
static aicam_result_t ai_connect_ai_pipeline_nodes(void);

static aicam_result_t ai_reload_model_restart_pipeline(void);

static aicam_result_t ai_service_draw_callback(uint8_t *frame_buffer, 
                                             uint32_t width, 
                                             uint32_t height, 
                                             uint32_t frame_id,
                                             void *user_data);

/* ==================== AI Service Implementation ==================== */

aicam_result_t ai_service_init(void *config)
{
    if (g_ai_service.initialized) {
        return AICAM_ERROR_ALREADY_INITIALIZED;
    }
    
    LOG_SVC_INFO("Initializing AI Service...");
    
    // Initialize service context
    memset(&g_ai_service, 0, sizeof(ai_service_context_t));

    // get ai debug configuration
    ai_get_ai_config(&g_ai_service.config);

    // Apply custom configuration if provided
    if (config) {
        ai_service_config_t *custom_config = (ai_service_config_t*)config;
        memcpy(&g_ai_service.config, custom_config, sizeof(ai_service_config_t));
    }
    
    g_ai_service.initialized = AICAM_TRUE;
    g_ai_service.state = SERVICE_STATE_INITIALIZED;
    
    LOG_SVC_INFO("AI Service initialized successfully");
    
    return AICAM_OK;
}

aicam_result_t ai_service_start(void)
{
    if (!g_ai_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (g_ai_service.running) {
        return AICAM_ERROR_ALREADY_INITIALIZED;
    }
    
    LOG_SVC_INFO("Starting AI Service...");
    
    // Initialize pipeline
    aicam_result_t result = ai_pipeline_init(&g_ai_service.config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to initialize AI pipeline: %d", result);
        return result;
    }

    // Telemetry is auxiliary: a failure here must not take down the service
    if (ai_telemetry_init() != AICAM_OK) {
        LOG_SVC_WARN("AI telemetry unavailable, continuing without it");
    }

    g_ai_service.running = AICAM_TRUE;
    g_ai_service.state = SERVICE_STATE_RUNNING;
    g_ai_service.stats.start_time_ms = osKernelGetTickCount();
    
    LOG_SVC_INFO("AI Service started successfully");
    
    return AICAM_OK;
}

aicam_result_t ai_service_stop(void)
{
    if (!g_ai_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (!g_ai_service.running) {
        return AICAM_ERROR_UNAVAILABLE;
    }
    
    LOG_SVC_INFO("Stopping AI Service...");

    // Order matters: stop the telemetry task and unregister the result
    // callback first (kills the reconciler so it cannot restart the pipeline),
    // then stop the pipeline so the AI node thread drains any in-flight
    // callback, and only then free the telemetry snapshot resources.
    ai_telemetry_stop_task();

    // Stop pipeline
    ai_pipeline_stop();

    ai_telemetry_deinit();
    
    g_ai_service.running = AICAM_FALSE;
    g_ai_service.state = SERVICE_STATE_INITIALIZED;
    g_ai_service.stats.end_time_ms = osKernelGetTickCount();
    
    LOG_SVC_INFO("AI Service stopped successfully");
    
    return AICAM_OK;
}

aicam_result_t ai_service_deinit(void)
{
    if (!g_ai_service.initialized) {
        return AICAM_OK;
    }
    
    // Stop if running
    if (g_ai_service.running) {
        ai_service_stop();
    }
    
    LOG_SVC_INFO("Deinitializing AI Service...");
    
    // Deinitialize pipeline
    ai_pipeline_deinit();
    
    // Reset context
    memset(&g_ai_service, 0, sizeof(ai_service_context_t));
    
    LOG_SVC_INFO("AI Service deinitialized successfully");
    
    return AICAM_OK;
}

service_state_t ai_service_get_state(void)
{
    return g_ai_service.state;
}

/* ==================== AI Pipeline Management Functions ==================== */

aicam_result_t ai_pipeline_init(ai_service_config_t *config)
{
    if (!config) {
        LOG_SVC_ERROR("Invalid pipeline configuration");
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (g_ai_service.camera_pipeline_initialized && g_ai_service.ai_pipeline_initialized) {
        LOG_SVC_WARN("AI pipelines already initialized");
        return AICAM_OK;
    }
    
    LOG_SVC_INFO("Initializing AI pipelines: %dx%d@%dfps, AI=%s",
                  config->width, config->height, config->fps,
                  config->ai_enabled ? "enabled" : "disabled");
    
    // Initialize video pipeline system
    aicam_result_t result = video_pipeline_system_init();
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to initialize video pipeline system: %d", result);
        return result;
    }
    
    // Create camera pipeline configuration
    video_pipeline_config_t camera_pipeline_config = {
        .name = "CameraPipeline",
        .max_nodes = 2,
        .max_connections = 1,
        .global_flow_mode = FLOW_MODE_PUSH,
        .auto_start = AICAM_FALSE,
        .event_callback = ai_camera_pipeline_event_callback,
        .user_data = &g_ai_service
    };
    
    // Create camera pipeline
    result = video_pipeline_create(&camera_pipeline_config, &g_ai_service.camera_pipeline);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to create camera pipeline: %d", result);
        return result;
    }
    
    // Create AI pipeline configuration
    video_pipeline_config_t ai_pipeline_config = {
        .name = "AIPipeline",
        .max_nodes = 1,
        .max_connections = 0,
        .global_flow_mode = FLOW_MODE_PUSH,
        .auto_start = AICAM_FALSE,
        .event_callback = ai_ai_pipeline_event_callback,
        .user_data = &g_ai_service
    };
    
    // // Create AI pipeline
    result = video_pipeline_create(&ai_pipeline_config, &g_ai_service.ai_pipeline);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to create AI pipeline: %d", result);
        video_pipeline_destroy(g_ai_service.camera_pipeline);
        g_ai_service.camera_pipeline = NULL;
        return result;
    }
    
    // Create camera pipeline nodes
    ai_get_normal_config(config);
    result = ai_create_camera_pipeline_nodes(config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to create camera pipeline nodes: %d", result);
        video_pipeline_destroy(g_ai_service.camera_pipeline);
        video_pipeline_destroy(g_ai_service.ai_pipeline);
        g_ai_service.camera_pipeline = NULL;
        g_ai_service.ai_pipeline = NULL;
        return result;
    }
    
    // Create AI pipeline nodes
    ai_get_ai_config(config);
    result = ai_create_ai_pipeline_nodes(config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to create AI pipeline nodes: %d", result);
        video_pipeline_destroy(g_ai_service.camera_pipeline);
        video_pipeline_destroy(g_ai_service.ai_pipeline);
        g_ai_service.camera_pipeline = NULL;
        g_ai_service.ai_pipeline = NULL;
        return result;
    }
    
    // Connect camera pipeline nodes
    result = ai_connect_camera_pipeline_nodes();
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to connect camera pipeline nodes: %d", result);
        video_pipeline_destroy(g_ai_service.camera_pipeline);
        video_pipeline_destroy(g_ai_service.ai_pipeline);
        g_ai_service.camera_pipeline = NULL;
        g_ai_service.ai_pipeline = NULL;
        return result;
    }
    
    // Connect AI pipeline nodes (no connections needed for standalone AI node)
    result = ai_connect_ai_pipeline_nodes();
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to connect AI pipeline nodes: %d", result);
        video_pipeline_destroy(g_ai_service.camera_pipeline);
        video_pipeline_destroy(g_ai_service.ai_pipeline);
        g_ai_service.camera_pipeline = NULL;
        g_ai_service.ai_pipeline = NULL;
        return result;
    }
    
    g_ai_service.camera_pipeline_initialized = AICAM_TRUE;
    g_ai_service.ai_pipeline_initialized = AICAM_TRUE;
    
    LOG_SVC_INFO("AI pipelines initialized successfully");
    LOG_SVC_INFO("Camera Pipeline: Camera -> Encoder");
    LOG_SVC_INFO("AI Pipeline: AI (standalone)");
    
    return AICAM_OK;
}

aicam_result_t ai_pipeline_start(void)
{
    if (!g_ai_service.camera_pipeline_initialized || !g_ai_service.ai_pipeline_initialized) {
        LOG_SVC_ERROR("AI pipelines not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (g_ai_service.camera_pipeline_running && g_ai_service.ai_pipeline_running) {
        LOG_SVC_WARN("AI pipelines already running");
        return AICAM_OK;
    }

    /* Self-heal a camera device that was stopped behind our back: an
     * interrupted OTA upload stops the camera (XSPI bus contention) and if its
     * cleanup path never runs (client Wi-Fi drop -> no TCP close -> no
     * MG_EV_CLOSE), the device stays stopped. The camera node's start does NOT
     * bring the device up (device_start is deliberately not called there), so
     * the pipelines would run against a dead camera: encoder starves, AI node
     * loops on pipe2 fetch failures. Restart the device before starting.
     *
     * Why pipe2_state is NOT part of the detection condition: camera_stop()
     * stops ALL ctrl-enabled pipes atomically and the ctrl bits are frozen
     * while the camera runs (SET_PIPE_CTRL answers BUSY), so "camera running,
     * pipe2 alone stopped" cannot occur — camera down here implies both
     * enabled pipes are down. pipe2_state == STOP with the camera running
     * means PIPE2 simply is not enabled in the ctrl bits (e.g. a quick
     * snapshot reconfigured PIPE1-only while stopped), which a bare restart
     * would not fix; instead re-assert BOTH pipe bits before restarting, since
     * reaching here means the AI pipeline (the pipe2 consumer) is about to
     * run. */
    {
        device_t *camera_dev = device_find_pattern(CAMERA_DEVICE_NAME, DEV_TYPE_VIDEO);
        camera_state_t cam_state = {0};
        if (camera_dev != NULL &&
            device_ioctl(camera_dev, CAM_CMD_GET_STATE,
                         (uint8_t *)&cam_state, sizeof(cam_state)) == AICAM_OK &&
            (cam_state.camera_state != CAMERA_START || cam_state.pipe1_state != PIPE_START)) {
            LOG_SVC_WARN("Camera device not running (cam=%d pipe1=%d pipe2=%d), restarting before pipelines",
                         (int)cam_state.camera_state, (int)cam_state.pipe1_state, (int)cam_state.pipe2_state);
            if (cam_state.camera_state != CAMERA_START) {
                uint8_t pipe_ctrl = CAMERA_CTRL_PIPE1_BIT | CAMERA_CTRL_PIPE2_BIT;
                (void)device_ioctl(camera_dev, CAM_CMD_SET_PIPE_CTRL, &pipe_ctrl, 0);
            }
            aicam_result_t cam_result = device_service_camera_start();
            if (cam_result != AICAM_OK) {
                LOG_SVC_ERROR("Failed to restart camera device: %d", cam_result);
                return cam_result;
            }
        }
    }

    // Start camera pipeline
    aicam_result_t result = video_pipeline_start(g_ai_service.camera_pipeline);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to start camera pipeline: %d", result);
        return result;
    }

    /* Diagnostic: post-start pipe states + effective pipe1 geometry (locate
     * the frozen-stream case after PIPE2 -> pipe1 mode switches). */
    {
        device_t *cd = device_find_pattern(CAMERA_DEVICE_NAME, DEV_TYPE_VIDEO);
        camera_state_t cs; memset(&cs, 0, sizeof(cs));
        pipe_params_t p1; memset(&p1, 0, sizeof(p1));
        if (cd) {
            (void)device_ioctl(cd, CAM_CMD_GET_STATE, (uint8_t *)&cs, sizeof(cs));
            (void)device_ioctl(cd, CAM_CMD_GET_PIPE1_PARAM, (uint8_t *)&p1, sizeof(p1));
            LOG_SVC_INFO("[PSTRT] cam=%d p1=%d(%ux%u nb%u) p2=%d",
                          (int)cs.camera_state, (int)cs.pipe1_state,
                          (unsigned)p1.width, (unsigned)p1.height, (unsigned)p1.buffer_nb,
                          (int)cs.pipe2_state);
        }
    }

    g_ai_service.camera_pipeline_running = AICAM_TRUE;
    
    // Start AI pipeline
    result = video_pipeline_start(g_ai_service.ai_pipeline);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to start AI pipeline: %d", result);
        // Stop camera pipeline on AI pipeline failure
        video_pipeline_stop(g_ai_service.camera_pipeline);
        g_ai_service.camera_pipeline_running = AICAM_FALSE;
        return result;
    }
    
    g_ai_service.ai_pipeline_running = AICAM_TRUE;
    
    LOG_SVC_INFO("AI pipelines started successfully");
    LOG_SVC_INFO("Camera Pipeline: Camera -> Encoder");
    LOG_SVC_INFO("AI Pipeline: AI (standalone)");
    
    return AICAM_OK;
}

aicam_result_t ai_pipeline_stop(void)
{
    if (!g_ai_service.camera_pipeline_initialized || !g_ai_service.ai_pipeline_initialized) {
        LOG_SVC_ERROR("AI pipelines not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (!g_ai_service.camera_pipeline_running && !g_ai_service.ai_pipeline_running) {
        LOG_SVC_WARN("AI pipelines not running");
        return AICAM_OK;
    }
    
    aicam_result_t result = AICAM_OK;
    
    // Stop camera pipeline
    if (g_ai_service.camera_pipeline_running) {
        aicam_result_t camera_result = video_pipeline_stop(g_ai_service.camera_pipeline);
        if (camera_result != AICAM_OK) {
            LOG_SVC_ERROR("Failed to stop camera pipeline: %d", camera_result);
            result = camera_result;
        } else {
            g_ai_service.camera_pipeline_running = AICAM_FALSE;
        }
    }
    
    // Stop AI pipeline
    if (g_ai_service.ai_pipeline_running) {
        aicam_result_t ai_result = video_pipeline_stop(g_ai_service.ai_pipeline);
        if (ai_result != AICAM_OK) {
            LOG_SVC_ERROR("Failed to stop AI pipeline: %d", ai_result);
            result = ai_result;
        } else {
            g_ai_service.ai_pipeline_running = AICAM_FALSE;
        }
    }
    
    LOG_SVC_INFO("AI pipelines stopped successfully");

    /* Encoder session is torn down with the camera pipeline; drop the stale
     * SPS/PPS cache so the next pipeline start re-extracts fresh params.
     * Otherwise the MSE player is fed stale SPS/PPS and the preview stays
     * black after a model reload / pipeline restart. */
    if (video_hub_is_initialized()) {
        video_hub_invalidate_sps_pps();
    }

    return result;
}

void ai_pipeline_deinit(void)
{
    if (!g_ai_service.camera_pipeline_initialized && !g_ai_service.ai_pipeline_initialized) {
        return;
    }
    
    // Stop pipelines if running
    if (g_ai_service.camera_pipeline_running || g_ai_service.ai_pipeline_running) {
        ai_pipeline_stop();
    }
    
    // Destroy camera pipeline
    if (g_ai_service.camera_pipeline) {
        video_pipeline_destroy(g_ai_service.camera_pipeline);
        g_ai_service.camera_pipeline = NULL;
    }
    
    // Destroy AI pipeline
    if (g_ai_service.ai_pipeline) {
        video_pipeline_destroy(g_ai_service.ai_pipeline);
        g_ai_service.ai_pipeline = NULL;
    }
    
    // Deinitialize video pipeline system
    // video_pipeline_system_deinit();
    
    g_ai_service.camera_pipeline_initialized = AICAM_FALSE;
    g_ai_service.camera_pipeline_running = AICAM_FALSE;
    g_ai_service.ai_pipeline_initialized = AICAM_FALSE;
    g_ai_service.ai_pipeline_running = AICAM_FALSE;
    
    LOG_SVC_INFO("AI pipelines deinitialized");
}

static volatile uint32_t s_pipeline_reconfig_depth = 0;

void ai_pipeline_reconfig_enter(void)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    s_pipeline_reconfig_depth++;
    __set_PRIMASK(primask);
}

void ai_pipeline_reconfig_exit(void)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    if (s_pipeline_reconfig_depth > 0) {
        s_pipeline_reconfig_depth--;
    }
    __set_PRIMASK(primask);
}

aicam_bool_t ai_pipeline_is_reconfiguring(void)
{
    return (s_pipeline_reconfig_depth > 0) ? AICAM_TRUE : AICAM_FALSE;
}

aicam_bool_t ai_pipeline_is_running(void)
{
    return g_ai_service.camera_pipeline_running && g_ai_service.ai_pipeline_running;
}

aicam_bool_t ai_pipeline_is_initialized(void)
{
    return g_ai_service.camera_pipeline_initialized && g_ai_service.ai_pipeline_initialized;
}

video_node_t* ai_service_get_ai_node(void)
{
    if (!g_ai_service.initialized || !g_ai_service.ai_pipeline_initialized) {
        LOG_SVC_ERROR("AI service not initialized");
        return NULL;
    }
    
    return g_ai_service.ai_node;
}

aicam_result_t ai_service_get_nn_result(nn_result_t *result, uint32_t frame_id)
{
    if (!result) {
        LOG_SVC_ERROR("Invalid parameter for AI service get NN result");
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.initialized || !g_ai_service.ai_pipeline_initialized) {
        LOG_SVC_ERROR("AI service not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (!g_ai_service.ai_node) {
        LOG_SVC_ERROR("AI node not available");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Get NN result from AI node
    aicam_result_t ret = video_ai_node_get_best_nn_result(g_ai_service.ai_node, result, frame_id);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get NN result from AI node: %d", ret);
        return ret;
    }

    //LOG_SVC_DEBUG("Retrieved NN result from AI service: %d detections", result->od.nb_detect);
    return AICAM_OK;
}

aicam_result_t ai_service_get_model_info(nn_model_info_t *model_info)
{
    if (!model_info) {
        LOG_SVC_ERROR("Invalid parameter for AI service get model info");
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    return nn_get_model_info(model_info);
}

/* ==================== Internal Functions ==================== */

static aicam_result_t ai_service_draw_callback(uint8_t *frame_buffer, 
                                             uint32_t width, 
                                             uint32_t height, 
                                             uint32_t frame_id,
                                             void *user_data)
{
    if (!frame_buffer) {
        LOG_SVC_ERROR("Invalid frame buffer for AI drawing");
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Get latest NN result from AI service
    nn_result_t nn_result;
    memset(&nn_result, 0, sizeof(nn_result_t));
    
    aicam_result_t ai_ret = ai_service_get_nn_result(&nn_result, frame_id);
    if (ai_ret == AICAM_OK && (nn_result.od.nb_detect > 0 || nn_result.mpe.nb_detect > 0)) {
        
        // Initialize AI draw service if not already done
        if (!ai_draw_is_initialized()) {
            ai_draw_config_t draw_config;
            ai_draw_get_default_config(&draw_config);
            draw_config.image_width = width;
            draw_config.image_height = height;
            
            aicam_result_t draw_init_ret = ai_draw_service_init(&draw_config);
            if (draw_init_ret != AICAM_OK) {
                LOG_SVC_WARN("Failed to initialize AI draw service: %d", draw_init_ret);
                return draw_init_ret;
            } else {
                LOG_SVC_INFO("AI draw service initialized for camera callback");
            }
        }
        
        // Draw AI results on the frame buffer
        if (ai_draw_is_initialized()) {
            aicam_result_t draw_ret = ai_draw_results(frame_buffer, width, height, &nn_result);
            if (draw_ret == AICAM_OK) {
                return AICAM_OK;
            } else {
                LOG_SVC_WARN("Failed to draw AI results on camera frame: %d", draw_ret);
                return draw_ret;
            }
        }
    } else if (ai_ret != AICAM_OK && ai_ret != AICAM_ERROR_NOT_INITIALIZED) {
        LOG_SVC_WARN("Failed to get NN result for camera drawing: %d", ai_ret);
    }
    
    // No detections or AI not ready - this is normal
    return AICAM_OK;
}

static void ai_camera_pipeline_event_callback(video_pipeline_t *pipeline,
                                             uint32_t event_type,
                                             void *data,
                                             void *user_data)
{
    switch (event_type) {
        case VIDEO_PIPELINE_EVENT_STARTED:
            LOG_SVC_INFO("Camera Pipeline event: Pipeline started");
            break;
            
        case VIDEO_PIPELINE_EVENT_STOPPED:
            LOG_SVC_INFO("Camera Pipeline event: Pipeline stopped");
            break;
            
        case VIDEO_PIPELINE_EVENT_ERROR:
            LOG_SVC_ERROR("Camera Pipeline event: Pipeline error");
            break;
            
        case VIDEO_PIPELINE_EVENT_NODE_ADDED:
            LOG_SVC_INFO("Camera Pipeline event: Node added");
            break;
            
        case VIDEO_PIPELINE_EVENT_CONNECTED:
            LOG_SVC_INFO("Camera Pipeline event: Nodes connected");
            break;
            
        default:
            LOG_SVC_DEBUG("Camera Pipeline event: Unknown event %d from pipeline", event_type);
            break;
    }
}

static void ai_ai_pipeline_event_callback(video_pipeline_t *pipeline,
                                         uint32_t event_type,
                                         void *data,
                                         void *user_data)
{
    switch (event_type) {
        case VIDEO_PIPELINE_EVENT_STARTED:
            LOG_SVC_INFO("AI Pipeline event: Pipeline started");
            break;
            
        case VIDEO_PIPELINE_EVENT_STOPPED:
            LOG_SVC_INFO("AI Pipeline event: Pipeline stopped");
            break;
            
        case VIDEO_PIPELINE_EVENT_ERROR:
            LOG_SVC_ERROR("AI Pipeline event: Pipeline error");
            break;
            
        case VIDEO_PIPELINE_EVENT_NODE_ADDED:
            LOG_SVC_INFO("AI Pipeline event: Node added");
            break;
            
        case VIDEO_PIPELINE_EVENT_CONNECTED:
            LOG_SVC_INFO("AI Pipeline event: Nodes connected");
            break;
            
        default:
            LOG_SVC_DEBUG("AI Pipeline event: Unknown event %d from pipeline", event_type);
            break;
    }
}

static aicam_result_t ai_create_camera_pipeline_nodes(const ai_service_config_t *config)
{
    // Create camera node configuration
    video_camera_config_t camera_config;
    video_camera_get_default_config(&camera_config);
    camera_config.width = config->width;
    camera_config.height = config->height;
    camera_config.fps = config->fps;
    camera_config.bpp = config->bpp;
    camera_config.format = config->format;
    camera_config.ai_enabled = config->ai_enabled;
    camera_config.overlay_results = config->overlay_results;

    /* Stream params decide the source pipe; PIPE2 = encode the AI pipe's
     * frames directly (pipe1 stays free for still capture). */
    video_stream_param_t vs;
    (void)json_config_get_video_stream_param(&vs);
    camera_config.pipe_id = (vs.resolution == STREAM_RES_PIPE2) ? 2 : 1;

    // Create encoder node configuration: match the camera node's output.
    // In PIPE2 mode the camera node emits converted ARGB8888. The DCMIPP
    // pipe2 runs with enable_swap=1, so the bytes in that buffer are actually
    // B-G-R ordered: the VENC must interpret them as BGR888 or faces come
    // out blue (red/blue channels swapped).
    video_encoder_config_t encoder_config;
    video_encoder_get_default_config(&encoder_config);
    encoder_config.width = config->width;
    encoder_config.height = config->height;
    encoder_config.fps = config->fps;
    /* Encoder input follows the camera format: PIPE2-RGB565 (EXPERIMENT A)
     * feeds the encoder directly; only the packed-RGB888 pipe2 needs the
     * 32-bit-container BGR888 interpretation. */
    {
        int enc_fmt = fmt_dcmipp_to_enc(config->format);
        encoder_config.input_type = (enc_fmt >= 0)
            ? (uint32_t)enc_fmt : (uint32_t)H264ENC_BGR888;
    }
    encoder_config.bitrate = vs.bitrate_kbps;
    encoder_config.gop_len = (uint32_t)vs.gop_sec * config->fps;
    
    // Create camera and encoder nodes
    g_ai_service.camera_node = video_camera_node_create("CameraPipelineCamera", &camera_config);
    g_ai_service.encoder_node = video_encoder_node_create("CameraPipelineEncoder", &encoder_config);
    
    if (!g_ai_service.camera_node || !g_ai_service.encoder_node) {
        LOG_SVC_ERROR("Failed to create camera pipeline nodes");
        return AICAM_ERROR_NO_MEMORY;
    }
    
    // Register nodes with camera pipeline
    aicam_result_t result = video_pipeline_register_node(g_ai_service.camera_pipeline,
                                                        g_ai_service.camera_node, 
                                                        &g_ai_service.camera_node_id);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to register camera node: %d", result);
        return result;
    }
    
    result = video_pipeline_register_node(g_ai_service.camera_pipeline, 
                                        g_ai_service.encoder_node, 
                                        &g_ai_service.encoder_node_id);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to register encoder node: %d", result);
        return result;
    }
    
    // Register AI drawing callback to camera node

    result = video_camera_node_set_ai_callback(g_ai_service.camera_node,
                                                ai_service_draw_callback,
                                                &g_ai_service);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to register AI callback to camera node: %d", result);
        // Not a fatal error, continue without callback
    } else {
        LOG_SVC_INFO("AI drawing callback registered to camera node");
    }

    /* Boot-time pipe1 sync: the camera device may already run with its
     * default geometry while the configured stream resolution differs. The
     * camera node applies its config lazily on start - and SET_PIPE1_PARAM
     * only works on a stopped pipe. Stop the camera, push the geometry, and
     * let ai_pipeline_start's self-heal restart the device. */
    device_t *cam_dev = device_find_pattern(CAMERA_DEVICE_NAME, DEV_TYPE_VIDEO);
    if (camera_config.pipe_id == 1) {
        pipe_params_t cur;
        memset(&cur, 0, sizeof(cur));
        if (cam_dev &&
            device_ioctl(cam_dev, CAM_CMD_GET_PIPE1_PARAM,
                         (uint8_t *)&cur, sizeof(cur)) == AICAM_OK &&
            (cur.width != camera_config.width || cur.height != camera_config.height)) {
            camera_state_t st;
            memset(&st, 0, sizeof(st));
            (void)device_ioctl(cam_dev, CAM_CMD_GET_STATE, (uint8_t *)&st, sizeof(st));
            if (st.pipe1_state != PIPE_STOP) {
                (void)device_service_camera_stop();
            }
            pipe_params_t pp;
            memset(&pp, 0, sizeof(pp));
            pp.width = camera_config.width;
            pp.height = camera_config.height;
            pp.format = camera_config.format;
            pp.bpp = camera_config.bpp;
            pp.fps = camera_config.fps;
            pp.buffer_nb = 3;
            int ret = device_ioctl(cam_dev, CAM_CMD_SET_PIPE1_PARAM,
                                   (uint8_t *)&pp, sizeof(pp));
            LOG_SVC_INFO("Boot pipe1 sync to %ux%u: %d", (unsigned)pp.width, (unsigned)pp.height, ret);
        }
    } else if (cam_dev) {
        /* Boot into PIPE2 mode: PIPE1 = 4MP capture pipe at FULL frame
         * rate, same as the runtime apply path. */
        pipe_params_t cur;
        memset(&cur, 0, sizeof(cur));
        if (device_ioctl(cam_dev, CAM_CMD_GET_PIPE1_PARAM,
                         (uint8_t *)&cur, sizeof(cur)) == AICAM_OK &&
            cur.width == PIPE2_CAPTURE_PIPE1_W && cur.height == PIPE2_CAPTURE_PIPE1_H) {
            /* already the capture-pipe geometry (apply ran earlier) */
        } else {
            camera_state_t st;
            memset(&st, 0, sizeof(st));
            (void)device_ioctl(cam_dev, CAM_CMD_GET_STATE, (uint8_t *)&st, sizeof(st));
            if (st.pipe1_state != PIPE_STOP) {
                (void)device_service_camera_stop();
            }
            pipe_params_t p1;
            memset(&p1, 0, sizeof(p1));
            p1.width = PIPE2_CAPTURE_PIPE1_W;
            p1.height = PIPE2_CAPTURE_PIPE1_H;
            p1.format = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
            p1.bpp = 2;
            p1.fps = 30;
            p1.buffer_nb = 2;
            int ret = device_ioctl(cam_dev, CAM_CMD_SET_PIPE1_PARAM,
                                   (uint8_t *)&p1, sizeof(p1));
            LOG_SVC_INFO("Boot pipe1 capture pipe %ux%u full-rate: %d",
                         (unsigned)p1.width, (unsigned)p1.height, ret);
        }
    }


    LOG_SVC_INFO("Camera pipeline nodes created successfully");

    return AICAM_OK;
}

static aicam_result_t ai_create_ai_pipeline_nodes(const ai_service_config_t *config)
{
    // Create AI node configuration
    video_ai_config_t ai_config;
    video_ai_get_default_config(&ai_config);
    ai_config.width = config->width;
    ai_config.height = config->height;
    ai_config.fps = config->fps;
    ai_config.input_format = config->format;
    ai_config.bpp = config->bpp;
    ai_config.confidence_threshold = config->confidence_threshold;
    ai_config.nms_threshold = config->nms_threshold;
    ai_config.max_detections = config->max_detections;
    ai_config.processing_interval = config->processing_interval;
    ai_config.inference_interval_ms = config->inference_interval_ms;
    ai_config.enabled = config->ai_enabled;
    ai_config.overlay_results = config->overlay_results;
    ai_config.enable_drawing = config->enable_drawing;
    
    // Create AI node
    g_ai_service.ai_node = video_ai_node_create("AIPipelineAI", &ai_config);
    
    if (!g_ai_service.ai_node) {
        LOG_SVC_ERROR("Failed to create AI pipeline nodes");
        return AICAM_ERROR_NO_MEMORY;
    }
    
    // Register AI node with AI pipeline
    aicam_result_t result = video_pipeline_register_node(g_ai_service.ai_pipeline, 
                                                        g_ai_service.ai_node, 
                                                        &g_ai_service.ai_node_id);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to register AI node: %d", result);
        return result;
    }

    //load model
    // result = ai_load_model(AI_1_BASE);
    // if (result != AICAM_OK) {
    //     LOG_SVC_ERROR("Failed to load AI model: %d", result);
    //     return result;
    // }
    
    LOG_SVC_INFO("AI pipeline nodes created successfully");
    
    return AICAM_OK;
}

static aicam_result_t ai_connect_camera_pipeline_nodes(void)
{
    // Connect camera to encoder in camera pipeline
    aicam_result_t result = video_pipeline_connect_nodes(g_ai_service.camera_pipeline, 
                                                        g_ai_service.camera_node_id, 0,    // camera node, output 0
                                                        g_ai_service.encoder_node_id, 0);  // encoder node, input 0
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to connect camera to encoder: %d", result);
        return result;
    }
    
    LOG_SVC_INFO("Camera pipeline nodes connected successfully");
    LOG_SVC_INFO("Camera Pipeline: Camera -> Encoder");
    
    return AICAM_OK;
}

static aicam_result_t ai_connect_ai_pipeline_nodes(void)
{
    // AI pipeline has only one node (AI node), no connections needed
    LOG_SVC_INFO("AI pipeline nodes connected successfully");
    LOG_SVC_INFO("AI Pipeline: AI (standalone)");
    
    return AICAM_OK;
}


/* ==================== AI Inference Control Functions ==================== */

aicam_result_t ai_set_inference_enabled(aicam_bool_t enabled)
{
    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        LOG_SVC_ERROR("AI pipeline not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Update configuration
    g_ai_service.config.ai_enabled = enabled;
    // if(enabled) {
    //     ai_get_ai_config(&g_ai_service.config);
    // } else {
    //     ai_get_normal_config(&g_ai_service.config);
    // }

    //stop pipeline
    //ai_pipeline_stop();
    
    // Update AI node configuration
    video_ai_config_t ai_config;
    aicam_result_t result = video_ai_node_get_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI node config: %d", result);
        return result;
    }
    ai_config.enabled = enabled;
    result = video_ai_node_set_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set AI node config: %d", result);
        return result;
    }

    //Update camera node config
    video_camera_config_t camera_config;
    result = video_camera_node_get_config(g_ai_service.camera_node, &camera_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get camera node config: %d", result);
        return result;
    }
    camera_config.ai_enabled = enabled;
    LOG_SVC_INFO("Camera node config: %dx%d@%dfps, format=%d, bpp=%d, ai_enabled=%d", 
                  camera_config.width, camera_config.height, camera_config.fps, 
                  camera_config.format, camera_config.bpp, camera_config.ai_enabled);
    result = video_camera_node_set_config(g_ai_service.camera_node, &camera_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set camera node config: %d", result);
        return result;
    }

    //start pipeline
   //ai_pipeline_start();


    LOG_SVC_INFO("AI inference %s", enabled ? "enabled" : "disabled");
    return AICAM_OK;
}

aicam_bool_t ai_get_inference_enabled(void)
{
    return g_ai_service.config.ai_enabled;
}

aicam_result_t ai_set_overlay_results(aicam_bool_t overlay_results)
{
    // Update and persist the configuration first, so the setting also
    // takes effect (via config) when the pipeline is not running
    g_ai_service.config.overlay_results = overlay_results;
    json_config_set_overlay_results(overlay_results);

    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node || !g_ai_service.camera_node) {
        LOG_SVC_INFO("AI overlay results %s (pipeline not active, saved to config)",
                     overlay_results ? "enabled" : "disabled");
        return AICAM_OK;
    }

    // Update AI node configuration
    video_ai_config_t ai_config;
    aicam_result_t result = video_ai_node_get_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI node config: %d", result);
        return result;
    }
    ai_config.overlay_results = overlay_results;
    result = video_ai_node_set_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set AI node config: %d", result);
        return result;
    }

    // Update camera node config
    video_camera_config_t camera_config;
    result = video_camera_node_get_config(g_ai_service.camera_node, &camera_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get camera node config: %d", result);
        return result;
    }
    camera_config.overlay_results = overlay_results;
    result = video_camera_node_set_config(g_ai_service.camera_node, &camera_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set camera node config: %d", result);
        return result;
    }

    LOG_SVC_INFO("AI overlay results %s", overlay_results ? "enabled" : "disabled");
    return AICAM_OK;
}

aicam_bool_t ai_get_overlay_results(void)
{
    return g_ai_service.config.overlay_results;
}

aicam_result_t ai_set_inference_interval_ms(uint32_t interval_ms)
{
    // Any uint32 is a valid interval (0 = every frame); range is validated at
    // the API boundary where the request value is still a JSON number.

    // Update and persist the configuration first, so the setting also
    // takes effect (via config) when the pipeline is not running
    g_ai_service.config.inference_interval_ms = interval_ms;
    json_config_set_inference_interval_ms(interval_ms);

    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        LOG_SVC_INFO("AI inference interval set to %u ms (pipeline not active, saved to config)",
                     (unsigned)interval_ms);
        return AICAM_OK;
    }

    // Update AI node configuration
    video_ai_config_t ai_config;
    aicam_result_t result = video_ai_node_get_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI node config: %d", result);
        return result;
    }
    ai_config.inference_interval_ms = interval_ms;
    result = video_ai_node_set_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set AI node config: %d", result);
        return result;
    }

    LOG_SVC_INFO("AI inference interval set to %u ms", (unsigned)interval_ms);
    return AICAM_OK;
}

uint32_t ai_get_inference_interval_ms(void)
{
    return g_ai_service.config.inference_interval_ms;
}

aicam_result_t ai_set_nms_threshold(uint32_t threshold)
{
    if (threshold > 100) {
        LOG_SVC_ERROR("Invalid confidence threshold: %d", threshold);
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        LOG_SVC_ERROR("AI pipeline not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Update configuration
    g_ai_service.config.nms_threshold = threshold;
    
    // Update AI node configuration
    video_ai_config_t ai_config;
    aicam_result_t result = video_ai_node_get_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI node config: %d", result);
        return result;
    }
    
    ai_config.nms_threshold = threshold;
    result = video_ai_node_set_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set AI node config: %d", result);
        return result;
    }
    
    // Update NN module if available
    nn_state_t nn_state = nn_get_state();
    if (nn_state == NN_STATE_READY || nn_state == NN_STATE_RUNNING) {
        float nms_threshold = (float)threshold / 100.0f;
        nn_set_nms_threshold(nms_threshold);
    }

    // update to json config
    json_config_set_nms_threshold(threshold);
    
    LOG_SVC_INFO("AI NMS threshold set to %d", threshold);
    
    return AICAM_OK;
}

uint32_t ai_get_nms_threshold(void)
{
    float nms_threshold = (float)g_ai_service.config.nms_threshold / 100.0f;
    nn_get_nms_threshold(&nms_threshold);
    return (uint32_t)(nms_threshold * 100);
}

aicam_result_t ai_set_confidence_threshold(uint32_t threshold)
{
    if (threshold > 100) {
        LOG_SVC_ERROR("Invalid confidence threshold: %d", threshold);
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        LOG_SVC_ERROR("AI pipeline not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Update configuration
    g_ai_service.config.confidence_threshold = threshold;
    
    // Update AI node configuration
    video_ai_config_t ai_config;
    aicam_result_t result = video_ai_node_get_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI node config: %d", result);
        return result;
    }
    
    ai_config.confidence_threshold = threshold;
    result = video_ai_node_set_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set AI node config: %d", result);
        return result;
    }
    
    // Update NN module if available
    nn_state_t nn_state = nn_get_state();
    if (nn_state == NN_STATE_READY || nn_state == NN_STATE_RUNNING) {
        float confidence_threshold = (float)threshold / 100.0f;
        nn_set_confidence_threshold(confidence_threshold);
    }

    // update to json config
    json_config_set_confidence_threshold(threshold);
    
    LOG_SVC_INFO("AI confidence threshold set to %d", threshold);
    
    return AICAM_OK;
}

uint32_t ai_get_confidence_threshold(void)
{
    float confidence_threshold = (float)g_ai_service.config.confidence_threshold / 100.0f;
    nn_get_confidence_threshold(&confidence_threshold);
    return (uint32_t)(confidence_threshold * 100);
}

aicam_result_t ai_set_max_detections(uint32_t max_detections)
{
    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        LOG_SVC_ERROR("AI pipeline not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Update configuration
    g_ai_service.config.max_detections = max_detections;
    
    // Update AI node configuration
    video_ai_config_t ai_config;
    aicam_result_t result = video_ai_node_get_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI node config: %d", result);
        return result;
    }
    
    ai_config.max_detections = max_detections;
    result = video_ai_node_set_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set AI node config: %d", result);
        return result;
    }
    
    LOG_SVC_INFO("AI max detections set to %d", max_detections);
    
    return AICAM_OK;
}

uint32_t ai_get_max_detections(void)
{
    return g_ai_service.config.max_detections;
}

aicam_result_t ai_set_processing_interval(uint32_t interval)
{
    if (interval == 0) {
        LOG_SVC_ERROR("Invalid processing interval: %d", interval);
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        LOG_SVC_ERROR("AI pipeline not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Update configuration
    g_ai_service.config.processing_interval = interval;
    
    // Update AI node configuration
    video_ai_config_t ai_config;
    aicam_result_t result = video_ai_node_get_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI node config: %d", result);
        return result;
    }
    
    ai_config.processing_interval = interval;
    result = video_ai_node_set_config(g_ai_service.ai_node, &ai_config);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set AI node config: %d", result);
        return result;
    }
    
    LOG_SVC_INFO("AI processing interval set to %d", interval);
    
    return AICAM_OK;
}

uint32_t ai_get_processing_interval(void)
{
    return g_ai_service.config.processing_interval;
}

/* ==================== AI Model Management Functions ==================== */

aicam_result_t ai_load_model(uintptr_t model_ptr)
{   
    aicam_result_t result = video_ai_node_load_model(g_ai_service.ai_node, model_ptr);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to load AI model: %d", result);
        return result;
    }
    
    LOG_SVC_INFO("AI model loaded successfully");
    
    return AICAM_OK;
}

aicam_result_t ai_unload_model(void)
{
    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        return AICAM_OK;
    }

    // Drop any telemetry beat latched against the outgoing model before
    // freeing its postprocess class-label/keypoint metadata.
    ai_telemetry_invalidate_snapshot();

    aicam_result_t result = video_ai_node_unload_model(g_ai_service.ai_node);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to unload AI model: %d", result);
        return result;
    }
    
    LOG_SVC_INFO("AI model unloaded successfully");
    
    return AICAM_OK;
}

aicam_result_t ai_get_model_info(nn_model_info_t *model_info)
{
    if (!model_info) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.ai_pipeline_initialized || !g_ai_service.ai_node) {
        LOG_SVC_ERROR("AI pipeline not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    aicam_result_t result = video_ai_node_get_model_info(g_ai_service.ai_node, model_info);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI model info: %d", result);
        return result;
    }
    
    return AICAM_OK;
}


static aicam_result_t ai_reload_model_inner(void)
{
    //stop ai pipeline
    ai_pipeline_stop();

    //stop camera device
    aicam_result_t result = device_service_camera_stop();
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to stop camera device: %d", result);
        return result;
    }

    // Drop any telemetry beat latched against the outgoing model: the AI node
    // thread is now drained (no new beat), and the reload below frees the pp
    // class-label/keypoint metadata that a latched snapshot still points into.
    ai_telemetry_invalidate_snapshot();

    //reload model
    result = video_ai_node_reload_model(g_ai_service.ai_node);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to reload AI model: %d", result);
        if (device_service_camera_start() == AICAM_OK) {
            ai_reload_model_restart_pipeline();
        }
        return result;
    }

    /* Model load already synced NVS ai_pipe_width/height to the new input
     * size. Re-apply stream params so PIPE2 / camera / encoder nodes pick up
     * that geometry. Without this, a resolution change across models left
     * the preview overlay stuck on the previous size until the user
     * re-saved 子码流 (AI input) stream params. apply_stream_params also
     * restarts the pipeline when Hub subscribers are present (same rule as
     * ai_reload_model_restart_pipeline). */
    result = ai_service_apply_stream_params(NULL);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to apply stream params after model reload: %d", result);
        if (device_service_camera_start() == AICAM_OK) {
            ai_reload_model_restart_pipeline();
        }
        return result;
    }

    /* apply_stream_params leaves the camera stopped when there are no
     * subscribers (feature-debug upload flow). Keep the prior always-start
     * camera behavior so non-preview consumers still see a live sensor;
     * leave the pipeline stopped so /preview/start can latch the first IDR. */
    if (!video_hub_is_initialized() || !video_hub_has_subscribers()) {
        result = device_service_camera_start();
        if (result != AICAM_OK) {
            LOG_SVC_ERROR("Failed to start camera device: %d", result);
            return result;
        }
    }

    return AICAM_OK;
}

aicam_result_t ai_reload_model(void)
{
    ai_pipeline_reconfig_enter();
    aicam_result_t result = ai_reload_model_inner();
    ai_pipeline_reconfig_exit();
    return result;
}

/* Restart the AI pipelines after a model reload, but only when the Video Hub
 * currently has subscribers. See ai_reload_model() for the rationale. */
static aicam_result_t ai_reload_model_restart_pipeline(void)
{
    if (!video_hub_is_initialized() || !video_hub_has_subscribers()) {
        return AICAM_OK;
    }

    aicam_result_t result = ai_pipeline_start();
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to restart AI pipelines after model reload: %d", result);
    }
    return result;
}

aicam_result_t ai_service_apply_stream_params(const video_stream_param_t *override)
{
    if (!g_ai_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    /* Serialize applies: the API dispatcher can run two stream-config POSTs
     * concurrently (e.g. a double-clicked Save). Without the lock the two
     * applies interleave - the older one finishes LAST and reverts the
     * stream to the previous resolution, which reads on the UI as "cannot
     * switch away from PIPE2". Lock-held re-read of the config below makes
     * the LAST request win. */
    static osMutexId_t s_apply_mtx = NULL;
    if (s_apply_mtx == NULL) {
        osMutexId_t created = osMutexNew(NULL);
        if (created == NULL) return AICAM_ERROR;
        /* First-caller-wins create; if two threads raced, delete the loser. */
        __disable_irq();
        if (s_apply_mtx == NULL) {
            s_apply_mtx = created;
            created = NULL;
        }
        __enable_irq();
        if (created) osMutexDelete(created);
    }
    osMutexAcquire(s_apply_mtx, osWaitForever);
    ai_pipeline_reconfig_enter();
    aicam_result_t result = apply_stream_params_locked(override);
    ai_pipeline_reconfig_exit();
    osMutexRelease(s_apply_mtx);
    return result;
}

static aicam_result_t apply_stream_params_locked(const video_stream_param_t *override)
{
    if (!g_ai_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    video_stream_param_t vs;
    if (override) {
        /* Caller just saved these values - apply them verbatim. Re-reading
         * NVS here raced a still-persisting field and produced a mixed
         * config (new bitrate + old resolution), leaving the stream one
         * switch behind the UI. */
        vs = *override;
    } else if (json_config_get_video_stream_param(&vs) != AICAM_OK) {
        return AICAM_ERROR;
    }

    /* Resolve the stream geometry for the configured preset. PIPE2 follows the
     * AI pipe (model input size, packed RGB888 -> converted to ARGB8888 by the
     * camera node before encoding); 720P/1080P come from pipe1 as RGB565. */
    uint32_t w, h, fmt, bpp, pipe_id;
    switch ((stream_resolution_t)vs.resolution) {
    case STREAM_RES_PIPE2: {
        resolve_ai_pipe_geometry(&w, &h);
        /* FINAL PIPE2 configuration (validated 2026-11-19): RGB565. Of all
         * pipe2 packer formats it is the only one whose write path survives
         * every tested concurrent load - full-rate 4MP PIPE1 writes (245
         * MB/s) plus full-frame pool readers (VENC, the NN bridge's DMA2D
         * conversion) - with zero corruption. RGB888 (3-byte packing)
         * corrupts under any reader with PIPE1 rows >=2560B; ARGB8888
         * corrupts at full-rate PIPE1 (full experiment matrix in the RGB565
         * investigation, Nov 2026). VENC consumes RGB565 zero-copy
         * (H264ENC_RGB565); the NN bridge converts RGB565->RGB888 for the
         * model at inference cadence (video_ai_node.c + nn.c). */
        fmt = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
        bpp = 2;
        pipe_id = 2;
        break;
    }
    case STREAM_RES_1080P:
        w = 1920; h = 1080;
        fmt = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
        bpp = 2; pipe_id = 1;
        break;
    case STREAM_RES_720P:
    default:
        w = 1280; h = 720;
        fmt = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
        bpp = 2; pipe_id = 1;
        break;
    }

    aicam_bool_t was_running = (g_ai_service.camera_pipeline_running ||
                                g_ai_service.ai_pipeline_running);

    if (was_running) {
        ai_pipeline_stop();
    }
    /* Pipes must be STOP for CAM_CMD_SET_PIPE1_PARAM (BUSY otherwise); the
     * camera node's stop above already hits device_stop, this makes it
     * explicit for the not-running case. */
    (void)device_service_camera_stop();

    device_t *cam_dev = device_find_pattern(CAMERA_DEVICE_NAME, DEV_TYPE_VIDEO);
    LOG_SVC_INFO("[APPLY] res=%u pipe%u %ux%u was_run=%d", (unsigned)vs.resolution,
                  (unsigned)pipe_id, (unsigned)w, (unsigned)h, (int)was_running);
    if (pipe_id == 2 && cam_dev) {
        /* PIPE2-streaming: PIPE1 = 4MP capture pipe at FULL frame rate.
         * Kept full-rate for 30Hz ISP/AE statistics; validated clean with
         * the RGB565 pipe2 (see apply_stream_params). */
        pipe_params_t p1;
        memset(&p1, 0, sizeof(p1));
        p1.width = PIPE2_CAPTURE_PIPE1_W;
        p1.height = PIPE2_CAPTURE_PIPE1_H;
        p1.format = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
        p1.bpp = 2;
        p1.fps = 30;
        p1.buffer_nb = 2;
        int ret = device_ioctl(cam_dev, CAM_CMD_SET_PIPE1_PARAM,
                               (uint8_t *)&p1, sizeof(p1));
        if (ret != AICAM_OK) {
            LOG_SVC_ERROR("SET_PIPE1_PARAM %ux%u full-rate failed: %d",
                          (unsigned)p1.width, (unsigned)p1.height, ret);
        }

        pipe_params_t p2;
        memset(&p2, 0, sizeof(p2));
        p2.width = w;
        p2.height = h;
        p2.format = fmt;
        p2.bpp = bpp;
        p2.fps = 30;
        p2.buffer_nb = 4;
        ret = device_ioctl(cam_dev, CAM_CMD_SET_PIPE2_PARAM,
                           (uint8_t *)&p2, sizeof(p2));
        if (ret != AICAM_OK) {
            LOG_SVC_ERROR("SET_PIPE2_PARAM %ux%u x4buf failed: %d", (unsigned)w, (unsigned)h, ret);
        }
    }

    /* Reconfigure the pipe1 geometry while stopped for pipe1 modes. */
    if (pipe_id == 1) {
        if (cam_dev) {
            pipe_params_t pp;
            memset(&pp, 0, sizeof(pp));
            pp.width = w;
            pp.height = h;
            pp.format = fmt;
            pp.bpp = bpp;
            pp.fps = 30;
            pp.buffer_nb = 3;
            int ret = device_ioctl(cam_dev, CAM_CMD_SET_PIPE1_PARAM,
                                   (uint8_t *)&pp, sizeof(pp));
            if (ret != AICAM_OK) {
                LOG_SVC_ERROR("SET_PIPE1_PARAM %ux%u failed: %d", (unsigned)w, (unsigned)h, ret);
            }
            /* PIPE1-streaming: pipe2 reverts to the model-input pipe
             * (packed RGB888). Coming FROM a pipe2 stream the driver still
             * carries the stream's RGB565 format - nobody else resets it,
             * and the AI node's direct feed would hand raw RGB565 bytes to
             * nn_inference_frame (silent CPU-bridge fallback, ~3x slower
             * per inference). Mirrors the AI node's own init
             * SET_PIPE2_PARAM (model geometry, 4-buffer pool). */
            pipe_params_t p2m;
            memset(&p2m, 0, sizeof(p2m));
            uint32_t mw = 0, mh = 0;
            resolve_ai_pipe_geometry(&mw, &mh);
            p2m.width = mw;
            p2m.height = mh;
            p2m.format = DCMIPP_PIXEL_PACKER_FORMAT_RGB888_YUV444_1;
            p2m.bpp = 3;
            p2m.fps = 30;
            /* Single consumer (AI node): 3 frames suffice. 4 is only
             * mandatory for the pipe2-STREAM pool (two consumers). */
            p2m.buffer_nb = 3;
            int r2 = device_ioctl(cam_dev, CAM_CMD_SET_PIPE2_PARAM,
                                  (uint8_t *)&p2m, sizeof(p2m));
            if (r2 != AICAM_OK) {
                LOG_SVC_ERROR("SET_PIPE2_PARAM model %ux%u failed: %d",
                              (unsigned)p2m.width, (unsigned)p2m.height, r2);
            }

            /* Explicitly restore full frame rate: the PIPE2 branch decimates
             * pipe1 to 1/8, and when the geometry is UNCHANGED between the
             * PIPE2 diagnostic setup (1280x720) and a 720p stream the
             * reconfiguration path can leave the decimation bit as-is,
             * capping the stream at ~3.75fps. Never rely on the config path
             * clearing it for us. */
            DCMIPP_HandleTypeDef *hdcmipp = CMW_CAMERA_GetDCMIPPHandle();
            if (hdcmipp &&
                HAL_DCMIPP_PIPE_SetFrameRate(hdcmipp, DCMIPP_PIPE1,
                                             DCMIPP_FRAME_RATE_ALL) != HAL_OK) {
                LOG_SVC_ERROR("PIPE1 frame-rate restore failed");
            }
        }
    }

    /* Camera node: new geometry + source pipe. */
    if (g_ai_service.camera_node) {
        video_camera_config_t ccfg;
        video_camera_node_get_config(g_ai_service.camera_node, &ccfg);
        ccfg.width = w;
        ccfg.height = h;
        ccfg.format = fmt;
        ccfg.bpp = bpp;
        ccfg.fps = 30;
        ccfg.pipe_id = pipe_id;
        aicam_result_t cr = video_camera_node_set_config(g_ai_service.camera_node, &ccfg);
        LOG_SVC_INFO("[APPLY] cam node set: %d (now pipe%u %ux%u)", (int)cr,
                      (unsigned)ccfg.pipe_id, (unsigned)ccfg.width, (unsigned)ccfg.height);
    }

    /* Encoder node: match the camera node's OUTPUT format. In PIPE2 mode the
     * camera node emits converted ARGB8888 whose bytes are B-G-R ordered
     * (DCMIPP pipe2 enable_swap) - the VENC must read them as BGR888. */
    if (g_ai_service.encoder_node) {
        video_encoder_config_t ecfg;
        video_encoder_node_get_config(g_ai_service.encoder_node, &ecfg);
        ecfg.width = w;
        ecfg.height = h;
        ecfg.fps = 30;
        /* Encoder input follows the frame format: pipe2 runs ARGB8888 and
         * the VENC consumes those frames ZERO-COPY in its 32-bit container
         * (H264ENC_RGB888) - the final product path, validated clean under
         * every PIPE1 load (no full-frame reader exists on this path, which
         * is what corrupts in-flight DCMIPP writes). */
        {
            int enc_fmt = fmt_dcmipp_to_enc(fmt);
            ecfg.input_type = (enc_fmt >= 0)
                ? (uint32_t)enc_fmt : (uint32_t)H264ENC_BGR888;
        }
        ecfg.bitrate = vs.bitrate_kbps;
        ecfg.gop_len = (uint32_t)vs.gop_sec * 30;
        aicam_result_t er = video_encoder_node_set_config(g_ai_service.encoder_node, &ecfg);
        LOG_SVC_INFO("[APPLY] enc node set: %d (%ux%u in=%u br=%u)", (int)er,
                      (unsigned)ecfg.width, (unsigned)ecfg.height,
                      (unsigned)ecfg.input_type, (unsigned)ecfg.bitrate);
    }

    /* AI node: re-derive its pipe2 input format from the (possibly new)
     * stream mode. The NN-bridge decision in video_ai_process_frame depends
     * on config.bpp matching the ACTUAL pipe2 pixel format - without this
     * re-sync, a runtime switch 720p -> pipe2 left the node at bpp=3 while
     * the driver delivered RGB565: the direct-feed branch then handed the
     * raw RGB565 buffer to nn_inference_frame, which silently fell back to
     * its CPU software bridge (~30ms/inference instead of the ~5ms DMA2D
     * hardware bridge). Zero width in the non-pipe2 modes means "derive
     * from model_info" (an init-time job) - keep the node geometry then. */
    if (g_ai_service.ai_node) {
        ai_service_config_t acfg;
        ai_get_ai_config(&acfg);
        video_ai_config_t ai_ncfg;
        if (video_ai_node_get_config(g_ai_service.ai_node, &ai_ncfg) == AICAM_OK) {
            /* Use the geometry just resolved above (model_info-backed for
             * PIPE2) — do not re-read NVS via acfg.width, which can still be
             * stale across a hot model swap. */
            if (pipe_id == 2) {
                ai_ncfg.width = w;
                ai_ncfg.height = h;
            } else if (acfg.width != 0) {
                ai_ncfg.width = acfg.width;
                ai_ncfg.height = acfg.height;
            } else {
                nn_model_info_t mi;
                if (nn_get_model_info(&mi) == 0 && mi.input_width != 0) {
                    ai_ncfg.width = mi.input_width;
                    ai_ncfg.height = mi.input_height;
                }
            }
            ai_ncfg.input_format = acfg.format;
            ai_ncfg.bpp = acfg.bpp;
            aicam_result_t ar = video_ai_node_set_config(g_ai_service.ai_node, &ai_ncfg);
            LOG_SVC_INFO("[APPLY] ai node set: %d (%ux%u fmt=%u bpp=%u)",
                          (int)ar, (unsigned)ai_ncfg.width,
                          (unsigned)ai_ncfg.height,
                          (unsigned)ai_ncfg.input_format,
                          (unsigned)ai_ncfg.bpp);
        }
    }

    /* Keep the service config coherent (draw callback / stats consumers). */
    g_ai_service.config.width = w;
    g_ai_service.config.height = h;
    g_ai_service.config.format = fmt;
    g_ai_service.config.bpp = bpp;

    LOG_SVC_INFO("Stream params applied: res=%u (%ux%u pipe%u), bitrate=%ukbps, gop=%us, was_running=%d",
                 (unsigned)vs.resolution, (unsigned)w, (unsigned)h, (unsigned)pipe_id,
                 (unsigned)vs.bitrate_kbps, (unsigned)vs.gop_sec, (int)was_running);
    if (was_running || (video_hub_is_initialized() && video_hub_has_subscribers())) {
        /* ai_pipeline_start's self-heal restarts the (now stopped) camera
         * device, picking up the pipe1 params set above. */
        aicam_result_t result = ai_pipeline_start();
        if (result != AICAM_OK) {
            LOG_SVC_ERROR("Failed to restart pipelines after stream param change: %d", result);
            return result;
        }
    }

    return AICAM_OK;
}

/* ==================== AI Statistics Functions ==================== */

aicam_result_t ai_get_stats(ai_service_stats_t *stats)
{
    if (!stats) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.initialized) {
        LOG_SVC_ERROR("AI service not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Get camera statistics
    if (g_ai_service.camera_node) {
        video_node_stats_t camera_stats;
        video_node_get_stats(g_ai_service.camera_node, &camera_stats);
        g_ai_service.stats.total_frames_captured = camera_stats.frames_processed;
    }
    
    // Get AI statistics
    if (g_ai_service.ai_node) {
        video_ai_stats_t ai_stats;
        video_ai_node_get_stats(g_ai_service.ai_node, &ai_stats);
        g_ai_service.stats.total_frames_processed = ai_stats.frames_processed;
        g_ai_service.stats.total_detections_found = ai_stats.detections_found;
        g_ai_service.stats.ai_processing_errors = ai_stats.processing_errors;
        g_ai_service.stats.avg_ai_processing_time_us = ai_stats.avg_processing_time_us;
        g_ai_service.stats.current_detection_count = ai_stats.current_detection_count;
    }
    
    // Get encoder statistics
    if (g_ai_service.encoder_node) {
        video_node_stats_t encoder_stats;
        video_node_get_stats(g_ai_service.encoder_node, &encoder_stats);
        g_ai_service.stats.total_frames_encoded = encoder_stats.frames_processed;
    }
    
    // Calculate derived statistics
    if (g_ai_service.stats.end_time_ms > g_ai_service.stats.start_time_ms) {
        uint64_t duration_ms = g_ai_service.stats.end_time_ms - g_ai_service.stats.start_time_ms;
        if (duration_ms > 0) {
            g_ai_service.stats.avg_fps = (uint32_t)((g_ai_service.stats.total_frames_encoded * 1000) / duration_ms);
        }
    }
    
    memcpy(stats, &g_ai_service.stats, sizeof(ai_service_stats_t));
    return AICAM_OK;
}

aicam_result_t ai_reset_stats(void)
{
    if (!g_ai_service.initialized) {
        LOG_SVC_ERROR("AI service not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Reset service statistics
    memset(&g_ai_service.stats, 0, sizeof(ai_service_stats_t));
    
    // Reset node statistics
    if (g_ai_service.ai_node) {
        video_ai_node_reset_stats(g_ai_service.ai_node);
    }
    
    LOG_SVC_INFO("AI service statistics reset");
    
    return AICAM_OK;
}

void ai_print_stats(void)
{
    ai_service_stats_t stats;
    aicam_result_t result = ai_get_stats(&stats);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get AI service statistics");
        return;
    }
    
    LOG_SVC_INFO("=== AI Service Statistics ===");
    LOG_SVC_INFO("Total frames captured: %llu", stats.total_frames_captured);
    LOG_SVC_INFO("Total frames processed: %llu", stats.total_frames_processed);
    LOG_SVC_INFO("Total frames encoded: %llu", stats.total_frames_encoded);
    LOG_SVC_INFO("Total detections found: %llu", stats.total_detections_found);
    LOG_SVC_INFO("Pipeline errors: %llu", stats.pipeline_errors);
    LOG_SVC_INFO("AI processing errors: %llu", stats.ai_processing_errors);
    LOG_SVC_INFO("Average FPS: %d", stats.avg_fps);
    LOG_SVC_INFO("Average AI processing time: %d us", stats.avg_ai_processing_time_us);
    LOG_SVC_INFO("Current detection count: %d", stats.current_detection_count);
    
    if (stats.end_time_ms > stats.start_time_ms) {
        uint64_t duration_ms = stats.end_time_ms - stats.start_time_ms;
        LOG_SVC_INFO("Service duration: %llu ms (%.2f seconds)", duration_ms, duration_ms / 1000.0f);
    }
    
    LOG_SVC_INFO("=============================");
}

/* ==================== AI Configuration Functions ==================== */

/* ==================== Continuous AI Telemetry ==================== */

/**
 * @brief Snapshot a fresh inference result for the telemetry publisher
 * @details Runs on the AI node's processing thread. Deep-copies the
 *          pointer-backed payloads before the pp output buffers can be
 *          rewritten by the next inference, then signals the publisher task.
 */
static void ai_telemetry_result_callback(const nn_result_t *result, uint32_t frame_id,
                                         uint32_t inference_time_ms, void *user_data)
{
    (void)user_data;

    if (!g_ai_telemetry.initialized || !mqtt_service_get_telemetry_enabled()) {
        return;
    }

    // One beat per inference; the AI node's pacing sets the rate
    uint32_t index = g_ai_telemetry.beats_offered++;

    // Drop this beat rather than stall the inference thread behind a publish
    if (osMutexAcquire(g_ai_telemetry.snapshot_mutex, 10) != osOK) {
        return;
    }

    ai_telemetry_snapshot_t *snap = &g_ai_telemetry.snapshot;
    memcpy(&snap->result, result, sizeof(nn_result_t));

    // Rebase the pointer-backed payloads into telemetry-owned buffers
    switch (result->type) {
        case PP_TYPE_OD:
            if (result->od.detects && result->od.nb_detect > 0) {
                uint8_t count = result->od.nb_detect;
                if (count > AI_TELEMETRY_MAX_DETECTS) count = AI_TELEMETRY_MAX_DETECTS;
                memcpy(g_ai_telemetry.od_detects, result->od.detects, count * sizeof(od_detect_t));
                snap->result.od.detects = g_ai_telemetry.od_detects;
                snap->result.od.nb_detect = count;
            }
            break;

        case PP_TYPE_MPE:
            if (result->mpe.detects && result->mpe.nb_detect > 0) {
                uint8_t count = result->mpe.nb_detect;
                if (count > AI_TELEMETRY_MAX_DETECTS) count = AI_TELEMETRY_MAX_DETECTS;
                // Keypoints are inline in mpe_detect_t; name/connection pointers
                // reference model metadata that is stable while the model is loaded
                memcpy(g_ai_telemetry.mpe_detects, result->mpe.detects, count * sizeof(mpe_detect_t));
                snap->result.mpe.detects = g_ai_telemetry.mpe_detects;
                snap->result.mpe.nb_detect = count;
            }
            break;

        case PP_TYPE_SPE:
            if (result->spe.keypoints && result->spe.nb_keypoints > 0) {
                uint32_t count = result->spe.nb_keypoints;
                if (count > AI_TELEMETRY_MAX_KEYPOINTS) count = AI_TELEMETRY_MAX_KEYPOINTS;
                memcpy(g_ai_telemetry.spe_keypoints, result->spe.keypoints, count * sizeof(spe_keypoint_t));
                snap->result.spe.keypoints = g_ai_telemetry.spe_keypoints;
                snap->result.spe.nb_keypoints = count;
            }
            break;

        case PP_TYPE_ISEG:
            if (result->iseg.detects && result->iseg.nb_detect > 0) {
                uint8_t count = result->iseg.nb_detect;
                if (count > AI_TELEMETRY_MAX_DETECTS) count = AI_TELEMETRY_MAX_DETECTS;
                memcpy(g_ai_telemetry.iseg_detects, result->iseg.detects, count * sizeof(iseg_detect_t));
                // Masks stay in the shared pp buffer; the JSON serializer only
                // reports mask_size, so drop the pointers rather than race on them
                for (uint8_t i = 0; i < count; i++) {
                    g_ai_telemetry.iseg_detects[i].mask = NULL;
                }
                snap->result.iseg.detects = g_ai_telemetry.iseg_detects;
                snap->result.iseg.nb_detect = count;
            }
            break;

        default:
            // Remaining types carry no payload the JSON serializer dereferences
            break;
    }

    snap->frame_id = frame_id;
    snap->inference_time_ms = inference_time_ms;
    snap->timestamp_ms = rtc_get_timestamp_ms();
    snap->tick = osKernelGetTickCount();
    snap->index = index;
    nn_model_info_t model_info;
    if (ai_service_get_model_info(&model_info) == AICAM_OK) {
        strncpy(snap->model_name, model_info.name, sizeof(snap->model_name) - 1);
        snap->model_name[sizeof(snap->model_name) - 1] = '\0';
    } else {
        snap->model_name[0] = '\0';
    }
    snap->valid = AICAM_TRUE;
    snap->consumed = AICAM_FALSE;

    osMutexRelease(g_ai_telemetry.snapshot_mutex);

    osEventFlagsSet(g_ai_telemetry.event_flags, AI_TELEMETRY_FLAG_RESULT);
}

/**
 * @brief Hub frame sink for the telemetry subscription
 * @details Telemetry holds a hub subscription only to keep the AI pipeline
 *          running (the hub starts/stops it by subscriber refcount); it does
 *          not consume encoded video, so this callback discards the frame.
 */
static aicam_result_t ai_telemetry_hub_frame_cb(const video_hub_frame_t *frame, void *user_data)
{
    (void)frame;
    (void)user_data;
    return AICAM_OK;
}

/**
 * @brief Keep the AI pipeline running while telemetry is enabled
 * @details Continuous inference otherwise only runs while the video hub has
 *          subscribers (preview/RTSP/RTMP), so on a headless unit telemetry
 *          holds its own hub subscription. Going through the hub's refcount
 *          (rather than calling ai_pipeline_start/stop directly) lets the hub
 *          serialize start/stop against real viewers under its own mutex, so a
 *          viewer subscribing as telemetry is disabled cannot be left black.
 */
static void ai_telemetry_reconcile_pipeline(void)
{
    aicam_bool_t desired = mqtt_service_get_telemetry_enabled();

    if (desired && g_ai_service.ai_pipeline_initialized &&
        g_ai_telemetry.hub_sub_id == VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
        video_hub_subscriber_id_t id = video_hub_subscribe(
            VIDEO_HUB_SUBSCRIBER_CUSTOM, ai_telemetry_hub_frame_cb, NULL, NULL);
        if (id != VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
            g_ai_telemetry.hub_sub_id = id;
            LOG_SVC_INFO("Telemetry enabled: holding AI pipeline via hub subscription %ld",
                         (long)id);
        }
    } else if (!desired && g_ai_telemetry.hub_sub_id != VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
        video_hub_unsubscribe(g_ai_telemetry.hub_sub_id);
        LOG_SVC_INFO("Telemetry disabled: released hub subscription %ld",
                     (long)g_ai_telemetry.hub_sub_id);
        g_ai_telemetry.hub_sub_id = VIDEO_HUB_INVALID_SUBSCRIBER_ID;
    }
}

/**
 * @brief Invalidate the latched telemetry snapshot
 * @details Called from the model-reload path after the AI node thread is
 *          drained but before the pp module frees the class-label / keypoint
 *          metadata that the snapshot's copied detect structs still point into.
 *          Without this a beat latched before the reload would be serialized
 *          against freed pointers. Also has the publisher task close an open
 *          batch, which names one model.
 */
static void ai_telemetry_invalidate_snapshot(void)
{
    if (!g_ai_telemetry.snapshot_mutex) {
        return;
    }
    if (osMutexAcquire(g_ai_telemetry.snapshot_mutex, osWaitForever) != osOK) {
        return;
    }
    g_ai_telemetry.snapshot.valid = AICAM_FALSE;
    g_ai_telemetry.model_changed = AICAM_TRUE;
    osMutexRelease(g_ai_telemetry.snapshot_mutex);
    if (g_ai_telemetry.event_flags) {
        osEventFlagsClear(g_ai_telemetry.event_flags, AI_TELEMETRY_FLAG_RESULT);
    }
}

/**
 * @brief Emit the snapshot's CBOR r value: the result map, or null
 * @details Same absent-result semantics as the JSON path's ai_result:null -
 *          and on a result-encode failure, rewind and publish r=null rather
 *          than dropping the beat, so consumers keep receiving a liveness
 *          signal. Caller holds the snapshot mutex.
 */
static void ai_telemetry_cbor_put_result(cbor_enc_t *enc)
{
    size_t result_mark = enc->len;
    int have_result = 0;
    if (g_ai_telemetry.snapshot.result.is_valid && !enc->overflow) {
        int result_len = nn_encode_ai_result_cbor(&g_ai_telemetry.snapshot.result,
                                                  enc->buf + enc->len, enc->cap - enc->len);
        if (result_len < 0) {
            LOG_SVC_ERROR("AI result CBOR encode failed; publishing r=null");
            enc->len = result_mark;
        } else {
            enc->len += (size_t)result_len;
            have_result = 1;
        }
    }
    if (!have_result) {
        cbor_enc_null(enc);
    }
}

/**
 * @brief Build and publish one JSON telemetry message from the current snapshot
 * @details The snapshot mutex is held only across the payload build; the
 *          network publish (which can block on a degraded link) runs unlocked.
 */
static void ai_telemetry_publish_json(void)
{
    if (osMutexAcquire(g_ai_telemetry.snapshot_mutex, osWaitForever) != osOK) {
        return;
    }

    if (!g_ai_telemetry.snapshot.valid || g_ai_telemetry.snapshot.consumed) {
        osMutexRelease(g_ai_telemetry.snapshot_mutex);
        return;
    }
    g_ai_telemetry.snapshot.consumed = AICAM_TRUE;

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        osMutexRelease(g_ai_telemetry.snapshot_mutex);
        LOG_SVC_ERROR("Failed to create telemetry payload");
        return;
    }

    cJSON_AddStringToObject(root, "type", "ai_telemetry");
    cJSON_AddNumberToObject(root, "timestamp_ms", (double)g_ai_telemetry.snapshot.timestamp_ms);
    cJSON_AddNumberToObject(root, "frame_id", g_ai_telemetry.snapshot.frame_id);
    cJSON_AddStringToObject(root, "model_name", g_ai_telemetry.snapshot.model_name);
    cJSON_AddNumberToObject(root, "inference_time_ms", g_ai_telemetry.snapshot.inference_time_ms);

    // Explicit null on absence keeps the payload shape stable for consumers
    cJSON *ai_json = NULL;
    if (g_ai_telemetry.snapshot.result.is_valid) {
        ai_json = nn_create_ai_result_json(&g_ai_telemetry.snapshot.result);
    }
    if (ai_json) {
        cJSON_AddItemToObject(root, "ai_result", ai_json);
    } else {
        cJSON_AddItemToObject(root, "ai_result", cJSON_CreateNull());
    }

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    osMutexRelease(g_ai_telemetry.snapshot_mutex);

    if (!json_str) {
        LOG_SVC_ERROR("Failed to serialize telemetry payload");
        return;
    }

    int publish_result = mqtt_service_publish_telemetry(json_str);
    if (publish_result < 0) {
        // Expected while the broker is unreachable; QoS/backpressure errors land here too
        LOG_SVC_DEBUG("Telemetry publish failed: %d", publish_result);
    }

    buffer_free(json_str);
}

/**
 * @brief Build and publish one compact CBOR telemetry message
 * @details Envelope map carries the JSON wrapper's fields key-for-key:
 *          {v, ts, fid, model, it, r}, with r the nn_encode_ai_result_cbor
 *          output or null when the snapshot result is invalid (same
 *          absent-result semantics as the JSON path). Same locking shape:
 *          encode under the snapshot mutex into the telemetry-owned buffer,
 *          publish unlocked (the publisher task is the buffer's only user).
 */
static void ai_telemetry_publish_cbor(void)
{
    if (osMutexAcquire(g_ai_telemetry.snapshot_mutex, osWaitForever) != osOK) {
        return;
    }

    if (!g_ai_telemetry.snapshot.valid || g_ai_telemetry.snapshot.consumed) {
        osMutexRelease(g_ai_telemetry.snapshot_mutex);
        return;
    }
    g_ai_telemetry.snapshot.consumed = AICAM_TRUE;

    cbor_enc_t enc;
    cbor_enc_init(&enc, g_ai_telemetry.encode_buf, AI_TELEMETRY_ENCODE_BUF_SIZE);
    cbor_enc_map(&enc, 6);
    cbor_enc_text(&enc, "v");
    cbor_enc_uint(&enc, AI_TELEMETRY_CBOR_VERSION);
    cbor_enc_text(&enc, "ts");
    cbor_enc_uint(&enc, g_ai_telemetry.snapshot.timestamp_ms);
    cbor_enc_text(&enc, "fid");
    cbor_enc_uint(&enc, g_ai_telemetry.snapshot.frame_id);
    cbor_enc_text(&enc, "model");
    cbor_enc_text(&enc, g_ai_telemetry.snapshot.model_name);
    cbor_enc_text(&enc, "it");
    cbor_enc_uint(&enc, g_ai_telemetry.snapshot.inference_time_ms);
    cbor_enc_text(&enc, "r");
    ai_telemetry_cbor_put_result(&enc);

    size_t payload_len = 0;
    int build_status = cbor_enc_finish(&enc, &payload_len);
    osMutexRelease(g_ai_telemetry.snapshot_mutex);

    if (build_status != 0) {
        LOG_SVC_ERROR("Failed to encode telemetry payload");
        return;
    }

    int publish_result = mqtt_service_publish_telemetry_raw(g_ai_telemetry.encode_buf,
                                                            (int)payload_len);
    if (publish_result < 0) {
        // Expected while the broker is unreachable; QoS/backpressure errors land here too
        LOG_SVC_DEBUG("Telemetry publish failed: %d", publish_result);
    }
}

/**
 * @brief Publish one telemetry beat in the configured payload format
 */
static void ai_telemetry_publish(void)
{
    if (mqtt_service_get_telemetry_format() == MQTT_TELEMETRY_FORMAT_CBOR) {
        ai_telemetry_publish_cbor();
    } else {
        ai_telemetry_publish_json();
    }
}

/* ==================== Telemetry Batch Payloads ==================== */

static int ai_telemetry_batch_open_json(ai_telemetry_batch_t *batch,
                                        const ai_telemetry_batch_env_t *env)
{
    static const char beats[] = ",\"beats\":[";
    cJSON *root = cJSON_CreateObject();
    int ok = root &&
             cJSON_AddStringToObject(root, "type", "ai_telemetry_batch") &&
             cJSON_AddStringToObject(root, "device", env->dev) &&
             cJSON_AddStringToObject(root, "model_name", env->model) &&
             cJSON_AddNumberToObject(root, "boot", env->boot) &&
             cJSON_AddNumberToObject(root, "n", env->n) &&
             cJSON_AddNumberToObject(root, "dropc", env->dropc) &&
             cJSON_AddNumberToObject(root, "timestamp_ms", (double)env->t0_ms) &&
             cJSON_AddNumberToObject(root, "uptime_ms", env->up0_ms) &&
             cJSON_PrintPreallocated(root, (char *)batch->buf, (int)batch->size, 0);
    cJSON_Delete(root);
    if (!ok) {
        return -1;
    }

    // The beats array goes in place of the printed object's closing brace
    batch->len = strlen((const char *)batch->buf) - 1;
    if (batch->len + sizeof(beats) > batch->size) {
        return -1;
    }
    memcpy(batch->buf + batch->len, beats, sizeof(beats) - 1);
    batch->len += sizeof(beats) - 1;
    return 0;
}

static int ai_telemetry_batch_open_cbor(ai_telemetry_batch_t *batch,
                                        const ai_telemetry_batch_env_t *env)
{
    cbor_enc_t enc;
    cbor_enc_init(&enc, batch->buf, batch->size);
    cbor_enc_map(&enc, 9);
    cbor_enc_text(&enc, "v");
    cbor_enc_uint(&enc, AI_TELEMETRY_BATCH_VERSION);
    cbor_enc_text(&enc, "dev");
    cbor_enc_text(&enc, env->dev);
    cbor_enc_text(&enc, "model");
    cbor_enc_text(&enc, env->model);
    cbor_enc_text(&enc, "boot");
    cbor_enc_uint(&enc, env->boot);
    cbor_enc_text(&enc, "n");
    cbor_enc_uint(&enc, env->n);
    cbor_enc_text(&enc, "dropc");
    cbor_enc_uint(&enc, env->dropc);
    cbor_enc_text(&enc, "t0");
    cbor_enc_uint(&enc, env->t0_ms);
    cbor_enc_text(&enc, "up0");
    cbor_enc_uint(&enc, env->up0_ms);
    cbor_enc_text(&enc, "b");
    if (cbor_enc_finish(&enc, &batch->len) != 0 || batch->len + 3 > batch->size) {
        return -1;
    }

    // Array with a uint16 count, written at close
    batch->buf[batch->len] = 0x99;
    batch->len += 3;
    return 0;
}

/**
 * @brief Write the envelope of a new batch
 * @return 0, or -1 when it does not fit the buffer
 */
static int ai_telemetry_batch_open(ai_telemetry_batch_t *batch, int json,
                                   const ai_telemetry_batch_env_t *env)
{
    batch->count = 0;
    batch->json = json ? 1U : 0U;
    batch->up0_ms = env->up0_ms;
    int status = json ? ai_telemetry_batch_open_json(batch, env)
                      : ai_telemetry_batch_open_cbor(batch, env);
    batch->env_len = batch->len;
    return status;
}

/**
 * @brief Append a beat
 * @param body The beat without dt, a CBOR map (under 24 pairs) or a JSON
 *        object, whose first byte is replaced by an opening that adds dt
 * @param cap Payload cap; the first beat of a batch is never refused
 * @return 0 appended, 1 refused by the cap, -1 does not fit the buffer
 */
static int ai_telemetry_batch_append(ai_telemetry_batch_t *batch, uint32_t tick,
                                     const uint8_t *body, size_t body_len, size_t cap)
{
    uint8_t *at = batch->buf + batch->len;
    size_t room = batch->size - batch->len;
    uint32_t dt = tick - batch->up0_ms;
    size_t head_len = 0;
    if (body_len < 2) {
        return -1;
    }

    // The opening with dt (after a separator) is written in place and kept
    // only when the beat fits
    if (batch->json) {
        int n = snprintf((char *)at, room, "%s{\"dt\":%lu,", batch->count ? "," : "",
                         (unsigned long)dt);
        if (n < 0 || (size_t)n >= room) {
            return -1;
        }
        head_len = (size_t)n;
    } else {
        cbor_enc_t enc;
        cbor_enc_init(&enc, at, room);
        cbor_enc_map(&enc, (body[0] & 0x1FU) + 1U);
        cbor_enc_text(&enc, "dt");
        cbor_enc_uint(&enc, dt);
        if (cbor_enc_finish(&enc, &head_len) != 0) {
            return -1;
        }
    }

    size_t len = batch->len + head_len + body_len - 1;
    size_t closed_len = len + (batch->json ? 2U : 0U);
    if (batch->count > 0 && closed_len > cap) {
        return 1;
    }
    if (closed_len > batch->size) {
        return -1;
    }
    memcpy(at + head_len, body + 1, body_len - 1);
    batch->len = len;
    batch->count++;
    return 0;
}

/**
 * @brief Finish the batch in place (the payload starts at buf); count is 0 after
 * @return Payload length
 */
static size_t ai_telemetry_batch_close(ai_telemetry_batch_t *batch)
{
    if (batch->json) {
        memcpy(batch->buf + batch->len, "]}", 2);
        batch->len += 2;
    } else {
        batch->buf[batch->env_len - 2] = (uint8_t)(batch->count >> 8);
        batch->buf[batch->env_len - 1] = (uint8_t)batch->count;
    }
    batch->count = 0;
    return batch->len;
}

/* ==================== Telemetry Batch Publisher ==================== */

/**
 * @brief Close the open batch and publish it
 * @details Its beats count as closed whether or not the publish succeeds.
 *          Once stop is requested the batch is discarded instead: the
 *          teardown join allows for one publish, the one already in progress.
 */
static void ai_telemetry_batch_flush(void)
{
    ai_telemetry_batch_t *batch = &g_ai_telemetry.batch;
    if (batch->count == 0) {
        return;
    }
    if (!g_ai_telemetry.task_running) {
        batch->count = 0;
        return;
    }

    g_ai_telemetry.beats_closed += batch->count;
    size_t payload_len = ai_telemetry_batch_close(batch);
    int publish_result = mqtt_service_publish_telemetry_raw(batch->buf, (int)payload_len);
    if (publish_result < 0) {
        // Expected while the broker is unreachable; QoS/backpressure errors land here too
        LOG_SVC_DEBUG("Telemetry batch publish failed: %d", publish_result);
    }
}

/**
 * @brief Take the latched beat and encode it, without dt, into the encode buffer
 * @details Under the snapshot mutex, as the one-beat paths: CBOR {fid, it, r},
 *          JSON {"frame_id", "inference_time_ms", "ai_result"}. Sets the
 *          beat's n, t0_ms and up0_ms in env and copies its model name.
 * @param model_changed Receives whether the model was reloaded since the last call
 * @return Encoded length, 0 when there is no new beat or it did not encode
 */
static size_t ai_telemetry_take_beat(int json, ai_telemetry_batch_env_t *env,
                                     aicam_bool_t *model_changed)
{
    ai_telemetry_snapshot_t *snap = &g_ai_telemetry.snapshot;
    size_t len = 0;
    if (osMutexAcquire(g_ai_telemetry.snapshot_mutex, osWaitForever) != osOK) {
        return 0;
    }

    *model_changed = g_ai_telemetry.model_changed;
    g_ai_telemetry.model_changed = AICAM_FALSE;
    if (!snap->valid || snap->consumed) {
        osMutexRelease(g_ai_telemetry.snapshot_mutex);
        return 0;
    }
    snap->consumed = AICAM_TRUE;
    env->n = snap->index;
    env->t0_ms = snap->timestamp_ms;
    env->up0_ms = snap->tick;
    memcpy(env->model, snap->model_name, sizeof(env->model));

    if (json) {
        char *out = (char *)g_ai_telemetry.encode_buf;
        cJSON *root = cJSON_CreateObject();
        if (root && cJSON_AddNumberToObject(root, "frame_id", snap->frame_id) &&
            cJSON_AddNumberToObject(root, "inference_time_ms", snap->inference_time_ms)) {
            cJSON *ai_json = snap->result.is_valid ? nn_create_ai_result_json(&snap->result) : NULL;
            cJSON_AddItemToObject(root, "ai_result", ai_json ? ai_json : cJSON_CreateNull());
            int printed = cJSON_PrintPreallocated(root, out, AI_TELEMETRY_ENCODE_BUF_SIZE, 0);
            // As the CBOR r: a result too large for the encode buffer goes as null
            if (!printed && ai_json) {
                LOG_SVC_WARN("AI result JSON exceeds the encode buffer; publishing ai_result=null");
                cJSON_ReplaceItemInObject(root, "ai_result", cJSON_CreateNull());
                printed = cJSON_PrintPreallocated(root, out, AI_TELEMETRY_ENCODE_BUF_SIZE, 0);
            }
            len = printed ? strlen(out) : 0;
        }
        cJSON_Delete(root);
    } else {
        cbor_enc_t enc;
        cbor_enc_init(&enc, g_ai_telemetry.encode_buf, AI_TELEMETRY_ENCODE_BUF_SIZE);
        cbor_enc_map(&enc, 3);
        cbor_enc_text(&enc, "fid");
        cbor_enc_uint(&enc, snap->frame_id);
        cbor_enc_text(&enc, "it");
        cbor_enc_uint(&enc, snap->inference_time_ms);
        cbor_enc_text(&enc, "r");
        ai_telemetry_cbor_put_result(&enc);
        if (cbor_enc_finish(&enc, &len) != 0) {
            len = 0;
        }
    }
    osMutexRelease(g_ai_telemetry.snapshot_mutex);

    if (len == 0) {
        LOG_SVC_ERROR("Failed to encode telemetry beat");
    }
    return len;
}

/**
 * @brief Add the encoded beat to the open batch, or to a new one
 * @details A beat the open batch cannot take closes it first; a beat larger
 *          than the cap goes alone. A batch that reaches the cap closes at
 *          once. A beat that is not added counts in dropc.
 */
static void ai_telemetry_batch_add(ai_telemetry_batch_env_t *env, size_t len, int json)
{
    ai_telemetry_batch_t *batch = &g_ai_telemetry.batch;
    uint16_t cap = mqtt_service_get_telemetry_batch_bytes();
    int status = 1;
    if (batch->count > 0) {
        status = ai_telemetry_batch_append(batch, env->up0_ms, g_ai_telemetry.encode_buf, len, cap);
    }
    if (status != 0) {
        ai_telemetry_batch_flush();
        json_config_get_mqtt_client_id(env->dev, sizeof(env->dev));
        env->dropc = env->n - g_ai_telemetry.beats_closed;
        status = ai_telemetry_batch_open(batch, json, env);
        if (status == 0) {
            status = ai_telemetry_batch_append(batch, env->up0_ms, g_ai_telemetry.encode_buf, len, cap);
        }
    }
    if (status != 0) {
        LOG_SVC_ERROR("Telemetry beat does not fit the batch buffer");
    } else if (batch->len + (batch->json ? 2U : 0U) >= cap) {
        ai_telemetry_batch_flush();
    }
}

/**
 * @brief Milliseconds until the open batch's first beat is batch_ms old (0 when due)
 */
static uint32_t ai_telemetry_batch_left_ms(uint32_t batch_ms)
{
    uint32_t age = osKernelGetTickCount() - g_ai_telemetry.batch.up0_ms;
    return age < batch_ms ? batch_ms - age : 0;
}

/**
 * @brief Batch the latched beat on a publisher task wake-up
 * @details Reads the knobs on every wake: a smaller cap or a shorter window
 *          applies through the cap and age checks. The task wakes when the
 *          open batch is due.
 * @return AICAM_FALSE when the one-beat path runs instead
 */
static aicam_bool_t ai_telemetry_batch_step(void)
{
    ai_telemetry_batch_t *batch = &g_ai_telemetry.batch;
    // The Si91x client used during remote wakeup drops payloads over 1800 B, so
    // beats go one per message there, as with batching off
    uint16_t batch_ms = (mqtt_service_get_api_type() == MQTT_API_TYPE_SI91X)
                            ? 0 : mqtt_service_get_telemetry_batch_ms();
    int json = (mqtt_service_get_telemetry_format() == MQTT_TELEMETRY_FORMAT_JSON);

    if (!mqtt_service_get_telemetry_enabled()) {
        // Nothing is published while disabled: discard, the beats count in dropc
        batch->count = 0;
        return AICAM_FALSE;
    }
    // Close on age (always due once the window is 0) or on a format change,
    // since the formats differ in envelope and separators
    if (batch->count > 0 && (json != batch->json || ai_telemetry_batch_left_ms(batch_ms) == 0)) {
        ai_telemetry_batch_flush();
    }
    if (batch_ms == 0) {
        g_ai_telemetry.batching = AICAM_FALSE;
        return AICAM_FALSE;
    }

    if (!g_ai_telemetry.batching) {
        // Beats sent one per message advance n too, so each start is a new boot
        g_ai_telemetry.batching = AICAM_TRUE;
        if (HAL_RNG_GenerateRandomNumber(&hrng, &g_ai_telemetry.boot_id) != HAL_OK) {
            g_ai_telemetry.boot_id = osKernelGetTickCount() ^ (uint32_t)rtc_get_timestamp_ms();
        }
        if (!batch->buf && (batch->buf = buffer_calloc(1, AI_TELEMETRY_BATCH_BUF_SIZE)) != NULL) {
            batch->size = AI_TELEMETRY_BATCH_BUF_SIZE;
        }
        if (!batch->buf) {
            LOG_SVC_ERROR("No memory for telemetry batches; publishing one beat per message");
        }
    }
    if (!batch->buf) {
        return AICAM_FALSE;
    }

    ai_telemetry_batch_env_t env = {.boot = g_ai_telemetry.boot_id};
    aicam_bool_t model_changed = AICAM_FALSE;
    size_t len = ai_telemetry_take_beat(json, &env, &model_changed);
    // A batch names one model: close it before the reloaded model's first beat
    if (model_changed) {
        ai_telemetry_batch_flush();
    }
    if (len > 0) {
        ai_telemetry_batch_add(&env, len, json);
    }
    return AICAM_TRUE;
}

/**
 * @brief Telemetry publisher task
 * @details Publishes on each new-result signal, or batches; the wait timeout
 *          doubles as the pipeline-reconciliation tick so config changes apply
 *          within ~1 s, and shortens so an open batch closes on age.
 */
static void ai_telemetry_task(void *argument)
{
    (void)argument;

    while (g_ai_telemetry.task_running) {
        uint32_t wait_ms = 1000;
        if (g_ai_telemetry.batch.count > 0) {
            uint32_t left = ai_telemetry_batch_left_ms(mqtt_service_get_telemetry_batch_ms());
            wait_ms = left < wait_ms ? left : wait_ms;
        }
        uint32_t flags = osEventFlagsWait(g_ai_telemetry.event_flags, AI_TELEMETRY_FLAG_RESULT,
                                          osFlagsWaitAny, wait_ms);

        if (!g_ai_telemetry.task_running) {
            break;
        }

        ai_telemetry_reconcile_pipeline();

        if (ai_telemetry_batch_step()) {
            continue;
        }
        if ((int32_t)flags >= 0 && (flags & AI_TELEMETRY_FLAG_RESULT)) {
            ai_telemetry_publish();
        }
    }

    g_ai_telemetry.task_exited = AICAM_TRUE;
    osThreadExit();
}

/**
 * @brief Initialize the telemetry unit and hook it onto the AI node
 * @note Telemetry is auxiliary: failure here must not fail service start
 */
static aicam_result_t ai_telemetry_init(void)
{
    if (g_ai_telemetry.initialized) {
        return AICAM_OK;
    }

    memset(&g_ai_telemetry, 0, sizeof(g_ai_telemetry));
    // memset zeroes hub_sub_id to 0, which is a valid subscriber id
    g_ai_telemetry.hub_sub_id = VIDEO_HUB_INVALID_SUBSCRIBER_ID;

    g_ai_telemetry.snapshot_mutex = osMutexNew(NULL);
    g_ai_telemetry.event_flags = osEventFlagsNew(NULL);
    g_ai_telemetry.od_detects = buffer_calloc(AI_TELEMETRY_MAX_DETECTS, sizeof(od_detect_t));
    g_ai_telemetry.mpe_detects = buffer_calloc(AI_TELEMETRY_MAX_DETECTS, sizeof(mpe_detect_t));
    g_ai_telemetry.spe_keypoints = buffer_calloc(AI_TELEMETRY_MAX_KEYPOINTS, sizeof(spe_keypoint_t));
    g_ai_telemetry.iseg_detects = buffer_calloc(AI_TELEMETRY_MAX_DETECTS, sizeof(iseg_detect_t));
    g_ai_telemetry.encode_buf = buffer_calloc(1, AI_TELEMETRY_ENCODE_BUF_SIZE);

    if (!g_ai_telemetry.snapshot_mutex || !g_ai_telemetry.event_flags ||
        !g_ai_telemetry.od_detects || !g_ai_telemetry.mpe_detects ||
        !g_ai_telemetry.spe_keypoints || !g_ai_telemetry.iseg_detects ||
        !g_ai_telemetry.encode_buf) {
        LOG_SVC_ERROR("Failed to allocate telemetry resources");
        ai_telemetry_deinit();
        return AICAM_ERROR_NO_MEMORY;
    }

    g_ai_telemetry.task_running = AICAM_TRUE;
    const osThreadAttr_t task_attributes = {
        .name = "AITelemetry",
        .stack_mem = ai_telemetry_task_stack,
        .stack_size = sizeof(ai_telemetry_task_stack),
        .priority = osPriorityNormal,
    };
    g_ai_telemetry.task_handle = osThreadNew(ai_telemetry_task, NULL, &task_attributes);
    if (!g_ai_telemetry.task_handle) {
        LOG_SVC_ERROR("Failed to create telemetry task");
        g_ai_telemetry.task_running = AICAM_FALSE;
        ai_telemetry_deinit();
        return AICAM_ERROR_NO_MEMORY;
    }

    aicam_result_t result = video_ai_node_set_result_callback(g_ai_service.ai_node,
                                                              ai_telemetry_result_callback, NULL);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to register telemetry result callback: %d", result);
        ai_telemetry_deinit();
        return result;
    }

    g_ai_telemetry.initialized = AICAM_TRUE;
    LOG_SVC_INFO("AI telemetry unit initialized");
    return AICAM_OK;
}

/**
 * @brief Stop the telemetry task, unregister the callback, release the hub hold
 * @details Idempotent. After this returns TRUE, the reconciler and publisher
 *          are gone and no NEW result callback will fire, but a callback
 *          already in flight on the AI node thread may still be running — the
 *          caller must stop the AI pipeline before freeing snapshot resources.
 * @return AICAM_TRUE when no task remains (never started, or joined);
 *         AICAM_FALSE when the task did not exit within the join window, in
 *         which case the task handle and hub hold are left in place so a
 *         later call can retry the join.
 */
static aicam_bool_t ai_telemetry_stop_task(void)
{
    g_ai_telemetry.initialized = AICAM_FALSE;

    if (g_ai_service.ai_node) {
        video_ai_node_set_result_callback(g_ai_service.ai_node, NULL, NULL);
    }

    if (g_ai_telemetry.task_handle) {
        g_ai_telemetry.task_running = AICAM_FALSE;
        osEventFlagsSet(g_ai_telemetry.event_flags, AI_TELEMETRY_FLAG_RESULT);
        // Wait for the task to leave its loop. Worst-case exit latency is one
        // flag-wait timeout (1 s) plus one publish blocked on a degraded link
        // (network timeout, 3 s default), so 6 s covers it with margin.
        for (uint32_t waited_ms = 0; !g_ai_telemetry.task_exited && waited_ms < 6000; waited_ms += 100) {
            osDelay(100);
        }
        if (!g_ai_telemetry.task_exited) {
            LOG_SVC_ERROR("Telemetry task did not exit within the join window");
            return AICAM_FALSE;
        }
        g_ai_telemetry.task_handle = NULL;
    }

    // Release the pipeline hold now that the reconciler can no longer run
    if (g_ai_telemetry.hub_sub_id != VIDEO_HUB_INVALID_SUBSCRIBER_ID) {
        video_hub_unsubscribe(g_ai_telemetry.hub_sub_id);
        g_ai_telemetry.hub_sub_id = VIDEO_HUB_INVALID_SUBSCRIBER_ID;
    }

    return AICAM_TRUE;
}

/**
 * @brief Tear down the telemetry unit
 * @warning Frees the snapshot mutex and copy buffers. The caller must ensure
 *          the AI node thread is stopped first (so no result callback is in
 *          flight); ai_service_stop does this via ai_pipeline_stop(). The
 *          init-failure paths are safe because the AI pipeline is not yet
 *          running when ai_telemetry_init runs. If the publisher task cannot
 *          be joined, the shared resources are deliberately leaked rather
 *          than freed under a live task.
 */
static void ai_telemetry_deinit(void)
{
    if (!ai_telemetry_stop_task()) {
        LOG_SVC_ERROR("Leaking telemetry resources: publisher task still running");
        return;
    }

    if (g_ai_telemetry.event_flags) {
        osEventFlagsDelete(g_ai_telemetry.event_flags);
        g_ai_telemetry.event_flags = NULL;
    }
    if (g_ai_telemetry.snapshot_mutex) {
        osMutexDelete(g_ai_telemetry.snapshot_mutex);
        g_ai_telemetry.snapshot_mutex = NULL;
    }
    if (g_ai_telemetry.od_detects) {
        buffer_free(g_ai_telemetry.od_detects);
        g_ai_telemetry.od_detects = NULL;
    }
    if (g_ai_telemetry.mpe_detects) {
        buffer_free(g_ai_telemetry.mpe_detects);
        g_ai_telemetry.mpe_detects = NULL;
    }
    if (g_ai_telemetry.spe_keypoints) {
        buffer_free(g_ai_telemetry.spe_keypoints);
        g_ai_telemetry.spe_keypoints = NULL;
    }
    if (g_ai_telemetry.iseg_detects) {
        buffer_free(g_ai_telemetry.iseg_detects);
        g_ai_telemetry.iseg_detects = NULL;
    }
    if (g_ai_telemetry.encode_buf) {
        buffer_free(g_ai_telemetry.encode_buf);
        g_ai_telemetry.encode_buf = NULL;
    }
    if (g_ai_telemetry.batch.buf) {
        buffer_free(g_ai_telemetry.batch.buf);
        g_ai_telemetry.batch.buf = NULL;
    }
}

void ai_get_normal_config(ai_service_config_t *config)
{
    if (!config) return;

    memset(config, 0, sizeof(ai_service_config_t));
    /* Live stream geometry comes from the persisted video stream parameters
     * (web-configurable); PIPE2 follows the AI pipe size. */
    video_stream_param_t vs;
    (void)json_config_get_video_stream_param(&vs);
    switch ((stream_resolution_t)vs.resolution) {
    case STREAM_RES_PIPE2:
        json_config_get_ai_pipe_size(&config->width, &config->height);
        /* PIPE2 = RGB565 (final - see apply_stream_params). */
        config->format = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
        config->bpp = 2;
        break;
    case STREAM_RES_1080P:
        config->width = 1920;
        config->height = 1080;
        config->format = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
        config->bpp = 2;
        break;
    case STREAM_RES_720P:
    default:
        config->width = 1280;
        config->height = 720;
        config->format = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
        config->bpp = 2;
        break;
    }
    config->fps = 30;
    config->confidence_threshold = json_config_get_confidence_threshold();
    config->nms_threshold = json_config_get_nms_threshold();
    config->max_detections = 32;
    config->processing_interval = 1;
    config->inference_interval_ms = json_config_get_inference_interval_ms();
    config->ai_enabled = AICAM_TRUE;
    config->overlay_results = json_config_get_overlay_results();
    config->enable_stats = AICAM_TRUE;
    config->enable_drawing = AICAM_FALSE;
    config->enable_debug = AICAM_FALSE;
}

void ai_get_ai_config(ai_service_config_t *config)
{
    if (!config) return;

    memset(config, 0, sizeof(ai_service_config_t));
    config->fps = 30;
    /* The AI node owns the pipe2 SET_PARAM at boot, and pipe2's format must
     * match what the stream pipeline uses - the same rule as
     * apply_stream_params: when the preview streams FROM pipe2, pipe2 carries
     * the stream format (EXPERIMENT B: RGB888/3 + enable_swap=0, geometry
     * from the persisted AI pipe size, matching ai_get_normal_config and the
     * camera/encoder nodes); otherwise pipe2 stays the NPU's model input
     * (packed RGB888/3).
     * A hardcoded RGB888 here booted pipe2 as RGB888 while the camera and
     * encoder nodes ran RGB565 - the encoder rejected every frame on size
     * (ret=-2) and the PIPE2 preview stayed dead until a UI stream-config
     * apply happened to rewrite the driver. */
    {
        video_stream_param_t vs;
        (void)json_config_get_video_stream_param(&vs);
        if (vs.resolution == STREAM_RES_PIPE2) {
            json_config_get_ai_pipe_size(&config->width, &config->height);
            /* PIPE2 = RGB565 (final - see apply_stream_params). */
            config->format = DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1;
            config->bpp = 2;
        } else {
            /* Model-input pipe: zero geometry tells the AI node to derive
             * the size from model_info (EXPERIMENT H semantics). */
            config->width = 0;
            config->height = 0;
            config->format = DCMIPP_PIXEL_PACKER_FORMAT_RGB888_YUV444_1;
            config->bpp = 3;
        }
    }
    config->confidence_threshold = json_config_get_confidence_threshold();
    config->nms_threshold = json_config_get_nms_threshold();
    config->max_detections = 32;
    config->processing_interval = 1;
    config->inference_interval_ms = json_config_get_inference_interval_ms();
    config->ai_enabled = AICAM_TRUE;
    config->overlay_results = json_config_get_overlay_results();
    config->enable_stats = AICAM_TRUE;
    config->enable_debug = AICAM_FALSE;
    config->enable_drawing = AICAM_TRUE;
}

aicam_result_t ai_set_config(const ai_service_config_t *config)
{
    if (!config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.initialized) {
        LOG_SVC_ERROR("AI service not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (g_ai_service.running) {
        LOG_SVC_ERROR("Cannot change configuration while service is running");
        return AICAM_ERROR;
    }
    
    memcpy(&g_ai_service.config, config, sizeof(ai_service_config_t));
    
    LOG_SVC_INFO("AI service configuration updated: %dx%d@%dfps, AI=%s",
                  config->width, config->height, config->fps,
                  config->ai_enabled ? "enabled" : "disabled");
    
    return AICAM_OK;
}

aicam_result_t ai_get_config(ai_service_config_t *config)
{
    if (!config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_ai_service.initialized) {
        LOG_SVC_ERROR("AI service not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    memcpy(config, &g_ai_service.config, sizeof(ai_service_config_t));
    
    return AICAM_OK;
}



/* ==================== JPEG Processing Functions ==================== */

aicam_result_t ai_jpeg_decode(const uint8_t *jpeg_data, 
                              uint32_t jpeg_size,
                              const ai_jpeg_decode_config_t *decode_config,
                              uint8_t **raw_buffer, 
                              uint32_t *raw_size)
{
    if (!jpeg_data || !decode_config || !raw_buffer || !raw_size) {
        LOG_SVC_ERROR("Invalid parameters for JPEG decode");
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (jpeg_size == 0) {
        LOG_SVC_ERROR("Invalid JPEG size: %d", jpeg_size);
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    LOG_SVC_INFO("Decoding JPEG: %dx%d, size=%d", 
                  decode_config->width, decode_config->height, jpeg_size);
    
    // Find JPEG device
    device_t *jpeg_dev = device_find_pattern(JPEG_DEVICE_NAME, DEV_TYPE_VIDEO);
    if (!jpeg_dev) {
        LOG_SVC_ERROR("JPEG device not found");
        return AICAM_ERROR;
    }
    
    // Set decode parameters
    jpegc_params_t jpeg_dec_param = {0};
    jpeg_dec_param.ImageWidth = decode_config->width;
    jpeg_dec_param.ImageHeight = decode_config->height;
    jpeg_dec_param.ChromaSubsampling = decode_config->chroma_subsampling;

    LOG_SVC_INFO("JPEG decode parameters: width:%d, height:%d, chroma_subsampling:%d", 
                 jpeg_dec_param.ImageWidth, jpeg_dec_param.ImageHeight, jpeg_dec_param.ChromaSubsampling);
    
    jpegc_session_lock();
    aicam_result_t result = device_ioctl(jpeg_dev, JPEGC_CMD_SET_DEC_PARAM, 
                                        (uint8_t *)&jpeg_dec_param, 
                                        sizeof(jpegc_params_t));
    if (result != AICAM_OK) {
        jpegc_session_unlock();
        LOG_SVC_ERROR("Failed to set JPEG decode parameters: %d", result);
        return result;
    }

    //get jpeg decode parameters
    jpegc_params_t jpeg_dec_info = {0};
    result = device_ioctl(jpeg_dev, JPEGC_CMD_GET_DEC_INFO, 
                        (uint8_t *)&jpeg_dec_info, sizeof(jpegc_params_t));
    if (result != AICAM_OK) {
        jpegc_session_unlock();
        LOG_SVC_ERROR("Failed to get JPEG decode info: %d", result);
        return result;
    }
    LOG_SVC_INFO("JPEG decode info: width:%d, height:%d, chroma_subsampling:%d", 
                 jpeg_dec_info.ImageWidth, jpeg_dec_info.ImageHeight, jpeg_dec_info.ChromaSubsampling);
    
    // Input JPEG data for decoding
    result = device_ioctl(jpeg_dev, JPEGC_CMD_INPUT_DEC_BUFFER, 
                         (uint8_t *)jpeg_data, jpeg_size);
    if (result != AICAM_OK) {
        jpegc_session_unlock();
        LOG_SVC_ERROR("Failed to input JPEG decode buffer: %d", result);
        return result;
    }
    
    // Get decoded raw data
    uint8_t *raw_data = NULL;
    LOG_SVC_INFO("Output JPEG decode buffer");
    int raw_len = device_ioctl(jpeg_dev, JPEGC_CMD_OUTPUT_DEC_BUFFER, 
                              (uint8_t *)&raw_data, 0);
    jpegc_session_unlock();
    if (raw_len <= 0) {
        LOG_SVC_ERROR("Failed to get JPEG decode output: %d", raw_len);
        return AICAM_ERROR;
    }
    
    *raw_buffer = raw_data;
    *raw_size = raw_len;
    
    LOG_SVC_INFO("JPEG decoded successfully: %d bytes", raw_len);
    
    return AICAM_OK;
}

aicam_result_t ai_jpeg_encode(const uint8_t *raw_data, 
                              uint32_t raw_size,
                              const ai_jpeg_encode_config_t *encode_config,
                              uint8_t **jpeg_buffer, 
                              uint32_t *jpeg_size)
{
    if (!raw_data || !encode_config || !jpeg_buffer || !jpeg_size) {
        LOG_SVC_ERROR("Invalid parameters for JPEG encode");
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (raw_size == 0) {
        LOG_SVC_ERROR("Invalid raw data size: %d", raw_size);
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    LOG_SVC_INFO("Encoding JPEG: %dx%d, quality=%d, raw_size=%d", 
                  encode_config->width, encode_config->height, 
                  encode_config->quality, raw_size);
    
    // Find JPEG device
    device_t *jpeg_dev = device_find_pattern(JPEG_DEVICE_NAME, DEV_TYPE_VIDEO);
    if (!jpeg_dev) {
        LOG_SVC_ERROR("JPEG device not found");
        return AICAM_ERROR;
    }
    
    // Set encode parameters
    jpegc_params_t jpeg_enc_param = {0};
    jpeg_enc_param.ImageWidth = encode_config->width;
    jpeg_enc_param.ImageHeight = encode_config->height;
    jpeg_enc_param.ChromaSubsampling = encode_config->chroma_subsampling;
    jpeg_enc_param.ImageQuality = encode_config->quality;
    jpeg_enc_param.ColorSpace = JPEG_YCBCR_COLORSPACE;
    
    jpegc_session_lock();
    aicam_result_t result = device_ioctl(jpeg_dev, JPEGC_CMD_SET_ENC_PARAM, 
                                        (uint8_t *)&jpeg_enc_param, 
                                        sizeof(jpegc_params_t));
    if (result != AICAM_OK) {
        jpegc_session_unlock();
        LOG_SVC_ERROR("Failed to set JPEG encode parameters: %d", result);
        return result;
    }
    
    // Input raw data for encoding
    result = device_ioctl(jpeg_dev, JPEGC_CMD_INPUT_ENC_BUFFER, 
                         (uint8_t *)raw_data, raw_size);
    if (result != AICAM_OK) {
        jpegc_session_unlock();
        LOG_SVC_ERROR("Failed to input JPEG encode buffer: %d", result);
        return result;
    }
    
    // Get encoded JPEG data
    uint8_t *jpeg_data = NULL;
    int jpeg_len = device_ioctl(jpeg_dev, JPEGC_CMD_OUTPUT_ENC_BUFFER, 
                               (uint8_t *)&jpeg_data, 0);
    jpegc_session_unlock();
    if (jpeg_len <= 0) {
        LOG_SVC_ERROR("Failed to get JPEG encode output: %d", jpeg_len);
        return AICAM_ERROR;
    }
    
    *jpeg_buffer = jpeg_data;
    *jpeg_size = jpeg_len;
    
    LOG_SVC_INFO("JPEG encoded successfully: %d bytes", jpeg_len);
    
    return AICAM_OK;
}

aicam_result_t ai_color_convert(const uint8_t *src_data,
                                uint32_t src_width,
                                uint32_t src_height,
                                uint32_t src_format,
                                uint32_t rb_swap,
                                uint32_t chroma_subsampling,
                                uint8_t **dst_data,
                                uint32_t *dst_size,
                                uint32_t dst_format)
{
    if (!src_data || !dst_data) {
        LOG_SVC_ERROR("Invalid parameters for color convert");
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    LOG_SVC_INFO("Color converting: %dx%d, %d -> %d", 
                  src_width, src_height, src_format, dst_format);
    
    // Find draw device
    device_t *draw_dev = device_find_pattern(DRAW_DEVICE_NAME, DEV_TYPE_VIDEO);
    if (!draw_dev) {
        LOG_SVC_ERROR("Draw device not found");
        return AICAM_ERROR;
    }
    
    // Calculate destination buffer size
    uint32_t dst_bpp = 0;
    switch (dst_format) {
        case DMA2D_OUTPUT_RGB565:
            dst_bpp = 2;
            break;
        case DMA2D_OUTPUT_RGB888:
            dst_bpp = 3;
            break;
        case DMA2D_OUTPUT_ARGB8888:
            dst_bpp = 4;
            break;
        default:
            LOG_SVC_ERROR("Unsupported destination format: %d", dst_format);
            return AICAM_ERROR_INVALID_PARAM;
    }
    
    uint32_t dst_size_tmp = src_width * src_height * dst_bpp;
    
    // Allocate destination buffer
    uint8_t *converted_data = buffer_malloc_aligned(dst_size_tmp, 32);
    if (!converted_data) {
        LOG_SVC_ERROR("Failed to allocate color convert buffer");
        return AICAM_ERROR_NO_MEMORY;
    }
    
    // Setup color convert parameters
    draw_color_convert_param_t color_convert_param = {0};
    color_convert_param.src_width = src_width;
    color_convert_param.src_height = src_height;
    color_convert_param.in_colormode = src_format;
    color_convert_param.out_colormode = dst_format;
    color_convert_param.p_src = (uint8_t *)src_data;
    color_convert_param.p_dst = converted_data;
    color_convert_param.rb_swap = rb_swap; // JPEG decoded images need RB swap
    color_convert_param.ChromaSubSampling = CSS_jpeg_to_dma2d(chroma_subsampling);


    // printf("color_convert_param.p_src:%p\r\n", color_convert_param.p_src);
    // printf("color_convert_param.p_dst:%p\r\n", color_convert_param.p_dst);
    // printf("color_convert_param.src_width:%d\r\n", color_convert_param.src_width);
    // printf("color_convert_param.src_height:%d\r\n", color_convert_param.src_height);
    // printf("color_convert_param.in_colormode:%d\r\n", color_convert_param.in_colormode);
    // printf("color_convert_param.out_colormode:%d\r\n", color_convert_param.out_colormode);
    // printf("color_convert_param.rb_swap:%d\r\n", color_convert_param.rb_swap);
    // printf("color_convert_param.ChromaSubSampling:%d \r\n", color_convert_param.ChromaSubSampling);
    
    // Perform color conversion
    aicam_result_t result = device_ioctl(draw_dev, DRAW_CMD_COLOR_CONVERT, 
                                        (uint8_t *)&color_convert_param, 
                                        sizeof(draw_color_convert_param_t));
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to perform color conversion: %d", result);
        buffer_free(converted_data);
        return result;
    }
    
    *dst_data = converted_data;
    *dst_size = dst_size_tmp;

    LOG_SVC_INFO("Color conversion completed: %d bytes", dst_size_tmp);

    return AICAM_OK;
}



aicam_result_t ai_single_image_inference(const model_validation_config_t *model_validation_config,
                                         ai_single_inference_result_t *result)
{
    if (!model_validation_config || !result)
    {
        LOG_SVC_ERROR("Invalid parameters for single image inference");
        return AICAM_ERROR_INVALID_PARAM;
    }

    uint32_t start_time = osKernelGetTickCount();
    memset(result, 0, sizeof(ai_single_inference_result_t));

    device_t *jpeg_dev = device_find_pattern(JPEG_DEVICE_NAME, DEV_TYPE_VIDEO);
    if (!jpeg_dev)
    {
        LOG_SVC_ERROR("JPEG device not found");
        return AICAM_ERROR;
    }

    LOG_SVC_INFO("Starting single image inference: AI=%d bytes, Draw=%d bytes",
                 model_validation_config->ai_image_size, model_validation_config->draw_image_size);

    // Initialize all buffer pointers to NULL for proper cleanup
    uint8_t *ai_jpeg_data_copy = NULL;
    uint8_t *ai_raw_data = NULL;
    uint8_t *ai_rgb_data = NULL;
    uint8_t *draw_jepg_data_copy = NULL;
    uint8_t *draw_raw_data = NULL;
    uint8_t *draw_rgb_data = NULL;
    uint8_t *output_jpeg = NULL;    
    uint32_t ai_raw_size = 0;
    uint32_t draw_raw_size = 0;

    aicam_result_t ret = AICAM_OK;

    // Step 1: Decode AI JPEG (small size for AI inference)
    ai_jpeg_data_copy = buffer_calloc(1, model_validation_config->ai_image_size);
    if (!ai_jpeg_data_copy)
    {
        LOG_SVC_ERROR("Failed to allocate AI JPEG data copy");
        ret = AICAM_ERROR_NO_MEMORY;
        goto cleanup;
    }
    memcpy(ai_jpeg_data_copy, model_validation_config->ai_image_data, model_validation_config->ai_image_size);

    ai_jpeg_decode_config_t ai_decode_config = {
        .width = model_validation_config->ai_image_width,
        .height = model_validation_config->ai_image_height,
        .chroma_subsampling = JPEG_420_SUBSAMPLING,
        .quality = model_validation_config->ai_image_quality};

    ret = ai_jpeg_decode(ai_jpeg_data_copy, model_validation_config->ai_image_size,
                         &ai_decode_config, &ai_raw_data, &ai_raw_size);
    if (ret != AICAM_OK)
    {
        LOG_SVC_ERROR("Failed to decode AI JPEG: %d", ret);
        goto cleanup;
    }

    // Step 2: Color convert for AI
    ret = ai_color_convert(ai_raw_data, ai_decode_config.width, ai_decode_config.height,
                           DMA2D_INPUT_YCBCR, 1, ai_decode_config.chroma_subsampling, &ai_rgb_data, &ai_raw_size, DMA2D_OUTPUT_RGB888);
    if (ret != AICAM_OK)
    {
        LOG_SVC_ERROR("Failed to convert color for AI: %d", ret);
        goto cleanup;
    }

    // Return AI decode buffer
    device_ioctl(jpeg_dev, JPEGC_CMD_RETURN_DEC_BUFFER, ai_raw_data, 0);
    ai_raw_data = NULL; // Mark as freed

    // Step 3: Perform AI inference
    LOG_SVC_INFO("Performing AI inference");
    nn_result_t nn_result;
    memset(&nn_result, 0, sizeof(nn_result));
    int nn_ret = nn_inference_frame(ai_rgb_data, ai_raw_size, &nn_result);
    if (nn_ret != 0)
    {
        LOG_SVC_ERROR("AI inference failed: %d", nn_ret);
        ret = AICAM_ERROR;
        goto cleanup;
    }
    LOG_SVC_INFO("AI inference completed: %d detections", nn_result.od.nb_detect);

    // Free AI RGB data
    buffer_free(ai_rgb_data);
    ai_rgb_data = NULL; // Mark as freed

    // Step 4: Decode drawing JPEG (large size for drawing)
    ai_jpeg_decode_config_t draw_decode_config = {
        .width = model_validation_config->draw_image_width,
        .height = model_validation_config->draw_image_height,
        .chroma_subsampling = JPEG_420_SUBSAMPLING,
        .quality = model_validation_config->draw_image_quality};

    draw_jepg_data_copy = buffer_calloc(1, model_validation_config->draw_image_size);
    if (!draw_jepg_data_copy)
    {
        LOG_SVC_ERROR("Failed to allocate draw JPEG data copy");
        ret = AICAM_ERROR_NO_MEMORY;
        goto cleanup;
    }
    memcpy(draw_jepg_data_copy, model_validation_config->draw_image_data, model_validation_config->draw_image_size);

    ret = ai_jpeg_decode(draw_jepg_data_copy, model_validation_config->draw_image_size,
                         &draw_decode_config, &draw_raw_data, &draw_raw_size);
    if (ret != AICAM_OK)
    {
        LOG_SVC_ERROR("Failed to decode draw JPEG: %d", ret);
        goto cleanup;
    }

    // Step 5: Color convert for drawing
    ret = ai_color_convert(draw_raw_data, draw_decode_config.width, draw_decode_config.height,
                           DMA2D_INPUT_YCBCR, 0, draw_decode_config.chroma_subsampling, &draw_rgb_data, &draw_raw_size, DMA2D_OUTPUT_RGB565);
    if (ret != AICAM_OK)
    {
        LOG_SVC_ERROR("Failed to convert color for drawing: %d", ret);
        goto cleanup;
    }

    // Return draw decode buffer
    device_ioctl(jpeg_dev, JPEGC_CMD_RETURN_DEC_BUFFER, draw_raw_data, 0);
    draw_raw_data = NULL; // Mark as freed

    // Step 6: Draw AI results on image
    if (nn_result.od.nb_detect > 0 || nn_result.mpe.nb_detect > 0)
    {
        // Initialize AI draw service if not already initialized
        if (!ai_draw_is_initialized())
        {
            ai_draw_config_t draw_config;
            ai_draw_get_default_config(&draw_config);
            draw_config.image_width = draw_decode_config.width;
            draw_config.image_height = draw_decode_config.height;

            aicam_result_t draw_init_ret = ai_draw_service_init(&draw_config);
            if (draw_init_ret != AICAM_OK)
            {
                LOG_SVC_WARN("Failed to initialize AI draw service: %d", draw_init_ret);
            }
        }

        // Draw AI results
        if (ai_draw_is_initialized())
        {
            aicam_result_t draw_ret = ai_draw_results(draw_rgb_data, draw_decode_config.width,
                                                      draw_decode_config.height, &nn_result);
            if (draw_ret != AICAM_OK)
            {
                LOG_SVC_WARN("Failed to draw AI results: %d", draw_ret);
            }
            else
            {
                LOG_SVC_INFO("AI results drawn on image");
            }
        }
    }
    else
    {
        LOG_SVC_INFO("No AI results to draw");
    }

    // Step 7: Encode final image to JPEG
    ai_jpeg_encode_config_t encode_config = {
        .width = draw_decode_config.width,
        .height = draw_decode_config.height,
        .chroma_subsampling = JPEG_420_SUBSAMPLING,
        .quality = 90};

    uint32_t output_jpeg_size = 0;
    ret = ai_jpeg_encode(draw_rgb_data, draw_raw_size, &encode_config,
                         &output_jpeg, &output_jpeg_size);
    if (ret != AICAM_OK)
    {
        LOG_SVC_ERROR("Failed to encode final JPEG: %d", ret);
        goto cleanup;
    }

    // Step 8: Fill result structure
    memcpy(&result->ai_result, &nn_result, sizeof(nn_result));
    result->output_jpeg = output_jpeg;
    result->output_jpeg_size = output_jpeg_size;
    result->processing_time_ms = osKernelGetTickCount() - start_time;
    result->success = AICAM_TRUE;

    // Free draw RGB data
    buffer_free(draw_rgb_data);
    draw_rgb_data = NULL; // Mark as freed

    LOG_SVC_INFO("Single image inference completed: %d detections, %d ms, output=%d bytes",
                 nn_result.od.nb_detect, result->processing_time_ms, output_jpeg_size);

    // Success - only free the remaining buffers
    if (ai_jpeg_data_copy)
    {
        buffer_free(ai_jpeg_data_copy);
    }
    if (draw_jepg_data_copy)
    {
        buffer_free(draw_jepg_data_copy);
    }

    return AICAM_OK;

cleanup:
    // Comprehensive cleanup on error
    if (ai_jpeg_data_copy)
    {
        buffer_free(ai_jpeg_data_copy);
    }
    if (ai_raw_data)
    {
        device_ioctl(jpeg_dev, JPEGC_CMD_RETURN_DEC_BUFFER, ai_raw_data, 0);
    }
    if (ai_rgb_data)
    {
        buffer_free(ai_rgb_data);
    }
    if (draw_jepg_data_copy)
    {
        buffer_free(draw_jepg_data_copy);
    }
    if (draw_raw_data)
    {
        device_ioctl(jpeg_dev, JPEGC_CMD_RETURN_DEC_BUFFER, draw_raw_data, 0);
    }
    if (draw_rgb_data)
    {
        buffer_free(draw_rgb_data);
    }
    if (output_jpeg)
    {
        device_ioctl(jpeg_dev, JPEGC_CMD_RETURN_ENC_BUFFER, output_jpeg, 0);
    }

    return ret;
}

void ai_jpeg_free_buffer(uint8_t *buffer)
{
    if (buffer) {
        // Return JPEG encode buffer
        device_t *jpeg_dev = device_find_pattern(JPEG_DEVICE_NAME, DEV_TYPE_VIDEO);
        if (jpeg_dev) {
            device_ioctl(jpeg_dev, JPEGC_CMD_RETURN_ENC_BUFFER, buffer, 0);
        }
    }
}
