#ifndef _CAMERA_H
#define _CAMERA_H

#include <stdint.h>
#include "cmsis_os2.h"
#include "dev_manager.h"
#include "pwr.h"
#include "aicam_error.h"
#include "isp_services.h"

/**
 * Built-in ISP IQ presets. Each one is a complete, independent
 * ISP_IQParamTypeDef table (see isp_param_conf.h) applied verbatim.
 * Selection for a configured image_config_t.isp_mode is done by
 * camera_iq_profile_for_mode() - the board variant decides which table a
 * scene maps to.
 */
typedef enum {
    CAM_IQ_PROFILE_STD_OUTDOOR = 0,     /* standard board: outdoor */
    CAM_IQ_PROFILE_STD_INDOOR,          /* standard board: indoor */
    CAM_IQ_PROFILE_IR_DAY_OUTDOOR,      /* IR board: day (color), outdoor */
    CAM_IQ_PROFILE_IR_DAY_INDOOR,       /* IR board: day (color), indoor */
    CAM_IQ_PROFILE_IR_NIGHT,            /* IR board: night (IR) */
    CAM_IQ_PROFILE_COUNT
} cam_iq_profile_t;

/* Define sensor info */
#define SENSOR_IMX335_WIDTH 2592
#define SENSOR_IMX335_HEIGHT 1944
#define SENSOR_IMX335_FLIP CMW_MIRRORFLIP_MIRROR

#define SENSOR_VD66GY_WIDTH 1120
#define SENSOR_VD66GY_HEIGHT 720
#define SENSOR_VD66GY_FLIP CMW_MIRRORFLIP_FLIP

#define SENSOR_VD55G1_WIDTH 800
#define SENSOR_VD55G1_HEIGHT 600
#define SENSOR_VD55G1_FLIP CMW_MIRRORFLIP_FLIP

#define SENSOR_OS04C10_WIDTH 2688
#define SENSOR_OS04C10_HEIGHT 1520
#define SENSOR_OS04C10_FLIP CMW_MIRRORFLIP_NONE


#define EXPOSURE_MIN 23000
#define EXPOSURE_MAX 33000
#define GAIN_MIN     0      
#define GAIN_MAX     15872   

/* Delay display by CAPTURE_DELAY frame number */
#define CAPTURE_DELAY 1
#define CAMERA_FPS 30

#define PIPE1_DEFAULT_WIDTH 1280
#define PIPE1_DEFAULT_HEIGHT 720
#define PIPE1_DEFAULT_FORMAT DCMIPP_PIXEL_PACKER_FORMAT_RGB565_1
#define PIPE1_DEFAULT_BPP 2

#define PIPE2_DEFAULT_WIDTH 224
#define PIPE2_DEFAULT_HEIGHT 224
#define PIPE2_DEFAULT_FORMAT DCMIPP_PIXEL_PACKER_FORMAT_RGB888_YUV444_1
#define PIPE2_DEFAULT_BPP 3
#define PIPE2_MAX_WIDTH     480
#define PIPE2_MAX_HEIGHT    480

#define CAPTURE_BUFFER_NB (CAPTURE_DELAY + 2)
#define NN_BUFFER_NB 3

#define CAMERA_CTRL_PIPE1_BIT (1<<1)
#define CAMERA_CTRL_PIPE2_BIT (1<<2)

typedef uint8_t * (*nn_get_buffer)(void);
typedef void (*nn_put_buffer)(void);

