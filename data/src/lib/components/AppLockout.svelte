<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { notifications } from '$lib/stores/notifications.svelte.js';
	import { rebootDevice } from '$lib/services/api';

	type LockoutStatus = {
		locked: boolean;
		reason: string;
		lockedAgeS: number;
		tamper: 'disabled' | 'closed' | 'open' | 'maintenance' | 'error';
		tamperError: string;
		maintenanceLeftS: number;
		mqttConfigured: boolean;
		haReachable: boolean;
		haUnreachableS: number;
		suspension: 'none' | 'fingerprints' | 'everything';
		blockedAttempts: number;
		lastAttempt: string;
		lastAttemptAgeS: number;
		blockHomeKey: boolean;
		blockFingerprint: boolean;
		blockTag: boolean;
		allowHaUnlock: boolean;
		haLossPolicy: number;
		haLossTimeoutMin: number;
		tamperPin: number;
		maintenanceMin: number;
	};

	let status = $state<LockoutStatus | null>(null);
	let fingerprintEnabled = $state(false);
	let busy = $state(false);
	let timer: ReturnType<typeof setInterval> | undefined;

	// editable settings
	let blockHomeKey = $state(true);
	let blockFingerprint = $state(true);
	let blockTag = $state(true);
	let allowHaUnlock = $state(false);
	let haLossPolicy = $state(0);
	let haLossTimeoutMin = $state(10);
	let tamperEnabled = $state(false);
	let tamperPin = $state<number | null>(null);
	let maintenanceMin = $state(15);
	let bootTamperPin = $state(255);

	const REASONS: Record<string, string> = {
		tamper: 'the reader enclosure was opened (tamper switch)',
		home_assistant: 'Home Assistant asked for it',
		web: 'locked from this page'
	};

	async function load(initial = false) {
		try {
			const res = await fetch('/lockout', { cache: 'no-store' });
			if (!res.ok) return;
			status = (await res.json()) as LockoutStatus;
			if (initial) {
				blockHomeKey = status.blockHomeKey;
				blockFingerprint = status.blockFingerprint;
				blockTag = status.blockTag;
				allowHaUnlock = status.allowHaUnlock;
				haLossPolicy = status.haLossPolicy;
				haLossTimeoutMin = status.haLossTimeoutMin;
				tamperEnabled = status.tamperPin !== 255;
				tamperPin = status.tamperPin === 255 ? null : status.tamperPin;
				bootTamperPin = status.tamper === 'disabled' || status.tamper === 'error' ? 255 : status.tamperPin;
				maintenanceMin = status.maintenanceMin;
			}
		} catch {
			/* ignore */
		}
		if (initial) {
			try {
				const res = await fetch('/fingerprint', { cache: 'no-store' });
				if (res.ok) fingerprintEnabled = !!(await res.json()).enabled;
			} catch {
				/* ignore */
			}
		}
	}

	async function send(body: Record<string, unknown>, confirmText?: string) {
		if (confirmText && !confirm(confirmText)) return;
		busy = true;
		try {
			const res = await fetch('/lockout', {
				method: 'POST',
				headers: { 'Content-Type': 'application/json' },
				body: JSON.stringify(body)
			});
			const data = await res.json();
			if (res.ok && data.success) notifications.addSuccess(data.message);
			else notifications.addError(data.error || data.message || 'Request failed');
		} catch (e) {
			notifications.addError(e instanceof Error ? e.message : 'Request failed');
		} finally {
			busy = false;
			await load();
		}
	}

	function save(event: Event) {
		event.preventDefault();
		if (tamperEnabled && (tamperPin === null || Number.isNaN(tamperPin))) {
			notifications.addError('Choose the pin of the tamper switch, or turn it off.');
			return;
		}
		send({
			cmd: 'save',
			blockHomeKey,
			blockFingerprint,
			blockTag,
			allowHaUnlock,
			haLossPolicy: Number(haLossPolicy),
			haLossTimeoutMin: Number(haLossTimeoutMin),
			tamperPin: tamperEnabled ? Number(tamperPin) : 255,
			maintenanceMin: Number(maintenanceMin)
		});
	}

	function duration(seconds: number) {
		if (seconds < 60) return `${seconds} s`;
		if (seconds < 3600) return `${Math.floor(seconds / 60)} min`;
		if (seconds < 86400) return `${Math.floor(seconds / 3600)} h ${Math.floor((seconds % 3600) / 60)} min`;
		return `${Math.floor(seconds / 86400)} d`;
	}

	function attemptText(json: string) {
		try {
			const a = JSON.parse(json);
			const who = a.person ? `${a.person}${a.credential ? ` (${a.credential})` : ''}` : '';
			const what =
				a.method === 'homekey'
					? who
						? `HomeKey, ${who}`
						: `HomeKey (issuer ${a.issuerId}, device ${a.endpointId})`
					: a.method === 'tag'
						? who
							? `NFC tag, ${who}`
							: a.uid
								? `NFC tag ${a.uid}`
								: 'unknown NFC tag'
						: a.method === 'fingerprint'
							? `fingerprint #${a.fingerId}`
							: a.method;
			return what;
		} catch {
			return json;
		}
	}

	let pinChanged = $derived(!!status && status.tamperPin !== bootTamperPin);

	onMount(() => {
		load(true);
		timer = setInterval(() => load(), 3000);
	});
	onDestroy(() => clearInterval(timer));
