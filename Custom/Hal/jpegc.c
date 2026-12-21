#include "jpegc.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "jpeg.h"
#include "jpeg_utils.h"
#include "jpeg_utils_conf.h"
#include "common_utils.h"
#include "debug.h"
#include "pixel_format_map.h"
#include "mem.h"

#define JPEG_USE_SOFT_CONV 0
static jpegc_t g_jpegc = {0};

/* Event flags for jpegcProcess() (event-driven, no osDelay polling) */
#define JPEGC_EVT_KICK            (1u << 0)
#define JPEGC_EVT_ENC_IN_EMPTY    (1u << 1)
#define JPEGC_EVT_ENC_OUT_FULL    (1u << 2)
#define JPEGC_EVT_ENC_DONE        (1u << 3)
#define JPEGC_EVT_DEC_DONE        (1u << 4)
#define JPEGC_EVT_ERROR           (1u << 5)
#define JPEGC_EVT_DEC_OUT_FULL    (1u << 6)

static uint8_t jpegc_tread_stack[1024 * 4] ALIGN_32 IN_PSRAM;
const osThreadAttr_t jpegcTask_attributes = {
    .name = "jpegcTask",
    .priority = (osPriority_t) osPriorityHigh,
    .stack_mem = jpegc_tread_stack,
    .stack_size = sizeof(jpegc_tread_stack),
};

#if (JPEG_RGB_FORMAT == JPEG_ARGB8888)
#define BYTES_PER_PIXEL    4
#elif (JPEG_RGB_FORMAT == JPEG_RGB888)
#define BYTES_PER_PIXEL    3
#elif (JPEG_RGB_FORMAT == JPEG_RGB565)
#define BYTES_PER_PIXEL    2
#endif

#define ENC_CHUNK_SIZE_IN_MAX   ((uint32_t)(MAX_INPUT_WIDTH * BYTES_PER_PIXEL * MAX_INPUT_LINES))
#define ENC_CHUNK_SIZE_OUT      ((uint32_t) (1024 * 4))

#define JPEG_BUFFER_EMPTY       0
#define JPEG_BUFFER_FULL        1

/* Private macro -------------------------------------------------------------*/
/* Private variables ---------------------------------------------------------*/

uint32_t MCU_TotalNb                = 0;
uint32_t MCU_BlockIndex             = 0;
__IO uint32_t Output_Is_Paused      = 0;
__IO uint32_t Input_Is_Paused       = 0;

JPEG_ConfTypeDef Conf;

//encode
JPEG_RGBToYCbCr_Convert_Function pRGBToYCbCr_Convert_Function;

uint8_t MCU_Data_InBuffer0[ENC_CHUNK_SIZE_IN_MAX] ALIGN_32 UNCACHED;

uint8_t JPEG_Data_OutBuffer0[ENC_CHUNK_SIZE_OUT] ALIGN_32 UNCACHED;

JPEG_Data_BufferTypeDef Jpeg_OUT_BufferTab = {JPEG_BUFFER_EMPTY , JPEG_Data_OutBuffer0 , 0};

JPEG_Data_BufferTypeDef Jpeg_IN_BufferTab = {JPEG_BUFFER_EMPTY , MCU_Data_InBuffer0, 0};

__IO uint32_t Jpeg_HWEncodingEnd    = 0;
uint32_t * pJpegBuffer;
uint32_t decode_size = 0;
uint32_t RGB_InputImageIndex;
uint32_t RGB_InputImageSize_Bytes;
uint32_t RGB_InputImageAddress;

//decode
JPEG_YCbCrToRGB_Convert_Function pYCbCrToRGB_pConvert_Function;
/* Decode uses Hybrid DMA (IT input FIFO for compressed JPEG ~10% traffic +
 * HPDMA1 Ch13 output FIFO for uncompressed YCbCr ~90% traffic).
 * Output reuses MCU_Data_InBuffer0 (86,016 B in AXI_SRAM_UNCACHED) as a 48 KB
 * bounce buffer (zero PSRAM DMA writes, zero extra RAM). */
#define DEC_CHUNK_SIZE_OUT     ((uint32_t)(49152))
_Static_assert(DEC_CHUNK_SIZE_OUT <= ENC_CHUNK_SIZE_IN_MAX,
               "Decode output bounce buffer exceeds MCU_Data_InBuffer0");

static JPEG_Data_BufferTypeDef DE_OUT_BufferTab = {JPEG_BUFFER_EMPTY, MCU_Data_InBuffer0, 0};
static uint32_t s_dec_output_cap = 0;
static volatile uint32_t s_dec_out_resumes = 0;

__IO uint32_t Jpeg_HWDecodingEnd;
uint32_t FrameBufferAddress;
uint32_t JPEGSourceAddress;
uint32_t Input_frameSize;
__IO uint32_t Input_frameIndex;
static JPEG_ConfTypeDef       JPEG_Info;

static void jpegc_dcache_clean(const void *addr, uint32_t size)
{
    if (!addr || size == 0) return;
    uint32_t start = (uint32_t)addr & ~31u;
    uint32_t end = ((uint32_t)addr + size + 31u) & ~31u;
    SCB_CleanDCache_by_Addr((uint32_t *)start, (int32_t)(end - start));
}

/* Recover the STM32 JPEG peripheral and its HPDMA channels.
 * Note: ST HAL_JPEG_Abort() leaves hjpeg->State = HAL_JPEG_STATE_ERROR
 * whenever hjpeg->ErrorCode != HAL_JPEG_ERROR_NONE, permanently locking out
 * subsequent encodes/decodes unless ErrorCode is cleared and/or the
 * peripheral is reinitialized. */
static void jpegc_hw_recover(JPEG_HandleTypeDef *hjpeg, bool force_reinit)
{
    uint32_t prev_err = hjpeg->ErrorCode;
    hjpeg->ErrorCode = HAL_JPEG_ERROR_NONE;
    HAL_StatusTypeDef st = HAL_JPEG_Abort(hjpeg);

    if (force_reinit || prev_err != HAL_JPEG_ERROR_NONE ||
        st != HAL_OK || hjpeg->State != HAL_JPEG_STATE_READY) {
        LOG_DRV_WARN("jpegc: resetting JPEG HW (prev_err=0x%lx st=%d state=%d)",
                     (unsigned long)prev_err, (int)st, (int)hjpeg->State);
        (void)HAL_JPEG_DeInit(hjpeg);
        MX_JPEG_Init();
    }
}

/**
 * @brief Get the maximum input lines based on chroma subsampling
 * @param chroma_subsampling Chroma subsampling mode
 * @return Number of input lines (16 for 420, 8 for 422/444)
 */
static uint32_t jpegc_get_max_input_lines(uint32_t chroma_subsampling)
{
    if (chroma_subsampling == JPEG_420_SUBSAMPLING) {
        return 16;
    } else {
        /* JPEG_422_SUBSAMPLING and JPEG_444_SUBSAMPLING use 8 lines */
        return 8;
    }
}

/**
 * @brief Automatically select appropriate chroma subsampling based on resolution
 * @param width Image width
 * @param height Image height
 * @param color_space Color space
 * @return Selected chroma subsampling mode
 */
