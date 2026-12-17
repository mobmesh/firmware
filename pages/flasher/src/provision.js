// Post-flash provisioning: settings pushed over the CLI once the device has rebooted.
// MCU-agnostic — when the port comes back is the acquisition ladder's problem, not this.

import {
  BOOT_ANNOUNCE_TIMEOUT_MS,
  CLI_BAUD_RATE,
  CLI_FIRST_COMMAND_TIMEOUT_MS,
  NRF52_BOOT_ANNOUNCE_TIMEOUT_MS,
  NRF52_CLI_COMMAND_TIMEOUT_MS,
  ESP32_SETUP_COMMAND_TIMEOUT_MS,
  PORT_DROP_TIMEOUT_MS,
  POST_FLASH_RECONNECT_ATTEMPTS,
  POST_FLASH_RECONNECT_DELAY_MS,
} from './constants.js';
import { parseRadio, startCliSession } from './cli-session.js';
import { acquireUsableSerialPort, closeSerialPortQuietly } from './serial-port.js';
import { resolveSettings } from './settings.js';

// The firmware answers a failed command in prose. There is no status code, so this is the
// only signal available; a false negative shows a warning, it never fails the flash.
const FAILED_ANSWER = /^(unknown command|err|error|invalid|usage:)/i;

// The channel a live sync setup refused to give up, or null; an Upgrade keeps the operator's channel.
export function keptSyncChannel(command, answer) {
  if (!answer || !/^set sync\.channel \S+$/.test(command)) return null;
  return /^err - sync must be off; channel (\S+)/i.exec(answer)?.[1] ?? null;
}

// Refusals that mean the node already holds what the command asks for, as on a reflash.
export function alreadyApplied(command, answer) {
  if (!answer) return false;
  if (command.startsWith('sync.publisher add ')) return /^err - already authorized/i.test(answer);
  return keptSyncChannel(command, answer) !== null;
}

export function answerOk(step, answer) {
  return answer === null || step.tolerateFailure === true || !FAILED_ANSWER.test(answer) ||
    alreadyApplied(step.command, answer);
}

function sleep(milliseconds) {
  return new Promise((resolve) => setTimeout(resolve, milliseconds));
}

/**
 * Block until the device leaves the bus, so the reconnect lands on the rebooted device
 * and not the pre-reset handle, which stays openable for a moment and then never answers.
 */
async function waitForPortDrop(port, timeoutMs = PORT_DROP_TIMEOUT_MS) {
  try {
    if (!port.readable) await port.open({ baudRate: CLI_BAUD_RATE });
    const reader = port.readable.getReader();
    try {
      const drained = (async () => {
        for (;;) {
          const { done } = await reader.read();
          if (done) return;
        }
      })();
      await Promise.race([drained, sleep(timeoutMs)]);
    } finally {
      await reader.cancel().catch(() => {});
      reader.releaseLock();
    }
  } catch {
    // Never opened, or dropped mid-read. Either way the caller's reconnect is next.
  }
  await closeSerialPortQuietly(port);
}

// The line carries a role-dependent prefix (`Repeater ID: <64 hex>`), so match the key
// anywhere on it. 32+ hex plus a closing newline keeps boot chatter and half-lines out.
const BOOT_KEY_LINE = /([0-9A-Fa-f]{32,})[ \t]*\r?\n/;

/**
 * Wait for the device to say it is up, without asking it anything: CLI traffic during
 * keypair generation is suspected of corrupting the key. Null means carry on regardless.
 */
export async function waitForBootAnnouncement(port, { onStatus, timeoutMs = BOOT_ANNOUNCE_TIMEOUT_MS } = {}) {
  onStatus?.('Waiting for the device to finish starting up…');
  const decoder = new TextDecoderStream();
  const readableClosed = port.readable.pipeTo(decoder.writable);
  const reader = decoder.readable.getReader();

  let timer = null;
  const expired = new Promise((resolve) => {
    timer = setTimeout(() => resolve(null), timeoutMs);
  });

  let buffer = '';
  try {
    for (;;) {
      // One shared timeout promise, not a fresh one per iteration: re-racing would
      // abandon a pending read and drop whatever it was about to deliver.
      const next = await Promise.race([reader.read(), expired]);
      if (!next || next.done) return null;
      buffer += next.value;
      const found = BOOT_KEY_LINE.exec(buffer);
      if (found) return found[1].toUpperCase();
      // Keep only what could still be the start of a line.
      if (buffer.length > 4096) buffer = buffer.slice(-1024);
    }
  } catch {
    return null; // The port dropped. The reconnect above already happened; nothing to add.
  } finally {
    clearTimeout(timer);
    await reader.cancel().catch(() => {});
    await readableClosed.catch(() => {});
  }
}

