/**
******************************************************************************
* @file    pp_od_st_yolox_ui.c
* @author  GPM Application Team
*
******************************************************************************
* @attention
*
* Copyright (c) 2023 STMicroelectronics.
* All rights reserved.
*
* This software is licensed under terms that can be found in the LICENSE file
* in the root directory of this software component.
* If no LICENSE file comes with this software, it is provided AS-IS.
*
******************************************************************************
*/

#include "pp.h"
#include <assert.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "cJSON.h"
#include "mem.h"
#include "ll_aton_runtime.h"
#include "ll_aton_reloc_network.h"
#include "debug.h"

#include "od_st_yolox_pp_if.h"

#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define ST_YOLOX_MAX_CANDIDATES 256U
#define ST_YOLOX_MAX_DETECTIONS 255U

/* Per-instance parameters for YOLOX ST UI postprocess */
typedef struct {
    od_st_yolox_pp_static_param_t core;     /* original static params, now per-instance */
    od_pp_outBuffer_t *od_pp_buffer;      /* per-instance output buffer */
    od_detect_t *od_detect_buffer;        /* per-instance detection buffer */
    float32_t *anchors_L;                 /* per-instance anchors_L */
    float32_t *anchors_M;                 /* per-instance anchors_M */
    float32_t *anchors_S;                 /* per-instance anchors_S */
    char **class_names;                   /* per-instance class name array */
    int32_t user_max_det;                 /* configured max_detections (1..255) */
    uint8_t idx_L;                        /* output tensor index for large grid */
    uint8_t idx_M;                        /* output tensor index for medium grid */
    uint8_t idx_S;                        /* output tensor index for small grid */
} pp_od_st_yolox_ui_params_t;

static int32_t deinit(void *pp_params);