static uint32_t jpegc_auto_select_chroma_subsampling(uint32_t width, uint32_t height, uint32_t color_space)
{
    /* If not YCbCr color space, return default */
    if (color_space != JPEG_YCBCR_COLORSPACE) {
        return JPEG_420_SUBSAMPLING;
    }
    
    /* Check if resolution meets requirements for each subsampling mode */
    /* JPEG_420_SUBSAMPLING: width and height must be multiples of 16 */
    if ((width % 16 == 0) && (height % 16 == 0)) {
        return JPEG_420_SUBSAMPLING;
    }
    
    /* JPEG_422_SUBSAMPLING: width must be multiple of 16, height must be multiple of 8 */
    if ((width % 16 == 0) && (height % 8 == 0)) {
        return JPEG_422_SUBSAMPLING;
    }
    
    /* JPEG_444_SUBSAMPLING: width and height must be multiples of 8 */
    if ((width % 8 == 0) && (height % 8 == 0)) {
        return JPEG_444_SUBSAMPLING;
    }
    
    /* If resolution doesn't meet any requirement, round down to nearest valid size */
    /* For safety, use 444 which has the least strict requirements */
    LOG_DRV_WARN("Resolution %dx%d doesn't meet JPEG requirements, using JPEG_444_SUBSAMPLING", width, height);
    return JPEG_444_SUBSAMPLING;
}

static int RGB_GetInfo(JPEG_ConfTypeDef *pInfo, jpegc_t *jpegc)
{
    /* Read Images Sizes */
    pInfo->ImageWidth         = jpegc->enc_params.ImageWidth;
    pInfo->ImageHeight        = jpegc->enc_params.ImageHeight;

    /* Jpeg Encoding Setting to be set by users */
    pInfo->ChromaSubsampling  = jpegc->enc_params.ChromaSubsampling;
    pInfo->ColorSpace         = jpegc->enc_params.ColorSpace;
    pInfo->ImageQuality       = jpegc->enc_params.ImageQuality;

    /*Check if Image Sizes meets the requirements */
    if (((pInfo->ImageWidth % 8) != 0 ) || ((pInfo->ImageHeight % 8) != 0 ) || \
        (((pInfo->ImageWidth % 16) != 0 ) && (pInfo->ColorSpace == JPEG_YCBCR_COLORSPACE) && (pInfo->ChromaSubsampling != JPEG_444_SUBSAMPLING)) || \
        (((pInfo->ImageHeight % 16) != 0 ) && (pInfo->ColorSpace == JPEG_YCBCR_COLORSPACE) && (pInfo->ChromaSubsampling == JPEG_420_SUBSAMPLING)))
    {
        return -1;
    }

    return 0;
}

/*
 * @brief Calculate a safe JPEG encode output buffer size based on image parameters.
 *        This avoids using a fixed size buffer that can overflow on high resolutions
 *        or high quality settings.
 */
static uint32_t jpegc_calc_enc_buffer_size(const jpegc_params_t *params)
{
    /* Use an integer heuristic:
     * - Base bytes-per-pixel (Bpp) grows with quality:
     *   bpp_x100 in [20, 90] => 0.20 ~ 0.90 Bpp for quality 1~100
     *   (roughly matching typical JPEG output sizes from low to high quality)
     * - estimated_bytes = pixels * bpp_x100 / 100
     * - Clamp between a minimum size and a hard upper bound
     */
    uint32_t bpp_x100 = 0;
    uint64_t pixels = (uint64_t)params->ImageWidth * (uint64_t)params->ImageHeight;

    /* Clamp quality to HAL allowed range to avoid overflow in intermediate math */
    uint32_t q = params->ImageQuality;
    if (q < JPEG_IMAGE_QUALITY_MIN) {
        q = JPEG_IMAGE_QUALITY_MIN;
    } else if (q > JPEG_IMAGE_QUALITY_MAX) {
        q = JPEG_IMAGE_QUALITY_MAX;
    }

    if (q < 40) {
        // 0.10 ~ 0.30 Bpp
        bpp_x100 = 10U + (20U * q) / 40U;
    } else if (q < 80) {
        // 0.3 ~ 0.6 Bpp
        bpp_x100 = 30U + (30U * (q - 40U)) / 40U;
    } else {
        // 0.65 ~ 1.20 Bpp
        bpp_x100 = 65U + (55U * (q - 80U)) / 20U;
    }

    uint64_t estimated = pixels * (uint64_t)bpp_x100 / 100ULL;

    if (estimated < JPEG_ENCODE_OUTPUT_BUFFER_MIN_SIZE) {
        estimated = JPEG_ENCODE_OUTPUT_BUFFER_MIN_SIZE;
    }

    /* Hard upper cap: JPEG_ENCODE_OUTPUT_BUFFER_MAX_SIZE */
    if (estimated > (uint64_t)JPEG_ENCODE_OUTPUT_BUFFER_MAX_SIZE) {
        estimated = (uint64_t)JPEG_ENCODE_OUTPUT_BUFFER_MAX_SIZE;
    }

    return (uint32_t)estimated;
}

/* Finalize the encoded JPEG's tail. Two defects seen in the field:
 *  - The encoder emits EOI (FF D9) then DMA-alignment 0x00 padding, and the
 *    reported size includes the padding -> browsers choke on bytes after EOI.
 *  - The encode is cut off with the EOI's last byte (D9) missing.
 * The EOI is the last marker, so it sits in the final output chunk (within
 * ENC_CHUNK_SIZE_OUT of the end). Entropy FFs are stuffed as FF 00 (RST as
 * FF D0..D7), so FF D9 occurs only at the EOI. Scan backward from the tail,
 * bounded to the last 2 chunks: O(chunk) not O(file), and it never reaches the
 * DQT/DHT tables at the file head (which can legitimately contain FF D9 bytes). */
static void jpegc_ensure_eoi(jpegc_t *jpegc)
{
    uint8_t *buf = jpegc->enc_output_buffer;
    uint32_t sz = jpegc->enc_output_buffer_size;
    if (!buf || sz < 4) return;

    int32_t lo = (sz > (2u * ENC_CHUNK_SIZE_OUT)) ? (int32_t)(sz - 2u * ENC_CHUNK_SIZE_OUT) : 0;
    int32_t i = (int32_t)sz - 2;
    while (i >= lo) {
        if (buf[i] == 0xFF && buf[i + 1] == 0xD9) break;
        i--;
    }
    if (i >= lo) {
        uint32_t clean = (uint32_t)i + 2;
        if (clean < sz) {
            /* EOI present but followed by DMA-alignment 0x00 padding — trim it.
             * Common/expected, so no log. */
            jpegc->enc_output_buffer_size = clean;
        }
        return;
    }

    /* No EOI in the tail: encode was cut off (e.g. the EOI's D9 dropped). Drop
     * any trailing 0xFF (the half-written EOI's FF) and append a clean FF D9. */
    uint32_t end = sz;
    while (end > 0 && buf[end - 1] == 0xFF) end--;
    if ((uint64_t)end + 2 > (uint64_t)jpegc->enc_output_buffer_capacity) {
        LOG_DRV_ERROR("jpegc: no EOI and no capacity to append (sz=%lu cap=%lu)\r\n",
                      (unsigned long)sz, (unsigned long)jpegc->enc_output_buffer_capacity);
        return;
    }
    buf[end]     = 0xFF;
    buf[end + 1] = 0xD9;
    jpegc->enc_output_buffer_size = end + 2;
    LOG_DRV_WARN("jpegc: appended missing EOI (size %lu -> %lu)\r\n",
                 (unsigned long)sz, (unsigned long)(end + 2));
}


/**
  * @brief  Encode_DMA
  * @param hjpeg: JPEG handle pointer
  * @param  FileName    : jpg file path for decode.
  * @param  DestAddress : ARGB destination Frame Buffer Address.
  * @retval None
  */
