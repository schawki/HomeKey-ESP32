<script lang="ts">
	import { notifications } from '$lib/stores/notifications.svelte.js';
	import { systemInfo } from '$lib/stores/system.svelte.js';

	// Export / import of the device settings as a JSON file.
	//
	// Never included: HomeKey / Apple Home pairing data, Nuki pairing keys and the
	// Nuki security PIN (they are not readable through these endpoints anyway),
	// and every password below. After restoring a device the Apple Home and Nuki
	// pairings have to be done again; passwords keep their current values.
	const FORMAT = 'homekey-esp32-config';
	const FORMAT_VERSION = 1;
	const SECTIONS = ['actions', 'automation', 'mqtt', 'misc'] as const;
	type Section = (typeof SECTIONS)[number];
	// Applying these sections makes the device reboot right away.
	const REBOOTING: string[] = ['mqtt', 'misc'];
	const reboots = (section: string) => REBOOTING.includes(section);
	const EXCLUDED: Partial<Record<Section, string[]>> = {
		mqtt: ['mqttPassword'],
		misc: ['webPassword', 'otaPasswd', 'accessPointPassword', 'setupCode']
	};
	const LABELS: Record<Section | 'nuki', string> = {
		actions: 'Actions',
		automation: 'Automation rules',
		mqtt: 'MQTT',
		misc: 'System settings',
		nuki: 'Nuki link (on/off)'
	};

	type Config = Record<string, unknown>;
	type BackupFile = {
		format: string;
		version: number;
		exportedAt?: string;
		device?: string;
		firmware?: string;
		sections: Partial<Record<Section, Config>> & { nuki?: { enabled?: boolean } };
	};
	type PlanItem = { section: Section | 'nuki'; changes: Config; count: number };

	let busy = $state(false);
	let progress = $state('');
	let fileInput: HTMLInputElement | undefined = $state();
	let loaded = $state<BackupFile | null>(null);
	let plan = $state<PlanItem[]>([]);

	async function readSection(section: Section): Promise<Config> {
		const res = await fetch(`/config?type=${section}`);
		const body = await res.json();
		if (!res.ok || !body.success) throw new Error(body.error || `Could not read ${section} settings`);
		return body.data as Config;
	}

	async function readNukiEnabled(): Promise<boolean | undefined> {
		try {
			const res = await fetch('/nuki');
			if (!res.ok) return undefined;
			const s = await res.json();
			return s.supported ? !!s.enabledAfterReboot : undefined;
		} catch {
			return undefined;
		}
	}

	function stripSecrets(section: Section, data: Config): Config {
		const out: Config = { ...data };
		for (const key of EXCLUDED[section] ?? []) delete out[key];
		return out;
	}

	function ruleCount(automation: Config | undefined): number {
		try {
			const raw = automation?.rulesJson;
			if (typeof raw !== 'string' || !raw) return 0;
			const parsed = JSON.parse(raw);
			return Array.isArray(parsed?.rules) ? parsed.rules.length : 0;
		} catch {
			return 0;
		}
	}

	async function exportConfig() {
		busy = true;
		try {
			const sections: BackupFile['sections'] = {};
			for (const s of SECTIONS) sections[s] = stripSecrets(s, await readSection(s));
			const nukiEnabled = await readNukiEnabled();
			if (nukiEnabled !== undefined) sections.nuki = { enabled: nukiEnabled };
			const file: BackupFile = {
				format: FORMAT,
				version: FORMAT_VERSION,
				exportedAt: new Date().toISOString(),
				device: systemInfo.deviceName,
				firmware: systemInfo.version,
				sections
			};
			const blob = new Blob([JSON.stringify(file, null, 2)], { type: 'application/json' });
			const url = URL.createObjectURL(blob);
			const a = document.createElement('a');
			const date = new Date().toISOString().slice(0, 10);
			a.href = url;
			a.download = `${systemInfo.deviceName || 'homekey'}-config-${date}.json`;
			document.body.appendChild(a);
			a.click();
			a.remove();
			URL.revokeObjectURL(url);
			notifications.addSuccess('Settings exported');
		} catch (e) {
			notifications.addError(e instanceof Error ? e.message : 'Export failed');
		} finally {
			busy = false;
		}
	}

	// Only the keys that exist on this device and differ from its current values
	// are sent; secrets are dropped even if someone added them to the file.
	async function buildPlan(file: BackupFile): Promise<PlanItem[]> {
		const items: PlanItem[] = [];
		for (const s of SECTIONS) {
			const wanted = file.sections[s];
			if (!wanted || typeof wanted !== 'object') continue;
			const current = await readSection(s);
			const changes: Config = {};
			for (const [key, value] of Object.entries(stripSecrets(s, wanted))) {
				if (!(key in current)) continue;
				if (JSON.stringify(current[key]) !== JSON.stringify(value)) changes[key] = value;
			}
			items.push({ section: s, changes, count: Object.keys(changes).length });
		}
		const nuki = file.sections.nuki;
		if (nuki && typeof nuki.enabled === 'boolean') {
			const current = await readNukiEnabled();
			if (current !== undefined) {
				const changed = current !== nuki.enabled;
				items.push({ section: 'nuki', changes: changed ? { enabled: nuki.enabled } : {}, count: changed ? 1 : 0 });
			}
		}
		return items;
	}

	async function onFileSelected(event: Event) {
		const input = event.currentTarget as HTMLInputElement;
		const f = input.files?.[0];
		loaded = null;
		plan = [];
		if (!f) return;
		busy = true;
		try {
			const parsed = JSON.parse(await f.text()) as BackupFile;
			if (parsed?.format !== FORMAT || typeof parsed.sections !== 'object') {
				throw new Error('This file is not a HomeKey-ESP32 settings export.');
			}
			if (parsed.version > FORMAT_VERSION) {
				throw new Error('This file was made by a newer firmware. Update this device first.');
			}
			plan = await buildPlan(parsed);
			loaded = parsed;
		} catch (e) {
			notifications.addError(e instanceof Error ? e.message : 'Could not read the file');
			input.value = '';
		} finally {
			busy = false;
		}
	}

	function cancelImport() {
		loaded = null;
		plan = [];
		if (fileInput) fileInput.value = '';
	}

	const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

	async function waitForDevice() {
		await sleep(4000);
		const deadline = Date.now() + 90_000;
		while (Date.now() < deadline) {
			try {
				const res = await fetch('/nuki', { cache: 'no-store' });
				if (res.ok) return;
			} catch {
				/* still rebooting */
			}
			await sleep(2000);
		}
		throw new Error('The device did not come back after rebooting. Reload the page and check the settings.');
	}

	async function applySection(item: PlanItem) {
		if (item.section === 'nuki') {
			const res = await fetch('/nuki', {
				method: 'POST',
				headers: { 'Content-Type': 'application/json' },
				body: JSON.stringify({ cmd: 'save', enabled: item.changes.enabled, pin: '' })
			});
			const body = await res.json();
			if (!res.ok || !body.success) throw new Error(body.message || 'Could not save the Nuki setting');
			return;
		}
		const res = await fetch(`/config/save?type=${item.section}`, {
			method: 'POST',
			headers: { 'Content-Type': 'application/json' },
			body: JSON.stringify(item.changes)
		});
		const body = await res.json().catch(() => ({}));
		if (!res.ok || !body.success) throw new Error(body.error || `Could not save ${LABELS[item.section]}`);
	}

	async function importConfig() {
		const todo = plan.filter((p) => p.count > 0);
		if (todo.length === 0) {
			notifications.addInfo('Nothing to import: this device already has these settings.');
			cancelImport();
			return;
		}
		const rebootCount = todo.filter((p) => reboots(p.section));
		const msg =
			`Apply ${todo.map((p) => LABELS[p.section]).join(', ')} from this file?` +
			(rebootCount.length ? `\n\nThe device will reboot ${rebootCount.length === 1 ? 'once' : `${rebootCount.length} times`} during the import.` : '');
		if (!confirm(msg)) return;

		busy = true;
		try {
			// Sections that apply live first, the ones that reboot the device last.
			const ordered = [
				...todo.filter((p) => !reboots(p.section)),
				...todo.filter((p) => reboots(p.section))
			];
			const needsRebootForNuki = ordered.some((p) => p.section === 'nuki');
			let rebooted = false;
			for (const item of ordered) {
				progress = `Applying ${LABELS[item.section]}…`;
				await applySection(item);
				if (reboots(item.section)) {
					progress = 'Waiting for the device to reboot…';
					await waitForDevice();
					rebooted = true;
				}
			}
			notifications.addSuccess('Settings imported');
			if (needsRebootForNuki && !rebooted) {
				notifications.addInfo('Reboot the device to apply the Nuki link setting.');
			}
			cancelImport();
		} catch (e) {
			notifications.addError(e instanceof Error ? e.message : 'Import failed');
		} finally {
			busy = false;
			progress = '';
		}
	}

	let otherDevice = $derived(!!loaded?.device && !!systemInfo.deviceName && loaded.device !== systemInfo.deviceName);