/*
"postprocess_params": {
  "num_classes": 1,
  "class_names": ["person"],
  "confidence_threshold": 0.6,
  "iou_threshold": 0.5,
  "max_detections": 100,
  "scales": {
    "large": {
      "grid_width": 60,
      "grid_height": 60,
      "anchors": [30.0, 30.0, 4.2, 15.0, 13.8, 42.0]
    },
    "medium": {
      "grid_width": 30,
      "grid_height": 30,
      "anchors": [15.0, 15.0, 2.1, 7.5, 6.9, 21.0]
    },
    "small": {
      "grid_width": 15,
      "grid_height": 15,
      "anchors": [7.5, 7.5, 1.05, 3.75, 3.45, 10.5]
    }
  }
},
*/
static int32_t init(const char *json_str, void **pp_params, void *nn_inst)
{
    pp_od_st_yolox_ui_params_t *pp_ctx = (pp_od_st_yolox_ui_params_t *)hal_mem_alloc_any(sizeof(pp_od_st_yolox_ui_params_t));
    if (!pp_ctx) {
        return AI_OD_POSTPROCESS_ERROR;
    }
    memset(pp_ctx, 0, sizeof(pp_od_st_yolox_ui_params_t));

    od_st_yolox_pp_static_param_t *params = &pp_ctx->core;
    pp_ctx->idx_S = 0;
    pp_ctx->idx_L = 1;
    pp_ctx->idx_M = 2;

    params->nb_classes = 1;
    params->max_boxes_limit = 100;
    params->conf_threshold = 0.6f;
    params->iou_threshold = 0.5f;
    params->nb_detect = 0;

    // If JSON is provided, parse and override parameters
    if (json_str != NULL) {
        cJSON *root = cJSON_Parse(json_str);
        if (root != NULL) {
            cJSON *pp = cJSON_GetObjectItemCaseSensitive(root, "postprocess_params");
            if (pp == NULL) {
                // Compatibility: the input is already a postprocess_params object
                pp = root;
            }

            if (cJSON_IsObject(pp)) {
                cJSON *num_classes = cJSON_GetObjectItemCaseSensitive(pp, "num_classes");
                if (cJSON_IsNumber(num_classes)) {
                    params->nb_classes = (int32_t)num_classes->valuedouble;
                }

                cJSON *class_names = cJSON_GetObjectItemCaseSensitive(pp, "class_names");
                if (cJSON_IsArray(class_names) && params->nb_classes > 0) {
                    pp_ctx->class_names = (char **)hal_mem_alloc_any(sizeof(char *) * (size_t)params->nb_classes);
                    if (pp_ctx->class_names != NULL) {
                        memset(pp_ctx->class_names, 0, sizeof(char *) * (size_t)params->nb_classes);
                        for (int i = 0; i < params->nb_classes; i++) {
                            cJSON *name = cJSON_GetArrayItem(class_names, i);
                            if (cJSON_IsString(name)) {
                                size_t len = strlen(name->valuestring) + 1;
                                pp_ctx->class_names[i] = (char *)hal_mem_alloc_any(len);
                                if (pp_ctx->class_names[i] != NULL) {
                                    memcpy(pp_ctx->class_names[i], name->valuestring, len);
                                }
                            }
                        }
                    }
                }

                cJSON *conf_th = cJSON_GetObjectItemCaseSensitive(pp, "confidence_threshold");
                if (cJSON_IsNumber(conf_th)) {
                    params->conf_threshold = (float32_t)conf_th->valuedouble;
                }

                cJSON *iou_th = cJSON_GetObjectItemCaseSensitive(pp, "iou_threshold");
                if (cJSON_IsNumber(iou_th)) {
                    params->iou_threshold = (float32_t)iou_th->valuedouble;
                }

                cJSON *max_det = cJSON_GetObjectItemCaseSensitive(pp, "max_detections");
                if (cJSON_IsNumber(max_det)) {
                    params->max_boxes_limit = (int32_t)max_det->valuedouble;
                }

                cJSON *scales = cJSON_GetObjectItemCaseSensitive(pp, "scales");
                if (cJSON_IsObject(scales)) {
                    // Parse each scale
                    struct scale_def {
                        const char *name;
                        int32_t *gw;
                        int32_t *gh;
                        float32_t **anch_ptr;
                        const float32_t **param_ptr;
                    } defs[] = {
                        { "large",  &params->grid_width_L, &params->grid_height_L, &pp_ctx->anchors_L, &params->pAnchors_L },
                        { "medium", &params->grid_width_M, &params->grid_height_M, &pp_ctx->anchors_M, &params->pAnchors_M },
                        { "small",  &params->grid_width_S, &params->grid_height_S, &pp_ctx->anchors_S, &params->pAnchors_S },
                    };

                    for (size_t i = 0; i < (sizeof(defs) / sizeof(defs[0])); ++i) {
                        cJSON *sc = cJSON_GetObjectItemCaseSensitive(scales, defs[i].name);
                        if (!cJSON_IsObject(sc)) {
                            continue;
                        }

                        cJSON *gw = cJSON_GetObjectItemCaseSensitive(sc, "grid_width");
                        cJSON *gh = cJSON_GetObjectItemCaseSensitive(sc, "grid_height");
                        if (cJSON_IsNumber(gw)) {
                            *(defs[i].gw) = (int32_t)gw->valuedouble;
                        }
                        if (cJSON_IsNumber(gh)) {
                            *(defs[i].gh) = (int32_t)gh->valuedouble;
                        }

                        cJSON *anchors = cJSON_GetObjectItemCaseSensitive(sc, "anchors");
                        if (cJSON_IsArray(anchors)) {
                            int count = cJSON_GetArraySize(anchors);
                            if (count > 0) {
                                // Free old memory
                                if (*(defs[i].anch_ptr) != NULL) {
                                    hal_mem_free(*(defs[i].anch_ptr));
                                    *(defs[i].anch_ptr) = NULL;
                                }
                                *(defs[i].anch_ptr) = (float32_t *)hal_mem_alloc_any(sizeof(float32_t) * (size_t)count);
                                if (*(defs[i].anch_ptr) != NULL) {
                                    for (int k = 0; k < count; ++k) {
                                        cJSON *v = cJSON_GetArrayItem(anchors, k);
                                        (*(defs[i].anch_ptr))[k] = cJSON_IsNumber(v) ? (float32_t)v->valuedouble : 0.0f;
                                    }
                                    *(defs[i].param_ptr) = *(defs[i].anch_ptr);
                                    // Each pair (w,h) is one anchor
                                    params->nb_anchors = (count >= 2) ? (count / 2) : params->nb_anchors;
                                }
                            }
                        }
                    }
                }

                // Calculate nb_input_boxes (if available)
                if (params->nb_anchors > 0) {
                    int32_t cells = params->grid_width_L * params->grid_height_L +
                                    params->grid_width_M * params->grid_height_M +
                                    params->grid_width_S * params->grid_height_S;
                    params->nb_input_boxes = cells * params->nb_anchors;
                }
            }

            cJSON_Delete(root);
        }
    }

    if (params->nb_classes <= 0 || params->nb_anchors <= 0 ||
        params->grid_width_L <= 0 || params->grid_height_L <= 0 ||
        params->grid_width_M <= 0 || params->grid_height_M <= 0 ||
        params->grid_width_S <= 0 || params->grid_height_S <= 0 ||
        params->pAnchors_L == NULL || params->pAnchors_M == NULL || params->pAnchors_S == NULL) {
        LOG_DRV_ERROR("st_yolox_ui: invalid config (classes=%d anchors=%d L=%dx%d M=%dx%d S=%dx%d)\r\n",
                      (int)params->nb_classes, (int)params->nb_anchors,
                      (int)params->grid_width_L, (int)params->grid_height_L,
                      (int)params->grid_width_M, (int)params->grid_height_M,
                      (int)params->grid_width_S, (int)params->grid_height_S);
        deinit(pp_ctx);
        return AI_OD_POSTPROCESS_ERROR;
    }

    // Match output tensor indices (L/M/S) by buffer size and extract matching quantization params
    NN_Instance_TypeDef *NN_Instance = (NN_Instance_TypeDef *)nn_inst;
    if (NN_Instance != NULL) {
        const LL_Buffer_InfoTypeDef *out_info[3] = { NULL, NULL, NULL };
        uint32_t out_len[3] = { 0, 0, 0 };
        for (uint32_t i = 0; i < 3; ++i) {
            const LL_Buffer_InfoTypeDef *info = ll_aton_reloc_get_output_buffers_info(NN_Instance, (int32_t)i);
            if (info == NULL || info->name == NULL) {
                LOG_DRV_ERROR("st_yolox_ui: missing output buffer[%lu]\r\n", (unsigned long)i);
                deinit(pp_ctx);
                return AI_OD_POSTPROCESS_ERROR;
            }
            out_info[i] = info;
            out_len[i] = LL_Buffer_len(info);
        }

        uint64_t expected[3] = {
            (uint64_t)params->grid_width_L * (uint64_t)params->grid_height_L *
                (uint64_t)params->nb_anchors * (uint64_t)(params->nb_classes + 5),
            (uint64_t)params->grid_width_M * (uint64_t)params->grid_height_M *
                (uint64_t)params->nb_anchors * (uint64_t)(params->nb_classes + 5),
            (uint64_t)params->grid_width_S * (uint64_t)params->grid_height_S *
                (uint64_t)params->nb_anchors * (uint64_t)(params->nb_classes + 5),
        };
        int matched[3] = { -1, -1, -1 }; /* 0: L, 1: M, 2: S */
        if ((uint64_t)out_len[1] == expected[0] &&
            (uint64_t)out_len[2] == expected[1] &&
            (uint64_t)out_len[0] == expected[2]) {
            matched[0] = 1;
            matched[1] = 2;
            matched[2] = 0;
        } else {
            uint8_t used[3] = { 0, 0, 0 };
            int exact_count = 0;
            for (int s = 0; s < 3; ++s) {
                for (int b = 0; b < 3; ++b) {
                    if (!used[b] && (uint64_t)out_len[b] == expected[s]) {
                        matched[s] = b;
                        used[b] = 1;
                        exact_count++;
                        break;
                    }
                }
            }
            if (exact_count < 3) {
                /* Fallback for padded tensors: pair scales and buffers in descending size order */
                int s_ord[3] = { 0, 1, 2 };
                int b_ord[3] = { 0, 1, 2 };
                for (int i = 0; i < 2; ++i) {
                    for (int j = i + 1; j < 3; ++j) {
                        if (expected[s_ord[j]] > expected[s_ord[i]]) {
                            int tmp = s_ord[i];
                            s_ord[i] = s_ord[j];
                            s_ord[j] = tmp;
                        }
                        if (out_len[b_ord[j]] > out_len[b_ord[i]]) {
                            int tmp = b_ord[i];
                            b_ord[i] = b_ord[j];
                            b_ord[j] = tmp;
                        }
                    }
                }
                for (int r = 0; r < 3; ++r) {
                    matched[s_ord[r]] = b_ord[r];
                }
            }
        }

        for (int s = 0; s < 3; ++s) {
            if (matched[s] < 0 || (uint64_t)out_len[matched[s]] < expected[s]) {
                LOG_DRV_ERROR("st_yolox_ui: output buffer size mismatch (scale=%d idx=%d len=%lu expected=%lu)\r\n",
                              s, matched[s],
                              (unsigned long)(matched[s] >= 0 ? out_len[matched[s]] : 0),
                              (unsigned long)expected[s]);
                deinit(pp_ctx);
                return AI_OD_POSTPROCESS_ERROR;
            }
        }

        pp_ctx->idx_L = (uint8_t)matched[0];
        pp_ctx->idx_M = (uint8_t)matched[1];
        pp_ctx->idx_S = (uint8_t)matched[2];

        if (out_info[pp_ctx->idx_L]->scale != NULL && out_info[pp_ctx->idx_L]->offset != NULL) {
            params->raw_l_scale = *(out_info[pp_ctx->idx_L]->scale);
            params->raw_l_zero_point = (int8_t)(*(out_info[pp_ctx->idx_L]->offset));
        }
        if (out_info[pp_ctx->idx_M]->scale != NULL && out_info[pp_ctx->idx_M]->offset != NULL) {
            params->raw_m_scale = *(out_info[pp_ctx->idx_M]->scale);
            params->raw_m_zero_point = (int8_t)(*(out_info[pp_ctx->idx_M]->offset));
        }
        if (out_info[pp_ctx->idx_S]->scale != NULL && out_info[pp_ctx->idx_S]->offset != NULL) {
            params->raw_s_scale = *(out_info[pp_ctx->idx_S]->scale);
            params->raw_s_zero_point = (int8_t)(*(out_info[pp_ctx->idx_S]->offset));
        }

        if (pp_ctx->idx_S != 0 || pp_ctx->idx_L != 1 || pp_ctx->idx_M != 2) {
            LOG_DRV_INFO("st_yolox_ui: remapped outputs L=%u(%luB) M=%u(%luB) S=%u(%luB)\r\n",
                         pp_ctx->idx_L, (unsigned long)out_len[pp_ctx->idx_L],
                         pp_ctx->idx_M, (unsigned long)out_len[pp_ctx->idx_M],
                         pp_ctx->idx_S, (unsigned long)out_len[pp_ctx->idx_S]);
        }
    }

    int32_t user_max_det = params->max_boxes_limit;
    if (user_max_det <= 0) {
        user_max_det = 100;
    } else if (user_max_det > (int32_t)ST_YOLOX_MAX_DETECTIONS) {
        user_max_det = (int32_t)ST_YOLOX_MAX_DETECTIONS;
    }
    pp_ctx->user_max_det = user_max_det;

    size_t total_cells = (size_t)params->grid_width_L * (size_t)params->grid_height_L +
                         (size_t)params->grid_width_M * (size_t)params->grid_height_M +
                         (size_t)params->grid_width_S * (size_t)params->grid_height_S;
    size_t boxes_limit = MIN(total_cells, (size_t)ST_YOLOX_MAX_CANDIDATES);
    if (boxes_limit < (size_t)user_max_det) {
        boxes_limit = (size_t)user_max_det;
    }
    /* ne301: cap pre-NMS candidate buffer to bound CPU/NMS cost on noisy or
     * high-resolution models while preserving user_max_det <= 255 for output. */
    params->max_boxes_limit = (int32_t)boxes_limit;
    // Allocate per-instance output buffers
    pp_ctx->od_pp_buffer = (od_pp_outBuffer_t *)hal_mem_alloc_large(sizeof(od_pp_outBuffer_t) * boxes_limit);
    pp_ctx->od_detect_buffer = (od_detect_t *)hal_mem_alloc_large(sizeof(od_detect_t) * (size_t)user_max_det);
    if (pp_ctx->od_pp_buffer == NULL || pp_ctx->od_detect_buffer == NULL) {
        LOG_DRV_ERROR("st_yolox_ui: failed to allocate postprocess buffers\r\n");
        deinit(pp_ctx);
        return AI_OD_POSTPROCESS_ERROR;
    }
    od_st_yolox_pp_reset(params);
    *pp_params = (void *)pp_ctx;
    return AI_OD_POSTPROCESS_ERROR_NO;
}

