<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { notifications } from '$lib/stores/notifications.svelte.js';
	import { rebootDevice } from '$lib/services/api';

	type FingerprintStatus = {
		enabled: boolean;
		enabledAfterReboot: boolean;
		rxPin: number;
		txPin: number;
		sensorFound: boolean;
		error: string;
		templateCount: number;
		lastResult: string;
		lastId: number;
		lastScore: number;
		lastScanAgeS: number;
	};

	let status = $state<FingerprintStatus | null>(null);
	let enabled = $state(false);
	let rxPin = $state<number | null>(null);
	let txPin = $state<number | null>(null);
	let busy = $state(false);
	let timer: ReturnType<typeof setInterval> | undefined;

	async function load(initial = false) {
		try {
			const res = await fetch('/fingerprint', { cache: 'no-store' });
			if (!res.ok) return;
			status = (await res.json()) as FingerprintStatus;
			if (initial) {
				enabled = status.enabledAfterReboot;
				rxPin = status.rxPin === 255 ? null : status.rxPin;
				txPin = status.txPin === 255 ? null : status.txPin;
			}
		} catch {
			/* ignore */
		}
	}

	async function save(event: Event) {
		event.preventDefault();
		busy = true;
		try {
			const res = await fetch('/fingerprint', {
				method: 'POST',
				headers: { 'Content-Type': 'application/json' },
				body: JSON.stringify({ cmd: 'save', enabled, rxPin: rxPin ?? 255, txPin: txPin ?? 255 })
			});
			const body = await res.json();
			if (res.ok && body.success) notifications.addSuccess(body.message);
			else notifications.addError(body.error || body.message || 'Could not save');
		} catch (e) {
			notifications.addError(e instanceof Error ? e.message : 'Could not save');
		} finally {
			busy = false;
			await load();
		}
	}

	function ago(seconds: number) {
		if (seconds < 60) return `${seconds} s ago`;
		if (seconds < 3600) return `${Math.floor(seconds / 60)} min ago`;
		return `${Math.floor(seconds / 3600)} h ago`;
	}

	let needsReboot = $derived(
		!!status && (status.enabled !== status.enabledAfterReboot || (status.enabled && (status.rxPin !== (rxPin ?? 255) || status.txPin !== (txPin ?? 255))))
	);

	onMount(() => {
		load(true);
		timer = setInterval(() => load(), 3000);
	});
	onDestroy(() => clearInterval(timer));
</script>

<form class="card bg-base-200 shadow-xl" onsubmit={save}>
	<div class="card-body p-4 space-y-3">
		<h2 class="text-lg font-semibold mb-1">Fingerprint sensor (R503)</h2>
		<p class="text-sm text-base-content/60">
			A Grow R503 (or compatible) sensor on a serial port. The sensor stores the fingers and does the matching; use the
			"Fingerprint" trigger in Automations to act on a recognized finger. Keep its wires out of reach: the sensor's
			answers are not encrypted.
		</p>

		{#if status}
			<div class="grid grid-cols-1 md:grid-cols-2 gap-2 text-sm">
				<div>
					Sensor:
					<span class="font-medium {status.enabled ? (status.sensorFound ? 'text-success' : 'text-warning') : ''}">
						{#if !status.enabled}disabled{:else if status.error}not started{:else if status.sensorFound}connected{:else}not answering{/if}
					</span>
				</div>
				{#if status.enabled && status.sensorFound && status.templateCount >= 0}
					<div>Enrolled fingers: <span class="font-medium">{status.templateCount}</span></div>
				{/if}
				{#if status.lastResult}
					<div>
						Last finger:
						<span class="font-medium">
							{status.lastResult === 'match' ? `recognized (#${status.lastId}, score ${status.lastScore})` : 'not recognized'}
						</span>
						<span class="text-base-content/60">({ago(status.lastScanAgeS)})</span>
					</div>
				{/if}
			</div>
			{#if status.error}
				<div class="alert alert-error text-sm py-2">{status.error}</div>
			{/if}
		{/if}

		<label class="flex items-center justify-between gap-4">
			<span>
				<span class="font-medium">Enable fingerprint sensor</span>
				<span class="block text-xs text-base-content/60">Takes effect after a reboot.</span>
			</span>
			<input type="checkbox" class="toggle toggle-primary" bind:checked={enabled} />
		</label>
		<div class="flex flex-wrap gap-4">
			<label class="form-control w-40">
				<span class="label-text font-medium">RX pin (sensor TX)</span>
				<input type="number" min="0" max="48" class="input input-bordered input-sm" bind:value={rxPin} />
			</label>
			<label class="form-control w-40">
				<span class="label-text font-medium">TX pin (sensor RX)</span>
				<input type="number" min="0" max="48" class="input input-bordered input-sm" bind:value={txPin} />
			</label>
		</div>
		<div class="flex flex-wrap items-center gap-2">
			<button type="submit" class="btn btn-sm btn-primary" disabled={busy}>Save</button>
			{#if needsReboot}
				<span class="text-sm text-info">Reboot to apply.</span>
				<button type="button" class="btn btn-sm" onclick={() => rebootDevice()}>Reboot now</button>
			{/if}
		</div>
	</div>
</form>