static int JPEG_Encode_DMA(JPEG_HandleTypeDef *hjpeg, jpegc_t *jpegc)
{
    pJpegBuffer = (uint32_t *)jpegc->enc_output_buffer;
    uint32_t DataBufferSize = 0;
    jpegc->enc_output_buffer_size = 0;
    /* Reset all Global variables */
    MCU_TotalNb                = 0;
    MCU_BlockIndex             = 0;
    Jpeg_HWEncodingEnd         = 0;
    Output_Is_Paused           = 0;
    Input_Is_Paused            = 0;

    /* Get RGB Info */
    if(RGB_GetInfo(&Conf, jpegc) != 0) return -1;

    JPEG_GetEncodeColorConvertFunc(&Conf, &pRGBToYCbCr_Convert_Function, &MCU_TotalNb);

    /* Clear Output Buffer */
    Jpeg_OUT_BufferTab.DataBufferSize = 0;
    Jpeg_OUT_BufferTab.State = JPEG_BUFFER_EMPTY;

    /* Fill input Buffers */
    RGB_InputImageIndex = 0;
    RGB_InputImageAddress = (uint32_t)jpegc->enc_input_buffer;
    RGB_InputImageSize_Bytes = Conf.ImageWidth * Conf.ImageHeight * BYTES_PER_PIXEL;
    /* Get max input lines based on chroma subsampling */
    uint32_t max_input_lines = jpegc_get_max_input_lines(Conf.ChromaSubsampling);
    DataBufferSize= Conf.ImageWidth * max_input_lines * BYTES_PER_PIXEL;
    if(RGB_InputImageIndex < RGB_InputImageSize_Bytes)
    {
        /* Pre-Processing */
        MCU_BlockIndex += pRGBToYCbCr_Convert_Function((uint8_t *)(RGB_InputImageAddress + RGB_InputImageIndex), Jpeg_IN_BufferTab.DataBuffer, 0, DataBufferSize,(uint32_t*)(&Jpeg_IN_BufferTab.DataBufferSize));
        Jpeg_IN_BufferTab.State = JPEG_BUFFER_FULL;

        RGB_InputImageIndex += DataBufferSize;
    }

    /* Fill Encoding Params */
    if (HAL_JPEG_ConfigEncoding(hjpeg, &Conf) != HAL_OK) {
        LOG_DRV_ERROR("jpegc: HAL_JPEG_ConfigEncoding failed (state=%d err=0x%lx)",
                      (int)hjpeg->State, (unsigned long)hjpeg->ErrorCode);
        return -1;
    }

    /* Start JPEG encoding with DMA method */
    if (HAL_JPEG_Encode_DMA(hjpeg, Jpeg_IN_BufferTab.DataBuffer, Jpeg_IN_BufferTab.DataBufferSize,
                            Jpeg_OUT_BufferTab.DataBuffer, ENC_CHUNK_SIZE_OUT) != HAL_OK) {
        LOG_DRV_ERROR("jpegc: HAL_JPEG_Encode_DMA failed (state=%d err=0x%lx)",
                      (int)hjpeg->State, (unsigned long)hjpeg->ErrorCode);
        return -1;
    }

    return 0;
}


/**
  * @brief JPEG Output Data BackGround processing .
  * @param hjpeg: JPEG handle pointer
  * @retval 1 : if JPEG processing has finiched, 0 : if JPEG processing still ongoing
  */
static uint32_t JPEG_EncodeOutputHandler(JPEG_HandleTypeDef *hjpeg)
{

    if(Jpeg_OUT_BufferTab.State == JPEG_BUFFER_FULL)
    {
        /* Check remaining capacity to avoid overflowing the user buffer */
        uint32_t remaining = 0;
        if (g_jpegc.enc_output_buffer_capacity > g_jpegc.enc_output_buffer_size) {
            remaining = g_jpegc.enc_output_buffer_capacity - g_jpegc.enc_output_buffer_size;
        }

        uint32_t copy_size = Jpeg_OUT_BufferTab.DataBufferSize;

        if (copy_size > remaining) {
            /* Truncate to available space and stop the encoding to prevent overflow */
            copy_size = remaining;
            if (copy_size > 0) {
                memcpy(pJpegBuffer, Jpeg_OUT_BufferTab.DataBuffer, copy_size);
                pJpegBuffer += copy_size / 4;
                g_jpegc.enc_output_buffer_size += copy_size;
            }
            LOG_DRV_ERROR("jpegc encode output buffer overflow: required %lu bytes, capacity %lu bytes\r\n",
                          (unsigned long)(g_jpegc.enc_output_buffer_size + Jpeg_OUT_BufferTab.DataBufferSize),
                          (unsigned long)g_jpegc.enc_output_buffer_capacity);
            /* Safely stop JPEG HW/DMA to avoid further writes */
            HAL_JPEG_Abort(hjpeg);
            
            Jpeg_HWEncodingEnd = 1;
            Jpeg_OUT_BufferTab.State = JPEG_BUFFER_EMPTY;
            Jpeg_OUT_BufferTab.DataBufferSize = 0;
            return 1;
        }

        /* Copy encoded chunk from Jpeg_OUT_BufferTab to JpegBuffer */
        memcpy(pJpegBuffer, Jpeg_OUT_BufferTab.DataBuffer ,copy_size);
        pJpegBuffer += copy_size / 4;
        g_jpegc.enc_output_buffer_size += copy_size;
        Jpeg_OUT_BufferTab.State = JPEG_BUFFER_EMPTY;
        Jpeg_OUT_BufferTab.DataBufferSize = 0;
        if(Jpeg_HWEncodingEnd != 0)
        {
            return 1;
        }
        else if((Output_Is_Paused == 1) && (Jpeg_OUT_BufferTab.State == JPEG_BUFFER_EMPTY))
        {
            Output_Is_Paused = 0;
            HAL_JPEG_Resume(hjpeg, JPEG_PAUSE_RESUME_OUTPUT);
        }
    }

    return 0;
}



/**
  * @brief JPEG Input Data BackGround Preprocessing .
  * @param hjpeg: JPEG handle pointer
  * @retval None
  */
static void JPEG_EncodeInputHandler(JPEG_HandleTypeDef *hjpeg)
{
    /* Get max input lines based on chroma subsampling */
    uint32_t max_input_lines = jpegc_get_max_input_lines(Conf.ChromaSubsampling);
    uint32_t DataBufferSize = Conf.ImageWidth * max_input_lines * BYTES_PER_PIXEL;

    if((Jpeg_IN_BufferTab.State == JPEG_BUFFER_EMPTY) && (MCU_BlockIndex <= MCU_TotalNb))
    {
        /* Read and reorder lines from RGB input and fill data buffer */
        if(RGB_InputImageIndex < RGB_InputImageSize_Bytes)
        {
            /* Pre-Processing */
            MCU_BlockIndex += pRGBToYCbCr_Convert_Function((uint8_t *)(RGB_InputImageAddress + RGB_InputImageIndex), Jpeg_IN_BufferTab.DataBuffer, 0, DataBufferSize, (uint32_t*)(&Jpeg_IN_BufferTab.DataBufferSize));
            Jpeg_IN_BufferTab.State = JPEG_BUFFER_FULL;
            RGB_InputImageIndex += DataBufferSize;

            if(Input_Is_Paused == 1)
            {
                Input_Is_Paused = 0;
                HAL_JPEG_ConfigInputBuffer(hjpeg,Jpeg_IN_BufferTab.DataBuffer, Jpeg_IN_BufferTab.DataBufferSize);
                HAL_JPEG_Resume(hjpeg, JPEG_PAUSE_RESUME_INPUT);
            }
        }
        else
        {
            MCU_BlockIndex++;
        }
    }
}

/**
  * @brief  Decode_DMA
  * @param hjpeg: JPEG handle pointer
  * @param  FrameSourceAddress    : video buffer address.
  * @param  DestAddress : YCbCr destination Frame Buffer Address.
  * @retval None
  */