static int32_t deinit(void *pp_params)
{
    pp_od_st_yolox_ui_params_t *pp = (pp_od_st_yolox_ui_params_t *)pp_params;
    if (!pp) {
        return AI_OD_POSTPROCESS_ERROR_NO;
    }

    od_st_yolox_pp_static_param_t *params = &pp->core;

    if (pp->od_pp_buffer != NULL) {
        hal_mem_free(pp->od_pp_buffer);
        pp->od_pp_buffer = NULL;
    }
    if (pp->od_detect_buffer != NULL) {
        hal_mem_free(pp->od_detect_buffer);
        pp->od_detect_buffer = NULL;
    }
    if (pp->class_names != NULL) {
        for (int i = 0; i < params->nb_classes; i++) {
            if (pp->class_names[i] != NULL) {
                hal_mem_free(pp->class_names[i]);
            }
        }
        hal_mem_free(pp->class_names);
        pp->class_names = NULL;
    }
    if (pp->anchors_L != NULL) {
        hal_mem_free(pp->anchors_L);
        pp->anchors_L = NULL;
    }
    if (pp->anchors_M != NULL) {
        hal_mem_free(pp->anchors_M);
        pp->anchors_M = NULL;
    }
    if (pp->anchors_S != NULL) {
        hal_mem_free(pp->anchors_S);
        pp->anchors_S = NULL;
    }

    hal_mem_free(pp);
    return AI_OD_POSTPROCESS_ERROR_NO;
}


