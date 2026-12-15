/**
 ******************************************************************************
 * @file    isp_param_conf.h
 * @author  AIS Application Team
 * @brief   Header file for IQT parameters of the ISP middleware.
 ******************************************************************************
 * @attention
 *
 * Copyright (c) 2024 STMicroelectronics.
 * All rights reserved.
 *
 * This software is licensed under SLA0044 terms that can be found here:
 * https://www.st.com/resource/en/license_agreement/SLA0044.txt
 *
 ******************************************************************************
 */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __ISP_PARAM_CONF__H
#define __ISP_PARAM_CONF__H
#include "cmw_camera.h"

/* DCMIPP ISP configuration for VD66GY sensor */
#if SENSOR_VD66GY_FLIP == CMW_MIRRORFLIP_NONE
  #define BAYER_TYPE ISP_DEMOS_TYPE_GRBG
#elif SENSOR_VD66GY_FLIP == CMW_MIRRORFLIP_FLIP
  #define BAYER_TYPE ISP_DEMOS_TYPE_BGGR
#elif SENSOR_VD66GY_FLIP == CMW_MIRRORFLIP_MIRROR
  #define BAYER_TYPE ISP_DEMOS_TYPE_RGGB
#elif SENSOR_VD66GY_FLIP == CMW_MIRRORFLIP_FLIP_MIRROR
  #define BAYER_TYPE ISP_DEMOS_TYPE_GBRG
#endif

/* copy of vd66gy_JudgeIIBox_isp_param_conf.h so we can change bayer type.
 * also disable aec at isp level.
 */