function trimmed(value) {
  return typeof value === 'string' ? value.trim() : '';
}

// MeshCore takes plain decimal degrees. Five places is ~1 m — past the point where more
// digits mean anything for a fixed node, and short enough to read back in a log.
function degrees(value) {
  return Number.isFinite(value) ? Number(value.toFixed(5)) : null;
}

// Positions are stored as float32, so a read-back is never textually what was written:
// `set lon -89.01235` returns `-89.0123519`. Compare at float32 precision, not by tolerance.
function sameDegrees(a, b) {
  if (a === null || b === null) return false;
  return Math.fround(a) === Math.fround(b);
}

// The only three the firmware answers "reboot to apply" to. Everything else savePrefs()
// and takes effect at once.
const NEEDS_REBOOT = /^set (radio|freq|prv\.key) /;

// `set radio <freq>,<bw>,<sf>,<cr>` against what `get radio` reported. Frequency and
// bandwidth take the float32 treatment for the same reason positions do.
function radioCommandMatches(command, current) {
  if (!current) return false;
  const parsed = parseRadio(command.slice('set radio '.length));
  if (!parsed) return false;
  return (
    Math.fround(parsed.freq) === Math.fround(current.freq) &&
    Math.fround(parsed.bw) === Math.fround(current.bw) &&
    parsed.sf === current.sf &&
    parsed.cr === current.cr
  );
}

/**
 * The command set for this flow's state, in send order, chosen by role. `heightFt` and
 * `email` are absent on purpose: registry fields, with no firmware command for either.
 *
 * @returns {{ command: string, label: string, awaitReply?: boolean }[]}
 */
export function buildProvisionCommands(state) {
  const steps = [];

  // What the device had before the flash; a New install erases it, so nothing counts as unchanged.
  const existing = state.install === 'new' ? null : (state.existingConfig ?? null);

  // An unpowered device comes up with a bogus clock. Forward-only in the firmware, so it
  // is safe unconditionally, and being first it doubles as the liveness check.
  steps.push({
    command: `time ${Math.floor(Date.now() / 1000)}`,
    label: 'Setting the clock',
    // A clock already ahead of ours is refused, which is the firmware working, not a fault.
    tolerateFailure: true,
  });

  // Board defaults first, so a location setting overrides one. From the manifest variant,
  // so only the custom path carries any.
  for (const command of state.plan?.postFlash?.commands ?? []) {
    steps.push({ command, label: 'Applying board defaults' });
  }

  // Re-asserted on every path so a drifted node is corrected, except `set radio` when the
  // device already reports those parameters -- sending it is what forces the reboot below.
  for (const command of resolveSettings(state.zoneCommands ?? [], state.flashedMods ?? 0)) {
    if (command.startsWith('set radio ') && radioCommandMatches(command, existing?.radio)) {
      continue;
    }
    // A live overlay may hold newer campaign data; re-defining it on a reflash would roll that back.
    if (existing?.syncRegionOn === true && (command.startsWith('sync.region def ') || command === 'sync.region save')) {
      continue;
    }
    steps.push({ command, label: 'Applying regional settings', stopOnFailure: state.flashedMods != null });
  }

  // On an upgrade, sync.region takes over any region it also lists; the native copy is what goes.
  const zoneEnablesSync = resolveSettings(state.zoneCommands ?? [], state.flashedMods ?? 0).includes('sync.region on');
  if (state.install !== 'new' && (zoneEnablesSync || existing?.syncRegionOn === true)) {
    steps.push({
      command: 'sync.region publish.status',
      label: 'Handing duplicate regions to sync.region',
      removeDuplicateRegions: true,
      stopOnFailure: state.flashedMods != null,
    });
  }

  const name = trimmed(state.nodeName);
  const lat = degrees(state.latitude);
  const lon = degrees(state.longitude);
  const password = trimmed(state.adminPassword);
  const privateKey = trimmed(state.identity?.privateKeyHex);

  if (name && name !== existing?.name) {
    steps.push({ command: `set name ${name}`, label: 'Setting the node name' });
  }
  if (lat !== null && !sameDegrees(lat, existing?.latitude ?? null)) {
    steps.push({ command: `set lat ${lat}`, label: 'Setting latitude' });
  }
  if (lon !== null && !sameDegrees(lon, existing?.longitude ?? null)) {
    steps.push({ command: `set lon ${lon}`, label: 'Setting longitude' });
  }
  // No `get` for this one, so an unchanged password cannot be detected here — the UI
  // sends an empty string when its masked placeholder was left alone.
  if (password) steps.push({ command: `password ${password}`, label: 'Setting the admin password' });

  // Last of the settings: it takes effect on the reboot below, and the identity the device
  // generated for itself on first boot stays in use until then.
  if (privateKey) {
    steps.push({ command: `set prv.key ${privateKey}`, label: 'Installing the node identity' });
  }

  // No reply is sent. Keyed on what the firmware says needs a restart: everything else
  // saves and applies at once.
  if (steps.some((step) => NEEDS_REBOOT.test(step.command))) {
    steps.push({ command: 'reboot', label: 'Restarting the device', awaitReply: false });
  }
  return steps;
}