static void od_pp_out_t_to_pp_result_t(od_pp_out_t *pObjDetOutput,
                                       pp_result_t *result,
                                       const pp_od_st_yolox_ui_params_t *pp)
{
    int32_t out_count = pObjDetOutput->nb_detect;
    if (out_count < 0) {
        out_count = 0;
    }
    if (out_count > pp->user_max_det) {
        out_count = pp->user_max_det;
    }
    if (out_count > (int32_t)ST_YOLOX_MAX_DETECTIONS) {
        out_count = (int32_t)ST_YOLOX_MAX_DETECTIONS;
    }

    result->type = PP_TYPE_OD;
    result->is_valid = out_count > 0;
    result->od.nb_detect = (uint8_t)out_count;
    result->od.detects = pp->od_detect_buffer;
    for (int32_t i = 0; i < out_count; i++) {
        result->od.detects[i].x = MAX(0, pObjDetOutput->pOutBuff[i].x_center - pObjDetOutput->pOutBuff[i].width / 2.0f);
        result->od.detects[i].y = MAX(0, pObjDetOutput->pOutBuff[i].y_center - pObjDetOutput->pOutBuff[i].height / 2.0f);
        result->od.detects[i].width = MIN(1.0f, pObjDetOutput->pOutBuff[i].width);
        result->od.detects[i].height = MIN(1.0f, pObjDetOutput->pOutBuff[i].height);
        result->od.detects[i].conf = pObjDetOutput->pOutBuff[i].conf;
        if (pObjDetOutput->pOutBuff[i].class_index >= 0 &&
            pObjDetOutput->pOutBuff[i].class_index < pp->core.nb_classes &&
            pp->class_names &&
            pp->class_names[pObjDetOutput->pOutBuff[i].class_index] != NULL) {
            result->od.detects[i].class_name = pp->class_names[pObjDetOutput->pOutBuff[i].class_index];
        } else {
            result->od.detects[i].class_name = "unknown";
        }
    }
}