</script>

<div class="card bg-base-200 shadow-xl">
	<div class="card-body p-4 space-y-3">
		<h2 class="text-lg font-semibold mb-1">Backup &amp; restore settings</h2>
		<p class="text-sm text-base-content/60">
			Saves the hardware, MQTT, actions, automation rules and Nuki link settings to a file, to restore them after a full
			reflash. Passwords, the HomeKit setup code and all pairing keys (Apple Home, HomeKey, Nuki) are never included:
			after a full reflash, add the device to Apple Home and pair the Nuki again, and re-enter the passwords.
		</p>

		<div class="flex flex-wrap items-center gap-2">
			<button type="button" class="btn btn-sm btn-outline" disabled={busy} onclick={exportConfig}>Export settings</button>
			<label class="btn btn-sm btn-outline {busy ? 'btn-disabled' : ''}">
				Import settings…
				<input bind:this={fileInput} type="file" accept="application/json,.json" class="hidden" disabled={busy} onchange={onFileSelected} />
			</label>
			{#if progress}
				<span class="text-sm flex items-center gap-2"><span class="loading loading-spinner loading-xs"></span>{progress}</span>
			{/if}
		</div>

		{#if loaded}
			<div class="rounded-box bg-base-100 p-3 space-y-2 text-sm">
				<div>
					File from <span class="font-medium">{loaded.device || 'unknown device'}</span>
					{#if loaded.exportedAt}<span class="text-base-content/60">, {new Date(loaded.exportedAt).toLocaleString()}</span>{/if}
					{#if loaded.firmware}<span class="text-base-content/60">, firmware {loaded.firmware}</span>{/if}
				</div>
				{#if otherDevice}
					<div class="alert alert-warning text-sm py-2">
						This file comes from another device. Importing it also copies its device name and MQTT client ID: two
						devices with the same MQTT client ID disconnect each other. Change them afterwards if both stay in use.
					</div>
				{/if}
				<ul class="space-y-1">
					{#each plan as item (item.section)}
						<li>
							<span class="font-medium">{LABELS[item.section]}:</span>
							{#if item.count === 0}
								<span class="text-base-content/60">already the same</span>
							{:else if item.section === 'automation'}
								replaced ({ruleCount(loaded.sections.automation)} rule(s) in the file)
							{:else if item.section === 'nuki'}
								{item.changes.enabled ? 'turned on' : 'turned off'} (after a reboot)
							{:else}
								{item.count} setting(s) changed{reboots(item.section) ? ', reboots the device' : ''}
							{/if}
						</li>
					{/each}
				</ul>
				<div class="flex gap-2">
					<button type="button" class="btn btn-sm btn-primary" disabled={busy} onclick={importConfig}>Import</button>
					<button type="button" class="btn btn-sm btn-ghost" disabled={busy} onclick={cancelImport}>Cancel</button>
				</div>
			</div>
		{/if}
	</div>
</div>
