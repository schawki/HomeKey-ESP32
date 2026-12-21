<script lang="ts">
	import { onDestroy, onMount } from 'svelte';
	import { p } from 'sv-router/generated';

	// Persistent warning while the web interface has no password. It cannot be
	// dismissed: it goes away once Web authentication is turned on.
	let authDisabled = $state(false);
	let nukiEnabled = $state(false);
	let lockedOut = $state(false);
	let timer: ReturnType<typeof setInterval> | undefined;

	async function check() {
		try {
			const res = await fetch('/config?type=misc', { cache: 'no-store' });
			if (!res.ok) return;
			const body = await res.json();
			if (body?.success && body.data) authDisabled = body.data.webAuthEnabled === false;
		} catch {
			/* device unreachable: keep the last known state */
		}
		try {
			const res = await fetch('/lockout', { cache: 'no-store' });
			if (res.ok) lockedOut = !!(await res.json()).locked;
		} catch {
			/* ignore */
		}
		try {
			const res = await fetch('/nuki', { cache: 'no-store' });
			if (res.ok) {
				const s = await res.json();
				nukiEnabled = !!(s.supported && s.enabled);
			}
		} catch {
			/* ignore */
		}
	}

	onMount(() => {
		check();
		timer = setInterval(check, 30000);
	});
	onDestroy(() => clearInterval(timer));
</script>

{#if lockedOut}
	<div role="alert" class="alert alert-error rounded-none text-sm py-2 px-4 flex flex-wrap gap-1">
		<span>
			The reader is locked out: openings by this reader are refused. See <a class="link font-semibold" href={p('/lockout')}>Lockout</a>.
		</span>
	</div>
{/if}
{#if authDisabled}
	<div role="alert" class="alert alert-error rounded-none text-sm py-2 px-4 flex flex-wrap gap-1">
		<svg xmlns="http://www.w3.org/2000/svg" class="h-5 w-5 shrink-0" fill="none" viewBox="0 0 24 24" stroke="currentColor" stroke-width="2">
			<path stroke-linecap="round" stroke-linejoin="round" d="M12 9v3.75m9-.75a9 9 0 1 1-18 0 9 9 0 0 1 18 0Zm-9 3.75h.008v.008H12v-.008Z" />
		</svg>
		<span>
			This web interface has no password: anyone on your network can open it and
			{nukiEnabled ? 'unlock the door' : 'change the settings'}. Turn on Web authentication in
			<a class="link font-semibold" href={p('/misc')}>System</a>.
		</span>
	</div>
{/if}