/**
 * Get the port back after a write. The device re-enumerates on the way out, so the ladder
 * may return a different port object than the flash used.
 */
export async function acquireCliPort({ preferredPort = null, onStatus } = {}) {
  onStatus?.('Waiting for the device to restart…');
  if (preferredPort) await waitForPortDrop(preferredPort);

  // The drop is the signal, but the device does not come back instantly and the first
  // opens after it fail. Retry rather than escalating to the picker on the first miss.
  let lastError = null;
  for (let attempt = 1; attempt <= POST_FLASH_RECONNECT_ATTEMPTS; attempt += 1) {
    try {
      const port = await acquireUsableSerialPort({
        preferredPort,
        prompt: 'Select the device again to finish setting it up.',
      });
      await port.open({ baudRate: CLI_BAUD_RATE });
      return port;
    } catch (error) {
      lastError = error;
      await sleep(POST_FLASH_RECONNECT_DELAY_MS);
    }
  }
  throw lastError;
}

/** One page of `sync.region`: an indented tree, then `next <offset>` when more remains. */
export function parseOverlayPage(text) {
  const names = [];
  let next = null;
  for (const raw of (text ?? '').split(/\r?\n/)) {
    const line = raw.trim();
    const more = /^next (\d+)$/.exec(line);
    if (more) next = Number(more[1]);
    else if (line && line !== 'empty') names.push(line.split(/\s+/)[0].replace(/[\^~]$/, '').replace(/^#/, ''));
  }
  return { names: names.filter((name) => name !== '*'), next };
}

const OVERLAY_PAGE_LIMIT = 16;
const OVERLAY_REPLY_SETTLE_MS = 400;

async function readOverlayNames(session) {
  const names = [];
  let offset = 0;
  for (let page = 0; page < OVERLAY_PAGE_LIMIT; page += 1) {
    const command = offset ? `sync.region ${offset}` : 'sync.region';
    const { names: found, next } = parseOverlayPage(await session.runCommand(command, { settleMs: OVERLAY_REPLY_SETTLE_MS }));
    names.push(...found);
    if (next === null || next <= offset) break;
    offset = next;
  }
  return [...new Set(names)];
}

/**
 * Removes native regions that sync.region also lists, then saves. The native list can be
 * too long to read whole, so each overlay name is simply tried: the firmware's answer says
 * whether it was a duplicate. Home and default regions stay, since removing one would
 * silently change where this node's own traffic is scoped.
 */
export async function removeDuplicateNativeRegions(session) {
  const results = [];
  const removed = [];
  const kept = [];
  const status = await session.runCommand('sync.region publish.status');
  // Only once sync is really on: otherwise nothing would be managing what gets removed.
  if (!/^sync:on\b/.test(status ?? '')) return { removed, kept, results };
  const names = await readOverlayNames(session);
  if (!names.length) return { removed, kept, results };

  const pinnedTokens = async (command) => (await session.runCommand(command) ?? '').split(/\s+/).map((token) => token.replace(/^#/, ''));
  const pinned = new Set([...(await pinnedTokens('region home')), ...(await pinnedTokens('region default'))]);

  const remove = async (name) => {
    for (const stored of [name, `#${name}`]) {
      const command = `region remove ${stored}`;
      const answer = await session.runCommand(command);
      if (/not found/i.test(answer ?? '')) continue;
      results.push({ command, answer, ok: true });
      return answer;
    }
    return null;
  };

  // A parent cannot go before its children; retrying until nothing changes handles any tree order.
  let pending = names.filter((name) => {
    if (pinned.has(name)) kept.push(name);
    return !pinned.has(name);
  });
  for (let progress = true; progress && pending.length;) {
    progress = false;
    const blocked = [];
    for (const name of [...pending].reverse()) {
      const answer = await remove(name);
      if (answer === null) continue;
      if (/^OK/i.test(answer)) {
        removed.push(name);
        progress = true;
      } else {
        blocked.push(name);
      }
    }
    pending = blocked.reverse();
  }
  kept.push(...pending);

  if (removed.length) {
    const answer = await session.runCommand('region save');
    results.push({ command: 'region save', answer, ok: !FAILED_ANSWER.test(answer ?? '') });
  }
  return { removed, kept, results };
}

/**
 * Send the command set; the port must already be open at CLI baud. The first command
 * carries the longer timeout, since a freshly erased device is still generating its key.
 *
 * @returns {{ command: string, answer: string|null, ok: boolean }[]}
 */
export async function sendProvisionCommands(port, commands, { onStatus, onProgress, commandTimeoutMs } = {}) {
  const session = startCliSession(port);
  const results = [];
  try {
    let regionalStopped = false;
    for (const [index, step] of commands.entries()) {
      // A rejected regional command ends the regional block only; the operator's own settings still go.
      if (regionalStopped && step.stopOnFailure) continue;
      onStatus?.(`${step.label} (${index + 1} of ${commands.length})…`);
      if (step.removeDuplicateRegions) {
        const outcome = await removeDuplicateNativeRegions(session);
        if (outcome.removed.length) onStatus?.(`Now managed by sync.region: ${outcome.removed.join(', ')}.`);
        if (outcome.kept.length) onStatus?.(`Left in the native list: ${outcome.kept.join(', ')}.`);
        results.push(...outcome.results);
        onProgress?.((index + 1) / commands.length);
        continue;
      }
      const answer = await session.runCommand(step.command, {
        awaitReply: step.awaitReply !== false,
        ...(index === 0 ? { timeoutMs: CLI_FIRST_COMMAND_TIMEOUT_MS } : commandTimeoutMs ? { timeoutMs: commandTimeoutMs } : {}),
      });
      const ok = answerOk(step, answer);
      if (!ok) onStatus?.(`${step.command} → ${answer}`);
      const kept = keptSyncChannel(step.command, answer);
      const wanted = step.command.split(' ')[2];
      if (kept && kept.toLowerCase() !== wanted.toLowerCase()) {
        onStatus?.(`Sync is on, so the node keeps its channel ${kept} (this zone uses ${wanted}).`);
      }
      results.push({ command: step.command, answer, ok });
      onProgress?.((index + 1) / commands.length);
      if (!ok && step.stopOnFailure) {
        onStatus?.('Regional setup stopped after a rejected command.');
        regionalStopped = true;
      }
    }
  } finally {
    await session.close();
  }
  return results;
}

/**
 * The whole pass: reacquire, probe, send. Null when the role has nothing to configure,
 * so the caller can say so rather than report a no-op as work.
 */
export async function provisionDevice(state, { preferredPort = null, onStatus, onProgress } = {}) {
  const commands = buildProvisionCommands(state);
  if (!commands.length) return null;

  const port = await acquireCliPort({ preferredPort, onStatus });
  const nrf52 = state.family === 'nrf52';
  try {
    const announced = await waitForBootAnnouncement(port, {
      onStatus,
      ...(nrf52 ? { timeoutMs: NRF52_BOOT_ANNOUNCE_TIMEOUT_MS } : {}),
    });
    if (announced) onStatus?.(`Device is up — node ${announced.slice(0, 4)}`);
    return {
      port,
      announced,
      results: await sendProvisionCommands(port, commands, {
        onStatus,
        onProgress,
        commandTimeoutMs: nrf52 ? NRF52_CLI_COMMAND_TIMEOUT_MS : ESP32_SETUP_COMMAND_TIMEOUT_MS,
      }),
    };
  } catch (error) {
    await closeSerialPortQuietly(port);
    throw error;
  }
}
