<script lang="ts">
  import { onMount } from "svelte";
  import { Clock3, Plus, Power, RefreshCw, RotateCcw, Save, Trash2, Wifi, WifiOff } from "@lucide/svelte";

  type ModeOption = {
    id: number;
    name: string;
  };

  type BrightnessCurvePoint = {
    lux: number;
    brightness: number;
  };

  type DailyScheduleEntry = {
    enabled: boolean;
    minute: number;
    on: boolean;
    mode: number;
  };

  type DeviceStatus = {
    device: {
      city: string;
      firmware: string;
      version: string;
      board: string;
      uptime: number;
    };
    wifi: {
      connected: boolean;
      ssid?: string;
      rssi?: number;
      savedNetworks: string[];
    };
    leds: {
      on: boolean;
      brightness: number;
      minimumBrightness: number;
      maximumBrightness: number;
      automaticBrightness: boolean;
      ambientLux?: number;
      ambientBrightness?: number;
      curve?: BrightnessCurvePoint[];
    };
    mode: {
      current: number;
      name: string;
      available: ModeOption[];
    };
    schedule: DailyScheduleEntry[];
    scheduleTimezone?: string;
  };

  let status: DeviceStatus | null = null;
  let loading = true;
  let errorMessage = "";
  let busyAction = "";
  let brightnessDrag: number | null = null;
  let brightnessRequest = 0;
  let curveDraft: BrightnessCurvePoint[] = [];
  let curveEditing = false;
  let draggingCurvePoint: number | null = null;
  let scheduleDraft: DailyScheduleEntry[] = [];
  let scheduleEditing = false;

  function cityName(city: string): string {
    const names: Record<string, string> = {
      akl: "Auckland",
      wlg: "Wellington",
      mel: "Melbourne",
      syd: "Sydney",
    };
    return names[city.toLowerCase()] ?? city.toUpperCase();
  }

  function cityTheme(city: string): string {
    const themes: Record<string, string> = {
      akl: "city-auckland",
      wlg: "city-wellington",
      mel: "city-melbourne",
      syd: "city-sydney",
    };
    return themes[city.toLowerCase()] ?? "city-default";
  }

  function formatUptime(milliseconds: number): string {
    const totalSeconds = Math.floor(milliseconds / 1000);
    const days = Math.floor(totalSeconds / 86400);
    const hours = Math.floor((totalSeconds % 86400) / 3600);
    const minutes = Math.floor((totalSeconds % 3600) / 60);
    if (days > 0) return `${days}d ${hours}h`;
    if (hours > 0) return `${hours}h ${minutes}m`;
    return `${minutes}m`;
  }

  // Show the brightness the device reports, so the readout matches the firmware and ignores unsaved curve edits.
  function brightnessPercent(): number {
    return status?.leds.brightness ?? 0;
  }

  // While the slider is being dragged or its value is being saved, show that value instead of the polled one.
  function shownBrightness(): number {
    return brightnessDrag ?? brightnessPercent();
  }

  function signalStrength(rssi: number | undefined): string {
    if (rssi === undefined) return "Unknown signal strength";
    if (rssi >= -50) return "Great signal strength";
    if (rssi >= -60) return "Good signal strength";
    if (rssi >= -70) return "Fair signal strength";
    return "Weak signal strength";
  }

  function deviceAddress(): string {
    return typeof window !== "undefined" ? window.location.hostname : "";
  }

  function copyCurve(curve: BrightnessCurvePoint[] | undefined): BrightnessCurvePoint[] {
    return (
      curve?.map((point) => ({
        lux: point.lux,
        brightness: point.brightness,
      })) ?? []
    );
  }

  function copySchedule(schedule: DailyScheduleEntry[] | undefined): DailyScheduleEntry[] {
    // Schedules saved before timezone support are in the map's timezone.
    const legacy = status !== null && !status.scheduleTimezone;
    return (
      schedule?.map((entry) => ({
        ...entry,
        minute: legacy
          ? convertScheduleMinute(entry.minute, scheduleMapTimezone(), Intl.DateTimeFormat().resolvedOptions().timeZone)
          : entry.minute,
      })) ?? []
    );
  }

  function scheduleMapTimezone(): string {
    const city = status?.device.city.toLowerCase();
    return city === "mel"
      ? "Australia/Melbourne"
      : city === "syd"
        ? "Australia/Sydney"
        : city === "akl" || city === "wlg"
          ? "Pacific/Auckland"
          : "UTC";
  }

  function timezoneOffsetMinutes(timeZone: string): number {
    const now = new Date();
    now.setSeconds(0, 0);
    const parts = new Intl.DateTimeFormat("en-US", {
      timeZone,
      year: "numeric",
      month: "2-digit",
      day: "2-digit",
      hour: "2-digit",
      minute: "2-digit",
      hourCycle: "h23",
    }).formatToParts(now);
    const values = Object.fromEntries(parts.map((part) => [part.type, part.value]));
    return (
      (Date.UTC(
        Number(values.year),
        Number(values.month) - 1,
        Number(values.day),
        Number(values.hour),
        Number(values.minute),
      ) -
        now.getTime()) /
      60000
    );
  }

  function convertScheduleMinute(minute: number, fromTimeZone: string, toTimeZone: string): number {
    const convertedMinute = minute + timezoneOffsetMinutes(toTimeZone) - timezoneOffsetMinutes(fromTimeZone);
    return ((convertedMinute % 1440) + 1440) % 1440;
  }

  function posixOffset(minutesEast: number): string {
    const minutes = Math.abs(minutesEast);
    const text = `${Math.floor(minutes / 60)}${minutes % 60 ? ":" + String(minutes % 60).padStart(2, "0") : ""}`;
    return `${minutesEast > 0 ? "-" : ""}${text}`;
  }

  function localOffsetMinutes(utcMs: number): number {
    return -new Date(utcMs).getTimezoneOffset();
  }

  // Builds a POSIX TZ string (e.g. "STD-12DST-13,M9.5.0/2,M4.1.0/3") for the browser's timezone.
  function browserPosixTimezone(): string {
    const year = new Date().getFullYear();
    const hour = 3600000;
    const transitions: { utcMs: number; before: number; after: number }[] = [];
    let previousMs = Date.UTC(year, 0, 1);
    let previousOffset = localOffsetMinutes(previousMs);
    for (let ms = previousMs + hour; ms <= Date.UTC(year + 1, 0, 1); ms += hour) {
      const offset = localOffsetMinutes(ms);
      if (offset !== previousOffset) {
        let low = ms - hour;
        let high = ms;
        while (high - low > 60000) {
          const middle = Math.floor((low + high) / 120000) * 60000;
          if (localOffsetMinutes(middle) === previousOffset) low = middle;
          else high = middle;
        }
        transitions.push({ utcMs: high, before: previousOffset, after: offset });
        previousOffset = offset;
      }
    }

    if (transitions.length !== 2) {
      return `STD${posixOffset(localOffsetMinutes(Date.now()))}`;
    }

    const standard = Math.min(transitions[0].before, transitions[0].after);
    const daylight = Math.max(transitions[0].before, transitions[0].after);
    const rule = (transition: (typeof transitions)[number]): string => {
      const wall = new Date(transition.utcMs + transition.before * 60000);
      const day = wall.getUTCDate();
      const daysInMonth = new Date(Date.UTC(wall.getUTCFullYear(), wall.getUTCMonth() + 1, 0)).getUTCDate();
      const week = day + 7 > daysInMonth ? 5 : Math.ceil(day / 7);
      const minutes = wall.getUTCMinutes();
      const time = `${wall.getUTCHours()}${minutes ? ":" + String(minutes).padStart(2, "0") : ""}`;
      return `M${wall.getUTCMonth() + 1}.${week}.${wall.getUTCDay()}/${time}`;
    };
    const toDaylight = transitions.find((t) => t.after === daylight)!;
    const toStandard = transitions.find((t) => t.after === standard)!;
    return `STD${posixOffset(standard)}DST${posixOffset(daylight)},${rule(toDaylight)},${rule(toStandard)}`;
  }

  function formatScheduleTime(minute: number): string {
    const userMinute = minute;
    const hours = Math.floor(userMinute / 60)
      .toString()
      .padStart(2, "0");
    const minutes = (userMinute % 60).toString().padStart(2, "0");
    return `${hours}:${minutes}`;
  }

  function scheduleTimezoneName(): string {
    return (
      Intl.DateTimeFormat(undefined, { timeZoneName: "short" })
        .formatToParts(new Date())
        .find((part) => part.type === "timeZoneName")?.value ?? "local time"
    );
  }

  function enabledScheduleCount(): number {
    return scheduleDraft.filter((entry) => entry.enabled).length;
  }

  function sortScheduleDraft(): void {
    scheduleDraft = [...scheduleDraft].sort((left, right) => {
      if (left.enabled !== right.enabled) return left.enabled ? -1 : 1;
      return left.minute - right.minute;
    });
  }

  function scheduleHasChanges(): boolean {
    return JSON.stringify(scheduleDraft) !== JSON.stringify(status?.schedule ?? []);
  }

  function updateScheduleEntry(index: number, field: keyof DailyScheduleEntry, value: string | boolean): void {
    scheduleDraft = scheduleDraft.map((entry, entryIndex) => {
      if (entryIndex !== index) return entry;
      if (field === "enabled" || field === "on") return { ...entry, [field]: value === true || value === "1" };
      return { ...entry, [field]: Number(value) };
    });
    sortScheduleDraft();
    scheduleEditing = true;
  }

  function updateScheduleTime(index: number, value: string): void {
    const [hours, minutes] = value.split(":").map(Number);
    if (!Number.isFinite(hours) || !Number.isFinite(minutes)) return;
    updateScheduleEntry(index, "minute", String(hours * 60 + minutes));
  }

  function addScheduleAction(): void {
    const availableIndex = scheduleDraft.findIndex((entry) => !entry.enabled);
    if (availableIndex < 0) return;
    const activeEntries = scheduleDraft.filter((entry) => entry.enabled);
    const lastMinute = activeEntries.at(-1)?.minute ?? 0;
    if (lastMinute >= 1439) return;
    activeEntries.push({
      enabled: true,
      minute: Math.min(lastMinute + 60, 1439),
      on: true,
      mode: status?.mode.current ?? 0,
    });
    scheduleDraft = [...activeEntries, ...scheduleDraft.filter((entry) => !entry.enabled).slice(1)];
    scheduleEditing = true;
  }

  function removeScheduleAction(index: number): void {
    scheduleDraft = [
      ...scheduleDraft.filter((entry, entryIndex) => entry.enabled && entryIndex !== index),
      ...scheduleDraft.filter((entry) => !entry.enabled),
      { ...scheduleDraft[index], enabled: false },
    ].slice(0, 8);
    scheduleEditing = true;
  }

  function isCurveValid(): boolean {
    if (curveDraft.length !== 4 || curveDraft[0].lux !== 0) return false;
    return curveDraft.every((point, index) => {
      const previousPoint = curveDraft[index - 1];
      return (
        Number.isFinite(point.lux) &&
        Number.isFinite(point.brightness) &&
        point.lux >= 0 &&
        point.lux < 1_000_000 &&
        point.brightness >= 0 &&
        point.brightness <= 100 &&
        (index === 0 || (point.lux > previousPoint.lux && point.brightness >= previousPoint.brightness))
      );
    });
  }

  function curveHasChanges(): boolean {
    if (!status?.leds.curve || status.leds.curve.length !== curveDraft.length) return false;
    return curveDraft.some(
      (point, index) =>
        point.lux !== status?.leds.curve?.[index].lux || point.brightness !== status?.leds.curve?.[index].brightness,
    );
  }

  function updateCurvePoint(index: number, field: keyof BrightnessCurvePoint, value: string): void {
    const numericValue = Number(value);
    curveDraft = curveDraft.map((point, pointIndex) =>
      pointIndex === index ? { ...point, [field]: numericValue } : point,
    );
    curveEditing = true;
  }

  function resetCurveDraft(): void {
    curveDraft = copyCurve(status?.leds.curve);
    curveEditing = false;
  }

  function resetScheduleDraft(): void {
    scheduleDraft = copySchedule(status?.schedule);
    scheduleEditing = false;
  }

  const CURVE_PLOT_WIDTH = 600;
  const CURVE_PLOT_HEIGHT = 184;

  function curveBarWidth(brightness: number): number {
    return Math.max(0, Math.min(100, brightness));
  }

  function curveLuxMax(): number {
    return Math.max(curveDraft[curveDraft.length - 1]?.lux ?? 1, 1);
  }

  // Cube-root spacing matches perceived lightness, the same scale the firmware interpolates on.
  function curvePointX(lux: number): number {
    if (lux <= 0) return 0;
    const boundedLux = Math.min(curveLuxMax(), lux);
    return (Math.cbrt(boundedLux) / Math.cbrt(curveLuxMax())) * CURVE_PLOT_WIDTH;
  }

  function curvePointY(brightness: number): number {
    return CURVE_PLOT_HEIGHT - (curveBarWidth(brightness) / 100) * CURVE_PLOT_HEIGHT;
  }

  function liveCurvePointX(): number {
    return curvePointX(status?.leds.ambientLux ?? 0);
  }

  // Straight segments are exact because the x-axis and the firmware both interpolate in perceived lightness.
  function curveLinePoints(): string {
    return curveDraft.map((point) => `${curvePointX(point.lux)},${curvePointY(point.brightness)}`).join(" ");
  }

  // Uses the device's own reading instead of recalculating it from the draft.
  function liveCurvePointY(): number {
    return curvePointY(status?.leds.ambientBrightness ?? 0);
  }

  function startCurveDrag(index: number, event: PointerEvent): void {
    draggingCurvePoint = index;
    (event.currentTarget as SVGCircleElement).setPointerCapture(event.pointerId);
  }

  function dragCurvePoint(event: PointerEvent): void {
    if (draggingCurvePoint === null) return;
    const graph = event.currentTarget as SVGSVGElement;
    const graphBounds = graph.getBoundingClientRect();
    const fromBottom = 1 - (event.clientY - graphBounds.top) / graphBounds.height;
    let brightness = Math.round(fromBottom * 1000) / 10;
    const previousPoint = curveDraft[draggingCurvePoint - 1];
    const nextPoint = curveDraft[draggingCurvePoint + 1];
    brightness = Math.max(previousPoint?.brightness ?? 0, Math.min(nextPoint?.brightness ?? 100, brightness));
    curveDraft = curveDraft.map((point, index) =>
      index === draggingCurvePoint ? { ...point, brightness: Math.max(0, Math.min(100, brightness)) } : point,
    );
    curveEditing = true;
  }

  function stopCurveDrag(): void {
    draggingCurvePoint = null;
  }

  function adjustCurvePoint(index: number, event: KeyboardEvent): void {
    if (event.key !== "ArrowUp" && event.key !== "ArrowDown") return;
    event.preventDefault();
    const direction = event.key === "ArrowUp" ? 1 : -1;
    const point = curveDraft[index];
    if (!point) return;
    const previousPoint = curveDraft[index - 1];
    const nextPoint = curveDraft[index + 1];
    const brightness = Math.max(
      previousPoint?.brightness ?? 0,
      Math.min(nextPoint?.brightness ?? 100, point.brightness + direction),
    );
    curveDraft = curveDraft.map((currentPoint, pointIndex) =>
      pointIndex === index ? { ...currentPoint, brightness } : currentPoint,
    );
    curveEditing = true;
  }

  async function refreshStatus(): Promise<void> {
    try {
      const response = await fetch("/api/status", { cache: "no-store" });
      if (!response.ok) throw new Error(`Status request failed (${response.status})`);
      status = (await response.json()) as DeviceStatus;
      if (!curveEditing) curveDraft = copyCurve(status.leds.curve);
      if (!scheduleEditing) scheduleDraft = copySchedule(status.schedule);
      errorMessage = "";
    } catch (error) {
      errorMessage = error instanceof Error ? error.message : "Could not reach the device.";
    } finally {
      loading = false;
    }
  }

  async function applySetting(action: string, path: string, values: Record<string, string>): Promise<boolean> {
    busyAction = action;
    errorMessage = "";
    try {
      const response = await fetch(path, {
        method: "POST",
        headers: {
          "Content-Type": "application/x-www-form-urlencoded;charset=UTF-8",
        },
        body: new URLSearchParams(values),
      });
      if (!response.ok) {
        const payload = (await response.json().catch(() => null)) as {
          error?: string;
        } | null;
        throw new Error(payload?.error ?? `Request failed (${response.status})`);
      }
      window.setTimeout(() => void refreshStatus(), 320);
      return true;
    } catch (error) {
      errorMessage = error instanceof Error ? error.message : "The setting could not be saved.";
      return false;
    } finally {
      busyAction = "";
    }
  }

  async function setPower(enabled: boolean): Promise<void> {
    await applySetting("power", "/api/led/power", { on: enabled ? "1" : "0" });
  }

  async function setBrightness(percent: number): Promise<void> {
    const request = ++brightnessRequest;
    brightnessDrag = percent;
    await applySetting("brightness", "/api/led/brightness", {
      percent: String(percent),
    });
    // Keep the chosen value until the device reports it, so the poll can't move the thumb back.
    await new Promise((resolve) => window.setTimeout(resolve, 340));
    await refreshStatus();
    if (request === brightnessRequest) brightnessDrag = null;
  }

  async function saveBrightnessCurve(): Promise<void> {
    if (!isCurveValid()) {
      errorMessage = "Curve points must increase in lux and brightness.";
      return;
    }

    const values: Record<string, string> = {};
    curveDraft.forEach((point, index) => {
      values[`lux${index}`] = String(point.lux);
      values[`brightness${index}`] = String(point.brightness);
    });

    const saved = await applySetting("curve", "/api/led/curve", values);
    if (saved) curveEditing = false;
  }

  async function saveDailySchedule(): Promise<void> {
    sortScheduleDraft();
    const values: Record<string, string> = {
      timezone: browserPosixTimezone(),
    };
    scheduleDraft.forEach((entry, index) => {
      values[`entry${index}Enabled`] = entry.enabled ? "1" : "0";
      values[`entry${index}Minute`] = String(entry.minute);
      values[`entry${index}On`] = entry.on ? "1" : "0";
      values[`entry${index}Mode`] = String(entry.mode);
    });
    const saved = await applySetting("schedule", "/api/schedule", values);
    if (saved) scheduleEditing = false;
  }

  async function selectMode(mode: ModeOption): Promise<void> {
    if (status?.mode.current === mode.id) return;
    await applySetting("mode", "/api/mode", { mode: String(mode.id) });
  }

  async function forgetWifi(networkName: string): Promise<void> {
    if (!window.confirm(`Forget ${networkName}?`)) return;
    await applySetting("wifi-forget", "/api/wifi/forget", { ssid: networkName });
  }

  onMount(() => {
    void refreshStatus();
    const poll = window.setInterval(() => void refreshStatus(), 5000);
    return () => window.clearInterval(poll);
  });
