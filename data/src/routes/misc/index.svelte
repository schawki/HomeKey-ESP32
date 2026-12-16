<script lang="ts">
	import AppMisc from '$lib/components/AppMisc.svelte';
	import AppConfigBackup from '$lib/components/AppConfigBackup.svelte';
	import AppFingerprint from '$lib/components/AppFingerprint.svelte';
	import { route } from 'sv-router/generated';
	import { systemInfo } from '$lib/stores/system.svelte.js';
</script>

<AppMisc misc={route.meta.miscData?.misc} eth={route.meta.miscData?.eth} error={route.meta.miscData?.error} nfcPresets={route.meta.miscData?.nfcPresets} nfcConnected={systemInfo.nfc_connected} />
{#if route.meta.miscData?.misc}
	<div class="max-w-4xl pb-6 space-y-4">
		<AppFingerprint />
		<AppConfigBackup />
	</div>
{/if}