static int JPEG_Decode_DMA(JPEG_HandleTypeDef *hjpeg, jpegc_t *jpegc)
{
    if (jpegc->dec_input_buffer_size == 0) {
        return -1;
    }
    JPEGSourceAddress  = (uint32_t)jpegc->dec_input_buffer;
    FrameBufferAddress = (uint32_t)jpegc->dec_output_buffer;
    Input_frameIndex   = 0;
    Input_frameSize    = jpegc->dec_input_buffer_size;
    Jpeg_HWDecodingEnd = 0;
    decode_size        = 0;
    Output_Is_Paused   = 0;
    Input_Is_Paused    = 0;
    MCU_TotalNb        = 0;
    MCU_BlockIndex     = 0;
    s_dec_out_resumes  = 0;
    s_dec_output_cap   = (uint32_t)jpegc->dec_params.ImageWidth *
                         jpegc->dec_params.ImageHeight *
                         JPEG_BYTES_PER_PIXEL(jpegc->dec_params.ChromaSubsampling);

    DE_OUT_BufferTab.DataBufferSize = 0;
    DE_OUT_BufferTab.State          = JPEG_BUFFER_EMPTY;

    LOG_DRV_DEBUG("HAL_JPEG_Decode_HybridDMA inAddr 0x%x, outAddr 0x%x, Input_frameSize:%d\r\n",
                  JPEGSourceAddress, FrameBufferAddress, Input_frameSize);

    if (HAL_JPEG_Decode_HybridDMA(hjpeg,
                                  jpegc->dec_input_buffer,
                                  Input_frameSize,
                                  DE_OUT_BufferTab.DataBuffer,
                                  DEC_CHUNK_SIZE_OUT) != HAL_OK) {
        LOG_DRV_ERROR("jpegc: HAL_JPEG_Decode_HybridDMA failed (state=%d err=0x%lx len=%lu)",
                      (int)hjpeg->State, (unsigned long)hjpeg->ErrorCode,
                      (unsigned long)Input_frameSize);
        return -1;
    }
    return 0;
}

static uint32_t JPEG_DecodeOutputHandler(JPEG_HandleTypeDef *hjpeg)
{
    while (DE_OUT_BufferTab.State == JPEG_BUFFER_FULL) {
        uint32_t copy_size = DE_OUT_BufferTab.DataBufferSize;
        if (decode_size < s_dec_output_cap) {
            uint32_t rem = s_dec_output_cap - decode_size;
            if (copy_size > rem) {
                copy_size = rem;
            }
            if (copy_size > 0) {
                memcpy((uint8_t *)(FrameBufferAddress + decode_size),
                       DE_OUT_BufferTab.DataBuffer,
                       copy_size);
                decode_size += copy_size;
            }
        }
        DE_OUT_BufferTab.State = JPEG_BUFFER_EMPTY;
        DE_OUT_BufferTab.DataBufferSize = 0;

        if (Jpeg_HWDecodingEnd != 0) {
            return 1;
        }
        if (Output_Is_Paused == 1) {
            uint32_t primask = __get_PRIMASK();
            __disable_irq();
            Output_Is_Paused = 0;
            s_dec_out_resumes++;
            HAL_JPEG_Resume(hjpeg, JPEG_PAUSE_RESUME_OUTPUT);
            __set_PRIMASK(primask);
        }
    }

    if (Jpeg_HWDecodingEnd != 0) {
        return 1;
    }
    return 0;
}
/**
  * @brief JPEG Get Data callback
  * @param hjpeg: JPEG handle pointer
  * @param NbData: Number of encoded (consumed) bytes from input buffer
  * @retval None
  */
void HAL_JPEG_GetDataCallback(JPEG_HandleTypeDef *hjpeg, uint32_t NbData)
{
    if(g_jpegc.mode == JPEG_MODE_ENC){
        if(NbData == Jpeg_IN_BufferTab.DataBufferSize){
            Jpeg_IN_BufferTab.State = JPEG_BUFFER_EMPTY;
            Jpeg_IN_BufferTab.DataBufferSize = 0;

            HAL_JPEG_Pause(hjpeg, JPEG_PAUSE_RESUME_INPUT);
            Input_Is_Paused = 1;
            if (g_jpegc.evt_id) {
                osEventFlagsSet(g_jpegc.evt_id, JPEGC_EVT_ENC_IN_EMPTY);
            }
        }else{
            HAL_JPEG_ConfigInputBuffer(hjpeg,Jpeg_IN_BufferTab.DataBuffer + NbData, Jpeg_IN_BufferTab.DataBufferSize - NbData);
        }
    }else if(g_jpegc.mode == JPEG_MODE_DEC){
        /* Hybrid DMA: entire input buffer was passed upfront to HAL_JPEG_Decode_HybridDMA */
        Input_frameIndex += NbData;
        HAL_JPEG_ConfigInputBuffer(hjpeg, NULL, 0);
    }
}

/**
  * @brief JPEG Data Ready callback
  * @param hjpeg: JPEG handle pointer
  * @param pDataOut: pointer to the output data buffer
  * @param OutDataLength: length of output buffer in bytes
  * @retval None
  */
void HAL_JPEG_DataReadyCallback (JPEG_HandleTypeDef *hjpeg, uint8_t *pDataOut, uint32_t OutDataLength)
{
    if(g_jpegc.mode == JPEG_MODE_ENC){

        Jpeg_OUT_BufferTab.State = JPEG_BUFFER_FULL;
        Jpeg_OUT_BufferTab.DataBufferSize = OutDataLength;

        HAL_JPEG_ConfigOutputBuffer(hjpeg, Jpeg_OUT_BufferTab.DataBuffer, ENC_CHUNK_SIZE_OUT);
        HAL_JPEG_Pause(hjpeg, JPEG_PAUSE_RESUME_OUTPUT);
        Output_Is_Paused = 1;
        if (g_jpegc.evt_id) {
            osEventFlagsSet(g_jpegc.evt_id, JPEGC_EVT_ENC_OUT_FULL);
        }
    }else if(g_jpegc.mode == JPEG_MODE_DEC){
        DE_OUT_BufferTab.State = JPEG_BUFFER_FULL;
        DE_OUT_BufferTab.DataBufferSize = OutDataLength;

        HAL_JPEG_ConfigOutputBuffer(hjpeg, DE_OUT_BufferTab.DataBuffer, DEC_CHUNK_SIZE_OUT);
        HAL_JPEG_Pause(hjpeg, JPEG_PAUSE_RESUME_OUTPUT);
        Output_Is_Paused = 1;
        if (g_jpegc.evt_id) {
            osEventFlagsSet(g_jpegc.evt_id, JPEGC_EVT_DEC_OUT_FULL);
        }
    }

}

/**
  * @brief  JPEG Info ready callback
  * @param hjpeg: JPEG handle pointer
  * @param pInfo: JPEG Info Struct pointer
  * @retval None
  */
void HAL_JPEG_InfoReadyCallback(JPEG_HandleTypeDef *hjpeg, JPEG_ConfTypeDef *pInfo)
{
    if(g_jpegc.mode == JPEG_MODE_DEC){
        if(JPEG_GetDecodeColorConvertFunc(pInfo, &pYCbCrToRGB_pConvert_Function, &MCU_TotalNb) != HAL_OK)
        {
            Error_Handler();
        }
        if(pInfo->ImageHeight != g_jpegc.dec_params.ImageHeight || pInfo->ImageWidth != g_jpegc.dec_params.ImageWidth){
            HAL_JPEG_Abort(hjpeg);
            g_jpegc.dec_info.ColorSpace = pInfo->ColorSpace;
            g_jpegc.dec_info.ImageWidth = pInfo->ImageWidth;
            g_jpegc.dec_info.ImageHeight = pInfo->ImageHeight;
            g_jpegc.dec_info.ImageQuality = pInfo->ImageQuality;
            g_jpegc.dec_info.ChromaSubsampling = pInfo->ChromaSubsampling;
            g_jpegc.mode = JPEG_MODE_ERROR;
            osSemaphoreRelease(g_jpegc.sem_dec);
        }
        
    }
}

/*
  * @brief JPEG Decode complete callback
  * @param hjpeg: JPEG handle pointer
  * @retval None
  */
