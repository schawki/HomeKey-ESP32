<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { notifications } from '$lib/stores/notifications.svelte.js';

	type Kind = 'homekey_account' | 'homekey_device' | 'tag';
	type Person = { id: number; name: string; enabled: boolean };
	type Credential = {
		id: number;
		kind: Kind;
		state: 'active' | 'disabled' | 'revoked';
		personId: number;
		label: string;
		ident: string;
		issuer: string;
		uses: number;
		lastUsedAgeS: number;
	};
	type Pending = {
		index: number;
		kind: Kind;
		ident: string;
		issuer: string;
		count: number;
		firstAgeS: number;
		lastAgeS: number;
	};
	type Recent = { ageS: number; verdict: string; allowed: boolean; summary: string };
	type Directory = {
		requireAuthorization: boolean;
		recent: Recent[];
		limits: { persons: number; credentials: number; name: number };
		persons: Person[];
		credentials: Credential[];
		pending: Pending[];
	};

	let dir = $state<Directory | null>(null);
	let busy = $state(false);
	let timer: ReturnType<typeof setInterval> | undefined;

	// Authorization form, one per pending entry (keyed by kind + issuer + ident).
	type AuthForm = { personId: number; newPerson: string; label: string; scope: 'device' | 'account' };
	let forms = $state<Record<string, AuthForm>>({});
	let newPersonName = $state('');

	const pendingKey = (p: Pending) => `${p.kind}:${p.issuer}:${p.ident}`;

	// Forms are created in load(), never while rendering (Svelte forbids state changes there).
	function formFor(p: Pending): AuthForm {
		return forms[pendingKey(p)] ?? { personId: 0, newPerson: '', label: '', scope: 'device' };
	}

	async function load() {
		try {
			const res = await fetch('/directory', { cache: 'no-store' });
			if (!res.ok) return;
			const data = (await res.json()) as Directory;
			for (const p of data.pending) {
				const key = pendingKey(p);
				if (!forms[key]) forms[key] = { personId: data.persons[0]?.id ?? 0, newPerson: '', label: '', scope: 'device' };
			}
			dir = data;
		} catch {
			/* ignore */
		}
	}

	async function send(body: Record<string, unknown>, confirmText?: string) {
		if (confirmText && !confirm(confirmText)) return false;
		busy = true;
		let ok = false;
		try {
			const res = await fetch('/directory', {
				method: 'POST',
				headers: { 'Content-Type': 'application/json' },
				body: JSON.stringify(body)
			});
			const data = await res.json();
			ok = res.ok && data.success;
			if (ok) notifications.addSuccess(data.message);
			else notifications.addError(data.error || data.message || 'Request failed');
		} catch (e) {
			notifications.addError(e instanceof Error ? e.message : 'Request failed');
		} finally {
			busy = false;
			await load();
		}
		return ok;
	}

	function duration(seconds: number) {
		if (seconds < 60) return `${seconds} s`;
		if (seconds < 3600) return `${Math.floor(seconds / 60)} min`;
		if (seconds < 86400) return `${Math.floor(seconds / 3600)} h ${Math.floor((seconds % 3600) / 60)} min`;
		return `${Math.floor(seconds / 86400)} d`;
	}

	const KIND_LABEL: Record<Kind, string> = {
		homekey_account: 'Home Key, all devices of an Apple account',
		homekey_device: 'Home Key device',
		tag: 'NFC tag'
	};

	const short = (hex: string) => (hex.length > 8 ? `${hex.slice(0, 4)}…${hex.slice(-4)}` : hex);

	function credentialsOf(personId: number) {
		return (dir?.credentials ?? []).filter((c) => c.personId === personId);
	}

	async function authorize(p: Pending) {
		const f = formFor(p);
		const body: Record<string, unknown> = { cmd: 'authorize', pending: p.index, label: f.label.trim() };
		if (f.personId > 0) body.personId = f.personId;
		else {
			if (!f.newPerson.trim()) {
				notifications.addError('Enter the name of the new person.');
				return;
			}
			body.newPerson = f.newPerson.trim();
		}
		if (p.kind === 'homekey_device') body.scope = f.scope;
		if (await send(body)) delete forms[pendingKey(p)];
	}

	async function renamePerson(person: Person) {
		const name = prompt('New name', person.name);
		if (name === null || !name.trim() || name.trim() === person.name) return;
		await send({ cmd: 'person_update', id: person.id, name: name.trim() });
	}

	async function renameCredential(c: Credential) {
		const label = prompt('New label', c.label);
		if (label === null || !label.trim() || label.trim() === c.label) return;
		await send({ cmd: 'cred_update', id: c.id, label: label.trim() });
	}

	async function transfer(c: Credential, event: Event) {
		const select = event.currentTarget as HTMLSelectElement;
		const personId = Number(select.value);
		const target = dir?.persons.find((p) => p.id === personId);
		if (!target || personId === c.personId) return;
		const ok = await send(
			{ cmd: 'cred_update', id: c.id, personId },
			`Transfer "${c.label}" to ${target.name}? It keeps opening, and its next openings are shown as ${target.name}'s. Past entries in the logs keep the old name.`
		);
		if (!ok) select.value = String(c.personId);
	}

	async function addPerson(event: Event) {
		event.preventDefault();
		if (!newPersonName.trim()) return;
		if (await send({ cmd: 'person_add', name: newPersonName.trim() })) newPersonName = '';
	}

	onMount(() => {
		load();
		timer = setInterval(() => load(), 5000);
	});
	onDestroy(() => clearInterval(timer));
