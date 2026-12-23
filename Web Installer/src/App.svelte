<script lang="ts">
  import { onMount } from "svelte";
  import { initDialogCustomizations } from "./ewt-customizations";

  type VersionId = "AKL_V1_0_0" | "AKL_V1_1_0" | "WLG_V1_0_0" | "MEL_V1_0_0" | "SYD_V1_0_0" | "SYD_V1_0_1";

  type VersionOption = {
    id: VersionId;
    label: string;
    note?: string;
  };

  const versions: VersionOption[] = [
    { id: "AKL_V1_1_0", label: "Auckland" },
    { id: "WLG_V1_0_0", label: "Wellington" },
    { id: "MEL_V1_0_0", label: "Melbourne" },
    { id: "SYD_V1_0_1", label: "Sydney" },
  ];

  const prototypeVersions: VersionOption[] = [
    { id: "AKL_V1_0_0", label: "Auckland V1.0", note: "Only 3 were sold" },
    { id: "SYD_V1_0_0", label: "Sydney V1.0", note: "Prototypes, none have been sold" },
  ];

  // Wellington has a single USB port, so it has no hint.
  const usbPorts: Record<VersionId, "left" | "right" | null> = {
    AKL_V1_1_0: "left",
    AKL_V1_0_0: "left",
    WLG_V1_0_0: null,
    MEL_V1_0_0: "left",
    SYD_V1_0_1: "right",
    SYD_V1_0_0: "right",
  };

  let selectedVersion: VersionId = "AKL_V1_1_0";
  let prototypesOpen = prototypeVersions.some((version) => version.id === selectedVersion);
  let manifestPath = getManifestPath(selectedVersion);
  let installer: HTMLElement | undefined;
  let supported = true;

  function getManifestPath(version: VersionId): string {
    return `bin/${version}/manifest.json`;
  }

  function selectVersion(version: VersionId): void {
    selectedVersion = version;
    manifestPath = getManifestPath(version);
  }

  onMount(() => {
    if (!installer) {
      return;
    }

    const updateSupportState = (): void => {
      supported = !installer?.hasAttribute("install-unsupported");
    };

    updateSupportState();
    const supportObserver = new MutationObserver(updateSupportState);
    supportObserver.observe(installer, {
      attributes: true,
      attributeFilter: ["install-unsupported"],
    });

    const stopDialogCustomizations = initDialogCustomizations();

    return () => {
      supportObserver.disconnect();
      stopDialogCustomizations();
    };
  });
</script>

<svelte:head>
  <title>Train Map Setup</title>
</svelte:head>