void HAL_JPEG_EncodeCpltCallback(JPEG_HandleTypeDef *hjpeg)
{
    Jpeg_HWEncodingEnd = 1;
    if (g_jpegc.evt_id) {
        osEventFlagsSet(g_jpegc.evt_id, JPEGC_EVT_ENC_DONE);
    }
}

/**
  * @brief  JPEG Decode complete callback
  * @param hjpeg: JPEG handle pointer
  * @retval None
  */
void HAL_JPEG_DecodeCpltCallback(JPEG_HandleTypeDef *hjpeg)
{
    Jpeg_HWDecodingEnd = 1;
    if (g_jpegc.evt_id) {
        osEventFlagsSet(g_jpegc.evt_id, JPEGC_EVT_DEC_DONE);
    }
}

/**
  * @brief  JPEG Error callback
  * @param hjpeg: JPEG handle pointer
  * @retval None
  */
void HAL_JPEG_ErrorCallback(JPEG_HandleTypeDef *hjpeg)
{
    printf("JPEG ErrorCallback err=0x%lx state=%d mode=%d\r\n",
           hjpeg ? (unsigned long)hjpeg->ErrorCode : 0UL,
           hjpeg ? (int)hjpeg->State : -1,
           (int)g_jpegc.mode);
    if (g_jpegc.evt_id) {
        osEventFlagsSet(g_jpegc.evt_id, JPEGC_EVT_ERROR);
    }
}

void jpegc_lock(void)
{
    osMutexAcquire(g_jpegc.mtx_id, osWaitForever);
}

void jpegc_unlock(void)
{
    osMutexRelease(g_jpegc.mtx_id);
}

void jpegc_session_lock(void)
{
    if (g_jpegc.op_mtx_id != NULL) {
        osMutexAcquire(g_jpegc.op_mtx_id, osWaitForever);
    }
}

void jpegc_session_unlock(void)
{
    if (g_jpegc.op_mtx_id != NULL) {
        osMutexRelease(g_jpegc.op_mtx_id);
    }
}

static void jpegcProcess(void *argument)
{
    jpegc_t *jpegc = (jpegc_t *)argument;
    LOG_DRV_INFO("jpegcProcess start \r\n");
    uint32_t encode_processing_end = 0;
    uint32_t decode_processing_end = 0;
    jpegc->mode = JPEG_MODE_IDLE;
    jpegc->is_init = true;
    while (jpegc->is_init) {
        /* Wait until something meaningful happens (callbacks set event flags). */
        jpegc_mode_e mode_snapshot;
        osMutexAcquire(jpegc->mtx_id, osWaitForever);
        mode_snapshot = jpegc->mode;
        osMutexRelease(jpegc->mtx_id);

        if (mode_snapshot == JPEG_MODE_IDLE) {
            (void)osEventFlagsWait(jpegc->evt_id,
                                   JPEGC_EVT_KICK,
                                   osFlagsWaitAny,
                                   osWaitForever);
            continue;
        }

        uint32_t wait_mask = 0;
        if (mode_snapshot == JPEG_MODE_ENC) {
            wait_mask = JPEGC_EVT_KICK | JPEGC_EVT_ENC_IN_EMPTY | JPEGC_EVT_ENC_OUT_FULL | JPEGC_EVT_ENC_DONE | JPEGC_EVT_ERROR;
        } else if (mode_snapshot == JPEG_MODE_DEC) {
            wait_mask = JPEGC_EVT_KICK | JPEGC_EVT_DEC_OUT_FULL | JPEGC_EVT_DEC_DONE | JPEGC_EVT_ERROR;
        } else {
            wait_mask = JPEGC_EVT_KICK | JPEGC_EVT_ERROR;
        }

        uint32_t evt = osEventFlagsWait(jpegc->evt_id, wait_mask, osFlagsWaitAny, 200);

        osMutexAcquire(jpegc->mtx_id, osWaitForever);
        if (!(evt & osFlagsError) && (evt & JPEGC_EVT_ERROR)) {
            jpegc_mode_e failed_mode = jpegc->mode;
            LOG_DRV_ERROR("jpegc: HW error in mode=%d (err=0x%lx state=%d), recovering",
                          (int)failed_mode, (unsigned long)hjpeg.ErrorCode, (int)hjpeg.State);
            jpegc_hw_recover(&hjpeg, true);
            if (jpegc->evt_id) {
                (void)osEventFlagsClear(jpegc->evt_id, JPEGC_EVT_ERROR);
            }
            jpegc->mode = JPEG_MODE_ERROR;
            if (failed_mode == JPEG_MODE_ENC) {
                osSemaphoreRelease(jpegc->sem_enc);
            } else if (failed_mode == JPEG_MODE_DEC) {
                osSemaphoreRelease(jpegc->sem_dec);
            }
        } else if(jpegc->mode == JPEG_MODE_ENC){
            /* Service pending input/output once we're woken up */
            JPEG_EncodeInputHandler(&hjpeg);
            encode_processing_end = JPEG_EncodeOutputHandler(&hjpeg);
            if(encode_processing_end == 1){
                jpegc->mode = JPEG_MODE_ENC_COMPLETE;
                osSemaphoreRelease(jpegc->sem_enc);
            }
        }else if(jpegc->mode == JPEG_MODE_DEC){
            decode_processing_end = JPEG_DecodeOutputHandler(&hjpeg);
            if(decode_processing_end == 1){
                jpegc->mode = JPEG_MODE_DEC_COMPLETE;
                HAL_JPEG_GetInfo(&hjpeg, &JPEG_Info);
                jpegc->dec_info.ColorSpace = JPEG_Info.ColorSpace;
                jpegc->dec_info.ImageWidth = JPEG_Info.ImageWidth;
                jpegc->dec_info.ImageHeight = JPEG_Info.ImageHeight;
                jpegc->dec_info.ImageQuality = JPEG_Info.ImageQuality;
                jpegc->dec_info.ChromaSubsampling = JPEG_Info.ChromaSubsampling;

                jpegc->dec_output_buffer_size = (uint32_t)jpegc->dec_info.ImageWidth * jpegc->dec_info.ImageHeight * JPEG_BYTES_PER_PIXEL(jpegc->dec_info.ChromaSubsampling);
                LOG_DRV_DEBUG("jepgc_decode size:%d, width:%d, height:%d, Quality:%d, Subsampling:%d\r\n",decode_size, jpegc->dec_info.ImageWidth, jpegc->dec_info.ImageHeight, jpegc->dec_info.ImageQuality, jpegc->dec_info.ChromaSubsampling);
                osSemaphoreRelease(g_jpegc.sem_dec);
            }
        }
        osMutexRelease(jpegc->mtx_id);
    }
    LOG_DRV_ERROR("jpegcProcess exit \r\n");
    jpegc->jpegc_processId = NULL;
    osThreadExit();
}
static int jpegc_start(void *priv)
{
    return AICAM_OK;
}

