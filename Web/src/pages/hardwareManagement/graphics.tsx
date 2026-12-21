import { useEffect, useState, useRef } from 'react';
import { useLingui } from '@lingui/react';
import { Label } from '@/components/ui/label';
import { Separator } from '@/components/ui/separator';
import { Skeleton } from '@/components/ui/skeleton';
import { Switch } from '@/components/ui/switch';
import { Button } from '@/components/ui/button';
import { Tooltip, TooltipContent, TooltipTrigger } from '@/components/tooltip';
// import Slider from '@/components/slider'; // ISP group (temporarily disabled)
import { useSystemInfo } from '@/store/systemInfo';
import deviceTool from '@/services/api/deviceTool';
import hardwareManagement, {
  ISP_MODE_DAY,
  ISP_MODE_INDOOR,
  ISP_MODE_NIGHT,
  ISP_MODE_AUTO,
  ISP_MODE_CUSTOM,
  type DayNightConfig,
  type DayNightScene,
  type SetHardwareInfoReq,
} from '@/services/api/hardware-management';
import DayNightLogicConfig from './day-night-auto';
import SvgIcon from '@/components/svg-icon';
import { Input } from '@/components/ui/input';
import {
  Dialog,
  DialogContent,
  DialogFooter,
  DialogHeader,
  DialogTitle,
} from '@/components/dialog';
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from '@/components/ui/select';
import { getWebSocketUrl, downloadFile } from '@/utils';
import Player from '@/pages/deviceTool/player';
import type H264Player from '@/lib/MSE/h264Player';
import { toast } from 'sonner';

