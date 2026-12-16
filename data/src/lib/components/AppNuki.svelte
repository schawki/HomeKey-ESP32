<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { notifications } from '$lib/stores/notifications.svelte.js';
	import { rebootDevice } from '$lib/services/api';
	import { p } from 'sv-router/generated';

	type NukiStatus = {
		supported: boolean;
		enabled: boolean;
		enabledAfterReboot: boolean;
		pinSet: boolean;
		paired: boolean;
		pairing: boolean;
		rssi: number;
		lastBeaconAgeS: number;
		bleAddress: string;
		lastAction: string;
		lastResult: string;
		lastSource: string;
		lastActionAgeS: number;
		lastErrorCode?: number;
		lastError?: string;
	};

	function hex(code: number) {
		return '0x' + code.toString(16).toUpperCase().padStart(2, '0');
	}

	let status = $state<NukiStatus | null>(null);
	let loadError = $state('');
	let enabled = $state(false);
	let pin = $state('');
	let busy = $state(false);
	let timer: ReturnType<typeof setInterval> | undefined;

	async function loadStatus(initial = false) {
		try {
			const res = await fetch('/nuki');
			if (!res.ok) throw new Error(`HTTP ${res.status}`);
			status = (await res.json()) as NukiStatus;
			loadError = '';
			if (initial) enabled = status.enabledAfterReboot;
		} catch (e) {
			loadError = e instanceof Error ? e.message : 'Unknown error';
		}
	}

	async function send(body: Record<string, unknown>) {
		busy = true;
		try {
			const res = await fetch('/nuki', {
				method: 'POST',
				headers: { 'Content-Type': 'application/json' },
				body: JSON.stringify(body)
			});
			const result = await res.json();
			if (res.ok && result.success) {
				notifications.addSuccess(result.message);
			} else {
				notifications.addError(result.message || result.error || 'Request failed');
			}
		} catch (e) {
			notifications.addError(e instanceof Error ? e.message : 'Request failed');
		} finally {
			busy = false;
			await loadStatus();
		}
	}

	function save(event: Event) {
		event.preventDefault();
		send({ cmd: 'save', enabled, pin }).then(() => (pin = ''));
	}

	function unpair() {
		if (confirm('Remove the pairing data from this reader? The reader will no longer be able to operate the lock.')) {
			send({ cmd: 'unpair' });
		}
	}

	function testAction(action: string) {
		if (confirm(`Send "${action}" to the lock now?`)) {
			send({ cmd: 'action', action });
		}
	}

	function ago(seconds: number) {
		if (seconds < 60) return `${seconds} s ago`;
		if (seconds < 3600) return `${Math.floor(seconds / 60)} min ago`;
		return `${Math.floor(seconds / 3600)} h ago`;
	}

	let running = $derived(!!status && status.supported && status.enabled);
	let needsReboot = $derived(!!status && status.supported && status.enabled !== status.enabledAfterReboot);

	onMount(() => {
		loadStatus(true);
		timer = setInterval(() => loadStatus(), 2000);
	});
	onDestroy(() => clearInterval(timer));
</script>