static int jpegc_stop(void *priv)
{
    return AICAM_OK;
}
static int jpegc_ioctl(void *priv, unsigned int cmd, unsigned char* ubuf, unsigned long arg)
{
    jpegc_t *jpegc = (jpegc_t *)priv;
    JPEGC_CMD_E jpegc_cmd = (JPEGC_CMD_E)cmd;
    int ret = AICAM_OK;
    if(!jpegc->is_init)
        return AICAM_ERROR;
    // LOG_DRV_DEBUG("jpegc_ioctl cmd: 0x%x \r\n", jpegc_cmd);
    osMutexAcquire(jpegc->mtx_id, osWaitForever);
    switch (jpegc_cmd)
    {
        case JPEGC_CMD_GET_STATE:
            *ubuf = jpegc->mode;
            ret = AICAM_OK;
            break;

        case JPEGC_CMD_SET_ENC_PARAM:
            if(arg != sizeof(jpegc_params_t)){
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            memcpy(&jpegc->enc_params, ubuf, sizeof(jpegc_params_t));
            
            /* Automatically adjust chroma subsampling if current setting doesn't meet resolution requirements */
            uint32_t original_chroma = jpegc->enc_params.ChromaSubsampling;
            uint32_t auto_chroma = jpegc_auto_select_chroma_subsampling(
                jpegc->enc_params.ImageWidth,
                jpegc->enc_params.ImageHeight,
                jpegc->enc_params.ColorSpace
            );
            
            /* Check if original chroma subsampling is valid */
            JPEG_ConfTypeDef test_conf;
            test_conf.ImageWidth = jpegc->enc_params.ImageWidth;
            test_conf.ImageHeight = jpegc->enc_params.ImageHeight;
            test_conf.ChromaSubsampling = jpegc->enc_params.ChromaSubsampling;
            test_conf.ColorSpace = jpegc->enc_params.ColorSpace;
            
            int is_valid = (((test_conf.ImageWidth % 8) == 0) && ((test_conf.ImageHeight % 8) == 0) && \
                (((test_conf.ImageWidth % 16) == 0) || (test_conf.ColorSpace != JPEG_YCBCR_COLORSPACE) || (test_conf.ChromaSubsampling == JPEG_444_SUBSAMPLING)) && \
                (((test_conf.ImageHeight % 16) == 0) || (test_conf.ColorSpace != JPEG_YCBCR_COLORSPACE) || (test_conf.ChromaSubsampling != JPEG_420_SUBSAMPLING)));
            
            if (!is_valid) {
                /* Original chroma subsampling doesn't meet requirements, use auto-selected one */
                jpegc->enc_params.ChromaSubsampling = auto_chroma;
                LOG_DRV_WARN("Chroma subsampling %d doesn't meet resolution %dx%d requirements, auto-adjusted to %d",
                           original_chroma, jpegc->enc_params.ImageWidth, jpegc->enc_params.ImageHeight, auto_chroma);
            }
            
            /* Allocate encode output buffer. Always allocate a new buffer:
             * if the previous encode's buffer was handed out by
             * OUTPUT_ENC_BUFFER (and not UNSHAREd), the caller still holds
             * that pointer. Dropping our reference without freeing avoids
             * both a dangling pointer (if we freed) and buffer aliasing (if
             * we reused). Caller frees via RETURN_ENC_BUFFER or
             * FREE_ENC_BUFFER. */
            uint32_t required_size = jpegc_calc_enc_buffer_size(&jpegc->enc_params);

            /* Drop jpegc's reference to the previous encode output buffer.
             * If OUTPUT_ENC_BUFFER never handed it to a caller, jpegc is
             * still the sole owner — free it instead of orphaning it
             * (a capture that fails between SET_ENC_PARAM and OUTPUT used
             * to leak one output buffer per attempt). */
            if (jpegc->enc_output_buffer != NULL) {
                if (!jpegc->enc_output_buffer_handed_out) {
                    hal_mem_free(jpegc->enc_output_buffer);
                }
                jpegc->enc_output_buffer = NULL;
                jpegc->enc_output_buffer_size = 0;
                jpegc->enc_output_buffer_capacity = 0;
                jpegc->enc_output_buffer_handed_out = false;
            }

            jpegc->enc_output_buffer = (unsigned char *)hal_mem_alloc_aligned(required_size, 32, MEM_LARGE);
            jpegc->enc_output_buffer_capacity = (jpegc->enc_output_buffer != NULL) ? required_size : 0;
            if(jpegc->enc_output_buffer == NULL){
                ret = AICAM_ERROR_NO_MEMORY;
                break;
            }
            ret = AICAM_OK;
            break;
        
        case JPEGC_CMD_GET_ENC_PARAM:
            if(arg != sizeof(jpegc_params_t)){
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            memcpy(ubuf, &jpegc->enc_params, sizeof(jpegc_params_t));
            ret = AICAM_OK;
            break;

        case JPEGC_CMD_SET_DEC_PARAM:
            if(arg != sizeof(jpegc_params_t)){
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            memcpy(&jpegc->dec_params, ubuf, sizeof(jpegc_params_t));

            if (((jpegc->dec_params.ImageWidth % 8) != 0 ) || ((jpegc->dec_params.ImageHeight % 8) != 0 ) || \
                (((jpegc->dec_params.ImageWidth % 16) != 0 ) && (jpegc->dec_params.ColorSpace == JPEG_YCBCR_COLORSPACE) && (jpegc->dec_params.ChromaSubsampling != JPEG_444_SUBSAMPLING)) || \
                (((jpegc->dec_params.ImageHeight % 16) != 0 ) && (jpegc->dec_params.ColorSpace == JPEG_YCBCR_COLORSPACE) && (jpegc->dec_params.ChromaSubsampling == JPEG_420_SUBSAMPLING))){
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            if(jpegc->dec_output_buffer != NULL){
                hal_mem_free(jpegc->dec_output_buffer);
                jpegc->dec_output_buffer = NULL;
            }
            jpegc->dec_output_buffer = (unsigned char *)hal_mem_alloc_aligned(jpegc->dec_params.ImageWidth * jpegc->dec_params.ImageHeight * JPEG_BYTES_PER_PIXEL(jpegc->dec_params.ChromaSubsampling), 32, MEM_LARGE);
            LOG_DRV_DEBUG("jpegc dec output buffer addr:0x%x, size:%d \r\n", jpegc->dec_output_buffer, (uint32_t)(jpegc->dec_params.ImageWidth * jpegc->dec_params.ImageHeight * JPEG_BYTES_PER_PIXEL(jpegc->dec_params.ChromaSubsampling)));
            if(jpegc->dec_output_buffer == NULL){
                ret = AICAM_ERROR_NO_MEMORY;
                break;
            }
            ret = AICAM_OK; 
            break;
        case JPEGC_CMD_GET_DEC_INFO:
            if(arg != sizeof(jpegc_params_t)){
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            memcpy(ubuf, &jpegc->dec_info, sizeof(jpegc_params_t));
            ret = AICAM_OK;
            break;
        
        case JPEGC_CMD_INPUT_ENC_BUFFER:
            if(jpegc->mode != JPEG_MODE_IDLE || ubuf == NULL || (uint32_t)ubuf % 32 != 0 || jpegc->enc_output_buffer == NULL){
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            jpegc_hw_recover(&hjpeg, false);
            (void)osSemaphoreAcquire(jpegc->sem_enc, 0);
            if (jpegc->evt_id) {
                (void)osEventFlagsClear(jpegc->evt_id,
                    JPEGC_EVT_ENC_IN_EMPTY | JPEGC_EVT_ENC_OUT_FULL | JPEGC_EVT_ENC_DONE | JPEGC_EVT_ERROR);
            }
            jpegc->enc_input_buffer = ubuf;
            jpegc->mode = JPEG_MODE_ENC;
            if(JPEG_Encode_DMA(&hjpeg, jpegc) != 0){
                jpegc->mode = JPEG_MODE_IDLE;
                jpegc_hw_recover(&hjpeg, true);
                (void)osSemaphoreAcquire(jpegc->sem_enc, 0);
                if (jpegc->evt_id) {
                    (void)osEventFlagsClear(jpegc->evt_id,
                        JPEGC_EVT_ENC_IN_EMPTY | JPEGC_EVT_ENC_OUT_FULL | JPEGC_EVT_ENC_DONE | JPEGC_EVT_ERROR);
                }
                jpegc->mode = JPEG_MODE_ENC;
                if(JPEG_Encode_DMA(&hjpeg, jpegc) != 0){
                    jpegc->mode = JPEG_MODE_IDLE;
                    ret = AICAM_ERROR;
                    break;
                }
            }
            if (jpegc->evt_id) {
                osEventFlagsSet(jpegc->evt_id, JPEGC_EVT_KICK);
            }
            ret = AICAM_OK;
            break;

        case JPEGC_CMD_OUTPUT_ENC_BUFFER:
            if(jpegc->mode == JPEG_MODE_ENC_COMPLETE){
                jpegc_ensure_eoi(jpegc);
                *((unsigned char **)ubuf) = jpegc->enc_output_buffer;
                jpegc->enc_output_buffer_handed_out = true;
                ret = jpegc->enc_output_buffer_size;
                jpegc->mode = JPEG_MODE_IDLE;
                break;
            }

            if(jpegc->mode != JPEG_MODE_ENC){
                if (jpegc->mode == JPEG_MODE_ERROR) {
                    jpegc_hw_recover(&hjpeg, true);
                    jpegc->mode = JPEG_MODE_IDLE;
                }
                ret = AICAM_ERROR;
                break;
            }

            osMutexRelease(jpegc->mtx_id);
            if (osSemaphoreAcquire(jpegc->sem_enc, 10000) == osOK){
                osMutexAcquire(jpegc->mtx_id, osWaitForever);
                if(jpegc->mode == JPEG_MODE_ENC_COMPLETE){
                    jpegc_ensure_eoi(jpegc);
                    *((unsigned char **)ubuf) = jpegc->enc_output_buffer;
                    jpegc->enc_output_buffer_handed_out = true;
                    ret = jpegc->enc_output_buffer_size;
                }else{
                    jpegc_hw_recover(&hjpeg, true);
                    ret = AICAM_ERROR_TIMEOUT;
                }
            }else{
                osMutexAcquire(jpegc->mtx_id, osWaitForever);
                LOG_DRV_ERROR("jpegc: encode timeout (state=%d err=0x%lx sr=0x%lx mcu=%lu/%lu out=%lu in_p=%lu out_p=%lu end=%lu), resetting HW",
                              (int)hjpeg.State, (unsigned long)hjpeg.ErrorCode,
                              (unsigned long)hjpeg.Instance->SR,
                              (unsigned long)MCU_BlockIndex, (unsigned long)MCU_TotalNb,
                              (unsigned long)jpegc->enc_output_buffer_size,
                              (unsigned long)Input_Is_Paused, (unsigned long)Output_Is_Paused,
                              (unsigned long)Jpeg_HWEncodingEnd);
                jpegc_hw_recover(&hjpeg, true);
                ret = AICAM_ERROR_BUSY;
            }
            jpegc->mode = JPEG_MODE_IDLE;
            break;

        case JPEGC_CMD_INPUT_DEC_BUFFER:
            if(jpegc->mode != JPEG_MODE_IDLE || ubuf == NULL || jpegc->dec_output_buffer == NULL){
                ret = AICAM_ERROR_INVALID_PARAM;
                break;
            }
            jpegc_hw_recover(&hjpeg, false);
            (void)osSemaphoreAcquire(jpegc->sem_dec, 0);
            if (jpegc->evt_id) {
                (void)osEventFlagsClear(jpegc->evt_id,
                    JPEGC_EVT_DEC_OUT_FULL | JPEGC_EVT_DEC_DONE | JPEGC_EVT_ERROR);
            }
            jpegc->dec_input_buffer = ubuf;
            jpegc->dec_input_buffer_size = arg;
            jpegc->mode = JPEG_MODE_DEC;
            if(JPEG_Decode_DMA(&hjpeg, jpegc) != 0){
                jpegc->mode = JPEG_MODE_IDLE;
                jpegc_hw_recover(&hjpeg, true);
                (void)osSemaphoreAcquire(jpegc->sem_dec, 0);
                if (jpegc->evt_id) {
                    (void)osEventFlagsClear(jpegc->evt_id,
                        JPEGC_EVT_DEC_OUT_FULL | JPEGC_EVT_DEC_DONE | JPEGC_EVT_ERROR);
                }
                jpegc->mode = JPEG_MODE_DEC;
                if(JPEG_Decode_DMA(&hjpeg, jpegc) != 0){
                    jpegc->mode = JPEG_MODE_IDLE;
                    ret = AICAM_ERROR;
                    break;
                }
            }
            if (jpegc->evt_id) {
                osEventFlagsSet(jpegc->evt_id, JPEGC_EVT_KICK);
            }
            ret = AICAM_OK;
            break;

        case JPEGC_CMD_OUTPUT_DEC_BUFFER:
            if(jpegc->mode == JPEG_MODE_DEC_COMPLETE){
                jpegc_dcache_clean(jpegc->dec_output_buffer, jpegc->dec_output_buffer_size);
                *((unsigned char **)ubuf) = jpegc->dec_output_buffer;
                ret = jpegc->dec_output_buffer_size;
                jpegc->mode = JPEG_MODE_IDLE;
                break;
            }
            if(jpegc->mode == JPEG_MODE_ERROR){
                jpegc_hw_recover(&hjpeg, true);
                jpegc->mode = JPEG_MODE_IDLE;
                ret = AICAM_ERROR_INVALID_DATA;
                break;
            }
            osMutexRelease(jpegc->mtx_id);
            if (osSemaphoreAcquire(jpegc->sem_dec, 15000) == osOK){
                osMutexAcquire(jpegc->mtx_id, osWaitForever);
                if(jpegc->mode == JPEG_MODE_DEC_COMPLETE){
                    jpegc_dcache_clean(jpegc->dec_output_buffer, jpegc->dec_output_buffer_size);
                    *((unsigned char **)ubuf) = jpegc->dec_output_buffer;
                    ret = jpegc->dec_output_buffer_size;
                }else if(jpegc->mode == JPEG_MODE_ERROR){
                    LOG_DRV_DEBUG("jpegc decode data error\r\n");
                    LOG_DRV_DEBUG("parse param width:%d, height:%d, Quality:%d, Subsampling:%d\r\n",jpegc->dec_info.ImageWidth, jpegc->dec_info.ImageHeight, jpegc->dec_info.ImageQuality, jpegc->dec_info.ChromaSubsampling);
                    jpegc_hw_recover(&hjpeg, false);
                    ret = AICAM_ERROR_INVALID_DATA;
                }else{
                    jpegc_hw_recover(&hjpeg, true);
                    ret = AICAM_ERROR_TIMEOUT;
                }
            }else{
                osMutexAcquire(jpegc->mtx_id, osWaitForever);
                uint32_t t0 = 0, t1 = 0, t2 = 0, t3 = 0;
                if (jpegc->dec_input_buffer != NULL && Input_frameSize >= 4u) {
                    const uint8_t *b = jpegc->dec_input_buffer + Input_frameSize - 4u;
                    t0 = b[0]; t1 = b[1]; t2 = b[2]; t3 = b[3];
                }
                LOG_DRV_ERROR("jpegc: decode timeout (state=%d err=0x%lx cr=0x%lx sr=0x%lx ctx=0x%lx in=%lu/%lu out_res=%lu out_p=%lu dma_out=%lu(0x%lx) dec=%lu end=%lu %lux%lu tail=%02lx%02lx%02lx%02lx), resetting HW",
                              (int)hjpeg.State, (unsigned long)hjpeg.ErrorCode,
                              (unsigned long)hjpeg.Instance->CR,
                              (unsigned long)hjpeg.Instance->SR,
                              (unsigned long)hjpeg.Context,
                              (unsigned long)hjpeg.JpegInCount, (unsigned long)Input_frameSize,
                              (unsigned long)s_dec_out_resumes, (unsigned long)Output_Is_Paused,
                              hjpeg.hdmaout ? (unsigned long)(hjpeg.hdmaout->Instance->CBR1 & DMA_CBR1_BNDT) : 0UL,
                              hjpeg.hdmaout ? (unsigned long)hjpeg.hdmaout->Instance->CSR : 0UL,
                              (unsigned long)decode_size, (unsigned long)Jpeg_HWDecodingEnd,
                              (unsigned long)jpegc->dec_params.ImageWidth,
                              (unsigned long)jpegc->dec_params.ImageHeight,
                              (unsigned long)t0, (unsigned long)t1,
                              (unsigned long)t2, (unsigned long)t3);
                jpegc_hw_recover(&hjpeg, true);
                ret = AICAM_ERROR_BUSY;
            }
            jpegc->mode = JPEG_MODE_IDLE;
            break;

        case JPEGC_CMD_RETURN_ENC_BUFFER:
            if(jpegc->mode == JPEG_MODE_ENC){
                ret = AICAM_ERROR_BUSY;
                break;
            }
            if(jpegc->enc_output_buffer != NULL && jpegc->enc_output_buffer == ubuf){
                hal_mem_free(jpegc->enc_output_buffer);
                jpegc->enc_output_buffer = NULL;
                jpegc->enc_output_buffer_handed_out = false;
                ret = AICAM_OK;
            }else{
                ret = AICAM_ERROR_INVALID_PARAM;
            }
            break;
        case JPEGC_CMD_RETURN_DEC_BUFFER:
            if(jpegc->mode == JPEG_MODE_DEC){
                ret = AICAM_ERROR_BUSY;
                break;
            }
            if(jpegc->dec_output_buffer != NULL && jpegc->dec_output_buffer == ubuf){
                hal_mem_free(jpegc->dec_output_buffer);
                jpegc->dec_output_buffer = NULL;
                ret = AICAM_OK;
            }else{
                ret = AICAM_ERROR_INVALID_PARAM;
            }
            break;
        case JPEGC_CMD_UNSHARE_ENC_BUFFER:
            /* Detach encoder-owned output buffer so caller manages its lifetime.
             * Valid after JPEGC_CMD_OUTPUT_ENC_BUFFER returns a pointer. */
            if (jpegc->mode == JPEG_MODE_ENC) {
                ret = AICAM_ERROR_BUSY;
                break;
            }
            if (jpegc->enc_output_buffer != NULL && jpegc->enc_output_buffer == ubuf) {
                jpegc->enc_output_buffer = NULL;
                jpegc->enc_output_buffer_handed_out = false;
                ret = AICAM_OK;
            } else {
                ret = AICAM_ERROR_INVALID_PARAM;
            }
            break;
        case JPEGC_CMD_FREE_ENC_BUFFER:
            if (ubuf != NULL){
                hal_mem_free(ubuf);
            }
            ret = AICAM_OK;
            break;
        default:
            ret = AICAM_ERROR_NOT_SUPPORTED;
            break;
    }
    osMutexRelease(jpegc->mtx_id);
    return ret;
}

static int jpegc_init(void *priv)
{
    LOG_DRV_DEBUG("jpegc_init \r\n");
    jpegc_t *jpegc = (jpegc_t *)priv;
    jpegc->mtx_id = osMutexNew(NULL);
    jpegc->op_mtx_id = osMutexNew(NULL);
    jpegc->evt_id = osEventFlagsNew(NULL);
    jpegc->sem_id = osSemaphoreNew(1, 0, NULL);
    jpegc->sem_enc = osSemaphoreNew(1, 0, NULL);
    jpegc->sem_dec = osSemaphoreNew(1, 0, NULL);
    MX_JPEG_Init();
    JPEG_InitColorTables();

    jpegc->enc_params.ColorSpace = ENC_DEFAULT_COLOR_SPACE;
    jpegc->enc_params.ChromaSubsampling = ENC_DEFAULT_CHROMA_SAMPLING;
    jpegc->enc_params.ImageHeight = DEFAULT_IMAGE_HEIGHT;
    jpegc->enc_params.ImageWidth = DEFAULT_IMAGE_WIDTH;
    jpegc->enc_params.ImageQuality = ENC_DEFAULT_IMAGE_QUALITY;
    jpegc->enc_input_buffer = NULL;
    jpegc->enc_output_buffer = NULL;
    jpegc->enc_output_buffer_size = 0;
    jpegc->enc_output_buffer_capacity = 0;
    jpegc->enc_output_buffer_handed_out = false;

    jpegc->dec_params.ColorSpace = JPEG_YCBCR_COLORSPACE;
    jpegc->dec_params.ChromaSubsampling = JPEG_444_SUBSAMPLING;
    jpegc->dec_params.ImageHeight = DEFAULT_IMAGE_HEIGHT;
    jpegc->dec_params.ImageWidth = DEFAULT_IMAGE_WIDTH;
    jpegc->dec_input_buffer_size = 0;
    jpegc->dec_input_buffer = NULL;
    jpegc->dec_output_buffer = NULL;
    memset(&jpegc->dec_info, 0, sizeof(jpegc_params_t));

    jpegc->mode = JPEG_MODE_IDLE;
    jpegc->jpegc_processId = osThreadNew(jpegcProcess, jpegc, &jpegcTask_attributes);
    return 0;
}

static int jpegc_deinit(void *priv)
{
    jpegc_t *jpegc = (jpegc_t *)priv;

    jpegc->is_init = false;
    if (jpegc->evt_id) {
        osEventFlagsSet(jpegc->evt_id, JPEGC_EVT_KICK);
    }
    osSemaphoreRelease(jpegc->sem_id);
    osDelay(100);
    if (jpegc->jpegc_processId != NULL && osThreadGetId() != jpegc->jpegc_processId) {
        osThreadTerminate(jpegc->jpegc_processId);
        jpegc->jpegc_processId = NULL;
    }

    if (jpegc->sem_id != NULL) {
        osSemaphoreDelete(jpegc->sem_id);
        jpegc->sem_id = NULL;
    }

    if (jpegc->evt_id != NULL) {
        osEventFlagsDelete(jpegc->evt_id);
        jpegc->evt_id = NULL;
    }

    if (jpegc->mtx_id != NULL) {
        osMutexDelete(jpegc->mtx_id);
        jpegc->mtx_id = NULL;
    }

    if (jpegc->op_mtx_id != NULL) {
        osMutexDelete(jpegc->op_mtx_id);
        jpegc->op_mtx_id = NULL;
    }

    /* Only free what jpegc still owns: a buffer handed out via
     * OUTPUT_ENC_BUFFER belongs to the caller (it frees via
     * RETURN/FREE_ENC_BUFFER) — freeing it here would double-free. */
    if (jpegc->enc_output_buffer != NULL && !jpegc->enc_output_buffer_handed_out) {
        hal_mem_free(jpegc->enc_output_buffer);
    }
    jpegc->enc_output_buffer = NULL;
    jpegc->enc_output_buffer_handed_out = false;

    if (jpegc->dec_output_buffer) {
        hal_mem_free(jpegc->dec_output_buffer);
        jpegc->dec_output_buffer = NULL;
    }
    return 0;
}

int jpegc_register(void)
{
    static dev_ops_t jpegc_ops = {
        .init = jpegc_init, 
        .deinit = jpegc_deinit, 
        .start = jpegc_start,
        .stop = jpegc_stop,
        .ioctl = jpegc_ioctl
    };
    device_t *dev = hal_mem_alloc_fast(sizeof(device_t));
    g_jpegc.dev = dev;
    strcpy(dev->name, JPEG_DEVICE_NAME);
    dev->type = DEV_TYPE_VIDEO;
    dev->ops = &jpegc_ops;
    dev->priv_data = &g_jpegc;

    device_register(g_jpegc.dev);
    return AICAM_OK;
}

int jpegc_unregister(void)
{
    device_unregister(g_jpegc.dev);
    if (g_jpegc.dev) {
        hal_mem_free(g_jpegc.dev);
        g_jpegc.dev = NULL;
    }
    return AICAM_OK;
}