{#snippet versionOption(version: VersionOption)}
  <button
    type="button"
    class="option"
    aria-pressed={selectedVersion === version.id}
    onclick={() => selectVersion(version.id)}
  >
    <span class="option-text">
      <span>{version.label}</span>
      {#if version.note}
        <small>{version.note}</small>
      {/if}
    </span>
  </button>
{/snippet}

<div class="content">
  <header class="header">
    <p class="eyebrow">Kea Studios</p>
    <h1>Train Map Setup</h1>
    <p class="lede">Wi-Fi setup and firmware updates for your Live Train Map.</p>
  </header>

  <main>
    <div class="setup">
      {#if supported}
        <ol class="steps">
          <li>
            <span class="step-index">1</span>
            <div class="step-body">
              <h3>Choose your map</h3>
              <p>Select the city you have.</p>
            </div>
          </li>
          <li>
            <span class="step-index">2</span>
            <div class="step-body">
              <h3>Plug in your map</h3>
              <p>Connect it to this computer with the supplied USB cable.</p>
            </div>
          </li>
          <li>
            <span class="step-index">3</span>
            <div class="step-body">
              <h3>Select the serial port</h3>
              <p>Click Connect and select <strong>USB JTAG/serial debug unit</strong> from the port list.</p>
            </div>
          </li>
          <li>
            <span class="step-index">4</span>
            <div class="step-body">
              <h3>Connect</h3>
              <p>
                Select Connect to Wi-Fi and follow the prompts. If an update is available, you can also install it from
                the pop-up.
              </p>
            </div>
          </li>
        </ol>

        <div class="panel install">
          <div class="options" role="group" aria-label="Select your city">
            {#each versions as version (version.id)}
              {@render versionOption(version)}
            {/each}
          </div>
          <div class="port-slot" aria-live="polite">
            {#if usbPorts[selectedVersion]}
              <p class="port-hint">
                <span>Use the <strong>{usbPorts[selectedVersion]}</strong> USB port</span>
              </p>
            {/if}
          </div>
          <details class="drawer" bind:open={prototypesOpen}>
            <summary>Prototypes and pre-production runs</summary>
            <div class="options" role="group" aria-label="Prototypes and pre-production runs">
              {#each prototypeVersions as version (version.id)}
                {@render versionOption(version)}
              {/each}
            </div>
          </details>

          <esp-web-install-button bind:this={installer} id="inst" manifest={manifestPath} improv-wifi>
            <button class="connect-btn" type="button" slot="activate">Connect</button>
            <span slot="unsupported">
              Sorry, your browser does not support Web Serial. Please use Firefox, Chrome, or Edge.
            </span>
            <span slot="not-allowed">This tool requires HTTPS. Please use a secure connection.</span>
          </esp-web-install-button>
        </div>
      {:else}
        <div class="panel unsupported">
          <h2>Web Serial is unavailable</h2>
          <p>Please open this installer in Firefox, Chrome, or Edge.</p>
        </div>
      {/if}

      <p class="help">
        Need help? Quick start guides:
        <a href="https://keastudios.co.nz/akl-ltm-quick-start/" target="_blank" rel="noreferrer">Auckland</a>,
        <a href="https://keastudios.co.nz/wlg-ltm-quick-start/" target="_blank" rel="noreferrer">Wellington</a>,
        <a href="https://keastudios.co.nz/mel-ltm-quick-start/" target="_blank" rel="noreferrer">Melbourne</a>,
        <a href="https://keastudios.co.nz/syd-ltm-quick-start/" target="_blank" rel="noreferrer">Sydney</a>.
      </p>
    </div>

    <section class="updates">
      <details class="updates-toggle">
        <summary>
          <h2>Update Changes</h2>
        </summary>
        <div class="cards">
          <article class="card card-featured">
            <span class="caption">V1.5.1 December 2026</span>
            <h3>Sydney is here</h3>
            <p>Sydney maps are now available, and every city's timetable is updated to 23/12/2026.</p>
            <ul>
              <li>
                Fixes a niche daylight saving bug for maps set up in a different time zone, e.g. a Melbourne map in New
                Zealand.
              </li>
              <li>Lays the groundwork for modular maps that connect to Sydney.</li>
              <li>Improvements to the Visit Device page.</li>
            </ul>
          </article>
          <article class="card">
            <span class="caption">V1.4.1 September 2026</span>
            <h3>Updated timetables</h3>
            <p>
              All cities get updated timetables for offline mode: the new CRL timetable for Auckland, the pink Bayside
              line for Melbourne, and the shortened Melling line for Wellington.
            </p>
          </article>
          <article class="card">
            <span class="caption">V1.4.0 August 2026</span>
            <h3>Smooth and configurable</h3>
            <p>
              Fade transitions and fine-grained control on the new device page. Press <strong>Visit Device</strong> from the
              pop-up. This page lets you set a time for your map to turn off and manually control the ambient light curve.
            </p>
          </article>
          <article class="card">
            <span class="caption">V1.3.0</span>
            <h3>Melbourne maps are here</h3>
            <p>Realtime train tracking across the Metro network, with the ESP32-S3 chip.</p>
          </article>
          <article class="card">
            <span class="caption">V1.2.2</span>
            <h3>Auckland has a fourth mode</h3>
            <p>
              Show realtime trains while hiding purple out-of-service trains. Long press the power button to cycle
              modes.
            </p>
          </article>
        </div>
      </details>
    </section>
  </main>

  <footer>
    Powered by <a href="https://esphome.github.io/esp-web-tools/" target="_blank" rel="noreferrer">ESP Web Tools</a>
  </footer>
</div>