</script>

<div class="w-full max-w-4xl space-y-4 pb-6">
	<div>
		<h1 class="text-2xl font-bold">Lockout</h1>
		<p class="text-base-content/60">
			Refuses openings by this reader when there is a sign of intrusion: the reader enclosure was opened, or Home
			Assistant asked for it. A lockout survives power cuts and reboots. Openings that do not go through this reader (key,
			lock app, lock button) are not affected.
		</p>
	</div>

	{#if status}
		<!-- Status -->
		<div class="card bg-base-200 shadow-xl">
			<div class="card-body p-4 space-y-2">
				<h2 class="text-lg font-semibold">Status</h2>
				{#if status.locked}
					<div class="alert alert-error">
						<div>
							<div class="font-semibold">Reader locked out: openings are refused.</div>
							<div class="text-sm">
								Reason: {REASONS[status.reason] ?? status.reason}{#if status.lockedAgeS >= 0}, {duration(status.lockedAgeS)} ago{:else}, before the last restart{/if}.
							</div>
						</div>
					</div>
				{:else if status.suspension !== 'none'}
					<div class="alert alert-warning">
						<div>
							<div class="font-semibold">
								Home Assistant unreachable for {duration(status.haUnreachableS)}: {status.suspension === 'everything'
									? 'all openings by this reader are suspended'
									: 'fingerprint openings are suspended'}.
							</div>
							<div class="text-sm">This lifts by itself when Home Assistant is back (see the setting below).</div>
						</div>
					</div>
				{:else}
					<div class="alert alert-success py-2">Normal: openings are allowed.</div>
				{/if}

				<div class="grid grid-cols-1 md:grid-cols-2 gap-2 text-sm">
					<div>
						Enclosure:
						<span class="font-medium">
							{#if status.tamper === 'disabled'}no tamper switch{:else if status.tamper === 'closed'}closed{:else if status.tamper === 'open'}<span class="text-error">open</span>{:else if status.tamper === 'maintenance'}<span class="text-warning">maintenance ({duration(status.maintenanceLeftS)} left)</span>{:else}<span class="text-error">error</span>{/if}
						</span>
					</div>
					<div>
						Home Assistant:
						<span class="font-medium">
							{#if !status.mqttConfigured}not used (MQTT not configured){:else if status.haReachable}reachable{:else}<span class="text-warning">unreachable for {duration(status.haUnreachableS)}</span>{/if}
						</span>
					</div>
					<div>
						Refused openings since boot: <span class="font-medium">{status.blockedAttempts}</span>
					</div>
					{#if status.lastAttempt}
						<div>
							Last refused: <span class="font-medium">{attemptText(status.lastAttempt)}</span>
							<span class="text-base-content/60">({duration(Math.max(0, status.lastAttemptAgeS))} ago)</span>
						</div>
					{/if}
				</div>
				{#if status.tamperError}
					<div class="alert alert-error text-sm py-2">{status.tamperError}</div>
				{/if}

				<div class="flex flex-wrap gap-2 pt-2">
					{#if status.locked}
						<button
							class="btn btn-sm btn-primary"
							disabled={busy}
							onclick={() =>
								send(
									{ cmd: 'unlock' },
									'Clear the lockout? Before doing so, make sure the enclosure was opened by you or someone you trust, and that nothing was added inside it.'
								)}>Clear lockout</button
						>
					{:else}
						<button class="btn btn-sm btn-outline btn-error" disabled={busy} onclick={() => send({ cmd: 'lock' }, 'Lock out the reader now?')}
							>Lock out now</button
						>
					{/if}
					{#if status.tamper !== 'disabled' && status.tamper !== 'error'}
						{#if status.tamper === 'maintenance'}
							<button class="btn btn-sm" disabled={busy} onclick={() => send({ cmd: 'maintenance_stop' })}>End maintenance</button>
						{:else}
							<button class="btn btn-sm" disabled={busy} onclick={() => send({ cmd: 'maintenance_start' })}
								>Maintenance ({status.maintenanceMin} min)</button
							>
						{/if}
					{/if}
				</div>
			</div>
		</div>

		<form class="space-y-4" onsubmit={save}>
			<!-- What is blocked -->
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4 space-y-2">
					<h2 class="text-lg font-semibold">What a lockout refuses</h2>
					<label class="flex items-center gap-3"><input type="checkbox" class="checkbox checkbox-sm" bind:checked={blockHomeKey} /> HomeKey</label>
					{#if fingerprintEnabled}
						<label class="flex items-center gap-3"><input type="checkbox" class="checkbox checkbox-sm" bind:checked={blockFingerprint} /> Fingerprints</label>
					{/if}
					<label class="flex items-center gap-3"><input type="checkbox" class="checkbox checkbox-sm" bind:checked={blockTag} /> NFC tags, cards, key fobs and wristbands</label>
					<p class="text-xs text-base-content/60">
						Advice: a lockout means someone may have reached the reader's wires or electronics. Fingerprints and NFC tags are
						the easiest to fake in that case; HomeKey is end-to-end encrypted between the phone and this board and is the
						hardest to fake. Leaving HomeKey allowed keeps a way in for your household, at a small risk if the board itself
						was tampered with.
					</p>
				</div>
			</div>

			<!-- Tamper switch -->
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4 space-y-2">
					<h2 class="text-lg font-semibold">Tamper switch (optional)</h2>
					<label class="flex items-center justify-between gap-4">
						<span>
							<span class="font-medium">Use a tamper switch</span>
							<span class="block text-xs text-base-content/60">
								A micro switch pressed by the enclosure lid, wired between a free pin and GND (contacts C and NO). Lid
								closed = switch pressed. Opening the lid or cutting its wires locks the reader out at once, without Home
								Assistant.
							</span>
						</span>
						<input type="checkbox" class="toggle toggle-primary" bind:checked={tamperEnabled} />
					</label>
					{#if tamperEnabled}
						<div class="flex flex-wrap gap-4">
							<label class="form-control w-40">
								<span class="label-text font-medium">Pin</span>
								<input type="number" min="0" max="48" class="input input-bordered input-sm" bind:value={tamperPin} />
							</label>
							<label class="form-control w-52">
								<span class="label-text font-medium">Maintenance duration (min)</span>
								<input type="number" min="1" max="240" class="input input-bordered input-sm" bind:value={maintenanceMin} />
							</label>
						</div>
						<p class="text-xs text-base-content/60">
							Maintenance mode lets you open the enclosure without a lockout, for a limited time. Start it from this page
							only. If the enclosure is still open when it ends, the reader locks out.
						</p>
					{/if}
				</div>
			</div>

			<!-- Home Assistant -->
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4 space-y-3">
					<h2 class="text-lg font-semibold">Home Assistant</h2>
					{#if status && !status.mqttConfigured}
						<p class="text-sm text-base-content/60">MQTT is not configured: these settings have no effect until it is.</p>
					{/if}
					<label class="flex items-center justify-between gap-4">
						<span>
							<span class="font-medium">Allow Home Assistant to clear a lockout</span>
							<span class="block text-xs text-base-content/60">
								Off (recommended): Home Assistant can lock the reader out but never clear the lockout; clearing is done on
								this page, protected by its password. On: anyone who takes control of Home Assistant or of your MQTT broker
								could clear a lockout, for example right after opening the enclosure.
							</span>
						</span>
						<input type="checkbox" class="toggle toggle-warning" bind:checked={allowHaUnlock} />
					</label>
					<div class="space-y-1">
						<span class="font-medium">When Home Assistant cannot be reached</span>
						<div class="flex flex-wrap items-center gap-3">
							<select class="select select-bordered select-sm" bind:value={haLossPolicy}>
								<option value={0}>Keep everything working (default)</option>
								{#if fingerprintEnabled}<option value={1}>Suspend fingerprints only</option>{/if}
								<option value={2}>Suspend all openings by this reader</option>
							</select>
							{#if Number(haLossPolicy) !== 0}
								<label class="flex items-center gap-2 text-sm"
									>after <input type="number" min="1" max="1440" class="input input-bordered input-sm w-20" bind:value={haLossTimeoutMin} /> min</label
								>
							{/if}
						</div>
						<p class="text-xs text-base-content/60">
							Home Assistant is the one that sees your enclosure sensor and sends lockouts; while it is unreachable (power or
							network outage, Home Assistant restart) it cannot protect the reader. "Keep everything working" keeps the door
							usable during outages (for example on a UPS), and a tamper switch still protects the enclosure.
							Suspending fingerprints closes the easiest way to fake an opening during an outage. Suspending everything is the
							safest but leaves only the key or the lock app during an outage. The suspension lifts by itself when Home
							Assistant is back; it is not stored as a lockout.
						</p>
					</div>
				</div>
			</div>

			<div class="flex flex-wrap items-center gap-2">
				<button type="submit" class="btn btn-sm btn-primary" disabled={busy}>Save</button>
				{#if pinChanged}
					<span class="text-sm text-info">The tamper switch change takes effect after a reboot.</span>
					<button type="button" class="btn btn-sm" onclick={() => rebootDevice()}>Reboot now</button>
				{/if}
			</div>
		</form>
	{/if}
</div>