</script>

<svelte:head>
  <title>{status ? `${cityName(status.device.city)} Train Map | Controls` : "Train Map | Controls"}</title>
</svelte:head>

<div class={`app-shell ${status ? cityTheme(status.device.city) : "city-default"}`}>
  <header class="topbar">
    <div class="brand">
      <svg class="brand-mark" viewBox="0 0 100 100" aria-hidden="true">
        <rect width="100" height="100" rx="25" />
        <path
          d="M29.96 79.99V19.99H41.46V51.83L54.92 36.52H69.08L54.23 52.4L70.15 79.99H57.75L46.82 60.47L41.46 66.07V79.99Z"
        />
      </svg>
      <h1 id="device-title">
        {status ? `${cityName(status.device.city)} Train Map` : "Kea Studios"}
      </h1>
    </div>
    <div class:online={status?.wifi.connected} class="connection-state">
      {#if status?.wifi.connected}
        <Wifi size={17} strokeWidth={2.2} />
        <span>Online</span>
      {:else}
        <WifiOff size={17} strokeWidth={2.2} />
        <span>Offline</span>
      {/if}
    </div>
  </header>

  <main>
    {#if loading && !status}
      <section class="loading-state" aria-live="polite">
        <div class="loading-track"><span></span><span></span><span></span></div>
        <p>Connecting to device</p>
      </section>
    {:else if !status}
      <section class="error-state" aria-live="assertive">
        <h2>Device status is unavailable</h2>
        <p>
          {errorMessage || "Check that this page is opened from the train map."}
        </p>
        <button class="command-button" type="button" onclick={() => void refreshStatus()}>
          <RefreshCw size={17} /> Try again
        </button>
      </section>
    {:else}
      {#if errorMessage}
        <p class="error-toast" role="alert">{errorMessage}</p>
      {/if}

      <div class="control-grid">
        <section class="panel output-panel" aria-labelledby="output-title">
          <div class="panel-heading">
            <div>
              <h3 id="output-title">Brightness</h3>
            </div>
            <div class="brightness-readout">
              <strong>{shownBrightness()}<small>%</small></strong>
            </div>
          </div>
          {#if status.leds.automaticBrightness}
            <div class="brightness-bar" aria-hidden="true">
              <span style={`width: ${brightnessPercent()}%`}></span>
            </div>
          {:else}
            <input
              class="brightness-slider"
              type="range"
              min="0"
              max="100"
              step="1"
              value={shownBrightness()}
              oninput={(event) => (brightnessDrag = Number(event.currentTarget.value))}
              onchange={(event) => void setBrightness(Number(event.currentTarget.value))}
              aria-label="Brightness"
            />
          {/if}
        </section>

        <section class="panel mode-panel" aria-labelledby="mode-title">
          <div class="panel-heading">
            <div>
              <h3 id="mode-title">Mode</h3>
            </div>
            <label class="toggle" title="Turn LED output on or off">
              <input
                type="checkbox"
                checked={status.leds.on}
                onchange={(event) => void setPower(event.currentTarget.checked)}
                disabled={busyAction === "power"}
                aria-label="Toggle LED output"
              />
              <span class="toggle-track"><span class="toggle-thumb"><Power size={13} /></span></span>
            </label>
          </div>
          <div class="mode-list" aria-label="Display mode">
            {#each status.mode.available as mode}
              <button
                class:active={status.mode.current === mode.id}
                class="mode-button"
                type="button"
                onclick={() => void selectMode(mode)}
                disabled={busyAction === "mode"}
              >
                {mode.name}
              </button>
            {/each}
          </div>
        </section>

        <section class="panel schedule-panel" aria-labelledby="schedule-title">
          <div class="panel-heading schedule-heading">
            <div>
              <h3 id="schedule-title">Schedule</h3>
              <p class="panel-footnote">
                Turn your map on or off automatically. Times are in {scheduleTimezoneName()}.
              </p>
            </div>
            <div class="curve-actions">
              <button
                class="icon-button"
                type="button"
                onclick={addScheduleAction}
                disabled={enabledScheduleCount() >= 8}
                aria-label="Add time"
                title="Add time"
              >
                <Plus size={17} />
              </button>
              <button
                class="icon-button"
                type="button"
                onclick={resetScheduleDraft}
                disabled={!scheduleHasChanges()}
                aria-label="Undo changes"
                title="Undo changes"
              >
                <RotateCcw size={17} />
              </button>
              <button
                class="icon-button"
                type="button"
                onclick={() => void saveDailySchedule()}
                disabled={busyAction === "schedule" || !scheduleHasChanges()}
                aria-label="Save schedule"
                title="Save schedule"
              >
                <Save size={17} />
              </button>
            </div>
          </div>
          <div class="schedule-list">
            {#each scheduleDraft as entry, index}
              {#if entry.enabled}
                <div class="schedule-row">
                  <span class="schedule-icon" aria-hidden="true"><Clock3 size={18} /></span>
                  <input
                    class="time-input"
                    type="time"
                    value={formatScheduleTime(entry.minute)}
                    onchange={(event) => updateScheduleTime(index, event.currentTarget.value)}
                    aria-label={`Scheduled action time ${index + 1}`}
                  />
                  <select
                    class="schedule-select"
                    value={entry.on ? "on" : "off"}
                    onchange={(event) => updateScheduleEntry(index, "on", event.currentTarget.value === "on")}
                    aria-label={`Action at ${formatScheduleTime(entry.minute)}`}
                  >
                    <option value="on">Turn on</option>
                    <option value="off">Turn off</option>
                  </select>
                  {#if entry.on}
                    <select
                      class="schedule-select schedule-mode"
                      value={entry.mode}
                      onchange={(event) => updateScheduleEntry(index, "mode", event.currentTarget.value)}
                      aria-label={`Mode at ${formatScheduleTime(entry.minute)}`}
                    >
                      {#each status.mode.available as mode}
                        <option value={mode.id}>{mode.name} Mode</option>
                      {/each}
                    </select>
                  {/if}
                  <button
                    class="icon-button danger-button schedule-remove"
                    type="button"
                    onclick={() => removeScheduleAction(index)}
                    aria-label={`Remove scheduled time at ${formatScheduleTime(entry.minute)}`}
                    title="Remove scheduled time"
                  >
                    <Trash2 size={16} />
                  </button>
                </div>
              {/if}
            {/each}
            {#if enabledScheduleCount() === 0}
              <p class="empty-list schedule-empty">No scheduled times</p>
            {/if}
          </div>
        </section>

        {#if status.leds.automaticBrightness && status.leds.curve}
          <section class="panel curve-panel" aria-labelledby="curve-title">
            <div class="panel-heading curve-heading">
              <div>
                <h3 id="curve-title">Ambient Light</h3>
              </div>
              <div class="curve-actions">
                <button
                  class="icon-button"
                  type="button"
                  onclick={resetCurveDraft}
                  disabled={!curveHasChanges()}
                  aria-label="Reset brightness curve"
                  title="Reset brightness curve"
                >
                  <RotateCcw size={17} />
                </button>
                <button
                  class="icon-button"
                  type="button"
                  onclick={() => void saveBrightnessCurve()}
                  disabled={busyAction === "curve" || !curveHasChanges() || !isCurveValid()}
                  aria-label="Save brightness curve"
                  title="Save brightness curve"
                >
                  <Save size={17} />
                </button>
              </div>
            </div>
            <div class="curve-graph">
              <div class="curve-y-labels" aria-hidden="true">
                {#each [0, 25, 50, 75, 100] as tick}
                  <span style:top="{(curvePointY(tick) / CURVE_PLOT_HEIGHT) * 100}%">{tick}%</span>
                {/each}
              </div>
              <svg
                class="curve-plot"
                viewBox="0 0 {CURVE_PLOT_WIDTH} {CURVE_PLOT_HEIGHT}"
                role="img"
                aria-label="Brightness by ambient light level"
                onpointermove={dragCurvePoint}
                onpointerup={stopCurveDrag}
                onpointercancel={stopCurveDrag}
              >
                {#each curveDraft as point}
                  <line
                    class="curve-grid-line"
                    x1={curvePointX(point.lux)}
                    x2={curvePointX(point.lux)}
                    y1="0"
                    y2={CURVE_PLOT_HEIGHT}
                  />
                {/each}
                {#each [0, 25, 50, 75, 100] as tick}
                  <line
                    class="curve-grid-line"
                    x1="0"
                    x2={CURVE_PLOT_WIDTH}
                    y1={curvePointY(tick)}
                    y2={curvePointY(tick)}
                  />
                {/each}
                <line class="curve-axis" x1="0" x2={CURVE_PLOT_WIDTH} y1={CURVE_PLOT_HEIGHT} y2={CURVE_PLOT_HEIGHT} />
                <line class="curve-axis" x1="0" x2="0" y1="0" y2={CURVE_PLOT_HEIGHT} />
                {#if curveDraft.length > 1}
                  <polyline class="curve-line" points={curveLinePoints()} />
                {/if}
                {#each curveDraft as point, index}
                  <circle
                    class:dragging={draggingCurvePoint === index}
                    class="curve-point"
                    cx={curvePointX(point.lux)}
                    cy={curvePointY(point.brightness)}
                    r="5"
                    role="slider"
                    aria-label={`Brightness at ${point.lux} lux`}
                    aria-valuemin="0"
                    aria-valuemax="100"
                    aria-valuenow={point.brightness}
                    tabindex="0"
                    onpointerdown={(event) => startCurveDrag(index, event)}
                    onkeydown={(event) => adjustCurvePoint(index, event)}
                  />
                {/each}
                {#if status.leds.ambientLux !== undefined && status.leds.ambientBrightness !== undefined}
                  <circle class="live-curve-halo" cx={liveCurvePointX()} cy={liveCurvePointY()} r="11" />
                  <circle
                    class="live-curve-point"
                    cx={liveCurvePointX()}
                    cy={liveCurvePointY()}
                    r="6"
                    aria-label={`Live brightness at ${status.leds.ambientLux} lux`}
                  />
                {/if}
              </svg>
              <div class="curve-x-labels" aria-hidden="true">
                {#each curveDraft as point, index}
                  <span
                    class:curve-x-start={index === 0}
                    class:curve-x-middle={index > 0 && index < curveDraft.length - 1}
                    class:curve-x-end={index === curveDraft.length - 1}
                    style:left="{(curvePointX(point.lux) / CURVE_PLOT_WIDTH) * 100}%"
                  >
                    {point.lux}
                  </span>
                {/each}
              </div>
              <div class="curve-caption" aria-hidden="true">
                <span>Pitch Black</span>
                <span>Ambient light (lux)</span>
                <span>Daylight</span>
              </div>
            </div>
          </section>
        {/if}

        <section class="panel network-panel" aria-labelledby="network-title">
          <div class="panel-heading">
            <div>
              <h3 id="network-title">Wi-Fi</h3>
            </div>
            {#if status.wifi.connected && status.wifi.rssi !== undefined}
              <div class="signal-reading">
                <strong>{status.wifi.rssi} dBm</strong>
                <span>{signalStrength(status.wifi.rssi)}</span>
              </div>
            {/if}
          </div>
          <div class="network-summary">
            {#if status.wifi.connected}
              <Wifi size={21} strokeWidth={2} />
              <div>
                <strong>{status.wifi.ssid}</strong>
                <a class="device-address" href={`http://${deviceAddress()}`} target="_blank" rel="noreferrer">
                  http://{deviceAddress()}
                </a>
              </div>
            {:else}
              <WifiOff size={21} strokeWidth={2} />
              <div>
                <strong>Not connected</strong><span>Saved networks will be retried automatically.</span>
              </div>
            {/if}
          </div>

          <div class="saved-networks">
            {#if status.wifi.savedNetworks.length > 0}
              <ul>
                {#each status.wifi.savedNetworks as networkName}
                  <li>
                    <span>{networkName}</span>
                    <button
                      class="icon-button danger-button"
                      type="button"
                      onclick={() => void forgetWifi(networkName)}
                      disabled={busyAction === "wifi-forget"}
                      aria-label={`Forget ${networkName}`}
                      title={`Forget ${networkName}`}
                    >
                      <Trash2 size={16} />
                    </button>
                  </li>
                {/each}
              </ul>
            {:else}
              <p class="empty-list">No saved networks</p>
            {/if}
          </div>
        </section>
      </div>

      <footer class="device-footer">
        <span>Uptime {formatUptime(status.device.uptime)}</span>
        <span>{status.device.firmware} {status.device.version}</span>
      </footer>
    {/if}
  </main>
</div>