<div class="w-full py-6">
	<div class="mb-6">
		<h1 class="text-2xl font-bold text-base-content">Nuki</h1>
		<p class="text-base-content/60">
			Operate a Nuki smart lock directly over Bluetooth, without Home Assistant or the network. The reader registers on the
			lock as an app (like a phone running the Nuki app) and only connects when an action is sent.
		</p>
	</div>

	{#if loadError}
		<div class="alert alert-error max-w-4xl mb-4">Could not load the Nuki status: {loadError}</div>
	{/if}

	{#if status && !status.supported}
		<div class="alert alert-warning max-w-4xl">
			This firmware build has no Bluetooth support. Nuki support is only available in the ESP32-S3 build of this fork.
		</div>
	{:else if status}
		<div class="space-y-4 max-w-4xl">
			<!-- Status -->
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4">
					<h2 class="text-lg font-semibold mb-1">Status</h2>
					<div class="grid grid-cols-1 md:grid-cols-2 gap-2 text-sm">
						<div>Link: <span class="font-medium">{running ? 'running' : 'disabled'}</span></div>
						<div>
							Pairing:
							<span class="font-medium {status.paired ? 'text-success' : 'text-warning'}">
								{status.pairing ? 'in progress…' : status.paired ? 'paired' : 'not paired'}
							</span>
						</div>
						{#if status.paired}
							<div>Lock address: <span class="font-mono">{status.bleAddress}</span></div>
							<div>
								Signal: {status.rssi !== 0 ? `${status.rssi} dBm` : 'no beacon yet'}
								{#if status.lastBeaconAgeS > 0}<span class="text-base-content/60">({ago(status.lastBeaconAgeS)})</span>{/if}
							</div>
						{/if}
						<div>Security PIN: <span class="font-medium">{status.pinSet ? 'set' : 'not set'}</span></div>
						{#if status.lastAction}
							<div>
								Last action:
								<span class="font-medium {status.lastResult === 'success' ? '' : 'text-error'}">
									{status.lastAction} → {status.lastResult}{#if status.lastErrorCode !== undefined && status.lastErrorCode >= 0}
										({status.lastError}, {hex(status.lastErrorCode)}){/if}
								</span>
								<span class="text-base-content/60">({status.lastSource}, {ago(status.lastActionAgeS)})</span>
							</div>
						{/if}
					</div>
					{#if needsReboot}
						<div class="alert alert-info mt-3 text-sm">
							Reboot the device to {status.enabledAfterReboot ? 'start' : 'stop'} the Nuki link.
							<button type="button" class="btn btn-sm" onclick={() => rebootDevice()}>Reboot now</button>
						</div>
					{/if}
				</div>
			</div>

			<!-- Settings -->
			<form class="card bg-base-200 shadow-xl" onsubmit={save}>
				<div class="card-body p-4 space-y-3">
					<h2 class="text-lg font-semibold mb-1">Settings</h2>
					<label class="flex items-center justify-between gap-4">
						<span>
							<span class="font-medium">Enable Nuki link</span>
							<span class="block text-xs text-base-content/60">Turns on Bluetooth. Takes effect after a reboot.</span>
						</span>
						<input type="checkbox" class="toggle toggle-primary" bind:checked={enabled} />
					</label>
					<label class="form-control w-full max-w-xs">
						<span class="label-text font-medium">Lock security PIN (Ultra / 5th gen)</span>
						<input
							type="password"
							inputmode="numeric"
							autocomplete="off"
							maxlength="6"
							class="input input-bordered input-sm"
							placeholder={status.pinSet ? 'unchanged' : '6 digits'}
							bind:value={pin}
						/>
						<span class="label-text-alt text-base-content/60">The 6-digit PIN set in the Nuki app. Required to pair an Ultra.</span>
					</label>
					<div>
						<button type="submit" class="btn btn-sm btn-primary" disabled={busy}>Save</button>
					</div>
				</div>
			</form>

			<!-- Pairing -->
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4 space-y-3">
					<h2 class="text-lg font-semibold mb-1">Pairing</h2>
					<ol class="list-decimal list-inside text-sm text-base-content/80 space-y-1">
						<li>In the Nuki app, make sure "Bluetooth pairing" is allowed (Settings → Features & Configuration → Button and LED).</li>
						<li>Enter the security PIN above and save.</li>
						<li>Click "Start pairing", then hold the button on the lock until its LED ring lights up and stays on.</li>
					</ol>
					<div class="flex flex-wrap gap-2">
						<button type="button" class="btn btn-sm btn-primary" disabled={busy || !running || status.paired || status.pairing} onclick={() => send({ cmd: 'pair' })}>
							Start pairing
						</button>
						<button type="button" class="btn btn-sm btn-outline btn-error" disabled={busy || !running || !status.paired} onclick={unpair}>
							Remove pairing
						</button>
					</div>
				</div>
			</div>

			<!-- Test -->
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4 space-y-3">
					<h2 class="text-lg font-semibold mb-1">Test</h2>
					<p class="text-sm text-base-content/60">Sends the action to the lock right away.</p>
					<div class="flex flex-wrap gap-2">
						<button type="button" class="btn btn-sm btn-outline" disabled={busy || !running || !status.paired} onclick={() => testAction('unlock')}>Unlock</button>
						<button type="button" class="btn btn-sm btn-outline" disabled={busy || !running || !status.paired} onclick={() => testAction('lock')}>Lock</button>
					</div>
				</div>
			</div>

			<!-- How to use -->
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4 space-y-2 text-sm">
					<h2 class="text-lg font-semibold mb-1">Opening the lock with a HomeKey</h2>
					<p>
						Go to <a class="link" href={p('/automations')}>Automations</a> and add a rule: trigger "NFC tap" with type
						"homekey" and result "success", action "Nuki lock action" → "unlock". Optionally filter on an issuer to
						allow only some people, and set a suffix (for example their name) to see it in the Nuki app's activity log.
					</p>
				</div>
			</div>
		</div>
	{/if}
</div>
