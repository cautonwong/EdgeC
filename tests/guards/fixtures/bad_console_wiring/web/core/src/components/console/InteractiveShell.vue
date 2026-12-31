<template><div /></template>
<script setup lang="ts">
const endpoint = '/api/v1/debug/cli/exec';
const body = { command, supervisorToken };
const crc = '0x' + Math.floor(Math.random() * 0xFFFFFFFF).toString(16);
</script>