static int32_t run(void *pInput[], uint32_t nb_input, void *pResult, void *pp_params, void *nn_inst)
{
    (void)nn_inst;
    if (nb_input < 3 || pInput == NULL || pp_params == NULL || pResult == NULL) {
        return AI_OD_POSTPROCESS_ERROR;
    }
    pp_od_st_yolox_ui_params_t *pp = (pp_od_st_yolox_ui_params_t *)pp_params;
    od_st_yolox_pp_static_param_t *params = &pp->core;
    int32_t error = AI_OD_POSTPROCESS_ERROR_NO;
    params->nb_detect = 0;

    memset(pResult, 0, sizeof(pp_result_t));

    od_pp_out_t od_pp_out;
    od_pp_out.pOutBuff = pp->od_pp_buffer;
    od_pp_out.nb_detect = 0;
    od_st_yolox_pp_in_t pp_input = {
        .pRaw_detections_S = (int8_t *)pInput[pp->idx_S],
        .pRaw_detections_L = (int8_t *)pInput[pp->idx_L],
        .pRaw_detections_M = (int8_t *)pInput[pp->idx_M],
    };
    // Use int8 processing function for int8 models
    error = od_st_yolox_pp_process_int8(&pp_input, &od_pp_out, params);
    if (error == AI_OD_POSTPROCESS_ERROR_NO) {
        od_pp_out_t_to_pp_result_t(&od_pp_out, (pp_result_t *)pResult, pp);
    }
    return error;
}