</script>

<div class="w-full max-w-4xl space-y-4 pb-6">
	<div>
		<h1 class="text-2xl font-bold">Directory</h1>
		<p class="text-base-content/60">
			Who may open with this reader, and with what. Each opening is named after the person and the credential used: the
			name appears in the Nuki app's activity log and in Home Assistant.
		</p>
	</div>

	{#if dir}
		<!-- Recent openings -->
		<div class="card bg-base-200 shadow-xl">
			<div class="card-body p-4 space-y-2">
				<h2 class="text-lg font-semibold">Recent openings</h2>
				{#if dir.recent.length === 0}
					<p class="text-sm text-base-content/60">Nothing since the last restart.</p>
				{:else}
					<ul class="space-y-1 text-sm">
						{#each dir.recent as r, i (i)}
							<li class="flex items-center gap-2">
								<span class="badge badge-sm {r.allowed ? 'badge-success' : 'badge-error'}">{r.allowed ? 'opened' : 'refused'}</span>
								<span class="font-medium">{r.summary}</span>
								<span class="text-base-content/60">{duration(r.ageS)} ago</span>
							</li>
						{/each}
					</ul>
					<p class="text-xs text-base-content/60">
						The last {10} decisions, kept until the next restart. The Nuki app's activity log and Home Assistant keep the
						full history.
					</p>
				{/if}
			</div>
		</div>

		<!-- Pending -->
		<div class="card bg-base-200 shadow-xl">
			<div class="card-body p-4 space-y-3">
				<h2 class="text-lg font-semibold">Waiting for a decision</h2>
				{#if dir.pending.length === 0}
					<p class="text-sm text-base-content/60">
						Nothing waiting. To add a phone, a watch or a tag, present it once to the reader: it is refused and appears
						here, then you choose who it belongs to.
					</p>
				{:else}
					{#each dir.pending as p (pendingKey(p))}
						{@const f = formFor(p)}
						<div class="rounded-box bg-base-100 p-3 space-y-2">
							<div class="text-sm">
								<span class="font-medium">{p.kind === 'tag' ? 'Unknown NFC tag' : 'Unknown Home Key device'}</span>
								<span class="text-base-content/60">
									— {p.kind === 'tag' ? `UID ${p.ident}` : `Apple account ${short(p.issuer)}, device ${short(p.ident)}`},
									presented {p.count} time{p.count > 1 ? 's' : ''}, last {duration(p.lastAgeS)} ago
								</span>
							</div>
							<div class="flex flex-wrap items-end gap-3">
								<label class="form-control">
									<span class="label-text text-xs">Person</span>
									<select class="select select-bordered select-sm" bind:value={f.personId}>
										{#each dir.persons as person (person.id)}
											<option value={person.id}>{person.name}</option>
										{/each}
										<option value={0}>New person…</option>
									</select>
								</label>
								{#if f.personId === 0}
									<label class="form-control">
										<span class="label-text text-xs">Name</span>
										<input class="input input-bordered input-sm w-40" maxlength={dir.limits.name} bind:value={f.newPerson} />
									</label>
								{/if}
								<label class="form-control">
									<span class="label-text text-xs">Label</span>
									<input
										class="input input-bordered input-sm w-40"
										maxlength={dir.limits.name}
										placeholder={p.kind === 'tag' ? 'blue key fob' : 'iPhone'}
										bind:value={f.label}
									/>
								</label>
								{#if p.kind === 'homekey_device'}
									<label class="form-control">
										<span class="label-text text-xs">Authorize</span>
										<select class="select select-bordered select-sm" bind:value={f.scope}>
											<option value="device">this device only</option>
											<option value="account">all devices of this Apple account</option>
										</select>
									</label>
								{/if}
								<button class="btn btn-sm btn-primary" disabled={busy} onclick={() => authorize(p)}>Authorize</button>
								<button class="btn btn-sm btn-ghost" disabled={busy} onclick={() => send({ cmd: 'pending_dismiss', pending: p.index })}
									>Ignore</button
								>
							</div>
							{#if p.kind === 'homekey_device'}
								<p class="text-xs text-base-content/60">
									"This device only": the person's other devices stay refused until you authorize them. "All devices of
									this Apple account": the person's current and future iPhones and watches open; each one appears in the
									directory the first time it is used, so you can name or revoke it.
								</p>
							{:else}
								<p class="text-xs text-base-content/60">
									An NFC tag can be copied by someone who gets close to it for a moment. Prefer Home Key for people who
									have an iPhone or an Apple Watch, and revoke a tag as soon as it is lost.
								</p>
							{/if}
						</div>
					{/each}
				{/if}
			</div>
		</div>

		<!-- Persons -->
		{#each dir.persons as person (person.id)}
			<div class="card bg-base-200 shadow-xl">
				<div class="card-body p-4 space-y-2">
					<div class="flex flex-wrap items-center justify-between gap-2">
						<h2 class="text-lg font-semibold">
							{person.name}
							{#if !person.enabled}<span class="badge badge-warning ml-2">disabled</span>{/if}
						</h2>
						<div class="flex flex-wrap gap-2">
							<button class="btn btn-xs" disabled={busy} onclick={() => renamePerson(person)}>Rename</button>
							{#if person.enabled}
								<button
									class="btn btn-xs"
									disabled={busy}
									onclick={() =>
										send(
											{ cmd: 'person_update', id: person.id, enabled: false },
											`Disable ${person.name}? None of their credentials will open until you enable them again.`
										)}>Disable</button
								>
							{:else}
								<button class="btn btn-xs" disabled={busy} onclick={() => send({ cmd: 'person_update', id: person.id, enabled: true })}
									>Enable</button
								>
							{/if}
							<button
								class="btn btn-xs btn-outline btn-error"
								disabled={busy}
								onclick={() =>
									send(
										{ cmd: 'person_delete', id: person.id },
										`Delete ${person.name} and all their credentials? Their phones, watches and tags will be refused and appear again as unknown.`
									)}>Delete</button
							>
						</div>
					</div>

					{#each credentialsOf(person.id) as c (c.id)}
						<div class="flex flex-wrap items-center justify-between gap-2 rounded-box bg-base-100 p-2 text-sm">
							<div>
								<span class="font-medium">{c.label}</span>
								{#if c.state === 'disabled'}<span class="badge badge-warning badge-sm ml-1">disabled</span>{/if}
								{#if c.state === 'revoked'}<span class="badge badge-error badge-sm ml-1">revoked</span>{/if}
								<span class="block text-xs text-base-content/60">
									{KIND_LABEL[c.kind]}
									{#if c.kind === 'tag'}· UID {c.ident}{/if}
									{#if c.uses > 0}· used {c.uses} time{c.uses > 1 ? 's' : ''} since restart, last {duration(c.lastUsedAgeS)} ago{/if}
								</span>
							</div>
							<div class="flex flex-wrap items-center gap-1">
								<button class="btn btn-xs" disabled={busy} onclick={() => renameCredential(c)}>Rename</button>
								{#if c.kind === 'tag' && c.state !== 'revoked' && dir.persons.length > 1}
									<select class="select select-bordered select-xs" value={String(c.personId)} disabled={busy} onchange={(e) => transfer(c, e)}>
										{#each dir.persons as p (p.id)}
											<option value={String(p.id)}>{p.id === c.personId ? 'Transfer to…' : p.name}</option>
										{/each}
									</select>
								{/if}
								{#if c.state === 'active'}
									<button class="btn btn-xs" disabled={busy} onclick={() => send({ cmd: 'cred_update', id: c.id, state: 'disabled' })}>Disable</button>
								{:else if c.state === 'disabled'}
									<button class="btn btn-xs" disabled={busy} onclick={() => send({ cmd: 'cred_update', id: c.id, state: 'active' })}>Enable</button>
								{/if}
								{#if c.state !== 'revoked'}
									<button
										class="btn btn-xs btn-outline btn-error"
										disabled={busy}
										onclick={() =>
											send(
												{ cmd: 'cred_revoke', id: c.id },
												`Revoke "${c.label}"? Use this for a lost or stolen phone or tag: it stays in the directory as revoked, so it is refused even if presented again.`
											)}>Revoke</button
									>
								{/if}
								<button
									class="btn btn-xs btn-ghost"
									disabled={busy}
									onclick={() =>
										send(
											{ cmd: 'cred_delete', id: c.id },
											c.kind === 'homekey_account'
												? `Remove the Apple account of ${person.name}? Its devices are removed too and will be refused until you authorize them again.`
												: `Remove "${c.label}" from the directory? It will be refused and appear again as unknown if presented. To block a lost item for good, use Revoke instead.`
										)}>Remove</button
								>
							</div>
						</div>
					{:else}
						<p class="text-sm text-base-content/60">No credential yet.</p>
					{/each}
				</div>
			</div>
		{/each}

		<!-- Add person / settings -->
		<div class="card bg-base-200 shadow-xl">
			<div class="card-body p-4 space-y-3">
				<h2 class="text-lg font-semibold">Persons and settings</h2>
				<form class="flex flex-wrap items-end gap-2" onsubmit={addPerson}>
					<label class="form-control">
						<span class="label-text text-xs">New person</span>
						<input class="input input-bordered input-sm w-48" maxlength={dir.limits.name} bind:value={newPersonName} />
					</label>
					<button type="submit" class="btn btn-sm" disabled={busy || !newPersonName.trim()}>Add</button>
				</form>

				<label class="flex items-center justify-between gap-4">
					<span>
						<span class="font-medium">Only authorized credentials open</span>
						<span class="block text-xs text-base-content/60">
							On (recommended): a phone, watch or tag that is not in this directory is refused. Off: anything the reader
							accepts opens, as without a directory (every Home Key of your Apple home, and every NFC tag your automations
							accept); openings are still named when they are in the directory.
						</span>
					</span>
					<input
						type="checkbox"
						class="toggle toggle-primary"
						checked={dir.requireAuthorization}
						disabled={busy}
						onchange={(e) => {
							const on = (e.currentTarget as HTMLInputElement).checked;
							send(
								{ cmd: 'settings', requireAuthorization: on },
								on ? undefined : 'Let credentials that are not in the directory open?'
							).then((ok) => {
								if (!ok) load();
							});
						}}
					/>
				</label>

				<div class="space-y-1">
					<button
						class="btn btn-sm"
						disabled={busy}
						onclick={() =>
							send(
								{ cmd: 'import_accounts' },
								'Add every Apple account of your Home that is not in the directory yet, each as a provisional person (all its devices will open)?'
							)}>Add the Apple accounts of my Home</button
					>
					<p class="text-xs text-base-content/60">
						Each person of your Apple Home who has a Home Key becomes a provisional person ("Person 1", "Person 2"…) to
						rename. Their devices appear here the first time they are used.
					</p>
				</div>

				<p class="text-xs text-base-content/60">
					Nuki log: in your Nuki rule (Automations), leave "suffix" empty, or put <code>{'{who}'}</code> in it, to show who
					opened (for example "Saad iPhone", at most {19} characters). Home Assistant receives each decision as the "Access"
					event, with the person and the credential name; tag UIDs are never sent by the directory.
				</p>
			</div>
		</div>
	{/if}
</div>