export default function Graphics() {
  const { i18n } = useLingui();
  const { deviceInfo } = useSystemInfo();
  const {
    getHardwareInfoReq,
    setHardwareInfoReq,
    getIspProfileExportReq,
    postIspProfileImportReq,
    getDayNightStatusReq,
    getDayNightConfigReq,
    setDayNightConfigReq,
  } = hardwareManagement;
  const { toggleAiReq } = deviceTool;
  const [connectionStatus, setConnectionStatus] = useState('');
  const [brightness, setBrightness] = useState(0);
  const [contrast, setContrast] = useState(0);
  const [flipHorizontal, setFlipHorizontal] = useState(false);
  const [flipVertical, setFlipVertical] = useState(false);
  /* Motion-blur suppression: ON = AE exposure cap 10ms (live + persisted via
   * image config exposure_cap_us), OFF = sensor default. */
  const [antiBlur, setAntiBlur] = useState(false);
  const [aec, setAec] = useState(0);
  const [cameraSectionOpen, setCameraSectionOpen] = useState(true);
  /* IR board (day/night-capable): the ISP selector becomes the day/night
   * SWITCH LOGIC selector (always day / always night / custom time window /
   * adaptive by ambient light). Standard board keeps the ISP mode selector
   * (outdoor/indoor/custom). */
  const [isIrBoard, setIsIrBoard] = useState(false);
  const [ispMode, setIspMode] = useState(0);
  /* IR-board switch logic, derived from the day/night config:
   * day / night / schedule (auto+time) / adaptive (auto+light) */
  const [dnLogic, setDnLogic] = useState<'day' | 'night' | 'schedule' | 'adaptive'>('day');
  /* IR-board daytime IQ scene (outdoor / indoor): the day profile used by
   * "day" and by the automatic logics while in daytime. Kept (not reset) when
   * the logic is "night" - the row is just not rendered then. */
  const [dayScene, setDayScene] = useState<DayNightScene>('outdoor');
  const ispImportInputRef = useRef<HTMLInputElement>(null);
  const previewPlayerRef = useRef<H264Player | null>(null);
  const [luxRefDialogOpen, setLuxRefDialogOpen] = useState(false);
  const [luxRefForm, setLuxRefForm] = useState({
    calibFactor: 0,
    hlRef: 0,
    hlExpo1: 0,
    hlLum1: 0,
    hlExpo2: 0,
    hlLum2: 0,
    llRef: 0,
    llExpo1: 0,
    llLum1: 0,
    llExpo2: 0,
    llLum2: 0,
  });
  // ISP state (temporarily disabled with ISP group)
  // const [ispSectionOpen, setIspSectionOpen] = useState(true);
  // const [ispExposureModeAuto, setIspExposureModeAuto] = useState(true);
  // const [ispExposureComp, setIspExposureComp] = useState(0);
  // const [ispAntiFlicker, setIspAntiFlicker] = useState<0 | 50 | 60>(0);
  // const [ispSensorDelay, setIspSensorDelay] = useState(0);
  // const [ispEstimatedLux, setIspEstimatedLux] = useState<number | null>(null);
  // const [ispManualSensorGain, setIspManualSensorGain] = useState(0);
  // const [ispManualExposureTime, setIspManualExposureTime] = useState(0);
  const [loading, setLoading] = useState(false);
  // ----------Skeleton screen
  const skeletonScreen = () => (
    <div className="flex flex-col gap-2 w-full">
      <div className="flex justify-between gap-4">
        <Skeleton className="w-10 h-8" />
        <Skeleton className="w-auto flex-1 h-8" />
      </div>
      <div className="flex justify-between gap-4">
        <Skeleton className="w-10 h-8" />
        <Skeleton className="w-auto flex-1 h-8" />
      </div>
      <div className="flex justify-between">
        <Skeleton className="w-10 h-8" />
        <Skeleton className="w-10 h-8" />
      </div>
      <div className="flex justify-between gap-2">
        <Skeleton className="w-10 h-8" />
        <Skeleton className="w-10 h-8" />
      </div>
    </div>
  );
  const initData = () => (deviceInfo?.camera_module
      ? setConnectionStatus('connected')
      : setConnectionStatus('disconnected'));
  // Stream lifecycle must NOT depend on `deviceInfo`: the app-level poll
  // replaces that store object with a new identity every ~10 minutes, and an
  // effect re-run while the init awaits are in flight leaves the player it
  // creates on an already-cleaned-up closure - an orphan whose workers and
  // auto-reconnect keep running (and keep replacing other connections) until
  // the tab is closed. `cancelled` is re-checked after every await for the
  // same reason.
  /* AI off while tuning image parameters (the page's purpose); the shared
   * Player owns the stream start/stop and the MSE lifecycle - the previous
   * hand-rolled H264Player instance here decoded in periodic bursts
   * (buffer dropped to ~0.2 s, playback stalled ~200 ms every ~2 s) while
   * the same browser played the device-tool Player smoothly. */
  useEffect(() => {
    initData();
    toggleAiReq({ ai_enabled: false }).catch(() => { /* fire-and-forget */ });
  }, []);

  // Connection label only - cheap, never touches the stream.
  useEffect(() => {
    initData();
  }, [deviceInfo]);

  const initHardwareInfo = async () => {
    try {
      setLoading(true);
      const res = await getHardwareInfoReq();
      setBrightness(res.data.brightness);
      setContrast(res.data.contrast);
      setFlipHorizontal(res.data.horizontal_flip);
      setFlipVertical(res.data.vertical_flip);
      setAntiBlur(
        typeof res.data.exposure_cap_us === 'number' && res.data.exposure_cap_us > 0
      );
      setAec(res.data.aec);
      if (typeof res.data.isp_mode === 'number') {
        setIspMode(res.data.isp_mode);
      }
      /* Board variant probe: the day/night status reports configured=true only
       * on IR boards (the endpoint is readable on all boards). Fire-and-forget
       * on purpose: awaiting it would extend `loading`, which gates the
       * <video> element the stream effect needs (see below).
       * On IR boards also derive the current switch logic from the config
       * (mode + auto_source; non-time sources map to "adaptive"). */
      getDayNightStatusReq()
        .then(st => {
          const ir = Boolean(st?.data?.configured);
          setIsIrBoard(ir);
          if (!ir) return;
          return getDayNightConfigReq().then(cfg => {
            const d = cfg.data;
            setDayScene(d?.day_scene === 'indoor' ? 'indoor' : 'outdoor');
            if (d?.mode === 'night') setDnLogic('night');
            else if (d?.mode === 'auto') setDnLogic(d.auto_source === 'time' ? 'schedule' : 'adaptive');
            else setDnLogic('day');
          });
        })
        .catch(() => setIsIrBoard(false));
      // TODO: when ISP APIs are wired, hydrate ISP exposure state from /api/v1/isp/aec, /aec/manual, /sensor_delay, /statistics, etc.
    } catch (error) {
      console.error(error);
    } finally {
      setLoading(false);
    }
  };
  useEffect(() => {
    initHardwareInfo();
  }, []);

  const buildImageConfigRequest = (
    overrides: Partial<{
      brightness: number;
      contrast: number;
      horizontal_flip: boolean;
      vertical_flip: boolean;
      aec: number;
      isp_mode: number;
    }> = {}
  ) => ({
    brightness: overrides.brightness ?? brightness,
    contrast: overrides.contrast ?? contrast,
    horizontal_flip: overrides.horizontal_flip ?? flipHorizontal,
    vertical_flip: overrides.vertical_flip ?? flipVertical,
    aec: overrides.aec ?? aec,
    isp_mode: overrides.isp_mode ?? ispMode,
  });

  const handleSetHardwareInfo = async (type: string, value: number) => {
    // compute next state first to avoid sending outdated values
    let nextBrightness = brightness;
    let nextContrast = contrast;
    let nextFlipHorizontal = flipHorizontal;
    let nextFlipVertical = flipVertical;
    let nextAec = aec;

    switch (type) {
      case 'brightness':
        nextBrightness = value > 100 ? 100 : value < 0 ? 0 : value;
        setBrightness(nextBrightness);
        break;
      case 'contrast':
        nextContrast = value > 100 ? 100 : value < 0 ? 0 : value;
        setContrast(nextContrast);
        break;
      case 'flip_horizontal':
        nextFlipHorizontal = !flipHorizontal;
        setFlipHorizontal(nextFlipHorizontal);
        break;
      case 'flip_vertical':
        nextFlipVertical = !flipVertical;
        setFlipVertical(nextFlipVertical);
        break;
      case 'aec':
        nextAec = value;
        setAec(value);
        break;
      default:
        break;
    }

    try {
      await setHardwareInfoReq(
        buildImageConfigRequest({
          brightness: nextBrightness,
          contrast: nextContrast,
          horizontal_flip: nextFlipHorizontal,
          vertical_flip: nextFlipVertical,
          aec: nextAec,
        })
      );
    } catch (error) {
      console.error(error);
    }
  };

  const handleAntiBlurChange = async (on: boolean) => {
    setAntiBlur(on);
    try {
      await setHardwareInfoReq({
        exposure_cap_us: on ? 10000 : 0,
      } as SetHardwareInfoReq);
      toast.success(i18n._('sys.hardware_management.anti_blur_applied'));
    } catch (error) {
      console.error('handleAntiBlurChange', error);
      setAntiBlur(!on);
      toast.error('Save failed');
    }
  };

  // const handleIspExposureModeChange = (auto: boolean) => {
  //   setIspExposureModeAuto(auto);
  // };

  return (
    <div>
      {loading && skeletonScreen()}
      {!loading && (
        <div
          className={`flex flex-col gap-2 mt-4 ${loading ? '' : 'bg-gray-100'} p-4 rounded-lg`}
        >
          <div className="flex justify-between">
            <Label>{i18n._('sys.hardware_management.connection_status')}</Label>
            <div className="flex items-center gap-2">
              <div
                className={`w-2 h-2 rounded-full ${connectionStatus === 'connected' ? 'bg-green-500' : 'bg-gray-500'}`}
              >
              </div>
              <p>{i18n._(`common.${connectionStatus}`)}</p>
            </div>
          </div>
          {connectionStatus === 'connected' && (
            <>
              <Separator />
              <div className="relative bg-black">
                <Player
                  videoUrl={getWebSocketUrl()}
                  videoRendererInstance={previewPlayerRef}
                  showToolbar={false}
                />
              </div>
              {loading ? (
                skeletonScreen()
              ) : (
                <>
                  <Separator />
                  {/* Camera configuration (flip etc.) */}
                  <div className="flex flex-col gap-2">
                    <button
                      type="button"
                      className="flex w-full items-center justify-between text-left"
                      onClick={() => setCameraSectionOpen(o => !o)}
                    >
                      <Label>
                        {i18n._('sys.hardware_management.camera_config')}
                      </Label>
                      <span className="inline-flex h-4 w-4 shrink-0 items-center justify-center text-gray-500">
                        <SvgIcon
                          icon="right"
                          className={`h-4 w-4 transition-transform duration-200 ${
                            cameraSectionOpen ? 'rotate-90' : 'rotate-0'
                          }`}
                        />
                      </span>
                    </button>
                    {cameraSectionOpen && (
                      <div className="border border-gray-200 border-solid p-4 rounded-md mt-2 flex flex-col gap-2">
                        <div className="flex justify-between">
                          <Label>
                            {i18n._('sys.hardware_management.flip_horizontal')}
                          </Label>
                          <Switch
                            checked={flipHorizontal}
                            onCheckedChange={() => handleSetHardwareInfo(
                                'flip_horizontal',
                                flipHorizontal ? 1 : 0
                              )}
                          />
                        </div>
                        <Separator />
                        <div className="flex justify-between">
                          <Label>
                            {i18n._('sys.hardware_management.flip_vertical')}
                          </Label>
                          <Switch
                            checked={flipVertical}
                            onCheckedChange={() => handleSetHardwareInfo(
                                'flip_vertical',
                                flipVertical ? 1 : 0
                              )}
                          />
                        </div>
                        <Separator />
                        {/* Motion-blur suppression (AE exposure cap 10ms) */}
                        <div className="flex items-center justify-between">
                          <Label className="inline-flex min-w-0 shrink-0 items-center gap-1 text-sm text-text-primary">
                            {i18n._('sys.hardware_management.anti_blur')}
                            <Tooltip mbEnhance>
                              <TooltipTrigger asChild>
                                <button
                                  type="button"
                                  className="inline-flex size-4 shrink-0 items-center justify-center text-gray-500"
                                  aria-label={i18n._('common.tip')}
                                >
                                  <SvgIcon className="size-4 text-gray-500" icon="info" />
                                </button>
                              </TooltipTrigger>
                              <TooltipContent className="max-w-80 text-pretty">
                                <p>{i18n._('sys.hardware_management.anti_blur_tip')}</p>
                              </TooltipContent>
                            </Tooltip>
                          </Label>
                          <Switch checked={antiBlur} onCheckedChange={handleAntiBlurChange} />
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <div className="flex min-w-0  items-center gap-2 shrink-0">
                            <Label className="shrink-0">
                              {i18n._(
                                isIrBoard
                                  ? 'sys.hardware_management.dn_switch_logic'
                                  : 'sys.hardware_management.isp_mode'
                              )}
                            </Label>
                            <Tooltip mbEnhance>
                              <TooltipTrigger>
                                <div className="inline-flex h-4 w-4 shrink-0 items-center justify-center text-gray-500">
                                  <SvgIcon
                                    className="h-4 w-4 text-gray-500"
                                    icon="info"
                                  />
                                </div>
                              </TooltipTrigger>
                              <TooltipContent className="max-w-80 text-pretty">
                                <div>
                                  <p>
                                    {i18n._(
                                      isIrBoard
                                        ? 'sys.hardware_management.dn_switch_logic_note'
                                        : 'sys.hardware_management.isp_mode_hint'
                                    )}
                                  </p>
                                </div>
                              </TooltipContent>
                            </Tooltip>
                          </div>
                          {isIrBoard ? (
                            <Select
                              value={dnLogic}
                              onValueChange={async v => {
                                const next = v as 'day' | 'night' | 'schedule' | 'adaptive';
                                /* The day/night API applies the mode end-to-end
                                 * (isp_mode + IR-CUT + IR light + IQ hot-swap)
                                 * and persists it — no separate image-config
                                 * post needed here. */
                                const payload: Partial<DayNightConfig> =                                  next === 'day' ? { mode: 'day' }
                                  : next === 'night' ? { mode: 'night' }
                                  : next === 'schedule'
                                    ? { mode: 'auto', auto_source: 'time' }
                                    : { mode: 'auto', auto_source: 'light_sensor' };
                                try {
                                  await setDayNightConfigReq(payload);
                                  setDnLogic(next);
                                  setIspMode(
                                    next === 'day'
                                      ? dayScene === 'indoor'
                                        ? ISP_MODE_INDOOR
                                        : ISP_MODE_DAY
                                      : next === 'night'
                                        ? ISP_MODE_NIGHT
                                        : ISP_MODE_AUTO
                                  );
                                  toast.success(
                                    i18n._('sys.hardware_management.isp_mode_applied_toast')
                                  );
                                } catch (error) {
                                  console.error(error);
                                }
                              }}
                            >
                              <SelectTrigger className="border-0 shadow-none focus-visible:ring-0 w-fit min-w-0">
                                <SelectValue />
                              </SelectTrigger>
                              <SelectContent>
                                <SelectItem value="day">
                                  {i18n._('sys.hardware_management.dn_logic_day')}
                                </SelectItem>
                                <SelectItem value="night">
                                  {i18n._('sys.hardware_management.dn_logic_night')}
                                </SelectItem>
                                <SelectItem value="schedule">
                                  {i18n._('sys.hardware_management.dn_logic_schedule')}
                                </SelectItem>
                                <SelectItem value="adaptive">
                                  {i18n._('sys.hardware_management.dn_logic_adaptive')}
                                </SelectItem>
                              </SelectContent>
                            </Select>
                          ) : (
                          <Select
                            value={String(ispMode)}
                            onValueChange={async v => {
                              const next = Number(v);
                              setIspMode(next);
                              try {
                                await setHardwareInfoReq(
                                  buildImageConfigRequest({ isp_mode: next })
                                );
                                toast.success(
                                  i18n._(
                                    'sys.hardware_management.isp_mode_applied_toast'
                                  )
                                );
                              } catch (error) {
                                console.error(error);
                              }
                            }}
                          >
                            <SelectTrigger className="border-0 shadow-none focus-visible:ring-0 w-fit min-w-0">
                              <SelectValue />
                            </SelectTrigger>
                            <SelectContent>
                                  <>
                                    <SelectItem value="0">
                                      {i18n._(
                                        'sys.hardware_management.isp_mode_outdoor'
                                      )}
                                    </SelectItem>
                                    <SelectItem value="1">
                                      {i18n._(
                                        'sys.hardware_management.isp_mode_indoor'
                                      )}
                                    </SelectItem>
                                    <SelectItem value={String(ISP_MODE_CUSTOM)}>
                                      {i18n._(
                                        'sys.hardware_management.isp_mode_custom'
                                      )}
                                    </SelectItem>
                                  </>
                            </SelectContent>
                          </Select>
                          )}
                        </div>
                        {!isIrBoard && ispMode === ISP_MODE_CUSTOM && (
                          <>
                            <Separator />
                            <div className="flex flex-wrap gap-2 justify-end">
                              <Button
                                type="button"
                                variant="outline"
                                size="sm"
                                onClick={async () => {
                                  try {
                                    const res =                                      (await getIspProfileExportReq()) as unknown as {
                                        data?: unknown;
                                      };
                                    const payload =                                      (res as { data?: unknown })?.data ?? res;
                                    const text =                                      typeof payload === 'string'
                                        ? payload
                                        : JSON.stringify(payload, null, 2);
                                    await downloadFile(
                                      text,
                                      'isp_iq_profile.json'
                                    );
                                    toast.success(
                                      i18n._(
                                        'sys.hardware_management.isp_profile_export_ok'
                                      )
                                    );
                                  } catch (error) {
                                    console.error(error);
                                    toast.error('Export failed');
                                  }
                                }}
                              >
                                {i18n._(
                                  'sys.hardware_management.isp_profile_export'
                                )}
                              </Button>
                              <Button
                                type="button"
                                variant="outline"
                                size="sm"
                                onClick={() => ispImportInputRef.current?.click()}
                              >
                                {i18n._(
                                  'sys.hardware_management.isp_profile_import'
                                )}
                              </Button>
                              <input
                                ref={ispImportInputRef}
                                type="file"
                                accept="application/json,.json"
                                className="hidden"
                                onChange={async ev => {
                                  const inputEl = ev.target as HTMLInputElement;
                                  const file = inputEl.files?.[0];
                                  inputEl.value = '';
                                  if (!file) return;
                                  try {
                                    const text = await file.text();
                                    const json = JSON.parse(text) as Record<
                                      string,
                                      unknown
                                    >;
                                    await postIspProfileImportReq(json);
                                    toast.success(
                                      i18n._(
                                        'sys.hardware_management.isp_profile_import_ok'
                                      )
                                    );
                                  } catch (error) {
                                    console.error(error);
                                    toast.error('Import failed');
                                  }
                                }}
                              />
                            </div>
                          </>
                        )}
                        {/* IR-board daytime IQ scene. Only rendered while a
                          * day profile is in use (hidden for "night"; the
                          * stored value is kept so switching back keeps it).
                          * One POST covers every logic: a manual day mode
                          * follows the scene, AUTO swaps the profile while
                          * in daytime and remembers it otherwise. */}
                        {isIrBoard && dnLogic !== 'night' && (
                          <>
                            <Separator />
                            <div className="flex justify-between gap-4 items-center">
                              <div className="flex min-w-0  items-center gap-2 shrink-0">
                                <Label className="shrink-0">
                                  {i18n._('sys.hardware_management.dn_day_scene')}
                                </Label>
                                <Tooltip mbEnhance>
                                  <TooltipTrigger>
                                    <div className="inline-flex h-4 w-4 shrink-0 items-center justify-center text-gray-500">
                                      <SvgIcon
                                        className="h-4 w-4 text-gray-500"
                                        icon="info"
                                      />
                                    </div>
                                  </TooltipTrigger>
                                  <TooltipContent className="max-w-80 text-pretty">
                                    <p>
                                      {i18n._(
                                        'sys.hardware_management.dn_day_scene_hint'
                                      )}
                                    </p>
                                  </TooltipContent>
                                </Tooltip>
                              </div>
                              <Select
                                value={dayScene}
                                onValueChange={async v => {
                                  const next = v as DayNightScene;
                                  const prev = dayScene;
                                  setDayScene(next);
                                  try {
                                    await setDayNightConfigReq({
                                      day_scene: next,
                                    });
                                    if (dnLogic === 'day') {
                                      setIspMode(
                                        next === 'indoor'
                                          ? ISP_MODE_INDOOR
                                          : ISP_MODE_DAY
                                      );
                                    }
                                    toast.success(
                                      i18n._(
                                        'sys.hardware_management.isp_mode_applied_toast'
                                      )
                                    );
                                  } catch (error) {
                                    setDayScene(prev);
                                    console.error(error);
                                  }
                                }}
                              >
                                <SelectTrigger className="border-0 shadow-none focus-visible:ring-0 w-fit min-w-0">
                                  <SelectValue />
                                </SelectTrigger>
                                <SelectContent>
                                  <SelectItem value="outdoor">
                                    {i18n._(
                                      'sys.hardware_management.dn_day_scene_outdoor'
                                    )}
                                  </SelectItem>
                                  <SelectItem value="indoor">
                                    {i18n._(
                                      'sys.hardware_management.dn_day_scene_indoor'
                                    )}
                                  </SelectItem>
                                </SelectContent>
                              </Select>
                            </div>
                          </>
                        )}
                        {isIrBoard && (dnLogic === 'schedule' || dnLogic === 'adaptive') && (
                          <DayNightLogicConfig key={dnLogic} logic={dnLogic} />
                        )}
                      </div>
                    )}
                  </div>
                  <Separator />
                  {/* ISP configuration (temporarily disabled)
                  <div className="flex flex-col gap-2">
                    <button
                      type="button"
                      className="flex justify-between items-center w-full text-left"
                      onClick={() => setIspSectionOpen(!ispSectionOpen)}
                    >
                      <Label>{i18n._('sys.hardware_management.isp_config')}</Label>
                      <span className="w-4 h-4 text-gray-500">
                        <SvgIcon
                          icon="right"
                          className={`w-4 h-4 transition-transform duration-200 ${
                            ispSectionOpen ? 'rotate-90' : 'rotate-0'
                          }`}
                        />
                      </span>
                    </button>
                    {ispSectionOpen && (
                      <div className="border border-gray-200 border-solid p-4 rounded-md mt-2 flex flex-col gap-3">
                        // Exposure block 
                        <div className="flex flex-col gap-3">
                          <div className="flex justify-between gap-4 items-center">
                            <Label>{i18n._('sys.hardware_management.isp_exposure_mode')}</Label>
                            <div className="flex gap-2">
                              <button
                                type="button"
                                className={`px-3 py-1 rounded border text-sm ${
                                  ispExposureModeAuto ? 'bg-primary text-white border-primary' : 'bg-white text-text-primary border-gray-200'
                                }`}
                                onClick={() => handleIspExposureModeChange(true)}
                              >
                                {i18n._('sys.hardware_management.isp_exposure_mode_auto')}
                              </button>
                              <button
                                type="button"
                                className={`px-3 py-1 rounded border text-sm ${
                                  !ispExposureModeAuto ? 'bg-primary text-white border-primary' : 'bg-white text-text-primary border-gray-200'
                                }`}
                                onClick={() => handleIspExposureModeChange(false)}
                              >
                                {i18n._('sys.hardware_management.isp_exposure_mode_manual')}
                              </button>
                            </div>
                          </div>
                          <div className="flex justify-between gap-4 items-center">
                            <Label>{i18n._('sys.hardware_management.isp_exposure_comp')}</Label>
                            <Select
                              disabled={!ispExposureModeAuto}
                              value={String(ispExposureComp)}
                              onValueChange={(value) => {
                                const v = Number(value || 0);
                                setIspExposureComp(v);
                              }}
                            >
                              <SelectTrigger className="border-0 shadow-none focus-visible:ring-0 focus-visible:border-transparent w-28">
                                <SelectValue />
                              </SelectTrigger>
                              <SelectContent>
                                <SelectItem value="-2">-2.0 EV</SelectItem>
                                <SelectItem value="-1.5">-1.5 EV</SelectItem>
                                <SelectItem value="-1">-1.0 EV</SelectItem>
                                <SelectItem value="-0.5">-0.5 EV</SelectItem>
                                <SelectItem value="0">0 EV</SelectItem>
                                <SelectItem value="0.5">+0.5 EV</SelectItem>
                                <SelectItem value="1">+1.0 EV</SelectItem>
                                <SelectItem value="1.5">+1.5 EV</SelectItem>
                                <SelectItem value="2">+2.0 EV</SelectItem>
                              </SelectContent>
                            </Select>
                          </div>
                          <div className="flex justify-between gap-4 items-center">
                            <Label>{i18n._('sys.hardware_management.isp_anti_flicker')}</Label>
                            <Select
                              disabled={!ispExposureModeAuto}
                              value={String(ispAntiFlicker)}
                              onValueChange={(value) => {
                                const v = Number(value || 0) as 0 | 50 | 60;
                                setIspAntiFlicker(v);
                              }}
                            >
                              <SelectTrigger className="border-0 shadow-none focus-visible:ring-0 focus-visible:border-transparent w-28">
                                <SelectValue />
                              </SelectTrigger>
                              <SelectContent>
                                <SelectItem value="0">{i18n._('sys.hardware_management.isp_anti_flicker_off')}</SelectItem>
                                <SelectItem value="50">{i18n._('sys.hardware_management.isp_anti_flicker_50')}</SelectItem>
                                <SelectItem value="60">{i18n._('sys.hardware_management.isp_anti_flicker_60')}</SelectItem>
                              </SelectContent>
                            </Select>
                          </div>
                          <div className="flex justify-between gap-4 items-center">
                            <Label>{i18n._('sys.hardware_management.isp_sensor_delay')}</Label>
                            <Input
                              className="w-24 text-right"
                              type="number"
                              min={0}
                              value={ispSensorDelay}
                              onChange={(e) => {
                                const v = Number((e.target as HTMLInputElement).value || 0);
                                const clamped = v < 0 ? 0 : v;
                                setIspSensorDelay(clamped);
                              }}
                            />
                          </div>
                          <div className="flex justify-between gap-4 items-center">
                            <Label>{i18n._('sys.hardware_management.isp_estimated_lux')}</Label>
                            <div className="flex items-center gap-3">
                              <span className="text-sm text-text-primary min-w-[3rem] text-right">
                                {ispEstimatedLux != null ? ispEstimatedLux : '--'}
                              </span>
                              <Button
                                type="button"
                                variant="outline"
                                size="sm"
                                className="inline-flex items-center justify-center gap-2 shrink-0 px-3"
                                onClick={() => setLuxRefDialogOpen(true)}
                              >
                                <span>{i18n._('sys.hardware_management.isp_lux_setting')}</span>
                              </Button>
                            </div>
                          </div>
                          <Separator />
                          <div className="flex flex-col gap-2">
                            <div className="flex justify-between gap-4 items-center">
                              <Label>{i18n._('sys.hardware_management.isp_sensor_gain')} (dB)</Label>
                              <Input
                                className="w-24 text-right"
                                type="number"
                                min={0}
                                disabled={ispExposureModeAuto}
                                value={ispManualSensorGain}
                                onChange={(e) => {
                                  const v = Number((e.target as HTMLInputElement).value || 0);
                                  const clamped = v < 0 ? 0 : v;
                                  setIspManualSensorGain(clamped);
                                }}
                              />
                            </div>
                            <Slider
                              className="mt-2 mb-4"
                              min={0}
                              max={100}
                              step={1}
                              disabled={ispExposureModeAuto}
                              value={ispManualSensorGain}
                              onChange={(v) => {
                                const clamped = v < 0 ? 0 : v;
                                setIspManualSensorGain(clamped);
                              }}
                            />
                          </div>
                          <div className="flex flex-col gap-2">
                            <div className="flex justify-between gap-4 items-center">
                              <Label>{i18n._('sys.hardware_management.isp_exposure_time')} (µs)</Label>
                              <Input
                                className="w-24 text-right"
                                type="number"
                                min={0}
                                disabled={ispExposureModeAuto}
                                value={ispManualExposureTime}
                                onChange={(e) => {
                                  const v = Number((e.target as HTMLInputElement).value || 0);
                                  const clamped = v < 0 ? 0 : v;
                                  setIspManualExposureTime(clamped);
                                }}
                              />
                            </div>
                            <Slider
                              className="mt-2 mb-4"
                              min={0}
                              max={100000}
                              step={1000}
                              disabled={ispExposureModeAuto}
                              value={ispManualExposureTime}
                              onChange={(v) => {
                                const clamped = v < 0 ? 0 : v;
                                setIspManualExposureTime(clamped);
                              }}
                            />
                          </div>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_awb')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/awb
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_demosaicing')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/demosaicing
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_black_level')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/black_level
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_bad_pixel')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/bad_pixel
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_gain')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/gain
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_color_conv')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/color_conv
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_contrast_gamma')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/contrast, /api/v1/isp/gamma
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_stat')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/stat_area, /api/v1/isp/stat_removal
                          </span>
                        </div>
                        <Separator />
                        <div className="flex justify-between gap-4 items-center">
                          <Label>{i18n._('sys.hardware_management.isp_lux_sensor')}</Label>
                          <span className="text-sm text-gray-500">
                            /api/v1/isp/lux_ref, /api/v1/isp/sensor_delay
                          </span>
                        </div>
                      </div>
                    )}
                  </div>
                  {/* ISP configuration (layout-only for now) */}
                </>
              )}
            </>
          )}
        </div>
      )}
      {/* LuxRef configuration dialog */}
      <Dialog open={luxRefDialogOpen} onOpenChange={setLuxRefDialogOpen}>
        <DialogContent className="max-w-3xl">
          <DialogHeader>
            <DialogTitle>
              {i18n._('sys.hardware_management.lux_ref_title')
                ?? 'Lux Calibration Setup'}
            </DialogTitle>
          </DialogHeader>
          <div className="mt-8 space-y-6">
            {/* Sensor calibration factor */}
            <div className="space-y-2">
              <Label>
                {i18n._('sys.hardware_management.lux_ref_calib_factor')
                  ?? 'Sensor calibration factor'}
              </Label>
              <Input
                className="max-w-xs"
                type="number"
                step={0.001}
                value={luxRefForm.calibFactor}
                onChange={e => setLuxRefForm(prev => ({
                    ...prev,
                    calibFactor: Number(
                      (e.target as HTMLInputElement).value || 0
                    ),
                  }))}
              />
            </div>
            {/* High lux conditions */}
            <div className="space-y-3">
              <Label className="font-semibold">
                {i18n._('sys.hardware_management.lux_ref_high_title')
                  ?? 'High lux conditions'}
              </Label>
              <div className="grid gap-4 md:grid-cols-3">
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_hl_ref')
                      ?? 'High lux reference (lx)'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.hlRef}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        hlRef: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_hl_expo1')
                      ?? '1st ref exposure time (µs)'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.hlExpo1}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        hlExpo1: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_hl_lum1')
                      ?? '1st ref luminance'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.hlLum1}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        hlLum1: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_hl_expo2')
                      ?? '2nd ref exposure time (µs)'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.hlExpo2}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        hlExpo2: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_hl_lum2')
                      ?? '2nd ref luminance'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.hlLum2}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        hlLum2: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
              </div>
            </div>
            {/* Low lux conditions */}
            <div className="space-y-3">
              <Label className="font-semibold">
                {i18n._('sys.hardware_management.lux_ref_low_title')
                  ?? 'Low lux conditions'}
              </Label>
              <div className="grid gap-4 md:grid-cols-3">
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_ll_ref')
                      ?? 'Low lux reference (lx)'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.llRef}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        llRef: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_ll_expo1')
                      ?? '1st ref exposure time (µs)'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.llExpo1}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        llExpo1: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_ll_lum1')
                      ?? '1st ref luminance'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.llLum1}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        llLum1: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_ll_expo2')
                      ?? '2nd ref exposure time (µs)'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.llExpo2}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        llExpo2: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
                <div className="space-y-1">
                  <Label>
                    {i18n._('sys.hardware_management.lux_ref_ll_lum2')
                      ?? '2nd ref luminance'}
                  </Label>
                  <Input
                    type="number"
                    value={luxRefForm.llLum2}
                    onChange={e => setLuxRefForm(prev => ({
                        ...prev,
                        llLum2: Number(
                          (e.target as HTMLInputElement).value || 0
                        ),
                      }))}
                  />
                </div>
              </div>
            </div>
          </div>
          <DialogFooter className="mt-6">
            <Button
              variant="outline"
              onClick={() => setLuxRefDialogOpen(false)}
            >
              {i18n._('common.cancel') ?? 'Cancel'}
            </Button>
            <Button
              variant="primary"
              onClick={() => {
                // TODO: wire to /api/v1/isp/lux_ref save
                setLuxRefDialogOpen(false);
              }}
            >
              {i18n._('common.save') ?? 'Save'}
            </Button>
          </DialogFooter>
        </DialogContent>
      </Dialog>
    </div>
  );
}