static int32_t set_confidence_threshold(void *params, float threshold)
{
    pp_od_st_yolox_ui_params_t *pp = (pp_od_st_yolox_ui_params_t *)params;
    pp->core.conf_threshold = threshold;
    return AI_OD_POSTPROCESS_ERROR_NO;
}

static int32_t set_nms_threshold(void *params, float threshold)
{
    pp_od_st_yolox_ui_params_t *pp = (pp_od_st_yolox_ui_params_t *)params;
    pp->core.iou_threshold = threshold;
    return AI_OD_POSTPROCESS_ERROR_NO;
}

static int32_t get_confidence_threshold(void *params, float *threshold)
{
    pp_od_st_yolox_ui_params_t *pp = (pp_od_st_yolox_ui_params_t *)params;
    *threshold = pp->core.conf_threshold;
    return AI_OD_POSTPROCESS_ERROR_NO;
}

static int32_t get_nms_threshold(void *params, float *threshold)
{
    pp_od_st_yolox_ui_params_t *pp = (pp_od_st_yolox_ui_params_t *)params;
    *threshold = pp->core.iou_threshold;
    return AI_OD_POSTPROCESS_ERROR_NO;
}

static const pp_vtable_t vt = {
    .init = init,
    .run = run,
    .deinit = deinit,
    .set_confidence_threshold = set_confidence_threshold,
    .get_confidence_threshold = get_confidence_threshold,
    .set_nms_threshold = set_nms_threshold,
    .get_nms_threshold = get_nms_threshold,
};

// Define static registration entry
const pp_entry_t pp_entry_od_st_yolox_ui = {
    .name = "pp_od_st_yolox_ui",
    .vt = &vt
};