typedef enum {
    CAM_CMD_SET_SENSOR_PARAM        = CAMERA_CMD_BASE,
    CAM_CMD_GET_SENSOR_PARAM,
    CAM_CMD_SET_ISP_PARAM,
    CAM_CMD_GET_ISP_PARAM,
    CAM_CMD_SET_PIPE_CTRL,
    CAM_CMD_SET_PIPE1_PARAM,
    CAM_CMD_SET_PIPE2_PARAM,
    CAM_CMD_GET_PIPE1_PARAM,
    CAM_CMD_GET_PIPE2_PARAM,
    CAM_CMD_SET_PIPE1_START,
    CAM_CMD_SET_PIPE1_STOP,
    CAM_CMD_SET_PIPE2_START,
    CAM_CMD_SET_PIPE2_STOP,
    CAM_CMD_GET_PIPE1_BUFFER,
    CAM_CMD_LOCK_PIPE1_BUFFER,
    CAM_CMD_UNLOCK_PIPE1_BUFFER,
    CAM_CMD_GET_PIPE2_BUFFER,
    CAM_CMD_LOCK_PIPE2_BUFFER,
    CAM_CMD_UNLOCK_PIPE2_BUFFER,
    CAM_CMD_GET_PIPE1_BUFFER_WITH_FRAME_ID,
    CAM_CMD_GET_PIPE2_BUFFER_WITH_FRAME_ID,
    CAM_CMD_SET_PIPE2_BUFFER_ADDR,
    CAM_CMD_RETURN_PIPE1_BUFFER,
    CAM_CMD_RETURN_PIPE2_BUFFER,
    CAM_CMD_SET_STARTUP_SKIP_FRAMES,    // Set frames to skip on startup for stabilization
    CAM_CMD_GET_STARTUP_SKIP_FRAMES,    // Get current startup skip frames setting
    CAM_CMD_UNSHARE_PIPE1_BUFFER,
    CAM_CMD_UNSHARE_PIPE2_BUFFER,
    CAM_CMD_APPLY_ISP_IQ,  // Hot-swap ISP IQ params on a running pipeline
    CAM_CMD_GET_STATE,     // Get camera/pipe run states (camera_state_t)
    CAM_CMD_IRCUT_SET,     // IR-CUT filter (IR boards): ubuf = const uint8_t*, 0 = day (color), 1 = night (IR)
    CAM_CMD_IRCUT_GET,     // IR-CUT filter state: ubuf = uint8_t*, 0 = day, 1 = night, 0xFF = unavailable
} CAM_CMD_E;


typedef enum {
    PIPE_STOP    =  0,
    PIPE_START,
    PIPE_SUSPEND,
    PIPE_RESUME,
} PIPE_STATE_E;

typedef enum {
    CAMERA_STOP    =  0,
    CAMERA_START,
} CAMERA_STATE_E;

typedef enum {
    BUFFER_IDLE = 0,      // Idle
    BUFFER_PROCESSING,    // Processing
    BUFFER_READY,         // Ready
    BUFFER_IN_USE         // In use
} BUFFER_STATE_E;

#define CAMERA_BUF_MAX_OWNERS 3
typedef struct {
    uint8_t* data;
    BUFFER_STATE_E state;
    uint32_t frame_id;
    osThreadId_t owner_list[CAMERA_BUF_MAX_OWNERS];
    uint8_t is_locked;
    uint8_t owner_count;
    uint8_t return_count;
} pipe_buffer_t;

typedef struct {
    uint8_t* buffer;        // Buffer pointer
    uint32_t frame_id;      // Frame ID
    uint32_t size;          // Buffer size in bytes
} camera_buffer_with_frame_id_t;

typedef struct {
    osMessageQueueId_t ready_queue;
    osSemaphoreId_t idle_sem;
} camera_dq_t;

typedef struct {
    const char *name;
    int width;
    int height;
    int mirror_flip;
    int fps;
    int brightness;
    int contrast;
    uint32_t aec;
} sensor_params_t;

typedef struct{
    int width;
    int height;
    int format;
    int bpp;
    int fps;
    int buffer_nb;
    int extbuffer_flag;
    uint8_t *extbuffer;
} pipe_params_t;

typedef struct{
    CAMERA_STATE_E camera_state;
    PIPE_STATE_E pipe1_state;
    PIPE_STATE_E pipe2_state;
} camera_state_t;

typedef struct {
    bool is_init;
    device_t *dev;
    osMutexId_t mtx_id;
    uint8_t mtx_isr;
    osSemaphoreId_t sem_init;
    osSemaphoreId_t sem_isp;
    osSemaphoreId_t sem_pipe1;
    osSemaphoreId_t sem_pipe2;
    sensor_params_t sensor_param;
    ISP_IQParamTypeDef isp_iq_param;
    pipe_params_t pipe1_param;
    pipe_params_t pipe2_param;
    pipe_buffer_t *pipe1_buffer;
    camera_dq_t pipe1_dq;
    pipe_buffer_t *pipe2_buffer;
    camera_dq_t pipe2_dq;
    uint8_t device_ctrl_pipe;
    int current_frame_id;
    int skip_frame_counter;
    int startup_skip_frames;        // Configurable frames to skip on startup
    osThreadId_t camera_processId;
    camera_state_t state;
    PowerHandle pwr_handle;
} camera_t;