static const ISP_IQParamTypeDef ISP_IQParamCacheInit_VD66GY = {
    .sensorGainStatic = {
        .gain = 0,
    },
    .sensorExposureStatic = {
        .exposure = 0,
    },
    .AECAlgo = {
        .enable = 0,
        .exposureCompensation = 0,
    },
    .statRemoval = {
        .enable = 0,
        .nbHeadLines = 0,
        .nbValidLines = 0,
    },
    .badPixelStatic = {
        .enable = 0,
        .strength = 0,
    },
    .badPixelAlgo = {
        .enable = 0,
        .threshold = 0,
    },
    .blackLevelStatic = {
        .enable = 1,
        .BLCR = 16,
        .BLCG = 16,
        .BLCB = 16,
    },
    .demosaicing = {
        .enable = 1,
        .type = BAYER_TYPE,
        .peak = 2,
        .lineV = 4,
        .lineH = 4,
        .edge = 6,
    },
    .ispGainStatic = {
        .enable = 0,
        .ispGainR = 0,
        .ispGainG = 0,
        .ispGainB = 0,
    },
    .colorConvStatic = {
        .enable = 0,
        .coeff = { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, }
    },
    .AWBAlgo = {
        .enable = 1,
        .label = { "JudgeII A", "JudegII TL84", "JudegeII DAY", "", "", },
        .referenceColorTemp = { 2750, 4150, 6750, 0, 0, },
        .ispGainR = { 95000000, 117000000, 156000000, 0, 0, },
        .ispGainG = { 100000000, 100000000, 100000000, 0, 0, },
        .ispGainB = { 238000000, 189000000, 150000000, 0, 0, },
        .coeff = {
            { { 133939999, -20660000, -31280000, }, { -37890000, 149680000, -26179999, }, { 2040000, -89240000, 221830000, }, },
            { { 147680000, -38330000, -29360000, }, { -40320000, 146010000, -31400000, }, { 1100000, -61240000, 174790000, }, },
            { { 146010000, -39280000, -14060000, }, { -26750000, 152490000, -42520000, }, { 1160000, -55410000, 143910000, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
        },
        .referenceRGB = {
            { 61, 66, 27 },
            { 49, 65, 34 },
            { 39, 66, 42 },
            { 0, 0, 0 },
            { 0, 0, 0 },
        },
    },
    .contrast = {
        .enable = 0,
        .coeff.LUM_0 = 0,
        .coeff.LUM_32 = 0,
        .coeff.LUM_64 = 0,
        .coeff.LUM_96 = 0,
        .coeff.LUM_128 = 0,
        .coeff.LUM_160 = 0,
        .coeff.LUM_192 = 0,
        .coeff.LUM_224 = 0,
        .coeff.LUM_256 = 0,
    },
    .statAreaStatic = {
        .X0 = 140,
        .Y0 = 341,
        .XSize = 840,
        .YSize = 682,
    },
    .gamma = {
        .enable = 1,
        // .enablePipe1 = 1,
        // .enablePipe2 = 1,
    },
    .sensorDelay = {
        .delay = 4,
    },
    .luxRef = {
        .HL_LuxRef = 1400,
        .HL_Expo1 = 2000,
        .HL_Lum1 = 42,
        .HL_Expo2 = 20000,
        .HL_Lum2 = 200,
        .LL_LuxRef = 300,
        .LL_Expo1 = 5000,
        .LL_Lum1 = 20,
        .LL_Expo2 = 29827,
        .LL_Lum2 = 111,
        .calibFactor = 0.738f,
    },
};

static const ISP_IQParamTypeDef ISP_IQParamCacheInit_IMX335 = {
    .sensorGainStatic = {
        .gain = 0,
    },
    .sensorExposureStatic = {
        .exposure = 0,
    },
    .AECAlgo = {
        .enable = 1,
        .exposureCompensation = 0,
    },
    .statRemoval = {
        .enable = 0,
        .nbHeadLines = 0,
        .nbValidLines = 0,
    },
    .badPixelStatic = {
        .enable = 0,
        .strength = 0,
    },
    .badPixelAlgo = {
        .enable = 0,
        .threshold = 0,
    },
    .blackLevelStatic = {
        .enable = 1,
        .BLCR = 12,
        .BLCG = 12,
        .BLCB = 12,
    },
    .demosaicing = {
        .enable = 1,
        .type = 0,
        .peak = 2,
        .lineV = 4,
        .lineH = 4,
        .edge = 6,
    },
    .ispGainStatic = {
        .enable = 0,
        .ispGainR = 0,
        .ispGainG = 0,
        .ispGainB = 0,
    },
    .colorConvStatic = {
        .enable = 0,
        .coeff = { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, }
    },
    .AWBAlgo = {
        .enable = 1,
        .label = { "A", "TL84", "D50", "D65", "Free slot", },
        .referenceColorTemp = { 2856, 4000, 5000, 6500, 0, },
        .ispGainR = { 140000000, 177000000, 220000000, 245000000, 0, },
        .ispGainG = { 100000000, 100000000, 100000000, 100000000, 0, },
        .ispGainB = { 275000000, 235000000, 180000000, 155000000, 0, },
        .coeff = {
            { { 151460000, -102340000, 50892000, }, { -85991000, 210980000, -24984000, }, { 25000000, -261000000, 341000000, }, },
            { { 155134500, -69370000, 13106000, }, { -38671000, 167689800, -33936000, }, { 5546200, -66770000, 159944200, }, },
            { { 180080000, -64840000, -15230000, }, { -35550000, 169920000, -34380000, }, { 9770000, -95700000, 185940000, }, },
            { { 180080000, -64840000, -15230000, }, { -35550000, 169920000, -34380000, }, { 9770000, -95700000, 185940000, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
        },
        .referenceRGB = {
            { 61, 66, 27 },
            { 49, 65, 34 },
            { 39, 66, 42 },
            { 0, 0, 0 },
            { 0, 0, 0 },
        },
    },
    .contrast = {
        .enable = 0,
        .coeff.LUM_0 = 0,
        .coeff.LUM_32 = 0,
        .coeff.LUM_64 = 0,
        .coeff.LUM_96 = 0,
        .coeff.LUM_128 = 0,
        .coeff.LUM_160 = 0,
        .coeff.LUM_192 = 0,
        .coeff.LUM_224 = 0,
        .coeff.LUM_256 = 0,
    },
    .statAreaStatic = {
        .X0 = 648,
        .Y0 = 486,
        .XSize = 1296,
        .YSize = 972,
    },
    .gamma = {
        .enable = 1,
        // .enablePipe1 = 1,
        // .enablePipe2 = 1,
    },
    .sensorDelay = {
        .delay = 3,
    },
    .luxRef = {
        .HL_LuxRef = 1050,
        .HL_Expo1 = 5000,
        .HL_Lum1 = 20,
        .HL_Expo2 = 33266,
        .HL_Lum2 = 117,
        .LL_LuxRef = 270,
        .LL_Expo1 = 9000,
        .LL_Lum1 = 10,
        .LL_Expo2 = 33266,
        .LL_Lum2 = 36,
        .calibFactor = 0.905f,
    },
};

/* ---- OS04C10 IQ profiles ----------------------------------------------------
 * Five independent, COMPLETE ISP_IQParamTypeDef presets. A profile is applied
 * verbatim (whole struct - no code-level patching), so a new tuning export
 * simply replaces the body of its table:
 *   ISP_IQProfile_OS04C10_STD_OUTDOOR     standard board, outdoor
 *   ISP_IQProfile_OS04C10_STD_INDOOR      standard board, indoor
 *   ISP_IQProfile_OS04C10_IR_DAY_OUTDOOR  IR board, day (color), outdoor
 *   ISP_IQProfile_OS04C10_IR_DAY_INDOOR   IR board, day (color), indoor
 *   ISP_IQProfile_OS04C10_IR_NIGHT        IR board, night (IR)
 * Selection lives in camera.c (camera_iq_profile_for_mode). The other sensors
 * (IMX335 / VD66GY) keep their single table above for every profile.
 * Every table below is a verbatim STM32 ISP IQTune export (the export's
 * generic name ISP_IQParamCacheInit_OS04C10 is renamed per profile). All four
 * day profiles run AWB - the 12-04 STD_OUTDOOR export enables it natively,
 * which replaces the earlier hand edit; only IR_NIGHT keeps AWB off. IR_NIGHT
 * and IR_DAY_INDOOR (12-15 export) enable the dynamic bad-pixel algorithm.
 * -------------------------------------------------------------------------- */

/* Standard board, outdoor (IQTune export 2026-12-04 14:57) */
static const ISP_IQParamTypeDef ISP_IQProfile_OS04C10_STD_OUTDOOR = {
    .sensorGainStatic = {
        .gain = 0,
    },
    .sensorExposureStatic = {
        .exposure = 4154,
    },
    .AECAlgo = {
        .enable = 1,
        .exposureCompensation = EXPOSURE_TARGET_0_0_EV,
        .antiFlickerFreq = ANTIFLICKER_50HZ,
    },
    .statRemoval = {
        .enable = 0,
        .nbHeadLines = 0,
        .nbValidLines = 0,
    },
    .badPixelStatic = {
        .enable = 1,
        .strength = 0,
    },
    .badPixelAlgo = {
        .enable = 0,
        .threshold = 8,
    },
    .blackLevelStatic = {
        .enable = 1,
        .BLCR = 16,
        .BLCG = 16,
        .BLCB = 16,
    },
    .demosaicing = {
        .enable = 1,
        .type = ISP_DEMOS_TYPE_RGGB,
        .peak = 3,
        .lineV = 3,
        .lineH = 4,
        .edge = 3,
    },
    .ispGainStatic = {
        .enable = 1,
        .ispGainR = 228125000,
        .ispGainG = 100000000,
        .ispGainB = 168750000,
    },
    .colorConvStatic = {
        .enable = 1,
        .coeff = { { 171484375, 21875000, -93750000, }, { -65234375, 217578125, -51953125, }, { -22265625, -81640625, 203906250, }, }
    },
    .AWBAlgo = {
        .enable = 1,
        .label = { "A", "TL84", "D65", "Free Slot", "Free Slot", },
        .referenceColorTemp = { 2856, 4000, 6500, 0, 0, },
        .ispGainR = { 131000000, 191000000, 240000000, 0, 0, },
        .ispGainG = { 100000000, 100000000, 100000000, 0, 0, },
        .ispGainB = { 258000000, 218000000, 155000000, 0, 0, },
        .coeff = {
            { { 134330000, 63410000, -97740000, }, { -79720000, 217090000, -37370000, }, { -42280000, -91300000, 233580000, }, },
            { { 143810000, 5360000, -49170000, }, { -51210000, 177150000, -25940000, }, { -19520000, -61510000, 181040000, }, },
            { { 180140000, 27280000, -107420000, }, { -69720000, 229640000, -59919999, }, { -23500000, -87680000, 211180000, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
        },
        .referenceRGB = {
            { 60, 71, 36},
            { 46, 75, 42},
            { 38, 74, 53},
            { 0, 0, 0},
            { 0, 0, 0},
        },
    },
    .contrast = {
        .enable = 1,
        .coeff.LUM_0 = 42,
        .coeff.LUM_32 = 84,
        .coeff.LUM_64 = 138,
        .coeff.LUM_96 = 164,
        .coeff.LUM_128 = 180,
        .coeff.LUM_160 = 188,
        .coeff.LUM_192 = 182,
        .coeff.LUM_224 = 182,
        .coeff.LUM_256 = 189,
    },
    .statAreaStatic = {
        .X0 = 29,
        .Y0 = 586,
        .XSize = 2655,
        .YSize = 751,
    },
    .gamma = {
        .enable = 1,
    },
    .sensorDelay = {
        .delay = 3,
    },
    .luxRef = {
        .HL_LuxRef = 800,
        .HL_Expo1 = 25266,
        .HL_Lum1 = 35,
        .HL_Expo2 = 37325,
        .HL_Lum2 = 98,
        .LL_LuxRef = 100,
        .LL_Expo1 = 50312,
        .LL_Lum1 = 29,
        .LL_Expo2 = 115259,
        .LL_Lum2 = 65,
        .calibFactor = 0.577f,
    },
};

/* Standard board, indoor (IQTune export 2026-12-03 17:00) */
static const ISP_IQParamTypeDef ISP_IQProfile_OS04C10_STD_INDOOR = {
    .sensorGainStatic = {
        .gain = 0,
    },
    .sensorExposureStatic = {
        .exposure = 4877,
    },
    .AECAlgo = {
        .enable = 1,
        .exposureCompensation = EXPOSURE_TARGET_0_0_EV,
        .antiFlickerFreq = ANTIFLICKER_50HZ,
    },
    .statRemoval = {
        .enable = 0,
        .nbHeadLines = 0,
        .nbValidLines = 0,
    },
    .badPixelStatic = {
        .enable = 1,
        .strength = 0,
    },
    .badPixelAlgo = {
        .enable = 0,
        .threshold = 8,
    },
    .blackLevelStatic = {
        .enable = 1,
        .BLCR = 16,
        .BLCG = 16,
        .BLCB = 16,
    },
    .demosaicing = {
        .enable = 1,
        .type = ISP_DEMOS_TYPE_RGGB,
        .peak = 3,
        .lineV = 3,
        .lineH = 4,
        .edge = 3,
    },
    .ispGainStatic = {
        .enable = 1,
        .ispGainR = 240000000,
        .ispGainG = 100000000,
        .ispGainB = 155000000,
    },
    .colorConvStatic = {
        .enable = 1,
        .coeff = { { 180140000, 27280000, -107420000, }, { -69720000, 229640000, -59919999, }, { -23500000, -87680000, 211180000, }, }
    },
    .AWBAlgo = {
        .enable = 1,
        .label = { "A", "TL84", "D65", },
        .referenceColorTemp = { 2856, 4000, 6500, },
        .ispGainR = { 131000000, 191000000, 240000000, },
        .ispGainG = { 100000000, 100000000, 100000000, },
        .ispGainB = { 258000000, 218000000, 155000000, },
        .coeff = {
            { { 134330000, 63410000, -97740000, }, { -79720000, 217090000, -37370000, }, { -42280000, -91300000, 233580000, }, },
            { { 143810000, 5360000, -49170000, }, { -51210000, 177150000, -25940000, }, { -19520000, -61510000, 181040000, }, },
            { { 180140000, 27280000, -107420000, }, { -69720000, 229640000, -59919999, }, { -23500000, -87680000, 211180000, }, },
        },
        .referenceRGB = {
            { 60, 71, 36},
            { 46, 75, 42},
            { 38, 74, 53},
        },
    },
    .contrast = {
        .enable = 1,
        .coeff.LUM_0 = 71,
        .coeff.LUM_32 = 82,
        .coeff.LUM_64 = 119,
        .coeff.LUM_96 = 123,
        .coeff.LUM_128 = 151,
        .coeff.LUM_160 = 166,
        .coeff.LUM_192 = 180,
        .coeff.LUM_224 = 192,
        .coeff.LUM_256 = 222,
    },
    .statAreaStatic = {
        .X0 = 33,
        .Y0 = 76,
        .XSize = 2599,
        .YSize = 1414,
    },
    .gamma = {
        .enable = 1,
    },
    .sensorDelay = {
        .delay = 3,
    },
    .luxRef = {
        .HL_LuxRef = 800,
        .HL_Expo1 = 25266,
        .HL_Lum1 = 35,
        .HL_Expo2 = 37325,
        .HL_Lum2 = 98,
        .LL_LuxRef = 100,
        .LL_Expo1 = 50312,
        .LL_Lum1 = 29,
        .LL_Expo2 = 115259,
        .LL_Lum2 = 65,
        .calibFactor = 0.577f,
    },
};

/* IR board, day (color), outdoor (IQTune export 2026-12-15 11:21) */
static const ISP_IQParamTypeDef ISP_IQProfile_OS04C10_IR_DAY_OUTDOOR = {
    .sensorGainStatic = {
        .gain = 0,
    },
    .sensorExposureStatic = {
        .exposure = 7784,
    },
    .AECAlgo = {
        .enable = 1,
        .exposureCompensation = EXPOSURE_TARGET_0_0_EV,
        .antiFlickerFreq = ANTIFLICKER_50HZ,
    },
    .statRemoval = {
        .enable = 0,
        .nbHeadLines = 0,
        .nbValidLines = 0,
    },
    .badPixelStatic = {
        .enable = 1,
        .strength = 0,
    },
    .badPixelAlgo = {
        .enable = 0,
        .threshold = 8,
    },
    .blackLevelStatic = {
        .enable = 1,
        .BLCR = 16,
        .BLCG = 16,
        .BLCB = 16,
    },
    .demosaicing = {
        .enable = 1,
        .type = ISP_DEMOS_TYPE_RGGB,
        .peak = 3,
        .lineV = 3,
        .lineH = 4,
        .edge = 3,
    },
    .ispGainStatic = {
        .enable = 1,
        .ispGainR = 204687500,
        .ispGainG = 100000000,
        .ispGainB = 164843750,
    },
    .colorConvStatic = {
        .enable = 1,
        .coeff = { { 179296875, -48046875, -30859375, }, { -65625000, 205078125, -39453125, }, { -16406250, -60156250, 176562500, }, }
    },
    .AWBAlgo = {
        .enable = 1,
        .label = { "A", "TL84", "D65", },
        .referenceColorTemp = { 2856, 4000, 6500, },
        .ispGainR = { 131000000, 191000000, 204999999, },
        .ispGainG = { 100000000, 100000000, 100000000, },
        .ispGainB = { 258000000, 218000000, 165000000, },
        .coeff = {
            { { 134330000, 63410000, -97740000, }, { -79720000, 217090000, -37370000, }, { -42280000, -91300000, 233580000, }, },
            { { 143810000, 5360000, -49170000, }, { -51210000, 177150000, -25940000, }, { -19520000, -61510000, 181040000, }, },
            { { 179520000, -48420000, -31100000, }, { -65920000, 205419999, -39500000, }, { -16410000, -60360000, 176770000, }, },
        },
        .referenceRGB = {
            { 60, 71, 36},
            { 46, 75, 42},
            { 46, 73, 47},
        },
    },
    .contrast = {
        .enable = 1,
        .coeff.LUM_0 = 42,
        .coeff.LUM_32 = 84,
        .coeff.LUM_64 = 139,
        .coeff.LUM_96 = 176,
        .coeff.LUM_128 = 181,
        .coeff.LUM_160 = 188,
        .coeff.LUM_192 = 182,
        .coeff.LUM_224 = 150,
        .coeff.LUM_256 = 170,
    },
    .statAreaStatic = {
        .X0 = 54,
        .Y0 = 498,
        .XSize = 2588,
        .YSize = 776,
    },
    .gamma = {
        .enable = 1,
    },
    .sensorDelay = {
        .delay = 3,
    },
    .luxRef = {
        .HL_LuxRef = 800,
        .HL_Expo1 = 25266,
        .HL_Lum1 = 35,
        .HL_Expo2 = 37325,
        .HL_Lum2 = 98,
        .LL_LuxRef = 100,
        .LL_Expo1 = 50312,
        .LL_Lum1 = 29,
        .LL_Expo2 = 115259,
        .LL_Lum2 = 65,
        .calibFactor = 0.577f,
    },
};

/* IR board, day (color), indoor (IQTune export 2026-12-15 11:20) */
static const ISP_IQParamTypeDef ISP_IQProfile_OS04C10_IR_DAY_INDOOR = {
    .sensorGainStatic = {
        .gain = 0,
    },
    .sensorExposureStatic = {
        .exposure = 6438,
    },
    .AECAlgo = {
        .enable = 1,
        .exposureCompensation = EXPOSURE_TARGET_MINUS_0_5_EV,
        .antiFlickerFreq = ANTIFLICKER_50HZ,
    },
    .statRemoval = {
        .enable = 0,
        .nbHeadLines = 0,
        .nbValidLines = 0,
    },
    .badPixelStatic = {
        .enable = 1,
        .strength = 5,
    },
    .badPixelAlgo = {
        .enable = 1,
        .threshold = 8,
    },
    .blackLevelStatic = {
        .enable = 1,
        .BLCR = 16,
        .BLCG = 16,
        .BLCB = 16,
    },
    .demosaicing = {
        .enable = 1,
        .type = ISP_DEMOS_TYPE_RGGB,
        .peak = 3,
        .lineV = 3,
        .lineH = 4,
        .edge = 3,
    },
    .ispGainStatic = {
        .enable = 1,
        .ispGainR = 204687500,
        .ispGainG = 100000000,
        .ispGainB = 164843750,
    },
    .colorConvStatic = {
        .enable = 1,
        .coeff = { { 184375000, -48046875, -35937500, }, { -65625000, 205078125, -39453125, }, { -16406250, -60156250, 176562500, }, }
    },
    .AWBAlgo = {
        .enable = 1,
        .label = { "A", "TL84", "D65", },
        .referenceColorTemp = { 2856, 4000, 6500, },
        .ispGainR = { 131000000, 191000000, 204999999, },
        .ispGainG = { 100000000, 100000000, 100000000, },
        .ispGainB = { 258000000, 218000000, 165000000, },
        .coeff = {
            { { 134330000, 63410000, -97740000, }, { -79720000, 217090000, -37370000, }, { -42280000, -91300000, 233580000, }, },
            { { 143810000, 5360000, -49170000, }, { -51210000, 177150000, -25940000, }, { -19520000, -61510000, 181040000, }, },
            { { 179520000, -48420000, -31100000, }, { -65920000, 205419999, -39500000, }, { -16410000, -60360000, 176770000, }, },
        },
        .referenceRGB = {
            { 60, 71, 36},
            { 46, 75, 42},
            { 46, 73, 47},
        },
    },
    .contrast = {
        .enable = 1,
        .coeff.LUM_0 = 42,
        .coeff.LUM_32 = 85,
        .coeff.LUM_64 = 166,
        .coeff.LUM_96 = 193,
        .coeff.LUM_128 = 202,
        .coeff.LUM_160 = 218,
        .coeff.LUM_192 = 188,
        .coeff.LUM_224 = 179,
        .coeff.LUM_256 = 199,
    },
    .statAreaStatic = {
        .X0 = 46,
        .Y0 = 38,
        .XSize = 2612,
        .YSize = 1435,
    },
    .gamma = {
        .enable = 1,
    },
    .sensorDelay = {
        .delay = 3,
    },
    .luxRef = {
        .HL_LuxRef = 800,
        .HL_Expo1 = 25266,
        .HL_Lum1 = 35,
        .HL_Expo2 = 37325,
        .HL_Lum2 = 98,
        .LL_LuxRef = 100,
        .LL_Expo1 = 50312,
        .LL_Lum1 = 29,
        .LL_Expo2 = 115259,
        .LL_Lum2 = 65,
        .calibFactor = 0.577f,
    },
};

/* IR board, night (IR) (IQTune export 2026-12-02 15:25) */
static const ISP_IQParamTypeDef ISP_IQProfile_OS04C10_IR_NIGHT = {
    .sensorGainStatic = {
        .gain = 0,
    },
    .sensorExposureStatic = {
        .exposure = 3331,
    },
    .AECAlgo = {
        .enable = 1,
        .exposureCompensation = EXPOSURE_TARGET_MINUS_0_5_EV,
        .antiFlickerFreq = ANTIFLICKER_NONE,
    },
    .statRemoval = {
        .enable = 0,
        .nbHeadLines = 0,
        .nbValidLines = 0,
    },
    .badPixelStatic = {
        .enable = 1,
        .strength = 4,
    },
    .badPixelAlgo = {
        .enable = 1,
        .threshold = 8,
    },
    .blackLevelStatic = {
        .enable = 1,
        .BLCR = 16,
        .BLCG = 16,
        .BLCB = 16,
    },
    .demosaicing = {
        .enable = 1,
        .type = ISP_DEMOS_TYPE_RGGB,
        .peak = 2,
        .lineV = 4,
        .lineH = 4,
        .edge = 6,
    },
    .ispGainStatic = {
        .enable = 1,
        .ispGainR = 100000000,
        .ispGainG = 100000000,
        .ispGainB = 100000000,
    },
    .colorConvStatic = {
        .enable = 1,
        .coeff = { { 29687500, 58593750, 11328125, }, { 29687500, 58593750, 11328125, }, { 29687500, 58593750, 11328125, }, }
    },
    .AWBAlgo = {
        .enable = 0,
        .label = { "Profile-tmm", "Free Slot", "Free Slot", "Free Slot", "Free Slot", },
        .referenceColorTemp = { 2000, 0, 0, 0, 0, },
        .ispGainR = { 100000000, 0, 0, 0, 0, },
        .ispGainG = { 100000000, 0, 0, 0, 0, },
        .ispGainB = { 100000000, 0, 0, 0, 0, },
        .coeff = {
            { { 29900000, 58700000, 11400000, }, { 29900000, 58700000, 11400000, }, { 29900000, 58700000, 11400000, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
            { { 0, 0, 0, }, { 0, 0, 0, }, { 0, 0, 0, }, },
        },
        .referenceRGB = {
            { 10, 1, 1},
            { 0, 0, 0},
            { 0, 0, 0},
            { 0, 0, 0},
            { 0, 0, 0},
        },
    },
    .contrast = {
        .enable = 1,
        .coeff.LUM_0 = 60,
        .coeff.LUM_32 = 106,
        .coeff.LUM_64 = 115,
        .coeff.LUM_96 = 101,
        .coeff.LUM_128 = 103,
        .coeff.LUM_160 = 106,
        .coeff.LUM_192 = 96,
        .coeff.LUM_224 = 107,
        .coeff.LUM_256 = 141,
    },
    .statAreaStatic = {
        .X0 = 613,
        .Y0 = 299,
        .XSize = 1395,
        .YSize = 958,
    },
    .gamma = {
        .enable = 1,
    },
    .sensorDelay = {
        .delay = 3,
    },
    .luxRef = {
        .HL_LuxRef = 972,
        .HL_Expo1 = 26866,
        .HL_Lum1 = 34,
        .HL_Expo2 = 59156,
        .HL_Lum2 = 98,
        .LL_LuxRef = 261,
        .LL_Expo1 = 78883,
        .LL_Lum1 = 28,
        .LL_Expo2 = 180712,
        .LL_Lum2 = 64,
        .calibFactor = 0.708f,
    },
};

__attribute__((unused)) static const ISP_IQParamTypeDef* ISP_IQParamCacheInit[] = {
    &ISP_IQParamCacheInit_IMX335,
    &ISP_IQParamCacheInit_VD66GY,
    &ISP_IQProfile_OS04C10_STD_OUTDOOR
};

#endif /* __ISP_PARAM_CONF__H */