int camera_register(void);
int camera_deinit_but_not_unregister(void);
void camera_free_unshared_buffer(uint8_t *buffer);
int camera_unregister(void);

/**
 * @brief Get ISP handle for ISP API module
 * @return ISP handle pointer, or NULL if not initialized
 */
ISP_HandleTypeDef* camera_get_isp_handle(void);

/**
 * @brief Resolve the built-in IQ profile for a configured isp_mode on this board.
 * @param isp_mode IMAGE_ISP_MODE_*: standard board INDOOR -> STD_INDOOR, any
 *        other mode -> STD_OUTDOOR (CUSTOM is resolved from NVS by the caller);
 *        IR board NIGHT -> IR_NIGHT, OUTDOOR / INDOOR -> the matching IR day
 *        profile, AUTO -> the IR day profile selected by day_scene.
 * @param day_scene Daytime scene for AUTO on the IR board (IMAGE_ISP_MODE_OUTDOOR / INDOOR).
 * @return The profile to apply.
 */
cam_iq_profile_t camera_iq_profile_for_mode(uint32_t isp_mode, uint32_t day_scene);

/**
 * @brief Fill ISP IQ parameters with a built-in profile, applied verbatim.
 * @param profile Built-in profile (cam_iq_profile_t). Sensors without
 *        per-profile tuning (IMX335, VD66GY) always get their single table.
 * @param out_iq Output buffer (must not be NULL).
 */
void camera_fill_isp_iq_profile(cam_iq_profile_t profile, ISP_IQParamTypeDef *out_iq);

/**
 * @brief Fill ISP IQ parameters for an isp_mode on this board.
 * @param isp_mode IMAGE_ISP_MODE_* (see camera_iq_profile_for_mode).
 * @param day_scene Daytime scene for AUTO on the IR board (IMAGE_ISP_MODE_OUTDOOR / INDOOR).
 * @param out_iq Output buffer (must not be NULL).
 */
void camera_fill_isp_iq_for_mode(uint32_t isp_mode, uint32_t day_scene, ISP_IQParamTypeDef *out_iq);

/**
 * @brief Apply ISP IQ parameters to running hardware registers (hot-swap).
 * @param hIsp ISP handle (must not be NULL).
 * @param iq New IQ parameters to write to hardware.
 * @return AICAM_OK on success, AICAM_ERROR_INVALID_PARAM if hIsp or iq is NULL.
 */
int camera_apply_isp_iq_runtime(ISP_HandleTypeDef *hIsp, ISP_IQParamTypeDef *iq);

/* ---- AE fast-convergence support (QS quick snapshot) ---- */
#define CAMERA_AE_STATE_MAGIC   0x41453737U  /* "AE77" */
typedef struct {
    uint32_t magic;        /* CAMERA_AE_STATE_MAGIC */
    uint32_t exposure_us;  /* sensor exposure, microseconds */
    uint32_t gain_mdb;     /* sensor gain, millidB */
} camera_ae_state_record_t;

void camera_ae_get_last(uint32_t *exposure_us, uint32_t *gain_mdb);
int camera_ae_set_last(uint32_t exposure_us, uint32_t gain_mdb);
aicam_bool_t camera_ae_last_valid(void);
int camera_stats_get_luma(uint8_t *luma, uint32_t *frame_id);
int camera_ae_get_target(uint8_t *target);

/* Runtime exposure-cap override (motion-blur test): cap_us=0 restores the
 * driver default. Returns effective cap (default when override is 0). */
int camera_exposure_cap_set(uint32_t cap_us);
uint32_t camera_exposure_cap_get(void);
/* Highest exposure the AE can actually write: the cap above, rounded down to
 * the mains-period multiple the anti-flicker logic enforces (equal to the cap
 * when anti-flicker is off or the cap is already reachable). */
uint32_t camera_exposure_ceiling_get(void);

#endif